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
#pragma once

#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <QElapsedTimer>
#include <QTimer>

#include "async/asyncable.h"
#include "context/iglobalcontext.h"
#include "modularity/ioc.h"
#include "playback/iplaybackcontroller.h"
#include "ui/iuiconfiguration.h"
#include "uicomponents/qml/Muse/UiComponents/quickpaintedview.h"

#include "pianorolltypes.h"

namespace mu::notation {
class PianoRollView : public muse::uicomponents::QuickPaintedView, public muse::Contextable, public muse::async::Asyncable
{
    Q_OBJECT
    QML_ELEMENT;

    Q_PROPERTY(int labelMode READ labelMode WRITE setLabelMode NOTIFY settingsChanged)
    Q_PROPERTY(bool showRightHand READ showRightHand WRITE setShowRightHand NOTIFY settingsChanged)
    Q_PROPERTY(bool showLeftHand READ showLeftHand WRITE setShowLeftHand NOTIFY settingsChanged)
    Q_PROPERTY(QColor leftHandColor READ leftHandColor WRITE setLeftHandColor NOTIFY handColorsChanged)
    Q_PROPERTY(QColor rightHandColor READ rightHandColor WRITE setRightHandColor NOTIFY handColorsChanged)
    Q_PROPERTY(bool full88Keys READ full88Keys WRITE setFull88Keys NOTIFY settingsChanged)
    Q_PROPERTY(bool showKeyLabels READ showKeyLabels WRITE setShowKeyLabels NOTIFY settingsChanged)
    Q_PROPERTY(bool highlightScoreNotes READ highlightScoreNotes WRITE setHighlightScoreNotes NOTIFY settingsChanged)
    Q_PROPERTY(int particleEffect READ particleEffect WRITE setParticleEffect NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList availableParts READ availableParts NOTIFY availablePartsChanged)
    Q_PROPERTY(bool hasMultipleParts READ hasMultipleParts NOTIFY availablePartsChanged)
    Q_PROPERTY(int selectedPartIndex READ selectedPartIndex WRITE setSelectedPartIndex NOTIFY selectedPartIndexChanged)
    Q_PROPERTY(qreal lookaheadSeconds READ lookaheadSeconds WRITE setLookaheadSeconds NOTIFY settingsChanged)
    Q_PROPERTY(qreal horizontalZoom READ horizontalZoom WRITE setHorizontalZoom NOTIFY settingsChanged)
    Q_PROPERTY(qreal scrollX READ scrollX WRITE setScrollX NOTIFY settingsChanged)
    Q_PROPERTY(bool isSpanish READ isSpanish CONSTANT)

    muse::GlobalInject<muse::ui::IUiConfiguration> uiConfiguration;
    muse::ContextInject<context::IGlobalContext> context = { this };
    muse::ContextInject<playback::IPlaybackController> playbackController = { this };

public:
    explicit PianoRollView(QQuickItem* parent = nullptr);
    ~PianoRollView() override = default;

    Q_INVOKABLE void init();

    void paint(QPainter* painter) override;

    int labelMode() const { return int(m_labelMode); }
    void setLabelMode(int mode);

    bool showRightHand() const { return m_showRightHand; }
    void setShowRightHand(bool show);

    bool showLeftHand() const { return m_showLeftHand; }
    void setShowLeftHand(bool show);

    QColor leftHandColor() const { return m_leftHandColor; }
    void setLeftHandColor(const QColor& color);

    QColor rightHandColor() const { return m_accentColor; }
    void setRightHandColor(const QColor& color);

    Q_INVOKABLE void resetHandColors();

    bool full88Keys() const { return m_full88Keys; }
    void setFull88Keys(bool full);

    bool showKeyLabels() const { return m_showKeyLabels; }
    void setShowKeyLabels(bool show);

    bool highlightScoreNotes() const { return m_highlightScoreNotes; }
    void setHighlightScoreNotes(bool enable);

    int particleEffect() const { return m_particleEffect; }
    void setParticleEffect(int effect);

    QVariantList availableParts() const { return m_availableParts; }
    bool hasMultipleParts() const { return m_availableParts.size() > 1; }
    int selectedPartIndex() const { return m_selectedPartIndex; }
    void setSelectedPartIndex(int index);

    static bool isScoreNoteHighlightEnabled();
    static bool isVideoExportActive();
    static void setVideoExportActive(bool active);

    qreal lookaheadSeconds() const { return m_lookaheadSeconds; }
    void setLookaheadSeconds(qreal secs);

    qreal horizontalZoom() const { return m_horizontalZoom; }
    void setHorizontalZoom(qreal zoom);

