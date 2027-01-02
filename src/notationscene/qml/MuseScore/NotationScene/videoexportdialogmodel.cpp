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
#include "videoexportdialogmodel.h"

#include <algorithm>
#include <cmath>

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>

#include "engraving/dom/masterscore.h"
#include "engraving/dom/part.h"
#include "engraving/dom/repeatlist.h"
#include "engraving/dom/score.h"
#include "pianoroll/pianorollview.h"
#include "../../../internal/videoexporter.h"
#include "notationscene/internal/re_i18n.h"

namespace mu::notation::videoexport_dialog_detail {

static QString sanitizeVideoFileName(const QString& raw)
{
    QString out = raw.trimmed();
    const QString invalid = QStringLiteral("\\/:*?\"<>|");
    for (const QChar& c : invalid) {
        out.replace(c, QLatin1Char('_'));
    }
    return out.isEmpty() ? QStringLiteral("score") : out;
}

static int roundToEven(double value)
{
    const int n = static_cast<int>(std::llround(value));
    return std::max(2, (n + 1) & ~1);
}

static QString aspectRatioLabelForIndex(int aspectIdx)
{
    switch (aspectIdx) {
    case 1:  return QStringLiteral("9:16");
    case 2:  return QStringLiteral("4:5");
    case 3:  return QStringLiteral("1:1");
    case 4:  return QStringLiteral("4:3");
    case 5:  return QStringLiteral("21:9");
    case 0:
    default: return QStringLiteral("16:9");
    }
}

static void resolveDimensions(int aspectIdx, int resIdx, int& outW, int& outH)
{
    int shortSide = 1080;
    switch (resIdx) {
    case 0:  shortSide = 720;  break;
    case 2:  shortSide = 1440; break;
    case 3:  shortSide = 2160; break;
    case 1:
    default: shortSide = 1080; break;
    }

    switch (aspectIdx) {
    case 1: // 9:16
        outW = roundToEven(shortSide);
        outH = roundToEven(shortSide * 16.0 / 9.0);
        break;
    case 2: // 4:5
        outW = roundToEven(shortSide);
        outH = roundToEven(shortSide * 5.0 / 4.0);
        break;
    case 3: // 1:1
        outW = roundToEven(shortSide);
        outH = roundToEven(shortSide);
        break;
    case 4: // 4:3
        outW = roundToEven(shortSide * 4.0 / 3.0);
        outH = roundToEven(shortSide);
        break;
    case 5: // 21:9
        outW = roundToEven(shortSide * 21.0 / 9.0);
        outH = roundToEven(shortSide);
        break;
    case 0: // 16:9
    default:
        outW = roundToEven(shortSide * 16.0 / 9.0);
        outH = roundToEven(shortSide);
        break;
    }
}

static int fpsForIndex(int idx)
{
    switch (idx) {
    case 0:
        return 30;
    case 2:
        return 120;
    case 1:
    default:
        return 60;
    }
}

static int crfForIndex(int idx)
{
    switch (idx) {
    case 0:
        return 23; // Media
    case 2:
        return 14; // Maxima
    case 1:
    default:
        return 18; // Alta
    }
}

} // namespace mu::notation::videoexport_dialog_detail

