/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-Studio-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2021 MuseScore Limited and others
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
#include "abstractnotationpaintview.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QPainterPath>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "engraving/dom/chord.h"
#include "engraving/dom/measure.h"
#include "engraving/dom/note.h"
#include "engraving/dom/part.h"
#include "engraving/dom/repeatlist.h"
#include "engraving/dom/score.h"
#include "engraving/dom/segment.h"
#include "engraving/dom/tie.h"
#include "notationscene/internal/notationactioncontroller.h"
#include "pianoroll/pianorollview.h"

#include <QCursor>
#include <QPainter>
#include <QMimeData>

#include "actions/actiontypes.h"
#include "engraving/dom/shadownote.h"
#include "log.h"

using namespace mu;
using namespace mu::notation;
using namespace muse;
using namespace muse::ui;
using namespace muse::draw;
using namespace muse::actions;

static constexpr qreal SCROLL_LIMIT_OFF_OVERSCROLL_FACTOR = 0.75;

namespace {
class HighlightOverlayItem final : public QQuickPaintedItem
{
public:
    std::function<void(QPainter*)> paintFn;

    explicit HighlightOverlayItem(QQuickItem* parent = nullptr)
        : QQuickPaintedItem(parent)
    {
        setFlag(ItemHasContents, true);
        setEnabled(false);
        setAcceptedMouseButtons(Qt::NoButton);
        setAntialiasing(true);
        setZ(1.0);
        setOpaquePainting(false);
    }

    void paint(QPainter* p) override
    {
        if (paintFn) {
            paintFn(p);
        }
    }
};

struct HighlightClock {
    struct TieChainEntry {
        const mu::engraving::Note* note = nullptr;
        double sMs = 0.0;
        double eMs = 0.0;
    };

    double anchorMs = 0.0;
    double displayMs = 0.0;
    bool hasDisplay = false;
    bool isPrinting = false;
    Transform viewMatrix;
    qreal guiScaling = 1.0;
    RectF cursorRectLog;
    QColor accent { 56, 132, 244 };
    QColor leftColor { 42, 157, 143 };
    HighlightOverlayItem* overlay = nullptr;
    QQuickItem* cursorItem = nullptr;
    QRectF lastDirtyRect;
    QRectF curDirtyRect;
    std::unordered_set<const mu::engraving::Note*> visitedHeads;
    std::vector<TieChainEntry> tieChain;
    QElapsedTimer elapsed;
    QElapsedTimer frameTimer;
    QTimer timer;

    double advanceDisplayMs()
    {
        const double audioNow = anchorMs + (elapsed.isValid() ? std::min(120.0, double(elapsed.elapsed())) : 0.0);
        if (!hasDisplay) {
            displayMs = audioNow;
            hasDisplay = true;
            frameTimer.restart();
            return displayMs;
        }
        const double dt = frameTimer.isValid() ? std::clamp(double(frameTimer.nsecsElapsed()) * 1e-6, 0.0, 50.0) : 0.0;
        frameTimer.restart();
        const double err = audioNow - (displayMs + dt);
        if (std::abs(err) > 120.0) {
            displayMs = audioNow;
        } else {
            displayMs += dt + err * 0.16;
        }
        return displayMs;
    }

    void reset(double posMs)
    {
        anchorMs = std::max(0.0, posMs);
        displayMs = anchorMs;
        hasDisplay = true;
        elapsed.restart();
        frameTimer.restart();
    }
};

std::unordered_map<const AbstractNotationPaintView*, std::unique_ptr<HighlightClock>> s_highlightClocks;

static bool isWindowRenderingActive(const QQuickItem* item)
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
    // Pause only when another window on the same monitor is maximized/fullscreen covering MuseScore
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

static int refreshIntervalMsForItem(const QQuickItem* item)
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

static HighlightClock* getOrCreateHighlightClock(AbstractNotationPaintView* view,
                                                 std::function<bool()> isActive,
                                                 std::function<void(QPainter*)> paintFn)
{
    auto& clk = s_highlightClocks[view];
    if (!clk) {
        clk = std::make_unique<HighlightClock>();
        clk->overlay = new HighlightOverlayItem(view);
        clk->overlay->setVisible(false);
        clk->overlay->paintFn = std::move(paintFn);
        clk->timer.setInterval(refreshIntervalMsForItem(view));
        clk->timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&clk->timer, &QTimer::timeout, view, [view, isActive = std::move(isActive)]() {
            auto it = s_highlightClocks.find(view);
            if (it == s_highlightClocks.end() || !it->second) {
                return;
            }
            HighlightClock* c = it->second.get();
            if (isActive()) {
                if (!isWindowRenderingActive(view)) {
                    // Window is unfocused/minimized/hidden: keep playback clock synced without rendering
                    return;
                }
                const int targetMs = refreshIntervalMsForItem(view);
                if (c->timer.interval() != targetMs) {
                    c->timer.setInterval(targetMs);
                }
                if (c->overlay) {
                    if (c->overlay->width() != view->width() || c->overlay->height() != view->height()) {
                        c->overlay->setSize(QSizeF(view->width(), view->height()));
                        c->lastDirtyRect = QRectF();
                    }
                    c->overlay->setVisible(true);
                    if (c->lastDirtyRect.isValid() && !c->lastDirtyRect.isEmpty()) {
                        c->overlay->update(c->lastDirtyRect.toAlignedRect());
                    } else {
                        c->overlay->update();
                    }
                }
            } else {
                c->timer.stop();
                if (c->overlay) {
                    c->overlay->setVisible(false);
                }
                if (c->cursorItem) {
                    c->cursorItem->setOpacity(1.0);
                }
            }
        });
    } else {
        if (paintFn && clk->overlay && !clk->overlay->paintFn) {
            clk->overlay->paintFn = std::move(paintFn);
        }
        const int targetMs = refreshIntervalMsForItem(view);
        if (clk->timer.interval() != targetMs) {
            clk->timer.setInterval(targetMs);
        }
    }
    return clk.get();
}
}

static void compensateFloatPart(RectF& rect)
{
    rect.adjust(-1, -1, 1, 1);
}

AbstractNotationPaintView::AbstractNotationPaintView(QQuickItem* parent)
    : muse::uicomponents::QuickPaintedView(parent), muse::Contextable(muse::iocCtxForQmlObject(this))
{
    setFlag(ItemHasContents, true);
    setFlag(ItemAcceptsDrops, true);
    setAcceptedMouseButtons(Qt::AllButtons);

    connect(this, &QQuickPaintedItem::widthChanged, this, &AbstractNotationPaintView::onViewSizeChanged);
    connect(this, &QQuickPaintedItem::heightChanged, this, &AbstractNotationPaintView::onViewSizeChanged);

    connect(this, &AbstractNotationPaintView::horizontalScrollChanged, [this]() {
        m_previousHorizontalScrollPosition = startHorizontalScrollPosition();
    });

    connect(this, &AbstractNotationPaintView::verticalScrollChanged, [this]() {
        m_previousVerticalScrollPosition = startVerticalScrollPosition();
    });

    m_enableAutoScrollTimer.setSingleShot(true);
    connect(&m_enableAutoScrollTimer, &QTimer::timeout, this, [this]() {
        m_autoScrollEnabled = true;
    });
}

AbstractNotationPaintView::~AbstractNotationPaintView()
{
    s_highlightClocks.erase(this);

    if (m_notation && isMainView()) {
        m_notation->accessibility()->setMapToScreenFunc(nullptr);
        m_notation->interaction()->setGetViewRectFunc(nullptr);
    }

    clear();
}

void AbstractNotationPaintView::load()
{
    TRACEFUNC;

    m_loadCalled = true;
    m_inputController = std::make_unique<NotationViewInputController>(this, iocContext());
    m_playbackCursor = std::make_unique<PlaybackCursor>(iocContext());
    m_playbackCursor->setVisible(false);
    m_noteInputCursor = std::make_unique<NoteInputCursor>(iocContext(), notationConfiguration()->thinNoteInputCursor());
    m_ruler = std::make_unique<NotationRuler>(iocContext());

    m_loopInMarker = std::make_unique<LoopMarker>(LoopBoundaryType::LoopIn, iocContext());
    m_loopOutMarker = std::make_unique<LoopMarker>(LoopBoundaryType::LoopOut, iocContext());

    m_continuousPanel = std::make_unique<ContinuousPanel>(iocContext());

    //! NOTE For diagnostic tools
    if (!dispatcher()->isReg(this)) {
        dispatcher()->reg(this, "diagnostic-notationview-redraw", [this]() {
            scheduleRedraw();
        });
    }

    m_inputController->setReadonly(m_readonly);
    m_inputController->init();

    onNotationSetup();

    initBackground();
    initNavigatorOrientation();

    configuration()->isLimitCanvasScrollAreaChanged().onNotify(this, [this]() {
        ensureViewportInsideScrollableArea();

        emit horizontalScrollChanged();
        emit verticalScrollChanged();
        emit viewportChanged();
    }, async::Asyncable::Mode::SetReplace);

    m_isAutomaticallyPanEnabled = notationConfiguration()->isAutomaticallyPanEnabled();
    notationConfiguration()->isAutomaticallyPanEnabledChanged().onNotify(this, [this]() {
        m_isAutomaticallyPanEnabled = notationConfiguration()->isAutomaticallyPanEnabled();
    }, async::Asyncable::Mode::SetReplace);

    m_isSmoothPanningEnabled = configuration()->isSmoothPanning();
    configuration()->isSmoothPanningChanged().onNotify(this, [this]() {
        m_isSmoothPanningEnabled = configuration()->isSmoothPanning();
    }, async::Asyncable::Mode::SetReplace);

    scheduleRedraw();
}

void AbstractNotationPaintView::initBackground()
{
    emit backgroundColorChanged(notationConfiguration()->backgroundColor());

    notationConfiguration()->backgroundChanged().onNotify(this, [this]() {
        emit backgroundColorChanged(notationConfiguration()->backgroundColor());
        scheduleRedraw();
    }, async::Asyncable::Mode::SetReplace);
}

void AbstractNotationPaintView::initNavigatorOrientation()
{
    notationConfiguration()->canvasOrientation().ch.onReceive(this, [this](muse::Orientation) {
        moveCanvasToPosition(PointF(0, 0));
    }, async::Asyncable::Mode::SetReplace);
}

