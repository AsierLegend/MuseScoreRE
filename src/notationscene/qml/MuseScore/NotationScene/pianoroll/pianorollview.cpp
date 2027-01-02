/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-Studio-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2025 MuseScore Limited and others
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
#include "pianorollview.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <unordered_set>

#include <QFont>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QQuickWindow>
#include <QScreen>
#include <QSettings>
#include <QWheelEvent>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "engraving/dom/chord.h"
#include "engraving/dom/measure.h"
#include "engraving/dom/note.h"
#include "engraving/dom/part.h"
#include "engraving/dom/pitchspelling.h"
#include "engraving/dom/masterscore.h"
#include "engraving/dom/repeatlist.h"
#include "engraving/dom/score.h"
#include "engraving/dom/segment.h"
#include "engraving/dom/staff.h"
#include "engraving/dom/stafftype.h"
#include "engraving/dom/tie.h"
#include "engraving/dom/utils.h"
#include "notationscene/internal/notationactioncontroller.h"
#include "notationscene/internal/re_i18n.h"
#include "engraving/types/types.h"

using namespace mu::notation;
using namespace mu::engraving;

namespace {
static constexpr int PIANO_MIN_MIDI = 21;  // A0
static constexpr int PIANO_MAX_MIDI = 108; // C8
static constexpr double GRACE_VISUAL_MS = 70.0;

// Active key bitmask for coloring keyboard highlights
static constexpr int KEY_ACTIVE_RIGHT = 1;
static constexpr int KEY_ACTIVE_LEFT  = 2;
static constexpr int KEY_ACTIVE_SEL   = 4;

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
} // namespace

static bool isViewWindowFocused(const QQuickItem* item)
{
    if (!item || !item->isVisible()) {
        return false;
    }
    const QQuickWindow* w = item->window();
    if (!w || !w->isExposed() || w->visibility() == QWindow::Minimized) {
        return false;
    }
    if (w->isActive()) {
        return true;
    }
#ifdef Q_OS_WIN
    HWND selfHwnd = reinterpret_cast<HWND>(w->winId());
    HWND fgHwnd = GetForegroundWindow();
    if (!fgHwnd || fgHwnd == selfHwnd) {
        return true;
    }
    if (MonitorFromWindow(fgHwnd, MONITOR_DEFAULTTONEAREST) == MonitorFromWindow(selfHwnd, MONITOR_DEFAULTTONEAREST)) {
        if (IsZoomed(fgHwnd)) {
            return false;
        }
        RECT fgRect {}, selfRect {};
        if (GetWindowRect(fgHwnd, &fgRect) && GetWindowRect(selfHwnd, &selfRect)) {
            if (fgRect.left <= selfRect.left && fgRect.top <= selfRect.top
                && fgRect.right >= selfRect.right && fgRect.bottom >= selfRect.bottom) {
                return false;
            }
        }
    }
    return true;
#else
    return true;
#endif
}

static int refreshIntervalMsForView(const QQuickItem* item)
{
    qreal hz = 60.0;
    if (item && item->window() && item->window()->screen()) {
        const qreal r = item->window()->screen()->refreshRate();
        if (r >= 24.0) {
            hz = r;
        }
    }
    return std::max(1, int(std::floor(1000.0 / hz)));
}

PianoRollView::PianoRollView(QQuickItem* parent)
    : muse::uicomponents::QuickPaintedView(parent), muse::Contextable(muse::iocCtxForQmlObject(this))
{
    setAcceptedMouseButtons(Qt::LeftButton);
    setFlag(ItemHasContents, true);
    setAntialiasing(true);

    m_repaintTimer.setInterval(refreshIntervalMsForView(this));
    m_repaintTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_repaintTimer, &QTimer::timeout, this, [this]() {
        if (!isVisible()) {
            m_repaintTimer.stop();
            m_particleClock.invalidate();
            return;
        }
        if (!isViewWindowFocused(this)) {
            m_particleClock.invalidate();
            return;
        }
        const int targetMs = refreshIntervalMsForView(this);
        if (m_repaintTimer.interval() != targetMs) {
            m_repaintTimer.setInterval(targetMs);
        }
        if (isVideoExportActive()) {
            m_isPlaying = false;
            m_repaintTimer.stop();
            m_frameClock.invalidate();
            m_particleClock.invalidate();
            return;
        }
        if (!m_isPlaying) {
            bool anyAlive = false;
            for (const Particle& p : m_particles) {
                if (p.alive) {
                    anyAlive = true;
                    break;
                }
            }
            if (!anyAlive) {
                m_repaintTimer.stop();
                m_particleClock.invalidate();
                return;
            }
        }
        update();
    });
}

void PianoRollView::init()
{
    if (m_initialized) {
        return;
    }
    m_initialized = true;

    context()->currentNotationChanged().onNotify(this, [this]() {
        onNotationChanged();
    });

    if (uiConfiguration()) {
        uiConfiguration()->currentThemeChanged().onNotify(this, [this]() {
            updateThemeColors();
            update();
        });
    }

    updateThemeColors();

    if (playbackController()) {
        playbackController()->isPlayingChanged().onNotify(this, [this]() {
            onPlaybackStateChanged();
        });

        playbackController()->currentPlaybackPositionChanged().onReceive(this, [this](muse::audio::secs_t posSec, muse::midi::tick_t) {
            if (isVideoExportActive()) {
                return;
            }
            m_anchorMs = std::max(0.0, double(posSec) * 1000.0);
            m_frameClock.restart();
            if (isVisible()) {
                update();
            }
        });
    }

    onNotationChanged();
    onPlaybackStateChanged();
}

INotationPtr PianoRollView::currentNotation() const
{
    return context() ? context()->currentNotation() : nullptr;
}

static mu::engraving::Score* activeMasterScore(const INotationPtr& notation)
{
    if (!notation || !notation->elements()) {
        return nullptr;
    }
    mu::engraving::Score* s = notation->elements()->msScore();
    return (s && s->masterScore()) ? s->masterScore() : s;
}

static void savePianoRollMetaTag(const INotationPtr& notation, const char16_t* tag, const muse::String& value)
{
    mu::engraving::Score* score = activeMasterScore(notation);
    if (!score) {
        return;
    }
    score->setMetaTag(tag, value);
}

static constexpr const char16_t* TAG_PR_LABEL_MODE = u"pianoRollLabelMode";
static constexpr const char16_t* TAG_PR_SHOW_RH = u"pianoRollShowRightHand";
static constexpr const char16_t* TAG_PR_SHOW_LH = u"pianoRollShowLeftHand";
static constexpr const char16_t* TAG_PR_FULL_88 = u"pianoRollFull88Keys";
static constexpr const char16_t* TAG_PR_SHOW_KEY_LABELS = u"pianoRollShowKeyLabels";
static constexpr const char16_t* TAG_PR_HIGHLIGHT_SCORE = u"pianoRollHighlightScoreNotes";
static constexpr const char16_t* TAG_PR_PARTICLE_EFFECT = u"pianoRollParticleEffect";
static constexpr const char16_t* TAG_PR_LOOKAHEAD = u"pianoRollLookahead";

static bool s_scoreNoteHighlightEnabled = false;
static bool s_videoExportActive = false;

bool PianoRollView::isScoreNoteHighlightEnabled()
{
    return NotationActionController::isScoreNoteHighlightEnabled();
}

bool PianoRollView::isSpanish() const
{
    return mu::notation::isSpanishUi();
}

bool PianoRollView::isVideoExportActive()
{
    return s_videoExportActive;
}

void PianoRollView::setVideoExportActive(bool active)
{
    s_videoExportActive = active;
}

void PianoRollView::setLabelMode(int mode)
{
    const auto m = static_cast<PianoRollLabelMode>(std::clamp(mode, 0, 3));
    if (m_labelMode == m) {
        return;
    }
    m_labelMode = m;
    savePianoRollMetaTag(currentNotation(), TAG_PR_LABEL_MODE, muse::String::number(int(m)));
    emit settingsChanged();
    update();
}

void PianoRollView::setShowRightHand(bool show)
{
    if (m_showRightHand == show) {
        return;
    }
    m_showRightHand = show;
    savePianoRollMetaTag(currentNotation(), TAG_PR_SHOW_RH, show ? u"1" : u"0");
    if (m_isPlaying && !m_repaintTimer.isActive()) {
        m_repaintTimer.start();
    }
    emit settingsChanged();
    update();
}

void PianoRollView::setShowLeftHand(bool show)
{
    if (m_showLeftHand == show) {
        return;
    }
    m_showLeftHand = show;
    savePianoRollMetaTag(currentNotation(), TAG_PR_SHOW_LH, show ? u"1" : u"0");
    if (m_isPlaying && !m_repaintTimer.isActive()) {
        m_repaintTimer.start();
    }
    emit settingsChanged();
    update();
}

void PianoRollView::setFull88Keys(bool full)
{
    if (m_full88Keys == full) {
        return;
    }
    m_full88Keys = full;
    savePianoRollMetaTag(currentNotation(), TAG_PR_FULL_88, full ? u"1" : u"0");
    computeKeyRange();
    m_lastKeyboardRect = QRectF(); // force key geometry rebuild
    emit settingsChanged();
    update();
}

void PianoRollView::setShowKeyLabels(bool show)
{
    if (m_showKeyLabels == show) {
        return;
    }
    m_showKeyLabels = show;
    savePianoRollMetaTag(currentNotation(), TAG_PR_SHOW_KEY_LABELS, show ? u"1" : u"0");
    emit settingsChanged();
    update();
}