namespace mu::notation {

VideoExportDialogModel::VideoExportDialogModel(QObject* parent)
    : QObject(parent), muse::Contextable(muse::iocCtxForQmlObject(this))
{
    m_exporter = new VideoExporter(this);

    connect(m_exporter, &VideoExporter::progressChanged, this, [this](double p, const QString& status) {
        setProgress(p);
        setStatusText(status);
    });

    connect(m_exporter, &VideoExporter::finished, this, [this](bool success, const QString& message) {
        if (m_restoreMetronome && notationConfiguration()) {
            notationConfiguration()->setIsMetronomeEnabled(true);
            m_restoreMetronome = false;
        }
        PianoRollView::setVideoExportActive(false);
        setIsExporting(false);
        if (success) {
            setErrorText(QString());
            setProgress(1.0);
            setStatusText(reTr("Video exported successfully.", "Vídeo exportado correctamente."));
        } else {
            setErrorText(message);
            setStatusText(QString());
        }
        emit exportFinished(success, message);
    });
}

bool VideoExportDialogModel::isSpanish() const
{
    return mu::notation::isSpanishUi();
}

VideoExportDialogModel::~VideoExportDialogModel()
{
    if (m_restoreMetronome && notationConfiguration()) {
        notationConfiguration()->setIsMetronomeEnabled(true);
        m_restoreMetronome = false;
    }
    QSettings s(QStringLiteral("MuseScoreRE"), QStringLiteral("VideoExport"));
    s.setValue(QStringLiteral("aspectRatioIndex"), m_aspectRatioIndex);
    s.setValue(QStringLiteral("resolutionIndex"), m_resolutionIndex);
    s.setValue(QStringLiteral("fpsIndex"), m_fpsIndex);
    s.setValue(QStringLiteral("qualityIndex"), m_qualityIndex);
    s.setValue(QStringLiteral("containerIndex"), m_containerIndex);
    s.setValue(QStringLiteral("codecIndex"), m_codecIndex);
    s.setValue(QStringLiteral("encoderMode"), m_encoderMode);
    s.setValue(QStringLiteral("layoutMode"), m_layoutMode);
    s.setValue(QStringLiteral("scoreSplitPercent"), m_scoreSplitPercent);
    s.setValue(QStringLiteral("scoreScrollMode"), m_scoreScrollMode);
    s.setValue(QStringLiteral("scoreDarkTheme"), m_scoreDarkTheme);
    s.setValue(QStringLiteral("rollLightTheme"), m_rollLightTheme);
    s.setValue(QStringLiteral("labelMode"), m_labelMode);
    s.setValue(QStringLiteral("showKeyLabels"), m_showKeyLabels);
    s.setValue(QStringLiteral("full88Keys"), m_full88Keys);
    s.setValue(QStringLiteral("showLeftHand"), m_showLeftHand);
    s.setValue(QStringLiteral("showRightHand"), m_showRightHand);
    s.setValue(QStringLiteral("highlightScoreNotes"), m_highlightScoreNotes);
    s.setValue(QStringLiteral("particleEffect"), m_particleEffect);
    s.setValue(QStringLiteral("lookaheadSeconds"), m_lookaheadSeconds);
    s.setValue(QStringLiteral("leadInSeconds"), m_leadInSeconds);
    s.setValue(QStringLiteral("tailOutSeconds"), m_tailOutSeconds);
    s.setValue(QStringLiteral("soloSelectedPartAudio"), m_soloSelectedPartAudio);
    if (!m_ffmpegPath.isEmpty()) {
        s.setValue(QStringLiteral("ffmpegPath"), m_ffmpegPath);
    }
    if (!m_outputPath.isEmpty()) {
        const QFileInfo fi(m_outputPath);
        if (fi.absoluteDir().exists()) {
            s.setValue(QStringLiteral("lastOutputDir"), fi.absolutePath());
        }
    }

    PianoRollView::setVideoExportActive(false);
    if (m_exporter && m_exporter->isRunning()) {
        m_exporter->cancel();
    }
}

void VideoExportDialogModel::setOutputPath(const QString& path)
{
    if (m_outputPath == path) {
        return;
    }
    m_outputPath = path;
    emit outputPathChanged();
}

void VideoExportDialogModel::setContainerIndex(int index)
{
    const int clamped = std::clamp(index, 0, 1);
    if (m_containerIndex == clamped) {
        return;
    }
    m_containerIndex = clamped;
    emit containerIndexChanged();
    syncOutputExtension();
}

void VideoExportDialogModel::setCodecIndex(int index)
{
    const int clamped = std::clamp(index, 0, 2);
    if (m_codecIndex == clamped) {
        return;
    }
    m_codecIndex = clamped;
    emit codecIndexChanged();
    updateActiveEncoderLabel();
    updateEstimatedSize();
}

void VideoExportDialogModel::setEncoderMode(int mode)
{
    const int clamped = std::clamp(mode, 0, 2);
    if (m_encoderMode == clamped) {
        return;
    }
    m_encoderMode = clamped;
    emit encoderModeChanged();

    const bool useGpu = (m_encoderMode != 2);
    if (m_useGpuEncoding != useGpu) {
        m_useGpuEncoding = useGpu;
        emit useGpuEncodingChanged();
    }
    updateActiveEncoderLabel();
}

void VideoExportDialogModel::setAspectRatioIndex(int index)
{
    const int clamped = std::clamp(index, 0, 5);
    if (m_aspectRatioIndex == clamped) {
        return;
    }
    m_aspectRatioIndex = clamped;
    emit aspectRatioIndexChanged();
    emit outputDimensionsChanged();
    updateEstimatedSize();
}

void VideoExportDialogModel::setResolutionIndex(int index)
{
    const int clamped = std::clamp(index, 0, 3);
    if (m_resolutionIndex == clamped) {
        return;
    }
    m_resolutionIndex = clamped;
    emit resolutionIndexChanged();
    emit outputDimensionsChanged();
    updateEstimatedSize();
}

int VideoExportDialogModel::outputWidth() const
{
    int w = 1920;
    int h = 1080;
    videoexport_dialog_detail::resolveDimensions(m_aspectRatioIndex, m_resolutionIndex, w, h);
    return w;
}

int VideoExportDialogModel::outputHeight() const
{
    int w = 1920;
    int h = 1080;
    videoexport_dialog_detail::resolveDimensions(m_aspectRatioIndex, m_resolutionIndex, w, h);
    return h;
}

QString VideoExportDialogModel::aspectRatioLabel() const
{
    return videoexport_dialog_detail::aspectRatioLabelForIndex(m_aspectRatioIndex);
}

QVariantList VideoExportDialogModel::resolutionOptions() const
{
    static const char* kTierNames[4] = { "720p", "1080p", "1440p", "4K" };
    QVariantList list;
    list.reserve(4);
    for (int i = 0; i < 4; ++i) {
        int w = 0;
        int h = 0;
        videoexport_dialog_detail::resolveDimensions(m_aspectRatioIndex, i, w, h);
        QVariantMap item;
        item.insert(QStringLiteral("text"), QStringLiteral("%1 (%2×%3)").arg(QLatin1String(kTierNames[i])).arg(w).arg(h));
        item.insert(QStringLiteral("value"), i);
        list.push_back(item);
    }
    return list;
}

void VideoExportDialogModel::setFpsIndex(int index)
{
    const int clamped = std::clamp(index, 0, 2);
    if (m_fpsIndex == clamped) {
        return;
    }
    m_fpsIndex = clamped;
    emit fpsIndexChanged();
    updateEstimatedSize();
}

void VideoExportDialogModel::setQualityIndex(int index)
{
    const int clamped = std::clamp(index, 0, 2);
    if (m_qualityIndex == clamped) {
        return;
    }
    m_qualityIndex = clamped;
    emit qualityIndexChanged();
    updateEstimatedSize();
}

void VideoExportDialogModel::setLayoutMode(int mode)
{
    const int clamped = std::clamp(mode, 0, 2);
    if (m_layoutMode == clamped) {
        return;
    }
    m_layoutMode = clamped;
    emit layoutModeChanged();
}

void VideoExportDialogModel::setScoreSplitPercent(int percent)
{
    const int clamped = std::clamp(percent, 25, 75);
    if (m_scoreSplitPercent == clamped) {
        return;
    }
    m_scoreSplitPercent = clamped;
    emit scoreSplitPercentChanged();
}

void VideoExportDialogModel::setScoreScrollMode(int mode)
{
    const int clamped = std::clamp(mode, 0, 2);
    if (m_scoreScrollMode == clamped) {
        return;
    }
    m_scoreScrollMode = clamped;
    emit scoreScrollModeChanged();
}

void VideoExportDialogModel::setSelectedPartIndex(int index)
{
    const int maxIdx = std::max(-1, int(m_availableParts.size()) - 2);
    const int clamped = std::clamp(index, -1, maxIdx);
    if (m_selectedPartIndex == clamped) {
        return;
    }
    m_selectedPartIndex = clamped;
    emit selectedPartIndexChanged();
}

void VideoExportDialogModel::setSoloSelectedPartAudio(bool solo)
{
    if (m_soloSelectedPartAudio == solo) {
        return;
    }
    m_soloSelectedPartAudio = solo;
    emit soloSelectedPartAudioChanged();
}

void VideoExportDialogModel::setScoreDarkTheme(bool dark)
{
    if (m_scoreDarkTheme == dark) {
        return;
    }
    m_scoreDarkTheme = dark;
    emit scoreDarkThemeChanged();
}

void VideoExportDialogModel::setRollLightTheme(bool light)
{
    if (m_rollLightTheme == light) {
        return;
    }
    m_rollLightTheme = light;
    emit rollLightThemeChanged();
}

void VideoExportDialogModel::setLabelMode(int mode)
{
    const int clamped = std::clamp(mode, 0, 3);
    if (m_labelMode == clamped) {
        return;
    }
    m_labelMode = clamped;
    emit labelModeChanged();
}

void VideoExportDialogModel::setShowKeyLabels(bool show)
{
    if (m_showKeyLabels == show) {
        return;
    }
    m_showKeyLabels = show;
    emit showKeyLabelsChanged();
}

void VideoExportDialogModel::setFull88Keys(bool full)
{
    if (m_full88Keys == full) {
        return;
    }
    m_full88Keys = full;
    emit full88KeysChanged();
}

void VideoExportDialogModel::setShowLeftHand(bool show)
{
    if (m_showLeftHand == show) {
        return;
    }
    m_showLeftHand = show;
    emit showLeftHandChanged();
}

void VideoExportDialogModel::setShowRightHand(bool show)
{
    if (m_showRightHand == show) {
        return;
    }
    m_showRightHand = show;
    emit showRightHandChanged();
}

void VideoExportDialogModel::setHighlightScoreNotes(bool highlight)
{
    if (m_highlightScoreNotes == highlight) {
        return;
    }
    m_highlightScoreNotes = highlight;
    emit highlightScoreNotesChanged();
}

void VideoExportDialogModel::setParticleEffect(int effect)
{
    const int clamped = std::clamp(effect, 0, 6);
    if (m_particleEffect == clamped) {
        return;
    }
    m_particleEffect = clamped;
    emit particleEffectChanged();
}

void VideoExportDialogModel::setLookaheadSeconds(double secs)
{
    const double clamped = std::clamp(secs, 1.0, 5.0);
    if (qFuzzyCompare(m_lookaheadSeconds, clamped)) {
        return;
    }
    m_lookaheadSeconds = clamped;
    emit lookaheadSecondsChanged();
}

void VideoExportDialogModel::setLeadInSeconds(double secs)
{
    const double clamped = std::clamp(secs, 0.0, 5.0);
    if (qFuzzyCompare(m_leadInSeconds, clamped)) {
        return;
    }
    m_leadInSeconds = clamped;
    emit leadInSecondsChanged();
    updateEstimatedSize();
}

void VideoExportDialogModel::setTailOutSeconds(double secs)
{
    const double clamped = std::clamp(secs, 0.0, 5.0);
    if (qFuzzyCompare(m_tailOutSeconds, clamped)) {
        return;
    }
    m_tailOutSeconds = clamped;
    emit tailOutSecondsChanged();
    updateEstimatedSize();
}

void VideoExportDialogModel::setUseGpuEncoding(bool useGpu)
{
    if (m_useGpuEncoding == useGpu) {
        return;
    }
    m_useGpuEncoding = useGpu;
    emit useGpuEncodingChanged();

    const int targetMode = useGpu ? 0 : 2;
    if (m_encoderMode != targetMode) {
        m_encoderMode = targetMode;
        emit encoderModeChanged();
    }
    updateActiveEncoderLabel();
}

void VideoExportDialogModel::setFfmpegPath(const QString& path)
{
    const QString cleaned = path.trimmed();
    if (m_ffmpegPath == cleaned) {
        return;
    }
    m_ffmpegPath = cleaned;
    emit ffmpegPathChanged();
    probeFfmpeg(m_ffmpegPath);
}

void VideoExportDialogModel::setIsExporting(bool exporting)
{
    if (m_isExporting == exporting) {
        return;
    }
    m_isExporting = exporting;
    emit isExportingChanged();
}

void VideoExportDialogModel::setProgress(double p)
{
    const double clamped = std::clamp(p, 0.0, 1.0);
    if (qFuzzyCompare(m_progress, clamped)) {
        return;
    }
    m_progress = clamped;
    emit progressChanged();
}

void VideoExportDialogModel::setStatusText(const QString& text)
{
    if (m_statusText == text) {
        return;
    }
    m_statusText = text;
    emit statusTextChanged();
}

void VideoExportDialogModel::setErrorText(const QString& text)
{
    if (m_errorText == text) {
        return;
    }
    m_errorText = text;
    emit errorTextChanged();
}

void VideoExportDialogModel::syncOutputExtension()
{
    if (m_outputPath.trimmed().isEmpty()) {
        return;
    }
    const QString targetExt = (m_containerIndex == 1) ? QStringLiteral(".mkv") : QStringLiteral(".mp4");
    QString updated = m_outputPath;
    if (updated.endsWith(QStringLiteral(".mp4"), Qt::CaseInsensitive)
        || updated.endsWith(QStringLiteral(".mkv"), Qt::CaseInsensitive)) {
        updated.chop(4);
        updated += targetExt;
    } else {
        updated += targetExt;
    }
    setOutputPath(updated);
}

void VideoExportDialogModel::updateActiveEncoderLabel()
{
    FfmpegCapabilities caps;
    caps.found = m_ffmpegFound;
    caps.h264Gpu = m_h264GpuEncoder;
    caps.hevcGpu = m_hevcGpuEncoder;
    caps.av1Gpu = m_av1GpuEncoder;
    caps.hasLibx264 = m_hasLibx264;
    caps.hasLibx265 = m_hasLibx265;
    caps.hasLibsvtav1 = m_hasLibsvtav1;

    QString label;
    if (!m_ffmpegFound) {
        label = reTr("FFmpeg not found", "FFmpeg no detectado");
    } else {
        bool isGpu = false;
        const QString enc = VideoExporter::resolveEncoder(caps, m_codecIndex, m_encoderMode, &isGpu);
        if (enc.isEmpty()) {
            label = (m_encoderMode == 1)
                ? reTr("No compatible GPU", "Sin GPU compatible")
                : reTr("Encoder unavailable", "Codificador no disponible");
        } else {
            label = QStringLiteral("%1 (%2)").arg(enc, isGpu ? QStringLiteral("GPU") : QStringLiteral("CPU"));
        }
    }

    if (m_activeEncoderLabel != label) {
        m_activeEncoderLabel = label;
        emit activeEncoderLabelChanged();
    }
}

void VideoExportDialogModel::updateEstimatedSize()
{
    int w = 1920;
    int h = 1080;
    videoexport_dialog_detail::resolveDimensions(m_aspectRatioIndex, m_resolutionIndex, w, h);
    const int fps = videoexport_dialog_detail::fpsForIndex(m_fpsIndex);

    // Base Mbps for 1080p60 Alta (qualityIndex=1) on clean score + piano roll graphics
    const double baseMbps = (m_codecIndex == 0) ? 5.5
        : (m_codecIndex == 2 ? 2.4 : 3.2); // H.264 / AV1 / H.265

    const double pixelRatio = (double(w) * double(h)) / (1920.0 * 1080.0);
    const double resScale = std::pow(pixelRatio, 0.78);
    const double fpsScale = (fps <= 30) ? 0.68 : (fps >= 120 ? 1.45 : 1.0);
    const double qualScale = (m_qualityIndex == 0) ? 0.60 : (m_qualityIndex == 2 ? 1.75 : 1.0);

    const double totalMbps = baseMbps * resScale * fpsScale * qualScale + 0.256; // +256k AAC audio
    const double totalSec = std::max(1.0, m_scoreDurationSec + m_leadInSeconds + m_tailOutSeconds);
    const double estMB = (totalMbps * totalSec) / 8.0;

    QString text;
    if (estMB >= 1000.0) {
        text = reTr("~%1 GB (estimated)", "~%1 GB (estimado)").arg(QString::number(estMB / 1024.0, 'f', 2));
    } else {
        text = reTr("~%1 MB (estimated)", "~%1 MB (estimado)").arg(std::max(1, qRound(estMB)));
    }

    if (m_estimatedSizeText != text) {
        m_estimatedSizeText = text;
        emit estimatedSizeTextChanged();
    }
}

void VideoExportDialogModel::probeFfmpeg(const QString& path)
{
    const FfmpegCapabilities caps = VideoExporter::probeCapabilities(path);

    if (m_ffmpegFound != caps.found) {
        m_ffmpegFound = caps.found;
        emit ffmpegFoundChanged();
    }

    m_h264GpuEncoder = caps.h264Gpu;
    m_hevcGpuEncoder = caps.hevcGpu;
    m_av1GpuEncoder = caps.av1Gpu;
    m_hasLibx264 = caps.hasLibx264;
    m_hasLibx265 = caps.hasLibx265;
    m_hasLibsvtav1 = caps.hasLibsvtav1;

    const bool hevcAvail = caps.hasHevc();
    if (m_hasHevcEncoder != hevcAvail) {
        m_hasHevcEncoder = hevcAvail;
        emit hasHevcEncoderChanged();
    }

    const bool av1Avail = caps.hasAv1();
    if (m_hasAv1Encoder != av1Avail) {
        m_hasAv1Encoder = av1Avail;
        emit hasAv1EncoderChanged();
    }

    const QString primaryGpu = !caps.hevcGpu.isEmpty() ? caps.hevcGpu : caps.h264Gpu;
    if (m_detectedGpuEncoder != primaryGpu) {
        m_detectedGpuEncoder = primaryGpu;
        emit detectedGpuEncoderChanged();
    }

    updateActiveEncoderLabel();
}

void VideoExportDialogModel::load()
{
    setErrorText(QString());
    setStatusText(QString());
    setProgress(0.0);
    m_scoreDurationSec = 60.0;

    // Default score dark theme from MuseScore configuration
    if (notationConfiguration()) {
        setScoreDarkTheme(notationConfiguration()->shouldInvertScore());
    }

    // Reset part list and selection for the current score (never persist selectedPartIndex across scores)
    QVariantList partsList;
    partsList.append(QVariantMap {
        { QStringLiteral("text"), reTr("All instruments", "Todos los instrumentos") },
        { QStringLiteral("value"), -1 }
    });
    bool multiParts = false;

    // Inherit defaults & Piano Roll preferences from current score
    QString title;
    QString defaultDir;

    if (globalContext()) {
        if (auto project = globalContext()->currentProject()) {
            const QString projPath = project->path().toQString();
            if (!projPath.isEmpty()) {
                const QFileInfo fi(projPath);
                if (fi.absoluteDir().exists()) {
                    defaultDir = fi.absolutePath();
                }
            }
        }

        if (auto notation = globalContext()->currentNotation(); notation && notation->elements()) {
            mu::engraving::Score* score = notation->elements()->msScore();
            if (score) {
                const auto& scoreParts = score->parts();
                multiParts = (scoreParts.size() > 1);
                for (size_t pi = 0; pi < scoreParts.size(); ++pi) {
                    const mu::engraving::Part* part = scoreParts[pi];
                    QString partName = part ? part->partName().toQString().trimmed() : QString();
                    if (partName.isEmpty() && part) {
                        partName = part->longName().toQString().trimmed();
                    }
                    if (partName.isEmpty()) {
                        partName = reTr("Instrument %1", "Instrumento %1").arg(pi + 1);
                    }
                    partsList.append(QVariantMap {
                        { QStringLiteral("text"), partName },
                        { QStringLiteral("value"), static_cast<int>(pi) }
                    });
                }

                title = score->metaTag(u"workTitle").toQString().trimmed();
                if (title.isEmpty()) {
                    title = score->name().toQString().trimmed();
                }

                mu::engraving::Score* master = score->masterScore() ? score->masterScore() : score;

                const muse::String lblStr = master->metaTag(u"pianoRollLabelMode");
                if (!lblStr.isEmpty()) {
                    setLabelMode(std::clamp(lblStr.toInt(), 0, 3));
                } else {
                    setLabelMode(0); // Auto
                }

                const muse::String rhStr = master->metaTag(u"pianoRollShowRightHand");
                setShowRightHand(rhStr.isEmpty() ? true : (rhStr != u"0"));

                const muse::String lhStr = master->metaTag(u"pianoRollShowLeftHand");
                setShowLeftHand(lhStr.isEmpty() ? true : (lhStr != u"0"));

                const muse::String fullStr = master->metaTag(u"pianoRollFull88Keys");
                setFull88Keys(fullStr == u"1");

                const muse::String keyLblStr = master->metaTag(u"pianoRollShowKeyLabels");
                setShowKeyLabels(keyLblStr.isEmpty() ? true : (keyLblStr == u"1"));

                const muse::String hlStr = master->metaTag(u"pianoRollHighlightScoreNotes");
                setHighlightScoreNotes(hlStr.isEmpty() ? true : (hlStr == u"1"));

                const muse::String fxStr = master->metaTag(u"pianoRollParticleEffect");
                setParticleEffect(fxStr.isEmpty() ? 0 : std::clamp(fxStr.toInt(), 0, 6));

                const muse::String laStr = master->metaTag(u"pianoRollLookahead");
                if (!laStr.isEmpty()) {
                    bool ok = false;
                    const double val = laStr.toQString().toDouble(&ok);
                    if (ok) {
                        setLookaheadSeconds(val);
                    }
                }

                // Estimate score playback duration from RepeatList
                const mu::engraving::RepeatList& rl = score->repeatList();
                if (!rl.empty() && rl.back()) {
                    const int endUtick = rl.back()->utick + rl.back()->len();
                    const double durSec = rl.utick2utime(endUtick);
                    if (durSec > 0.5) {
                        m_scoreDurationSec = durSec;
                    }
                }
            }
        }
    }

    m_availableParts = partsList;
    m_hasMultipleParts = multiParts;
    emit availablePartsChanged();
    setSelectedPartIndex(-1);

    // Restore persisted user preferences from the previous video export session.
    {
        QSettings s(QStringLiteral("MuseScoreRE"), QStringLiteral("VideoExport"));
        if (s.contains(QStringLiteral("aspectRatioIndex"))) {
            setAspectRatioIndex(s.value(QStringLiteral("aspectRatioIndex")).toInt());
            if (s.contains(QStringLiteral("resolutionIndex"))) {
                setResolutionIndex(s.value(QStringLiteral("resolutionIndex")).toInt());
            }
        } else if (s.contains(QStringLiteral("resolutionIndex"))) {
            const int legacyRes = s.value(QStringLiteral("resolutionIndex")).toInt();
            if (legacyRes == 4) {
                // Migrate legacy "Vertical 9:16 (1080x1920)" entry
                setAspectRatioIndex(1);
                setResolutionIndex(1);
            } else {
                setAspectRatioIndex(0);
                setResolutionIndex(legacyRes);
            }
        }
        if (s.contains(QStringLiteral("fpsIndex"))) { setFpsIndex(s.value(QStringLiteral("fpsIndex")).toInt()); }
        if (s.contains(QStringLiteral("qualityIndex"))) { setQualityIndex(s.value(QStringLiteral("qualityIndex")).toInt()); }
        if (s.contains(QStringLiteral("containerIndex"))) { setContainerIndex(s.value(QStringLiteral("containerIndex")).toInt()); }
        if (s.contains(QStringLiteral("codecIndex"))) { setCodecIndex(s.value(QStringLiteral("codecIndex")).toInt()); }
        if (s.contains(QStringLiteral("encoderMode"))) { setEncoderMode(s.value(QStringLiteral("encoderMode")).toInt()); }
        if (s.contains(QStringLiteral("layoutMode"))) { setLayoutMode(s.value(QStringLiteral("layoutMode")).toInt()); }
        if (s.contains(QStringLiteral("scoreSplitPercent"))) { setScoreSplitPercent(s.value(QStringLiteral("scoreSplitPercent")).toInt()); }
        if (s.contains(QStringLiteral("scoreScrollMode"))) { setScoreScrollMode(s.value(QStringLiteral("scoreScrollMode")).toInt()); }
        if (s.contains(QStringLiteral("scoreDarkTheme"))) { setScoreDarkTheme(s.value(QStringLiteral("scoreDarkTheme")).toBool()); }
        if (s.contains(QStringLiteral("rollLightTheme"))) { setRollLightTheme(s.value(QStringLiteral("rollLightTheme")).toBool()); }
        if (s.contains(QStringLiteral("labelMode"))) { setLabelMode(s.value(QStringLiteral("labelMode")).toInt()); }
        if (s.contains(QStringLiteral("showKeyLabels"))) { setShowKeyLabels(s.value(QStringLiteral("showKeyLabels")).toBool()); }
        if (s.contains(QStringLiteral("full88Keys"))) { setFull88Keys(s.value(QStringLiteral("full88Keys")).toBool()); }
        if (s.contains(QStringLiteral("showLeftHand"))) { setShowLeftHand(s.value(QStringLiteral("showLeftHand")).toBool()); }
        if (s.contains(QStringLiteral("showRightHand"))) { setShowRightHand(s.value(QStringLiteral("showRightHand")).toBool()); }
        if (s.contains(QStringLiteral("highlightScoreNotes"))) { setHighlightScoreNotes(s.value(QStringLiteral("highlightScoreNotes")).toBool()); }
        if (s.contains(QStringLiteral("particleEffect"))) { setParticleEffect(s.value(QStringLiteral("particleEffect")).toInt()); }
        if (s.contains(QStringLiteral("lookaheadSeconds"))) { setLookaheadSeconds(s.value(QStringLiteral("lookaheadSeconds")).toDouble()); }
        if (s.contains(QStringLiteral("leadInSeconds"))) { setLeadInSeconds(s.value(QStringLiteral("leadInSeconds")).toDouble()); }
        if (s.contains(QStringLiteral("tailOutSeconds"))) { setTailOutSeconds(s.value(QStringLiteral("tailOutSeconds")).toDouble()); }
        if (s.contains(QStringLiteral("soloSelectedPartAudio"))) { setSoloSelectedPartAudio(s.value(QStringLiteral("soloSelectedPartAudio")).toBool()); }
        if (defaultDir.isEmpty()) {
            const QString lastDir = s.value(QStringLiteral("lastOutputDir")).toString();
            if (!lastDir.isEmpty() && QDir(lastDir).exists()) {
                defaultDir = lastDir;
            }
        }
    }

    if (defaultDir.isEmpty()) {
        defaultDir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (defaultDir.isEmpty()) {
            defaultDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        }
    }

    const QString ext = (m_containerIndex == 1) ? QStringLiteral(".mkv") : QStringLiteral(".mp4");
    const QString fileName = videoexport_dialog_detail::sanitizeVideoFileName(title) + ext;
    setOutputPath(QDir::toNativeSeparators(QDir(defaultDir).filePath(fileName)));

    // Auto-detect ffmpeg (or reuse saved path if still valid) & GPU/CPU codec capabilities
    QString detected;
    {
        QSettings s(QStringLiteral("MuseScoreRE"), QStringLiteral("VideoExport"));
        const QString savedFfmpeg = s.value(QStringLiteral("ffmpegPath")).toString();
        if (!savedFfmpeg.isEmpty() && QFileInfo::exists(savedFfmpeg)) {
            detected = savedFfmpeg;
        }
    }
    if (detected.isEmpty()) {
        detected = VideoExporter::findFfmpeg();
    }
    if (m_ffmpegPath != detected) {
        m_ffmpegPath = detected;
        emit ffmpegPathChanged();
    }
    probeFfmpeg(m_ffmpegPath);
    updateEstimatedSize();
}

void VideoExportDialogModel::browseOutputPath()
{
    const bool isMkv = (m_containerIndex == 1);
    const QString ext = isMkv ? QStringLiteral(".mkv") : QStringLiteral(".mp4");
    const QString defaultName = isMkv ? QStringLiteral("video.mkv") : QStringLiteral("video.mp4");
    const QString dialogTitle = isMkv ? reTr("Save MKV video", "Guardar vídeo MKV") : reTr("Save MP4 video", "Guardar vídeo MP4");
    const QString filter = isMkv ? reTr("MKV video (*.mkv)", "Vídeo MKV (*.mkv)") : reTr("MP4 video (*.mp4)", "Vídeo MP4 (*.mp4)");

    const QString startPath = m_outputPath.isEmpty()
        ? QDir(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)).filePath(defaultName)
        : m_outputPath;