void AbstractNotationPaintView::moveCanvasToCenter()
{
    TRACEFUNC;

    if (!isInited()) {
        return;
    }

    PointF canvasCenter = this->canvasCenter();
    Transform oldMatrix = m_matrix;

    if (doMoveCanvas(canvasCenter.x(), canvasCenter.y())) {
        onMatrixChanged(oldMatrix, m_matrix, false);
    }
}

void AbstractNotationPaintView::scrollHorizontal(qreal position)
{
    TRACEFUNC;

    qreal scrollStep = position - m_previousHorizontalScrollPosition;
    if (qFuzzyIsNull(scrollStep)) {
        return;
    }

    qreal dx = horizontalScrollableSize() * scrollStep;
    moveCanvasHorizontal(-dx);
}

void AbstractNotationPaintView::scrollVertical(qreal position)
{
    TRACEFUNC;

    qreal scrollStep = position - m_previousVerticalScrollPosition;
    if (qFuzzyIsNull(scrollStep)) {
        return;
    }

    qreal dy = verticalScrollableSize() * scrollStep;
    moveCanvasVertical(-dy);
}

void AbstractNotationPaintView::zoomIn()
{
    m_inputController->zoomIn();
}

void AbstractNotationPaintView::zoomOut()
{
    m_inputController->zoomOut();
}

void AbstractNotationPaintView::selectOnNavigationActive()
{
    TRACEFUNC;

    if (!notation()) {
        return;
    }

    auto interaction = notation()->interaction();
    if (!interaction->selection()->isNone()) {
        return;
    }

    interaction->selectFirstElement(false);
}

bool AbstractNotationPaintView::canReceiveAction(const ActionCode& actionCode) const
{
    if (actionCode == "diagnostic-notationview-redraw") {
        return true;
    }

    return hasFocus();
}

void AbstractNotationPaintView::onCurrentNotationChanged()
{
    TRACEFUNC;

    if (m_notation) {
        onUnloadNotation(m_notation);
    }

    setNotation(globalContext()->currentNotation());

    if (!m_notation) {
        return;
    }

    onLoadNotation(m_notation);
}

void AbstractNotationPaintView::onLoadNotation(INotationPtr)
{
    if (viewport().isValid() && !m_notation->viewState()->isMatrixInited()) {
        initZoomAndPosition();
    }

    if (publishMode()) {
        m_notation->painting()->setViewMode(ViewMode::PAGE);
    } else {
        m_notation->painting()->setViewMode(m_notation->viewState()->viewMode());
    }

    m_notation->notationChanged().onNotify(this, [this]() {
        updateLoopMarkers();
        updateShadowNoteVisibility();
        scheduleRedraw();
    });

    onNoteInputStateChanged();
    if (isNoteEnterMode()) {
        emit activeFocusRequested();
    }

    INotationInteractionPtr interaction = notationInteraction();

    interaction->noteInput()->stateChanged().onNotify(this, [this]() {
        onNoteInputStateChanged();
    });

    interaction->noteInput()->noteInputStarted().onReceive(this, [this](bool focusNotation) {
        if (focusNotation) {
            emit activeFocusRequested();
        }
    });

    interaction->selectionChanged().onNotify(this, [this]() {
        scheduleRedraw();
    });

    interaction->showItemRequested().onReceive(this, [this](const INotationInteraction::ShowItemRequest& request) {
        onShowItemRequested(request);
    });

    interaction->textEditingStarted().onNotify(this, [this]() {
        setFlag(ItemAcceptsInputMethod, true);
        setFocus(false); // Remove focus once so that the IME reloads the state
        forceFocusIn();
    });

    interaction->textEditingEnded().onReceive(this, [this](const engraving::TextBase*) {
        setFlag(ItemAcceptsInputMethod, false);
        setFocus(false); // Remove focus once so that the IME reloads the state
        forceFocusIn();
    });

    interaction->dropChanged().onNotify(this, [this]() {
        if (!hasActiveFocus()) {
            forceFocusIn(); // grab keyboard focus after element added from palette
        }
    });

    interaction->shadowNoteChanged().onReceive(this, [this](bool visible) {
        if (m_shadowNoteRect.isValid()) {
            scheduleRedraw(m_shadowNoteRect);

            if (!visible) {
                m_shadowNoteRect = RectF();
                return;
            }
        }

        RectF shadowNoteRect = fromLogical(notationInteraction()->shadowNoteRect());

        if (shadowNoteRect.isValid()) {
            compensateFloatPart(shadowNoteRect);
            scheduleRedraw(shadowNoteRect);
        }

        m_shadowNoteRect = shadowNoteRect;
    });

    updateLoopMarkers();
    // FIXME: only un-/re-subscribe when master notation changes
    notationPlayback()->loopBoundariesChanged().onNotify(this, [this]() {
        updateLoopMarkers();
    });

    m_notation->viewModeChanged().onNotify(this, [this]() {
        ensureViewportInsideScrollableArea();
    });

    if (isMainView()) {
        connect(this, &QQuickPaintedItem::focusChanged, this, [this](bool focused) {
            if (notation()) {
                notation()->accessibility()->setEnabled(focused);
            }
        });

        notation()->accessibility()->setMapToScreenFunc([this](const RectF& elementRect) {
            if (elementRect.isEmpty()) {
                return RectF(PointF::fromQPointF(mapToGlobal({ 0, 0 })), SizeF(width(), height()));
            }

            auto res = fromLogical(elementRect);
            res = RectF(PointF::fromQPointF(mapToGlobal(res.topLeft().toQPointF())), SizeF(res.width(), res.height()));

            return res;
        });

        notation()->interaction()->setGetViewRectFunc([this]() {
            return viewport();
        });
    }

    forceFocusIn();
    scheduleRedraw();

    emit horizontalScrollChanged();
    emit verticalScrollChanged();
    emit viewportChanged();
}

void AbstractNotationPaintView::onUnloadNotation(INotationPtr)
{
    m_notation->notationChanged().disconnect(this);
    INotationInteractionPtr interaction = m_notation->interaction();
    interaction->noteInput()->stateChanged().disconnect(this);
    interaction->noteInput()->noteInputStarted().disconnect(this);
    interaction->selectionChanged().disconnect(this);
    interaction->showItemRequested().disconnect(this);
    interaction->textEditingStarted().disconnect(this);
    interaction->textEditingEnded().disconnect(this);
    interaction->dropChanged().disconnect(this);
    interaction->shadowNoteChanged().disconnect(this);
    notationPlayback()->loopBoundariesChanged().disconnect(this);
    m_notation->viewModeChanged().disconnect(this);

    if (isMainView()) {
        disconnect(this, &QQuickPaintedItem::focusChanged, this, nullptr);
        m_notation->accessibility()->setMapToScreenFunc(nullptr);
        m_notation->interaction()->setGetViewRectFunc(nullptr);
    }
}

void AbstractNotationPaintView::initZoomAndPosition()
{
}

void AbstractNotationPaintView::setMatrix(const Transform& matrix)
{
    if (m_matrix == matrix) {
        return;
    }

    Transform oldMatrix = m_matrix;
    m_matrix = matrix;

    // If `ensureViewportInsideScrollableArea` returns true, it has already
    // notified about matrix changed, so no need to do it again.
    if (ensureViewportInsideScrollableArea()) {
        return;
    }

    onMatrixChanged(oldMatrix, m_matrix, false);
}

void AbstractNotationPaintView::onMatrixChanged(const Transform& oldMatrix, const Transform& newMatrix, bool overrideZoomType)
{
    UNUSED(overrideZoomType);

    Transform oldMatrixInverted = oldMatrix.inverted();

    if (m_shadowNoteRect.isValid()) {
        RectF logicRect = oldMatrixInverted.map(m_shadowNoteRect);
        m_shadowNoteRect = newMatrix.map(logicRect);
    }

    scheduleRedraw();

    emit horizontalScrollChanged();
    emit verticalScrollChanged();
    emit matrixChanged();
    emit viewportChanged();

    onPlaybackCursorRectChanged();
}

void AbstractNotationPaintView::onViewSizeChanged()
{
    TRACEFUNC;

    if (!notation()) {
        return;
    }

    if (viewport().isValid()) {
        if (!notation()->viewState()->isMatrixInited()) {
            initZoomAndPosition();
        } else {
            m_inputController->updateZoomAfterSizeChange();
        }
    }

    ensureViewportInsideScrollableArea();

    scheduleRedraw();

    emit horizontalScrollChanged();
    emit verticalScrollChanged();
    emit viewportChanged();

    onPlaybackCursorRectChanged();
}

void AbstractNotationPaintView::updateLoopMarkers()
{
    TRACEFUNC;

    const LoopBoundaries& loop = notationPlayback()->loopBoundaries();

    m_loopInMarker->setVisible(loop.enabled);
    m_loopOutMarker->setVisible(loop.enabled);

    if (loop.enabled) {
        m_loopInMarker->updatePosition(loop.loopInTick);
        m_loopOutMarker->updatePosition(loop.loopOutTick);
    }

    scheduleRedraw();
}

void AbstractNotationPaintView::updateShadowNoteVisibility()
{
    INotationInteractionPtr interaction = notationInteraction();
    const engraving::ShadowNote* shadowNote = interaction ? interaction->shadowNote() : nullptr;
    if (!shadowNote || !shadowNote->visible()) {
        m_shadowNoteRect = RectF();
        return;
    }

    if (isNoteEnterMode()) {
        //! NOTE: The following may actually hide the shadow note
        //! if cursorPos is no longer valid...
        const QPointF cursorPos = mapFromGlobal(QCursor::pos());
        interaction->showShadowNoteForPosition(toLogical(cursorPos));
    } else {
        interaction->hideShadowNote();
        m_shadowNoteRect = RectF();
        return;
    }
}

NotationViewInputController* AbstractNotationPaintView::inputController() const
{
    return m_inputController.get();
}

INotationPtr AbstractNotationPaintView::notation() const
{
    return m_notation;
}

INotationInteractionPtr AbstractNotationPaintView::notationInteraction() const
{
    return notation() ? notation()->interaction() : nullptr;
}

INotationPlaybackPtr AbstractNotationPaintView::notationPlayback() const
{
    return notation() ? notation()->masterNotation()->playback() : nullptr;
}

QQuickItem* AbstractNotationPaintView::asItem()
{
    return this;
}

