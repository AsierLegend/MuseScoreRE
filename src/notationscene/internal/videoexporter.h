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

#include <atomic>
#include <memory>

#include <QColor>
#include <QObject>
#include <QString>

#include "engraving/rendering/iscorerenderer.h"
#include "notation/inotation.h"
#include "project/inotationwritersregister.h"

class QThread;

namespace mu::playback {
class IPlaybackController;
}

namespace mu::notation {

struct FfmpegCapabilities {
    bool found = false;
    QString h264Gpu; // "h264_nvenc" / "h264_amf" / "h264_qsv" / ""
    QString hevcGpu; // "hevc_nvenc" / "hevc_amf" / "hevc_qsv" / ""
    QString av1Gpu;  // "av1_nvenc" / "av1_amf" / "av1_qsv" / ""
    bool hasLibx264 = false;
    bool hasLibx265 = false;
    bool hasLibsvtav1 = false;

    bool hasHevc() const { return !hevcGpu.isEmpty() || hasLibx265; }
    bool hasAv1() const { return !av1Gpu.isEmpty() || hasLibsvtav1; }
};

struct VideoExportSettings {
    QString outputPath;
    QString ffmpegPath;
    QString preferredGpuEncoder; // resolved GPU encoder for selected codec, or ""
    QString resolvedEncoder;     // explicit encoder name (e.g. "hevc_nvenc", "libx265")
    bool useGpuEncoding = true;

    int containerIndex = 0; // 0=MP4, 1=MKV
    int codecIndex = 1;     // 0=H.264, 1=H.265/HEVC, 2=AV1
    int encoderMode = 0;    // 0=Auto (GPU/CPU), 1=Solo GPU, 2=Solo CPU
    int qualityIndex = 1;   // 0=Media, 1=Alta, 2=Maxima

    int width = 1920;
    int height = 1080;
    int fps = 60;
    int crf = 23; // legacy/fallback value; codec-specific table takes precedence

    int layoutMode = 0;         // 0=Partitura + Piano Roll, 1=Solo partitura, 2=Solo Piano Roll
    int scoreSplitPercent = 45; // 25..75
    int scoreScrollMode = 2;    // 0=Continuo fluido, 1=Por paginas, 2=Por bloques de compases
    bool scoreDarkTheme = false;
    bool rollLightTheme = false;

    int selectedPartIndex = -1; // -1 = all parts, 0..N-1 = index in score->parts()
    bool soloSelectedPartAudio = false;

    int labelMode = 0; // 0=Auto, 1=Solfeo, 2=Ingles, 3=Ocultar
    bool showKeyLabels = true;
    bool full88Keys = false;
    bool showLeftHand = true;
    bool showRightHand = true;
    bool highlightScoreNotes = true;
    int particleEffect = 0; // 0=Off, 1=Chispas, 2=Brillo, 3=Humo, 4=Ondas, 5=Brasas, 6=Estallido
    double lookaheadSeconds = 2.8;
    double leadInSeconds = 0.5;
    double tailOutSeconds = 1.5;

    QColor accentColor { 56, 132, 244 };
    QColor playbackCursorColor { 56, 132, 244 };
    QString uiFontFamily;
};

class VideoExporter : public QObject
{
    Q_OBJECT

public:
    explicit VideoExporter(QObject* parent = nullptr);
    ~VideoExporter() override;

    static QString findFfmpeg();
    static QString detectGpuEncoder(const QString& ffmpegPath);
    static FfmpegCapabilities probeCapabilities(const QString& ffmpegPath);
    static QString resolveEncoder(const FfmpegCapabilities& caps, int codecIndex, int encoderMode, bool* isGpuOut = nullptr);
    static QString cpuEncoderForCodec(int codecIndex);

    void startExport(INotationPtr notation,
                     project::INotationWritersRegister* writers,
                     engraving::rendering::IScoreRenderer* renderer,
                     const VideoExportSettings& settings,
                     playback::IPlaybackController* playbackController = nullptr);

    void cancel();
    bool isRunning() const;

signals:
    void progressChanged(double progress, const QString& statusText);
    void finished(bool success, const QString& message);

private:
    void cleanupTempAudio();
    void stopWorkerThread();

    QThread* m_workerThread = nullptr;
    std::shared_ptr<std::atomic_bool> m_cancelFlag;
    std::atomic_bool m_running { false };
    QString m_tempAudioPath;
};

} // namespace mu::notation
