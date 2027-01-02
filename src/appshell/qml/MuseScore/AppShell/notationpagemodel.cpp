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
#include "notationpagemodel.h"
#include "notationscene/internal/re_i18n.h"

#include "internal/applicationuiactions.h"
#include "dockwindow/idockwindow.h"
#include "engraving/dom/score.h"
#include "engraving/dom/system.h"

#include "async/async.h"

#include "log.h"

using namespace mu::appshell;
using namespace mu::notation;
using namespace muse::actions;

NotationPageModel::NotationPageModel(QObject* parent)
    : QObject(parent), muse::Contextable(muse::iocCtxForQmlObject(this))
{
}

bool NotationPageModel::isNavigatorVisible() const
{
    return configuration()->isNotationNavigatorVisible();
}

bool NotationPageModel::isBraillePanelVisible() const
{
    return brailleConfiguration()->braillePanelEnabled();
}

QString NotationPageModel::currentLayoutPreset() const
{
    return m_currentLayoutPreset;
}

bool NotationPageModel::isSpanish() const
{
    return mu::notation::isSpanishUi();
}

void NotationPageModel::applyLayoutPreset(const QString& presetId)
{
    TRACEFUNC;

    muse::dock::IDockWindow* window = dockWindowProvider()->window();
    if (!window) {
        return;
    }

    const QStringList allPanels = {
        PALETTES_PANEL_NAME,
        LAYOUT_PANEL_NAME,
        INSPECTOR_PANEL_NAME,
        SELECTION_FILTERS_PANEL_NAME,
        UNDO_HISTORY_PANEL_NAME,
        MIXER_PANEL_NAME,
        PIANO_KEYBOARD_PANEL_NAME,
        PIANO_ROLL_PANEL_NAME,
        TIMELINE_PANEL_NAME,
        DRUMSET_PANEL_NAME,
        PERCUSSION_PANEL_NAME
    };

    auto closePanel = [window](const QString& name) {
        if (window->isDockOpen(name)) {
            window->setDockOpen(name, false);
        }
    };

    auto openDockedPanel = [window](const QString& name) {
        if (window->isDockFloating(name)) {
            window->toggleDockFloating(name);
        }
        window->setDockOpen(name, true);
    };

    // Keep current view mode (Continuous/Page) untouched.
    // Opening a pair of panels in the same group/location auto-tabs them via DockPageView::findPanelForTab.
    if (presetId == QLatin1String("classic")) {
        for (const QString& name : allPanels) {
            if (name != PALETTES_PANEL_NAME && name != INSPECTOR_PANEL_NAME) {
                closePanel(name);
            }
        }

        openDockedPanel(PALETTES_PANEL_NAME);
        openDockedPanel(INSPECTOR_PANEL_NAME);
    } else if (presetId == QLatin1String("study") || presetId == QLatin1String("practice")) {
        for (const QString& name : allPanels) {
            if (name != PIANO_ROLL_PANEL_NAME) {
                closePanel(name);
            }
        }

        openDockedPanel(PIANO_ROLL_PANEL_NAME);
    } else if (presetId == QLatin1String("mixing")) {
        for (const QString& name : allPanels) {
            if (name != MIXER_PANEL_NAME && name != PIANO_ROLL_PANEL_NAME) {
                closePanel(name);
            }
        }

        openDockedPanel(MIXER_PANEL_NAME);
        openDockedPanel(PIANO_ROLL_PANEL_NAME);
    } else if (presetId == QLatin1String("clean")) {
        for (const QString& name : allPanels) {
            closePanel(name);
        }
    } else {
        return;
    }

    if (m_currentLayoutPreset != presetId) {
        m_currentLayoutPreset = presetId;
        emit currentLayoutPresetChanged();
    }
}