INotationNoteInputPtr AbstractNotationPaintView::notationNoteInput() const
{
    return notationInteraction() ? notationInteraction()->noteInput() : nullptr;
}

INotationElementsPtr AbstractNotationPaintView::notationElements() const
{
    return notation() ? notation()->elements() : nullptr;
}

INotationStylePtr AbstractNotationPaintView::notationStyle() const
{
    return notation() ? notation()->style() : nullptr;
}

INotationSelectionPtr AbstractNotationPaintView::notationSelection() const
{
    return notationInteraction() ? notationInteraction()->selection() : nullptr;
}

void AbstractNotationPaintView::onNoteInputStateChanged()
{
    TRACEFUNC;

    setAcceptHoverEvents(isNoteEnterMode());
    updateLoopMarkers();
    updateShadowNoteVisibility();
    scheduleRedraw();
}

void AbstractNotationPaintView::onShowItemRequested(const INotationInteraction::ShowItemRequest& request)
{
    IF_ASSERT_FAILED(request.item) {
        return;
    }

    RectF viewRect = viewport();

    RectF showRect = request.showRect;
    RectF itemBoundingRect = request.item->canvasBoundingRect();

    if (viewRect.width() < showRect.width()) {
        showRect.setLeft(itemBoundingRect.x());
        showRect.setWidth(itemBoundingRect.width());
    }

    if (viewRect.height() < showRect.height()) {
        showRect.setTop(itemBoundingRect.y());
        showRect.setHeight(itemBoundingRect.height());
    }

    adjustCanvasPosition(showRect);
}

bool AbstractNotationPaintView::isNoteEnterMode() const
{
    return notationNoteInput() ? notationNoteInput()->isNoteInputMode() : false;
}

void AbstractNotationPaintView::showContextMenu(const ElementType& elementType, const QPointF& pos)
{
    TRACEFUNC;

    QPointF _pos = pos;
    if (_pos.isNull()) {
        _pos = QPointF(width() / 2, height() / 2);
    }

    emit showContextMenuRequested(static_cast<int>(elementType), _pos);
}

void AbstractNotationPaintView::hideContextMenu()
{
    TRACEFUNC;

    if (m_isContextMenuOpen) {
        emit hideContextMenuRequested();
    }
}

void AbstractNotationPaintView::showElementPopup(const ElementType& elementType)
{
    TRACEFUNC;

    const PopupModelType modelType = AbstractElementPopupModel::modelTypeFromElement(elementType);
    if (m_currentElementPopupType == modelType) {
        // Don't do anything if a popup of this type is already open...
        return;
    }

    m_currentElementPopupType = modelType;
    emit showElementPopupRequested(modelType);
}

void AbstractNotationPaintView::hideElementPopup(const ElementType& elementType)
{
    TRACEFUNC;

    hideElementPopup(AbstractElementPopupModel::modelTypeFromElement(elementType));
}

void AbstractNotationPaintView::hideElementPopup(PopupModelType modelType)
{
    TRACEFUNC;

    if (m_currentElementPopupType == PopupModelType::TYPE_UNDEFINED) {
        // Popup is already hidden...
        return;
    }

    // Hide the popup if the model type matches the currently open model type, or if no element type was specified
    if (modelType == m_currentElementPopupType || modelType == PopupModelType::TYPE_UNDEFINED) {
        m_currentElementPopupType = PopupModelType::TYPE_UNDEFINED;
        emit hideElementPopupRequested();
    }
}

void AbstractNotationPaintView::toggleElementPopup(const ElementType& elementType)
{
    if (m_currentElementPopupType != PopupModelType::TYPE_UNDEFINED) {
        hideElementPopup(elementType);
        return;
    }

    showElementPopup(elementType);
}

bool AbstractNotationPaintView::elementPopupIsOpen(const ElementType& elementType) const
{
    const PopupModelType modelType = AbstractElementPopupModel::modelTypeFromElement(elementType);
    return m_currentElementPopupType == modelType;
}