    qreal scrollX() const { return m_scrollX; }
    void setScrollX(qreal scrollX);
    bool isSpanish() const;

    Q_INVOKABLE void resetZoom();

signals:
    void settingsChanged();
    void handColorsChanged();
    void availablePartsChanged();
    void selectedPartIndexChanged();

protected:
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    struct KeyGeometry {
        int midi = 0;
        bool isBlack = false;
        QRectF rect;
    };

    INotationPtr currentNotation() const;

    void onNotationChanged();
    void onPlaybackStateChanged();
    void onSelectionChanged();
    void updateThemeColors();
    void rebuildScoreCache();
    void computeKeyRange();
    void buildKeyGeometries(const QRectF& keyboardRect);

    double currentDisplayMs() const;
    int activeKeyAtMs(double ms) const;
    bool useEnglishLabels() const;
    void noteLabelParts(int tpc, int pitch, QString& baseOut, QString& accOut) const;

    void seekAtPosition(const QPointF& pos);

    void paintGuides(QPainter* painter, const QRectF& rollRect, double nowMs, double lookaheadMs);
    void paintFallingNotes(QPainter* painter, const QRectF& rollRect, double nowMs, double lookaheadMs,
                           std::unordered_map<int, int>& activeKeysOut);
    void updateAndPaintParticles(QPainter* painter, const QRectF& rollRect,
                                 const std::unordered_map<int, int>& activeKeys);
    void paintKeyboard(QPainter* painter, const QRectF& keyboardRect, const std::unordered_map<int, int>& activeKeys);

    struct CachedLabel {
        QString base;
        QString acc;
    };

    mutable std::unordered_map<int, CachedLabel> m_labelCache;
    std::vector<PianoRollNote> m_notes;
    std::vector<PianoRollMeasureLine> m_measureLines;
    std::vector<PianoRollKeyChange> m_keyChanges;
    double m_maxNoteEndMs = 0.0;
    double m_maxNoteDurationMs = 12000.0;
    double m_totalDurationMs = 0.0;

    int m_autoMinMidi = 36;
    int m_autoMaxMidi = 84;
    int m_visibleMinMidi = 36;
    int m_visibleMaxMidi = 84;
    int m_scoreUsesEnglish = -1; // -1 unknown, 0 solfege, 1 english

    std::vector<KeyGeometry> m_keys;
    std::unordered_map<int, QRectF> m_keyRectByMidi;
    QRectF m_lastKeyboardRect;

    std::unordered_set<int> m_selectedPitches;

    double m_anchorMs = 0.0;
    QElapsedTimer m_frameClock;
    bool m_isPlaying = false;
    bool m_draggingSeek = false;
    bool m_draggingScroll = false;
    qreal m_dragStartX = 0.0;
    qreal m_dragStartScrollX = 0.0;
    qreal m_totalKeyboardWidth = 0.0;
    QTimer m_repaintTimer;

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
        int kind = 0; // 1=sparks, 2=glow, 3=smoke, 4=ripples, 5=embers
        bool alive = false;
    };

    std::vector<Particle> m_particles;
    std::unordered_map<int, int> m_prevActiveKeys;
    QElapsedTimer m_particleClock;
    double m_emitAccum = 0.0;

    PianoRollLabelMode m_labelMode = PianoRollLabelMode::Hidden;
    bool m_showRightHand = true;
    bool m_showLeftHand = true;
    bool m_full88Keys = false;
    bool m_showKeyLabels = false;
    bool m_highlightScoreNotes = false;
    int m_particleEffect = 0; // 0=Off, 1=Chispas, 2=Brillo, 3=Humo, 4=Ondas, 5=Brasas
    QVariantList m_availableParts;
    int m_selectedPartIndex = 0; // Default to first instrument (avoids overlapping staves)
    qreal m_lookaheadSeconds = 2.8;
    qreal m_horizontalZoom = 1.0;
    qreal m_scrollX = 0.0;
    bool m_initialized = false;

    // Theme-synced palette (updated live on currentThemeChanged)
    QColor m_bgPrimary { 242, 243, 245 };
    QColor m_bgSecondary { 230, 232, 236 };
    QColor m_strokeColor { 180, 184, 192 };
    QColor m_fontPrimary { 36, 38, 42 };
    QColor m_accentColor { 56, 132, 244 };
    QColor m_leftHandColor { 42, 157, 143 };
    QColor m_customLeftHandColor;
    QColor m_customRightHandColor;
    QImage m_leftGlowSprite;
    QImage m_rightGlowSprite;
    QColor m_cachedLeftSpriteCol;
    QColor m_cachedRightSpriteCol;
    bool m_isDarkTheme = false;
};
}