void NotationPageModel::fitContinuousViewToHeight(double viewHeightPx)
{
    if (viewHeightPx <= 50.0) {
        return;
    }

    INotationPtr notation = globalContext()->currentNotation();
    if (!notation || notation->viewMode() != ViewMode::LINE || !notation->elements()) {
        return;
    }

    mu::engraving::Score* score = notation->elements()->msScore();
    if (!score || score->systems().empty()) {
        return;
    }

    const mu::engraving::System* sys = score->systems().front();
    if (!sys || !sys->ldata()) {
        return;
    }

    const double spatium = score->style().spatium();
    const double sysH = sys->ldata()->bbox().height();
    const double totalH = sysH + 2.5 * spatium; // generous top/bottom margin so nothing is clipped
    if (totalH <= 1.0) {
        return;
    }

    const double desiredScaling = viewHeightPx / totalH;
    int zoomPct = notationConfiguration()->zoomPercentageFromScaling(desiredScaling);
    zoomPct = std::clamp(zoomPct, 25, 400);
    dispatcher()->dispatch("zoom-x-percent", ActionData::make_arg1<int>(zoomPct));
}

void NotationPageModel::init()
{
    TRACEFUNC;

    if (m_inited) {
        return;
    }

    for (const ActionCode& actionCode : ApplicationUiActions::toggleDockActions().keys()) {
        DockName dockName = ApplicationUiActions::toggleDockActions()[actionCode];
        dispatcher()->reg(this, actionCode, [=]() { toggleDock(dockName); });
    }

    globalContext()->currentNotationChanged().onNotify(this, [this]() {
        onNotationChanged();
        scheduleUpdateDrumsetPanelVisibility();
        scheduleUpdatePercussionPanelVisibility();
    });

    extensionsProvider()->manifestListChanged().onNotify(this, [this]() {
        scheduleUpdateExtensionsToolBarVisibility();
    });

    extensionsProvider()->manifestChanged().onReceive(this, [this](const muse::extensions::Manifest&) {
        scheduleUpdateExtensionsToolBarVisibility();
    });

    brailleConfiguration()->braillePanelEnabledChanged().onNotify(this, [this]() {
        emit isBraillePanelVisibleChanged();
    });

    onNotationChanged();

    scheduleUpdateDrumsetPanelVisibility();
    scheduleUpdatePercussionPanelVisibility();
    scheduleUpdateExtensionsToolBarVisibility();

    notationSceneConfiguration()->useNewPercussionPanelChanged().onNotify(this, [this]() {
        scheduleUpdateDrumsetPanelVisibility();
        scheduleUpdatePercussionPanelVisibility();
    });

    notationSceneConfiguration()->percussionPanelAutoShowModeChanged().onNotify(this, [this]() {
        scheduleUpdatePercussionPanelVisibility();
    });

    m_inited = true;
}

QString NotationPageModel::notationToolBarName() const
{
    return NOTATION_TOOLBAR_NAME;
}

QString NotationPageModel::playbackToolBarName() const
{
    return PLAYBACK_TOOLBAR_NAME;
}

QString NotationPageModel::undoRedoToolBarName() const
{
    return UNDO_REDO_TOOLBAR_NAME;
}

QString NotationPageModel::noteInputBarName() const
{
    return NOTE_INPUT_BAR_NAME;
}

QString NotationPageModel::extensionsToolBarName() const
{
    return EXTENSIONS_TOOLBAR_NAME;
}

QString NotationPageModel::palettesPanelName() const
{
    return PALETTES_PANEL_NAME;
}

QString NotationPageModel::layoutPanelName() const
{
    return LAYOUT_PANEL_NAME;
}

QString NotationPageModel::inspectorPanelName() const
{
    return INSPECTOR_PANEL_NAME;
}

QString NotationPageModel::selectionFiltersPanelName() const
{
    return SELECTION_FILTERS_PANEL_NAME;
}

QString NotationPageModel::undoHistoryPanelName() const
{
    return UNDO_HISTORY_PANEL_NAME;
}

QString NotationPageModel::mixerPanelName() const
{
    return MIXER_PANEL_NAME;
}

QString NotationPageModel::pianoKeyboardPanelName() const
{
    return PIANO_KEYBOARD_PANEL_NAME;
}

QString NotationPageModel::pianoRollPanelName() const
{
    return PIANO_ROLL_PANEL_NAME;
}