void AbstractNotationPaintView::paint(QPainter* qp)
{
    TRACEFUNC;

    RectF rect = RectF::fromQRectF(qp->clipBoundingRect());
    rect = correctDrawRect(rect);

    muse::draw::Painter mup(qp, objectName().toStdString());
    muse::draw::Painter* painter = &mup;

    paintBackground(rect, painter);

    if (!isInited()) {
        return;
    }

    qreal guiScaling = notationConfiguration()->guiScaling();
    Transform guiScalingCompensation;
    guiScalingCompensation.scale(guiScaling, guiScaling);

    painter->setWorldTransform(m_matrix * guiScalingCompensation);

    bool isPrinting = publishMode() || m_inputController->readonly();
    notation()->painting()->paintView(painter, toLogical(rect), isPrinting);

    // Separate lightweight overlay layer for playback cursor + note/slur/tie glow
    // so playback animation runs at native display Hz without re-rendering the score on CPU!
    if (!isPrinting && playbackController() && playbackController()->isPlaying()
        && notationPlayback() && PianoRollView::isScoreNoteHighlightEnabled()) {
        HighlightClock* clk = getOrCreateHighlightClock(
            this,
            [this]() {
                return isVisible() && playbackController() && playbackController()->isPlaying()
                    && notationPlayback() && PianoRollView::isScoreNoteHighlightEnabled();
            },
            [this](QPainter* oqp) {
                auto it = s_highlightClocks.find(this);
                if (it == s_highlightClocks.end() || !it->second) {
                    return;
                }
                HighlightClock* c = it->second.get();
                if (c->isPrinting || !playbackController() || !playbackController()->isPlaying()
                    || !notationPlayback() || !PianoRollView::isScoreNoteHighlightEnabled()) {
                    return;
                }
                mu::engraving::Score* score = notationElements() ? notationElements()->msScore() : nullptr;
                if (!score) {
                    return;
                }
                if (!c->elapsed.isValid()) {
                    c->reset(double(globalContext()->playbackState()->playbackPosition()) * 1000.0);
                }
                const double nowMs = c->advanceDisplayMs();
                INotationPlaybackPtr np = notationPlayback();
                const RectF logicalRect = toLogical(RectF(0.0, 0.0, width(), height()));
                const QColor accent = NotationActionController::rightHandColor(c->accent);
                const QColor leftColor = NotationActionController::leftHandColor(false);
                const Transform viewMatrix = c->viewMatrix;
                const qreal guiScalingVal = c->guiScaling;
                Transform guiScalingComp;
                guiScalingComp.scale(guiScalingVal, guiScalingVal);

                c->cursorItem = m_playbackCursorItem;
                if (m_playbackCursorItem) {
                    m_playbackCursorItem->setOpacity(0.78);
                }

                const int curUtick = np->secToPlayedTick(nowMs / 1000.0);
                const int curTick = np->secToTick(nowMs / 1000.0);
                const int utickOffset = curUtick - curTick;
                const auto& repeatList = score->repeatList();
                auto tickToNearestPlayedUtick = [&](int rawTick) -> int {
                    int bestUtick = std::max(0, rawTick + utickOffset);
                    int bestDist = std::abs(bestUtick - curUtick);
                    for (const mu::engraving::RepeatSegment* rs : repeatList) {
                        if (!rs) {
                            continue;
                        }
                        if (rawTick >= rs->tick && rawTick < rs->tick + rs->len()) {
                            const int candidate = std::max(0, rawTick + (rs->utick - rs->tick));
                            const int dist = std::abs(candidate - curUtick);
                            if (dist < bestDist) {
                                bestDist = dist;
                                bestUtick = candidate;
                            }
                        }
                    }
                    return bestUtick;
                };
                const mu::engraving::Measure* curM = score->tick2measure(
                    mu::engraving::Fraction::fromTicks(std::max(0, curTick)));
                if (!curM) {
                    return;
                }

                bool hasSmoothCursor = false;
                qreal smoothCursorLogX = 0.0;
                const RectF cursorRectLog = (m_playbackCursor && m_playbackCursor->visible())
                    ? m_playbackCursor->rect() : c->cursorRectLog;
                const bool hasCursorRect = !cursorRectLog.isNull() && cursorRectLog.height() > 1.0;

                {
                    const mu::engraving::Segment* prevSeg = nullptr;
                    const mu::engraving::Segment* nextSeg = nullptr;
                    auto scanMeasure = [&](const mu::engraving::Measure* mm) {
                        for (const mu::engraving::Segment* s = mm->first(mu::engraving::SegmentType::ChordRest);
                             s; s = s->next(mu::engraving::SegmentType::ChordRest)) {
                            const int st = s->tick().ticks();
                            if (st <= curTick) {
                                prevSeg = s;
                            } else if (!nextSeg) {
                                nextSeg = s;
                                return;
                            }
                        }
                    };
                    scanMeasure(curM);
                    if (!nextSeg && curM->nextMeasure() && curM->nextMeasure()->system() == curM->system()) {
                        scanMeasure(curM->nextMeasure());
                    }
                    auto segmentNoteCenterX = [](const mu::engraving::Segment* s) -> qreal {
                        if (!s) {
                            return 0.0;
                        }
                        const size_t nTr = s->score() ? s->score()->nstaves() * mu::engraving::VOICES : 0;
                        qreal sumX = 0.0;
                        int count = 0;
                        for (size_t tr = 0; tr < nTr; ++tr) {
                            const mu::engraving::EngravingItem* el = s->element(tr);
                            if (!el || !el->isChord()) {
                                continue;
                            }
                            const mu::engraving::Chord* ch = mu::engraving::toChord(el);
                            if (ch->isGrace() || !ch->visible() || ch->notes().empty()) {
                                continue;
                            }
                            const mu::engraving::Note* n = ch->notes().front();
                            if (n && n->visible() && n->ldata()) {
                                sumX += n->pagePos().x() + n->ldata()->bbox().center().x();
                                ++count;
                            }
                        }
                        return count > 0 ? (sumX / count) : (s->pagePos().x() + s->width() * 0.5);
                    };
                    if (prevSeg) {
                        const double prevMs = np->playedTickToSec(
                            std::max(0, prevSeg->tick().ticks() + utickOffset)) * 1000.0;
                        const qreal prevX = segmentNoteCenterX(prevSeg);
                        if (nextSeg && nextSeg->measure() && prevSeg->measure()
                            && nextSeg->measure()->system() == prevSeg->measure()->system()) {
                            const double nextMs = np->playedTickToSec(
                                std::max(0, nextSeg->tick().ticks() + utickOffset)) * 1000.0;
                            const qreal nextX = segmentNoteCenterX(nextSeg);
                            const double frac = (nextMs > prevMs)
                                ? std::clamp((nowMs - prevMs) / (nextMs - prevMs), 0.0, 1.0) : 0.0;
                            smoothCursorLogX = prevX + (nextX - prevX) * frac;
                        } else {
                            smoothCursorLogX = prevX;
                        }
                        hasSmoothCursor = true;
                    }
                }

                if (m_playbackCursorItem && hasSmoothCursor && hasCursorRect) {
                    const QRectF baseCursor = fromLogical(cursorRectLog).toQRectF();
                    const qreal w = std::max(std::round(baseCursor.width()), 1.0);
                    const qreal screenX = fromLogical(PointF(smoothCursorLogX, 0.0)).x() - w * 0.5;
                    const qreal maxX = std::max(0.0, width() - w);
                    m_playbackCursorItem->setX(std::clamp(screenX, 0.0, maxX));
                }

                const auto nTracks = score->nstaves() * mu::engraving::VOICES;
                const mu::engraving::Measure* startM = curM->prevMeasure() ? curM->prevMeasure() : curM;
                const qreal spatium = score->style().spatium();
                const QTransform fullTx = Transform::toQTransform(viewMatrix * guiScalingComp);
                QRectF curBand;
                if (hasCursorRect) {
                    const QRectF scrCursor = fromLogical(cursorRectLog).toQRectF();
                    const qreal bandPad = std::max(64.0, spatium * 8.0 * viewMatrix.m11());
                    curBand = QRectF(0.0, scrCursor.top() - bandPad,
                                     width(), scrCursor.height() + bandPad * 2.0)
                        .intersected(QRectF(0.0, 0.0, width(), height()));
                }
                const QRectF prevDirtyRect = c->lastDirtyRect;
                auto markDirtyLogical = [&](const RectF& logRect) {
                    if (logRect.isNull() || logRect.isEmpty()) {
                        return;
                    }
                    const QRectF scr = fromLogical(logRect).toQRectF().adjusted(-6.0, -6.0, 6.0, 6.0)
                        .intersected(QRectF(0.0, 0.0, width(), height()));
                    if (!scr.isEmpty()) {
                        curBand = curBand.isValid() ? curBand.united(scr) : scr;
                    }
                };

                oqp->save();
                oqp->setWorldTransform(fullTx);
                oqp->setRenderHint(QPainter::Antialiasing, true);

                auto drawNoteGlow = [&](const mu::engraving::Note* note, const RectF& nb,
                                        const QColor& col, double decayT, double intensity) {
                    if (intensity <= 0.01 || !note || !note->visible()
                        || (note->chord() && !note->chord()->visible())
                        || note->color().alpha() == 0
                        || nb.width() < 0.5 || nb.height() < 0.5
                        || !logicalRect.intersects(nb)) {
                        return;
                    }
                    const double pulse = 1.0 + 0.18 * decayT * decayT * intensity;
                    const qreal cx = nb.center().x();
                    const qreal cy = nb.center().y();
                    const qreal hw = nb.width() * 0.5 * pulse;
                    const qreal hh = nb.height() * 0.5 * pulse;
                    markDirtyLogical(RectF(cx - hw * 1.4, cy - hh * 1.4, hw * 2.8, hh * 2.8));

                    const bool isRoundedSquare = note
                        && mu::engraving::Note::isRoundedSquareLabelScheme(
                            mu::engraving::Note::resolveHeadScheme(note));

                    QColor halo = col;
                    halo.setAlpha(qRound((75 + 85 * decayT) * intensity));
                    QColor fill = col;
                    fill.setAlpha(qRound((110 + 70 * decayT) * intensity));
                    QColor border = col.lighter(125);
                    border.setAlpha(qRound(235 * intensity));
                    const qreal borderW = std::max(1.0, nb.height() * 0.09);

                    if (isRoundedSquare) {
                        oqp->setPen(Qt::NoPen);
                        oqp->setBrush(halo);
                        oqp->drawRoundedRect(QRectF(cx - hw * 1.28, cy - hh * 1.28, hw * 2.56, hh * 2.56),
                                             hh * 0.72, hh * 0.72);
                        oqp->setPen(QPen(border, borderW));
                        oqp->setBrush(fill);
                        oqp->drawRoundedRect(QRectF(cx - hw, cy - hh, hw * 2.0, hh * 2.0),
                                             hh * 0.45, hh * 0.45);
                    } else {
                        // Match MuseScore's oval notehead geometry (tilted ~-19 deg for non-whole notes)
                        const bool isWhole = note && (note->headType() == mu::engraving::NoteHeadType::HEAD_WHOLE);
                        oqp->save();
                        oqp->translate(cx, cy);
                        if (!isWhole) {
                            oqp->rotate(-19.0);
                        }
                        const qreal rx = hw * (isWhole ? 1.04 : 1.06);
                        const qreal ry = hh * (isWhole ? 0.98 : 0.88);
                        oqp->setPen(Qt::NoPen);
                        oqp->setBrush(halo);
                        oqp->drawEllipse(QPointF(0.0, 0.0), rx * 1.30, ry * 1.30);
                        oqp->setPen(QPen(border, borderW));
                        oqp->setBrush(fill);
                        oqp->drawEllipse(QPointF(0.0, 0.0), rx, ry);
                        oqp->restore();
                    }
                };

                auto drawSlurTieCurveGlow = [&](const mu::engraving::SlurTie* st, double prog,
                                                const QColor& col, double noteH, double alphaScale,
                                                bool showLeadingDot = true) {
                    if (!st || alphaScale <= 0.01 || prog <= 0.0) {
                        return;
                    }
                    const auto& segs = st->spannerSegments();
                    const size_t segCount = segs.size();
                    for (size_t si = 0; si < segCount; ++si) {
                        mu::engraving::SpannerSegment* ss = segs[si];
                        if (!ss || (!ss->isTieSegment() && !ss->isSlurSegment())) {
                            continue;
                        }
                        const mu::engraving::SlurTieSegment* sts = static_cast<const mu::engraving::SlurTieSegment*>(ss);
                        const PointF base = sts->pagePos();
                        const PointF p0 = base + sts->ups(mu::engraving::Grip::START).pos();
                        const PointF c1 = base + sts->ups(mu::engraving::Grip::BEZIER1).pos();
                        const PointF c2 = base + sts->ups(mu::engraving::Grip::BEZIER2).pos();
                        const PointF p3 = base + sts->ups(mu::engraving::Grip::END).pos();

                        const qreal pad = noteH * 3.0;
                        const QRectF bounds = QRectF(p0.toQPointF(), p3.toQPointF())
                            .normalized().adjusted(-pad, -pad, pad, pad);
                        if (!logicalRect.intersects(RectF::fromQRectF(bounds))) {
                            continue;
                        }
                        markDirtyLogical(RectF::fromQRectF(bounds));

                        const mu::engraving::CubicBezier bez(p0, c1, c2, p3);
                        double segProg = 0.0;
                        const bool sameSystemAsCursor = hasSmoothCursor && hasCursorRect
                            && showLeadingDot
                            && bounds.bottom() >= cursorRectLog.top() - noteH * 6.0
                            && bounds.top() <= cursorRectLog.bottom() + noteH * 6.0;
                        if (sameSystemAsCursor && p3.x() > p0.x() + 0.5) {
                            if (smoothCursorLogX <= p0.x()) {
                                segProg = 0.0;
                            } else if (smoothCursorLogX >= p3.x()) {
                                segProg = 1.0;
                            } else {
                                double lo = 0.0;
                                double hi = 1.0;
                                for (int it = 0; it < 14; ++it) {
                                    const double mid = (lo + hi) * 0.5;
                                    if (bez.pointAtPercent(mid).x() < smoothCursorLogX) {
                                        lo = mid;
                                    } else {
                                        hi = mid;
                                    }
                                }
                                segProg = (lo + hi) * 0.5;
                            }
                        } else {
                            const double segStart = double(si) / double(segCount);
                            const double segEnd = double(si + 1) / double(segCount);
                            if (prog <= segStart) {
                                break;
                            }
                            segProg = std::clamp((prog - segStart) / (segEnd - segStart), 0.0, 1.0);
                        }
                        if (segProg <= 0.0) {
                            continue;
                        }

                        constexpr int STEPS = 28;
                        QPainterPath arcPath;
                        arcPath.moveTo(p0.toQPointF());
                        QPointF tipPt = p0.toQPointF();
                        for (int k = 1; k <= STEPS; ++k) {
                            const double t = segProg * (double(k) / double(STEPS));
                            tipPt = bez.pointAtPercent(t).toQPointF();
                            arcPath.lineTo(tipPt);
                        }

                        const qreal lineW = std::max(1.5, noteH * 0.22);
                        QColor outerCol = col;
                        outerCol.setAlpha(qRound(85 * alphaScale));
                        oqp->setPen(QPen(outerCol, lineW * 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        oqp->setBrush(Qt::NoBrush);
                        oqp->drawPath(arcPath);

                        QLinearGradient grad(p0.toQPointF(), tipPt);
                        QColor cStart = col;
                        cStart.setAlpha(qRound(120 * alphaScale));
                        QColor cEnd = col.lighter(130);
                        cEnd.setAlpha(qRound(240 * alphaScale));
                        grad.setColorAt(0.0, cStart);
                        grad.setColorAt(1.0, cEnd);
                        oqp->setPen(QPen(QBrush(grad), lineW * 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        oqp->drawPath(arcPath);

                        if (showLeadingDot && segProg > 0.01 && segProg < 0.995 && alphaScale >= 0.99) {
                            const qreal dotR = std::max(1.8, noteH * 0.25);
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
                };

                auto& visitedHeads = c->visitedHeads;
                visitedHeads.clear();
                auto& chain = c->tieChain;
                const int startMTick = startM->tick().ticks();

                for (const mu::engraving::Measure* m = startM; m && m != curM->nextMeasure(); m = m->nextMeasure()) {
                    for (mu::engraving::Segment* seg = m->first(mu::engraving::SegmentType::ChordRest);
                         seg; seg = seg->next(mu::engraving::SegmentType::ChordRest)) {
                        const int sTick = seg->tick().ticks();
                        if (sTick > curTick + 480) {
                            break;
                        }
                        const int sUtick = tickToNearestPlayedUtick(sTick);
                        const double segBaseMs = np->playedTickToSec(sUtick) * 1000.0;
                        if (segBaseMs > nowMs + 260.0) {
                            continue;
                        }

                        for (mu::engraving::track_idx_t tr = 0; tr < nTracks; ++tr) {
                            mu::engraving::EngravingItem* el = seg->element(tr);
                            if (!el || !el->isChord()) {
                                continue;
                            }
                            const mu::engraving::Chord* chord = mu::engraving::toChord(el);
                            if (chord->isGrace()) {
                                continue;
                            }
                            const int sIdx = static_cast<int>(tr / mu::engraving::VOICES);
                            bool isRight = (sIdx == 0);
                            if (const mu::engraving::Staff* st = score->staff(static_cast<mu::engraving::staff_idx_t>(sIdx))) {
                                if (const mu::engraving::Part* pt = st->part()) {
                                    const auto& ptStaves = pt->staves();
                                    if (ptStaves.size() == 1) {
                                        const mu::engraving::ClefType ct = st->defaultClefType().concertClef;
                                        isRight = !(ct == mu::engraving::ClefType::F
                                                    || ct == mu::engraving::ClefType::F15_MB
                                                    || ct == mu::engraving::ClefType::F8_VB
                                                    || ct == mu::engraving::ClefType::F_8VA
                                                    || ct == mu::engraving::ClefType::F_15MA
                                                    || ct == mu::engraving::ClefType::F_B
                                                    || ct == mu::engraving::ClefType::F_C
                                                    || ct == mu::engraving::ClefType::F_F18C
                                                    || ct == mu::engraving::ClefType::F_19C);
                                    } else if (!ptStaves.empty() && ptStaves.front()) {
                                        isRight = (st == ptStaves.front());
                                    }
                                }
                            }
                            const QColor baseCol = isRight ? accent : leftColor;

                            const auto& gBefore = chord->graceNotesBefore();
                            if (!gBefore.empty()) {
                                const double gCount = double(gBefore.size());
                                const double gDurMs = std::clamp(45.0, 28.0, 140.0 / gCount);
                                const double gBlockStart = segBaseMs - gDurMs * gCount;
                                if (nowMs >= gBlockStart - 8.0 && nowMs <= segBaseMs + 40.0) {
                                    for (size_t gi = 0; gi < gBefore.size(); ++gi) {
                                        const mu::engraving::Chord* gc = gBefore[gi];
                                        if (!gc || !gc->visible()) {
                                            continue;
                                        }
                                        const double gs = gBlockStart + gDurMs * double(gi);
                                        const double ge = gs + gDurMs;
                                        if (nowMs >= gs && nowMs <= ge + 30.0) {
                                            const double gDecay = std::clamp(1.0 - (nowMs - gs) / (gDurMs + 30.0), 0.0, 1.0);
                                            for (const mu::engraving::Note* gn : gc->notes()) {
                                                if (!gn || !gn->visible() || !gn->ldata()) {
                                                    continue;
                                                }
                                                drawNoteGlow(gn, gn->ldata()->bbox().translated(gn->pagePos()),
                                                             baseCol, gDecay, 0.95);
                                            }
                                        }
                                    }
                                }
                            }

                            if (segBaseMs > nowMs + 5.0) {
                                continue;
                            }

                            for (const mu::engraving::Note* note : chord->notes()) {
                                if (!note) {
                                    continue;
                                }
                                const mu::engraving::Note* head = note;
                                int backSafety = 0;
                                if (note->tieBack()) {
                                    const mu::engraving::Note* prevN = note->tieBack()->startNote();
                                    if (prevN && prevN->chord() && prevN->chord()->tick().ticks() >= startMTick) {
                                        continue;
                                    }
                                    while (head->tieBack() && head->tieBack()->startNote() && backSafety < 64) {
                                        head = head->tieBack()->startNote();
                                        ++backSafety;
                                    }
                                }
                                if (!visitedHeads.insert(head).second || !head->chord()) {
                                    continue;
                                }

                                chain.clear();
                                const mu::engraving::Note* cur = head;
                                int safety = 0;
                                while (cur && cur->chord() && safety < 64) {
                                    const int durTicks = std::max(1, cur->chord()->actualTicks().ticks());
                                    const int cUtickStart = tickToNearestPlayedUtick(cur->chord()->tick().ticks());
                                    const int cUtickEnd = cUtickStart + durTicks;
                                    chain.push_back({ cur,
                                        np->playedTickToSec(cUtickStart) * 1000.0,
                                        np->playedTickToSec(cUtickEnd) * 1000.0 });
                                    if (cur->tieFor() && cur->tieFor()->endNote()) {
                                        cur = cur->tieFor()->endNote();
                                    } else {
                                        break;
                                    }
                                    ++safety;
                                }
                                if (chain.empty()) {
                                    continue;
                                }
                                const double totalStartMs = chain.front().sMs;
                                const double totalEndMs = chain.back().eMs;
                                if (nowMs < totalStartMs || nowMs > totalEndMs) {
                                    continue;
                                }

                                if (chain.size() == 1) {
                                    if (!head->ldata()) {
                                        continue;
                                    }
                                    const RectF nb = head->ldata()->bbox().translated(head->pagePos());
                                    const double decayT = std::clamp(1.0 - std::max(0.0, nowMs - totalStartMs) / 240.0, 0.0, 1.0);
                                    drawNoteGlow(head, nb, baseCol, decayT, 1.0);
                                    continue;
                                }

                                size_t activeIdx = 0;
                                for (size_t i = 0; i < chain.size(); ++i) {
                                    if (nowMs >= chain[i].sMs) {
                                        activeIdx = i;
                                    }
                                }
                                const HighlightClock::TieChainEntry& act = chain[activeIdx];
                                if (!act.note || !act.note->ldata()) {
                                    continue;
                                }
                                const double segDur = std::max(1.0, act.eMs - act.sMs);
                                const double prog = std::clamp((nowMs - act.sMs) / segDur, 0.0, 1.0);
                                const double headDecay = std::clamp(1.0 - std::max(0.0, nowMs - totalStartMs) / 240.0, 0.0, 1.0);
                                const double segElapsed = std::max(0.0, nowMs - act.sMs);
                                const double segDecay = (activeIdx == 0)
                                    ? headDecay : 0.45 * std::clamp(1.0 - segElapsed / 180.0, 0.0, 1.0);
                                const RectF bAct = act.note->ldata()->bbox().translated(act.note->pagePos());

                                if (activeIdx > 0) {
                                    const mu::engraving::Note* prevTieNote = chain[activeIdx - 1].note;
                                    if (prevTieNote && prevTieNote->ldata()) {
                                        const RectF bPrev = prevTieNote->ldata()->bbox().translated(prevTieNote->pagePos());
                                        const double fadeOut = std::clamp(1.0 - segElapsed / 260.0, 0.0, 1.0);
                                        drawNoteGlow(prevTieNote, bPrev, baseCol, 0.0, 0.55 * fadeOut);
                                        if (prevTieNote->tieFor()) {
                                            drawSlurTieCurveGlow(prevTieNote->tieFor(), 1.0, baseCol, bPrev.height(), fadeOut, false);
                                        }
                                    }
                                }

                                const bool hasNext = (activeIdx + 1 < chain.size());
                                drawNoteGlow(act.note, bAct, baseCol, segDecay, hasNext ? (1.0 - 0.35 * prog) : 1.0);
                                if (hasNext) {
                                    const mu::engraving::Note* nextTieNote = chain[activeIdx + 1].note;
                                    drawSlurTieCurveGlow(act.note->tieFor(), prog, baseCol, bAct.height(), 1.0);
                                    const double timeToNext = act.eMs - nowMs;
                                    if (timeToNext < 120.0 && nextTieNote && nextTieNote->ldata()) {
                                        const RectF bNext = nextTieNote->ldata()->bbox().translated(nextTieNote->pagePos());
                                        const double rampIn = std::clamp(1.0 - timeToNext / 120.0, 0.0, 1.0);
                                        drawNoteGlow(nextTieNote, bNext, baseCol, 0.25 * rampIn, 0.55 * rampIn);
                                    }
                                }
                            }
                        }
                    }
                }

                const auto& overlappingSpanners = score->spannerMap().findOverlapping(
                    std::max(0, curTick - 480), curTick + 1);
                for (const auto& interval : overlappingSpanners) {
                    mu::engraving::Spanner* sp = interval.value;
                    if (!sp || !sp->isSlur()) {
                        continue;
                    }
                    const int sStartTick = sp->tick().ticks();
                    const int sEndTick = sp->tick2().ticks();
                    if (sEndTick <= sStartTick) {
                        continue;
                    }
                    const int sStartUtick = tickToNearestPlayedUtick(sStartTick);
                    const int sEndUtick = tickToNearestPlayedUtick(sEndTick);
                    if (sEndUtick <= sStartUtick) {
                        continue;
                    }
                    const double sStartMs = np->playedTickToSec(sStartUtick) * 1000.0;
                    const double sEndMs = np->playedTickToSec(sEndUtick) * 1000.0;
                    if (sEndMs <= sStartMs || nowMs < sStartMs || nowMs > sEndMs + 220.0) {
                        continue;
                    }
                    const double slurProg = std::clamp((nowMs - sStartMs) / (sEndMs - sStartMs), 0.0, 1.0);
                    const double fadeOut = (nowMs <= sEndMs) ? 1.0
                        : std::clamp(1.0 - (nowMs - sEndMs) / 220.0, 0.0, 1.0);
                    drawSlurTieCurveGlow(static_cast<const mu::engraving::SlurTie*>(sp),
                                         slurProg, (sp->staffIdx() == 0) ? accent : leftColor, spatium, fadeOut);
                }
                oqp->restore();

                if (curBand.isValid() && prevDirtyRect.isValid()
                    && !prevDirtyRect.contains(curBand)) {
                    const QRectF unionR = prevDirtyRect.united(curBand);
                    c->lastDirtyRect = curBand;
                    c->overlay->update(unionR.toAlignedRect());
                } else {
                    c->lastDirtyRect = curBand;
                }
            });

        clk->isPrinting = isPrinting;
        clk->viewMatrix = m_matrix;
        clk->guiScaling = guiScaling;
        if (m_playbackCursor && m_playbackCursor->visible()) {
            clk->cursorRectLog = m_playbackCursor->rect();
        }
        QColor accent(56, 132, 244);
        bool isDark = false;
        if (uiConfiguration()) {
            const auto& tv = uiConfiguration()->currentTheme().values;
            auto itAcc = tv.find(muse::ui::ACCENT_COLOR);
            if (itAcc != tv.end()) {
                QColor c(itAcc.value().toString());
                if (c.isValid()) {
                    accent = c;
                }
            }
            auto itBg = tv.find(muse::ui::BACKGROUND_PRIMARY_COLOR);
            if (itBg != tv.end()) {
                QColor bg(itBg.value().toString());
                if (bg.isValid()) {
                    isDark = (0.299 * bg.red() + 0.587 * bg.green() + 0.114 * bg.blue()) < 128.0;
                }
            }
        }
        clk->accent = NotationActionController::rightHandColor(accent);
        clk->leftColor = NotationActionController::leftHandColor(isDark);
        if (clk->overlay) {
            clk->overlay->setSize(QSizeF(width(), height()));
            clk->overlay->setVisible(true);
            clk->overlay->update();
        }
        if (!clk->timer.isActive()) {
            clk->timer.start();
        }
    } else {
        if (auto it = s_highlightClocks.find(this); it != s_highlightClocks.end() && it->second && it->second->overlay) {
            it->second->overlay->setVisible(false);
        }
        if (m_playbackCursorItem) {
            m_playbackCursorItem->setOpacity(1.0);
        }
    }

    const ui::UiContext& uiCtx = uiContextResolver()->currentUiContext();
    const bool isOnNotationPage = uiCtx == ui::UiCtxProjectOpened || uiCtx == ui::UiCtxProjectFocused;

    const INotationNoteInputPtr noteInput = notationNoteInput();
    if (noteInput->isNoteInputMode() && isOnNotationPage) {
        if (noteInput->usingNoteInputMethod(NoteInputMethod::BY_DURATION)
            && !notationConfiguration()->useNoteInputCursorInInputByDuration()) {
            m_ruler->paint(painter, noteInput->state());
        } else {
            m_noteInputCursor->paint(painter);
        }
    }

    m_loopInMarker->paint(painter);
    m_loopOutMarker->paint(painter);

    if (notation()->viewMode() == engraving::LayoutMode::LINE) {
        ContinuousPanel::NotationViewContext nvCtx;
        nvCtx.xOffset = m_matrix.dx();
        nvCtx.yOffset = m_matrix.dy();
        nvCtx.scaling = currentScaling();
        nvCtx.fromLogical = [this](const PointF& pos) -> PointF { return fromLogical(pos); };

        engraving::rendering::PaintOptions opt;
        opt.invertColors = notationConfiguration()->shouldInvertScore();
        m_continuousPanel->paint(*painter, nvCtx, opt);
    }
}

void AbstractNotationPaintView::onNotationSetup()
{
    TRACEFUNC;
    onCurrentNotationChanged();
    onPlayingChanged();

    globalContext()->currentNotationChanged().onNotify(this, [this]() {
        onCurrentNotationChanged();
    });

    playbackController()->isPlayingChanged().onNotify(this, [this]() {
        onPlayingChanged();
    });

    playbackController()->currentPlaybackPositionChanged().onReceive(this, [this](audio::secs_t posSec, midi::tick_t tick) {
        if (playbackController() && playbackController()->isPlaying()
            && PianoRollView::isScoreNoteHighlightEnabled()) {
            HighlightClock* clk = getOrCreateHighlightClock(this, [this]() {
                return isVisible() && playbackController() && playbackController()->isPlaying()
                    && notationPlayback() && PianoRollView::isScoreNoteHighlightEnabled();
            }, nullptr);
            clk->anchorMs = std::max(0.0, double(posSec) * 1000.0);
            clk->elapsed.restart();
            if (!clk->hasDisplay || std::abs(clk->anchorMs - clk->displayMs) > 120.0) {
                clk->displayMs = clk->anchorMs;
                clk->hasDisplay = true;
                clk->frameTimer.restart();
            }
            if (!clk->timer.isActive()) {
                clk->timer.start();
            }
        }
        movePlaybackCursor(tick);
    });

    notationConfiguration()->foregroundChanged().onNotify(this, [this]() {
        scheduleRedraw();
    });

    uiConfiguration()->currentThemeChanged().onNotify(this, [this]() {
        scheduleRedraw();
    }, async::Asyncable::Mode::SetReplace);

    engravingConfiguration()->selectionColorChanged().onReceive(this, [this](voice_idx_t, const muse::draw::Color&) {
        scheduleRedraw();
    });

    engravingConfiguration()->formattingColorChanged().onReceive(this, [this](const Color&) {
        scheduleRedraw();
    });

    engravingConfiguration()->invisibleColorChanged().onReceive(this, [this](const Color&) {
        scheduleRedraw();
    });

    engravingConfiguration()->unlinkedColorChanged().onReceive(this, [this](const Color&) {
        scheduleRedraw();
    });

    engravingConfiguration()->debuggingOptionsChanged().onNotify(this, [this]() {
        scheduleRedraw();
    });
}

void AbstractNotationPaintView::paintBackground(const RectF& rect, muse::draw::Painter* painter)
{
    TRACEFUNC;

    const QPixmap& wallpaper = notationConfiguration()->backgroundWallpaper();

    if (notationConfiguration()->backgroundUseColor() || wallpaper.isNull()) {
        painter->fillRect(rect, notationConfiguration()->backgroundColor());
    } else {
        painter->drawTiledPixmap(rect, wallpaper, rect.topLeft() - PointF(m_matrix.m31(), m_matrix.m32()));
    }
}

PointF AbstractNotationPaintView::canvasCenter() const
{
    TRACEFUNC;
    RectF canvasRect = m_matrix.map(notationContentRect());

    qreal canvasWidth = canvasRect.width();
    qreal canvasHeight = canvasRect.height();

    qreal x = (width() - canvasWidth) / 2;
    qreal y = (height() - canvasHeight) / 2;

    return toLogical(PointF(x, y));
}

std::pair<qreal, qreal> AbstractNotationPaintView::constraintCanvas(qreal dx, qreal dy) const
{
    TRACEFUNC;
    RectF scrollableArea = scrollableAreaRect();
    RectF viewport = this->viewport();

    // horizontal
    {
        qreal newLeft = viewport.left() - dx;
        if (viewport.width() > scrollableArea.width()) {
            newLeft = scrollableArea.center().x() - viewport.width() / 2;
        } else {
            newLeft = qBound(scrollableArea.left(), newLeft, scrollableArea.right() - viewport.width());
        }
        dx = viewport.left() - newLeft;
    }

    // vertical
    {
        qreal newTop = viewport.top() - dy;
        if (viewport.height() > scrollableArea.height()) {
            newTop = scrollableArea.center().y() - viewport.height() / 2;
        } else {
            newTop = qBound(scrollableArea.top(), newTop, scrollableArea.bottom() - viewport.height());
        }
        dy = viewport.top() - newTop;
    }

    return { dx, dy };
}

QVariant AbstractNotationPaintView::matrix() const
{
    return Transform::toQTransform(m_matrix);
}

PointF AbstractNotationPaintView::viewportTopLeft() const
{
    return toLogical(PointF(0.0, 0.0));
}

RectF AbstractNotationPaintView::viewport() const
{
    return toLogical(RectF(0.0, 0.0, width(), height()));
}

QRectF AbstractNotationPaintView::viewport_property() const
{
    return viewport().toQRectF();
}

RectF AbstractNotationPaintView::notationContentRect() const
{
    TRACEFUNC;
    if (!notationElements()) {
        return RectF();
    }

    RectF result;
    for (const Page* page: notationElements()->pages()) {
        result.unite(page->ldata()->bbox().translated(page->pos()));
    }

    return result;
}

RectF AbstractNotationPaintView::scrollableAreaRect() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    qreal overscrollFactor = configuration()->isLimitCanvasScrollArea() ? 0.0 : SCROLL_LIMIT_OFF_OVERSCROLL_FACTOR;

    qreal overscrollX = viewport.width() * overscrollFactor;
    qreal overscrollY = viewport.height() * overscrollFactor;

    return notationContentRect().adjusted(-overscrollX, -overscrollY, overscrollX, overscrollY);
}

qreal AbstractNotationPaintView::horizontalScrollableSize() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    RectF contentRect = notationContentRect();

    qreal left = std::min(contentRect.left(), viewport.left());
    qreal right = std::max(contentRect.right(), viewport.right());

    qreal size = 0;
    if ((left < 0) && (right > 0)) {
        size = std::abs(left) + right;
    } else {
        size = std::abs(right) - std::abs(left);
    }

    return size;
}

qreal AbstractNotationPaintView::verticalScrollableSize() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    RectF contentRect = notationContentRect();

    qreal top = std::min(contentRect.top(), viewport.top());
    qreal bottom = std::max(contentRect.bottom(), viewport.bottom());

    qreal size = 0;
    if ((top < 0) && (bottom > 0)) {
        size = std::abs(top) + bottom;
    } else {
        size = std::abs(bottom) - std::abs(top);
    }

    return size;
}

qreal AbstractNotationPaintView::horizontalScrollbarSize() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    RectF contentRect = notationContentRect();

    if (viewport.left() < contentRect.left()
        && viewport.right() > contentRect.right()) {
        return 0;
    }

    qreal scrollableWidth = horizontalScrollableSize();
    if (qFuzzyIsNull(scrollableWidth)) {
        return 0;
    }

    return viewport.width() / scrollableWidth;
}

qreal AbstractNotationPaintView::verticalScrollbarSize() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    RectF contentRect = notationContentRect();

    if (viewport.top() < contentRect.top()
        && viewport.bottom() > contentRect.bottom()) {
        return 0;
    }

    qreal scrollableHeight = verticalScrollableSize();
    if (qFuzzyIsNull(scrollableHeight)) {
        return 0;
    }

    return viewport.height() / scrollableHeight;
}

qreal AbstractNotationPaintView::startHorizontalScrollPosition() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    RectF contentRect = notationContentRect();

    if (!viewport.isValid() || !contentRect.isValid()) {
        return 0.0;
    }

    return (viewport.left() - contentRect.left()) / contentRect.width();
}

