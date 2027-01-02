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
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Muse.Ui
import Muse.UiComponents
import MuseScore.NotationScene

StyledDialogView {
    id: root

    signal closePopupsRequested()

    component NativeDropdown: Item {
        id: dd

        property var model: []
        property int currentIndex: 0
        signal activated(int index, var value)

        readonly property int safeIndex: (model && model.length > 0)
            ? Math.max(0, Math.min(model.length - 1, currentIndex))
            : -1
        readonly property string currentText: safeIndex >= 0
            ? (model[safeIndex].text !== undefined ? model[safeIndex].text : "")
            : ""

        implicitHeight: 30
        height: 30
        opacity: dd.enabled ? 1.0 : ui.theme.itemOpacityDisabled

        onEnabledChanged: {
            if (!enabled && ddPopup.opened) {
                ddPopup.close()
            }
        }

        Connections {
            target: root
            function onClosePopupsRequested() {
                if (ddPopup.opened) {
                    ddPopup.close()
                }
            }
        }

        Rectangle {
            anchors.fill: parent
            radius: 3
            color: ui.theme.buttonColor
            opacity: ddPopup.opened ? ui.theme.buttonOpacityHit
                   : (ddMouse.containsMouse ? ui.theme.buttonOpacityHover : ui.theme.buttonOpacityNormal)
            border.width: Math.max(ui.theme.borderWidth, 1)
            border.color: ddPopup.opened ? ui.theme.accentColor : ui.theme.strokeColor
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 8
            spacing: 6

            StyledTextLabel {
                Layout.fillWidth: true
                text: dd.currentText
                font: ui.theme.bodyFont
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
            }

            StyledIconLabel {
                iconCode: IconCode.SMALL_ARROW_DOWN
            }
        }

        MouseArea {
            id: ddMouse
            anchors.fill: parent
            hoverEnabled: dd.enabled
            enabled: dd.enabled
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                if (ddPopup.opened) {
                    ddPopup.close()
                } else {
                    ddPopup.open()
                }
            }
        }

        Popup {
            id: ddPopup
            x: 0
            y: dd.height + 2
            readonly property real popupContentH: (dd.model ? dd.model.length : 0) * 28 + 4
            height: popupContentH
            padding: 2
            width: dd.width
            clip: true
            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

            onAboutToShow: {
                var container = root.contentItem
                if (!container) {
                    ddPopup.height = ddPopup.popupContentH
                    ddPopup.y = dd.height + 2
                    return
                }
                var topPos = dd.mapToItem(container, 0, 0)
                var spaceBelow = container.height - (topPos.y + dd.height) - 8
                var spaceAbove = topPos.y - 8
                var needed = ddPopup.popupContentH
                if (spaceBelow < needed && spaceAbove > spaceBelow) {
                    var hAbove = Math.min(needed, Math.max(84, spaceAbove))
                    ddPopup.height = hAbove
                    ddPopup.y = -(hAbove + 2)
                } else {
                    var hBelow = Math.min(needed, Math.max(84, spaceBelow))
                    ddPopup.height = hBelow
                    ddPopup.y = dd.height + 2
                }
                ddFlick.contentY = 0
            }

            background: Rectangle {
                color: ui.theme.popupBackgroundColor
                border.width: 1
                border.color: ui.theme.strokeColor
                radius: 4
            }

            contentItem: Flickable {
                id: ddFlick
                clip: true
                contentWidth: width
                contentHeight: ddListColumn.implicitHeight
                boundsBehavior: Flickable.StopAtBounds

                Column {
                    id: ddListColumn
                    width: ddFlick.width
                    spacing: 0

                    Repeater {
                        model: dd.model
                        delegate: Item {
                            id: ddItem
                            required property var modelData
                            required property int index
                            width: ddListColumn.width
                            height: 28

                            readonly property bool isCurrent: ddItem.index === dd.safeIndex

                            Rectangle {
                                anchors.fill: parent
                                anchors.margins: 1
                                radius: 2
                                color: ddItemMouse.containsMouse || ddItem.isCurrent ? ui.theme.accentColor : "transparent"
                                opacity: ddItemMouse.containsMouse ? ui.theme.accentOpacityHit
                                       : (ddItem.isCurrent ? ui.theme.accentOpacityNormal : 1.0)
                            }

                            StyledTextLabel {
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.leftMargin: 10
                                anchors.rightMargin: 10
                                horizontalAlignment: Text.AlignLeft
                                elide: Text.ElideRight
                                font: ui.theme.bodyFont
                                text: ddItem.modelData.text
                            }

                            MouseArea {
                                id: ddItemMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    ddPopup.close()
                                    dd.activated(ddItem.index, ddItem.modelData.value)
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    function t(en, es) {
        return exportModel.isSpanish ? es : en
    }

    title: root.t("Export video (Score + Piano Roll)", "Exportar vídeo (Partitura + Piano Roll)")

    contentWidth: 780
    contentHeight: 900
    margins: 14

    modal: true
    resizable: true
    closeOnEscape: !exportModel.isExporting

    property bool exportSucceeded: false
    property string finishedMessage: ""

    VideoExportDialogModel {
        id: exportModel

        onExportFinished: function(success, message) {
            root.exportSucceeded = success
            root.finishedMessage = message
        }
    }

    Component.onCompleted: {
        exportModel.load()
        Qt.callLater(function() {
            flickable.contentY = 0
        })
    }

    onOpened: {
        flickable.contentY = 0
    }

    readonly property bool hasScore: exportModel.layoutMode !== 2
    readonly property bool hasPianoRoll: exportModel.layoutMode !== 1
    readonly property bool isVerticalVideo: exportModel.outputHeight > exportModel.outputWidth
    readonly property bool hasCompatibleEncoder: {
        if (!exportModel.ffmpegFound) {
            return false
        }
        if (exportModel.codecIndex === 1 && !exportModel.hasHevcEncoder) {
            return false
        }
        if (exportModel.codecIndex === 2 && !exportModel.hasAv1Encoder) {
            return false
        }
        var lbl = exportModel.activeEncoderLabel || ""
        return lbl.indexOf("(GPU)") !== -1 || lbl.indexOf("(CPU)") !== -1
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        // Header
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.preferredHeight: implicitHeight
            z: 1
            spacing: 2

            StyledTextLabel {
                Layout.fillWidth: true
                text: root.t("Export video (Score + Piano Roll)", "Exportar vídeo (Partitura + Piano Roll)")
                font: ui.theme.largeBodyBoldFont
                horizontalAlignment: Text.AlignLeft
            }

            StyledTextLabel {
                Layout.fillWidth: true
                text: root.t("Render synchronized score, Piano Roll and audio into a %1 file.", "Renderiza la partitura sincronizada con el Piano Roll y audio en un archivo %1.")
                      .arg(exportModel.containerIndex === 1 ? "MKV" : "MP4")
                font: ui.theme.bodyFont
                opacity: 0.75
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.WordWrap
            }
        }

        // FFmpeg missing warning banner
        Rectangle {
            Layout.fillWidth: true
            visible: !exportModel.ffmpegFound
            implicitHeight: ffmpegBannerRow.implicitHeight + 16
            radius: 4
            color: "#33E6A100"
            border.width: 1
            border.color: "#E6A100"

            RowLayout {
                id: ffmpegBannerRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10

                StyledIconLabel {
                    iconCode: IconCode.WARNING
                    color: "#E6A100"
                }

                StyledTextLabel {
                    Layout.fillWidth: true
                    text: root.t("FFmpeg was not found on your system. Select the ffmpeg executable to export video.", "No se ha encontrado FFmpeg en el sistema. Selecciona el ejecutable ffmpeg para poder exportar vídeo.")
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.WordWrap
                }

                FlatButton {
                    text: root.t("Locate ffmpeg...", "Buscar ffmpeg...")
                    minWidth: 0
                    enabled: !exportModel.isExporting
                    onClicked: exportModel.browseFfmpegPath()
                }
            }
        }

        // Scrollable configuration cards
        StyledFlickable {
            id: flickable
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.preferredHeight: 100
            clip: true
            z: 0

            flickableDirection: Flickable.VerticalFlick
            contentWidth: width
            contentHeight: cardsColumn.implicitHeight + 4
            onContentYChanged: root.closePopupsRequested()

            ColumnLayout {
                id: cardsColumn
                x: 0
                y: 0
                width: flickable.width - 14
                height: implicitHeight
                spacing: 8

                enabled: !exportModel.isExporting
                opacity: exportModel.isExporting ? 0.55 : 1.0

                // Card 1: Destino y formato de vídeo
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: outputCardCol.implicitHeight + 20
                    Layout.preferredHeight: implicitHeight
                    radius: 6
                    color: ui.theme.backgroundSecondaryColor
                    border.width: 1
                    border.color: ui.theme.strokeColor

                    ColumnLayout {
                        id: outputCardCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        StyledTextLabel {
                            text: root.t("Video and encoding", "Vídeo y codificación")
                            font: ui.theme.bodyBoldFont
                            horizontalAlignment: Text.AlignLeft
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            TextInputField {
                                Layout.fillWidth: true
                                currentText: exportModel.outputPath
                                hint: exportModel.containerIndex === 1
                                      ? root.t("Output file path (.mkv)", "Ruta del archivo de salida (.mkv)")
                                      : root.t("Output file path (.mp4)", "Ruta del archivo de salida (.mp4)")
                                onTextEdited: function(newTextValue) {
                                    exportModel.outputPath = newTextValue
                                }
                            }

                            FlatButton {
                                text: root.t("Browse...", "Examinar...")
                                minWidth: 104
                                onClicked: exportModel.browseOutputPath()
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 2
                                spacing: 4

                                StyledTextLabel {
                                    text: root.t("Aspect ratio", "Relación de aspecto")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: [
                                        { text: root.t("16:9 (YouTube / Monitor)", "16:9 (YouTube / Monitor)"), value: 0 },
                                        { text: root.t("9:16 (Shorts / Reels)", "9:16 (Shorts / Reels)"), value: 1 },
                                        { text: root.t("4:5 (Instagram)", "4:5 (Instagram)"), value: 2 },
                                        { text: root.t("1:1 (Square)", "1:1 (Cuadrado)"), value: 3 },
                                        { text: root.t("4:3 (Classic)", "4:3 (Clásico)"), value: 4 },
                                        { text: root.t("21:9 (Ultrawide)", "21:9 (Ultrapanorámico)"), value: 5 }
                                    ]
                                    currentIndex: exportModel.aspectRatioIndex
                                    onActivated: function(index, value) {
                                        exportModel.aspectRatioIndex = index
                                    }
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 2
                                spacing: 4

                                StyledTextLabel {
                                    text: root.t("Resolution", "Resolución")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: exportModel.resolutionOptions
                                    currentIndex: exportModel.resolutionIndex
                                    onActivated: function(index, value) {
                                        exportModel.resolutionIndex = index
                                    }
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                spacing: 4

                                StyledTextLabel {
                                    text: qsTrc("notation", "FPS")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: [
                                        { text: "30 fps", value: 0 },
                                        { text: "60 fps", value: 1 },
                                        { text: "120 fps", value: 2 }
                                    ]
                                    currentIndex: exportModel.fpsIndex
                                    onActivated: function(index, value) {
                                        exportModel.fpsIndex = index
                                    }
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                spacing: 4

                                StyledTextLabel {
                                    text: root.t("Quality", "Calidad")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: [
                                        { text: root.t("Medium", "Media"), value: 0 },
                                        { text: root.t("High", "Alta"), value: 1 },
                                        { text: root.t("Maximum", "Máxima"), value: 2 }
                                    ]
                                    currentIndex: exportModel.qualityIndex
                                    onActivated: function(index, value) {
                                        exportModel.qualityIndex = index
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                spacing: 4

                                StyledTextLabel {
                                    text: root.t("Container", "Contenedor")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: [
                                        { text: "MP4", value: 0 },
                                        { text: "MKV", value: 1 }
                                    ]
                                    currentIndex: exportModel.containerIndex
                                    onActivated: function(index, value) {
                                        exportModel.containerIndex = index
                                    }
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                spacing: 4

                                StyledTextLabel {
                                    text: root.t("Codec", "Códec")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: [
                                        { text: "H.264", value: 0 },
                                        { text: "H.265 (HEVC)", value: 1 },
                                        { text: "AV1", value: 2 }
                                    ]
                                    currentIndex: exportModel.codecIndex
                                    onActivated: function(index, value) {
                                        exportModel.codecIndex = index
                                    }
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                spacing: 4

                                StyledTextLabel {
                                    text: root.t("Encoder", "Codificador")
                                    horizontalAlignment: Text.AlignLeft
                                }

                                NativeDropdown {
                                    Layout.fillWidth: true
                                    model: [
                                        { text: root.t("Auto (GPU / CPU)", "Auto (GPU / CPU)"), value: 0 },
                                        { text: root.t("GPU only", "Solo GPU"), value: 1 },
                                        { text: root.t("CPU only", "Solo CPU"), value: 2 }
                                    ]
                                    currentIndex: exportModel.encoderMode
                                    onActivated: function(index, value) {
                                        exportModel.encoderMode = index
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            StyledTextLabel {
                                Layout.fillWidth: true
                                text: {
                                    var parts = []
                                    if (exportModel.activeEncoderLabel && exportModel.activeEncoderLabel.length > 0) {
                                        parts.push(exportModel.activeEncoderLabel)
                                    }
                                    if (exportModel.estimatedSizeText && exportModel.estimatedSizeText.length > 0) {
                                        parts.push(exportModel.estimatedSizeText)
                                    }
                                    return parts.join(" · ")
                                }
                                opacity: 0.78
                                horizontalAlignment: Text.AlignLeft
                                elide: Text.ElideRight
                            }

                            FlatButton {
                                visible: exportModel.ffmpegFound
                                text: qsTrc("notation", "FFmpeg...")
                                minWidth: 84
                                toolTipTitle: exportModel.ffmpegPath
                                onClicked: exportModel.browseFfmpegPath()
                            }
                        }
                    }
                }

                // Card 2: Distribución y vista previa en vivo
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: layoutCardCol.implicitHeight + 20
                    Layout.preferredHeight: implicitHeight
                    radius: 6
                    color: ui.theme.backgroundSecondaryColor
                    border.width: 1
                    border.color: ui.theme.strokeColor

                    ColumnLayout {
                        id: layoutCardCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        StyledTextLabel {
                            text: root.t("Layout and preview", "Distribución y vista previa")
                            font: ui.theme.bodyBoldFont
                            horizontalAlignment: Text.AlignLeft
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 16

                            // Controls column
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 10

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    StyledTextLabel {
                                        text: root.t("View mode", "Modo de vista")
                                        horizontalAlignment: Text.AlignLeft
                                    }

                                    NativeDropdown {
                                        Layout.fillWidth: true
                                        model: [
                                            { text: root.t("Score + Piano Roll", "Partitura + Piano Roll"), value: 0 },
                                            { text: root.t("Score only", "Solo partitura"), value: 1 },
                                            { text: root.t("Piano Roll only", "Solo Piano Roll"), value: 2 }
                                        ]
                                        currentIndex: exportModel.layoutMode
                                        onActivated: function(index, value) {
                                            exportModel.layoutMode = index
                                        }
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    enabled: exportModel.layoutMode === 0
                                    opacity: enabled ? 1.0 : 0.45

                                    RowLayout {
                                        Layout.fillWidth: true

                                        StyledTextLabel {
                                            Layout.fillWidth: true
                                            text: root.t("Score / Piano Roll split", "Proporción Partitura / Piano Roll")
                                            horizontalAlignment: Text.AlignLeft
                                        }

                                        StyledTextLabel {
                                            text: exportModel.scoreSplitPercent + "% / " + (100 - exportModel.scoreSplitPercent) + "%"
                                            font: ui.theme.bodyBoldFont
                                        }
                                    }

                                    StyledSlider {
                                        Layout.fillWidth: true
                                        from: 25
                                        to: 75
                                        stepSize: 1
                                        value: exportModel.scoreSplitPercent
                                        onMoved: exportModel.scoreSplitPercent = Math.round(value)
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    enabled: root.hasScore
                                    opacity: enabled ? 1.0 : 0.45

                                    StyledTextLabel {
                                        text: root.t("Score scrolling", "Desplazamiento de partitura")
                                        horizontalAlignment: Text.AlignLeft
                                    }

                                    NativeDropdown {
                                        Layout.fillWidth: true
                                        model: [
                                            { text: root.t("Smooth continuous", "Continuo fluido"), value: 0 },
                                            { text: root.t("By pages", "Por páginas"), value: 1 },
                                            { text: root.t("By blocks (clean jump)", "Por bloques (salto limpio)"), value: 2 }
                                        ]
                                        currentIndex: exportModel.scoreScrollMode
                                        onActivated: function(index, value) {
                                            exportModel.scoreScrollMode = index
                                        }
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    visible: exportModel.hasMultipleParts
                                    spacing: 6

                                    StyledTextLabel {
                                        text: root.t("Instrument (Score + Piano Roll)", "Instrumento (Partitura + Piano Roll)")
                                        horizontalAlignment: Text.AlignLeft
                                    }

                                    NativeDropdown {
                                        Layout.fillWidth: true
                                        model: exportModel.availableParts
                                        currentIndex: exportModel.selectedPartIndex + 1
                                        onActivated: function(index, value) {
                                            exportModel.selectedPartIndex = value
                                        }
                                    }

                                    CheckBox {
                                        Layout.fillWidth: true
                                        visible: exportModel.selectedPartIndex >= 0
                                        checked: exportModel.soloSelectedPartAudio
                                        enabled: exportModel.selectedPartIndex >= 0
                                        text: root.t("Selected instrument audio only", "Solo audio del instrumento")
                                        onClicked: exportModel.soloSelectedPartAudio = !exportModel.soloSelectedPartAudio
                                    }
                                }
                            }

                            // Live Mini-Preview Diagram
                            ColumnLayout {
                                Layout.alignment: Qt.AlignVCenter | Qt.AlignHCenter
                                Layout.preferredWidth: 196
                                spacing: 6

                                Item {
                                    Layout.alignment: Qt.AlignHCenter
                                    width: 192
                                    height: 120

                                    Rectangle {
                                        id: previewFrame
                                        anchors.centerIn: parent
                                        readonly property real boxW: 192
                                        readonly property real boxH: 118
                                        readonly property real aspect: exportModel.outputHeight > 0
                                            ? (exportModel.outputWidth / exportModel.outputHeight)
                                            : (16.0 / 9.0)
                                        width: Math.max(44, Math.round(aspect >= (boxW / boxH) ? boxW : (boxH * aspect)))
                                        height: Math.max(44, Math.round(aspect >= (boxW / boxH) ? (boxW / aspect) : boxH))
                                        radius: 4
                                        clip: true
                                        color: "#11131A"
                                        border.width: 1.5
                                        border.color: ui.theme.accentColor

                                        readonly property real scoreRatio: {
                                            if (exportModel.layoutMode === 1) {
                                                return 1.0
                                            }
                                            if (exportModel.layoutMode === 2) {
                                                return 0.0
                                            }
                                            return exportModel.scoreSplitPercent / 100.0
                                        }

                                        // Score Region
                                        Rectangle {
                                            id: previewScoreArea
                                            anchors.top: parent.top
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            height: Math.round(parent.height * previewFrame.scoreRatio)
                                            visible: height > 0
                                            color: exportModel.scoreDarkTheme ? "#1D2029" : "#F8F9FB"

                                            // Stylized 5-line staff
                                            Column {
                                                anchors.centerIn: parent
                                                width: parent.width - 14
                                                spacing: Math.max(2, Math.min(4, previewScoreArea.height / 14))
                                                visible: previewScoreArea.height >= 20

                                                Repeater {
                                                    model: 5
                                                    Rectangle {
                                                        required property int index
                                                        width: parent.width
                                                        height: 1
                                                        color: exportModel.scoreDarkTheme ? "#556070" : "#B0B7C3"
                                                    }
                                                }
                                            }

                                            // Playhead indicator
                                            Rectangle {
                                                x: Math.round(parent.width * 0.34)
                                                anchors.top: parent.top
                                                anchors.bottom: parent.bottom
                                                anchors.margins: 4
                                                width: 2
                                                radius: 1
                                                color: exportModel.highlightScoreNotes ? ui.theme.accentColor : "#8899AA"
                                            }

                                            StyledTextLabel {
                                                anchors.top: parent.top
                                                anchors.left: parent.left
                                                anchors.margins: 3
                                                text: root.t("Score", "Partitura")
                                                font.pixelSize: 9
                                                font.bold: true
                                                color: exportModel.scoreDarkTheme ? "#D8DEE9" : "#2E3440"
                                                visible: previewScoreArea.height >= 16
                                            }
                                        }

                                        // Split divider
                                        Rectangle {
                                            visible: exportModel.layoutMode === 0
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            y: previewScoreArea.height
                                            height: 1
                                            color: ui.theme.accentColor
                                        }

                                        // Piano Roll Region
                                        Rectangle {
                                            id: previewRollArea
                                            anchors.top: previewScoreArea.bottom
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            anchors.bottom: parent.bottom
                                            visible: height > 0
                                            color: exportModel.rollLightTheme ? "#ECEFF4" : "#0F1219"

                                            // Falling notes preview
                                            Item {
                                                anchors.fill: parent
                                                anchors.bottomMargin: Math.min(18, parent.height * 0.28)
                                                visible: height > 10

                                                // Left hand notes (teal)
                                                Rectangle {
                                                    visible: exportModel.showLeftHand
                                                    x: parent.width * 0.18
                                                    y: parent.height * 0.22
                                                    width: Math.max(4, parent.width * 0.08)
                                                    height: Math.max(6, parent.height * 0.42)
                                                    radius: 2
                                                    color: exportModel.rollLightTheme ? "#228B7E" : "#38B295"
                                                }
                                                Rectangle {
                                                    visible: exportModel.showLeftHand
                                                    x: parent.width * 0.30
                                                    y: parent.height * 0.48
                                                    width: Math.max(4, parent.width * 0.08)
                                                    height: Math.max(6, parent.height * 0.38)
                                                    radius: 2
                                                    color: exportModel.rollLightTheme ? "#228B7E" : "#38B295"
                                                }

                                                // Right hand notes (app accent color)
                                                Rectangle {
                                                    visible: exportModel.showRightHand
                                                    x: parent.width * 0.56
                                                    y: parent.height * 0.15
                                                    width: Math.max(4, parent.width * 0.08)
                                                    height: Math.max(6, parent.height * 0.48)
                                                    radius: 2
                                                    color: ui.theme.accentColor
                                                }
                                                Rectangle {
                                                    visible: exportModel.showRightHand
                                                    x: parent.width * 0.70
                                                    y: parent.height * 0.40
                                                    width: Math.max(4, parent.width * 0.08)
                                                    height: Math.max(6, parent.height * 0.44)
                                                    radius: 2
                                                    color: ui.theme.accentColor
                                                }
                                            }

                                            // Mini piano keyboard strip at bottom
                                            Rectangle {
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.bottom: parent.bottom
                                                height: Math.min(16, Math.max(6, parent.height * 0.24))
                                                color: "#FFFFFF"
                                                border.width: 1
                                                border.color: "#9AA4B2"

                                                Row {
                                                    anchors.fill: parent
                                                    anchors.margins: 1
                                                    spacing: 2

                                                    Repeater {
                                                        model: root.isVerticalVideo ? 6 : 12
                                                        Rectangle {
                                                            required property int index
                                                            width: Math.max(2, (parent.width - (root.isVerticalVideo ? 10 : 22)) / (root.isVerticalVideo ? 6 : 12))
                                                            height: parent.height * 0.62
                                                            color: (index % 7 === 2 || index % 7 === 6) ? "transparent" : "#1E222B"
                                                        }
                                                    }
                                                }
                                            }

                                            StyledTextLabel {
                                                anchors.top: parent.top
                                                anchors.left: parent.left
                                                anchors.margins: 3
                                                text: qsTrc("notation", "Piano Roll")
                                                font.pixelSize: 9
                                                font.bold: true
                                                color: exportModel.rollLightTheme ? "#2E3440" : "#D8DEE9"
                                                visible: previewRollArea.height >= 16
                                            }
                                        }
                                    }
                                }

                                StyledTextLabel {
                                    Layout.alignment: Qt.AlignHCenter
                                    font.pixelSize: 11
                                    opacity: 0.75
                                    text: exportModel.aspectRatioLabel + " · " + exportModel.outputWidth + "×" + exportModel.outputHeight + " · " + (
                                              exportModel.layoutMode === 0
                                              ? (exportModel.scoreSplitPercent + "% / " + (100 - exportModel.scoreSplitPercent) + "%")
                                              : (exportModel.layoutMode === 1 ? root.t("Score only", "Solo partitura") : root.t("Piano Roll only", "Solo Piano Roll"))
                                          )
                                }
                            }
                        }
                    }
                }

                // Card 3: Apariencia y opciones de Piano Roll
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: appearanceCardCol.implicitHeight + 20
                    Layout.preferredHeight: implicitHeight
                    radius: 6
                    color: ui.theme.backgroundSecondaryColor
                    border.width: 1
                    border.color: ui.theme.strokeColor

                    ColumnLayout {
                        id: appearanceCardCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        StyledTextLabel {
                            text: root.t("Appearance, notes and effects", "Apariencia, notas y efectos")
                            font: ui.theme.bodyBoldFont
                            horizontalAlignment: Text.AlignLeft
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 16

                            // Left column: Themes & checkboxes
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                Layout.alignment: Qt.AlignTop
                                spacing: 8

                                CheckBox {
                                    Layout.fillWidth: true
                                    enabled: root.hasScore
                                    checked: exportModel.scoreDarkTheme
                                    text: root.t("Dark score theme", "Tema oscuro en partitura")
                                    onClicked: exportModel.scoreDarkTheme = !exportModel.scoreDarkTheme
                                }

                                CheckBox {
                                    Layout.fillWidth: true
                                    enabled: root.hasScore
                                    checked: exportModel.highlightScoreNotes
                                    text: root.t("Highlight active notes on score", "Resaltar notas activas en partitura")
                                    onClicked: exportModel.highlightScoreNotes = !exportModel.highlightScoreNotes
                                }

                                CheckBox {
                                    Layout.fillWidth: true
                                    enabled: root.hasPianoRoll
                                    checked: exportModel.rollLightTheme
                                    text: root.t("Light Piano Roll theme", "Tema claro en Piano Roll")
                                    onClicked: exportModel.rollLightTheme = !exportModel.rollLightTheme
                                }

                                CheckBox {
                                    Layout.fillWidth: true
                                    enabled: root.hasPianoRoll
                                    checked: exportModel.full88Keys
                                    text: root.t("Full 88-key keyboard", "Teclado completo de 88 teclas")
                                    onClicked: exportModel.full88Keys = !exportModel.full88Keys
                                }

                                CheckBox {
                                    Layout.fillWidth: true
                                    enabled: root.hasPianoRoll
                                    checked: exportModel.showKeyLabels
                                    text: root.t("Show key labels", "Mostrar nombres en las teclas")
                                    onClicked: exportModel.showKeyLabels = !exportModel.showKeyLabels
                                }
                            }

                            // Right column: Labels, particles, hands
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                Layout.alignment: Qt.AlignTop
                                spacing: 10
                                enabled: root.hasPianoRoll
                                opacity: enabled ? 1.0 : 0.45

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    StyledTextLabel {
                                        text: root.t("Note labels", "Etiquetas de notas")
                                        horizontalAlignment: Text.AlignLeft
                                    }

                                    NativeDropdown {
                                        Layout.fillWidth: true
                                        model: [
                                            { text: qsTrc("notation", "Auto"), value: 0 },
                                            { text: root.t("Solfège (Do, Re, Mi)", "Solfeo (Do, Re, Mi)"), value: 1 },
                                            { text: root.t("English (C, D, E)", "Inglés (C, D, E)"), value: 2 },
                                            { text: root.t("Hide", "Ocultar"), value: 3 }
                                        ]
                                        currentIndex: exportModel.labelMode
                                        onActivated: function(index, value) {
                                            exportModel.labelMode = index
                                        }
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    StyledTextLabel {
                                        text: root.t("Particle effect", "Efecto de partículas")
                                        horizontalAlignment: Text.AlignLeft
                                    }

                                    NativeDropdown {
                                        Layout.fillWidth: true
                                        model: [
                                            { text: root.t("No effects", "Sin efectos"), value: 0 },
                                            { text: root.t("Sparks", "Chispas"), value: 1 },
                                            { text: root.t("Glow", "Brillo"), value: 2 },
                                            { text: root.t("Smoke", "Humo"), value: 3 },
                                            { text: root.t("Ripples", "Ondas"), value: 4 },
                                            { text: root.t("Embers", "Brasas"), value: 5 },
                                            { text: root.t("Burst", "Estallido"), value: 6 }
                                        ]
                                        currentIndex: exportModel.particleEffect
                                        onActivated: function(index, value) {
                                            exportModel.particleEffect = index
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 12

                                    CheckBox {
                                        checked: exportModel.showRightHand
                                        text: root.t("Right hand", "Mano derecha")
                                        onClicked: exportModel.showRightHand = !exportModel.showRightHand
                                    }

                                    CheckBox {
                                        checked: exportModel.showLeftHand
                                        text: root.t("Left hand", "Mano izquierda")
                                        onClicked: exportModel.showLeftHand = !exportModel.showLeftHand
                                    }
                                }
                            }
                        }
                    }
                }

                // Card 4: Tiempos
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: timingCardCol.implicitHeight + 20
                    Layout.preferredHeight: implicitHeight
                    radius: 6
                    color: ui.theme.backgroundSecondaryColor
                    border.width: 1
                    border.color: ui.theme.strokeColor

                    ColumnLayout {
                        id: timingCardCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        StyledTextLabel {
                            text: root.t("Timing and note fall", "Tiempos y caída de notas")
                            font: ui.theme.bodyBoldFont
                            horizontalAlignment: Text.AlignLeft
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 14

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 4
                                enabled: root.hasPianoRoll
                                opacity: enabled ? 1.0 : 0.45

                                RowLayout {
                                    Layout.fillWidth: true
                                    StyledTextLabel {
                                        Layout.fillWidth: true
                                        text: root.t("Lookahead", "Anticipación")
                                        horizontalAlignment: Text.AlignLeft
                                    }
                                    StyledTextLabel {
                                        text: exportModel.lookaheadSeconds.toFixed(1) + " s"
                                        font: ui.theme.bodyBoldFont
                                    }
                                }

                                StyledSlider {
                                    Layout.fillWidth: true
                                    from: 1.0
                                    to: 5.0
                                    stepSize: 0.1
                                    value: exportModel.lookaheadSeconds
                                    onMoved: exportModel.lookaheadSeconds = Math.round(value * 10) / 10
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 4

                                RowLayout {
                                    Layout.fillWidth: true
                                    StyledTextLabel {
                                        Layout.fillWidth: true
                                        text: root.t("Lead-in", "Margen inicial")
                                        horizontalAlignment: Text.AlignLeft
                                    }
                                    StyledTextLabel {
                                        text: exportModel.leadInSeconds.toFixed(1) + " s"
                                        font: ui.theme.bodyBoldFont
                                    }
                                }

                                StyledSlider {
                                    Layout.fillWidth: true
                                    from: 0.0
                                    to: 5.0
                                    stepSize: 0.5
                                    value: exportModel.leadInSeconds
                                    onMoved: exportModel.leadInSeconds = Math.round(value * 10) / 10
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 4

                                RowLayout {
                                    Layout.fillWidth: true
                                    StyledTextLabel {
                                        Layout.fillWidth: true
                                        text: root.t("Tail-out", "Margen final")
                                        horizontalAlignment: Text.AlignLeft
                                    }
                                    StyledTextLabel {
                                        text: exportModel.tailOutSeconds.toFixed(1) + " s"
                                        font: ui.theme.bodyBoldFont
                                    }
                                }

                                StyledSlider {
                                    Layout.fillWidth: true
                                    from: 0.0
                                    to: 5.0
                                    stepSize: 0.5
                                    value: exportModel.tailOutSeconds
                                    onMoved: exportModel.tailOutSeconds = Math.round(value * 10) / 10
                                }
                            }
                        }
                    }
                }
            }
        }

        // Progress bar while exporting
        ColumnLayout {
            Layout.fillWidth: true
            visible: exportModel.isExporting
            spacing: 6

            ProgressBar {
                Layout.fillWidth: true
                height: 22
                from: 0.0
                to: 1.0
                value: exportModel.progress
                progressStatus: Math.round(exportModel.progress * 100) + "%"
            }

            StyledTextLabel {
                Layout.fillWidth: true
                text: exportModel.statusText
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
            }
        }

        // Error banner
        Rectangle {
            Layout.fillWidth: true
            visible: !exportModel.isExporting && exportModel.errorText.length > 0
            implicitHeight: errorLabel.implicitHeight + 14
            radius: 4
            color: "#29E53935"
            border.width: 1
            border.color: "#E53935"

            StyledTextLabel {
                id: errorLabel
                anchors.fill: parent
                anchors.margins: 7
                text: exportModel.errorText
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.WordWrap
            }
        }

        // Success banner (compact single line)
        Rectangle {
            Layout.fillWidth: true
            visible: !exportModel.isExporting && root.exportSucceeded && exportModel.errorText.length === 0
            implicitHeight: successLabel.implicitHeight + 8
            radius: 4
            color: "#1F38B295"
            border.width: 1
            border.color: "#38B295"

            StyledTextLabel {
                id: successLabel
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                anchors.topMargin: 4
                anchors.bottomMargin: 4
                font.pixelSize: 11
                text: root.finishedMessage.length > 0
                      ? root.finishedMessage
                      : (exportModel.statusText.length > 0 ? exportModel.statusText : root.t("Video exported successfully.", "Vídeo exportado correctamente."))
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideMiddle
                maximumLineCount: 1
            }
        }

        SeparatorLine {
            Layout.fillWidth: true
        }

        // Footer action buttons
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.preferredHeight: implicitHeight
            z: 1
            spacing: 10

            FlatButton {
                visible: root.exportSucceeded && !exportModel.isExporting
                text: root.t("Open folder", "Abrir carpeta")
                minWidth: 120
                onClicked: exportModel.openOutputFolder()
            }

            Item {
                Layout.fillWidth: true
            }

            FlatButton {
                visible: exportModel.isExporting
                text: root.t("Cancel", "Cancelar")
                minWidth: 112
                onClicked: exportModel.cancelExport()
            }

            FlatButton {
                visible: !exportModel.isExporting
                text: root.t("Close", "Cerrar")
                minWidth: 104
                onClicked: root.reject()
            }

            FlatButton {
                visible: !exportModel.isExporting
                text: root.t("Export video", "Exportar vídeo")
                accentButton: true
                minWidth: 136
                enabled: root.hasCompatibleEncoder && exportModel.outputPath.trim().length > 0
                onClicked: {
                    root.exportSucceeded = false
                    root.finishedMessage = ""
                    exportModel.startExport()
                }
            }
        }
    }
}