    QString chosen = QFileDialog::getSaveFileName(
        nullptr,
        dialogTitle,
        startPath,
        filter);

    if (chosen.isEmpty()) {
        return;
    }
    if (!chosen.endsWith(ext, Qt::CaseInsensitive)) {
        chosen += ext;
    }
    setOutputPath(QDir::toNativeSeparators(chosen));
}

void VideoExportDialogModel::browseFfmpegPath()
{
#ifdef Q_OS_WIN
    const QString filter = reTr("FFmpeg executable (ffmpeg.exe);;All files (*.*)", "Ejecutable FFmpeg (ffmpeg.exe);;Todos los archivos (*.*)");
#else
    const QString filter = reTr("FFmpeg executable (ffmpeg);;All files (*)", "Ejecutable FFmpeg (ffmpeg);;Todos los archivos (*)");
#endif
    const QString startDir = m_ffmpegPath.isEmpty()
        ? QDir::rootPath()
        : QFileInfo(m_ffmpegPath).absolutePath();

    const QString chosen = QFileDialog::getOpenFileName(
        nullptr,
        reTr("Select ffmpeg", "Seleccionar ffmpeg"),
        startDir,
        filter);

    if (!chosen.isEmpty()) {
        setFfmpegPath(QDir::toNativeSeparators(chosen));
    }
}