qreal AbstractNotationPaintView::startVerticalScrollPosition() const
{
    TRACEFUNC;
    RectF viewport = this->viewport();
    RectF contentRect = notationContentRect();

    if (!viewport.isValid() || !contentRect.isValid()) {
        return 0.0;
    }

    return (viewport.top() - contentRect.top()) / contentRect.height();
}

bool AbstractNotationPaintView::adjustCanvasPosition(const RectF& logicRect, bool adjustVertically)
{
    TRACEFUNC;

    RectF viewRect = viewport();
    PointF pos = viewRect.topLeft();

    // Account for continuous panel if panning in continuous view
    qreal continuousPanelWidth = 0;
    if (notation()->viewMode() == engraving::LayoutMode::LINE) {
        continuousPanelWidth = m_continuousPanel->width();
    }
    viewRect.adjust(continuousPanelWidth, 0, 0, 0);

    double viewArea = viewRect.width() * viewRect.height();
    double logicRectArea = logicRect.width() * logicRect.height();

    if (viewArea < logicRectArea) {
        return false;
    }

    if (viewRect.contains(logicRect)) {
        return false;
    }

    constexpr int BORDER_SPACING_RATIO = 3;

    double _spatium = notationStyle()->styleValue(StyleId::spatium).toDouble();
    qreal border = _spatium * BORDER_SPACING_RATIO;
    qreal _scale = currentScaling();
    if (qFuzzyIsNull(_scale)) {
        _scale = 1;
    }

    PointF oldPos = pos;

    RectF showRect = logicRect;

    if (showRect.left() < viewRect.left()) {
        pos.setX(showRect.left() - border - continuousPanelWidth);
    } else if (showRect.left() > viewRect.right()) {
        pos.setX(showRect.right() - width() / _scale + border);
    } else if (viewRect.width() >= showRect.width() && showRect.right() > viewRect.right()) {
        pos.setX(showRect.left() - border - continuousPanelWidth);
    }

    if (adjustVertically) {
        if (showRect.top() < viewRect.top() && showRect.bottom() < viewRect.bottom()) {
            pos.setY(showRect.top() - border);
        } else if (showRect.top() > viewRect.bottom()) {
            pos.setY(showRect.bottom() - height() / _scale + border);
        } else if (viewRect.height() >= showRect.height() && showRect.bottom() > viewRect.bottom()) {
            pos.setY(showRect.top() - border);
        }
    }

    pos = alignToCurrentPageBorder(showRect, pos);

    if (pos == oldPos) {
        return false;
    }

    return moveCanvasToPosition(pos);
}

