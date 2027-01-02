/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-Studio-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2026 MuseScoreRE contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "videoexporter.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPolygonF>
#include <QProcess>
#include <QRadialGradient>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThread>

#include "draw/painter.h"
#include "global/io/file.h"
#include "engraving/dom/chord.h"
#include "engraving/dom/measure.h"
#include "engraving/dom/mscore.h"
#include "engraving/dom/note.h"
#include "engraving/dom/page.h"
#include "engraving/dom/part.h"
#include "engraving/dom/pitchspelling.h"
#include "engraving/dom/repeatlist.h"
#include "engraving/dom/score.h"
#include "engraving/dom/segment.h"
#include "engraving/dom/slurtie.h"
#include "engraving/dom/spanner.h"
#include "engraving/dom/staff.h"
#include "engraving/dom/stafftype.h"
#include "engraving/dom/system.h"
#include "engraving/dom/tie.h"
#include "engraving/types/types.h"
#include "playback/iplaybackcontroller.h"

#include "notationactioncontroller.h"
#include "re_i18n.h"
#include "log.h"

namespace mu::notation::videoexport_detail {

static constexpr int PIANO_MIN_MIDI = 21;  // A0
static constexpr int PIANO_MAX_MIDI = 108; // C8
static constexpr double GRACE_VISUAL_MS = 70.0;
static constexpr int KEY_ACTIVE_RIGHT = 1;
static constexpr int KEY_ACTIVE_LEFT  = 2;
static constexpr int CONTINUOUS_TILE_OUTPUT_WIDTH = 1024;
static constexpr double SCORE_SUPERSAMPLE = 2.0;

static constexpr bool isBlackMidi(int midi)
{
    constexpr bool map[12] = { false, true, false, true, false, false, true, false, true, false, true, false };
    const int pc = ((midi % 12) + 12) % 12;
    return map[pc];
}

static bool isWhiteMidi(int midi)
{
    return !isBlackMidi(midi);
}

static int snapDownToWhite(int midi)
{
    while (midi > PIANO_MIN_MIDI && isBlackMidi(midi)) {
        --midi;
    }
    return std::max(PIANO_MIN_MIDI, midi);
}

static int snapUpToWhite(int midi)
{
    while (midi < PIANO_MAX_MIDI && isBlackMidi(midi)) {
        ++midi;
    }
    return std::min(PIANO_MAX_MIDI, midi);
}

static QColor mixColors(const QColor& bg, const QColor& fg, qreal opacity)
{
    const qreal t = std::clamp(opacity, 0.0, 1.0);
    return QColor(
        qRound(t * fg.red() + (1.0 - t) * bg.red()),
        qRound(t * fg.green() + (1.0 - t) * bg.green()),
        qRound(t * fg.blue() + (1.0 - t) * bg.blue())
    );
}

static QColor contrastingTextColor(const QColor& fill)
{
    const qreal lum = 0.299 * fill.red() + 0.587 * fill.green() + 0.114 * fill.blue();
    return lum > 150.0 ? QColor(18, 22, 28) : QColor(250, 251, 253);
}

static QPointF cubicBezierPoint(const QPointF& p0, const QPointF& c1, const QPointF& c2, const QPointF& p3, double t)
{
    const double u = 1.0 - t;
    const double tt = t * t;
    const double uu = u * u;
    const double uuu = uu * u;
    const double ttt = tt * t;
    return p0 * uuu
           + c1 * (3.0 * uu * t)
           + c2 * (3.0 * u * tt)
           + p3 * ttt;
}

// ---- Immutable snapshot structs (100% thread-safe, zero Score/Note pointers) ----

struct RollNote {
    double startMs = 0.0;
    double endMs = 0.0;
    int pitch = 60;
    int tpc = 14;
    int staffIdx = 0;
    bool isBlackKey = false;
    bool isRightHand = true;
    bool isGrace = false;
    QString labelBase;
    QString labelAcc;
};

struct MeasureLine {
    double ms = 0.0;
    int measureNumber = 1;
};

struct KeyChange {
    double ms = 0.0;
    int fifths = 0;
};

struct CursorKeyframe {
    double ms = 0.0;
    int pageIdx = 0;
    double x = 0.0;
    double yTop = 0.0;
    double yBottom = 0.0;
};

struct ScoreNoteGlow {
    double startMs = 0.0;
    double endMs = 0.0;
    double chainStartMs = 0.0;
    int chainIndex = 0;
    int chainLength = 1;
    int pageIdx = 0;
    QRectF bbox; // page-local logical coordinates
    bool isRightHand = true;
    bool isRoundedSquare = false;
    bool isWhole = false;
    bool isGrace = false;
};

struct ScoreCurveGlow {
    double startMs = 0.0;
    double endMs = 0.0;
    double fadeOutMs = 220.0;
    int pageIdx = 0;
    int segIndex = 0;
    int segCount = 1;
    QPointF p0;
    QPointF c1;
    QPointF c2;
    QPointF p3;
    double noteH = 10.0;
    bool isRightHand = true;
    bool isTie = false;
};

struct ContinuousTile {
    double logicalStartX = 0.0;
    double logicalWidth = 0.0;
    int pixelStartX = 0;
    int outputWidth = 0;
    QImage image;
};

struct RenderedPage {
    int pageIdx = 0;
    double scale = 1.0;
    double offsetX = 0.0;
    double offsetY = 0.0;
    int displayWidth = 0;
    int displayHeight = 0;
    QImage image;
};

struct PlayedMeasureSpan {
    double startMs = 0.0;
    double endMs = 0.0;
    double leftX = 0.0;
    double rightX = 0.0;
};

struct MeasureBlock {
    double startMs = 0.0;
    double endMs = 0.0;
    double camLogX = 0.0;
    double rightX = 0.0;
    double topY = 0.0;
    double botY = 1.0;
};

struct ScoreSnapshot {
    bool scoreUsesEnglish = false;
    double spatium = 17.5;
    double totalDurationMs = 0.0;
    double maxRollNoteDurationMs = 1000.0;
    double maxScoreNoteDurationMs = 1000.0;
    double maxCurveDurationMs = 1000.0;

    int autoMinMidi = 36;
    int autoMaxMidi = 84;

    std::vector<RollNote> rollNotes;
    std::vector<MeasureLine> measureLines;
    std::vector<KeyChange> keyChanges;

    // Score overlay & camera data
    std::vector<CursorKeyframe> cursorKeyframes;
    std::vector<ScoreNoteGlow> scoreNotes;
    std::vector<ScoreCurveGlow> scoreCurves;
    std::vector<PlayedMeasureSpan> playedMeasures;

    // Continuous / measure-block strip rendering data
    bool isContinuousMode = true;
    bool isMeasureBlockMode = false;
    double stripLogicalStartX = 0.0;
    double stripLogicalEndX = 0.0;
    double bandTopY = 0.0;
    double bandHeight = 1.0;
    double continuousScale = 1.0;
    int stripTotalPixelW = 0;
    std::vector<ContinuousTile> continuousTiles;

    // Page mode rendering data
    std::vector<RenderedPage> pages;
};

struct Particle {
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float size = 3.0f;
    float maxSize = 6.0f;
    float age = 0.0f;
    float life = 0.6f;
    float phase = 0.0f;
    bool isRight = true;
    int kind = 0;
    bool alive = false;
};

struct EstallidoSnapshotItem {
    int midi = 0;
    bool active = false;
    bool isRight = true;
    float holdAge = 0.0f;
    float releaseAge = 0.0f;
};

struct FrameParticleSnapshot {
    double songMs = 0.0;
    float estallidoTime = 0.0f;
    std::vector<Particle> aliveParticles;
    std::vector<EstallidoSnapshotItem> estallidoItems;
};

struct KeyGeometry {
    int midi = 0;
    bool isBlack = false;
    QRectF rect;
};

// ---- Helpers for note labeling (exact parity with pianorollview.cpp) ----

static bool resolveUseEnglish(int labelMode, bool scoreUsesEnglish)
{
    if (labelMode == 1) {
        return false; // Solfeo
    }
    if (labelMode == 2) {
        return true; // Ingles
    }
    return scoreUsesEnglish; // Auto
}

static void noteLabelParts(int tpc, int pitch, bool eng, QString& baseOut, QString& accOut)
{
    using namespace mu::engraving;
    if (tpcIsValid(tpc)) {
        muse::String baseStr;
        AccidentalVal accVal = AccidentalVal::NATURAL;
        const NoteSpellingType spelling = eng ? NoteSpellingType::STANDARD : NoteSpellingType::SOLFEGGIO;
        tpc2name(tpc, spelling, NoteCaseType::AUTO, baseStr, accVal);
        if (!baseStr.empty()) {
            baseOut = baseStr.toQString();
            if (!baseOut.isEmpty()) {
                baseOut = baseOut.left(1).toUpper() + baseOut.mid(1).toLower();
            }
            switch (accVal) {
            case AccidentalVal::FLAT2:
                accOut = QStringLiteral(u"\U0001D12B");
                break;
            case AccidentalVal::FLAT:
                accOut = QStringLiteral(u"\u266D");
                break;
            case AccidentalVal::SHARP:
                accOut = QStringLiteral(u"\u266F");
                break;
            case AccidentalVal::SHARP2:
                accOut = QStringLiteral(u"\U0001D12A");
                break;
            default:
                accOut.clear();
                break;
            }
            return;
        }
    }

    static const char* const SOLF_BASE[12] = {
        "Do", "Do", "Re", "Mi", "Mi", "Fa", "Fa", "Sol", "La", "La", "Si", "Si"
    };
    static const char* const ENG_BASE[12] = {
        "C", "C", "D", "E", "E", "F", "F", "G", "A", "A", "B", "B"
    };
    static const bool IS_SHARP[12] = {
        false, true, false, false, false, false, true, false, false, false, false, false
    };
    static const bool IS_FLAT[12] = {
        false, false, false, true, false, false, false, false, true, false, true, false
    };
    const int pc = ((pitch % 12) + 12) % 12;
    baseOut = QString::fromLatin1(eng ? ENG_BASE[pc] : SOLF_BASE[pc]);
    if (IS_SHARP[pc]) {
        accOut = QStringLiteral(u"\u266F");
    } else if (IS_FLAT[pc]) {
        accOut = QStringLiteral(u"\u266D");
    } else {
        accOut.clear();
    }
}

static int activeKeyAtMs(const std::vector<KeyChange>& keyChanges, double ms)
{
    if (keyChanges.empty()) {
        return 0;
    }
    auto it = std::upper_bound(keyChanges.begin(), keyChanges.end(), ms,
                               [](double t, const KeyChange& kc) { return t < kc.ms; });
    if (it == keyChanges.begin()) {
        return keyChanges.front().fifths;
    }
    return std::prev(it)->fifths;
}

static int findPageIndex(const mu::engraving::EngravingItem* item,
                         const std::unordered_map<const mu::engraving::Page*, int>& pageIndexMap)
{
    using namespace mu::engraving;
    const EngravingItem* p = item;
    while (p) {
        if (p->isPage()) {
            auto it = pageIndexMap.find(toPage(p));
            return (it != pageIndexMap.end()) ? it->second : -1;
        }
        if (p->isSystem()) {
            const Page* pg = toSystem(p)->page();
            auto it = pageIndexMap.find(pg);
            return (it != pageIndexMap.end()) ? it->second : -1;
        }
        p = p->parentItem();
    }
    return -1;
}

static double segmentNoteCenterX(const mu::engraving::Segment* s,
                                   const std::unordered_set<int>* allowedStaves = nullptr)
{
    using namespace mu::engraving;
    if (!s) {
        return 0.0;
    }
    const size_t nTr = s->score() ? s->score()->nstaves() * VOICES : 0;
    double sumX = 0.0;
    int count = 0;
    for (size_t tr = 0; tr < nTr; ++tr) {
        if (allowedStaves && allowedStaves->find(static_cast<int>(tr / VOICES)) == allowedStaves->end()) {
            continue;
        }
        const EngravingItem* el = s->element(tr);
        if (!el || !el->isChord()) {
            continue;
        }
        const Chord* ch = toChord(el);
        if (ch->isGrace() || !ch->visible() || ch->notes().empty()) {
            continue;
        }
        const Note* n = ch->notes().front();
        if (n && n->visible() && n->ldata()) {
            sumX += n->pagePos().x() + n->ldata()->bbox().center().x();
            ++count;
        }
    }
    return count > 0 ? (sumX / count) : (s->pagePos().x() + s->width() * 0.5);
}

static void appendSlurTieSegments(const mu::engraving::SlurTie* st,
                                  double startMs,
                                  double endMs,
                                  double fadeOutMs,
                                  bool isRightHand,
                                  double noteH,
                                  bool isTie,
                                  const std::unordered_map<const mu::engraving::Page*, int>& pageIndexMap,
                                  std::vector<ScoreCurveGlow>& out)
{
    using namespace mu::engraving;
    if (!st) {
        return;
    }
    const auto& segs = st->spannerSegments();
    const size_t segCount = segs.size();
    for (size_t si = 0; si < segCount; ++si) {
        SpannerSegment* ss = segs[si];
        if (!ss || (!ss->isTieSegment() && !ss->isSlurSegment())) {
            continue;
        }
        const int pgIdx = findPageIndex(ss, pageIndexMap);
        if (pgIdx < 0) {
            continue;
        }
        const SlurTieSegment* sts = static_cast<const SlurTieSegment*>(ss);
        const muse::PointF base = sts->pagePos();
        ScoreCurveGlow cg;
        cg.startMs = startMs;
        cg.endMs = endMs;
        cg.fadeOutMs = fadeOutMs;
        cg.pageIdx = pgIdx;
        cg.segIndex = static_cast<int>(si);
        cg.segCount = static_cast<int>(segCount);
        cg.p0 = (base + sts->ups(Grip::START).pos()).toQPointF();
        cg.c1 = (base + sts->ups(Grip::BEZIER1).pos()).toQPointF();
        cg.c2 = (base + sts->ups(Grip::BEZIER2).pos()).toQPointF();
        cg.p3 = (base + sts->ups(Grip::END).pos()).toQPointF();
        cg.noteH = noteH;
        cg.isRightHand = isRightHand;
        cg.isTie = isTie;
        out.push_back(cg);
    }
}

// ---- Frame Renderer (runs exclusively on worker QThread using immutable ScoreSnapshot) ----

class VideoFrameCompositor
{
public:
    VideoFrameCompositor(const VideoExportSettings& settings, const ScoreSnapshot& snapshot)
        : m_settings(settings), m_snap(snapshot)
    {
        m_w = settings.width;
        m_h = settings.height;

        if (settings.layoutMode == 0) {
            m_scoreH = std::clamp(qRound(double(m_h) * double(settings.scoreSplitPercent) / 100.0), 120, m_h - 120);
            m_rollTop = m_scoreH;
            m_rollH = m_h - m_scoreH;
        } else if (settings.layoutMode == 1) {
            m_scoreH = m_h;
            m_rollTop = m_h;
            m_rollH = 0;
        } else {
            m_scoreH = 0;
            m_rollTop = 0;
            m_rollH = m_h;
        }

        // Palette matching PianoRollView (dark vs light)
        const QColor fallbackAccent = settings.accentColor.isValid() ? settings.accentColor : QColor(56, 132, 244);
        m_accentColor = NotationActionController::rightHandColor(fallbackAccent);
        m_cursorColor = settings.playbackCursorColor.isValid() ? settings.playbackCursorColor : QColor(56, 132, 244);
        m_rollIsDark = !settings.rollLightTheme;
        if (m_rollIsDark) {
            m_rollBg = QColor(24, 26, 30);
            m_rollStroke = QColor(68, 72, 82);
            m_rollFont = QColor(232, 235, 240);
            m_leftHandColor = NotationActionController::leftHandColor(true);
        } else {
            m_rollBg = QColor(242, 243, 245);
            m_rollStroke = QColor(180, 184, 192);
            m_rollFont = QColor(36, 38, 42);
            m_leftHandColor = NotationActionController::leftHandColor(false);
        }

        m_scoreHighlightRight = m_accentColor;
        m_scoreHighlightLeft = NotationActionController::leftHandColor(settings.scoreDarkTheme);
        m_scoreBg = settings.scoreDarkTheme ? QColor(0x12, 0x13, 0x16) : QColor(255, 255, 255);

        m_useEnglish = resolveUseEnglish(settings.labelMode, snapshot.scoreUsesEnglish);

        if (m_rollH > 0) {
            const qreal resScale = std::max(1.0, double(std::min(m_w, m_h)) / 1080.0);
            const qreal kbH = std::clamp(double(m_rollH) * 0.24, 52.0 * resScale, 155.0 * resScale);
            m_rollRect = QRectF(0.0, double(m_rollTop), double(m_w), std::max(0.0, double(m_rollH) - kbH));
            m_keyboardRect = QRectF(0.0, m_rollRect.bottom(), double(m_w), kbH);
            buildKeyGeometries();
            buildKeyboardBaseCache();
        }

        m_particles.resize(480);
        if (m_scoreH > 0 && m_snap.isContinuousMode && !m_snap.cursorKeyframes.empty()) {
            if (m_snap.isMeasureBlockMode && !m_snap.playedMeasures.empty()) {
                buildMeasureBlockTrack();
            } else {
                buildSmoothCameraTrack();
            }
        }
    }