void PianoRollView::setHighlightScoreNotes(bool enable)
{
    s_scoreNoteHighlightEnabled = enable;
    NotationActionController::setScoreNoteHighlightEnabled(enable);
    if (m_highlightScoreNotes == enable) {
        return;
    }
    m_highlightScoreNotes = enable;
    savePianoRollMetaTag(currentNotation(), TAG_PR_HIGHLIGHT_SCORE, enable ? u"1" : u"0");
    emit settingsChanged();
    update();
}

void PianoRollView::setLeftHandColor(const QColor& color)
{
    if (!color.isValid()) {
        return;
    }
    m_customLeftHandColor = color;
    m_leftHandColor = color;
    NotationActionController::setCustomLeftHandColor(color);
    emit handColorsChanged();
    update();
}

void PianoRollView::setRightHandColor(const QColor& color)
{
    if (!color.isValid()) {
        return;
    }
    m_customRightHandColor = color;
    m_accentColor = color;
    NotationActionController::setCustomRightHandColor(color);
    emit handColorsChanged();
    update();
}

void PianoRollView::resetHandColors()
{
    m_customLeftHandColor = QColor();
    m_customRightHandColor = QColor();
    NotationActionController::resetCustomHandColors();
    updateThemeColors();
    emit handColorsChanged();
    update();
}

void PianoRollView::setParticleEffect(int effect)
{
    const int clamped = std::clamp(effect, 0, 6);
    if (m_particleEffect == clamped) {
        return;
    }
    m_particleEffect = clamped;
    m_particles.clear();
    m_prevActiveKeys.clear();
    m_emitAccum = 0.0;
    m_particleClock.invalidate();
    savePianoRollMetaTag(currentNotation(), TAG_PR_PARTICLE_EFFECT, muse::String::number(clamped));
    emit settingsChanged();
    update();
}

void PianoRollView::setSelectedPartIndex(int index)
{
    const int maxIdx = std::max(0, int(m_availableParts.size()) - 1);
    const int clamped = std::clamp(index, 0, maxIdx);
    if (m_selectedPartIndex == clamped) {
        return;
    }
    m_selectedPartIndex = clamped;
    emit selectedPartIndexChanged();
    rebuildScoreCache();
    update();
}

void PianoRollView::setLookaheadSeconds(qreal secs)
{
    const qreal clamped = std::clamp(secs, 1.0, 5.0);
    if (qFuzzyCompare(m_lookaheadSeconds, clamped)) {
        return;
    }
    m_lookaheadSeconds = clamped;
    savePianoRollMetaTag(currentNotation(), TAG_PR_LOOKAHEAD, muse::String::fromQString(QString::number(clamped, 'f', 2)));
    emit settingsChanged();
    update();
}

void PianoRollView::setHorizontalZoom(qreal zoom)
{
    const qreal clamped = std::clamp(zoom, 0.6, 2.5);
    if (qFuzzyCompare(m_horizontalZoom, clamped)) {
        return;
    }
    m_horizontalZoom = clamped;
    m_lastKeyboardRect = QRectF();
    emit settingsChanged();
    update();
}

void PianoRollView::setScrollX(qreal scrollX)
{
    const qreal maxScroll = std::max(0.0, m_totalKeyboardWidth - width());
    const qreal clamped = std::clamp(scrollX, 0.0, maxScroll);
    if (qFuzzyCompare(m_scrollX, clamped)) {
        return;
    }
    m_scrollX = clamped;
    m_lastKeyboardRect = QRectF();
    emit settingsChanged();
    update();
}

void PianoRollView::resetZoom()
{
    if (qFuzzyCompare(m_horizontalZoom, 1.0) && qFuzzyIsNull(m_scrollX)) {
        return;
    }
    m_horizontalZoom = 1.0;
    m_scrollX = 0.0;
    m_lastKeyboardRect = QRectF();
    emit settingsChanged();
    update();
}

void PianoRollView::updateThemeColors()
{
    if (!uiConfiguration()) {
        return;
    }
    const auto& themeValues = uiConfiguration()->currentTheme().values;
    auto readColor = [&themeValues](muse::ui::ThemeStyleKey key, const QColor& fallback) -> QColor {
        auto it = themeValues.find(key);
        if (it == themeValues.end()) {
            return fallback;
        }
        const QColor c(it.value().toString());
        return c.isValid() ? c : fallback;
    };

    m_bgPrimary = readColor(muse::ui::BACKGROUND_PRIMARY_COLOR, QColor(242, 243, 245));
    m_bgSecondary = readColor(muse::ui::BACKGROUND_SECONDARY_COLOR, QColor(230, 232, 236));
    m_strokeColor = readColor(muse::ui::STROKE_COLOR, QColor(180, 184, 192));
    m_fontPrimary = readColor(muse::ui::FONT_PRIMARY_COLOR, QColor(36, 38, 42));
    m_accentColor = readColor(muse::ui::ACCENT_COLOR, QColor(56, 132, 244));

    const qreal bgLum = 0.299 * m_bgPrimary.red() + 0.587 * m_bgPrimary.green() + 0.114 * m_bgPrimary.blue();
    m_isDarkTheme = (bgLum < 128.0);
    // Sober complementary teal/muted emerald tuned for both light and dark themes
    m_leftHandColor = m_isDarkTheme ? QColor(56, 178, 149) : QColor(34, 139, 126);

    // Load and apply user-picked custom hand colors if set
    if (!m_customLeftHandColor.isValid() || !m_customRightHandColor.isValid()) {
        QSettings s(QStringLiteral("MuseScoreRE"), QStringLiteral("PianoRoll"));
        const QString lc = s.value(QStringLiteral("leftHandColor")).toString();
        const QString rc = s.value(QStringLiteral("rightHandColor")).toString();
        if (!lc.isEmpty() && QColor(lc).isValid()) {
            m_customLeftHandColor = QColor(lc);
        }
        if (!rc.isEmpty() && QColor(rc).isValid()) {
            m_customRightHandColor = QColor(rc);
        }
    }
    if (m_customLeftHandColor.isValid()) {
        m_leftHandColor = m_customLeftHandColor;
    }
    if (m_customRightHandColor.isValid()) {
        m_accentColor = m_customRightHandColor;
    }
    emit handColorsChanged();
}

void PianoRollView::onNotationChanged()
{
    auto notation = currentNotation();
    if (!notation) {
        m_notes.clear();
        m_measureLines.clear();
        m_keyChanges.clear();
        m_selectedPitches.clear();
        m_prevActiveKeys.clear();
        m_particles.clear();
        m_labelCache.clear();
        m_maxNoteEndMs = 0.0;
        m_maxNoteDurationMs = 12000.0;
        m_totalDurationMs = 0.0;
        m_anchorMs = 0.0;
        m_repaintTimer.stop();
        m_particleClock.invalidate();
        update();
        return;
    }

    notation->notationChanged().onNotify(this, [this]() {
        rebuildScoreCache();
        update();
    }, Asyncable::Mode::SetReplace);

    notation->interaction()->selectionChanged().onNotify(this, [this]() {
        onSelectionChanged();
    }, Asyncable::Mode::SetReplace);

    // Load per-project Piano Roll preferences from <metaTag> (do NOT dirty the score on load).
    if (mu::engraving::Score* score = activeMasterScore(notation)) {
        const muse::String lblStr = score->metaTag(TAG_PR_LABEL_MODE);
        const int lblVal = lblStr.isEmpty() ? 3 : std::clamp(lblStr.toInt(), 0, 3);
        m_labelMode = static_cast<PianoRollLabelMode>(lblVal);

        const muse::String rhStr = score->metaTag(TAG_PR_SHOW_RH);
        m_showRightHand = rhStr.isEmpty() ? true : (rhStr != u"0");

        const muse::String lhStr = score->metaTag(TAG_PR_SHOW_LH);
        m_showLeftHand = lhStr.isEmpty() ? true : (lhStr != u"0");

        const muse::String fullStr = score->metaTag(TAG_PR_FULL_88);
        m_full88Keys = (fullStr == u"1");

        const muse::String keyLblStr = score->metaTag(TAG_PR_SHOW_KEY_LABELS);
        m_showKeyLabels = (keyLblStr == u"1");

        // Global Tools -> Highlight active notes setting is authoritative;
        // do not let legacy per-score metaTags silently disable/flip it.
        m_highlightScoreNotes = NotationActionController::isScoreNoteHighlightEnabled();
        s_scoreNoteHighlightEnabled = m_highlightScoreNotes;

        const muse::String fxStr = score->metaTag(TAG_PR_PARTICLE_EFFECT);
        m_particleEffect = fxStr.isEmpty() ? 0 : std::clamp(fxStr.toInt(), 0, 6);
        m_particles.clear();
        m_prevActiveKeys.clear();
        m_particleClock.invalidate();

        const muse::String laStr = score->metaTag(TAG_PR_LOOKAHEAD);
        bool ok = false;
        const qreal laVal = laStr.isEmpty() ? 2.8 : laStr.toQString().toDouble(&ok);
        m_lookaheadSeconds = ok ? std::clamp(laVal, 1.0, 5.0) : 2.8;

        m_lastKeyboardRect = QRectF();
        emit settingsChanged();
    }

    rebuildScoreCache();
    onSelectionChanged();
    update();
}

void PianoRollView::onPlaybackStateChanged()
{
    if (s_videoExportActive) {
        m_isPlaying = false;
        m_repaintTimer.stop();
        m_particleClock.invalidate();
        return;
    }
    const bool playing = playbackController() ? playbackController()->isPlaying() : false;
    if (m_isPlaying == playing) {
        return;
    }

    if (!playing) {
        m_anchorMs = currentDisplayMs();
        // Let any in-flight particles finish fading out gracefully before stopping the timer
        bool anyAlive = false;
        for (const Particle& p : m_particles) {
            if (p.alive) {
                anyAlive = true;
                break;
            }
        }
        if (!anyAlive) {
            m_repaintTimer.stop();
            m_particleClock.invalidate();
        }
    } else {
        m_frameClock.restart();
        if (isVisible()) {
            m_repaintTimer.setInterval(refreshIntervalMsForView(this));
            m_repaintTimer.start();
        } else {
            m_repaintTimer.stop();
            m_particleClock.invalidate();
        }
    }
    m_isPlaying = playing;
    update();
}