void VideoExportDialogModel::startExport()
{
    if (m_isExporting) {
        return;
    }

    PianoRollView::setVideoExportActive(true);

    // Stop active playback (audio, score cursor, and Piano Roll) before exporting
    if (playbackController() && playbackController()->isPlaying()) {
        if (dispatcher()) {
            dispatcher()->dispatch("stop");
        } else {
            playbackController()->reset();
        }
        QCoreApplication::processEvents();
    }

    setErrorText(QString());

    if (!m_ffmpegFound || m_ffmpegPath.isEmpty()) {
        PianoRollView::setVideoExportActive(false);
        setErrorText(reTr("ffmpeg was not found. Select the path to ffmpeg.exe to export video.", "No se encontró ffmpeg. Selecciona la ruta de ffmpeg.exe para exportar vídeo."));
        return;
    }
    if (m_outputPath.trimmed().isEmpty()) {
        PianoRollView::setVideoExportActive(false);
        setErrorText(reTr("Select an output file (.mp4 or .mkv).", "Selecciona un archivo de salida (.mp4 o .mkv)."));
        return;
    }

    auto notation = globalContext() ? globalContext()->currentNotation() : nullptr;
    if (!notation) {
        PianoRollView::setVideoExportActive(false);
        setErrorText(reTr("No score is currently open.", "No hay ninguna partitura abierta."));
        return;
    }

    VideoExportSettings settings;
    QString normalizedPath = m_outputPath.trimmed();
    const QString requiredExt = (m_containerIndex == 1) ? QStringLiteral(".mkv") : QStringLiteral(".mp4");
    if (!normalizedPath.endsWith(requiredExt, Qt::CaseInsensitive)) {
        normalizedPath += requiredExt;
    }
    setOutputPath(QDir::toNativeSeparators(normalizedPath));
    {
        QSettings s(QStringLiteral("MuseScoreRE"), QStringLiteral("VideoExport"));
        s.setValue(QStringLiteral("aspectRatioIndex"), m_aspectRatioIndex);
        s.setValue(QStringLiteral("resolutionIndex"), m_resolutionIndex);
        s.setValue(QStringLiteral("fpsIndex"), m_fpsIndex);
        s.setValue(QStringLiteral("qualityIndex"), m_qualityIndex);
        s.setValue(QStringLiteral("containerIndex"), m_containerIndex);
        s.setValue(QStringLiteral("codecIndex"), m_codecIndex);
        s.setValue(QStringLiteral("encoderMode"), m_encoderMode);
        s.setValue(QStringLiteral("layoutMode"), m_layoutMode);
        s.setValue(QStringLiteral("scoreSplitPercent"), m_scoreSplitPercent);
        s.setValue(QStringLiteral("scoreScrollMode"), m_scoreScrollMode);
        s.setValue(QStringLiteral("scoreDarkTheme"), m_scoreDarkTheme);
        s.setValue(QStringLiteral("rollLightTheme"), m_rollLightTheme);
        s.setValue(QStringLiteral("labelMode"), m_labelMode);
        s.setValue(QStringLiteral("showKeyLabels"), m_showKeyLabels);
        s.setValue(QStringLiteral("full88Keys"), m_full88Keys);
        s.setValue(QStringLiteral("showLeftHand"), m_showLeftHand);
        s.setValue(QStringLiteral("showRightHand"), m_showRightHand);
        s.setValue(QStringLiteral("highlightScoreNotes"), m_highlightScoreNotes);
        s.setValue(QStringLiteral("particleEffect"), m_particleEffect);
        s.setValue(QStringLiteral("lookaheadSeconds"), m_lookaheadSeconds);
        s.setValue(QStringLiteral("leadInSeconds"), m_leadInSeconds);
        s.setValue(QStringLiteral("tailOutSeconds"), m_tailOutSeconds);
        s.setValue(QStringLiteral("soloSelectedPartAudio"), m_soloSelectedPartAudio);
        if (!m_ffmpegPath.isEmpty()) {
            s.setValue(QStringLiteral("ffmpegPath"), m_ffmpegPath);
        }
        const QFileInfo fi(m_outputPath);
        if (fi.absoluteDir().exists()) {
            s.setValue(QStringLiteral("lastOutputDir"), fi.absolutePath());
        }
    }
    settings.outputPath = m_outputPath;
    settings.ffmpegPath = m_ffmpegPath;
    settings.containerIndex = m_containerIndex;
    settings.codecIndex = m_codecIndex;
    settings.encoderMode = m_encoderMode;
    settings.qualityIndex = m_qualityIndex;
    settings.useGpuEncoding = (m_encoderMode != 2);

    FfmpegCapabilities caps;
    caps.found = m_ffmpegFound;
    caps.h264Gpu = m_h264GpuEncoder;
    caps.hevcGpu = m_hevcGpuEncoder;
    caps.av1Gpu = m_av1GpuEncoder;
    caps.hasLibx264 = m_hasLibx264;
    caps.hasLibx265 = m_hasLibx265;
    caps.hasLibsvtav1 = m_hasLibsvtav1;

    bool resolvedIsGpu = false;
    const QString resolvedEnc = VideoExporter::resolveEncoder(caps, m_codecIndex, m_encoderMode, &resolvedIsGpu);
    if (resolvedEnc.isEmpty()) {
        PianoRollView::setVideoExportActive(false);
        if (m_encoderMode == 1) {
            setErrorText(reTr("No compatible GPU encoder for the selected codec. Switch to Auto or CPU only.", "No hay codificador GPU compatible para el códec seleccionado. Cambia a Auto o Solo CPU."));
        } else {
            setErrorText(reTr("Your FFmpeg build does not include a compatible encoder for the selected codec.", "Tu versión de FFmpeg no incluye un codificador compatible para el códec seleccionado."));
        }
        return;
    }
    settings.resolvedEncoder = resolvedEnc;
    settings.preferredGpuEncoder = resolvedIsGpu ? resolvedEnc : QString();

    videoexport_dialog_detail::resolveDimensions(m_aspectRatioIndex, m_resolutionIndex, settings.width, settings.height);
    settings.fps = videoexport_dialog_detail::fpsForIndex(m_fpsIndex);
    settings.crf = videoexport_dialog_detail::crfForIndex(m_qualityIndex);

    settings.layoutMode = m_layoutMode;
    settings.scoreSplitPercent = m_scoreSplitPercent;
    settings.scoreScrollMode = m_scoreScrollMode;
    settings.scoreDarkTheme = m_scoreDarkTheme;
    settings.rollLightTheme = m_rollLightTheme;
    settings.selectedPartIndex = m_selectedPartIndex;
    settings.soloSelectedPartAudio = (m_selectedPartIndex >= 0) && m_soloSelectedPartAudio;

    settings.labelMode = m_labelMode;
    settings.showKeyLabels = m_showKeyLabels;
    settings.full88Keys = m_full88Keys;
    settings.showLeftHand = m_showLeftHand;
    settings.showRightHand = m_showRightHand;
    settings.highlightScoreNotes = m_highlightScoreNotes;
    settings.particleEffect = m_particleEffect;
    settings.lookaheadSeconds = m_lookaheadSeconds;
    settings.leadInSeconds = m_leadInSeconds;
    settings.tailOutSeconds = m_tailOutSeconds;

    if (uiConfiguration()) {
        const auto& tv = uiConfiguration()->currentTheme().values;
        auto itAcc = tv.find(muse::ui::ACCENT_COLOR);
        if (itAcc != tv.end()) {
            const QColor c(itAcc.value().toString());
            if (c.isValid()) {
                settings.accentColor = c;
            }
        }
        settings.uiFontFamily = QString::fromStdString(uiConfiguration()->fontFamily());
    }
    if (notationConfiguration()) {
        const QColor cc = notationConfiguration()->playbackCursorColor();
        if (cc.isValid()) {
            settings.playbackCursorColor = cc;
        }
        // Always mute metronome during video export (restore afterwards)
        if (notationConfiguration()->isMetronomeEnabled()) {
            m_restoreMetronome = true;
            notationConfiguration()->setIsMetronomeEnabled(false);
        } else {
            m_restoreMetronome = false;
        }
    }

    setProgress(0.0);
    setStatusText(reTr("Preparing export...", "Preparando exportación..."));
    setIsExporting(true);

    m_exporter->startExport(notation, writers().get(), scoreRenderer().get(), settings, playbackController().get());
}

void VideoExportDialogModel::cancelExport()
{
    if (m_exporter && m_exporter->isRunning()) {
        setStatusText(reTr("Canceling export...", "Cancelando exportación..."));
        m_exporter->cancel();
    } else {
        PianoRollView::setVideoExportActive(false);
    }
}

void VideoExportDialogModel::openOutputFolder()
{
    if (m_outputPath.isEmpty()) {
        return;
    }

    const QFileInfo fi(m_outputPath);
#ifdef Q_OS_WIN
    if (fi.exists()) {
        QProcess::startDetached(QStringLiteral("explorer.exe"),
                                { QStringLiteral("/select,"), QDir::toNativeSeparators(fi.absoluteFilePath()) });
        return;
    }
#endif
    const QString dirPath = fi.absolutePath();
    if (!dirPath.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
    }
}

} // namespace mu::notation