bool AbstractNotationPaintView::adjustCanvasPositionSmoothPan(const RectF& cursorRect)
{
    RectF viewRect = viewport();
    PointF pos(cursorRect.x() - (viewRect.width() / 2), viewRect.y());

    if (!viewport().intersects(cursorRect)) {
        pos.setY(cursorRect.y() - (viewRect.height() / 2));
    }

    return moveCanvasToPosition(pos);
}

bool AbstractNotationPaintView::ensureViewportInsideScrollableArea()
{
    TRACEFUNC;

    if (!m_notation) {
        return false;
    }

    auto [dx, dy] = constraintCanvas(0, 0);
    if (qFuzzyIsNull(dx) && qFuzzyIsNull(dy)) {
        return false;
    }

    Transform oldMatrix = m_matrix;
    m_matrix.translate(dx, dy);
    onMatrixChanged(oldMatrix, m_matrix, false);
    return true;
}

bool AbstractNotationPaintView::moveCanvasToPosition(const PointF& logicPos)
{
    TRACEFUNC;

    PointF viewTopLeft = viewportTopLeft();
    Transform oldMatrix = m_matrix;
    if (doMoveCanvas(viewTopLeft.x() - logicPos.x(), viewTopLeft.y() - logicPos.y())) {
        onMatrixChanged(oldMatrix, m_matrix, false);
        return true;
    }

    return false;
}

