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
#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <qqmlintegration.h>

#include "actions/iactionsdispatcher.h"
#include "context/iglobalcontext.h"
#include "engraving/rendering/iscorerenderer.h"
#include "modularity/ioc.h"
#include "notation/inotationconfiguration.h"
#include "playback/iplaybackcontroller.h"
#include "project/inotationwritersregister.h"
#include "ui/iuiconfiguration.h"

namespace mu::notation {

class VideoExporter;

class VideoExportDialogModel : public QObject, public muse::Contextable
{
    Q_OBJECT
    QML_ELEMENT;

    Q_PROPERTY(QString outputPath READ outputPath WRITE setOutputPath NOTIFY outputPathChanged)
    Q_PROPERTY(int containerIndex READ containerIndex WRITE setContainerIndex NOTIFY containerIndexChanged)
    Q_PROPERTY(int codecIndex READ codecIndex WRITE setCodecIndex NOTIFY codecIndexChanged)
    Q_PROPERTY(int encoderMode READ encoderMode WRITE setEncoderMode NOTIFY encoderModeChanged)
    Q_PROPERTY(int aspectRatioIndex READ aspectRatioIndex WRITE setAspectRatioIndex NOTIFY aspectRatioIndexChanged)
    Q_PROPERTY(int resolutionIndex READ resolutionIndex WRITE setResolutionIndex NOTIFY resolutionIndexChanged)
    Q_PROPERTY(int outputWidth READ outputWidth NOTIFY outputDimensionsChanged)
    Q_PROPERTY(int outputHeight READ outputHeight NOTIFY outputDimensionsChanged)
    Q_PROPERTY(QString aspectRatioLabel READ aspectRatioLabel NOTIFY aspectRatioIndexChanged)
    Q_PROPERTY(QVariantList resolutionOptions READ resolutionOptions NOTIFY aspectRatioIndexChanged)
    Q_PROPERTY(int fpsIndex READ fpsIndex WRITE setFpsIndex NOTIFY fpsIndexChanged)
    Q_PROPERTY(int qualityIndex READ qualityIndex WRITE setQualityIndex NOTIFY qualityIndexChanged)
    Q_PROPERTY(int layoutMode READ layoutMode WRITE setLayoutMode NOTIFY layoutModeChanged)
    Q_PROPERTY(int scoreSplitPercent READ scoreSplitPercent WRITE setScoreSplitPercent NOTIFY scoreSplitPercentChanged)
    Q_PROPERTY(int scoreScrollMode READ scoreScrollMode WRITE setScoreScrollMode NOTIFY scoreScrollModeChanged)
    Q_PROPERTY(QVariantList availableParts READ availableParts NOTIFY availablePartsChanged)
    Q_PROPERTY(bool hasMultipleParts READ hasMultipleParts NOTIFY availablePartsChanged)
    Q_PROPERTY(int selectedPartIndex READ selectedPartIndex WRITE setSelectedPartIndex NOTIFY selectedPartIndexChanged)
    Q_PROPERTY(bool soloSelectedPartAudio READ soloSelectedPartAudio WRITE setSoloSelectedPartAudio NOTIFY soloSelectedPartAudioChanged)
    Q_PROPERTY(bool scoreDarkTheme READ scoreDarkTheme WRITE setScoreDarkTheme NOTIFY scoreDarkThemeChanged)
    Q_PROPERTY(bool rollLightTheme READ rollLightTheme WRITE setRollLightTheme NOTIFY rollLightThemeChanged)
    Q_PROPERTY(int labelMode READ labelMode WRITE setLabelMode NOTIFY labelModeChanged)
    Q_PROPERTY(bool showKeyLabels READ showKeyLabels WRITE setShowKeyLabels NOTIFY showKeyLabelsChanged)
    Q_PROPERTY(bool full88Keys READ full88Keys WRITE setFull88Keys NOTIFY full88KeysChanged)
    Q_PROPERTY(bool showLeftHand READ showLeftHand WRITE setShowLeftHand NOTIFY showLeftHandChanged)
    Q_PROPERTY(bool showRightHand READ showRightHand WRITE setShowRightHand NOTIFY showRightHandChanged)
    Q_PROPERTY(bool highlightScoreNotes READ highlightScoreNotes WRITE setHighlightScoreNotes NOTIFY highlightScoreNotesChanged)
    Q_PROPERTY(int particleEffect READ particleEffect WRITE setParticleEffect NOTIFY particleEffectChanged)
    Q_PROPERTY(double lookaheadSeconds READ lookaheadSeconds WRITE setLookaheadSeconds NOTIFY lookaheadSecondsChanged)
    Q_PROPERTY(double leadInSeconds READ leadInSeconds WRITE setLeadInSeconds NOTIFY leadInSecondsChanged)
    Q_PROPERTY(double tailOutSeconds READ tailOutSeconds WRITE setTailOutSeconds NOTIFY tailOutSecondsChanged)
    Q_PROPERTY(bool useGpuEncoding READ useGpuEncoding WRITE setUseGpuEncoding NOTIFY useGpuEncodingChanged)
    Q_PROPERTY(QString ffmpegPath READ ffmpegPath WRITE setFfmpegPath NOTIFY ffmpegPathChanged)