QString NotationPageModel::timelinePanelName() const
{
    return TIMELINE_PANEL_NAME;
}

QString NotationPageModel::drumsetPanelName() const
{
    return DRUMSET_PANEL_NAME;
}

QString NotationPageModel::percussionPanelName() const
{
    return PERCUSSION_PANEL_NAME;
}

QString NotationPageModel::statusBarName() const
{
    return NOTATION_STATUSBAR_NAME;
}

void NotationPageModel::onNotationChanged()
{
    INotationPtr notation = globalContext()->currentNotation();
    if (!notation) {
        return;
    }

    INotationNoteInputPtr noteInput = notation->interaction()->noteInput();
    noteInput->stateChanged().onNotify(this, [this]() {
        scheduleUpdateDrumsetPanelVisibility();
        scheduleUpdatePercussionPanelVisibility();
    }, Asyncable::Mode::SetReplace /* FIXME */);

    INotationInteractionPtr notationInteraction = notation->interaction();
    notationInteraction->selectionChanged().onNotify(this, [this]() {
        scheduleUpdateDrumsetPanelVisibility();
        scheduleUpdatePercussionPanelVisibility();
    }, Asyncable::Mode::SetReplace /* FIXME */);
}

void NotationPageModel::toggleDock(const QString& name)
{
    if (name == NOTATION_NAVIGATOR_PANEL_NAME) {
        configuration()->setIsNotationNavigatorVisible(!isNavigatorVisible());
        emit isNavigatorVisibleChanged();
        return;
    }

    if (name == NOTATION_BRAILLE_PANEL_NAME) {
        brailleConfiguration()->setBraillePanelEnabled(!isBraillePanelVisible());
        emit isBraillePanelVisibleChanged();
        return;
    }

    dispatcher()->dispatch("dock-toggle", ActionData::make_arg1<QString>(name));
}

void NotationPageModel::scheduleUpdateDrumsetPanelVisibility()
{
    if (m_updateDrumsetPanelVisibilityScheduled) {
        return;
    }

    m_updateDrumsetPanelVisibilityScheduled = true;

    //! NOTE: ensure we don't update it multiple times in succession
    muse::async::Async::call(this, [this]() {
        doUpdateDrumsetPanelVisibility();
        m_updateDrumsetPanelVisibilityScheduled = false;
    });
}

void NotationPageModel::doUpdateDrumsetPanelVisibility()
{
    TRACEFUNC;

    const muse::dock::IDockWindow* window = dockWindowProvider()->window();
    if (!window) {
        return;
    }

    auto setDrumsetPanelOpen = [this, window](bool open) {
        if (open == window->isDockOpen(DRUMSET_PANEL_NAME)) {
            return;
        }

        dispatcher()->dispatch("dock-set-open", ActionData::make_arg2<QString, bool>(DRUMSET_PANEL_NAME, open));
    };

    // This should never be open when the new percussion panel is in use...
    if (notationSceneConfiguration()->useNewPercussionPanel()) {
        setDrumsetPanelOpen(false);
        return;
    }

    const INotationPtr notation = globalContext()->currentNotation();
    if (!notation) {
        setDrumsetPanelOpen(false);
        return;
    }

    const INotationNoteInputPtr noteInput = notation->interaction()->noteInput();
    const bool shouldOpen = noteInput->isNoteInputMode() && noteInput->state().drumset() != nullptr;

    setDrumsetPanelOpen(shouldOpen);
}

void NotationPageModel::scheduleUpdatePercussionPanelVisibility()
{
    if (m_updatePercussionPanelVisibilityScheduled) {
        return;
    }

    m_updatePercussionPanelVisibilityScheduled = true;

    //! NOTE: ensure we don't update it multiple times in succession
    muse::async::Async::call(this, [this]() {
        doUpdatePercussionPanelVisibility();
        m_updatePercussionPanelVisibilityScheduled = false;
    });
}