void PianoRollView::itemChange(ItemChange change, const ItemChangeData& value)
{
    muse::uicomponents::QuickPaintedView::itemChange(change, value);
    if (change == ItemVisibleHasChanged) {
        if (value.boolValue) {
            if (m_isPlaying && !s_videoExportActive && !m_repaintTimer.isActive()) {
                m_repaintTimer.setInterval(refreshIntervalMsForView(this));
                m_frameClock.restart();
                m_repaintTimer.start();
            }
            update();
        } else {
            m_repaintTimer.stop();
            m_particleClock.invalidate();
        }
    }
}

void PianoRollView::onSelectionChanged()
{
    auto notation = currentNotation();
    if (!notation) {
        return;
    }

    m_selectedPitches.clear();
    auto selection = notation->interaction()->selection();
    if (selection && !selection->isNone()) {
        const auto notes = selection->notes();
        for (const Note* n : notes) {
            if (n) {
                m_selectedPitches.insert(n->pitch());
            }
        }

        // Static jump when playback is paused: jump the falling-notes cascade immediately
        // to the selected element's exact repeat-list time without pressing Play.
        if (isVideoExportActive()) {
            m_isPlaying = false;
            m_repaintTimer.stop();
            m_frameClock.invalidate();
            m_particleClock.invalidate();
            return;
        }
        if (!m_isPlaying) {
            int selTick = -1;
            if (!notes.empty() && notes.front()) {
                selTick = notes.front()->tick().ticks();
            } else if (selection->isRange() && selection->startMeasureBase()) {
                selTick = selection->startMeasureBase()->tick().ticks();
            } else if (!selection->elements().empty() && selection->elements().front()) {
                selTick = selection->elements().front()->tick().ticks();
            }

            if (selTick >= 0 && notation->elements()) {
                Score* score = notation->elements()->msScore();
                if (score) {
                    const RepeatList& rl = score->repeatList();
                    const int utick = rl.tick2utick(selTick);
                    m_anchorMs = std::max(0.0, rl.utick2utime(utick) * 1000.0);
                    m_frameClock.restart();
                }
            }
        }
    }

    update();
}

void PianoRollView::rebuildScoreCache()
{
    m_notes.clear();
    m_measureLines.clear();
    m_keyChanges.clear();
    m_maxNoteEndMs = 0.0;
    m_maxNoteDurationMs = 12000.0;
    m_totalDurationMs = 0.0;
    m_scoreUsesEnglish = 0;

    auto notation = currentNotation();
    if (!notation || !notation->elements()) {
        return;
    }
    Score* score = notation->elements()->msScore();
    if (!score || score->nstaves() == 0) {
        return;
    }

    // Detect active fork label scheme (for Auto label mode).
    for (const Staff* staff : score->staves()) {
        const StaffType* st = staff ? staff->staffType(Fraction(0, 1)) : nullptr;
        if (st && st->noteHeadScheme() == NoteHeadScheme::HEAD_PITCHNAME_ROUNDED_SQUARE) {
            m_scoreUsesEnglish = 1;
            break;
        }
    }

    const RepeatList& rl = score->repeatList();
    const staff_idx_t nStaves = score->nstaves();
    const size_t nTracks = nStaves * VOICES;

    // Populate available instruments (parts) and default to the first one so
    // multiple instruments never overlap in the live Piano Roll.
    const auto& scoreParts = score->parts();
    QVariantList newParts;
    newParts.reserve(int(scoreParts.size()));
    for (size_t i = 0; i < scoreParts.size(); ++i) {
        const Part* pt = scoreParts[i];
        QString label = pt ? pt->partName().toQString().trimmed() : QString();
        if (label.isEmpty() && pt) {
            label = pt->instrumentName().toQString().trimmed();
        }
        if (label.isEmpty()) {
            label = mu::notation::reTr("Instrument %1", "Instrumento %1").arg(i + 1);
        }
        QVariantMap item;
        item.insert(QStringLiteral("label"), label);
        item.insert(QStringLiteral("value"), int(i));
        newParts.push_back(item);
    }
    if (newParts != m_availableParts) {
        m_availableParts = newParts;
        emit availablePartsChanged();
    }
    const int clampedPartIdx = newParts.isEmpty() ? 0 : std::clamp(m_selectedPartIndex, 0, int(newParts.size()) - 1);
    if (clampedPartIdx != m_selectedPartIndex) {
        m_selectedPartIndex = clampedPartIdx;
        emit selectedPartIndexChanged();
    }

    std::unordered_set<staff_idx_t> allowedStaves;
    staff_idx_t firstStaffIdx = 0;
    size_t partStaffCount = 0;
    bool partSingleIsBassClef = false;
    if (!scoreParts.empty() && clampedPartIdx < int(scoreParts.size()) && scoreParts[clampedPartIdx]) {
        const Part* selPart = scoreParts[clampedPartIdx];
        bool firstSet = false;
        for (const Staff* st : selPart->staves()) {
            if (!st) {
                continue;
            }
            const staff_idx_t idx = st->idx();
            allowedStaves.insert(idx);
            if (!firstSet || idx < firstStaffIdx) {
                firstStaffIdx = idx;
                firstSet = true;
            }
        }
        partStaffCount = allowedStaves.size();
        if (partStaffCount == 1 && !selPart->staves().empty() && selPart->staves().front()) {
            const ClefType ct = selPart->staves().front()->defaultClefType().concertClef;
            partSingleIsBassClef = (ct == ClefType::F
                                    || ct == ClefType::F15_MB
                                    || ct == ClefType::F8_VB
                                    || ct == ClefType::F_8VA
                                    || ct == ClefType::F_15MA
                                    || ct == ClefType::F_B
                                    || ct == ClefType::F_C
                                    || ct == ClefType::F_F18C
                                    || ct == ClefType::F_19C);
        }
    }
    const bool filterByPart = !allowedStaves.empty();
    const Staff* topStaff = filterByPart ? score->staff(firstStaffIdx) : score->staff(0);

    int minPitch = PIANO_MAX_MIDI;
    int maxPitch = PIANO_MIN_MIDI;

    for (const RepeatSegment* rs : rl) {
        if (!rs) {
            continue;
        }
        const int tickOffset = rs->utick - rs->tick;
        for (const Measure* m : rs->measureList()) {
            if (!m) {
                continue;
            }
            const int mUtick = m->tick().ticks() + tickOffset;
            const double mMs = rl.utick2utime(mUtick) * 1000.0;

            PianoRollMeasureLine ml;
            ml.ms = mMs;
            ml.utick = mUtick;
            ml.measureNumber = m->no() + 1;
            m_measureLines.push_back(ml);

            if (topStaff) {
                const int mKey = int(topStaff->key(m->tick()));
                if (m_keyChanges.empty() || m_keyChanges.back().key != mKey) {
                    m_keyChanges.push_back({ mMs, mKey });
                }
            }

            for (Segment* seg = m->first(SegmentType::ChordRest); seg; seg = seg->next(SegmentType::ChordRest)) {
                const int rawTick = seg->tick().ticks();
                const int startUtick = rawTick + tickOffset;
                const double startMs = rl.utick2utime(startUtick) * 1000.0;

                for (track_idx_t tr = 0; tr < nTracks; ++tr) {
                    const staff_idx_t sIdx = tr / VOICES;
                    if (filterByPart && allowedStaves.find(sIdx) == allowedStaves.end()) {
                        continue;
                    }
                    EngravingItem* el = seg->element(tr);
                    if (!el || !el->isChord()) {
                        continue;
                    }
                    const Chord* chord = toChord(el);
                    const bool isGrace = chord->isGrace();

                    for (const Note* note : chord->notes()) {
                        if (!note) {
                            continue;
                        }
                        // Merge tied notes into one continuous falling bar.
                        if (note->tieBack()) {
                            continue;
                        }

                        const int pitch = std::clamp(note->pitch(), PIANO_MIN_MIDI, PIANO_MAX_MIDI);
                        minPitch = std::min(minPitch, pitch);
                        maxPitch = std::max(maxPitch, pitch);

                        double noteStartMs = startMs;
                        double noteEndMs = startMs;

                        if (isGrace) {
                            noteStartMs = std::max(0.0, startMs - GRACE_VISUAL_MS);
                            noteEndMs = startMs;
                        } else {
                            int totalTicks = std::max(1, chord->actualTicks().ticks());
                            const Note* cur = note;
                            int safety = 0;
                            while (cur && cur->tieFor() && cur->tieFor()->endNote() && safety < 64) {
                                const Note* nextN = cur->tieFor()->endNote();
                                if (nextN->chord()) {
                                    totalTicks += std::max(0, nextN->chord()->actualTicks().ticks());
                                }
                                cur = nextN;
                                ++safety;
                            }
                            noteEndMs = rl.utick2utime(startUtick + totalTicks) * 1000.0;
                            if (noteEndMs <= noteStartMs + 10.0) {
                                noteEndMs = noteStartMs + 40.0;
                            }
                        }

                        PianoRollNote prn;
                        prn.startMs = noteStartMs;
                        prn.endMs = noteEndMs;
                        prn.utick = startUtick;
                        prn.rawTick = rawTick;
                        prn.pitch = pitch;
                        prn.tpc = note->tpc();
                        prn.staffIdx = sIdx;
                        prn.isBlackKey = isBlackMidi(pitch);
                        prn.isRightHand = filterByPart
                            ? ((partStaffCount == 1) ? !partSingleIsBassClef : (sIdx == firstStaffIdx))
                            : (sIdx == 0);
                        prn.isGrace = isGrace;
                        m_notes.push_back(prn);

                        m_maxNoteEndMs = std::max(m_maxNoteEndMs, noteEndMs);
                        m_maxNoteDurationMs = std::max(m_maxNoteDurationMs, noteEndMs - noteStartMs);
                    }
                }
            }
        }
    }

    std::sort(m_notes.begin(), m_notes.end(), [](const PianoRollNote& a, const PianoRollNote& b) {
        if (a.startMs != b.startMs) {
            return a.startMs < b.startMs;
        }
        return a.pitch < b.pitch;
    });

    std::sort(m_measureLines.begin(), m_measureLines.end(), [](const PianoRollMeasureLine& a, const PianoRollMeasureLine& b) {
        return a.ms < b.ms;
    });

    std::sort(m_keyChanges.begin(), m_keyChanges.end(), [](const PianoRollKeyChange& a, const PianoRollKeyChange& b) {
        return a.ms < b.ms;
    });

    m_totalDurationMs = m_maxNoteEndMs;

    if (minPitch <= maxPitch) {
        // Add a comfortable margin of ~3 semitones and at least ~2.5 octaves for readable keys.
        int lo = std::max(PIANO_MIN_MIDI, minPitch - 3);
        int hi = std::min(PIANO_MAX_MIDI, maxPitch + 3);
        if (hi - lo < 28) {
            const int mid = (lo + hi) / 2;
            lo = std::max(PIANO_MIN_MIDI, mid - 14);
            hi = std::min(PIANO_MAX_MIDI, lo + 28);
        }
        m_autoMinMidi = snapDownToWhite(lo);
        while (m_autoMinMidi > PIANO_MIN_MIDI && isBlackMidi(m_autoMinMidi - 1)) {
            m_autoMinMidi = snapDownToWhite(m_autoMinMidi - 1);
        }
        m_autoMaxMidi = snapUpToWhite(hi);
        while (m_autoMaxMidi < PIANO_MAX_MIDI && isBlackMidi(m_autoMaxMidi + 1)) {
            m_autoMaxMidi = snapUpToWhite(m_autoMaxMidi + 1);
        }
    } else {
        m_autoMinMidi = 36; // C2
        m_autoMaxMidi = 84; // C6
    }

    computeKeyRange();
    m_lastKeyboardRect = QRectF();
}