bool AbstractNotationPaintView::moveCanvas(qreal dx, qreal dy)
{
    TRACEFUNC;

    Transform oldMatrix = m_matrix;
    bool moved = doMoveCanvas(dx, dy);

    if (moved) {
        onMatrixChanged(oldMatrix, m_matrix, false);

        m_autoScrollEnabled = false;
        m_enableAutoScrollTimer.start(2000);

        hideElementPopup();
    }

    return moved;
}

bool AbstractNotationPaintView::doMoveCanvas(qreal dx, qreal dy)
{
    if (!m_notation) {
        return false;
    }

    if (qFuzzyIsNull(dx) && qFuzzyIsNull(dy)) {
        return false;
    }

    auto [correctedDX, correctedDY] = constraintCanvas(dx, dy);
    if (qFuzzyIsNull(correctedDX) && qFuzzyIsNull(correctedDY)) {
        return false;
    }

    m_matrix.translate(correctedDX, correctedDY);

    return true;
}

void AbstractNotationPaintView::scheduleRedraw(const muse::RectF& rect)
{
    QRect qrect = correctDrawRect(rect).toQRect();
    update(qrect);
}

RectF AbstractNotationPaintView::correctDrawRect(const RectF& rect) const
{
    if (!rect.isValid() || rect.isNull()) {
        return RectF(0, 0, width(), height());
    }

    return rect;
}

void AbstractNotationPaintView::moveCanvasVertical(qreal dy)
{
    moveCanvas(0, dy);
}

void AbstractNotationPaintView::moveCanvasHorizontal(qreal dx)
{
    moveCanvas(dx, 0);
}

qreal AbstractNotationPaintView::currentScaling() const
{
    return m_matrix.m11();
}

void AbstractNotationPaintView::setScaling(qreal scaling, const PointF& pos, bool overrideZoomType)
{
    TRACEFUNC;

    if (!m_notation) {
        return;
    }

    hideElementPopup();

    qreal currentScaling = this->currentScaling();

    IF_ASSERT_FAILED(!qFuzzyIsNull(scaling)) {
        return;
    }

    if (qFuzzyCompare(currentScaling, scaling)) {
        return;
    }

    if (qFuzzyIsNull(currentScaling)) {
        currentScaling = 1;
    }

    qreal deltaScaling = scaling / currentScaling;
    scale(deltaScaling, pos, overrideZoomType);
}

void AbstractNotationPaintView::scale(qreal factor, const PointF& pos, bool overrideZoomType)
{
    TRACEFUNC;

    if (!m_notation) {
        return;
    }

    if (qFuzzyCompare(factor, 1.0)) {
        return;
    }

    PointF pointBeforeScaling = toLogical(pos);

    Transform oldMatrix = m_matrix;
    m_matrix.scale(factor, factor);

    PointF pointAfterScaling = toLogical(pos);

    qreal dx = pointAfterScaling.x() - pointBeforeScaling.x();
    qreal dy = pointAfterScaling.y() - pointBeforeScaling.y();

    doMoveCanvas(dx, dy);

    onMatrixChanged(oldMatrix, m_matrix, overrideZoomType);
}

void AbstractNotationPaintView::pinchToZoom(qreal scaleFactor, const QPointF& pos)
{
    if (isInited()) {
        m_inputController->pinchToZoom(scaleFactor, pos);
    }
}

void AbstractNotationPaintView::wheelEvent(QWheelEvent* event)
{
    TRACEFUNC;
    if (isInited()) {
        m_inputController->wheelEvent(event);
    }
}

void AbstractNotationPaintView::forceFocusIn()
{
    TRACEFUNC;
    setFocus(true);
    emit activeFocusRequested();
    forceActiveFocus();
}

void AbstractNotationPaintView::onContextMenuIsOpenChanged(bool open)
{
    m_isContextMenuOpen = open;
}

void AbstractNotationPaintView::onElementPopupIsOpenChanged(const PopupModelType& popupType)
{
    m_currentElementPopupType = popupType;
}

void AbstractNotationPaintView::mousePressEvent(QMouseEvent* event)
{
    TRACEFUNC;
    forceFocusIn();

    if (isInited()) {
        m_inputController->mousePressEvent(event);
    }
}

void AbstractNotationPaintView::mouseMoveEvent(QMouseEvent* event)
{
    TRACEFUNC;
    if (isInited()) {
        m_inputController->mouseMoveEvent(event);
    }
}

void AbstractNotationPaintView::mouseDoubleClickEvent(QMouseEvent* event)
{
    TRACEFUNC;
    forceFocusIn();

    if (isInited()) {
        m_inputController->mouseDoubleClickEvent(event);
    }
}

void AbstractNotationPaintView::mouseReleaseEvent(QMouseEvent* event)
{
    if (isInited()) {
        m_inputController->mouseReleaseEvent(event);
    }
}

void AbstractNotationPaintView::hoverMoveEvent(QHoverEvent* event)
{
    if (isInited()) {
        m_inputController->hoverMoveEvent(event);
    }
}

void AbstractNotationPaintView::hoverLeaveEvent(QHoverEvent* event)
{
    if (isInited()) {
        m_inputController->hoverLeaveEvent(event);
    }
}

bool AbstractNotationPaintView::shortcutOverride(QKeyEvent* event)
{
    if (isInited()) {
        return m_inputController->shortcutOverrideEvent(event);
    }

    return false;
}

void AbstractNotationPaintView::keyPressEvent(QKeyEvent* event)
{
    if (isInited()) {
        m_inputController->keyPressEvent(event);
    }

    if (event->key() == m_lastAcceptedKey) {
        // required to prevent Qt-Quick from changing focus on tab
        m_lastAcceptedKey = -1;
    }

    return;
}

void AbstractNotationPaintView::keyReleaseEvent(QKeyEvent* event)
{
    if (isInited()) {
        m_inputController->keyReleaseEvent(event);
    }
}