void NotationPageModel::doUpdatePercussionPanelVisibility()
{
    TRACEFUNC;

    //! NOTE: If the user is entering percussion notes with the piano keyboard, we can assume that they
    //! don't want the percussion panel to auto-show...
    const muse::dock::IDockWindow* window = dockWindowProvider()->window();
    if (!window || window->isDockOpen(PIANO_KEYBOARD_PANEL_NAME)) {
        return;
    }

    auto setPercussionPanelOpen = [this, window](bool open) {
        if (open == window->isDockOpen(PERCUSSION_PANEL_NAME)) {
            return;
        }

        dispatcher()->dispatch("dock-set-open", ActionData::make_arg2<QString, bool>(PERCUSSION_PANEL_NAME, open));
    };

    // This should never be open when the old drumset panel is in use...
    if (!notationSceneConfiguration()->useNewPercussionPanel()) {
        setPercussionPanelOpen(false);
        return;
    }

    const PercussionPanelAutoShowMode autoShowMode = notationSceneConfiguration()->percussionPanelAutoShowMode();
    const INotationPtr notation = globalContext()->currentNotation();
    if (!notation || !notation->elements() || autoShowMode == PercussionPanelAutoShowMode::NEVER) {
        return;
    }

    const INotationNoteInputPtr noteInput = notation->interaction()->noteInput();
    const bool autoClose = notationSceneConfiguration()->autoClosePercussionPanel();
    if (noteInput && !noteInput->isNoteInputMode() && autoShowMode == PercussionPanelAutoShowMode::UNPITCHED_STAFF_NOTE_INPUT) {
        if (autoClose) {
            setPercussionPanelOpen(false);
        }
        return;
    }

    const mu::engraving::Score* score = notation->elements()->msScore();
    const INotationSelectionPtr selection = notation->interaction()->selection();
    if (!score || !selection || selection->isNone()) {
        if (autoClose) {
            setPercussionPanelOpen(false);
        }
        return;
    }

    if (selection->isRange()) {
        const INotationSelectionRangePtr rangeSelection = selection->range();
        if (!rangeSelection) {
            if (autoClose) {
                setPercussionPanelOpen(false);
            }
            return;
        }
        for (const Part* p : rangeSelection->selectedParts()) {
            if (p->hasDrumStaff()) {
                continue;
            }
            if (autoClose) {
                setPercussionPanelOpen(false);
            }
            return;
        }
    } else {
        for (const EngravingItem* e : selection->elements()) {
            const Staff* staff = e->staff();
            if (staff && staff->isDrumStaff(e->tick())) {
                continue;
            }
            if (autoClose) {
                setPercussionPanelOpen(false);
            }
            return;
        }
    }

    setPercussionPanelOpen(true);
}

void NotationPageModel::scheduleUpdateExtensionsToolBarVisibility()
{
    if (m_updateExtensionsToolBarVisibilityScheduled) {
        return;
    }

    m_updateExtensionsToolBarVisibilityScheduled = true;

    //! NOTE: ensure we don't update it multiple times in succession
    muse::async::Async::call(this, [this]() {
        doUpdateExtensionsToolBarVisibility();
        m_updateExtensionsToolBarVisibilityScheduled = false;
    });
}

void NotationPageModel::doUpdateExtensionsToolBarVisibility()
{
    const muse::dock::IDockWindow* window = dockWindowProvider()->window();
    if (!window) {
        return;
    }

    auto setExtensionsToolBarOpen = [this, window](bool open) {
        if (open == window->isDockOpen(EXTENSIONS_TOOLBAR_NAME)) {
            return;
        }

        dispatcher()->dispatch("dock-set-open", ActionData::make_arg2<QString, bool>(EXTENSIONS_TOOLBAR_NAME, open));
    };

    muse::extensions::ManifestList enabledExtensions = extensionsProvider()->manifestList(muse::extensions::Filter::Enabled);
    for (const muse::extensions::Manifest& m : enabledExtensions) {
        for (const muse::extensions::Action& a : m.actions) {
            if (!a.showOnToolbar) {
                continue;
            }

            setExtensionsToolBarOpen(true);
            return;
        }
    }

    setExtensionsToolBarOpen(false);
}