void PianoRollView::computeKeyRange()
{
    if (m_full88Keys) {
        m_visibleMinMidi = PIANO_MIN_MIDI;
        m_visibleMaxMidi = PIANO_MAX_MIDI;
    } else {
        m_visibleMinMidi = m_autoMinMidi;
        m_visibleMaxMidi = m_autoMaxMidi;
    }
}

void PianoRollView::buildKeyGeometries(const QRectF& keyboardRect)
{
    m_keys.clear();
    m_keyRectByMidi.clear();
    m_lastKeyboardRect = keyboardRect;

    int whiteCount = 0;
    for (int m = m_visibleMinMidi; m <= m_visibleMaxMidi; ++m) {
        if (isWhiteMidi(m)) {
            ++whiteCount;
        }
    }
    if (whiteCount <= 0) {
        return;
    }

    const qreal baseWhiteW = keyboardRect.width() / qreal(whiteCount);
    const qreal whiteW = baseWhiteW * m_horizontalZoom;
    m_totalKeyboardWidth = whiteW * qreal(whiteCount);

    const qreal maxScroll = std::max(0.0, m_totalKeyboardWidth - keyboardRect.width());
    m_scrollX = std::clamp(m_scrollX, 0.0, maxScroll);

    const qreal startX = (m_totalKeyboardWidth < keyboardRect.width())
        ? (keyboardRect.width() - m_totalKeyboardWidth) * 0.5
        : -m_scrollX;

    const qreal whiteH = keyboardRect.height();
    const qreal blackW = whiteW * 0.62;
    const qreal blackH = whiteH * 0.62;

    qreal curX = keyboardRect.left() + startX;
    for (int m = m_visibleMinMidi; m <= m_visibleMaxMidi; ++m) {
        if (isWhiteMidi(m)) {
            KeyGeometry kg;
            kg.midi = m;
            kg.isBlack = false;
            kg.rect = QRectF(curX, keyboardRect.top(), whiteW, whiteH);
            m_keys.push_back(kg);
            m_keyRectByMidi[m] = kg.rect;
            curX += whiteW;
        }
    }

    // Place black keys centered on the boundary between their adjacent white keys.
    for (int m = m_visibleMinMidi; m <= m_visibleMaxMidi; ++m) {
        if (isBlackMidi(m)) {
            auto prevIt = m_keyRectByMidi.find(m - 1);
            if (prevIt == m_keyRectByMidi.end()) {
                continue;
            }
            const qreal bx = prevIt->second.right() - blackW * 0.5;
            KeyGeometry kg;
            kg.midi = m;
            kg.isBlack = true;
            kg.rect = QRectF(bx, keyboardRect.top(), blackW, blackH);
            m_keys.push_back(kg);
            m_keyRectByMidi[m] = kg.rect;
        }
    }
}

double PianoRollView::currentDisplayMs() const
{
    if (!isVideoExportActive() && m_isPlaying && m_frameClock.isValid()) {
        return m_anchorMs + double(m_frameClock.elapsed());
    }
    return m_anchorMs;
}

int PianoRollView::activeKeyAtMs(double ms) const
{
    if (m_keyChanges.empty()) {
        return 0;
    }
    auto it = std::upper_bound(m_keyChanges.begin(), m_keyChanges.end(), ms,
                               [](double t, const PianoRollKeyChange& kc) { return t < kc.ms; });
    if (it == m_keyChanges.begin()) {
        return m_keyChanges.front().key;
    }
    return std::prev(it)->key;
}

bool PianoRollView::useEnglishLabels() const
{
    switch (m_labelMode) {
    case PianoRollLabelMode::Solfege:
        return false;
    case PianoRollLabelMode::English:
        return true;
    case PianoRollLabelMode::Auto:
    default:
        return m_scoreUsesEnglish == 1;
    }
}

void PianoRollView::noteLabelParts(int tpc, int pitch, QString& baseOut, QString& accOut) const
{
    const bool eng = useEnglishLabels();
    const int cacheKey = (eng ? (1 << 16) : 0) | ((tpc & 0xFF) << 8) | (pitch & 0xFF);
    if (auto it = m_labelCache.find(cacheKey); it != m_labelCache.end()) {
        baseOut = it->second.base;
        accOut = it->second.acc;
        return;
    }

    if (tpcIsValid(tpc)) {
        String baseStr;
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
                accOut = QStringLiteral(u"\U0001D12B"); // 𝄫
                break;
            case AccidentalVal::FLAT:
                accOut = QStringLiteral(u"\u266D"); // ♭
                break;
            case AccidentalVal::SHARP:
                accOut = QStringLiteral(u"\u266F"); // ♯
                break;
            case AccidentalVal::SHARP2:
                accOut = QStringLiteral(u"\U0001D12A"); // 𝄪
                break;
            default:
                accOut.clear();
                break;
            }
            m_labelCache.emplace(cacheKey, CachedLabel { baseOut, accOut });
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
    m_labelCache.emplace(cacheKey, CachedLabel { baseOut, accOut });
}

void PianoRollView::paint(QPainter* painter)
{
    const qreal w = width();
    const qreal h = height();
    if (w <= 4.0 || h <= 20.0) {
        return;
    }

    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::TextAntialiasing, true);

    const qreal keyboardH = std::clamp(h * 0.24, 52.0, 92.0);
    const QRectF rollRect(0.0, 0.0, w, std::max(0.0, h - keyboardH));
    const QRectF keyboardRect(0.0, rollRect.bottom(), w, keyboardH);

    if (keyboardRect != m_lastKeyboardRect || m_keys.empty()) {
        buildKeyGeometries(keyboardRect);
    }

    // Native MuseScore theme background
    painter->fillRect(rollRect, m_bgPrimary);

    const double nowMs = currentDisplayMs();
    const double lookaheadMs = m_lookaheadSeconds * 1000.0;

    std::unordered_map<int, int> activeKeys;
    paintGuides(painter, rollRect, nowMs, lookaheadMs);
    paintFallingNotes(painter, rollRect, nowMs, lookaheadMs, activeKeys);
    if (m_particleEffect > 0) {
        updateAndPaintParticles(painter, rollRect, activeKeys);
    }

    // Clean separator line between cascade and keyboard using theme strokeColor + subtle accent glow
    QColor hitLine = m_strokeColor;
    hitLine.setAlpha(m_isDarkTheme ? 210 : 230);
    painter->setPen(QPen(hitLine, 1.0));
    painter->drawLine(QPointF(rollRect.left(), rollRect.bottom() - 0.5),
                      QPointF(rollRect.right(), rollRect.bottom() - 0.5));

    // Include statically selected pitches when playback is paused
    if (!m_isPlaying) {
        for (int p : m_selectedPitches) {
            activeKeys[p] |= KEY_ACTIVE_SEL;
        }
    }

    paintKeyboard(painter, keyboardRect, activeKeys);
}