    void stepParticlesForFrame(double songMs, float dt, FrameParticleSnapshot& out)
    {
        out.songMs = songMs;
        out.estallidoTime = 0.0f;
        out.aliveParticles.clear();
        out.estallidoItems.clear();

        if (m_rollH <= 0 || m_settings.particleEffect <= 0) {
            return;
        }

        std::unordered_map<int, int> activeKeys;
        computeActiveKeys(songMs, activeKeys);

        if (m_settings.particleEffect == 6) {
            m_estallidoTime += dt;
            for (auto it = m_estallidoKeys.begin(); it != m_estallidoKeys.end();) {
                auto actIt = activeKeys.find(it->first);
                if (actIt != activeKeys.end()) {
                    if (!it->second.active) {
                        it->second.active = true;
                        it->second.holdAge = 0.0f;
                        it->second.releaseAge = 0.0f;
                    } else {
                        it->second.holdAge += dt;
                    }
                    it->second.isRight = ((actIt->second & KEY_ACTIVE_RIGHT) != 0);
                    ++it;
                } else {
                    it->second.active = false;
                    it->second.releaseAge += dt;
                    if (it->second.releaseAge >= 0.30f) {
                        it = m_estallidoKeys.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto& [midi, handFlag] : activeKeys) {
                if (m_estallidoKeys.find(midi) == m_estallidoKeys.end()) {
                    EstallidoState st;
                    st.active = true;
                    st.isRight = ((handFlag & KEY_ACTIVE_RIGHT) != 0);
                    m_estallidoKeys.emplace(midi, st);
                }
            }
            out.estallidoTime = m_estallidoTime;
            out.estallidoItems.reserve(m_estallidoKeys.size());
            for (const auto& [midi, st] : m_estallidoKeys) {
                out.estallidoItems.push_back({ midi, st.active, st.isRight, st.holdAge, st.releaseAge });
            }
            return;
        }

        const size_t maxParticles = m_particles.size();
        const float pScale = float(std::max(1.0, double(m_h) / 900.0));

        auto randF = [this](float lo, float hi) -> float {
            std::uniform_real_distribution<float> dist(lo, hi);
            return dist(m_rng);
        };

        auto spawn = [&](const Particle& p) {
            for (size_t i = 0; i < maxParticles; ++i) {
                const size_t idx = (m_particleCursor + i) % maxParticles;
                if (!m_particles[idx].alive) {
                    m_particles[idx] = p;
                    m_particles[idx].alive = true;
                    m_particleCursor = (idx + 1) % maxParticles;
                    return;
                }
            }
            m_particles[m_particleCursor] = p;
            m_particles[m_particleCursor].alive = true;
            m_particleCursor = (m_particleCursor + 1) % maxParticles;
        };

        auto spawnForKey = [&](int midi, int handFlag, bool isBurst) {
            auto it = m_keyRectByMidi.find(midi);
            if (it == m_keyRectByMidi.end()) {
                return;
            }
            const QRectF& kr = it->second;
            const bool isRight = (handFlag & KEY_ACTIVE_RIGHT) != 0;
            const float cx = float(kr.center().x());
            const float halfW = float(kr.width() * 0.45);
            const float hitY = float(m_rollRect.bottom() - 1.0);

            switch (m_settings.particleEffect) {
            case 1: { // Chispas
                const int count = isBurst ? 11 : 1;
                for (int k = 0; k < count; ++k) {
                    Particle p;
                    p.kind = 1;
                    p.isRight = isRight;
                    p.x = cx + randF(-halfW, halfW);
                    p.y = hitY;
                    p.vx = randF(-95.0f, 95.0f) * pScale;
                    p.vy = (isBurst ? randF(-220.0f, -85.0f) : randF(-130.0f, -55.0f)) * pScale;
                    p.size = randF(1.8f, 3.6f) * pScale;
                    p.life = randF(0.32f, 0.72f);
                    spawn(p);
                }
                break;
            }
            case 2: { // Brillo
                if (!isBurst) {
                    break;
                }
                Particle p;
                p.kind = 2;
                p.isRight = isRight;
                p.x = cx;
                p.y = hitY;
                p.size = std::max(8.0f * pScale, float(kr.width()) * 0.9f);
                p.maxSize = p.size * 2.1f;
                p.life = 0.42f;
                spawn(p);
                break;
            }
            case 3: { // Humo
                const int count = isBurst ? 4 : 1;
                for (int k = 0; k < count; ++k) {
                    Particle p;
                    p.kind = 3;
                    p.isRight = isRight;
                    p.x = cx + randF(-halfW * 0.8f, halfW * 0.8f);
                    p.y = hitY - randF(0.0f, 6.0f * pScale);
                    p.vx = randF(-18.0f, 18.0f) * pScale;
                    p.vy = randF(-58.0f, -26.0f) * pScale;
                    p.size = randF(6.0f, 11.0f) * pScale;
                    p.maxSize = p.size * randF(2.4f, 3.4f);
                    p.life = randF(0.85f, 1.45f);
                    p.phase = randF(0.0f, 6.28f);
                    spawn(p);
                }
                break;
            }
            case 4: { // Ondas
                if (!isBurst) {
                    break;
                }
                Particle p;
                p.kind = 4;
                p.isRight = isRight;
                p.x = cx;
                p.y = hitY;
                p.size = std::max(3.5f * pScale, float(kr.width()) * 0.32f);
                p.maxSize = std::clamp(float(kr.width()) * 2.55f, 24.0f * pScale, 68.0f * pScale);
                p.life = 0.52f;
                spawn(p);
                break;
            }
            case 5: { // Brasas
                const int count = isBurst ? 6 : 1;
                for (int k = 0; k < count; ++k) {
                    Particle p;
                    p.kind = 5;
                    p.isRight = isRight;
                    p.x = cx + randF(-halfW, halfW);
                    p.y = hitY;
                    p.vx = randF(-14.0f, 14.0f) * pScale;
                    p.vy = randF(-95.0f, -42.0f) * pScale;
                    p.size = randF(2.0f, 4.4f) * pScale;
                    p.life = randF(0.9f, 1.7f);
                    p.phase = randF(0.0f, 6.28f);
                    spawn(p);
                }
                break;
            }
            default:
                break;
            }
        };

        for (const auto& [midi, handFlag] : activeKeys) {
            if (m_prevActiveKeys.find(midi) == m_prevActiveKeys.end()) {
                spawnForKey(midi, handFlag, true);
            }
        }

        m_emitAccum += double(dt);
        const double emitInterval = (m_settings.particleEffect == 1) ? 0.045
            : (m_settings.particleEffect == 3) ? 0.085
            : (m_settings.particleEffect == 5) ? 0.075 : 999.0;
        if (m_emitAccum >= emitInterval) {
            m_emitAccum = 0.0;
            for (const auto& [midi, handFlag] : activeKeys) {
                spawnForKey(midi, handFlag, false);
            }
        }
        m_prevActiveKeys = activeKeys;

        for (Particle& p : m_particles) {
            if (!p.alive) {
                continue;
            }
            p.age += dt;
            if (p.age >= p.life) {
                p.alive = false;
                continue;
            }
            switch (p.kind) {
            case 1:
                p.vy += 260.0f * pScale * dt;
                p.x += p.vx * dt;
                p.y += p.vy * dt;
                break;
            case 3:
                p.x += (p.vx + std::sin(p.age * 3.0f + p.phase) * 14.0f * pScale) * dt;
                p.y += p.vy * dt;
                break;
            case 5:
                p.x += (p.vx + std::sin(p.age * 4.5f + p.phase) * 28.0f * pScale) * dt;
                p.y += p.vy * dt;
                break;
            case 2:
            case 4:
                break;
            default:
                p.alive = false;
                continue;
            }
            out.aliveParticles.push_back(p);
        }
    }

    // 100% const & thread-safe: reads only immutable ScoreSnapshot, m_camTrack, and per-frame snapshot
    void renderFrameWithSnapshot(QImage& frame, const FrameParticleSnapshot& snap) const
    {
        QPainter painter(&frame);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::TextAntialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

        if (m_scoreH > 0) {
            paintScorePane(&painter, snap.songMs);
        }

        if (m_rollH > 0) {
            paintPianoRollPane(&painter, snap);
        }

        // Crisp 1-2px separator between Score and Piano Roll in split mode
        if (m_settings.layoutMode == 0 && m_scoreH > 0 && m_rollH > 0) {
            const QColor divCol = m_settings.scoreDarkTheme ? QColor(54, 58, 66) : QColor(195, 198, 206);
            painter.setPen(QPen(divCol, std::max(1.0, double(m_h) / 720.0)));
            painter.drawLine(QPointF(0.0, double(m_scoreH)), QPointF(double(m_w), double(m_scoreH)));
        }
    }

private:
    void computeActiveKeys(double nowMs, std::unordered_map<int, int>& activeKeysOut) const
    {
        if (m_snap.rollNotes.empty()) {
            return;
        }
        const double lookback = m_snap.maxRollNoteDurationMs + 200.0;
        auto it = std::lower_bound(m_snap.rollNotes.begin(), m_snap.rollNotes.end(), nowMs - lookback,
                                   [](const RollNote& n, double t) { return n.startMs < t; });
        for (; it != m_snap.rollNotes.end() && it->startMs <= nowMs; ++it) {
            const RollNote& n = *it;
            if (n.endMs < nowMs) {
                continue;
            }
            if (n.isRightHand && !m_settings.showRightHand) {
                continue;
            }
            if (!n.isRightHand && !m_settings.showLeftHand) {
                continue;
            }
            activeKeysOut[n.pitch] |= (n.isRightHand ? KEY_ACTIVE_RIGHT : KEY_ACTIVE_LEFT);
        }
    }
    void buildKeyGeometries()
    {
        m_keys.clear();
        m_keyRectByMidi.clear();

        m_visMinMidi = m_settings.full88Keys ? PIANO_MIN_MIDI : m_snap.autoMinMidi;
        m_visMaxMidi = m_settings.full88Keys ? PIANO_MAX_MIDI : m_snap.autoMaxMidi;

        int whiteCount = 0;
        for (int m = m_visMinMidi; m <= m_visMaxMidi; ++m) {
            if (isWhiteMidi(m)) {
                ++whiteCount;
            }
        }
        if (whiteCount <= 0) {
            return;
        }

        const qreal whiteW = m_keyboardRect.width() / qreal(whiteCount);
        const qreal whiteH = m_keyboardRect.height();
        const qreal blackW = whiteW * 0.62;
        const qreal blackH = whiteH * 0.62;

        qreal curX = m_keyboardRect.left();
        for (int m = m_visMinMidi; m <= m_visMaxMidi; ++m) {
            if (isWhiteMidi(m)) {
                KeyGeometry kg;
                kg.midi = m;
                kg.isBlack = false;
                kg.rect = QRectF(curX, m_keyboardRect.top(), whiteW, whiteH);
                m_keys.push_back(kg);
                m_keyRectByMidi[m] = kg.rect;
                curX += whiteW;
            }
        }

        for (int m = m_visMinMidi; m <= m_visMaxMidi; ++m) {
            if (isBlackMidi(m)) {
                auto prevIt = m_keyRectByMidi.find(m - 1);
                if (prevIt == m_keyRectByMidi.end()) {
                    continue;
                }
                const qreal bx = prevIt->second.right() - blackW * 0.5;
                KeyGeometry kg;
                kg.midi = m;
                kg.isBlack = true;
                kg.rect = QRectF(bx, m_keyboardRect.top(), blackW, blackH);
                m_keys.push_back(kg);
                m_keyRectByMidi[m] = kg.rect;
            }
        }
    }

    CursorKeyframe sampleCursor(double ms) const
    {
        CursorKeyframe out;
        if (m_snap.cursorKeyframes.empty()) {
            return out;
        }
        if (ms <= m_snap.cursorKeyframes.front().ms) {
            return m_snap.cursorKeyframes.front();
        }
        if (ms >= m_snap.cursorKeyframes.back().ms) {
            return m_snap.cursorKeyframes.back();
        }

        auto it = std::upper_bound(m_snap.cursorKeyframes.begin(), m_snap.cursorKeyframes.end(), ms,
                                   [](double t, const CursorKeyframe& k) { return t < k.ms; });
        const CursorKeyframe& next = *it;
        const CursorKeyframe& prev = *std::prev(it);

        out = prev;
        if (next.pageIdx == prev.pageIdx
            && std::abs(next.yTop - prev.yTop) < m_snap.spatium * 4.0
            && next.x >= prev.x - m_snap.spatium * 4.0
            && next.ms > prev.ms) {
            const double frac = std::clamp((ms - prev.ms) / (next.ms - prev.ms), 0.0, 1.0);
            out.x = prev.x + (next.x - prev.x) * frac;
        }
        return out;
    }

    void buildSmoothCameraTrack()
    {
        m_camStepMs = 50.0;
        const double totalMs = std::max(500.0, m_snap.totalDurationMs);
        const int n = int(std::ceil(totalMs / m_camStepMs)) + 2;
        const double scale = m_snap.continuousScale;
        const double visibleLogicalW = double(m_w) / scale;
        const double minCamX = m_snap.stripLogicalStartX;
        const double maxCamX = std::max(minCamX, m_snap.stripLogicalEndX - visibleLogicalW);

        std::vector<double> curX(n, minCamX);
        std::vector<double> rawCam(n, minCamX);
        for (int i = 0; i < n; ++i) {
            const double tMs = double(i) * m_camStepMs;
            curX[i] = sampleCursor(tMs).x;
            rawCam[i] = std::clamp(curX[i] - visibleLogicalW * 0.27, minCamX, maxCamX);
        }

        // Wide symmetric zero-phase Gaussian kernel (+/- 3.2 s, sigma = 1.6 s)
        constexpr int HALF_WIN = 64; // 64 * 50ms = 3.2 s
        constexpr double SIGMA_SAMPLES = 32.0; // 32 * 50ms = 1.6 s
        double kernel[HALF_WIN * 2 + 1];
        for (int k = -HALF_WIN; k <= HALF_WIN; ++k) {
            const double d = double(k) / SIGMA_SAMPLES;
            kernel[k + HALF_WIN] = std::exp(-0.5 * d * d);
        }

        // Light secondary smoothing kernel (+/- 0.4 s, sigma = 0.2 s) for soft safety-clamp transitions
        constexpr int SOFT_WIN = 8;
        constexpr double SOFT_SIGMA = 4.0;
        double softKernel[SOFT_WIN * 2 + 1];
        for (int k = -SOFT_WIN; k <= SOFT_WIN; ++k) {
            const double d = double(k) / SOFT_SIGMA;
            softKernel[k + SOFT_WIN] = std::exp(-0.5 * d * d);
        }

        m_camTrack.assign(n, minCamX);
        std::vector<double> tmpTrack(n, minCamX);

        // Process contiguous forward passages (split ONLY on real repeat jump-backs > 35% viewport)
        int segL = 0;
        while (segL < n) {
            int segR = segL;
            while (segR + 1 < n && curX[segR + 1] >= curX[segR] - visibleLogicalW * 0.35) {
                ++segR;
            }

            const double startCam = rawCam[segL];
            const double endCam = rawCam[segR];
            const double segSpan = double(std::max(1, segR - segL));

            // 1. Blend 60% constant-velocity baseline + 40% wide zero-phase Gaussian smooth
            for (int i = segL; i <= segR; ++i) {
                double sum = 0.0;
                double wSum = 0.0;
                for (int k = -HALF_WIN; k <= HALF_WIN; ++k) {
                    const int idx = std::clamp(i + k, segL, segR);
                    const double w = kernel[k + HALF_WIN];
                    sum += rawCam[idx] * w;
                    wSum += w;
                }
                const double gaussVal = (wSum > 0.0) ? (sum / wSum) : rawCam[i];
                const double linearVal = startCam + (endCam - startCam) * (double(i - segL) / segSpan);
                tmpTrack[i] = 0.60 * linearVal + 0.40 * gaussVal;
            }

            // 2. Relaxed cursor safety clamp: keep cursor within [6%, 78%] of viewport width
            auto clampSafety = [&](int i, double val) -> double {
                const double loGuard = std::max(minCamX, curX[i] - visibleLogicalW * 0.78);
                const double hiGuard = std::min(maxCamX, curX[i] - visibleLogicalW * 0.06);
                if (loGuard <= hiGuard) {
                    return std::clamp(val, loGuard, hiGuard);
                }
                return std::clamp(val, minCamX, maxCamX);
            };

            for (int i = segL; i <= segR; ++i) {
                tmpTrack[i] = clampSafety(i, tmpTrack[i]);
            }

            // Soften any safety-clamp corners so camera never jerks
            for (int i = segL; i <= segR; ++i) {
                double sum = 0.0;
                double wSum = 0.0;
                for (int k = -SOFT_WIN; k <= SOFT_WIN; ++k) {
                    const int idx = std::clamp(i + k, segL, segR);
                    const double w = softKernel[k + SOFT_WIN];
                    sum += tmpTrack[idx] * w;
                    wSum += w;
                }
                m_camTrack[i] = clampSafety(i, (wSum > 0.0) ? (sum / wSum) : tmpTrack[i]);
            }

            // 3. Enforce strict monotonicity within each passage (camera never drifts backward)
            for (int i = segL + 1; i <= segR; ++i) {
                if (m_camTrack[i] < m_camTrack[i - 1]) {
                    m_camTrack[i] = m_camTrack[i - 1];
                }
                m_camTrack[i] = std::clamp(m_camTrack[i], minCamX, maxCamX);
            }

            segL = segR + 1;
        }
    }

    double sampleSmoothCamX(double ms) const
    {
        if (m_camTrack.empty()) {
            return m_snap.stripLogicalStartX;
        }
        if (ms <= 0.0) {
            return m_camTrack.front();
        }
        const double pos = ms / m_camStepMs;
        const int idx0 = int(std::floor(pos));
        if (idx0 >= int(m_camTrack.size()) - 1) {
            return m_camTrack.back();
        }
        const double frac = pos - double(idx0);
        const double x0 = m_camTrack[idx0];
        const double x1 = m_camTrack[idx0 + 1];
        // Avoid interpolating across an intentional repeat jump-back
        const double visibleLogicalW = double(m_w) / m_snap.continuousScale;
        if (x1 < x0 - visibleLogicalW * 0.35) {
            return (frac < 0.5) ? x0 : x1;
        }
        return x0 + (x1 - x0) * frac;
    }

    void buildMeasureBlockTrack()
    {
        m_measureBlocks.clear();
        const double scale = m_snap.continuousScale;
        const double minCamX = m_snap.stripLogicalStartX;
        const double maxStripX = m_snap.stripLogicalEndX;
        const double sp = m_snap.spatium;
        const double sideMarginPx = std::max(24.0, double(m_w) * 0.03);
        const double usableLogicalW = std::max(sp * 4.0, double(m_w - sideMarginPx * 2.0) / scale);
        const double leftPadFirst = sp * 0.9;
        const double leftPadNext = sp * 0.06;
        const double rightPad = 0.0;

        // Precompute exact per-block vertical ink bounds from the rendered 2x tiles
        // so every block auto-zooms to fill the score height with zero clipping.
        const QRgb bgRgb = m_scoreBg.rgb();
        const int bgR = qRed(bgRgb), bgG = qGreen(bgRgb), bgB = qBlue(bgRgb);
        auto scanVerticalInk = [&](double x0, double x1, double& outTopY, double& outBotY) {
            const double pxL = (x0 - m_snap.stripLogicalStartX) * scale;
            const double pxR = (x1 - m_snap.stripLogicalStartX) * scale;
            int minRow = INT_MAX;
            int maxRow = -1;
            int tileH = 1;
            for (const ContinuousTile& tile : m_snap.continuousTiles) {
                const double tL = double(tile.pixelStartX);
                const double tR = double(tile.pixelStartX + tile.outputWidth);
                if (tR <= pxL || tL >= pxR || tile.image.isNull()) {
                    continue;
                }
                const QImage& img = tile.image;
                const int iw = img.width();
                const int ih = img.height();
                tileH = ih;
                const double ratioX = double(iw) / std::max(1, tile.outputWidth);
                const int c0 = std::clamp(int((pxL - tL) * ratioX), 0, iw - 1);
                const int c1 = std::clamp(int((pxR - tL) * ratioX), 0, iw - 1);
                // Coarse 2px step is plenty for 2x supersampled tiles and super fast.
                for (int y = 0; y < ih; y += 2) {
                    const uchar* row = img.constScanLine(y);
                    for (int x = c0; x <= c1; x += 2) {
                        const int off = x * 3;
                        const int dr = std::abs(int(row[off]) - bgR);
                        const int dg = std::abs(int(row[off + 1]) - bgG);
                        const int db = std::abs(int(row[off + 2]) - bgB);
                        if (dr + dg + db > 28) {
                            if (y < minRow) { minRow = y; }
                            if (y > maxRow) { maxRow = y; }
                            break;
                        }
                    }
                }
            }
            if (maxRow > minRow && tileH > 1) {
                const double padLogY = sp * 0.45;
                outTopY = m_snap.bandTopY + (double(minRow) / double(tileH)) * m_snap.bandHeight - padLogY;
                outBotY = m_snap.bandTopY + (double(maxRow + 2) / double(tileH)) * m_snap.bandHeight + padLogY;
                outTopY = std::max(m_snap.bandTopY, outTopY);
                outBotY = std::min(m_snap.bandTopY + m_snap.bandHeight, outBotY);
                if (outBotY - outTopY < sp * 10.0) {
                    const double mid = 0.5 * (outTopY + outBotY);
                    outTopY = mid - sp * 5.0;
                    outBotY = mid + sp * 5.0;
                }
            } else {
                outTopY = m_snap.bandTopY;
                outBotY = m_snap.bandTopY + m_snap.bandHeight;
            }
        };

        const auto& pms = m_snap.playedMeasures;
        const size_t N = pms.size();
        size_t i = 0;
        while (i < N) {
            const double padL = (i == 0) ? leftPadFirst : leftPadNext;
            const double blkLeft = std::max(minCamX, (i == 0) ? minCamX : (pms[i].leftX - padL));
            double blkRight = std::min(maxStripX, pms[i].rightX + rightPad);
            size_t j = i;
            while (j + 1 < N) {
                // Split cleanly on repeat jump-backs
                if (pms[j + 1].leftX < pms[j].leftX) {
                    break;
                }
                const double candRight = std::min(maxStripX, pms[j + 1].rightX + rightPad);
                if (candRight - blkLeft > usableLogicalW) {
                    break;
                }
                blkRight = candRight;
                ++j;
            }
            MeasureBlock blk;
            blk.startMs = pms[i].startMs;
            blk.endMs = pms[j].endMs;
            blk.camLogX = blkLeft;
            blk.rightX = std::max(blkLeft + sp * 2.0, blkRight);
            scanVerticalInk(blk.camLogX, blk.rightX, blk.topY, blk.botY);
            m_measureBlocks.push_back(blk);
            i = j + 1;
        }
    }

    MeasureBlock sampleMeasureBlock(double ms) const
    {
        if (m_measureBlocks.empty()) {
            return { 0.0, m_snap.totalDurationMs, m_snap.stripLogicalStartX, m_snap.stripLogicalEndX,
                     m_snap.bandTopY, m_snap.bandTopY + m_snap.bandHeight };
        }
        auto it = std::upper_bound(m_measureBlocks.begin(), m_measureBlocks.end(), ms,
                                   [](double t, const MeasureBlock& b) { return t < b.endMs; });
        if (it == m_measureBlocks.end()) {
            return m_measureBlocks.back();
        }
        return *it;
    }

    void paintScorePane(QPainter* painter, double songMs) const
    {
        const QRectF scoreRect(0.0, 0.0, double(m_w), double(m_scoreH));
        painter->save();
        painter->setClipRect(scoreRect);
        painter->fillRect(scoreRect, m_scoreBg);

        const double clampedMs = std::max(0.0, songMs);
        const CursorKeyframe cur = sampleCursor(clampedMs);

        if (m_snap.isContinuousMode) {
            double scale = m_snap.continuousScale;
            double visibleLogicalW = double(m_w) / scale;
            double camLogX = sampleSmoothCamX(clampedMs);
            double bandTopY = m_snap.bandTopY;
            double bandH = m_snap.bandHeight;
            double padScrX = 0.0;
            double padScrY = 0.0;
            double clipW = double(m_w);
            double drawSpanLogW = visibleLogicalW;

            if (m_snap.isMeasureBlockMode && !m_measureBlocks.empty()) {
                const MeasureBlock blk = sampleMeasureBlock(clampedMs);
                camLogX = blk.camLogX;
                drawSpanLogW = std::max(1.0, blk.rightX - blk.camLogX);
                const double blkLogH = std::max(1.0, blk.botY - blk.topY);
                const double sideMarginPx = std::max(24.0, double(m_w) * 0.03);
                const double fitScaleX = std::max(0.01, double(m_w - sideMarginPx * 2.0) / drawSpanLogW);
                const double fitScaleY = double(m_scoreH) / blkLogH;
                scale = std::min(fitScaleX, fitScaleY);
                bandTopY = blk.topY;
                bandH = blkLogH;
                const double blockPxW = std::floor(drawSpanLogW * scale);
                const double blockPxH = std::ceil(blkLogH * scale);
                padScrX = std::max(sideMarginPx, std::floor((double(m_w) - blockPxW) * 0.5));
                padScrY = std::max(0.0, std::floor((double(m_scoreH) - blockPxH) * 0.5));
                clipW = std::min(double(m_w) - sideMarginPx - padScrX, blockPxW);
                painter->save();
                painter->setClipRect(QRectF(padScrX, padScrY, clipW, std::min(double(m_scoreH) - padScrY, blockPxH)), Qt::IntersectClip);

                // Fast path: blit pre-scaled 1:1 cached block image if it matches this exact block
                if (m_cachedBlockValid && m_cachedBlockStartMs == blk.startMs && m_cachedBlockEndMs == blk.endMs
                    && !m_cachedBlockImage.isNull()) {
                    painter->drawImage(0, 0, m_cachedBlockImage);
                    QTransform scoreTx;
                    scoreTx.translate(padScrX, padScrY);
                    scoreTx.scale(scale, scale);
                    scoreTx.translate(-camLogX, -bandTopY);
                    const QRectF visibleLogRect(camLogX - m_snap.spatium * 4.0,
                                                bandTopY - m_snap.spatium * 4.0,
                                                drawSpanLogW + m_snap.spatium * 8.0,
                                                bandH + m_snap.spatium * 8.0);
                    if (m_settings.highlightScoreNotes && songMs >= 0.0 && !m_snap.cursorKeyframes.empty()) {
                        paintScoreHighlights(painter, scoreTx, visibleLogRect, 0, cur, songMs);
                    }
                    if (!m_snap.cursorKeyframes.empty()) {
                        const qreal cursorScrX = padScrX + (cur.x - camLogX) * scale;
                        const qreal cursorTop = std::clamp(padScrY + (cur.yTop - bandTopY) * scale, 4.0, double(m_scoreH) - 4.0);
                        const qreal cursorBot = std::clamp(padScrY + (cur.yBottom - bandTopY) * scale, cursorTop + 12.0, double(m_scoreH) - 4.0);
                        const qreal cursorW = std::max(2.0, std::round(double(m_w) / 640.0));
                        QColor cc = m_cursorColor;
                        cc.setAlphaF(0.78);
                        painter->setPen(Qt::NoPen);
                        painter->setBrush(cc);
                        painter->drawRoundedRect(QRectF(cursorScrX - cursorW * 0.5, cursorTop, cursorW, cursorBot - cursorTop),
                                                 cursorW * 0.35, cursorW * 0.35);
                    }
                    painter->restore();
                    painter->restore();
                    return;
                }
            }

            const double stripScale = m_snap.continuousScale;
            const double zoomRatio = scale / stripScale;
            const double camPixelX = (camLogX - m_snap.stripLogicalStartX) * scale;
            const double tileTopOffY = (m_snap.bandTopY - bandTopY) * scale;
            const double tileDstH = m_snap.bandHeight * scale;

            // Blit visible 2x supersampled continuous strip tiles with smooth downsampling
            for (const ContinuousTile& tile : m_snap.continuousTiles) {
                const double dstLeft = padScrX + double(tile.pixelStartX) * zoomRatio - camPixelX;
                const double dstW = double(tile.outputWidth) * zoomRatio;
                if (dstLeft + dstW < padScrX - 2.0 || dstLeft > padScrX + clipW + 2.0) {
                    continue;
                }
                const QRectF dstRect(dstLeft, padScrY + tileTopOffY, dstW, tileDstH);
                painter->drawImage(dstRect, tile.image);
            }

            // Logical -> screen transform for overlays
            QTransform scoreTx;
            scoreTx.translate(padScrX, padScrY);
            scoreTx.scale(scale, scale);
            scoreTx.translate(-camLogX, -bandTopY);

            const QRectF visibleLogRect(camLogX - m_snap.spatium * 4.0,
                                        bandTopY - m_snap.spatium * 4.0,
                                        drawSpanLogW + m_snap.spatium * 8.0,
                                        bandH + m_snap.spatium * 8.0);

            if (m_settings.highlightScoreNotes && songMs >= 0.0 && !m_snap.cursorKeyframes.empty()) {
                paintScoreHighlights(painter, scoreTx, visibleLogRect, 0, cur, songMs);
            }

            // Playback cursor anchored to exact real notehead cur.x (0.78 opacity)
            if (!m_snap.cursorKeyframes.empty()) {
                const qreal cursorScrX = padScrX + (cur.x - camLogX) * scale;
                const qreal cursorTop = std::clamp(padScrY + (cur.yTop - bandTopY) * scale, 4.0, double(m_scoreH) - 4.0);
                const qreal cursorBot = std::clamp(padScrY + (cur.yBottom - bandTopY) * scale, cursorTop + 12.0, double(m_scoreH) - 4.0);
                const qreal cursorW = std::max(2.0, std::round(double(m_w) / 640.0));
                QColor cc = m_cursorColor;
                cc.setAlphaF(0.78);
                painter->setPen(Qt::NoPen);
                painter->setBrush(cc);
                painter->drawRoundedRect(QRectF(cursorScrX - cursorW * 0.5, cursorTop, cursorW, cursorBot - cursorTop),
                                         cursorW * 0.35, cursorW * 0.35);
            }

            if (m_snap.isMeasureBlockMode && !m_measureBlocks.empty()) {
                painter->restore();
            }
        } else {
            // Page mode
            const int pgIdx = std::clamp(cur.pageIdx, 0, std::max(0, int(m_snap.pages.size()) - 1));
            if (pgIdx >= 0 && pgIdx < int(m_snap.pages.size())) {
                const RenderedPage& rp = m_snap.pages[pgIdx];
                painter->drawImage(QRectF(rp.offsetX, rp.offsetY, double(rp.displayWidth), double(rp.displayHeight)),
                                   rp.image);

                QTransform scoreTx;
                scoreTx.translate(rp.offsetX, rp.offsetY);
                scoreTx.scale(rp.scale, rp.scale);

                const QRectF visibleLogRect(-1000.0, -1000.0, 100000.0, 100000.0);
                if (m_settings.highlightScoreNotes && songMs >= 0.0 && !m_snap.cursorKeyframes.empty()) {
                    paintScoreHighlights(painter, scoreTx, visibleLogRect, pgIdx, cur, songMs);
                }

                if (!m_snap.cursorKeyframes.empty()) {
                    const qreal cursorScrX = rp.offsetX + cur.x * rp.scale;
                    const qreal cursorTop = rp.offsetY + cur.yTop * rp.scale;
                    const qreal cursorBot = rp.offsetY + cur.yBottom * rp.scale;
                    const qreal cursorW = std::max(2.0, std::round(double(m_w) / 720.0));
                    QColor cc = m_cursorColor;
                    cc.setAlphaF(0.78);
                    painter->setPen(Qt::NoPen);
                    painter->setBrush(cc);
                    painter->drawRoundedRect(QRectF(cursorScrX - cursorW * 0.5, cursorTop, cursorW, std::max(10.0, cursorBot - cursorTop)),
                                             cursorW * 0.35, cursorW * 0.35);
                }
            }
        }

        painter->restore();
    }

    void paintScoreHighlights(QPainter* oqp,
                              const QTransform& scoreTx,
                              const QRectF& visibleLogRect,
                              int activePageIdx,
                              const CursorKeyframe& cur,
                              double nowMs) const
    {
        oqp->save();
        oqp->setWorldTransform(scoreTx, true);
        oqp->setRenderHint(QPainter::Antialiasing, true);

        auto drawNoteGlow = [&](const ScoreNoteGlow& n, const QColor& col, double decayT, double intensity) {
            if (intensity <= 0.01 || n.bbox.width() < 0.5 || n.bbox.height() < 0.5
                || !visibleLogRect.intersects(n.bbox)) {
                return;
            }
            const double pulse = 1.0 + 0.18 * decayT * decayT * intensity;
            const qreal cx = n.bbox.center().x();
            const qreal cy = n.bbox.center().y();
            const qreal hw = n.bbox.width() * 0.5 * pulse;
            const qreal hh = n.bbox.height() * 0.5 * pulse;

            QColor halo = col;
            halo.setAlpha(qRound((75 + 85 * decayT) * intensity));
            QColor fill = col;
            fill.setAlpha(qRound((110 + 70 * decayT) * intensity));
            QColor border = col.lighter(125);
            border.setAlpha(qRound(235 * intensity));
            const qreal borderW = std::max(1.0, n.bbox.height() * 0.09);

            if (n.isRoundedSquare) {
                oqp->setPen(Qt::NoPen);
                oqp->setBrush(halo);
                oqp->drawRoundedRect(QRectF(cx - hw * 1.28, cy - hh * 1.28, hw * 2.56, hh * 2.56),
                                     hh * 0.72, hh * 0.72);
                oqp->setPen(QPen(border, borderW));
                oqp->setBrush(fill);
                oqp->drawRoundedRect(QRectF(cx - hw, cy - hh, hw * 2.0, hh * 2.0),
                                     hh * 0.45, hh * 0.45);
            } else {
                // Exact MuseScore oval notehead geometry (tilted -19 deg for non-whole notes)
                oqp->save();
                oqp->translate(cx, cy);
                if (!n.isWhole) {
                    oqp->rotate(-19.0);
                }
                const qreal rx = hw * (n.isWhole ? 1.04 : 1.06);
                const qreal ry = hh * (n.isWhole ? 0.98 : 0.88);
                oqp->setPen(Qt::NoPen);
                oqp->setBrush(halo);
                oqp->drawEllipse(QPointF(0.0, 0.0), rx * 1.30, ry * 1.30);
                oqp->setPen(QPen(border, borderW));
                oqp->setBrush(fill);
                oqp->drawEllipse(QPointF(0.0, 0.0), rx, ry);
                oqp->restore();
            }
        };

        // Active score notes (binary search using exact maxScoreNoteDurationMs lookback)
        const double noteLookback = m_snap.maxScoreNoteDurationMs + 300.0;
        auto nIt = std::lower_bound(m_snap.scoreNotes.begin(), m_snap.scoreNotes.end(), nowMs - noteLookback,
                                    [](const ScoreNoteGlow& n, double t) { return n.startMs < t; });
        for (; nIt != m_snap.scoreNotes.end() && nIt->startMs <= nowMs + 140.0; ++nIt) {
            const ScoreNoteGlow& n = *nIt;
            if (n.pageIdx != activePageIdx) {
                continue;
            }
            if (n.isRightHand && !m_settings.showRightHand) {
                continue;
            }
            if (!n.isRightHand && !m_settings.showLeftHand) {
                continue;
            }
            const QColor baseCol = n.isRightHand ? m_scoreHighlightRight : m_scoreHighlightLeft;

            if (n.isGrace) {
                if (nowMs >= n.startMs && nowMs <= n.endMs + 30.0) {
                    const double gDur = std::max(1.0, n.endMs - n.startMs);
                    const double gDecay = std::clamp(1.0 - (nowMs - n.startMs) / (gDur + 30.0), 0.0, 1.0);
                    drawNoteGlow(n, baseCol, gDecay, 0.95);
                }
                continue;
            }

            if (n.chainLength == 1) {
                if (nowMs >= n.startMs && nowMs <= n.endMs) {
                    const double decayT = std::clamp(1.0 - std::max(0.0, nowMs - n.startMs) / 240.0, 0.0, 1.0);
                    drawNoteGlow(n, baseCol, decayT, 1.0);
                }
                continue;
            }

            // Tied chain notehead: active, ramp-in (120ms before), or fade-out (260ms after)
            if (nowMs >= n.startMs && nowMs <= n.endMs) {
                const double segDur = std::max(1.0, n.endMs - n.startMs);
                const double prog = std::clamp((nowMs - n.startMs) / segDur, 0.0, 1.0);
                const double headDecay = std::clamp(1.0 - std::max(0.0, nowMs - n.chainStartMs) / 240.0, 0.0, 1.0);
                const double segElapsed = std::max(0.0, nowMs - n.startMs);
                const double segDecay = (n.chainIndex == 0)
                    ? headDecay : 0.45 * std::clamp(1.0 - segElapsed / 180.0, 0.0, 1.0);
                const bool hasNext = (n.chainIndex + 1 < n.chainLength);
                drawNoteGlow(n, baseCol, segDecay, hasNext ? (1.0 - 0.35 * prog) : 1.0);
            } else if (n.chainIndex > 0 && nowMs < n.startMs && (n.startMs - nowMs) < 120.0) {
                const double rampIn = std::clamp(1.0 - (n.startMs - nowMs) / 120.0, 0.0, 1.0);
                drawNoteGlow(n, baseCol, 0.25 * rampIn, 0.55 * rampIn);
            } else if (n.chainIndex + 1 < n.chainLength && nowMs > n.endMs && (nowMs - n.endMs) < 260.0) {
                const double fadeOut = std::clamp(1.0 - (nowMs - n.endMs) / 260.0, 0.0, 1.0);
                drawNoteGlow(n, baseCol, 0.0, 0.55 * fadeOut);
            }
        }

        // Tie & Slur cubic Bezier glows with leading dot (binary-searched by startMs)
        const double curveLookback = m_snap.maxCurveDurationMs + 300.0;
        auto cgIt = std::lower_bound(m_snap.scoreCurves.begin(), m_snap.scoreCurves.end(), nowMs - curveLookback,
                                     [](const ScoreCurveGlow& cg, double t) { return cg.startMs < t; });
        for (; cgIt != m_snap.scoreCurves.end() && cgIt->startMs <= nowMs; ++cgIt) {
            const ScoreCurveGlow& cg = *cgIt;
            if (cg.pageIdx != activePageIdx) {
                continue;
            }
            if (cg.isRightHand && !m_settings.showRightHand) {
                continue;
            }
            if (!cg.isRightHand && !m_settings.showLeftHand) {
                continue;
            }
            if (nowMs < cg.startMs || nowMs > cg.endMs + cg.fadeOutMs) {
                continue;
            }

            const qreal pad = cg.noteH * 3.0;
            const QRectF bounds = QRectF(cg.p0, cg.p3).normalized().adjusted(-pad, -pad, pad, pad);
            if (!visibleLogRect.intersects(bounds)) {
                continue;
            }

            const double dur = std::max(1.0, cg.endMs - cg.startMs);
            const double prog = std::clamp((nowMs - cg.startMs) / dur, 0.0, 1.0);
            const double alphaScale = (nowMs <= cg.endMs) ? 1.0
                : std::clamp(1.0 - (nowMs - cg.endMs) / std::max(1.0, cg.fadeOutMs), 0.0, 1.0);
            const bool showLeadingDot = (nowMs <= cg.endMs);

            double segProg = 0.0;
            const bool sameSystemAsCursor = showLeadingDot
                && bounds.bottom() >= cur.yTop - cg.noteH * 6.0
                && bounds.top() <= cur.yBottom + cg.noteH * 6.0;
            if (sameSystemAsCursor && cg.p3.x() > cg.p0.x() + 0.5) {
                if (cur.x <= cg.p0.x()) {
                    segProg = 0.0;
                } else if (cur.x >= cg.p3.x()) {
                    segProg = 1.0;
                } else {
                    double lo = 0.0;
                    double hi = 1.0;
                    for (int it = 0; it < 14; ++it) {
                        const double mid = (lo + hi) * 0.5;
                        if (cubicBezierPoint(cg.p0, cg.c1, cg.c2, cg.p3, mid).x() < cur.x) {
                            lo = mid;
                        } else {
                            hi = mid;
                        }
                    }
                    segProg = (lo + hi) * 0.5;
                }
            } else {
                const double segStart = double(cg.segIndex) / double(std::max(1, cg.segCount));
                const double segEnd = double(cg.segIndex + 1) / double(std::max(1, cg.segCount));
                if (prog <= segStart) {
                    continue;
                }
                segProg = std::clamp((prog - segStart) / (segEnd - segStart), 0.0, 1.0);
            }

            if (segProg <= 0.0 || alphaScale <= 0.01) {
                continue;
            }

            constexpr int STEPS = 28;
            QPainterPath arcPath;
            arcPath.moveTo(cg.p0);
            QPointF tipPt = cg.p0;
            for (int k = 1; k <= STEPS; ++k) {
                const double t = segProg * (double(k) / double(STEPS));
                tipPt = cubicBezierPoint(cg.p0, cg.c1, cg.c2, cg.p3, t);
                arcPath.lineTo(tipPt);
            }

            const QColor col = cg.isRightHand ? m_scoreHighlightRight : m_scoreHighlightLeft;
            const qreal lineW = std::max(1.5, cg.noteH * 0.22);

            QColor outerCol = col;
            outerCol.setAlpha(qRound(85 * alphaScale));
            oqp->setPen(QPen(outerCol, lineW * 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            oqp->setBrush(Qt::NoBrush);
            oqp->drawPath(arcPath);

            QLinearGradient grad(cg.p0, tipPt);
            QColor cStart = col;
            cStart.setAlpha(qRound(120 * alphaScale));
            QColor cEnd = col.lighter(130);
            cEnd.setAlpha(qRound(240 * alphaScale));
            grad.setColorAt(0.0, cStart);
            grad.setColorAt(1.0, cEnd);
            oqp->setPen(QPen(QBrush(grad), lineW * 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            oqp->drawPath(arcPath);

            if (showLeadingDot && segProg > 0.01 && segProg < 0.995 && alphaScale >= 0.99) {
                const qreal dotR = std::max(1.8, cg.noteH * 0.25);
                QColor dotHalo = col;
                dotHalo.setAlpha(105);
                oqp->setPen(Qt::NoPen);
                oqp->setBrush(dotHalo);
                oqp->drawEllipse(tipPt, dotR * 2.0, dotR * 2.0);

                QColor dotCore = col.lighter(150);
                dotCore.setAlpha(245);
                oqp->setBrush(dotCore);
                oqp->drawEllipse(tipPt, dotR, dotR);
            }
        }

        oqp->restore();
    }

    void paintPianoRollPane(QPainter* painter, const FrameParticleSnapshot& snap) const
    {
        const double nowMs = snap.songMs;
        painter->fillRect(m_rollRect, m_rollBg);

        const double lookaheadMs = m_settings.lookaheadSeconds * 1000.0;
        std::unordered_map<int, int> activeKeys;

        paintGuides(painter, nowMs, lookaheadMs);
        paintFallingNotes(painter, nowMs, lookaheadMs, activeKeys);
        if (m_settings.particleEffect > 0) {
            paintParticlesSnapshot(painter, snap, activeKeys);
        }

        // Hit line separator
        QColor hitLine = m_rollStroke;
        hitLine.setAlpha(m_rollIsDark ? 210 : 230);
        painter->setPen(QPen(hitLine, std::max(1.0, double(m_h) / 1080.0)));
        painter->drawLine(QPointF(m_rollRect.left(), m_rollRect.bottom() - 0.5),
                          QPointF(m_rollRect.right(), m_rollRect.bottom() - 0.5));

        paintKeyboard(painter, nowMs, activeKeys);
    }

    void paintGuides(QPainter* painter, double nowMs, double lookaheadMs) const
    {
        if (m_rollRect.height() <= 0.0) {
            return;
        }
        painter->save();
        painter->setClipRect(m_rollRect);

        const qreal lineW = std::max(1.0, double(m_h) / 1080.0);
        QColor cLine = m_rollStroke;
        cLine.setAlpha(m_rollIsDark ? 90 : 120);

        for (int m = m_visMinMidi; m <= m_visMaxMidi; ++m) {
            if (m % 12 != 0 || isBlackMidi(m)) {
                continue;
            }
            auto it = m_keyRectByMidi.find(m);
            if (it == m_keyRectByMidi.end()) {
                continue;
            }
            painter->setPen(QPen(cLine, lineW));
            painter->drawLine(QPointF(it->second.left(), m_rollRect.top()),
                              QPointF(it->second.left(), m_rollRect.bottom()));
        }

        const double maxMs = nowMs + lookaheadMs;
        auto it = std::lower_bound(m_snap.measureLines.begin(), m_snap.measureLines.end(), nowMs - 200.0,
                                   [](const MeasureLine& ml, double t) { return ml.ms < t; });

        QFont barFont;
        if (!m_settings.uiFontFamily.isEmpty()) {
            barFont.setFamily(m_settings.uiFontFamily);
        }
        barFont.setPixelSize(std::max(10, qRound(11.0 * double(m_h) / 1080.0)));
        painter->setFont(barFont);

        QColor barLineColor = m_rollStroke;
        barLineColor.setAlpha(m_rollIsDark ? 95 : 135);
        QColor barTextColor = m_rollFont;
        barTextColor.setAlpha(155);

        for (; it != m_snap.measureLines.end() && it->ms <= maxMs; ++it) {
            const double frac = (it->ms - nowMs) / lookaheadMs;
            if (frac < 0.0 || frac > 1.0) {
                continue;
            }
            const qreal y = m_rollRect.bottom() - frac * m_rollRect.height();
            painter->setPen(QPen(barLineColor, lineW));
            painter->drawLine(QPointF(m_rollRect.left(), y), QPointF(m_rollRect.right(), y));

            painter->setPen(barTextColor);
            painter->drawText(QPointF(m_rollRect.left() + 8.0 * lineW, y - 4.0 * lineW),
                              QString::number(it->measureNumber));
        }

        painter->restore();
    }

    void paintFallingNotes(QPainter* painter, double nowMs, double lookaheadMs,
                           std::unordered_map<int, int>& activeKeysOut) const
    {
        if (m_snap.rollNotes.empty() || m_rollRect.height() <= 0.0) {
            return;
        }

        const double maxMs = nowMs + lookaheadMs;
        const qreal pixelsPerMs = m_rollRect.height() / lookaheadMs;
        const bool drawLabels = (m_settings.labelMode != 3);
        const qreal resScale = std::max(1.0, double(std::min(m_w, m_h)) / 1080.0);

        QFont labelFont(QStringLiteral("Poppins"));
        labelFont.setBold(true);
        QFont accFont(QStringLiteral("Leland Text"));

        const double lookback = m_snap.maxRollNoteDurationMs + 200.0;
        auto it = std::lower_bound(m_snap.rollNotes.begin(), m_snap.rollNotes.end(), nowMs - lookback,
                                   [](const RollNote& n, double t) { return n.startMs < t; });

        painter->save();
        painter->setClipRect(m_rollRect);

        for (; it != m_snap.rollNotes.end() && it->startMs <= maxMs; ++it) {
            const RollNote& n = *it;
            if (n.endMs < nowMs) {
                continue;
            }
            if (n.isRightHand && !m_settings.showRightHand) {
                continue;
            }
            if (!n.isRightHand && !m_settings.showLeftHand) {
                continue;
            }

            const bool isActive = (n.startMs <= nowMs && n.endMs >= nowMs);
            if (isActive) {
                activeKeysOut[n.pitch] |= (n.isRightHand ? KEY_ACTIVE_RIGHT : KEY_ACTIVE_LEFT);
            }

            auto krIt = m_keyRectByMidi.find(n.pitch);
            if (krIt == m_keyRectByMidi.end()) {
                continue;
            }

            const QRectF& kr = krIt->second;
            const qreal xPad = (n.isBlackKey ? 0.5 : 1.0) * resScale;
            const qreal barW = std::max(3.0, kr.width() - 2.0 * xPad);
            const qreal barX = kr.left() + xPad;

            const qreal yBottom = m_rollRect.bottom() - (n.startMs - nowMs) * pixelsPerMs;
            const qreal yTop = m_rollRect.bottom() - (n.endMs - nowMs) * pixelsPerMs;
            const qreal barH = std::max(4.0 * resScale, (yBottom - yTop) - 2.5 * resScale);
            const QRectF barRect(barX, yBottom - barH, barW, barH);

            const QColor baseColor = n.isRightHand ? m_accentColor : m_leftHandColor;
            QColor fill = n.isBlackKey ? baseColor.darker(m_rollIsDark ? 128 : 118) : baseColor;
            const QColor unlitFill = fill;
            if (isActive) {
                fill = m_rollIsDark ? fill.lighter(118) : mixColors(fill, Qt::white, 0.16);
            }
            if (n.isGrace) {
                fill.setAlpha(210);
            }

            QColor border = isActive ? fill.lighter(135) : fill.darker(m_rollIsDark ? 130 : 122);
            border.setAlpha(isActive ? 235 : 165);

            const qreal radius = std::min({ 3.5 * resScale, barW * 0.28, barH * 0.35 });
            painter->setPen(QPen(border, (isActive ? 1.4 : 0.8) * resScale));
            painter->setBrush(fill);
            painter->drawRoundedRect(barRect, radius, radius);

            if (drawLabels && barW >= 8.0 && barH >= 9.0) {
                const QString& baseTxt = n.labelBase;
                const QString& accTxt = n.labelAcc;

                int pxSize = std::clamp(int(std::min({ barW * 0.48, barH * 0.68, 15.0 * resScale })), 5, int(18 * resScale));
                labelFont.setPixelSize(pxSize);
                accFont.setPixelSize(std::max(pxSize, 5));

                QFontMetricsF fmBase(labelFont);
                QFontMetricsF fmAcc(accFont);
                qreal baseW = fmBase.horizontalAdvance(baseTxt);
                qreal accW = accTxt.isEmpty() ? 0.0 : fmAcc.horizontalAdvance(accTxt);
                qreal gap = accTxt.isEmpty() ? 0.0 : 0.4 * resScale;
                qreal totalW = baseW + gap + accW;

                while (totalW > barW - 1.0 && pxSize > 5) {
                    --pxSize;
                    labelFont.setPixelSize(pxSize);
                    accFont.setPixelSize(std::max(pxSize, 5));
                    fmBase = QFontMetricsF(labelFont);
                    fmAcc = QFontMetricsF(accFont);
                    baseW = fmBase.horizontalAdvance(baseTxt);
                    accW = accTxt.isEmpty() ? 0.0 : fmAcc.horizontalAdvance(accTxt);
                    gap = accTxt.isEmpty() ? 0.0 : 0.2 * resScale;
                    totalW = baseW + gap + accW;
                }

                const qreal availW = std::max(1.0, barW - 1.0);
                const qreal fitScaleX = (totalW > availW) ? (availW / totalW) : 1.0;
                if (fitScaleX >= 0.72) {
                    painter->setPen(contrastingTextColor(unlitFill));
                    const qreal textAreaH = std::min(barRect.height(), 26.0 * resScale);
                    const qreal textAreaTop = std::max(barRect.top(), barRect.bottom() - textAreaH);
                    const qreal centerX = barRect.center().x();
                    const qreal baseY = textAreaTop + (textAreaH + fmBase.ascent() - fmBase.descent()) * 0.5;

                    painter->save();
                    if (fitScaleX < 0.999) {
                        painter->translate(centerX, baseY);
                        painter->scale(fitScaleX, 1.0);
                        painter->translate(-centerX, -baseY);
                    }
                    const qreal startX = centerX - totalW * 0.5;
                    painter->setFont(labelFont);
                    painter->drawText(QPointF(startX, baseY), baseTxt);

                    if (!accTxt.isEmpty()) {
                        painter->setFont(accFont);
                        painter->drawText(QPointF(startX + baseW + gap, baseY - 0.5), accTxt);
                    }
                    painter->restore();
                }
            }
        }

        painter->restore();
    }

    void paintParticlesSnapshot(QPainter* painter,
                                const FrameParticleSnapshot& snap,
                                const std::unordered_map<int, int>& activeKeys) const
    {
        const float pScale = float(std::max(1.0, double(m_h) / 900.0));

        painter->save();
        painter->setClipRect(m_rollRect);

        // Effect 6: Estallido (compact, stubby double electric crown + radial aura + glowing hit-line bar)
        if (m_settings.particleEffect == 6) {
            constexpr int NUM_SPIKES = 11;
            constexpr double DEG_TO_RAD = 3.14159265358979323846 / 180.0;

            for (const EstallidoSnapshotItem& st : snap.estallidoItems) {
                auto krIt = m_keyRectByMidi.find(st.midi);
                if (krIt == m_keyRectByMidi.end()) {
                    continue;
                }
                const QRectF& kr = krIt->second;
                const float attack = std::clamp(1.0f - st.holdAge / 0.18f, 0.0f, 1.0f);
                const float alphaEnv = st.active
                    ? 1.0f
                    : std::clamp(1.0f - st.releaseAge / 0.28f, 0.0f, 1.0f);
                if (alphaEnv <= 0.01f) {
                    continue;
                }
                float amp = 0.88f + 0.55f * attack * attack;
                if (!st.active) {
                    amp *= (0.72f + 0.28f * alphaEnv);
                }

                const QColor handCol = st.isRight ? m_accentColor : m_leftHandColor;
                const qreal cx = kr.center().x();
                const qreal hitY = m_rollRect.bottom() - 1.0;
                const qreal keyW = kr.width();
                const qreal maxSpreadX = keyW * 0.72;

                // 1. Compact soft radial aura behind the crown
                const qreal auraR = keyW * 0.95 * (0.92 + 0.12 * double(amp));
                QRadialGradient rg(QPointF(cx, hitY), auraR);
                QColor c0 = handCol.lighter(130);
                c0.setAlpha(qRound(105.0f * alphaEnv));
                QColor c1 = handCol;
                c1.setAlpha(qRound(42.0f * alphaEnv));
                QColor c2 = handCol;
                c2.setAlpha(0);
                rg.setColorAt(0.0, c0);
                rg.setColorAt(0.5, c1);
                rg.setColorAt(1.0, c2);
                painter->setPen(Qt::NoPen);
                painter->setBrush(rg);
                painter->drawEllipse(QPointF(cx, hitY), auraR, auraR * 0.62);

                // 2. Compact, stubby double electric crown (11 spikes, tightly bounded to key width)
                auto buildCrown = [&](qreal scaleH, qreal baseSpread) -> QPolygonF {
                    QPolygonF poly;
                    poly.reserve(NUM_SPIKES * 2 + 2);
                    poly << QPointF(cx - keyW * baseSpread, hitY);

                    for (int i = 0; i < NUM_SPIKES; ++i) {
                        const double frac = double(i) / double(NUM_SPIKES - 1);
                        const double deg = 166.0 - frac * 152.0; // 166 -> 14 deg
                        const double rad = deg * DEG_TO_RAD;

                        const uint32_t h = uint32_t(st.midi * 73856093u) ^ uint32_t((i + 1) * 19349663u);
                        const float phase = float(h & 0x3FFu) * (6.2831853f / 1024.0f);
                        const float speed = 11.0f + float((h >> 10) & 0xFFu) * (10.0f / 255.0f);
                        const float flicker = 0.86f + 0.14f * std::sin(snap.estallidoTime * speed + phase);

                        const bool isMajor = (i % 2 == 0);
                        const qreal centerBoost = 0.80 + 0.32 * std::sin(rad);
                        const qreal tipR = keyW * (isMajor ? 1.12 : 0.68) * centerBoost
                            * double(amp) * scaleH * double(flicker);
                        const qreal tx = std::clamp(cx + std::cos(rad) * (keyW * baseSpread * 1.15),
                                                    cx - maxSpreadX, cx + maxSpreadX);
                        const qreal ty = hitY - std::sin(rad) * tipR;
                        poly << QPointF(tx, ty);

                        if (i + 1 < NUM_SPIKES) {
                            const double nextFrac = double(i + 1) / double(NUM_SPIKES - 1);
                            const double midDeg = 166.0 - ((frac + nextFrac) * 0.5) * 152.0;
                            const double midRad = midDeg * DEG_TO_RAD;
                            const qreal valleyR = keyW * 0.28 * double(amp) * scaleH;
                            const qreal vx = std::clamp(cx + std::cos(midRad) * (keyW * baseSpread * 0.85),
                                                        cx - maxSpreadX * 0.88, cx + maxSpreadX * 0.88);
                            const qreal vy = hitY - std::sin(midRad) * valleyR;
                            poly << QPointF(vx, vy);
                        }
                    }

                    poly << QPointF(cx + keyW * baseSpread, hitY);
                    return poly;
                };

                // Outer colored crown (compact height scale 0.48, spread 0.54)
                QColor outerCol = handCol;
                outerCol.setAlpha(qRound(225.0f * alphaEnv));
                painter->setPen(Qt::NoPen);
                painter->setBrush(outerCol);
                painter->drawPolygon(buildCrown(0.48, 0.54), Qt::WindingFill);

                // Inner white-hot crown (compact height scale 0.34, spread 0.48)
                QColor innerCol = mixColors(handCol, Qt::white, 0.78);
                innerCol.setAlpha(qRound(238.0f * alphaEnv));
                painter->setBrush(innerCol);
                painter->drawPolygon(buildCrown(0.34, 0.48), Qt::WindingFill);

                // 3. Crisp glowing edge bar along the key hit line
                const qreal barW = keyW * 0.98;
                const qreal barH = std::max(2.5, 3.0 * double(pScale));
                QColor edgeCol = mixColors(handCol, Qt::white, 0.65);
                edgeCol.setAlpha(qRound(245.0f * alphaEnv));
                painter->setBrush(edgeCol);
                painter->drawRoundedRect(QRectF(cx - barW * 0.5, hitY - barH + 1.0, barW, barH),
                                         barH * 0.45, barH * 0.45);
            }

            painter->restore();
            return;
        }

        // Continuous contact glow bar for Brillo (2)
        if (m_settings.particleEffect == 2) {
            for (const auto& [midi, handFlag] : activeKeys) {
                auto it = m_keyRectByMidi.find(midi);
                if (it == m_keyRectByMidi.end()) {
                    continue;
                }
                const QRectF& kr = it->second;
                const QColor baseCol = ((handFlag & KEY_ACTIVE_RIGHT) != 0) ? m_accentColor : m_leftHandColor;
                const qreal r = std::max(14.0 * pScale, kr.width() * 1.1);
                QRadialGradient rg(QPointF(kr.center().x(), m_rollRect.bottom()), r);
                QColor c0 = baseCol.lighter(155);
                c0.setAlpha(205);
                QColor c1 = baseCol;
                c1.setAlpha(95);
                QColor c2 = baseCol;
                c2.setAlpha(0);
                rg.setColorAt(0.0, c0);
                rg.setColorAt(0.45, c1);
                rg.setColorAt(1.0, c2);
                painter->setPen(Qt::NoPen);
                painter->setBrush(rg);
                painter->drawEllipse(QPointF(kr.center().x(), m_rollRect.bottom()), r, r * 0.72);
            }
        }

        for (const Particle& p : snap.aliveParticles) {
            const float t = p.age / p.life;
            const float invT = 1.0f - t;
            const QColor baseCol = p.isRight ? m_accentColor : m_leftHandColor;

            switch (p.kind) {
            case 1: {
                const QColor tailCol(baseCol.red(), baseCol.green(), baseCol.blue(), qRound(225 * invT));
                const QPointF pNow(p.x, p.y);
                const QPointF pPrev(p.x - p.vx * 0.028f, p.y - p.vy * 0.028f);
                painter->setPen(QPen(tailCol, p.size * 0.9f, Qt::SolidLine, Qt::RoundCap));
                painter->drawLine(pPrev, pNow);

                QColor core = baseCol.lighter(160);
                core.setAlpha(qRound(250 * invT));
                painter->setPen(Qt::NoPen);
                painter->setBrush(core);
                painter->drawEllipse(pNow, p.size * 0.65f, p.size * 0.65f);
                break;
            }
            case 2: {
                const float rad = p.size + (p.maxSize - p.size) * t;
                QRadialGradient rg(QPointF(p.x, p.y), rad);
                QColor c0 = baseCol.lighter(165);
                c0.setAlpha(qRound(175 * invT * invT));
                QColor c1 = baseCol;
                c1.setAlpha(0);
                rg.setColorAt(0.0, c0);
                rg.setColorAt(1.0, c1);
                painter->setPen(Qt::NoPen);
                painter->setBrush(rg);
                painter->drawEllipse(QPointF(p.x, p.y), rad, rad * 0.72f);
                break;
            }
            case 3: {
                const float rad = p.size + (p.maxSize - p.size) * t;
                QColor c = baseCol.lighter(115);
                c.setAlpha(qRound(68 * invT * (0.4f + 0.6f * std::min(1.0f, t * 4.0f))));
                painter->setPen(Qt::NoPen);
                painter->setBrush(c);
                painter->drawEllipse(QPointF(p.x, p.y), rad, rad);
                break;
            }
            case 4: {
                const float easeOut = 1.0f - invT * invT;
                const float rad = p.size + (p.maxSize - p.size) * easeOut;
                QColor ringCol = baseCol.lighter(135);
                ringCol.setAlpha(qRound(185 * invT));
                painter->setPen(QPen(ringCol, std::max(1.1f * pScale, 2.0f * pScale * invT)));
                painter->setBrush(Qt::NoBrush);
                painter->drawEllipse(QPointF(p.x, p.y), rad, rad * 0.52f);
                break;
            }
            case 5: {
                const float twinkle = 0.7f + 0.3f * std::sin(p.age * 16.0f + p.phase);
                QColor halo = baseCol;
                halo.setAlpha(qRound(115 * invT * twinkle));
                painter->setPen(Qt::NoPen);
                painter->setBrush(halo);
                painter->drawEllipse(QPointF(p.x, p.y), p.size * 2.1f, p.size * 2.1f);

                QColor core = baseCol.lighter(170);
                core.setAlpha(qRound(245 * invT * twinkle));
                painter->setBrush(core);
                painter->drawEllipse(QPointF(p.x, p.y), p.size * 0.78f, p.size * 0.78f);
                break;
            }
            default:
                break;
            }
        }

        painter->restore();
    }

    void renderKeyboardKeys(QPainter* painter,
                            const QRectF& kbRect,
                            bool useFlats,
                            const std::unordered_map<int, int>* activeKeys) const
    {
        const qreal resScale = std::max(1.0, double(std::min(m_w, m_h)) / 1080.0);

        QFont cFont;
        if (!m_settings.uiFontFamily.isEmpty()) {
            cFont.setFamily(m_settings.uiFontFamily);
        }
        cFont.setPixelSize(std::max(9, qRound(10.0 * resScale)));

        QFont keyFont(QStringLiteral("Poppins"));
        keyFont.setBold(true);
        QFont keyAccFont(QStringLiteral("Leland Text"));

        static const char* const WHITE_SOLF[12] = {
            "Do", "", "Re", "", "Mi", "Fa", "", "Sol", "", "La", "", "Si"
        };
        static const char* const WHITE_ENG[12] = {
            "C", "", "D", "", "E", "F", "", "G", "", "A", "", "B"
        };
        static const char* const BLACK_SOLF_SHARP[12] = {
            "", "Do", "", "Re", "", "", "Fa", "", "Sol", "", "La", ""
        };
        static const char* const BLACK_SOLF_FLAT[12] = {
            "", "Re", "", "Mi", "", "", "Sol", "", "La", "", "Si", ""
        };
        static const char* const BLACK_ENG_SHARP[12] = {
            "", "C", "", "D", "", "", "F", "", "G", "", "A", ""
        };
        static const char* const BLACK_ENG_FLAT[12] = {
            "", "D", "", "E", "", "", "G", "", "A", "", "B", ""
        };

        const qreal yOff = kbRect.top() - m_keyboardRect.top();
        const qreal xOff = kbRect.left() - m_keyboardRect.left();

        // White keys (all when building base cache; only active keys when over-painting)
        for (const KeyGeometry& kg : m_keys) {
            if (kg.isBlack) {
                continue;
            }
            int flags = 0;
            if (activeKeys) {
                const auto it = activeKeys->find(kg.midi);
                if (it == activeKeys->end() || it->second == 0) {
                    continue;
                }
                flags = it->second;
            }

            const QRectF r = kg.rect.translated(xOff, yOff);
            QColor fill = Qt::white;
            if (flags & KEY_ACTIVE_RIGHT) {
                fill = mixColors(Qt::white, m_accentColor, 0.78);
            } else if (flags & KEY_ACTIVE_LEFT) {
                fill = mixColors(Qt::white, m_leftHandColor, 0.76);
            }

            painter->setPen(QPen(QColor(60, 60, 64), 0.75 * resScale));
            painter->setBrush(fill);
            painter->drawRoundedRect(r.adjusted(0.0, 0.0, -0.5, -1.0), 1.5 * resScale, 1.5 * resScale);

            const int pc = ((kg.midi % 12) + 12) % 12;
            if (m_settings.showKeyLabels) {
                int pxSize = std::clamp(int(std::min(r.width() * 0.42, 13.5 * resScale)), 5, int(16 * resScale));
                keyFont.setPixelSize(pxSize);
                QFontMetricsF fm(keyFont);
                const QString baseLbl = QString::fromLatin1(m_useEnglish ? WHITE_ENG[pc] : WHITE_SOLF[pc]);
                QString lbl = baseLbl;
                if (pc == 0) {
                    const int octave = (kg.midi / 12) - 1;
                    const QString withOct = QStringLiteral("%1%2").arg(baseLbl).arg(octave);
                    if (fm.horizontalAdvance(withOct) <= r.width() - 1.5) {
                        lbl = withOct;
                    }
                }
                qreal lblW = fm.horizontalAdvance(lbl);
                while (lblW > r.width() - 1.0 && pxSize > 5) {
                    --pxSize;
                    keyFont.setPixelSize(pxSize);
                    fm = QFontMetricsF(keyFont);
                    lblW = fm.horizontalAdvance(lbl);
                }
                const qreal availW = std::max(1.0, r.width() - 1.0);
                const qreal fitScaleX = (lblW > availW) ? (availW / lblW) : 1.0;
                if (r.width() >= 7.5 && fitScaleX >= 0.70) {
                    painter->setFont(keyFont);
                    const QColor txtColor = flags ? contrastingTextColor(fill)
                        : (pc == 0 ? QColor(52, 56, 64) : QColor(102, 108, 118));
                    painter->setPen(txtColor);
                    const QRectF txtRect = r.adjusted(0.0, 0.0, 0.0, -4.0 * resScale);
                    if (fitScaleX < 0.999) {
                        painter->save();
                        const qreal cx = txtRect.center().x();
                        const qreal by = txtRect.bottom();
                        painter->translate(cx, by);
                        painter->scale(fitScaleX, 1.0);
                        painter->translate(-cx, -by);
                        painter->drawText(txtRect, Qt::AlignHCenter | Qt::AlignBottom, lbl);
                        painter->restore();
                    } else {
                        painter->drawText(txtRect, Qt::AlignHCenter | Qt::AlignBottom, lbl);
                    }
                }
            } else if (pc == 0 && r.width() >= 12.0) {
                const int octave = (kg.midi / 12) - 1;
                painter->setFont(cFont);
                painter->setPen(flags ? contrastingTextColor(fill) : QColor(110, 114, 120));
                const QString lbl = m_useEnglish ? QStringLiteral("C%1").arg(octave) : QStringLiteral("Do%1").arg(octave);
                painter->drawText(r.adjusted(0.0, 0.0, 0.0, -4.0 * resScale), Qt::AlignHCenter | Qt::AlignBottom, lbl);
            }
        }

        // Black keys: all when building base cache; when over-painting, only active black keys
        // or black keys adjacent to an active white key (so they stay crisply on top).
        const QColor blackTopBase(78, 78, 78);
        const QColor blackBottomBase(56, 56, 58);

        for (const KeyGeometry& kg : m_keys) {
            if (!kg.isBlack) {
                continue;
            }
            int flags = 0;
            if (activeKeys) {
                const auto it = activeKeys->find(kg.midi);
                const bool selfActive = (it != activeKeys->end() && it->second != 0);
                const bool leftAdj = activeKeys->find(kg.midi - 1) != activeKeys->end();
                const bool rightAdj = activeKeys->find(kg.midi + 1) != activeKeys->end();
                if (!selfActive && !leftAdj && !rightAdj) {
                    continue;
                }
                if (selfActive) {
                    flags = it->second;
                }
            }

            const QRectF r = kg.rect.translated(xOff, yOff);
            QColor topFill = blackTopBase;
            QColor botFill = blackBottomBase;
            if (flags & KEY_ACTIVE_RIGHT) {
                topFill = mixColors(blackTopBase, m_accentColor, 0.88);
                botFill = mixColors(blackBottomBase, m_accentColor, 0.88);
            } else if (flags & KEY_ACTIVE_LEFT) {
                topFill = mixColors(blackTopBase, m_leftHandColor, 0.88);
                botFill = mixColors(blackBottomBase, m_leftHandColor, 0.88);
            }

            const qreal lipH = std::max(4.0 * resScale, r.height() * 0.14);
            const QRectF topRect(r.left(), r.top(), r.width(), r.height() - lipH);

            painter->setPen(QPen(QColor(22, 22, 25), 0.8 * resScale));
            painter->setBrush(botFill);
            painter->drawRoundedRect(r, 1.5 * resScale, 1.5 * resScale);

            painter->setPen(Qt::NoPen);
            painter->setBrush(topFill);
            painter->drawRoundedRect(topRect.adjusted(0.8 * resScale, 0.6 * resScale, -0.8 * resScale, 0.0),
                                     1.0 * resScale, 1.0 * resScale);

            if (m_settings.showKeyLabels && topRect.width() >= 7.0) {
                const int pc = ((kg.midi % 12) + 12) % 12;
                const char* const* sharpTbl = m_useEnglish ? BLACK_ENG_SHARP : BLACK_SOLF_SHARP;
                const char* const* flatTbl = m_useEnglish ? BLACK_ENG_FLAT : BLACK_SOLF_FLAT;

                const QString sharpBase = QString::fromLatin1(sharpTbl[pc]);
                const QString flatBase = QString::fromLatin1(flatTbl[pc]);
                const QString sharpAcc = QStringLiteral(u"\u266F");
                const QString flatAcc = QStringLiteral(u"\u266D");

                const QString topBase = useFlats ? flatBase : sharpBase;
                const QString topAcc = useFlats ? flatAcc : sharpAcc;
                const QString botBase = useFlats ? sharpBase : flatBase;
                const QString botAcc = useFlats ? sharpAcc : flatAcc;

                const bool drawBoth = topRect.height() >= 24.0 * resScale;
                const qreal maxPx = drawBoth
                    ? std::min(topRect.width() * 0.44, 11.0 * resScale)
                    : std::min(topRect.width() * 0.46, 12.0 * resScale);
                int pxSize = std::clamp(int(maxPx), 5, int(13 * resScale));

                auto measureLabel = [&](const QString& b, const QString& a, int sz, qreal gap,
                                        qreal& outBW, qreal& outAW, qreal& outTW) {
                    keyFont.setPixelSize(sz);
                    keyAccFont.setPixelSize(std::max(sz, 5));
                    QFontMetricsF fmB(keyFont);
                    QFontMetricsF fmA(keyAccFont);
                    outBW = fmB.horizontalAdvance(b);
                    outAW = fmA.horizontalAdvance(a);
                    outTW = outBW + gap + outAW;
                };

                qreal topBW = 0, topAW = 0, topTW = 0;
                qreal botBW = 0, botAW = 0, botTW = 0;
                qreal gap = 0.25 * resScale;
                measureLabel(topBase, topAcc, pxSize, gap, topBW, topAW, topTW);
                measureLabel(botBase, botAcc, pxSize, gap, botBW, botAW, botTW);

                while (std::max(topTW, botTW) > topRect.width() - 0.8 && pxSize > 4) {
                    --pxSize;
                    gap = 0.1 * resScale;
                    measureLabel(topBase, topAcc, pxSize, gap, topBW, topAW, topTW);
                    measureLabel(botBase, botAcc, pxSize, gap, botBW, botAW, botTW);
                }

                const qreal availW = std::max(1.0, topRect.width() - 0.8);
                const qreal fitTop = (topTW > availW) ? (availW / topTW) : 1.0;
                const qreal fitBot = (botTW > availW) ? (availW / botTW) : 1.0;

                if (fitTop >= 0.68) {
                    const QColor primaryCol = contrastingTextColor(topFill);
                    QColor secondaryCol = primaryCol;
                    secondaryCol.setAlpha(200);

                    keyFont.setPixelSize(pxSize);
                    keyAccFont.setPixelSize(std::max(pxSize, 5));

                    auto drawPair = [&](const QString& b, const QString& a, qreal bW, qreal tW,
                                        qreal fitX, qreal baseY, const QColor& col) {
                        if (fitX < 0.68) {
                            return;
                        }
                        painter->save();
                        const qreal centerX = topRect.center().x();
                        if (fitX < 0.999) {
                            painter->translate(centerX, baseY);
                            painter->scale(fitX, 1.0);
                            painter->translate(-centerX, -baseY);
                        }
                        painter->setPen(col);
                        const qreal startX = centerX - tW * 0.5;
                        painter->setFont(keyFont);
                        painter->drawText(QPointF(startX, baseY), b);
                        painter->setFont(keyAccFont);
                        painter->drawText(QPointF(startX + bW + gap, baseY - 0.4), a);
                        painter->restore();
                    };

                    if (drawBoth && fitBot >= 0.68) {
                        const qreal lineStep = std::clamp(topRect.height() * 0.34, double(pxSize + 2.0), 16.0 * resScale);
                        const qreal botY = topRect.bottom() - 3.5 * resScale;
                        const qreal topY = botY - lineStep;
                        drawPair(topBase, topAcc, topBW, topTW, fitTop, topY, primaryCol);
                        drawPair(botBase, botAcc, botBW, botTW, fitBot, botY, secondaryCol);
                    } else {
                        drawPair(topBase, topAcc, topBW, topTW, fitTop, topRect.bottom() - 4.0 * resScale, primaryCol);
                    }
                }
            }
        }
    }

    void buildKeyboardBaseCache()
    {
        const int kbW = std::max(1, int(std::ceil(m_keyboardRect.width())));
        const int kbH = std::max(1, int(std::ceil(m_keyboardRect.height())));
        const QRectF localRect(0.0, 0.0, m_keyboardRect.width(), m_keyboardRect.height());

        auto renderVariant = [&](bool useFlats) -> QImage {
            QImage img(kbW, kbH, QImage::Format_RGB888);
            img.fill(QColor(36, 36, 39));
            QPainter qp(&img);
            qp.setRenderHint(QPainter::Antialiasing, true);
            qp.setRenderHint(QPainter::TextAntialiasing, true);
            renderKeyboardKeys(&qp, localRect, useFlats, nullptr);
            return img;
        };

        m_kbBaseSharp = renderVariant(false);
        m_kbBaseFlat = renderVariant(true);
    }

    void paintKeyboard(QPainter* painter, double nowMs, const std::unordered_map<int, int>& activeKeys) const
    {
        painter->save();
        painter->setClipRect(m_keyboardRect);

        const bool useFlats = (activeKeyAtMs(m_snap.keyChanges, std::max(0.0, nowMs)) < 0);
        const QImage& baseImg = useFlats ? m_kbBaseFlat : m_kbBaseSharp;
        if (!baseImg.isNull()) {
            painter->drawImage(m_keyboardRect.topLeft(), baseImg);
            if (!activeKeys.empty()) {
                renderKeyboardKeys(painter, m_keyboardRect, useFlats, &activeKeys);
            }
        } else {
            painter->fillRect(m_keyboardRect, QColor(36, 36, 39));
            renderKeyboardKeys(painter, m_keyboardRect, useFlats, nullptr);
            if (!activeKeys.empty()) {
                renderKeyboardKeys(painter, m_keyboardRect, useFlats, &activeKeys);
            }
        }

        painter->restore();
    }

    VideoExportSettings m_settings;
    const ScoreSnapshot& m_snap;

    int m_w = 1920;
    int m_h = 1080;
    int m_scoreH = 0;
    int m_rollTop = 0;
    int m_rollH = 0;

    QRectF m_rollRect;
    QRectF m_keyboardRect;

    QColor m_accentColor;
    QColor m_cursorColor;
    QColor m_rollBg;
    QColor m_rollStroke;
    QColor m_rollFont;
    QColor m_leftHandColor;
    QColor m_scoreHighlightRight;
    QColor m_scoreHighlightLeft;
    QColor m_scoreBg;
    bool m_rollIsDark = true;
    bool m_useEnglish = false;

    int m_visMinMidi = 36;
    int m_visMaxMidi = 84;
    std::vector<KeyGeometry> m_keys;
    std::unordered_map<int, QRectF> m_keyRectByMidi;

    struct EstallidoState {
        bool active = false;
        bool isRight = true;
        float holdAge = 0.0f;
        float releaseAge = 0.0f;
    };

    std::vector<Particle> m_particles;
    std::unordered_map<int, int> m_prevActiveKeys;
    std::unordered_map<int, EstallidoState> m_estallidoKeys;
    float m_estallidoTime = 0.0f;
    size_t m_particleCursor = 0;
    double m_emitAccum = 0.0;
    std::mt19937 m_rng { 1337u };

public:
    void ensureBlockCached(double songMs)
    {
        if (m_scoreH <= 0 || !m_snap.isMeasureBlockMode || m_measureBlocks.empty()) {
            return;
        }
        const MeasureBlock blk = sampleMeasureBlock(std::max(0.0, songMs));
        if (m_cachedBlockValid && m_cachedBlockStartMs == blk.startMs && m_cachedBlockEndMs == blk.endMs) {
            return;
        }
        if (m_cachedBlockImage.size() != QSize(m_w, m_scoreH)) {
            m_cachedBlockImage = QImage(m_w, m_scoreH, QImage::Format_RGB888);
        }
        m_cachedBlockImage.fill(m_scoreBg);
        const double drawSpanLogW = std::max(1.0, blk.rightX - blk.camLogX);
        const double blkLogH = std::max(1.0, blk.botY - blk.topY);
        const double sideMarginPx = std::max(24.0, double(m_w) * 0.03);
        const double fitScaleX = std::max(0.01, double(m_w - sideMarginPx * 2.0) / drawSpanLogW);
        const double fitScaleY = double(m_scoreH) / blkLogH;
        const double scale = std::min(fitScaleX, fitScaleY);
        const double blockPxW = std::floor(drawSpanLogW * scale);
        const double blockPxH = std::ceil(blkLogH * scale);
        const double padScrX = std::max(sideMarginPx, std::floor((double(m_w) - blockPxW) * 0.5));
        const double padScrY = std::max(0.0, std::floor((double(m_scoreH) - blockPxH) * 0.5));
        const double clipW = std::min(double(m_w) - sideMarginPx - padScrX, blockPxW);
        const double stripScale = m_snap.continuousScale;
        const double zoomRatio = scale / stripScale;
        const double camPixelX = (blk.camLogX - m_snap.stripLogicalStartX) * scale;
        const double tileTopOffY = (m_snap.bandTopY - blk.topY) * scale;
        const double tileDstH = m_snap.bandHeight * scale;

        QPainter qp(&m_cachedBlockImage);
        qp.setRenderHint(QPainter::SmoothPixmapTransform, true);
        qp.setClipRect(QRectF(padScrX, padScrY, clipW, std::min(double(m_scoreH) - padScrY, blockPxH)));
        for (const ContinuousTile& tile : m_snap.continuousTiles) {
            const double dstLeft = padScrX + double(tile.pixelStartX) * zoomRatio - camPixelX;
            const double dstW = double(tile.outputWidth) * zoomRatio;
            if (dstLeft + dstW < padScrX - 2.0 || dstLeft > padScrX + clipW + 2.0) {
                continue;
            }
            qp.drawImage(QRectF(dstLeft, padScrY + tileTopOffY, dstW, tileDstH), tile.image);
        }
        m_cachedBlockStartMs = blk.startMs;
        m_cachedBlockEndMs = blk.endMs;
        m_cachedBlockValid = true;
    }

private:
    double m_camStepMs = 50.0;
    std::vector<double> m_camTrack;
    std::vector<MeasureBlock> m_measureBlocks;
    bool m_cachedBlockValid = false;
    double m_cachedBlockStartMs = -1.0;
    double m_cachedBlockEndMs = -1.0;
    QImage m_cachedBlockImage;

    QImage m_kbBaseSharp;
    QImage m_kbBaseFlat;
};

static int qualityValueForCodec(int codecIndex, int qualityIndex)
{
    const int q = std::clamp(qualityIndex, 0, 2);
    if (codecIndex == 0) { // H.264: Media=25, Alta=21, Maxima=17
        static constexpr int TBL[3] = { 25, 21, 17 };
        return TBL[q];
    }
    if (codecIndex == 2) { // AV1: Media=34, Alta=28, Maxima=22
        static constexpr int TBL[3] = { 34, 28, 22 };
        return TBL[q];
    }
    // H.265 / HEVC (default): Media=27, Alta=23, Maxima=19
    static constexpr int TBL[3] = { 27, 23, 19 };
    return TBL[q];
}

static QStringList buildFfmpegArgs(const VideoExportSettings& s,
                                   const QString& tempAudioPath,
                                   double totalVideoSec,
                                   const QString& encoderName)
{
    QStringList args;
    args << QStringLiteral("-y")
         << QStringLiteral("-hide_banner")
         << QStringLiteral("-loglevel") << QStringLiteral("error")
         << QStringLiteral("-f") << QStringLiteral("rawvideo")
         << QStringLiteral("-pix_fmt") << QStringLiteral("nv12")
         << QStringLiteral("-s") << QStringLiteral("%1x%2").arg(s.width).arg(s.height)
         << QStringLiteral("-r") << QString::number(s.fps)
         << QStringLiteral("-i") << QStringLiteral("pipe:0");

    const bool hasAudio = !tempAudioPath.isEmpty() && QFileInfo::exists(tempAudioPath);
    if (hasAudio) {
        args << QStringLiteral("-i") << tempAudioPath;
    }

    const int qVal = qualityValueForCodec(s.codecIndex, s.qualityIndex);
    const bool isMp4 = (s.containerIndex == 0);

    // ---- H.265 / HEVC encoders ----
    if (encoderName == QStringLiteral("hevc_nvenc")) {
        args << QStringLiteral("-c:v") << QStringLiteral("hevc_nvenc")
             << QStringLiteral("-preset") << QStringLiteral("p4")
             << QStringLiteral("-rc") << QStringLiteral("vbr")
             << QStringLiteral("-cq") << QString::number(qVal)
             << QStringLiteral("-b:v") << QStringLiteral("0")
             << QStringLiteral("-maxrate") << QStringLiteral("12M")
             << QStringLiteral("-bufsize") << QStringLiteral("24M")
             << QStringLiteral("-spatial-aq") << QStringLiteral("1")
             << QStringLiteral("-aq-strength") << QStringLiteral("8")
             << QStringLiteral("-profile:v") << QStringLiteral("main");
        if (isMp4) {
            args << QStringLiteral("-tag:v") << QStringLiteral("hvc1");
        }
    } else if (encoderName == QStringLiteral("hevc_amf")) {
        args << QStringLiteral("-c:v") << QStringLiteral("hevc_amf")
             << QStringLiteral("-quality") << QStringLiteral("quality")
             << QStringLiteral("-rc") << QStringLiteral("cqp")
             << QStringLiteral("-qp_i") << QString::number(qVal)
             << QStringLiteral("-qp_p") << QString::number(qVal)
             << QStringLiteral("-profile:v") << QStringLiteral("main");
        if (isMp4) {
            args << QStringLiteral("-tag:v") << QStringLiteral("hvc1");
        }
    } else if (encoderName == QStringLiteral("hevc_qsv")) {
        args << QStringLiteral("-c:v") << QStringLiteral("hevc_qsv")
             << QStringLiteral("-preset") << QStringLiteral("medium")
             << QStringLiteral("-global_quality") << QString::number(qVal)
             << QStringLiteral("-profile:v") << QStringLiteral("main");
        if (isMp4) {
            args << QStringLiteral("-tag:v") << QStringLiteral("hvc1");
        }
    } else if (encoderName == QStringLiteral("libx265")) {
        args << QStringLiteral("-c:v") << QStringLiteral("libx265")
             << QStringLiteral("-preset") << QStringLiteral("medium")
             << QStringLiteral("-crf") << QString::number(qVal);
        if (isMp4) {
            args << QStringLiteral("-tag:v") << QStringLiteral("hvc1");
        }
    // ---- H.264 encoders ----
    } else if (encoderName == QStringLiteral("h264_nvenc")) {
        args << QStringLiteral("-c:v") << QStringLiteral("h264_nvenc")
             << QStringLiteral("-preset") << QStringLiteral("p4")
             << QStringLiteral("-rc") << QStringLiteral("vbr")
             << QStringLiteral("-cq") << QString::number(qVal)
             << QStringLiteral("-b:v") << QStringLiteral("0")
             << QStringLiteral("-maxrate") << QStringLiteral("16M")
             << QStringLiteral("-bufsize") << QStringLiteral("32M")
             << QStringLiteral("-spatial-aq") << QStringLiteral("1")
             << QStringLiteral("-aq-strength") << QStringLiteral("8")
             << QStringLiteral("-profile:v") << QStringLiteral("high");
    } else if (encoderName == QStringLiteral("h264_amf")) {
        args << QStringLiteral("-c:v") << QStringLiteral("h264_amf")
             << QStringLiteral("-quality") << QStringLiteral("quality")
             << QStringLiteral("-rc") << QStringLiteral("cqp")
             << QStringLiteral("-qp_i") << QString::number(qVal)
             << QStringLiteral("-qp_p") << QString::number(qVal)
             << QStringLiteral("-profile:v") << QStringLiteral("high");
    } else if (encoderName == QStringLiteral("h264_qsv")) {
        args << QStringLiteral("-c:v") << QStringLiteral("h264_qsv")
             << QStringLiteral("-preset") << QStringLiteral("medium")
             << QStringLiteral("-global_quality") << QString::number(qVal)
             << QStringLiteral("-profile:v") << QStringLiteral("high");
    // ---- AV1 encoders ----
    } else if (encoderName == QStringLiteral("av1_nvenc")) {
        args << QStringLiteral("-c:v") << QStringLiteral("av1_nvenc")
             << QStringLiteral("-preset") << QStringLiteral("p6")
             << QStringLiteral("-rc") << QStringLiteral("vbr")
             << QStringLiteral("-cq") << QString::number(qVal)
             << QStringLiteral("-b:v") << QStringLiteral("0")
             << QStringLiteral("-maxrate") << QStringLiteral("10M")
             << QStringLiteral("-bufsize") << QStringLiteral("20M");
    } else if (encoderName == QStringLiteral("av1_amf")) {
        args << QStringLiteral("-c:v") << QStringLiteral("av1_amf")
             << QStringLiteral("-quality") << QStringLiteral("quality")
             << QStringLiteral("-rc") << QStringLiteral("cqp")
             << QStringLiteral("-qp_i") << QString::number(qVal)
             << QStringLiteral("-qp_p") << QString::number(qVal);
    } else if (encoderName == QStringLiteral("av1_qsv")) {
        args << QStringLiteral("-c:v") << QStringLiteral("av1_qsv")
             << QStringLiteral("-preset") << QStringLiteral("medium")
             << QStringLiteral("-global_quality") << QString::number(qVal);
    } else if (encoderName == QStringLiteral("libsvtav1")) {
        args << QStringLiteral("-c:v") << QStringLiteral("libsvtav1")
             << QStringLiteral("-preset") << QStringLiteral("6")
             << QStringLiteral("-crf") << QString::number(qVal);
    } else {
        // libx264 default fallback
        args << QStringLiteral("-c:v") << QStringLiteral("libx264")
             << QStringLiteral("-preset") << QStringLiteral("medium")
             << QStringLiteral("-crf") << QString::number(qVal)
             << QStringLiteral("-profile:v") << QStringLiteral("high");
    }

    args << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p");

    if (hasAudio) {
        const int leadInMs = std::max(0, qRound(s.leadInSeconds * 1000.0));
        QString af;
        if (leadInMs > 0) {
            af = QStringLiteral("adelay=%1|%1,apad=whole_dur=%2")
                .arg(leadInMs)
                .arg(QString::number(totalVideoSec, 'f', 3));
        } else {
            af = QStringLiteral("apad=whole_dur=%1")
                .arg(QString::number(totalVideoSec, 'f', 3));
        }
        args << QStringLiteral("-af") << af
             << QStringLiteral("-c:a") << QStringLiteral("aac")
             << QStringLiteral("-b:a") << QStringLiteral("256k")
             << QStringLiteral("-shortest");
    }

    if (isMp4) {
        args << QStringLiteral("-movflags") << QStringLiteral("+faststart");
    }
    args << s.outputPath;
    return args;
}

static bool probeEncoderWorks(const QString& ffmpegPath, const QString& encoder)
{
    QProcess proc;
    QStringList args;
    args << QStringLiteral("-hide_banner")
         << QStringLiteral("-loglevel") << QStringLiteral("error")
         << QStringLiteral("-f") << QStringLiteral("lavfi")
         << QStringLiteral("-i") << QStringLiteral("color=c=black:s=256x256:d=0.05")
         << QStringLiteral("-frames:v") << QStringLiteral("1")
         << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p")
         << QStringLiteral("-c:v") << encoder
         << QStringLiteral("-f") << QStringLiteral("null")
         << QStringLiteral("-");
    proc.start(ffmpegPath, args);
    if (!proc.waitForStarted(2000)) {
        return false;
    }
    if (!proc.waitForFinished(3500)) {
        proc.kill();
        proc.waitForFinished(500);
        return false;
    }
    return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}

} // namespace mu::notation::videoexport_detail

namespace mu::notation {

using namespace videoexport_detail;

VideoExporter::VideoExporter(QObject* parent)
    : QObject(parent)
{
}

VideoExporter::~VideoExporter()
{
    cancel();
    stopWorkerThread();
    cleanupTempAudio();
}

QString VideoExporter::findFfmpeg()
{
    const QString appDir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
    const QStringList candidates = {
        QDir(appDir).filePath(QStringLiteral("ffmpeg.exe")),
        QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
        QStringLiteral("C:/ffmpeg/bin/ffmpeg.exe"),
        QStringLiteral("C:/Program Files/ffmpeg/bin/ffmpeg.exe")
    };
#else
    const QStringList candidates = {
        QDir(appDir).filePath(QStringLiteral("ffmpeg")),
        QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
        QStringLiteral("/usr/bin/ffmpeg"),
        QStringLiteral("/usr/local/bin/ffmpeg")
    };
#endif

    for (const QString& c : candidates) {
        if (!c.isEmpty() && QFileInfo::exists(c) && QFileInfo(c).isFile()) {
            return QDir::toNativeSeparators(QFileInfo(c).absoluteFilePath());
        }
    }
    return QString();
}

FfmpegCapabilities VideoExporter::probeCapabilities(const QString& ffmpegPath)
{
    FfmpegCapabilities caps;
    if (ffmpegPath.isEmpty()) {
        return caps;
    }
    const QFileInfo fi(ffmpegPath);
    if (!fi.exists() || !fi.isFile()) {
        return caps;
    }

    const QString absPath = fi.absoluteFilePath();
    const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    const qint64 fileSize = fi.size();

    static std::mutex s_probeCacheMtx;
    static QString s_cachedPath;
    static qint64 s_cachedMtime = -1;
    static qint64 s_cachedSize = -1;
    static FfmpegCapabilities s_cachedCaps;

    {
        std::lock_guard<std::mutex> lk(s_probeCacheMtx);
        if (s_cachedCaps.found && s_cachedPath == absPath
            && s_cachedMtime == mtimeMs && s_cachedSize == fileSize) {
            return s_cachedCaps;
        }
    }

    QProcess proc;
    proc.start(ffmpegPath, { QStringLiteral("-hide_banner"), QStringLiteral("-encoders") });
    if (!proc.waitForStarted(2500) || !proc.waitForFinished(3500)) {
        proc.kill();
        proc.waitForFinished(500);
        return caps;
    }

    caps.found = true;
    const QString out = QString::fromUtf8(proc.readAllStandardOutput());

    caps.hasLibx264 = out.contains(QStringLiteral("libx264"));
    caps.hasLibx265 = out.contains(QStringLiteral("libx265"));
    caps.hasLibsvtav1 = out.contains(QStringLiteral("libsvtav1"));

    auto findWorkingGpu = [&](const QStringList& candidates) -> QString {
        for (const QString& enc : candidates) {
            if (out.contains(enc) && probeEncoderWorks(ffmpegPath, enc)) {
                return enc;
            }
        }
        return QString();
    };

    caps.h264Gpu = findWorkingGpu({
        QStringLiteral("h264_nvenc"),
        QStringLiteral("h264_amf"),
        QStringLiteral("h264_qsv")
    });
    caps.hevcGpu = findWorkingGpu({
        QStringLiteral("hevc_nvenc"),
        QStringLiteral("hevc_amf"),
        QStringLiteral("hevc_qsv")
    });
    caps.av1Gpu = findWorkingGpu({
        QStringLiteral("av1_nvenc"),
        QStringLiteral("av1_amf"),
        QStringLiteral("av1_qsv")
    });

    {
        std::lock_guard<std::mutex> lk(s_probeCacheMtx);
        s_cachedPath = absPath;
        s_cachedMtime = mtimeMs;
        s_cachedSize = fileSize;
        s_cachedCaps = caps;
    }

    return caps;
}

QString VideoExporter::cpuEncoderForCodec(int codecIndex)
{
    if (codecIndex == 0) {
        return QStringLiteral("libx264");
    }
    if (codecIndex == 2) {
        return QStringLiteral("libsvtav1");
    }
    return QStringLiteral("libx265");
}

QString VideoExporter::resolveEncoder(const FfmpegCapabilities& caps, int codecIndex, int encoderMode, bool* isGpuOut)
{
    QString gpuEnc;
    if (codecIndex == 0) {
        gpuEnc = caps.h264Gpu;
    } else if (codecIndex == 2) {
        gpuEnc = caps.av1Gpu;
    } else {
        gpuEnc = caps.hevcGpu;
    }

    const QString cpuEnc = cpuEncoderForCodec(codecIndex);
    const bool hasCpu = (codecIndex == 0) ? caps.hasLibx264
        : (codecIndex == 2 ? caps.hasLibsvtav1 : caps.hasLibx265);

    if (encoderMode == 1) { // Solo GPU
        if (isGpuOut) {
            *isGpuOut = !gpuEnc.isEmpty();
        }
        return gpuEnc;
    }
    if (encoderMode == 2) { // Solo CPU
        if (isGpuOut) {
            *isGpuOut = false;
        }
        return hasCpu ? cpuEnc : QString();
    }

    // Auto (GPU / CPU)
    if (!gpuEnc.isEmpty()) {
        if (isGpuOut) {
            *isGpuOut = true;
        }
        return gpuEnc;
    }
    if (isGpuOut) {
        *isGpuOut = false;
    }
    return hasCpu ? cpuEnc : QStringLiteral("libx264");
}

QString VideoExporter::detectGpuEncoder(const QString& ffmpegPath)
{
    const FfmpegCapabilities caps = probeCapabilities(ffmpegPath);
    if (!caps.hevcGpu.isEmpty()) {
        return caps.hevcGpu;
    }
    return caps.h264Gpu;
}

bool VideoExporter::isRunning() const
{
    return m_running.load();
}

void VideoExporter::cancel()
{
    if (m_cancelFlag) {
        m_cancelFlag->store(true);
    }
}

void VideoExporter::cleanupTempAudio()
{
    if (!m_tempAudioPath.isEmpty()) {
        QFile::remove(m_tempAudioPath);
        m_tempAudioPath.clear();
    }
}

void VideoExporter::stopWorkerThread()
{
    if (m_workerThread) {
        if (m_workerThread->isRunning()) {
            // Worker polls cancelFlag every ~100ms and aborts ffmpeg, so unbounded wait() is fast and prevents UAF.
            m_workerThread->wait();
        }
        delete m_workerThread;
        m_workerThread = nullptr;
    }
}

void VideoExporter::startExport(INotationPtr notation,
                                project::INotationWritersRegister* writers,
                                engraving::rendering::IScoreRenderer* renderer,
                                const VideoExportSettings& settings,
                                playback::IPlaybackController* playbackController)
{
    if (m_running.load()) {
        return;
    }

    stopWorkerThread();
    cleanupTempAudio();

    if (!notation || !notation->elements()) {
        emit finished(false, reTr("No score is currently open.", "No hay ninguna partitura abierta."));
        return;
    }
    mu::engraving::Score* score = notation->elements()->msScore();
    if (!score || score->nstaves() == 0) {
        emit finished(false, reTr("The score has no staves to export.", "La partitura no contiene pentagramas para exportar."));
        return;
    }
    if (settings.ffmpegPath.isEmpty() || !QFileInfo::exists(settings.ffmpegPath)) {
        emit finished(false, reTr("ffmpeg was not found. Select the path to ffmpeg.exe.", "No se encontró ffmpeg. Selecciona la ruta de ffmpeg.exe."));
        return;
    }
    if (settings.outputPath.isEmpty()) {
        emit finished(false, reTr("Select an output file (.mp4 or .mkv).", "Selecciona un archivo de salida (.mp4 o .mkv)."));
        return;
    }
    if (settings.layoutMode != 2 && !renderer) {
        emit finished(false, reTr("Score renderer is unavailable.", "El renderizador de partituras no está disponible."));
        return;
    }

    m_cancelFlag = std::make_shared<std::atomic_bool>(false);
    m_running.store(true);

    // Resolve optional selected Part (multi-instrument filtering)
    const auto& scoreParts = score->parts();
    const bool hasSelectedPart = (settings.selectedPartIndex >= 0
                                  && settings.selectedPartIndex < static_cast<int>(scoreParts.size())
                                  && scoreParts[settings.selectedPartIndex] != nullptr);
    const mu::engraving::Part* selectedPart = hasSelectedPart ? scoreParts[settings.selectedPartIndex] : nullptr;

    std::unordered_set<int> allowedStaves;
    int selectedFirstStaffIdx = 0;
    int selectedStaffCount = 0;
    if (selectedPart) {
        bool firstSet = false;
        for (const mu::engraving::Staff* st : selectedPart->staves()) {
            if (!st) {
                continue;
            }
            const int idx = static_cast<int>(st->idx());
            allowedStaves.insert(idx);
            if (!firstSet || idx < selectedFirstStaffIdx) {
                selectedFirstStaffIdx = idx;
                firstSet = true;
            }
        }
        selectedStaffCount = static_cast<int>(allowedStaves.size());
    }
    const bool filterByPart = hasSelectedPart && !allowedStaves.empty();

    // Classify each staff as right-hand (coral) or left-hand (teal) per Part, so multi-instrument
    // exports with "Todos los instrumentos" don't treat every staff > 0 as left hand.
    std::unordered_set<int> rightHandStaves;
    for (const mu::engraving::Part* pt : scoreParts) {
        if (!pt) {
            continue;
        }
        const auto& ptStaves = pt->staves();
        if (ptStaves.empty()) {
            continue;
        }
        if (ptStaves.size() == 1) {
            const mu::engraving::Staff* st = ptStaves.front();
            if (!st) {
                continue;
            }
            const mu::engraving::ClefType ct = st->defaultClefType().concertClef;
            const bool isBassClef = (ct == mu::engraving::ClefType::F
                                     || ct == mu::engraving::ClefType::F15_MB
                                     || ct == mu::engraving::ClefType::F8_VB
                                     || ct == mu::engraving::ClefType::F_8VA
                                     || ct == mu::engraving::ClefType::F_15MA
                                     || ct == mu::engraving::ClefType::F_B
                                     || ct == mu::engraving::ClefType::F_C
                                     || ct == mu::engraving::ClefType::F_F18C
                                     || ct == mu::engraving::ClefType::F_19C);
            if (!isBassClef) {
                rightHandStaves.insert(static_cast<int>(st->idx()));
            }
        } else {
            int firstIdx = -1;
            for (const mu::engraving::Staff* st : ptStaves) {
                if (!st) {
                    continue;
                }
                const int idx = static_cast<int>(st->idx());
                if (firstIdx < 0 || idx < firstIdx) {
                    firstIdx = idx;
                }
            }
            if (firstIdx >= 0) {
                rightHandStaves.insert(firstIdx);
            }
        }
    }
    auto isRightHandStaff = [&](int sIdx) -> bool {
        if (filterByPart) {
            return selectedStaffCount <= 1 || sIdx == selectedFirstStaffIdx;
        }
        if (!rightHandStaves.empty()) {
            return rightHandStaves.find(sIdx) != rightHandStaves.end();
        }
        return sIdx == 0;
    };

    // ---- PHASE A (GUI Thread): Audio export + Immutable Score Snapshot + Tile Pre-render ----

    // 1. Export native MuseScore audio to temp WAV (or OGG fallback)
    emit progressChanged(0.02, reTr("Exporting score audio...", "Exportando audio de la partitura..."));
    QCoreApplication::processEvents();

    if (writers) {
        // RAII guard to solo selected Part via IPlaybackController::setTrackSoloMuteState and restore unconditionally
        struct AudioSoloGuard {
            playback::IPlaybackController* pc = nullptr;
            std::vector<std::pair<mu::engraving::InstrumentTrackId, playback::IPlaybackController::SoloMuteState>> saved;
            ~AudioSoloGuard()
            {
                if (pc) {
                    for (const auto& [tid, st] : saved) {
                        pc->setTrackSoloMuteState(tid, st);
                    }
                }
            }
        } audioSoloGuard;

        if (filterByPart && settings.soloSelectedPartAudio && playbackController && selectedPart) {
            const auto selectedTracks = selectedPart->instrumentTrackIdSet();
            const auto& trackMap = playbackController->instrumentTrackIdMap();
            std::unordered_set<mu::engraving::InstrumentTrackId> allPartTracks;
            for (const mu::engraving::Part* pt : scoreParts) {
                if (!pt) {
                    continue;
                }
                const auto ptTracks = pt->instrumentTrackIdSet();
                allPartTracks.insert(ptTracks.begin(), ptTracks.end());
            }
            if (!selectedTracks.empty() && !trackMap.empty()) {
                audioSoloGuard.pc = playbackController;
                audioSoloGuard.saved.reserve(trackMap.size());
                for (const auto& [tid, _] : trackMap) {
                    // Only touch real score part tracks; never pass the metronome track to
                    // setTrackSoloMuteState(), which translates it to toggleMetronome() while
                    // trackSoloMuteState() returns mute=false (inverting the user's metronome on restore).
                    if (allPartTracks.find(tid) == allPartTracks.end()) {
                        continue;
                    }
                    audioSoloGuard.saved.emplace_back(tid, playbackController->trackSoloMuteState(tid));
                    playback::IPlaybackController::SoloMuteState st;
                    st.solo = false;
                    st.mute = (selectedTracks.find(tid) == selectedTracks.end());
                    playbackController->setTrackSoloMuteState(tid, st);
                }
                QCoreApplication::processEvents();
            }
        }

        auto tryAudioFormat = [&](const char* fmt, const QString& ext) -> bool {
            auto audioWriter = writers->writer(fmt);
            if (!audioWriter) {
                return false;
            }
            QTemporaryFile tempFile(QDir::tempPath() + QStringLiteral("/msre_vid_audio_XXXXXX.") + ext);
            tempFile.setAutoRemove(false);
            if (!tempFile.open()) {
                return false;
            }
            const QString tempPath = tempFile.fileName();
            tempFile.close();

            muse::io::File outFile(tempPath);
            outFile.setMeta("file_path", tempPath.toStdString());
            project::INotationWriter::Options audioOpts;
            audioOpts[project::INotationWriter::OptionKey::WAIT_FOR_COMPLETION] = muse::Val(true);

            const muse::Ret ret = audioWriter->write(notation, outFile, audioOpts);
            if (ret && QFileInfo::exists(tempPath) && QFileInfo(tempPath).size() > 0) {
                m_tempAudioPath = tempPath;
                return true;
            }
            LOGW() << "VideoExporter: " << fmt << " audio export failed: " << ret.toString();
            QFile::remove(tempPath);
            return false;
        };

        if (!tryAudioFormat("wav", QStringLiteral("wav"))) {
            tryAudioFormat("ogg", QStringLiteral("ogg"));
        }
    }

    if (m_cancelFlag->load()) {
        cleanupTempAudio();
        m_running.store(false);
        emit finished(false, reTr("Export canceled.", "Exportación cancelada."));
        return;
    }

    emit progressChanged(0.08, reTr("Analyzing score and notes...", "Analizando partitura y notas..."));
    QCoreApplication::processEvents();

    // RAII guard to restore score layout mode, part visibility, printing & visibility flags unconditionally
    const mu::engraving::LayoutMode origLayoutMode = score->layoutMode();
    const bool origPrinting = score->printing();
    const bool origPdfPrinting = mu::engraving::MScore::pdfPrinting;
    const bool origShowInvisible = score->isShowInvisible();
    const bool origShowUnprintable = score->showUnprintable();
    const bool origShowFrames = score->showFrames();
    const bool origShowPageborders = score->showPageborders();
    std::vector<std::pair<mu::engraving::Part*, bool>> origPartShow;
    origPartShow.reserve(scoreParts.size());
    for (mu::engraving::Part* pt : scoreParts) {
        if (pt) {
            origPartShow.emplace_back(pt, pt->show());
        }
    }
    bool layoutChanged = false;

    struct ScoreStateGuard {
        mu::engraving::Score* s;
        mu::engraving::LayoutMode origMode;
        bool origPrint;
        bool origPdf;
        bool origInv;
        bool origUnprint;
        bool origFrames;
        bool origBorders;
        std::vector<std::pair<mu::engraving::Part*, bool>> partShow;
        bool& changed;
        ~ScoreStateGuard()
        {
            if (s) {
                for (const auto& [pt, wasShown] : partShow) {
                    if (pt) {
                        pt->setShow(wasShown);
                    }
                }
                s->setShowInvisible(origInv);
                s->setShowUnprintable(origUnprint);
                s->setShowFrames(origFrames);
                s->setShowPageborders(origBorders);
                s->setPrinting(origPrint);
                mu::engraving::MScore::pdfPrinting = origPdf;
                if (s->layoutMode() != origMode) {
                    s->setLayoutMode(origMode);
                }
                if (changed) {
                    s->doLayout();
                }
            }
        }
    } scoreGuard { score, origLayoutMode, origPrinting, origPdfPrinting,
                   origShowInvisible, origShowUnprintable, origShowFrames, origShowPageborders,
                   std::move(origPartShow), layoutChanged };

    if (settings.layoutMode != 2) {
        bool needRelayout = false;
        if (filterByPart) {
            for (mu::engraving::Part* pt : scoreParts) {
                if (!pt) {
                    continue;
                }
                const bool keep = (pt == selectedPart);
                if (pt->show() != keep) {
                    pt->setShow(keep);
                    needRelayout = true;
                }
            }
        }
        const mu::engraving::LayoutMode targetMode = (settings.scoreScrollMode == 1)
            ? mu::engraving::LayoutMode::PAGE
            : mu::engraving::LayoutMode::LINE;
        if (score->layoutMode() != targetMode) {
            score->setLayoutMode(targetMode);
            needRelayout = true;
        }
        if (needRelayout) {
            score->doLayout();
            layoutChanged = true;
        }
    }

    auto snapshot = std::make_shared<ScoreSnapshot>();
    snapshot->spatium = score->style().spatium();
    snapshot->isContinuousMode = (settings.scoreScrollMode != 1);
    snapshot->isMeasureBlockMode = (settings.scoreScrollMode == 2);

    // Detect English vs Solfege rounded-square scheme
    for (const mu::engraving::Staff* staff : score->staves()) {
        const mu::engraving::StaffType* st = staff ? staff->staffType(mu::engraving::Fraction(0, 1)) : nullptr;
        if (st && st->noteHeadScheme() == mu::engraving::NoteHeadScheme::HEAD_PITCHNAME_ROUNDED_SQUARE) {
            snapshot->scoreUsesEnglish = true;
            break;
        }
    }

    // Map Page* -> index
    const std::vector<mu::engraving::Page*>& pages = score->pages();
    std::unordered_map<const mu::engraving::Page*, int> pageIndexMap;
    pageIndexMap.reserve(pages.size());
    for (size_t i = 0; i < pages.size(); ++i) {
        pageIndexMap[pages[i]] = static_cast<int>(i);
    }

    // Extract notes, ties, slurs, measure lines, key changes, and cursor keyframes across RepeatList
    const mu::engraving::RepeatList& rl = score->repeatList();
    const mu::engraving::staff_idx_t nStaves = score->nstaves();
    const size_t nTracks = nStaves * mu::engraving::VOICES;
    const mu::engraving::Staff* topStaff = filterByPart
        ? score->staff(static_cast<mu::engraving::staff_idx_t>(selectedFirstStaffIdx))
        : score->staff(0);

    int minPitch = PIANO_MAX_MIDI;
    int maxPitch = PIANO_MIN_MIDI;
    double maxEndMs = 0.0;

    for (const mu::engraving::RepeatSegment* rs : rl) {
        if (!rs) {
            continue;
        }
        const int tickOffset = rs->utick - rs->tick;
        const int rsStartTick = rs->tick;
        const int rsEndTick = rs->tick + rs->len();

        for (const mu::engraving::Measure* m : rs->measureList()) {
            if (!m) {
                continue;
            }
            const int mUtick = m->tick().ticks() + tickOffset;
            const double mMs = rl.utick2utime(mUtick) * 1000.0;

            snapshot->measureLines.push_back({ mMs, m->no() + 1 });
            if (snapshot->isMeasureBlockMode) {
                const int mEndUtick = m->endTick().ticks() + tickOffset;
                const double mEndMs = rl.utick2utime(mEndUtick) * 1000.0;
                const double mLeftX = m->pagePos().x();
                const double mRightX = mLeftX + m->width();
                snapshot->playedMeasures.push_back({ mMs, mEndMs, mLeftX, mRightX });
            }

            if (topStaff) {
                const int mKey = int(topStaff->key(m->tick()));
                if (snapshot->keyChanges.empty() || snapshot->keyChanges.back().fifths != mKey) {
                    snapshot->keyChanges.push_back({ mMs, mKey });
                }
            }

            const mu::engraving::System* sys = m->system();
            const int mPageIdx = (sys && sys->page() && pageIndexMap.count(sys->page()))
                ? pageIndexMap[sys->page()] : 0;
            double sysTopY = 0.0;
            double sysBotY = snapshot->spatium * 8.0;
            if (sys && sys->ldata()) {
                const muse::RectF sb = sys->ldata()->bbox().translated(sys->pagePos());
                sysTopY = sb.top();
                sysBotY = sb.bottom();
            }

            for (mu::engraving::Segment* seg = m->first(mu::engraving::SegmentType::ChordRest);
                 seg; seg = seg->next(mu::engraving::SegmentType::ChordRest)) {
                const int rawTick = seg->tick().ticks();
                const int startUtick = rawTick + tickOffset;
                const double startMs = rl.utick2utime(startUtick) * 1000.0;

                // Cursor keyframe
                CursorKeyframe ck;
                ck.ms = startMs;
                ck.pageIdx = mPageIdx;
                ck.x = segmentNoteCenterX(seg, filterByPart ? &allowedStaves : nullptr);
                ck.yTop = sysTopY;
                ck.yBottom = sysBotY;
                snapshot->cursorKeyframes.push_back(ck);

                for (mu::engraving::track_idx_t tr = 0; tr < nTracks; ++tr) {
                    const int sIdx = static_cast<int>(tr / mu::engraving::VOICES);
                    if (filterByPart && allowedStaves.find(sIdx) == allowedStaves.end()) {
                        continue;
                    }
                    mu::engraving::EngravingItem* el = seg->element(tr);
                    if (!el || !el->isChord()) {
                        continue;
                    }
                    const mu::engraving::Chord* chord = mu::engraving::toChord(el);
                    const bool isRight = isRightHandStaff(sIdx);

                    // Grace notes before chord (matching AbstractNotationPaintView timing)
                    const auto& gBefore = chord->graceNotesBefore();
                    if (!gBefore.empty()) {
                        const double gCount = double(gBefore.size());
                        const double gDurMs = std::clamp(45.0, 28.0, 140.0 / gCount);
                        const double gBlockStart = std::max(0.0, startMs - gDurMs * gCount);

                        for (size_t gi = 0; gi < gBefore.size(); ++gi) {
                            const mu::engraving::Chord* gc = gBefore[gi];
                            if (!gc) {
                                continue;
                            }
                            const double gs = gBlockStart + gDurMs * double(gi);
                            const double ge = gs + gDurMs;

                            for (const mu::engraving::Note* gn : gc->notes()) {
                                if (!gn) {
                                    continue;
                                }
                                const int pitch = std::clamp(gn->pitch(), PIANO_MIN_MIDI, PIANO_MAX_MIDI);
                                minPitch = std::min(minPitch, pitch);
                                maxPitch = std::max(maxPitch, pitch);

                                RollNote rn;
                                rn.startMs = std::max(0.0, startMs - GRACE_VISUAL_MS);
                                rn.endMs = startMs;
                                rn.pitch = pitch;
                                rn.tpc = gn->tpc();
                                rn.staffIdx = sIdx;
                                rn.isBlackKey = isBlackMidi(pitch);
                                rn.isRightHand = isRight;
                                rn.isGrace = true;
                                snapshot->rollNotes.push_back(rn);

                                if (gn->visible() && gc->visible() && gn->color().alpha() > 0 && gn->ldata()) {
                                    const int nPg = findPageIndex(gn, pageIndexMap);
                                    if (nPg >= 0) {
                                        ScoreNoteGlow sg;
                                        sg.startMs = gs;
                                        sg.endMs = ge;
                                        sg.chainStartMs = gs;
                                        sg.chainIndex = 0;
                                        sg.chainLength = 1;
                                        sg.pageIdx = nPg;
                                        sg.bbox = gn->ldata()->bbox().translated(gn->pagePos()).toQRectF();
                                        sg.isRightHand = isRight;
                                        sg.isRoundedSquare = mu::engraving::Note::isRoundedSquareLabelScheme(
                                            mu::engraving::Note::resolveHeadScheme(gn));
                                        sg.isWhole = (gn->headType() == mu::engraving::NoteHeadType::HEAD_WHOLE);
                                        sg.isGrace = true;
                                        snapshot->scoreNotes.push_back(sg);
                                    }
                                }
                            }
                        }
                    }

                    if (chord->isGrace()) {
                        continue;
                    }

                    for (const mu::engraving::Note* note : chord->notes()) {
                        if (!note || note->tieBack()) {
                            continue;
                        }

                        const int pitch = std::clamp(note->pitch(), PIANO_MIN_MIDI, PIANO_MAX_MIDI);
                        minPitch = std::min(minPitch, pitch);
                        maxPitch = std::max(maxPitch, pitch);

                        // Walk tie chain
                        struct ChainItem {
                            const mu::engraving::Note* n = nullptr;
                            double sMs = 0.0;
                            double eMs = 0.0;
                        };
                        std::vector<ChainItem> chain;
                        const mu::engraving::Note* curN = note;
                        int accTicks = 0;
                        int safety = 0;
                        while (curN && curN->chord() && safety < 64) {
                            const int durTicks = std::max(1, curN->chord()->actualTicks().ticks());
                            const int cStartUtick = std::max(0, startUtick + accTicks);
                            const int cEndUtick = cStartUtick + durTicks;
                            chain.push_back({ curN,
                                              rl.utick2utime(cStartUtick) * 1000.0,
                                              rl.utick2utime(cEndUtick) * 1000.0 });
                            accTicks += durTicks;
                            if (curN->tieFor() && curN->tieFor()->endNote()) {
                                curN = curN->tieFor()->endNote();
                            } else {
                                break;
                            }
                            ++safety;
                        }
                        if (chain.empty()) {
                            continue;
                        }

                        const double noteStartMs = chain.front().sMs;
                        double noteEndMs = chain.back().eMs;
                        if (noteEndMs <= noteStartMs + 10.0) {
                            noteEndMs = noteStartMs + 40.0;
                        }
                        maxEndMs = std::max(maxEndMs, noteEndMs);

                        RollNote rn;
                        rn.startMs = noteStartMs;
                        rn.endMs = noteEndMs;
                        rn.pitch = pitch;
                        rn.tpc = note->tpc();
                        rn.staffIdx = sIdx;
                        rn.isBlackKey = isBlackMidi(pitch);
                        rn.isRightHand = isRight;
                        rn.isGrace = false;
                        snapshot->rollNotes.push_back(rn);

                        // Score highlight noteheads + tie curves
                        const int chainLen = static_cast<int>(chain.size());
                        for (int ci = 0; ci < chainLen; ++ci) {
                            const mu::engraving::Note* cn = chain[ci].n;
                            if (cn && cn->visible() && (!cn->chord() || cn->chord()->visible())
                                && cn->color().alpha() > 0 && cn->ldata()) {
                                const int nPg = findPageIndex(cn, pageIndexMap);
                                if (nPg >= 0) {
                                    const QRectF nb = cn->ldata()->bbox().translated(cn->pagePos()).toQRectF();
                                    ScoreNoteGlow sg;
                                    sg.startMs = chain[ci].sMs;
                                    sg.endMs = chain[ci].eMs;
                                    sg.chainStartMs = noteStartMs;
                                    sg.chainIndex = ci;
                                    sg.chainLength = chainLen;
                                    sg.pageIdx = nPg;
                                    sg.bbox = nb;
                                    sg.isRightHand = isRight;
                                    sg.isRoundedSquare = mu::engraving::Note::isRoundedSquareLabelScheme(
                                        mu::engraving::Note::resolveHeadScheme(cn));
                                    sg.isWhole = (cn->headType() == mu::engraving::NoteHeadType::HEAD_WHOLE);
                                    sg.isGrace = false;
                                    snapshot->scoreNotes.push_back(sg);

                                    if (ci + 1 < chainLen && cn->tieFor()) {
                                        appendSlurTieSegments(cn->tieFor(),
                                                              chain[ci].sMs,
                                                              chain[ci].eMs,
                                                              260.0,
                                                              isRight,
                                                              nb.height(),
                                                              true,
                                                              pageIndexMap,
                                                              snapshot->scoreCurves);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Extract slurs overlapping this repeat segment
        const auto& spanners = score->spannerMap().findOverlapping(rsStartTick, rsEndTick);
        for (const auto& interval : spanners) {
            mu::engraving::Spanner* sp = interval.value;
            if (!sp || !sp->isSlur()) {
                continue;
            }
            const int spStaffIdx = static_cast<int>(sp->staffIdx());
            if (filterByPart && allowedStaves.find(spStaffIdx) == allowedStaves.end()) {
                continue;
            }
            const int sStartTick = sp->tick().ticks();
            const int sEndTick = sp->tick2().ticks();
            if (sEndTick <= sStartTick || sStartTick < rsStartTick || sStartTick >= rsEndTick) {
                continue;
            }
            const double sStartMs = rl.utick2utime(std::max(0, sStartTick + tickOffset)) * 1000.0;
            const double sEndMs = rl.utick2utime(std::max(0, sEndTick + tickOffset)) * 1000.0;
            if (sEndMs <= sStartMs) {
                continue;
            }
            const bool spIsRight = isRightHandStaff(spStaffIdx);
            appendSlurTieSegments(static_cast<const mu::engraving::SlurTie*>(sp),
                                  sStartMs,
                                  sEndMs,
                                  220.0,
                                  spIsRight,
                                  snapshot->spatium,
                                  false,
                                  pageIndexMap,
                                  snapshot->scoreCurves);
        }
    }

    std::sort(snapshot->rollNotes.begin(), snapshot->rollNotes.end(),
              [](const RollNote& a, const RollNote& b) {
                  return (a.startMs != b.startMs) ? (a.startMs < b.startMs) : (a.pitch < b.pitch);
              });
    std::sort(snapshot->scoreNotes.begin(), snapshot->scoreNotes.end(),
              [](const ScoreNoteGlow& a, const ScoreNoteGlow& b) { return a.startMs < b.startMs; });
    std::sort(snapshot->scoreCurves.begin(), snapshot->scoreCurves.end(),
              [](const ScoreCurveGlow& a, const ScoreCurveGlow& b) { return a.startMs < b.startMs; });
    std::sort(snapshot->measureLines.begin(), snapshot->measureLines.end(),
              [](const MeasureLine& a, const MeasureLine& b) { return a.ms < b.ms; });
    std::sort(snapshot->keyChanges.begin(), snapshot->keyChanges.end(),
              [](const KeyChange& a, const KeyChange& b) { return a.ms < b.ms; });
    std::sort(snapshot->cursorKeyframes.begin(), snapshot->cursorKeyframes.end(),
              [](const CursorKeyframe& a, const CursorKeyframe& b) { return a.ms < b.ms; });

    // Pre-cache note label strings and exact maximum durations for binary-search lookbacks
    const bool useEngLabels = resolveUseEnglish(settings.labelMode, snapshot->scoreUsesEnglish);
    for (RollNote& rn : snapshot->rollNotes) {
        snapshot->maxRollNoteDurationMs = std::max(snapshot->maxRollNoteDurationMs, rn.endMs - rn.startMs);
        if (settings.labelMode != 3) {
            noteLabelParts(rn.tpc, rn.pitch, useEngLabels, rn.labelBase, rn.labelAcc);
        }
    }
    for (const ScoreNoteGlow& sg : snapshot->scoreNotes) {
        snapshot->maxScoreNoteDurationMs = std::max(snapshot->maxScoreNoteDurationMs, sg.endMs - sg.startMs);
    }
    for (const ScoreCurveGlow& cg : snapshot->scoreCurves) {
        snapshot->maxCurveDurationMs = std::max(snapshot->maxCurveDurationMs, (cg.endMs + cg.fadeOutMs) - cg.startMs);
    }

    snapshot->totalDurationMs = std::max(maxEndMs,
        snapshot->cursorKeyframes.empty() ? 1000.0 : (snapshot->cursorKeyframes.back().ms + 500.0));

    if (minPitch <= maxPitch) {
        int lo = std::max(PIANO_MIN_MIDI, minPitch - 3);
        int hi = std::min(PIANO_MAX_MIDI, maxPitch + 3);
        if (hi - lo < 28) {
            const int mid = (lo + hi) / 2;
            lo = std::max(PIANO_MIN_MIDI, mid - 14);
            hi = std::min(PIANO_MAX_MIDI, lo + 28);
        }
        snapshot->autoMinMidi = snapDownToWhite(lo);
        snapshot->autoMaxMidi = snapUpToWhite(hi);
    } else {
        snapshot->autoMinMidi = 36;
        snapshot->autoMaxMidi = 84;
    }

    // 2. Pre-render 2x Supersampled Score Tiles/Pages on GUI thread (100% thread-safe with ScoreRenderer!)
    if (settings.layoutMode != 2 && !pages.empty()) {
        const int scorePaneW = settings.width;
        const int scorePaneH = (settings.layoutMode == 0)
            ? std::clamp(qRound(double(settings.height) * double(settings.scoreSplitPercent) / 100.0),
                         120, settings.height - 120)
            : settings.height;
        const QColor scoreBg = settings.scoreDarkTheme ? QColor(0x12, 0x13, 0x16) : QColor(255, 255, 255);

        // When scoreDarkTheme is enabled, opt.isPrinting MUST be false so EngravingItem::curColor()
        // executes opt.invertColors (otherwise isPrinting short-circuits to Color::BLACK!).
        // Hide non-printable guides and clear selection so dark mode looks like a clean engraved sheet.
        const bool usePrintingMode = !settings.scoreDarkTheme;
        if (!usePrintingMode) {
            score->setShowInvisible(false);
            score->setShowUnprintable(false);
            score->setShowFrames(false);
            score->setShowPageborders(false);
            score->setPrinting(false);
            score->deselectAll();
        }

        if (settings.scoreScrollMode != 1) {
            // Continuous / measure-block mode: pre-render horizontal 2x supersampled tiles of Page 0
            mu::engraving::Page* page = pages.front();
            muse::RectF tightBox = page->tbbox();
            if (!tightBox.isValid() || tightBox.height() < snapshot->spatium * 2.0) {
                tightBox = page->ldata()->bbox();
            }
            if (!page->systems().empty() && page->systems().front() && page->systems().front()->ldata()) {
                const muse::RectF sysBox = page->systems().front()->ldata()->bbox()
                    .translated(page->systems().front()->pagePos());
                tightBox = tightBox.united(sysBox);
            }

            // Tight top/bottom margin so chords, Roman numerals, and ledger lines fit without wasted space
            const double padY = snapshot->spatium * 0.65;
            double bandTop = tightBox.top() - padY;
            double bandH = std::max(snapshot->spatium * 6.0, tightBox.height() + padY * 2.0);

            // Prevent extreme over-zoom on sparse single-staff pieces
            const double minLogicalH = snapshot->spatium * 16.0;
            if (bandH < minLogicalH) {
                const double extra = (minLogicalH - bandH) * 0.5;
                bandTop -= extra;
                bandH = minLogicalH;
            }

            const double scale = double(scorePaneH) / bandH;
            const double renderScale = scale * SCORE_SUPERSAMPLE;
            const double startLogX = std::max(0.0, tightBox.left() - snapshot->spatium * 2.0);
            const double endLogX = tightBox.right() + snapshot->spatium * 4.0;
            const int totalPixelW = std::max(scorePaneW, int(std::ceil((endLogX - startLogX) * scale)));

            snapshot->stripLogicalStartX = startLogX;
            snapshot->stripLogicalEndX = startLogX + double(totalPixelW) / scale;
            snapshot->bandTopY = bandTop;
            snapshot->bandHeight = bandH;
            snapshot->continuousScale = scale;
            snapshot->stripTotalPixelW = totalPixelW;

            const int tileCount = (totalPixelW + CONTINUOUS_TILE_OUTPUT_WIDTH - 1) / CONTINUOUS_TILE_OUTPUT_WIDTH;
            snapshot->continuousTiles.reserve(tileCount);

            for (int ti = 0; ti < tileCount; ++ti) {
                if (m_cancelFlag->load()) {
                    cleanupTempAudio();
                    m_running.store(false);
                    emit finished(false, reTr("Export canceled.", "Exportación cancelada."));
                    return;
                }

                const int pxStart = ti * CONTINUOUS_TILE_OUTPUT_WIDTH;
                const int outW = std::min(CONTINUOUS_TILE_OUTPUT_WIDTH, totalPixelW - pxStart);
                const int hiResW = std::max(1, qRound(double(outW) * SCORE_SUPERSAMPLE));
                const int hiResH = std::max(1, qRound(double(scorePaneH) * SCORE_SUPERSAMPLE));
                const double logX = startLogX + double(pxStart) / scale;
                const double logW = double(outW) / scale;

                QImage tileImg(hiResW, hiResH, QImage::Format_RGB888);
                tileImg.fill(scoreBg);

                {
                    QPainter qp(&tileImg);
                    qp.setRenderHint(QPainter::Antialiasing, true);
                    qp.setRenderHint(QPainter::TextAntialiasing, true);
                    qp.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    qp.scale(renderScale, renderScale);
                    qp.translate(-logX, -bandTop);

                    muse::draw::Painter mup(&qp, "videoexport_continuous_tile");
                    engraving::rendering::IScoreRenderer::ScorePaintOptions opt;
                    opt.isSetViewport = false;
                    opt.isMultiPage = false;
                    opt.fromPage = 0;
                    opt.toPage = 0;
                    opt.isPrinting = usePrintingMode;
                    opt.invertColors = settings.scoreDarkTheme;
                    opt.printPageBackground = false;
                    const double bleed = snapshot->spatium * 4.0;
                    opt.frameRect = muse::RectF(logX - bleed, bandTop - bleed,
                                                logW + bleed * 2.0, bandH + bleed * 2.0)
                        .translated(page->pos());

                    renderer->paintScore(&mup, score, opt);
                }

                ContinuousTile ct;
                ct.logicalStartX = logX;
                ct.logicalWidth = logW;
                ct.pixelStartX = pxStart;
                ct.outputWidth = outW;
                ct.image = std::move(tileImg);
                snapshot->continuousTiles.push_back(std::move(ct));

                const double p = 0.10 + 0.15 * double(ti + 1) / double(std::max(1, tileCount));
                emit progressChanged(p, reTr("Rendering score (%1/%2)...", "Renderizando partitura (%1/%2)...").arg(ti + 1).arg(tileCount));
                QCoreApplication::processEvents();
            }
        } else {
            // Page mode: pre-render each page at 2x supersampling fitted to scorePane
            const int pageCount = static_cast<int>(pages.size());
            snapshot->pages.reserve(pageCount);
            const int padPx = 8;
            const int availW = std::max(32, scorePaneW - padPx * 2);
            const int availH = std::max(32, scorePaneH - padPx * 2);

            for (int pi = 0; pi < pageCount; ++pi) {
                if (m_cancelFlag->load()) {
                    cleanupTempAudio();
                    m_running.store(false);
                    emit finished(false, reTr("Export canceled.", "Exportación cancelada."));
                    return;
                }

                mu::engraving::Page* page = pages[pi];
                const muse::RectF pageBox = page->ldata()->bbox();
                const double scale = std::min(double(availW) / std::max(1.0, pageBox.width()),
                                              double(availH) / std::max(1.0, pageBox.height()));
                const int imgW = std::max(1, int(std::ceil(pageBox.width() * scale)));
                const int imgH = std::max(1, int(std::ceil(pageBox.height() * scale)));
                const int hiResW = std::max(1, qRound(double(imgW) * SCORE_SUPERSAMPLE));
                const int hiResH = std::max(1, qRound(double(imgH) * SCORE_SUPERSAMPLE));

                QImage pageImg(hiResW, hiResH, QImage::Format_RGB888);
                pageImg.fill(scoreBg);

                {
                    QPainter qp(&pageImg);
                    qp.setRenderHint(QPainter::Antialiasing, true);
                    qp.setRenderHint(QPainter::TextAntialiasing, true);
                    qp.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    qp.scale(scale * SCORE_SUPERSAMPLE, scale * SCORE_SUPERSAMPLE);

                    muse::draw::Painter mup(&qp, "videoexport_page");
                    engraving::rendering::IScoreRenderer::ScorePaintOptions opt;
                    opt.isSetViewport = false;
                    opt.isMultiPage = false;
                    opt.fromPage = pi;
                    opt.toPage = pi;
                    opt.isPrinting = usePrintingMode;
                    opt.invertColors = settings.scoreDarkTheme;
                    opt.printPageBackground = false;

                    renderer->paintScore(&mup, score, opt);
                }

                RenderedPage rp;
                rp.pageIdx = pi;
                rp.scale = scale;
                rp.offsetX = (double(scorePaneW) - double(imgW)) * 0.5;
                rp.offsetY = (double(scorePaneH) - double(imgH)) * 0.5;
                rp.displayWidth = imgW;
                rp.displayHeight = imgH;
                rp.image = std::move(pageImg);
                snapshot->pages.push_back(std::move(rp));

                const double p = 0.10 + 0.15 * double(pi + 1) / double(std::max(1, pageCount));
                emit progressChanged(p, reTr("Rendering page %1/%2...", "Renderizando página %1/%2...").arg(pi + 1).arg(pageCount));
                QCoreApplication::processEvents();
            }
        }
    }

    // ScoreStateGuard restores original layoutMode here before launching worker thread!
    const QString tempAudioCopy = m_tempAudioPath;
    auto cancelFlag = m_cancelFlag;
    QPointer<VideoExporter> selfGuard(this);

    // ---- PHASE B (Worker QThread): Composite frames & pipe RGB24 to ffmpeg ----
    m_workerThread = QThread::create([selfGuard, settings, snapshot, tempAudioCopy, cancelFlag]() {
        const double totalVideoSec = std::max(0.5,
            settings.leadInSeconds + (snapshot->totalDurationMs / 1000.0) + settings.tailOutSeconds);
        const int totalFrames = std::max(1, int(std::ceil(totalVideoSec * double(settings.fps))));
        const double dt = 1.0 / double(settings.fps);
        const int expectedRowBytes = settings.width * 3;

        const QString cpuFallbackEncoder = VideoExporter::cpuEncoderForCodec(settings.codecIndex);
        QString activeEncoder = settings.resolvedEncoder;
        if (activeEncoder.isEmpty()) {
            activeEncoder = (settings.encoderMode != 2 && settings.useGpuEncoding && !settings.preferredGpuEncoder.isEmpty())
                ? settings.preferredGpuEncoder
                : cpuFallbackEncoder;
        }

        const bool isGpuAttempt = (activeEncoder != cpuFallbackEncoder
                                   && activeEncoder != QStringLiteral("libx264")
                                   && activeEncoder != QStringLiteral("libx265")
                                   && activeEncoder != QStringLiteral("libsvtav1"));

        auto runEncodingPass = [&](const QString& encoderName, QString& errOut, bool& canFallback) -> bool {
            canFallback = false;
            const bool encoderIsGpu = (encoderName != QStringLiteral("libx264")
                                       && encoderName != QStringLiteral("libx265")
                                       && encoderName != QStringLiteral("libsvtav1"));
            QProcess ffmpeg;
            const QStringList args = buildFfmpegArgs(settings, tempAudioCopy, totalVideoSec, encoderName);
            ffmpeg.start(settings.ffmpegPath, args);
            if (!ffmpeg.waitForStarted(5000)) {
                errOut = reTr("Could not start ffmpeg: %1", "No se pudo iniciar ffmpeg: %1").arg(ffmpeg.errorString());
                return false;
            }

            QByteArray stderrBuf;
            auto drainStderr = [&]() {
                const QByteArray chunk = ffmpeg.readAllStandardError();
                if (!chunk.isEmpty()) {
                    stderrBuf.append(chunk);
                    if (stderrBuf.size() > 8192) {
                        stderrBuf = stderrBuf.right(8192);
                    }
                }
            };

            auto abortFfmpeg = [&]() {
                ffmpeg.closeWriteChannel();
                ffmpeg.terminate();
                if (!ffmpeg.waitForFinished(1500)) {
                    ffmpeg.kill();
                    ffmpeg.waitForFinished(1000);
                }
                drainStderr();
                QFile::remove(settings.outputPath);
            };

            auto isGpuInitFailure = [&](int framesDone, const QString& stderrTxt) -> bool {
                if (!encoderIsGpu || settings.encoderMode != 0 || cancelFlag->load()) {
                    return false;
                }
                if (framesDone < 16) {
                    return true;
                }
                return stderrTxt.contains(QStringLiteral("nvenc"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("OpenEncodeSession"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("InitializeEncoder"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("No capable devices"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("Cannot load"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("h264_amf"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("hevc_amf"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("av1_amf"), Qt::CaseInsensitive)
                    || stderrTxt.contains(QStringLiteral("qsv"), Qt::CaseInsensitive);
            };

            VideoFrameCompositor compositor(settings, *snapshot);

            const int hwThreads = int(std::thread::hardware_concurrency());
            const int workerCount = (totalFrames < 16) ? 1 : std::clamp(hwThreads - 1, 1, 8);
            const int batchSize = (workerCount > 1) ? (workerCount * 2) : 1;

            // Fast BT.709 integer RGB888 -> NV12 conversion (1.5 bytes/px = half the pipe bandwidth!)
            auto rgb24ToNv12 = [](const QImage& img, QByteArray& out) {
                const int w = img.width();
                const int h = img.height();
                const int ySize = w * h;
                const int uvSize = (w * h) / 2;
                if (out.size() != ySize + uvSize) {
                    out.resize(ySize + uvSize);
                }
                uint8_t* yDst = reinterpret_cast<uint8_t*>(out.data());
                uint8_t* uvDst = yDst + ySize;
                for (int y = 0; y < h; ++y) {
                    const uint8_t* row = img.constScanLine(y);
                    uint8_t* yRow = yDst + y * w;
                    for (int x = 0; x < w; ++x) {
                        const int r = row[x * 3];
                        const int g = row[x * 3 + 1];
                        const int b = row[x * 3 + 2];
                        int yy = ((47 * r + 157 * g + 16 * b + 128) >> 8) + 16;
                        yRow[x] = uint8_t(yy < 0 ? 0 : (yy > 255 ? 255 : yy));
                    }
                    if ((y & 1) == 0 && y + 1 < h) {
                        const uint8_t* row2 = img.constScanLine(y + 1);
                        uint8_t* uvRow = uvDst + (y >> 1) * w;
                        for (int x = 0; x + 1 < w; x += 2) {
                            const int i0 = x * 3;
                            const int i1 = i0 + 3;
                            const int r = (row[i0] + row[i1] + row2[i0] + row2[i1] + 2) >> 2;
                            const int g = (row[i0 + 1] + row[i1 + 1] + row2[i0 + 1] + row2[i1 + 1] + 2) >> 2;
                            const int b = (row[i0 + 2] + row[i1 + 2] + row2[i0 + 2] + row2[i1 + 2] + 2) >> 2;
                            int u = ((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128;
                            int v = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
                            uvRow[x] = uint8_t(u < 0 ? 0 : (u > 255 ? 255 : u));
                            uvRow[x + 1] = uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v));
                        }
                    }
                }
            };

            std::vector<QImage> batchFrames(batchSize);
            std::vector<QByteArray> batchNv12(batchSize);
            std::vector<FrameParticleSnapshot> batchSnaps(batchSize);
            const int nv12FrameBytes = (settings.width * settings.height * 3) / 2;
            for (int k = 0; k < batchSize; ++k) {
                batchFrames[k] = QImage(settings.width, settings.height, QImage::Format_RGB888);
                batchNv12[k].resize(nv12FrameBytes);
            }
            Q_UNUSED(expectedRowBytes);

            // Persistent lightweight thread pool for parallel QPainter batch rasterization + NV12 packing
            struct FrameRenderPool {
                std::vector<std::thread> workers;
                std::mutex mtx;
                std::condition_variable cvStart;
                std::condition_variable cvDone;
                const VideoFrameCompositor* comp = nullptr;
                std::vector<QImage>* frames = nullptr;
                std::vector<QByteArray>* nv12s = nullptr;
                const std::function<void(const QImage&, QByteArray&)>* converter = nullptr;
                const std::vector<FrameParticleSnapshot>* snaps = nullptr;
                std::atomic_int nextIdx { 0 };
                int batchCount = 0;
                int remaining = 0;
                uint64_t generation = 0;
                bool stop = false;

                explicit FrameRenderPool(int numWorkers)
                {
                    if (numWorkers <= 1) {
                        return;
                    }
                    workers.reserve(numWorkers);
                    for (int w = 0; w < numWorkers; ++w) {
                        workers.emplace_back([this]() {
                            uint64_t localGen = 0;
                            for (;;) {
                                {
                                    std::unique_lock<std::mutex> lk(mtx);
                                    cvStart.wait(lk, [this, localGen]() { return stop || generation != localGen; });
                                    if (stop) {
                                        return;
                                    }
                                    localGen = generation;
                                }
                                int doneByMe = 0;
                                for (;;) {
                                    const int idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
                                    if (idx >= batchCount) {
                                        break;
                                    }
                                    comp->renderFrameWithSnapshot((*frames)[idx], (*snaps)[idx]);
                                    (*converter)((*frames)[idx], (*nv12s)[idx]);
                                    ++doneByMe;
                                }
                                if (doneByMe > 0) {
                                    std::lock_guard<std::mutex> lk(mtx);
                                    remaining -= doneByMe;
                                    if (remaining <= 0) {
                                        cvDone.notify_one();
                                    }
                                }
                            }
                        });
                    }
                }

                ~FrameRenderPool()
                {
                    {
                        std::lock_guard<std::mutex> lk(mtx);
                        stop = true;
                    }
                    cvStart.notify_all();
                    for (std::thread& t : workers) {
                        if (t.joinable()) {
                            t.join();
                        }
                    }
                }

                void renderBatch(const VideoFrameCompositor& c,
                                 std::vector<QImage>& f,
                                 std::vector<QByteArray>& nv,
                                 const std::function<void(const QImage&, QByteArray&)>& conv,
                                 const std::vector<FrameParticleSnapshot>& s,
                                 int count)
                {
                    if (workers.empty() || count <= 1) {
                        for (int i = 0; i < count; ++i) {
                            c.renderFrameWithSnapshot(f[i], s[i]);
                            conv(f[i], nv[i]);
                        }
                        return;
                    }
                    {
                        std::lock_guard<std::mutex> lk(mtx);
                        comp = &c;
                        frames = &f;
                        nv12s = &nv;
                        converter = &conv;
                        snaps = &s;
                        batchCount = count;
                        remaining = count;
                        nextIdx.store(0, std::memory_order_relaxed);
                        ++generation;
                    }
                    cvStart.notify_all();
                    std::unique_lock<std::mutex> lk(mtx);
                    cvDone.wait(lk, [this]() { return remaining <= 0; });
                }
            } renderPool(workerCount);
            const std::function<void(const QImage&, QByteArray&)> nv12Fn = rgb24ToNv12;

            QElapsedTimer progressClock;
            progressClock.start();
            QElapsedTimer encodeTimer;
            encodeTimer.start();

            for (int batchStart = 0; batchStart < totalFrames; batchStart += batchSize) {
                if (cancelFlag->load()) {
                    abortFfmpeg();
                    errOut = reTr("Export canceled.", "Exportación cancelada.");
                    return false;
                }

                const int count = std::min(batchSize, totalFrames - batchStart);

                // 1. Sequentially advance deterministic particle state & refresh 1:1 block cache if needed
                const double firstSongMs = ((double(batchStart) / double(settings.fps)) - settings.leadInSeconds) * 1000.0;
                compositor.ensureBlockCached(firstSongMs);
                for (int k = 0; k < count; ++k) {
                    const int f = batchStart + k;
                    const double videoSec = double(f) / double(settings.fps);
                    const double songMs = (videoSec - settings.leadInSeconds) * 1000.0;
                    compositor.stepParticlesForFrame(songMs, float(dt), batchSnaps[k]);
                }

                // 2. Rasterize all frames & pack NV12 in parallel across worker threads (zero shared mutation)
                renderPool.renderBatch(compositor, batchFrames, batchNv12, nv12Fn, batchSnaps, count);

                // 3. Sequentially pipe raw NV12 frames (half the bandwidth!) to ffmpeg stdin
                for (int k = 0; k < count; ++k) {
                    if (cancelFlag->load()) {
                        abortFfmpeg();
                        errOut = reTr("Export canceled.", "Exportación cancelada.");
                        return false;
                    }

                    const int f = batchStart + k;
                    const QByteArray& nv12 = batchNv12[k];
                    const bool writeOkInit = (ffmpeg.write(nv12.constData(), qint64(nv12.size())) >= 0);
                    bool writeOk = writeOkInit;

                    // Flush first 2 frames immediately (catches 720p GPU init failures early),
                    // then keep Qt's write buffer strictly bounded <= 8 MB while polling cancelFlag every 100ms.
                    const qint64 flushThreshold = (f < 2) ? 0 : (8 * 1024 * 1024);
                    int stallMs = 0;
                    while (writeOk && ffmpeg.bytesToWrite() > flushThreshold) {
                        if (cancelFlag->load()) {
                            abortFfmpeg();
                            errOut = reTr("Export canceled.", "Exportación cancelada.");
                            return false;
                        }
                        drainStderr();
                        if (ffmpeg.state() == QProcess::NotRunning) {
                            writeOk = false;
                            break;
                        }
                        if (ffmpeg.waitForBytesWritten(100)) {
                            stallMs = 0;
                        } else {
                            stallMs += 100;
                            if (ffmpeg.state() == QProcess::NotRunning || stallMs >= 30000) {
                                writeOk = false;
                                break;
                            }
                        }
                    }
                    drainStderr();

                    if (!writeOk) {
                        ffmpeg.waitForFinished(1500);
                        drainStderr();
                        const QString stderrTxt = QString::fromUtf8(stderrBuf).trimmed();
                        canFallback = isGpuInitFailure(f, stderrTxt);
                        errOut = stderrTxt.isEmpty()
                            ? reTr("Error writing frame %1 to ffmpeg.", "Error escribiendo fotograma %1 a ffmpeg.").arg(f)
                            : stderrTxt;
                        return false;
                    }
                }

                const int lastF = batchStart + count - 1;
                if (batchStart == 0 || lastF == totalFrames - 1 || progressClock.elapsed() >= 120) {
                    progressClock.restart();
                    const double frac = double(lastF + 1) / double(totalFrames);
                    const double prog = 0.25 + 0.72 * frac;
                    const double elapsedSec = std::max(0.1, double(encodeTimer.elapsed()) / 1000.0);
                    const double fpsActual = double(lastF + 1) / elapsedSec;
                    const int etaSec = (fpsActual > 0.1) ? qRound(double(totalFrames - lastF - 1) / fpsActual) : 0;
                    const QString status = reTr("Encoding video (%1 · %2/%3 frames · %4 fps · ~%5s)...", "Codificando vídeo (%1 · %2/%3 fotogramas · %4 fps · ~%5s)...")
                        .arg(encoderName)
                        .arg(lastF + 1)
                        .arg(totalFrames)
                        .arg(QString::number(fpsActual, 'f', 1))
                        .arg(etaSec);
                    if (selfGuard) {
                        QMetaObject::invokeMethod(selfGuard, [selfGuard, prog, status]() {
                            if (selfGuard) {
                                emit selfGuard->progressChanged(prog, status);
                            }
                        }, Qt::QueuedConnection);
                    }
                }
            }

            const QString containerExt = (settings.containerIndex == 1) ? QStringLiteral("MKV") : QStringLiteral("MP4");
            if (selfGuard) {
                QMetaObject::invokeMethod(selfGuard, [selfGuard, containerExt]() {
                    if (selfGuard) {
                        emit selfGuard->progressChanged(0.98, reTr("Finalizing %1 file...", "Finalizando archivo %1...").arg(containerExt));
                    }
                }, Qt::QueuedConnection);
            }

            ffmpeg.closeWriteChannel();
            while (!ffmpeg.waitForFinished(100)) {
                drainStderr();
                if (cancelFlag->load()) {
                    abortFfmpeg();
                    errOut = reTr("Export canceled.", "Exportación cancelada.");
                    return false;
                }
            }
            drainStderr();

            if (ffmpeg.exitStatus() != QProcess::NormalExit || ffmpeg.exitCode() != 0) {
                const QString stderrTxt = QString::fromUtf8(stderrBuf).trimmed();
                canFallback = isGpuInitFailure(totalFrames, stderrTxt);
                errOut = stderrTxt.isEmpty()
                    ? reTr("ffmpeg exited with code %1.", "ffmpeg terminó con código %1.").arg(ffmpeg.exitCode())
                    : stderrTxt;
                return false;
            }

            return QFileInfo::exists(settings.outputPath);
        };

        QString errMsg;
        bool canFallback = false;
        bool ok = runEncodingPass(activeEncoder, errMsg, canFallback);

        if (!ok && canFallback && isGpuAttempt && !cancelFlag->load()) {
            LOGW() << "VideoExporter: GPU encoder " << activeEncoder.toStdString()
                   << " failed (" << errMsg.toStdString() << "), falling back to "
                   << cpuFallbackEncoder.toStdString();
            if (selfGuard) {
                QMetaObject::invokeMethod(selfGuard, [selfGuard, cpuFallbackEncoder]() {
                    if (selfGuard) {
                        emit selfGuard->progressChanged(0.25, reTr("GPU encoder unavailable, retrying with CPU (%1)...", "Codificador GPU no disponible, reintentando con CPU (%1)...").arg(cpuFallbackEncoder));
                    }
                }, Qt::QueuedConnection);
            }
            errMsg.clear();
            ok = runEncodingPass(cpuFallbackEncoder, errMsg, canFallback);
        }

        const QString finalMsg = ok ? settings.outputPath : errMsg;
        if (selfGuard) {
            QMetaObject::invokeMethod(selfGuard, [selfGuard, ok, finalMsg]() {
                if (!selfGuard) {
                    return;
                }
                selfGuard->cleanupTempAudio();
                selfGuard->m_running.store(false);
                if (ok) {
                    emit selfGuard->progressChanged(1.0, reTr("Export complete!", "¡Exportación completada!"));
                }
                emit selfGuard->finished(ok, finalMsg);
            }, Qt::QueuedConnection);
        }
    });

    m_workerThread->start();
}

} // namespace mu::notation
