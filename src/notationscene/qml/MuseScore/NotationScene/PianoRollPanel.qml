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
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Muse.Ui
import Muse.UiComponents
import MuseScore.NotationScene

ColumnLayout {
    id: root

    property var navigationSection: null
    property int contentNavigationPanelOrderStart: 0

    function t(en, es) { return pianoRollView.isSpanish ? es : en }

    spacing: 0

    Component.onCompleted: {
        pianoRollView.init()
    }

    // Native MuseScore toolbar reacting dynamically to ui.theme (light & dark).
    // Uses Flow + clip: true + compact buttons (minWidth: 0) so controls never overflow
    // when docked side-by-side with the score.
    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: Math.max(38, toolbarFlow.height + 12)
        Layout.minimumHeight: 38
        color: ui.theme.backgroundSecondaryColor
        clip: true

        SeparatorLine {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
        }

        Flow {
            id: toolbarFlow
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.topMargin: 6
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            spacing: 6

            // Label mode selector using native compact FlatButtons
            Row {
                spacing: 3

                Repeater {
                    model: [
                        { label: "Auto", mode: 0 },
                        { label: root.t("Solfège", "Solfeo"), mode: 1 },
                        { label: root.t("English", "Inglés"), mode: 2 },
                        { label: root.t("Hide", "Ocultar"), mode: 3 }
                    ]

                    delegate: FlatButton {
                        text: modelData.label
                        height: 26
                        isNarrow: true
                        minWidth: 0
                        margins: 8
                        accentButton: pianoRollView.labelMode === modelData.mode
                        transparent: pianoRollView.labelMode !== modelData.mode
                        onClicked: pianoRollView.labelMode = modelData.mode
                    }
                }
            }

            Rectangle {
                width: 1
                height: 20
                color: ui.theme.strokeColor
            }

            // Left / Right hand toggles + inline color swatches (matching keyboard left-to-right order)
            Row {
                spacing: 3

                FlatButton {
                    text: root.t("LH", "Izq.")
                    height: 26
                    isNarrow: true
                    minWidth: 0
                    margins: 8
                    normalColor: pianoRollView.showLeftHand ? pianoRollView.leftHandColor : ui.theme.buttonColor
                    onClicked: pianoRollView.showLeftHand = !pianoRollView.showLeftHand
                }

                Item {
                    id: lhColorBtn
                    width: 18
                    height: 26

                    Rectangle {
                        anchors.centerIn: parent
                        width: 12
                        height: 12
                        radius: 6
                        color: pianoRollView.leftHandColor
                        border.width: 1
                        border.color: ui.theme.strokeColor
                    }

                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: lhColorPopup.open()
                    }

                    Popup {
                        id: lhColorPopup
                        x: 0
                        y: lhColorBtn.height + 2
                        padding: 6
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                        background: Rectangle {
                            color: ui.theme.popupBackgroundColor
                            border.width: 1
                            border.color: ui.theme.strokeColor
                            radius: 4
                        }

                        contentItem: Column {
                            spacing: 6
                            Grid {
                                columns: 4
                                spacing: 5
                                Repeater {
                                    model: [ "#38B295", "#228B7E", "#3B82F6", "#6366F1", "#A855F7", "#EC4899", "#F59E0B", "#E05A5A" ]
                                    delegate: Rectangle {
                                        required property string modelData
                                        width: 18
                                        height: 18
                                        radius: 9
                                        color: modelData
                                        border.width: pianoRollView.leftHandColor.toString().toLowerCase() === modelData.toLowerCase() ? 2 : 1
                                        border.color: pianoRollView.leftHandColor.toString().toLowerCase() === modelData.toLowerCase() ? ui.theme.fontPrimaryColor : ui.theme.strokeColor
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked: {
                                                pianoRollView.leftHandColor = modelData
                                                lhColorPopup.close()
                                            }
                                        }
                                    }
                                }
                            }
                            FlatButton {
                                width: parent.width
                                height: 22
                                isNarrow: true
                                minWidth: 0
                                text: root.t("Default", "Por defecto")
                                transparent: true
                                onClicked: {
                                    pianoRollView.resetHandColors()
                                    lhColorPopup.close()
                                }
                            }
                        }
                    }
                }

                FlatButton {
                    text: root.t("RH", "Der.")
                    height: 26
                    isNarrow: true
                    minWidth: 0
                    margins: 8
                    normalColor: pianoRollView.showRightHand ? pianoRollView.rightHandColor : ui.theme.buttonColor
                    onClicked: pianoRollView.showRightHand = !pianoRollView.showRightHand
                }

                Item {
                    id: rhColorBtn
                    width: 18
                    height: 26

                    Rectangle {
                        anchors.centerIn: parent
                        width: 12
                        height: 12
                        radius: 6
                        color: pianoRollView.rightHandColor
                        border.width: 1
                        border.color: ui.theme.strokeColor
                    }

                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: rhColorPopup.open()
                    }

                    Popup {
                        id: rhColorPopup
                        x: 0
                        y: rhColorBtn.height + 2
                        padding: 6
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                        background: Rectangle {
                            color: ui.theme.popupBackgroundColor
                            border.width: 1
                            border.color: ui.theme.strokeColor
                            radius: 4
                        }

                        contentItem: Column {
                            spacing: 6
                            Grid {
                                columns: 4
                                spacing: 5
                                Repeater {
                                    model: [ "#E05A5A", "#F43F5E", "#F97316", "#F59E0B", "#3B82F6", "#6366F1", "#A855F7", "#38B295" ]
                                    delegate: Rectangle {
                                        required property string modelData
                                        width: 18
                                        height: 18
                                        radius: 9
                                        color: modelData
                                        border.width: pianoRollView.rightHandColor.toString().toLowerCase() === modelData.toLowerCase() ? 2 : 1
                                        border.color: pianoRollView.rightHandColor.toString().toLowerCase() === modelData.toLowerCase() ? ui.theme.fontPrimaryColor : ui.theme.strokeColor
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked: {
                                                pianoRollView.rightHandColor = modelData
                                                rhColorPopup.close()
                                            }
                                        }
                                    }
                                }
                            }
                            FlatButton {
                                width: parent.width
                                height: 22
                                isNarrow: true
                                minWidth: 0
                                text: root.t("Default", "Por defecto")
                                transparent: true
                                onClicked: {
                                    pianoRollView.resetHandColors()
                                    rhColorPopup.close()
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                width: 1
                height: 20
                color: ui.theme.strokeColor
            }

            // Range toggle (Auto / 88 keys) + Key labels toggle + Zoom reset
            Row {
                spacing: 3

                FlatButton {
                    text: pianoRollView.full88Keys ? root.t("88 keys", "88 teclas") : root.t("Auto range", "Auto rango")
                    height: 26
                    isNarrow: true
                    minWidth: 0
                    margins: 8
                    accentButton: pianoRollView.full88Keys
                    onClicked: pianoRollView.full88Keys = !pianoRollView.full88Keys
                }

                FlatButton {
                    text: root.t("Keys", "Teclas")
                    height: 26
                    isNarrow: true
                    minWidth: 0
                    margins: 8
                    accentButton: pianoRollView.showKeyLabels
                    transparent: !pianoRollView.showKeyLabels
                    onClicked: pianoRollView.showKeyLabels = !pianoRollView.showKeyLabels
                }

                Item {
                    id: particleDropdown
                    height: 26
                    implicitWidth: particleBtnRow.implicitWidth + 16
                    width: implicitWidth

                    readonly property var model: [
                        { label: root.t("No effects", "Sin efectos"), value: 0 },
                        { label: root.t("Sparks", "Chispas"), value: 1 },
                        { label: root.t("Glow", "Brillo"), value: 2 },
                        { label: root.t("Smoke", "Humo"), value: 3 },
                        { label: root.t("Ripples", "Ondas"), value: 4 },
                        { label: root.t("Embers", "Brasas"), value: 5 },
                        { label: root.t("Burst", "Estallido"), value: 6 }
                    ]
                    readonly property int currentIndex: Math.max(0, Math.min(model.length - 1, pianoRollView.particleEffect))
                    readonly property bool isOpened: particlePopup.opened

                    Rectangle {
                        anchors.fill: parent
                        radius: 3
                        color: particleDropdown.isOpened || particleMouse.containsMouse ? ui.theme.buttonColor : "transparent"
                        opacity: particleDropdown.isOpened ? ui.theme.buttonOpacityHit : (particleMouse.containsMouse ? ui.theme.buttonOpacityHover : 1.0)
                        border.width: ui.theme.borderWidth
                        border.color: particleDropdown.isOpened || particleMouse.containsMouse ? ui.theme.strokeColor : "transparent"
                    }

                    Row {
                        id: particleBtnRow
                        anchors.centerIn: parent
                        spacing: 5

                        StyledTextLabel {
                            anchors.verticalCenter: parent.verticalCenter
                            text: particleDropdown.model[particleDropdown.currentIndex].label
                            font: ui.theme.bodyFont
                        }

                        StyledIconLabel {
                            anchors.verticalCenter: parent.verticalCenter
                            iconCode: IconCode.SMALL_ARROW_DOWN
                        }
                    }

                    MouseArea {
                        id: particleMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: {
                            if (particlePopup.opened) {
                                particlePopup.close()
                            } else {
                                particlePopup.open()
                            }
                        }
                    }

                    Popup {
                        id: particlePopup
                        x: 0
                        y: particleDropdown.height + 2
                        padding: 0
                        width: 136
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                        background: Rectangle {
                            color: ui.theme.popupBackgroundColor
                            border.width: 1
                            border.color: ui.theme.strokeColor
                            radius: 4
                        }

                        contentItem: Column {
                            width: particlePopup.width
                            function t(en, es) { return pianoRollView.isSpanish ? es : en }

    spacing: 0

                            Repeater {
                                model: particleDropdown.model
                                delegate: Item {
                                    id: pItem
                                    required property var modelData
                                    required property int index
                                    width: particlePopup.width
                                    height: 28

                                    readonly property bool isCurrent: pItem.index === particleDropdown.currentIndex

                                    Rectangle {
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        radius: 2
                                        color: pItemMouse.containsMouse || pItem.isCurrent ? ui.theme.accentColor : "transparent"
                                        opacity: pItemMouse.containsMouse ? ui.theme.accentOpacityHit : (pItem.isCurrent ? ui.theme.accentOpacityNormal : 1.0)
                                    }

                                    StyledTextLabel {
                                        anchors.verticalCenter: parent.verticalCenter
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.leftMargin: 12
                                        anchors.rightMargin: 12
                                        horizontalAlignment: Text.AlignLeft
                                        font: ui.theme.bodyFont
                                        text: pItem.modelData.label
                                    }

                                    MouseArea {
                                        id: pItemMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        onClicked: {
                                            pianoRollView.particleEffect = pItem.modelData.value
                                            particlePopup.close()
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                FlatButton {
                    visible: Math.abs(pianoRollView.horizontalZoom - 1.0) > 0.02
                    text: Math.round(pianoRollView.horizontalZoom * 100) + "%"
                    height: 26
                    isNarrow: true
                    minWidth: 0
                    margins: 8
                    transparent: true
                    onClicked: pianoRollView.resetZoom()
                }
            }

            // Instrument / staff-system selector (shown only on multi-instrument scores)
            Rectangle {
                visible: pianoRollView.hasMultipleParts
                width: 1
                height: 20
                color: ui.theme.strokeColor
            }

            Item {
                id: partDropdown
                visible: pianoRollView.hasMultipleParts
                height: 26
                width: partBtnRow.implicitWidth + 18

                readonly property var model: pianoRollView.availableParts
                readonly property int currentIndex: (model && model.length > 0)
                    ? Math.max(0, Math.min(model.length - 1, pianoRollView.selectedPartIndex))
                    : 0
                readonly property bool isOpened: partPopup.opened

                Rectangle {
                    anchors.fill: parent
                    radius: 3
                    color: partDropdown.isOpened || partMouse.containsMouse ? ui.theme.buttonColor : "transparent"
                    opacity: partDropdown.isOpened ? ui.theme.buttonOpacityHit : (partMouse.containsMouse ? ui.theme.buttonOpacityHover : 1.0)
                    border.width: ui.theme.borderWidth
                    border.color: partDropdown.isOpened || partMouse.containsMouse ? ui.theme.strokeColor : "transparent"
                }

                Row {
                    id: partBtnRow
                    anchors.centerIn: parent
                    spacing: 5

                    StyledTextLabel {
                        anchors.verticalCenter: parent.verticalCenter
                        text: (partDropdown.model && partDropdown.model.length > partDropdown.currentIndex)
                              ? partDropdown.model[partDropdown.currentIndex].label
                              : ""
                        font: ui.theme.bodyFont
                    }

                    StyledIconLabel {
                        anchors.verticalCenter: parent.verticalCenter
                        iconCode: IconCode.SMALL_ARROW_DOWN
                    }
                }

                MouseArea {
                    id: partMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        if (partPopup.opened) {
                            partPopup.close()
                        } else {
                            partPopup.open()
                        }
                    }
                }

                Popup {
                    id: partPopup
                    x: 0
                    y: partDropdown.height + 2
                    padding: 0
                    width: Math.max(150, partDropdown.width)
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

                    background: Rectangle {
                        color: ui.theme.popupBackgroundColor
                        border.width: 1
                        border.color: ui.theme.strokeColor
                        radius: 4
                    }

                    contentItem: Column {
                        width: partPopup.width
                        function t(en, es) { return pianoRollView.isSpanish ? es : en }

    spacing: 0

                        Repeater {
                            model: partDropdown.model
                            delegate: Item {
                                id: partItem
                                required property var modelData
                                required property int index
                                width: partPopup.width
                                height: 28

                                readonly property bool isCurrent: partItem.index === partDropdown.currentIndex

                                Rectangle {
                                    anchors.fill: parent
                                    anchors.margins: 1
                                    radius: 2
                                    color: partItemMouse.containsMouse || partItem.isCurrent ? ui.theme.accentColor : "transparent"
                                    opacity: partItemMouse.containsMouse ? ui.theme.accentOpacityHit : (partItem.isCurrent ? ui.theme.accentOpacityNormal : 1.0)
                                }

                                StyledTextLabel {
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    horizontalAlignment: Text.AlignLeft
                                    font: ui.theme.bodyFont
                                    text: partItem.modelData.label
                                }

                                MouseArea {
                                    id: partItemMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: {
                                        pianoRollView.selectedPartIndex = partItem.modelData.value
                                        partPopup.close()
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Lookahead / speed control kept together as one wrapping unit
            Row {
                spacing: 6
                height: 26

                StyledTextLabel {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.t("Lookahead: ", "Anticipación: ") + pianoRollView.lookaheadSeconds.toFixed(1) + " s"
                    font: ui.theme.bodyFont
                    opacity: 0.78
                }

                StyledSlider {
                    id: lookaheadSlider
                    anchors.verticalCenter: parent.verticalCenter
                    width: 100
                    from: 1.0
                    to: 5.0
                    stepSize: 0.2
                    value: pianoRollView.lookaheadSeconds
                    onMoved: pianoRollView.lookaheadSeconds = value
                }
            }
        }
    }

    PianoRollView {
        id: pianoRollView
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
    }
}