void PianoRollView::paintGuides(QPainter* painter, const QRectF& rollRect, double nowMs, double lookaheadMs)
{
    if (rollRect.height() <= 0.0) {
        return;
    }

    painter->save();
    painter->setClipRect(rollRect);

    // Only subtle vertical guide lines on every C (Do) for a clean view
    QColor cLine = m_strokeColor;
    cLine.setAlpha(m_isDarkTheme ? 90 : 120);

    for (int m = m_visibleMinMidi; m <= m_visibleMaxMidi; ++m) {
        if (m % 12 != 0 || isBlackMidi(m)) {
            continue;
        }
        auto it = m_keyRectByMidi.find(m);
        if (it == m_keyRectByMidi.end()) {
            continue;
        }
        const QRectF& kr = it->second;
        painter->setPen(QPen(cLine, 1.0));
        painter->drawLine(QPointF(kr.left(), rollRect.top()),
                          QPointF(kr.left(), rollRect.bottom()));
    }

    // Horizontal measure lines with discrete bar numbers using MuseScore's standard UI font & secondary color
    const double maxMs = nowMs + lookaheadMs;
    auto it = std::lower_bound(m_measureLines.begin(), m_measureLines.end(), nowMs - 200.0,
                               [](const PianoRollMeasureLine& ml, double t) { return ml.ms < t; });

    QFont barFont;
    if (uiConfiguration()) {
        barFont.setFamily(QString::fromStdString(uiConfiguration()->fontFamily()));
        barFont.setPixelSize(std::max(10, uiConfiguration()->fontSize() - 2));
    } else {
        barFont.setPixelSize(10);
    }
    painter->setFont(barFont);

    QColor barLineColor = m_strokeColor;
    barLineColor.setAlpha(m_isDarkTheme ? 95 : 135);
    QColor barTextColor = m_fontPrimary;
    barTextColor.setAlpha(155);

    for (; it != m_measureLines.end() && it->ms <= maxMs; ++it) {
        const double frac = (it->ms - nowMs) / lookaheadMs;
        if (frac < 0.0 || frac > 1.0) {
            continue;
        }
        const qreal y = rollRect.bottom() - frac * rollRect.height();
        painter->setPen(QPen(barLineColor, 1.0));
        painter->drawLine(QPointF(rollRect.left(), y), QPointF(rollRect.right(), y));

        painter->setPen(barTextColor);
        painter->drawText(QPointF(rollRect.left() + 6.0, y - 3.0), QString::number(it->measureNumber));
    }

    painter->restore();
}