bool AbstractNotationPaintView::event(QEvent* event)
{
    if (!isInited()) {
        return QQuickPaintedItem::event(event);
    }

    QEvent::Type eventType = event->type();
    auto keyEvent = dynamic_cast<QKeyEvent*>(event);

    bool isContextMenuEvent = ((eventType == QEvent::ShortcutOverride && keyEvent->key() == Qt::Key_Menu)
                               || eventType == QEvent::Type::ContextMenu) && hasFocus();

    if (isContextMenuEvent) {
        QContextMenuEvent* contextMenuEvent = dynamic_cast<QContextMenuEvent*>(event);
        if (contextMenuEvent && contextMenuEvent->reason() == QContextMenuEvent::Mouse
            && m_inputController->ignoreNextMouseContextMenuEvent()) {
            return true;
        }
        QPointF pos = contextMenuEvent && !contextMenuEvent->pos().isNull()
                      ? mapFromGlobal(contextMenuEvent->globalPos())
                      : fromLogical(m_inputController->selectionElementPos()).toQPointF();
        showContextMenu(m_inputController->selectionType(), pos);
        return true;
    } else if (eventType == QEvent::Type::ShortcutOverride) {
        bool shouldOverrideShortcut = shortcutOverride(keyEvent);

        if (shouldOverrideShortcut) {
            m_lastAcceptedKey = keyEvent->key();
            keyEvent->accept();
            return true;
        }
    }

    return QQuickPaintedItem::event(event);
}

void AbstractNotationPaintView::inputMethodEvent(QInputMethodEvent* event)
{
    if (isInited()) {
        m_inputController->inputMethodEvent(event);
    }
}

QVariant AbstractNotationPaintView::inputMethodQuery(Qt::InputMethodQuery query) const
{
    if (isInited() && m_inputController->canHandleInputMethodQuery(query)) {
        return m_inputController->inputMethodQuery(query);
    }

    return QQuickPaintedItem::inputMethodQuery(query);
}

void AbstractNotationPaintView::dragEnterEvent(QDragEnterEvent* event)
{
    if (isInited()) {
        m_inputController->dragEnterEvent(event);
    }
}

void AbstractNotationPaintView::dragLeaveEvent(QDragLeaveEvent* event)
{
    if (isInited()) {
        m_inputController->dragLeaveEvent(event);
    }
}

void AbstractNotationPaintView::dragMoveEvent(QDragMoveEvent* event)
{
    if (isInited()) {
        m_inputController->dragMoveEvent(event);
    }
}

void AbstractNotationPaintView::dropEvent(QDropEvent* event)
{
    if (isInited()) {
        m_inputController->dropEvent(event);
    }
}

void AbstractNotationPaintView::setNotation(INotationPtr notation)
{
    m_notation = notation;

    if (m_loadCalled) {
        m_continuousPanel->setNotation(m_notation);
        m_playbackCursor->setNotation(m_notation);
        m_loopInMarker->setNotation(m_notation);
        m_loopOutMarker->setNotation(m_notation);
    }
}

void AbstractNotationPaintView::setReadonly(bool readonly)
{
    m_readonly = readonly;
    if (m_inputController) {
        m_inputController->setReadonly(m_readonly);
    }
}

void AbstractNotationPaintView::clear()
{
    Transform oldMatrix = m_matrix;
    m_matrix = Transform();
    m_previousHorizontalScrollPosition = 0;
    m_previousVerticalScrollPosition = 0;
    m_shadowNoteRect = RectF();
    onMatrixChanged(oldMatrix, m_matrix, false);
}

qreal AbstractNotationPaintView::width() const
{
    return QQuickPaintedItem::width();
}

qreal AbstractNotationPaintView::height() const
{
    return QQuickPaintedItem::height();
}

PointF AbstractNotationPaintView::toLogical(const PointF& point) const
{
    return m_matrix.inverted().map(point);
}

PointF AbstractNotationPaintView::toLogical(const QPointF& point) const
{
    return toLogical(PointF::fromQPointF(point));
}

RectF AbstractNotationPaintView::toLogical(const RectF& rect) const
{
    return m_matrix.inverted().map(rect);
}

PointF AbstractNotationPaintView::fromLogical(const PointF& point) const
{
    return m_matrix.map(point);
}

RectF AbstractNotationPaintView::fromLogical(const RectF& rect) const
{
    return m_matrix.map(rect);
}

bool AbstractNotationPaintView::isInited() const
{
    if (qFuzzyIsNull(width()) || qFuzzyIsNull(height())) {
        return false;
    }

    return notation() != nullptr;
}

void AbstractNotationPaintView::onPlayingChanged()
{
    TRACEFUNC;

    if (!notationPlayback()) {
        return;
    }

    bool isPlaying = playbackController()->isPlaying();
    m_playbackCursor->setVisible(isPlaying);

    if (m_playbackCursorItem) {
        m_playbackCursorItem->setVisible(isPlaying);
    }

    m_autoScrollEnabled = true;
    m_enableAutoScrollTimer.stop();

    if (isPlaying) {
        audio::secs_t pos = globalContext()->playbackState()->playbackPosition();
        if (PianoRollView::isScoreNoteHighlightEnabled()) {
            HighlightClock* clk = getOrCreateHighlightClock(this, [this]() {
                return isVisible() && playbackController() && playbackController()->isPlaying()
                    && notationPlayback() && PianoRollView::isScoreNoteHighlightEnabled();
            }, nullptr);
            clk->reset(double(pos) * 1000.0);
            clk->timer.start();
        }
        muse::midi::tick_t tick = notationPlayback()->secToTick(pos);
        movePlaybackCursor(tick);
        scheduleRedraw();
    } else {
        if (auto it = s_highlightClocks.find(this); it != s_highlightClocks.end() && it->second) {
            it->second->timer.stop();
            it->second->elapsed.invalidate();
            it->second->hasDisplay = false;
            if (it->second->overlay) {
                it->second->overlay->setVisible(false);
            }
        }
        if (m_playbackCursorItem) {
            m_playbackCursorItem->setOpacity(1.0);
        }
        scheduleRedraw();
    }
}

void AbstractNotationPaintView::movePlaybackCursor(muse::midi::tick_t tick)
{
    TRACEFUNC;

    if (!notationPlayback()) {
        return;
    }

    RectF oldCursorRect = m_playbackCursor->rect();
    m_playbackCursor->move(tick);
    const RectF& newCursorRect = m_playbackCursor->rect();

    if (newCursorRect != oldCursorRect) {
        onPlaybackCursorRectChanged();
    }

    if (!m_playbackCursor->visible() || newCursorRect.isNull()) {
        return;
    }

    if (m_isAutomaticallyPanEnabled) {
        if ((notation()->viewMode() == engraving::LayoutMode::LINE) && m_isSmoothPanningEnabled
            && adjustCanvasPositionSmoothPan(newCursorRect)) {
            return;
        }

        if (m_autoScrollEnabled) {
            bool adjustVertically = needAdjustCanvasVerticallyWhilePlayback(newCursorRect);
            if (adjustCanvasPosition(newCursorRect, adjustVertically)) {
                return;
            }
        }
    }
}

bool AbstractNotationPaintView::needAdjustCanvasVerticallyWhilePlayback(const RectF& cursorRect)
{
    if (!viewport().intersects(cursorRect)) {
        return true;
    }

    const Page* page = pageByPoint(cursorRect.topRight());
    if (!page) {
        return false;
    }

    int nonEmptySystemCount = 0;

    for (const System* system : page->systems()) {
        if (!system->staves().empty()) {
            nonEmptySystemCount++;
        }
    }

    return nonEmptySystemCount > 1;
}

void AbstractNotationPaintView::onPlaybackCursorRectChanged()
{
    if (!m_playbackCursor || !m_playbackCursorItem) {
        return;
    }

    QRectF cursorRect = fromLogical(m_playbackCursor->rect()).toQRectF();
    cursorRect.setWidth(std::max(std::round(cursorRect.width()), 1.0)); // makes it move more smoothly

    QRectF viewRect(0.0, 0.0, width(), height());
    QRectF newRect = cursorRect.intersected(viewRect);

    const bool smoothCursorActive = playbackController() && playbackController()->isPlaying()
        && PianoRollView::isScoreNoteHighlightEnabled();
    if (!smoothCursorActive) {
        m_playbackCursorItem->setX(newRect.x());
    }
    m_playbackCursorItem->setY(newRect.y());
    m_playbackCursorItem->setSize(newRect.size());
}

const Page* AbstractNotationPaintView::pageByPoint(const PointF& point) const
{
    INotationElementsPtr elements = notationElements();
    return elements ? elements->pageByPoint(point) : nullptr;
}

PointF AbstractNotationPaintView::alignToCurrentPageBorder(const RectF& showRect, const PointF& pos) const
{
    TRACEFUNC;

    PointF result = pos;
    const Page* page = pageByPoint(showRect.topLeft());
    if (!page) {
        return result;
    }

    RectF viewRect = viewport();

    if (result.x() < page->x() || viewRect.width() >= page->width()) {
        result.setX(page->x());
    } else if (viewRect.width() < page->width() && viewRect.width() + pos.x() > page->width() + page->x()) {
        result.setX((page->width() + page->x()) - viewRect.width());
    }
    if (result.y() < page->y() || viewRect.height() >= page->height()) {
        result.setY(page->y());
    } else if (viewRect.height() < page->height() && viewRect.height() + pos.y() > page->height() + page->y()) {
        result.setY((page->height() + page->y()) - viewRect.height());
    }

    return result;
}

bool AbstractNotationPaintView::publishMode() const
{
    return m_publishMode;
}

void AbstractNotationPaintView::setPublishMode(bool arg)
{
    if (m_publishMode == arg) {
        return;
    }

    m_publishMode = arg;
    emit publishModeChanged();
}

bool AbstractNotationPaintView::isMainView() const
{
    return m_isMainView;
}

void AbstractNotationPaintView::setIsMainView(bool isMainView)
{
    if (m_isMainView == isMainView) {
        return;
    }

    m_isMainView = isMainView;
    emit isMainViewChanged(m_isMainView);
}

void AbstractNotationPaintView::setPlaybackCursorItem(QQuickItem* cursor)
{
    if (m_playbackCursorItem == cursor) {
        return;
    }

    m_playbackCursorItem = cursor;

    if (m_playbackCursorItem) {
        m_playbackCursorItem->setVisible(playbackController()->isPlaying());
        m_playbackCursorItem->setEnabled(false); // ignore mouse & keyboard events
        m_playbackCursorItem->setProperty("color", notationConfiguration()->playbackCursorColor());

        connect(m_playbackCursorItem, &QObject::destroyed, this, [this]() {
            m_playbackCursorItem = nullptr;
        });
    }
}