    Q_PROPERTY(bool ffmpegFound READ ffmpegFound NOTIFY ffmpegFoundChanged)
    Q_PROPERTY(QString detectedGpuEncoder READ detectedGpuEncoder NOTIFY detectedGpuEncoderChanged)
    Q_PROPERTY(QString activeEncoderLabel READ activeEncoderLabel NOTIFY activeEncoderLabelChanged)
    Q_PROPERTY(QString estimatedSizeText READ estimatedSizeText NOTIFY estimatedSizeTextChanged)
    Q_PROPERTY(bool hasHevcEncoder READ hasHevcEncoder NOTIFY hasHevcEncoderChanged)
    Q_PROPERTY(bool hasAv1Encoder READ hasAv1Encoder NOTIFY hasAv1EncoderChanged)
    Q_PROPERTY(bool isExporting READ isExporting NOTIFY isExportingChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    Q_PROPERTY(bool isSpanish READ isSpanish CONSTANT)

    muse::GlobalInject<INotationConfiguration> notationConfiguration;
    muse::GlobalInject<muse::ui::IUiConfiguration> uiConfiguration;
    muse::ContextInject<muse::actions::IActionsDispatcher> dispatcher = { this };
    muse::ContextInject<context::IGlobalContext> globalContext = { this };
    muse::ContextInject<playback::IPlaybackController> playbackController = { this };
    muse::ContextInject<project::INotationWritersRegister> writers = { this };
    muse::ContextInject<engraving::rendering::IScoreRenderer> scoreRenderer = { this };

public:
    explicit VideoExportDialogModel(QObject* parent = nullptr);
    ~VideoExportDialogModel() override;

    QString outputPath() const { return m_outputPath; }
    void setOutputPath(const QString& path);

    int containerIndex() const { return m_containerIndex; }
    void setContainerIndex(int index);

    int codecIndex() const { return m_codecIndex; }
    void setCodecIndex(int index);

    int encoderMode() const { return m_encoderMode; }
    void setEncoderMode(int mode);

    int aspectRatioIndex() const { return m_aspectRatioIndex; }
    void setAspectRatioIndex(int index);

    int resolutionIndex() const { return m_resolutionIndex; }
    void setResolutionIndex(int index);

    int outputWidth() const;
    int outputHeight() const;
    QString aspectRatioLabel() const;
    QVariantList resolutionOptions() const;

    int fpsIndex() const { return m_fpsIndex; }
    void setFpsIndex(int index);

    int qualityIndex() const { return m_qualityIndex; }
    void setQualityIndex(int index);

    int layoutMode() const { return m_layoutMode; }
    void setLayoutMode(int mode);

    int scoreSplitPercent() const { return m_scoreSplitPercent; }
    void setScoreSplitPercent(int percent);

    int scoreScrollMode() const { return m_scoreScrollMode; }
    void setScoreScrollMode(int mode);

    QVariantList availableParts() const { return m_availableParts; }
    bool hasMultipleParts() const { return m_hasMultipleParts; }

    int selectedPartIndex() const { return m_selectedPartIndex; }
    void setSelectedPartIndex(int index);

    bool soloSelectedPartAudio() const { return m_soloSelectedPartAudio; }
    void setSoloSelectedPartAudio(bool solo);

    bool scoreDarkTheme() const { return m_scoreDarkTheme; }
    void setScoreDarkTheme(bool dark);

    bool rollLightTheme() const { return m_rollLightTheme; }
    void setRollLightTheme(bool light);

    int labelMode() const { return m_labelMode; }
    void setLabelMode(int mode);

    bool showKeyLabels() const { return m_showKeyLabels; }
    void setShowKeyLabels(bool show);

    bool full88Keys() const { return m_full88Keys; }
    void setFull88Keys(bool full);

    bool showLeftHand() const { return m_showLeftHand; }
    void setShowLeftHand(bool show);

    bool showRightHand() const { return m_showRightHand; }
    void setShowRightHand(bool show);

    bool highlightScoreNotes() const { return m_highlightScoreNotes; }
    void setHighlightScoreNotes(bool highlight);

    int particleEffect() const { return m_particleEffect; }
    void setParticleEffect(int effect);

    double lookaheadSeconds() const { return m_lookaheadSeconds; }
    void setLookaheadSeconds(double secs);

    double leadInSeconds() const { return m_leadInSeconds; }
    void setLeadInSeconds(double secs);

    double tailOutSeconds() const { return m_tailOutSeconds; }
    void setTailOutSeconds(double secs);

    bool useGpuEncoding() const { return m_useGpuEncoding; }
    void setUseGpuEncoding(bool useGpu);

    QString ffmpegPath() const { return m_ffmpegPath; }
    void setFfmpegPath(const QString& path);

    bool ffmpegFound() const { return m_ffmpegFound; }
    QString detectedGpuEncoder() const { return m_detectedGpuEncoder; }
    QString activeEncoderLabel() const { return m_activeEncoderLabel; }
    QString estimatedSizeText() const { return m_estimatedSizeText; }
    bool hasHevcEncoder() const { return m_hasHevcEncoder; }
    bool hasAv1Encoder() const { return m_hasAv1Encoder; }
    bool isExporting() const { return m_isExporting; }
    double progress() const { return m_progress; }
    QString statusText() const { return m_statusText; }
    QString errorText() const { return m_errorText; }
    bool isSpanish() const;

    Q_INVOKABLE void load();
    Q_INVOKABLE void browseOutputPath();
    Q_INVOKABLE void browseFfmpegPath();
    Q_INVOKABLE void startExport();
    Q_INVOKABLE void cancelExport();
    Q_INVOKABLE void openOutputFolder();

signals:
    void outputPathChanged();
    void containerIndexChanged();
    void codecIndexChanged();
    void encoderModeChanged();
    void aspectRatioIndexChanged();
    void resolutionIndexChanged();
    void outputDimensionsChanged();
    void fpsIndexChanged();
    void qualityIndexChanged();
    void layoutModeChanged();
    void scoreSplitPercentChanged();
    void scoreScrollModeChanged();
    void availablePartsChanged();
    void selectedPartIndexChanged();
    void soloSelectedPartAudioChanged();
    void scoreDarkThemeChanged();
    void rollLightThemeChanged();
    void labelModeChanged();
    void showKeyLabelsChanged();
    void full88KeysChanged();
    void showLeftHandChanged();
    void showRightHandChanged();
    void highlightScoreNotesChanged();
    void particleEffectChanged();
    void lookaheadSecondsChanged();
    void leadInSecondsChanged();
    void tailOutSecondsChanged();
    void useGpuEncodingChanged();
    void ffmpegPathChanged();

    void ffmpegFoundChanged();
    void detectedGpuEncoderChanged();
    void activeEncoderLabelChanged();
    void estimatedSizeTextChanged();
    void hasHevcEncoderChanged();
    void hasAv1EncoderChanged();
    void isExportingChanged();
    void progressChanged();
    void statusTextChanged();
    void errorTextChanged();

    void exportFinished(bool success, QString message);

private:
    void probeFfmpeg(const QString& path);
    void updateActiveEncoderLabel();
    void updateEstimatedSize();
    void syncOutputExtension();
    void setIsExporting(bool exporting);
    void setProgress(double p);
    void setStatusText(const QString& text);
    void setErrorText(const QString& text);

    VideoExporter* m_exporter = nullptr;

    QString m_outputPath;
    int m_containerIndex = 0;  // 0=MP4, 1=MKV
    int m_codecIndex = 1;      // 0=H.264, 1=H.265/HEVC, 2=AV1
    int m_encoderMode = 0;     // 0=Auto (GPU/CPU), 1=Solo GPU, 2=Solo CPU
    int m_aspectRatioIndex = 0; // 0=16:9, 1=9:16, 2=4:5, 3=1:1, 4=4:3, 5=21:9
    int m_resolutionIndex = 1; // 0=720p, 1=1080p, 2=1440p, 3=4K
    int m_fpsIndex = 1;        // 60 fps
    int m_qualityIndex = 1;    // Alta (CRF 18)
    int m_layoutMode = 0;      // Partitura + Piano Roll
    int m_scoreSplitPercent = 45;
    int m_scoreScrollMode = 2; // Por bloques (salto limpio)
    QVariantList m_availableParts;
    bool m_hasMultipleParts = false;
    int m_selectedPartIndex = -1;
    bool m_soloSelectedPartAudio = false;
    bool m_scoreDarkTheme = false;
    bool m_rollLightTheme = false;
    int m_labelMode = 0;       // Auto
    bool m_showKeyLabels = true;
    bool m_full88Keys = false;
    bool m_showLeftHand = true;
    bool m_showRightHand = true;
    bool m_highlightScoreNotes = true;
    int m_particleEffect = 0;
    double m_lookaheadSeconds = 2.8;
    double m_leadInSeconds = 0.5;
    double m_tailOutSeconds = 1.5;
    bool m_useGpuEncoding = true;
    QString m_ffmpegPath;

    bool m_ffmpegFound = false;
    QString m_detectedGpuEncoder;
    QString m_h264GpuEncoder;
    QString m_hevcGpuEncoder;
    QString m_av1GpuEncoder;
    bool m_hasLibx264 = false;
    bool m_hasLibx265 = false;
    bool m_hasLibsvtav1 = false;
    bool m_hasHevcEncoder = false;
    bool m_hasAv1Encoder = false;
    QString m_activeEncoderLabel;
    QString m_estimatedSizeText;
    double m_scoreDurationSec = 60.0;
    bool m_isExporting = false;
    bool m_restoreMetronome = false;
    double m_progress = 0.0;
    QString m_statusText;
    QString m_errorText;
};

} // namespace mu::notation