void PianoRollView::paintFallingNotes(QPainter* painter, const QRectF& rollRect, double nowMs, double lookaheadMs,
                                      std::unordered_map<int, int>& activeKeysOut)
{
    if (m_notes.empty() || rollRect.height() <= 0.0) {
        return;
    }

    const double maxMs = nowMs + lookaheadMs;
    const qreal pixelsPerMs = rollRect.height() / lookaheadMs;
    const bool drawLabels = (m_labelMode != PianoRollLabelMode::Hidden);

    QFont labelFont(QStringLiteral("Poppins"));
    labelFont.setBold(true);
    QFont accFont(QStringLiteral("Leland Text"));

    // Binary search for notes that could overlap [nowMs, maxMs] using exact max note duration.
    const double lookbackMs = std::max(12000.0, m_maxNoteDurationMs + 500.0);
    auto it = std::lower_bound(m_notes.begin(), m_notes.end(), nowMs - lookbackMs,
                               [](const PianoRollNote& n, double t) { return n.startMs < t; });

    painter->save();
    painter->setClipRect(rollRect);

    for (; it != m_notes.end() && it->startMs <= maxMs; ++it) {
        const PianoRollNote& n = *it;
        if (n.endMs < nowMs) {
            continue;
        }
        if (n.isRightHand && !m_showRightHand) {
            continue;
        }
        if (!n.isRightHand && !m_showLeftHand) {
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
        const qreal xPad = n.isBlackKey ? 0.5 : 1.0;
        const qreal barW = std::max(3.0, kr.width() - 2.0 * xPad);
        const qreal barX = kr.left() + xPad;

        const qreal yBottom = rollRect.bottom() - (n.startMs - nowMs) * pixelsPerMs;
        const qreal yTop = rollRect.bottom() - (n.endMs - nowMs) * pixelsPerMs;
        // Keep a clean 2.5 px vertical gap between repeated consecutive notes.
        const qreal barH = std::max(4.0, (yBottom - yTop) - 2.5);
        const QRectF barRect(barX, yBottom - barH, barW, barH);

        const QColor baseColor = n.isRightHand ? m_accentColor : m_leftHandColor;
        QColor fill = n.isBlackKey ? baseColor.darker(m_isDarkTheme ? 128 : 118) : baseColor;
        const QColor unlitFill = fill;
        if (isActive) {
            fill = m_isDarkTheme ? fill.lighter(118) : mixColors(fill, Qt::white, 0.16);
        }
        if (n.isGrace) {
            fill.setAlpha(210);
        }

        QColor border = isActive ? fill.lighter(135) : fill.darker(m_isDarkTheme ? 130 : 122);
        border.setAlpha(isActive ? 235 : 165);

        const qreal radius = std::min({ 3.5, barW * 0.28, barH * 0.35 });
        painter->setPen(QPen(border, isActive ? 1.4 : 0.8));
        painter->setBrush(fill);
        painter->drawRoundedRect(barRect, radius, radius);

        if (drawLabels && barW >= 14.0 && barH >= 14.0) {
            QString baseTxt;
            QString accTxt;
            noteLabelParts(n.tpc, n.pitch, baseTxt, accTxt);

            int pxSize = std::clamp(int(std::min(barW * 0.46, 12.5)), 8, 13);
            static int s_cachedBasePx = -1;
            static int s_cachedAccPx = -1;
            static QFont s_cachedBaseFont(QStringLiteral("Poppins"));
            static QFont s_cachedAccFont(QStringLiteral("Leland Text"));
            static QFontMetricsF s_cachedBaseFm(s_cachedBaseFont);
            static QFontMetricsF s_cachedAccFm(s_cachedAccFont);

            auto getMetrics = [&](int basePx, int accPx) {
                if (s_cachedBasePx != basePx) {
                    s_cachedBasePx = basePx;
                    s_cachedBaseFont.setBold(true);
                    s_cachedBaseFont.setPixelSize(basePx);
                    s_cachedBaseFm = QFontMetricsF(s_cachedBaseFont);
                }
                if (s_cachedAccPx != accPx) {
                    s_cachedAccPx = accPx;
                    s_cachedAccFont.setPixelSize(accPx);
                    s_cachedAccFm = QFontMetricsF(s_cachedAccFont);
                }
            };

            const int maxAccForHeight = std::max(5, int(barH) - 3);
            const int accPxBase = std::min(std::max(pxSize, 5), maxAccForHeight);
            getMetrics(pxSize, accPxBase);
            qreal baseW = s_cachedBaseFm.horizontalAdvance(baseTxt);
            qreal accW = accTxt.isEmpty() ? 0.0 : s_cachedAccFm.horizontalAdvance(accTxt);
            qreal gap = accTxt.isEmpty() ? 0.0 : 0.6;
            qreal totalW = baseW + gap + accW;

            if (totalW > barW - 2.0 && pxSize > 8) {
                pxSize = std::max(8, pxSize - 2);
                const int accPxSmall = std::min(std::max(pxSize, 5), maxAccForHeight);
                getMetrics(pxSize, accPxSmall);
                baseW = s_cachedBaseFm.horizontalAdvance(baseTxt);
                accW = accTxt.isEmpty() ? 0.0 : s_cachedAccFm.horizontalAdvance(accTxt);
                gap = accTxt.isEmpty() ? 0.0 : 0.3;
                totalW = baseW + gap + accW;
            }

            if (totalW <= barW - 1.5) {
                painter->setPen(contrastingTextColor(unlitFill));
                const qreal textAreaH = std::min(barRect.height(), 24.0);
                const qreal textAreaTop = std::max(barRect.top(), barRect.bottom() - textAreaH);
                const qreal startX = barRect.center().x() - totalW * 0.5;
                const qreal baseY = textAreaTop + (textAreaH + s_cachedBaseFm.ascent() - s_cachedBaseFm.descent()) * 0.5;

                painter->setFont(s_cachedBaseFont);
                painter->drawText(QPointF(startX, baseY), baseTxt);

                if (!accTxt.isEmpty()) {
                    painter->setFont(s_cachedAccFont);
                    const qreal accYOffset = (barH >= 18.0) ? -0.5 : 0.5;
                    painter->drawText(QPointF(startX + baseW + gap, baseY + accYOffset), accTxt);
                }
            }
        }
    }

    painter->restore();
}

void PianoRollView::updateAndPaintParticles(QPainter* painter, const QRectF& rollRect,
                                            const std::unordered_map<int, int>& activeKeys)
{
    const bool isPlaying = m_isPlaying;
    constexpr size_t MAX_PARTICLES = 480;
    if (m_particles.size() < MAX_PARTICLES) {
        m_particles.resize(MAX_PARTICLES);
    }

    auto buildGlowSprite = [](const QColor& col) -> QImage {
        constexpr int S = 64;
        QImage img(S, S, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter sp(&img);
        sp.setRenderHint(QPainter::Antialiasing, true);
        QRadialGradient rg(QPointF(S * 0.5, S * 0.5), S * 0.5);
        QColor c0 = col.lighter(155);
        c0.setAlpha(205);
        QColor c1 = col;
        c1.setAlpha(95);
        QColor c2 = col;
        c2.setAlpha(0);
        rg.setColorAt(0.0, c0);
        rg.setColorAt(0.45, c1);
        rg.setColorAt(1.0, c2);
        sp.setPen(Qt::NoPen);
        sp.setBrush(rg);
        sp.drawEllipse(QRectF(0, 0, S, S));
        return img;
    };
    if (m_leftGlowSprite.isNull() || m_cachedLeftSpriteCol != m_leftHandColor) {
        m_cachedLeftSpriteCol = m_leftHandColor;
        m_leftGlowSprite = buildGlowSprite(m_leftHandColor);
    }
    if (m_rightGlowSprite.isNull() || m_cachedRightSpriteCol != m_accentColor) {
        m_cachedRightSpriteCol = m_accentColor;
        m_rightGlowSprite = buildGlowSprite(m_accentColor);
    }

    static thread_local std::mt19937 rng { 1337u };
    auto randF = [](float lo, float hi) -> float {
        std::uniform_real_distribution<float> dist(lo, hi);
        return dist(rng);
    };

    bool hasLiveParticles = false;
    for (const Particle& p : m_particles) {
        if (p.alive) {
            hasLiveParticles = true;
            break;
        }
    }

    float dt = 0.0f;
    if (isPlaying || hasLiveParticles) {
        dt = 1.0f / 60.0f;
        if (m_particleClock.isValid()) {
            dt = float(std::clamp(double(m_particleClock.nsecsElapsed()) * 1e-9, 0.0, 0.05));
        }
        m_particleClock.restart();
    } else {
        // Paused with no fading particles: never accumulate or step time on key/Shift repaints!
        m_particleClock.invalidate();
    }

    size_t writeCursor = 0;
    auto spawn = [&](const Particle& p) {
        for (size_t i = 0; i < MAX_PARTICLES; ++i) {
            const size_t idx = (writeCursor + i) % MAX_PARTICLES;
            if (!m_particles[idx].alive) {
                m_particles[idx] = p;
                m_particles[idx].alive = true;
                writeCursor = (idx + 1) % MAX_PARTICLES;
                return;
            }
        }
        m_particles[writeCursor] = p;
        m_particles[writeCursor].alive = true;
        writeCursor = (writeCursor + 1) % MAX_PARTICLES;
    };

    auto spawnForKey = [&](int midi, int handFlag, bool isBurst) {
        auto it = m_keyRectByMidi.find(midi);
        if (it == m_keyRectByMidi.end()) {
            return;
        }
        const QRectF& kr = it->second;
        const bool isRight = (handFlag & 1) != 0;
        const float cx = float(kr.center().x());
        const float halfW = float(kr.width() * 0.45);
        const float hitY = float(rollRect.bottom() - 1.0);

        switch (m_particleEffect) {
        case 1: { // Chispas (Sparks)
            const int count = isBurst ? 11 : 1;
            for (int k = 0; k < count; ++k) {
                Particle p;
                p.kind = 1;
                p.isRight = isRight;
                p.x = cx + randF(-halfW, halfW);
                p.y = hitY;
                p.vx = randF(-95.0f, 95.0f);
                p.vy = isBurst ? randF(-220.0f, -85.0f) : randF(-130.0f, -55.0f);
                p.size = randF(1.8f, 3.6f);
                p.life = randF(0.32f, 0.72f);
                spawn(p);
            }
            break;
        }
        case 2: { // Brillo (Glow/Flash)
            if (!isBurst) {
                break;
            }
            Particle p;
            p.kind = 2;
            p.isRight = isRight;
            p.x = cx;
            p.y = hitY;
            p.size = std::max(8.0f, float(kr.width()) * 0.9f);
            p.maxSize = p.size * 2.1f;
            p.life = 0.42f;
            spawn(p);
            break;
        }
        case 3: { // Humo (Smoke)
            const int count = isBurst ? 4 : 1;
            for (int k = 0; k < count; ++k) {
                Particle p;
                p.kind = 3;
                p.isRight = isRight;
                p.x = cx + randF(-halfW * 0.8f, halfW * 0.8f);
                p.y = hitY - randF(0.0f, 6.0f);
                p.vx = randF(-18.0f, 18.0f);
                p.vy = randF(-58.0f, -26.0f);
                p.size = randF(6.0f, 11.0f);
                p.maxSize = p.size * randF(2.4f, 3.4f);
                p.life = randF(0.85f, 1.45f);
                p.phase = randF(0.0f, 6.28f);
                spawn(p);
            }
            break;
        }
        case 4: { // Ondas (Ripples) - subtle single soft ring
            if (!isBurst) {
                break;
            }
            Particle p;
            p.kind = 4;
            p.isRight = isRight;
            p.x = cx;
            p.y = hitY;
            p.size = std::max(3.5f, float(kr.width()) * 0.32f);
            p.maxSize = std::clamp(float(kr.width()) * 2.55f, 24.0f, 52.0f);
            p.life = 0.52f;
            spawn(p);
            break;
        }
        case 5: { // Brasas (Embers)
            const int count = isBurst ? 6 : 1;
            for (int k = 0; k < count; ++k) {
                Particle p;
                p.kind = 5;
                p.isRight = isRight;
                p.x = cx + randF(-halfW, halfW);
                p.y = hitY;
                p.vx = randF(-14.0f, 14.0f);
                p.vy = randF(-95.0f, -42.0f);
                p.size = randF(2.0f, 4.4f);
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

    if (m_isPlaying) {
        // Burst on newly pressed keys (onset)
        for (const auto& [midi, handFlag] : activeKeys) {
            if (m_prevActiveKeys.find(midi) == m_prevActiveKeys.end()) {
                spawnForKey(midi, handFlag, true);
            }
        }
        // Softer continuous stream on sustained keys
        m_emitAccum += double(dt);
        const double emitInterval = (m_particleEffect == 1) ? 0.045
            : (m_particleEffect == 3) ? 0.085
            : (m_particleEffect == 5) ? 0.075 : 999.0;
        if (m_emitAccum >= emitInterval) {
            m_emitAccum = 0.0;
            for (const auto& [midi, handFlag] : activeKeys) {
                spawnForKey(midi, handFlag, false);
            }
        }
    }
    m_prevActiveKeys = activeKeys;

    painter->save();
    painter->setClipRect(rollRect);

    // Draw compact electric starburst crown flare matching reference (Estallido = 6)
    if (m_particleEffect == 6) {
        static double s_flareTimeSec = 0.0;
        if (isPlaying) {
            s_flareTimeSec += double(dt);
        }
        const double tSec = s_flareTimeSec;
        constexpr int N_SPIKES = 11;
        constexpr double PI_VAL = 3.14159265358979323846;

        for (const auto& [midi, handFlag] : activeKeys) {
            auto it = m_keyRectByMidi.find(midi);
            if (it == m_keyRectByMidi.end()) {
                continue;
            }
            const QRectF& kr = it->second;
            const qreal keyW = std::max(8.0, kr.width());
            const qreal cx = kr.center().x();
            const qreal cy = rollRect.bottom();
            const QColor baseCol = ((handFlag & 1) != 0) ? m_accentColor : m_leftHandColor;
            const QColor brightTip(
                qRound(baseCol.red() * 0.34 + 255 * 0.66),
                qRound(baseCol.green() * 0.34 + 255 * 0.66),
                qRound(baseCol.blue() * 0.34 + 255 * 0.66));

            const qreal auraR = keyW * 0.98;
            painter->setPen(Qt::NoPen);
            if (!m_leftGlowSprite.isNull() && !m_rightGlowSprite.isNull()) {
                const QImage& sprite = ((handFlag & 1) != 0) ? m_rightGlowSprite : m_leftGlowSprite;
                painter->save();
                painter->setOpacity(0.72);
                painter->drawImage(QRectF(cx - auraR, cy - auraR * 0.62, auraR * 2.0, auraR * 1.24), sprite);
                painter->restore();
            } else {
                QRadialGradient rg(QPointF(cx, cy), auraR);
                QColor a0 = brightTip;
                a0.setAlpha(135);
                QColor a1 = baseCol;
                a1.setAlpha(72);
                QColor a2 = baseCol;
                a2.setAlpha(0);
                rg.setColorAt(0.0, a0);
                rg.setColorAt(0.45, a1);
                rg.setColorAt(1.0, a2);
                painter->setPen(Qt::NoPen);
                painter->setBrush(rg);
                painter->drawEllipse(QPointF(cx, cy), auraR, auraR * 0.62);
            }

            // 2. Stubby solid spiky electric crown (tightly bounded, uniform sharp spikes)
            auto buildCrown = [&](double scaleH, double baseSpread) -> QPolygonF {
                QPolygonF poly;
                poly << QPointF(cx - keyW * baseSpread * 0.88, cy);
                for (int i = 0; i < N_SPIKES; ++i) {
                    const double u = double(i) / double(N_SPIKES - 1);
                    const double angle = (158.0 - u * 136.0) * (PI_VAL / 180.0);
                    const uint32_t h = uint32_t(midi * 2654435761u + (i + 1) * 2246822519u);
                    const double r01 = double(h & 0xFFFFu) / 65535.0;
                    const double speed = 8.0 + r01 * 9.0;
                    const double phase = r01 * 6.28318;
                    const double flicker = 0.78 + 0.22 * std::sin(tSec * speed + phase);
                    const bool isMajor = (i % 2 == 0);
                    const double spikeH = keyW * scaleH * (0.55 + r01 * 0.45) * flicker * (isMajor ? 1.18 : 0.78);
                    const double rawTx = cx + std::cos(angle) * (keyW * 0.34 + spikeH * 0.32);
                    const double tx = std::clamp(rawTx, cx - keyW * 0.90, cx + keyW * 0.90);
                    const double ty = cy - std::abs(std::sin(angle)) * (keyW * 0.22 + spikeH * 0.78);
                    poly << QPointF(tx, ty);
                    if (i < N_SPIKES - 1) {
                        const double va = (158.0 - (u + 0.5 / double(N_SPIKES - 1)) * 136.0) * (PI_VAL / 180.0);
                        const double vx = cx + std::cos(va) * keyW * 0.32;
                        const double vy = cy - std::abs(std::sin(va)) * keyW * (0.26 + r01 * 0.14) * scaleH;
                        poly << QPointF(vx, vy);
                    }
                }
                poly << QPointF(cx + keyW * baseSpread * 0.88, cy);
                return poly;
            };

            QColor outerCol = baseCol;
            outerCol.setAlpha(215);
            painter->setBrush(outerCol);
            painter->drawPolygon(buildCrown(0.56, 0.54), Qt::WindingFill);

            QColor innerCol = brightTip;
            innerCol.setAlpha(235);
            painter->setBrush(innerCol);
            painter->drawPolygon(buildCrown(0.42, 0.48), Qt::WindingFill);

            // 3. Solid glowing hit-edge bar
            QColor edgeCol = brightTip;
            edgeCol.setAlpha(235);
            painter->setBrush(edgeCol);
            painter->drawRect(QRectF(cx - keyW * 0.49, cy - 2.5, keyW * 0.98, 2.5));
        }
    }

    // Draw continuous contact glow bar under active keys when effect == Brillo (2)
    if (m_particleEffect == 2) {
        for (const auto& [midi, handFlag] : activeKeys) {
            auto it = m_keyRectByMidi.find(midi);
            if (it == m_keyRectByMidi.end()) {
                continue;
            }
            const QRectF& kr = it->second;
            const QColor baseCol = ((handFlag & 1) != 0) ? m_accentColor : m_leftHandColor;
            const qreal r = std::max(14.0, kr.width() * 1.1);
            const QImage& sprite = ((handFlag & 1) != 0) ? m_rightGlowSprite : m_leftGlowSprite;
            painter->drawImage(QRectF(kr.center().x() - r, rollRect.bottom() - r * 0.72, r * 2.0, r * 1.44), sprite);
        }
    }

    for (Particle& p : m_particles) {
        if (!p.alive) {
            continue;
        }
        p.age += dt;
        if (p.age >= p.life) {
            p.alive = false;
            continue;
        }
        const float t = p.age / p.life;
        const float invT = 1.0f - t;
        const QColor baseCol = p.isRight ? m_accentColor : m_leftHandColor;

        switch (p.kind) {
        case 1: { // Chispas (Sparks)
            p.vy += 260.0f * dt;
            p.x += p.vx * dt;
            p.y += p.vy * dt;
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
        case 2: { // Brillo burst
            const float rad = p.size + (p.maxSize - p.size) * t;
            const QImage& sprite = p.isRight ? m_rightGlowSprite : m_leftGlowSprite;
            painter->save();
            painter->setOpacity(std::clamp(double(invT * invT * 0.85f), 0.0, 1.0));
            painter->drawImage(QRectF(p.x - rad, p.y - rad * 0.72f, rad * 2.0f, rad * 1.44f), sprite);
            painter->restore();
            break;
        }
        case 3: { // Humo (Smoke)
            p.x += (p.vx + std::sin(p.age * 3.0f + p.phase) * 14.0f) * dt;
            p.y += p.vy * dt;
            const float rad = p.size + (p.maxSize - p.size) * t;
            QColor c = baseCol.lighter(115);
            c.setAlpha(qRound(68 * invT * (0.4f + 0.6f * std::min(1.0f, t * 4.0f))));
            painter->setPen(Qt::NoPen);
            painter->setBrush(c);
            painter->drawEllipse(QPointF(p.x, p.y), rad, rad);
            break;
        }
        case 4: { // Ondas (Ripples) - gentle fade & thinner stroke
            const float easeOut = 1.0f - invT * invT;
            const float rad = p.size + (p.maxSize - p.size) * easeOut;
            QColor ringCol = baseCol.lighter(135);
            ringCol.setAlpha(qRound(185 * invT));
            painter->setPen(QPen(ringCol, std::max(1.1f, 2.0f * invT)));
            painter->setBrush(Qt::NoBrush);
            painter->drawEllipse(QPointF(p.x, p.y), rad, rad * 0.52f);
            break;
        }
        case 5: { // Brasas (Embers)
            p.x += (p.vx + std::sin(p.age * 4.5f + p.phase) * 28.0f) * dt;
            p.y += p.vy * dt;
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
            p.alive = false;
            break;
        }
    }

    painter->restore();
}

void PianoRollView::paintKeyboard(QPainter* painter, const QRectF& keyboardRect, const std::unordered_map<int, int>& activeKeys)
{
    painter->save();
    painter->setClipRect(keyboardRect);

    // Matches native PianoKeyboardView background & key bevel aesthetic
    painter->fillRect(keyboardRect, QColor(36, 36, 39));

    const bool eng = useEnglishLabels();
    const bool useFlats = (activeKeyAtMs(currentDisplayMs()) < 0);

    QFont cFont;
    if (uiConfiguration()) {
        cFont.setFamily(QString::fromStdString(uiConfiguration()->fontFamily()));
        cFont.setPixelSize(std::max(8, uiConfiguration()->fontSize() - 2));
    } else {
        cFont.setPixelSize(9);
    }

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

    // White keys (native Qt::white mixed with theme accentColor / left-hand teal)
    for (const KeyGeometry& kg : m_keys) {
        if (kg.isBlack) {
            continue;
        }
        const auto it = activeKeys.find(kg.midi);
        const int flags = (it != activeKeys.end()) ? it->second : 0;

        QColor fill = Qt::white;
        if (flags & KEY_ACTIVE_RIGHT) {
            fill = mixColors(Qt::white, m_accentColor, 0.78);
        } else if (flags & KEY_ACTIVE_LEFT) {
            fill = mixColors(Qt::white, m_leftHandColor, 0.76);
        } else if (flags & KEY_ACTIVE_SEL) {
            fill = mixColors(Qt::white, m_accentColor, 0.50);
        }

        painter->setPen(QPen(QColor(60, 60, 64), 0.75));
        painter->setBrush(fill);
        painter->drawRoundedRect(kg.rect.adjusted(0.0, 0.0, -0.5, -1.0), 1.5, 1.5);

        const int pc = ((kg.midi % 12) + 12) % 12;
        if (m_showKeyLabels) {
            const int pxSize = std::clamp(int(std::min(kg.rect.width() * 0.42, 11.5)), 7, 11);
            keyFont.setPixelSize(pxSize);
            const QFontMetricsF fm(keyFont);
            const QString baseLbl = QString::fromLatin1(eng ? WHITE_ENG[pc] : WHITE_SOLF[pc]);
            QString lbl = baseLbl;
            if (pc == 0) {
                const int octave = (kg.midi / 12) - 1;
                const QString withOct = QStringLiteral("%1%2").arg(baseLbl).arg(octave);
                if (fm.horizontalAdvance(withOct) <= kg.rect.width() - 2.0) {
                    lbl = withOct;
                }
            }
            if (kg.rect.width() >= 11.0 && fm.horizontalAdvance(lbl) <= kg.rect.width() - 1.5) {
                painter->setFont(keyFont);
                const QColor txtColor = flags ? contrastingTextColor(fill)
                    : (pc == 0 ? QColor(52, 56, 64) : QColor(102, 108, 118));
                painter->setPen(txtColor);
                painter->drawText(kg.rect.adjusted(0.0, 0.0, 0.0, -4.0), Qt::AlignHCenter | Qt::AlignBottom, lbl);
            }
        } else if (pc == 0 && kg.rect.width() >= 15.0) {
            const int octave = (kg.midi / 12) - 1;
            painter->setFont(cFont);
            painter->setPen(flags ? contrastingTextColor(fill) : QColor(110, 114, 120));
            const QString lbl = eng ? QStringLiteral("C%1").arg(octave) : QStringLiteral("Do%1").arg(octave);
            painter->drawText(kg.rect.adjusted(0.0, 0.0, 0.0, -4.0), Qt::AlignHCenter | Qt::AlignBottom, lbl);
        }
    }

    // Black keys with native two-piece subtle bevel shading (78,78,78 top / 56,56,58 bottom lip)
    const QColor blackTopBase(78, 78, 78);
    const QColor blackBottomBase(56, 56, 58);

    for (const KeyGeometry& kg : m_keys) {
        if (!kg.isBlack) {
            continue;
        }
        const auto it = activeKeys.find(kg.midi);
        const int flags = (it != activeKeys.end()) ? it->second : 0;

        QColor topFill = blackTopBase;
        QColor botFill = blackBottomBase;
        if (flags & KEY_ACTIVE_RIGHT) {
            topFill = mixColors(blackTopBase, m_accentColor, 0.88);
            botFill = mixColors(blackBottomBase, m_accentColor, 0.88);
        } else if (flags & KEY_ACTIVE_LEFT) {
            topFill = mixColors(blackTopBase, m_leftHandColor, 0.88);
            botFill = mixColors(blackBottomBase, m_leftHandColor, 0.88);
        } else if (flags & KEY_ACTIVE_SEL) {
            topFill = mixColors(blackTopBase, m_accentColor, 0.72);
            botFill = mixColors(blackBottomBase, m_accentColor, 0.72);
        }

        const qreal lipH = std::max(4.0, kg.rect.height() * 0.14);
        const QRectF topRect(kg.rect.left(), kg.rect.top(), kg.rect.width(), kg.rect.height() - lipH);
        const QRectF botRect(kg.rect.left(), topRect.bottom(), kg.rect.width(), lipH);

        painter->setPen(QPen(QColor(22, 22, 25), 0.8));
        painter->setBrush(botFill);
        painter->drawRoundedRect(kg.rect, 1.5, 1.5);

        painter->setPen(Qt::NoPen);
        painter->setBrush(topFill);
        painter->drawRoundedRect(topRect.adjusted(0.8, 0.6, -0.8, 0.0), 1.0, 1.0);

        if (m_showKeyLabels && topRect.width() >= 12.0) {
            const int pc = ((kg.midi % 12) + 12) % 12;
            const char* const* sharpTbl = eng ? BLACK_ENG_SHARP : BLACK_SOLF_SHARP;
            const char* const* flatTbl = eng ? BLACK_ENG_FLAT : BLACK_SOLF_FLAT;

            const QString sharpBase = QString::fromLatin1(sharpTbl[pc]);
            const QString flatBase = QString::fromLatin1(flatTbl[pc]);
            const QString sharpAcc = QStringLiteral(u"\u266F");
            const QString flatAcc = QStringLiteral(u"\u266D");

            // Show the key-signature-preferred spelling on top, secondary enharmonic underneath
            const QString topBase = useFlats ? flatBase : sharpBase;
            const QString topAcc = useFlats ? flatAcc : sharpAcc;
            const QString botBase = useFlats ? sharpBase : flatBase;
            const QString botAcc = useFlats ? sharpAcc : flatAcc;

            const bool drawBoth = topRect.height() >= 26.0;
            const qreal maxPx = drawBoth ? std::min(topRect.width() * 0.42, 9.5) : std::min(topRect.width() * 0.44, 10.5);
            int pxSize = std::clamp(int(maxPx), 7, 10);

            auto measureLabel = [&](const QString& b, const QString& a, int sz, qreal gap,
                                    qreal& outBW, qreal& outAW, qreal& outTW) {
                keyFont.setPixelSize(sz);
                keyAccFont.setPixelSize(std::max(sz + 1, 8));
                QFontMetricsF fmB(keyFont);
                QFontMetricsF fmA(keyAccFont);
                outBW = fmB.horizontalAdvance(b);
                outAW = fmA.horizontalAdvance(a);
                outTW = outBW + gap + outAW;
            };

            qreal topBW = 0, topAW = 0, topTW = 0;
            qreal botBW = 0, botAW = 0, botTW = 0;
            qreal gap = 0.4;
            measureLabel(topBase, topAcc, pxSize, gap, topBW, topAW, topTW);
            measureLabel(botBase, botAcc, pxSize, gap, botBW, botAW, botTW);

            if (std::max(topTW, botTW) > topRect.width() - 1.5 && pxSize > 7) {
                pxSize = 7;
                gap = 0.2;
                measureLabel(topBase, topAcc, pxSize, gap, topBW, topAW, topTW);
                measureLabel(botBase, botAcc, pxSize, gap, botBW, botAW, botTW);
            }

            if (topTW <= topRect.width() - 1.0) {
                const QColor primaryCol = contrastingTextColor(topFill);
                QColor secondaryCol = primaryCol;
                secondaryCol.setAlpha(200);

                keyFont.setPixelSize(pxSize);
                keyAccFont.setPixelSize(std::max(pxSize + 1, 8));

                auto drawPair = [&](const QString& b, const QString& a, qreal bW, qreal tW,
                                    qreal baseY, const QColor& col) {
                    if (tW > topRect.width() - 1.0) {
                        return;
                    }
                    painter->setPen(col);
                    const qreal startX = topRect.center().x() - tW * 0.5;
                    painter->setFont(keyFont);
                    painter->drawText(QPointF(startX, baseY), b);
                    painter->setFont(keyAccFont);
                    painter->drawText(QPointF(startX + bW + gap, baseY - 0.5), a);
                };

                if (drawBoth && botTW <= topRect.width() - 1.0) {
                    const qreal lineStep = std::clamp(topRect.height() * 0.34, double(pxSize + 2.5), 14.0);
                    const qreal botY = topRect.bottom() - 3.5;
                    const qreal topY = botY - lineStep;
                    drawPair(topBase, topAcc, topBW, topTW, topY, primaryCol);
                    drawPair(botBase, botAcc, botBW, botTW, botY, secondaryCol);
                } else {
                    drawPair(topBase, topAcc, topBW, topTW, topRect.bottom() - 4.0, primaryCol);
                }
            }
        }
    }

    // Thin horizontal scrollbar strip when zoomed in wider than the panel
    if (m_totalKeyboardWidth > keyboardRect.width() + 1.0) {
        const qreal barH = 4.0;
        const qreal trackY = keyboardRect.bottom() - barH;
        painter->fillRect(QRectF(keyboardRect.left(), trackY, keyboardRect.width(), barH), QColor(0, 0, 0, 110));

        const qreal visibleRatio = std::clamp(keyboardRect.width() / m_totalKeyboardWidth, 0.08, 1.0);
        const qreal thumbW = keyboardRect.width() * visibleRatio;
        const qreal maxScroll = m_totalKeyboardWidth - keyboardRect.width();
        const qreal thumbX = keyboardRect.left() + (maxScroll > 0.0 ? (m_scrollX / maxScroll) * (keyboardRect.width() - thumbW) : 0.0);

        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(255, 255, 255, 165));
        painter->drawRoundedRect(QRectF(thumbX, trackY + 0.5, thumbW, barH - 1.0), 1.5, 1.5);
    }

    painter->restore();
}

void PianoRollView::seekAtPosition(const QPointF& pos)
{
    auto notation = currentNotation();
    if (!notation || !notation->elements() || !playbackController()) {
        return;
    }
    const qreal keyboardH = std::clamp(height() * 0.24, 52.0, 92.0);
    const qreal rollH = height() - keyboardH;
    if (rollH <= 1.0 || pos.y() > rollH) {
        return;
    }

    const double frac = std::clamp((rollH - pos.y()) / rollH, 0.0, 1.0);
    const double targetMs = std::max(0.0, currentDisplayMs() + (frac - 0.15) * m_lookaheadSeconds * 1000.0);

    Score* score = notation->elements()->msScore();
    if (!score) {
        return;
    }
    const RepeatList& rl = score->repeatList();
    const int utick = rl.utime2utick(targetMs / 1000.0);
    const int rawTick = rl.utick2tick(utick);

    const MeasureBeat mb = mu::engraving::findBeat(score, rawTick);
    playbackController()->seekBeat(mb.measureIndex, int(mb.beat), true);

    m_anchorMs = std::max(0.0, rl.utick2utime(utick) * 1000.0);
    m_frameClock.restart();
    update();
}

void PianoRollView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        const qreal keyboardH = std::clamp(height() * 0.24, 52.0, 92.0);
        const qreal rollH = height() - keyboardH;
        if (event->position().y() >= rollH && m_totalKeyboardWidth > width() + 1.0) {
            m_draggingScroll = true;
            m_dragStartX = event->position().x();
            m_dragStartScrollX = m_scrollX;
        }
        // Do NOT seek in the score or propagate clicks from the Piano Roll
        event->accept();
        return;
    }
    event->accept();
}

void PianoRollView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_draggingScroll) {
        const qreal maxScroll = std::max(0.0, m_totalKeyboardWidth - width());
        const qreal dx = event->position().x() - m_dragStartX;
        const qreal newScroll = std::clamp(m_dragStartScrollX - dx, 0.0, maxScroll);
        if (!qFuzzyCompare(newScroll, m_scrollX)) {
            m_scrollX = newScroll;
            m_lastKeyboardRect = QRectF();
            emit settingsChanged();
            update();
        }
        event->accept();
        return;
    }
    event->accept();
}

void PianoRollView::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_draggingScroll) {
        m_draggingScroll = false;
    }
    m_draggingSeek = false;
    event->accept();
}

void PianoRollView::wheelEvent(QWheelEvent* event)
{
    const Qt::KeyboardModifiers mods = event->modifiers();
    const bool hasHorizDelta = (event->angleDelta().x() != 0)
        && std::abs(event->angleDelta().x()) > std::abs(event->angleDelta().y());
    const bool doScroll = mods.testFlag(Qt::ShiftModifier) || hasHorizDelta;

    if (doScroll) {
        const qreal maxScroll = std::max(0.0, m_totalKeyboardWidth - width());
        if (maxScroll > 0.0) {
            const qreal delta = (event->angleDelta().x() != 0)
                ? qreal(event->angleDelta().x())
                : qreal(event->angleDelta().y());
            const qreal newScroll = std::clamp(m_scrollX - delta * 0.6, 0.0, maxScroll);
            if (!qFuzzyCompare(newScroll, m_scrollX)) {
                m_scrollX = newScroll;
                m_lastKeyboardRect = QRectF();
                emit settingsChanged();
                update();
            }
        }
        event->accept();
        return;
    }

    // Ctrl + wheel or plain vertical wheel -> horizontal zoom anchored at cursor X
    const qreal deltaY = event->angleDelta().y();
    if (qFuzzyIsNull(deltaY)) {
        event->accept();
        return;
    }

    const qreal oldZoom = m_horizontalZoom;
    const qreal factor = std::pow(1.12, deltaY / 120.0);
    const qreal newZoom = std::clamp(oldZoom * factor, 0.6, 2.5);
    if (!qFuzzyCompare(newZoom, oldZoom)) {
        const qreal viewW = width();
        const qreal anchorX = std::clamp(event->position().x(), 0.0, viewW);
        const qreal oldStartX = (m_totalKeyboardWidth < viewW)
            ? (viewW - m_totalKeyboardWidth) * 0.5
            : -m_scrollX;
        const qreal contentX = (anchorX - oldStartX) / oldZoom;

        m_horizontalZoom = newZoom;
        const qreal newTotalW = viewW * newZoom;
        const qreal maxScroll = std::max(0.0, newTotalW - viewW);
        m_scrollX = std::clamp(contentX * newZoom - anchorX, 0.0, maxScroll);
        m_lastKeyboardRect = QRectF();
        emit settingsChanged();
        update();
    }
    event->accept();
}
