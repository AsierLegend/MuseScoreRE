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
#include "msreexporter.h"
#include "re_i18n.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMessageBox>
#include <QObject>
#include <QStandardPaths>
#include <QTemporaryFile>

#include "global/io/buffer.h"
#include "global/io/file.h"
#include "global/serialization/zipwriter.h"
#include "global/types/bytearray.h"

#include "engraving/dom/chord.h"
#include "engraving/dom/measure.h"
#include "engraving/dom/mscore.h"
#include "engraving/dom/note.h"
#include "engraving/dom/page.h"
#include "engraving/dom/repeatlist.h"
#include "engraving/dom/score.h"
#include "engraving/dom/segment.h"
#include "engraving/dom/staff.h"
#include "engraving/dom/stafftype.h"
#include "engraving/dom/system.h"
#include "engraving/dom/tie.h"
#include "engraving/types/types.h"

#include "log.h"

using namespace mu::notation;
using namespace mu::engraving;

namespace {
static constexpr int PIANO_MIN_MIDI = 21;
static constexpr int PIANO_MAX_MIDI = 108;
static constexpr double GRACE_VISUAL_MS = 70.0;

struct ExportedNote {
    int midi = 60;
    int tpc = 14;
    double startMs = 0.0;
    double endMs = 0.0;
    int staffIdx = 0;
    bool isGrace = false;
    bool hasBbox = false;
    int page = 0;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
};

struct ExportedMeasureLine {
    int measureNumber = 1;
    double ms = 0.0;
};

struct ExportedKeyChange {
    double ms = 0.0;
    int fifths = 0;
};

static bool fillNoteBbox(const Note* note,
                         const std::unordered_map<const Page*, int>& pageIndexMap,
                         ExportedNote& out)
{
    if (!note) {
        return false;
    }

    const EngravingItem* p = note->parentItem();
    const System* sys = nullptr;
    while (p) {
        if (p->isSystem()) {
            sys = toSystem(p);
            break;
        }
        p = p->parentItem();
    }
    if (!sys) {
        return false;
    }
    const Page* page = sys->page();
    if (!page) {
        return false;
    }
    auto it = pageIndexMap.find(page);
    if (it == pageIndexMap.end()) {
        return false;
    }

    const muse::RectF r = note->canvasBoundingRect().translated(-page->canvasPos());
    if (r.width() <= 0.0 || r.height() <= 0.0) {
        return false;
    }

    out.hasBbox = true;
    out.page = it->second;
    out.x = r.x();
    out.y = r.y();
    out.w = r.width();
    out.h = r.height();
    return true;
}

static void appendChordNotes(const mu::engraving::Chord* chord,
                             int staffIdx,
                             const RepeatList& rl,
                             size_t rsIdx,
                             int startUtick,
                             double startMs,
                             const std::unordered_map<const Page*, int>& pageIndexMap,
                             std::vector<ExportedNote>& notes,
                             double& maxEndMs,
                             double graceAfterAnchorMs = -1.0)
{
    if (!chord) {
        return;
    }

    const bool isGrace = chord->isGrace();
    const bool isGraceAfter = isGrace && chord->isGraceAfter();

    for (const Note* note : chord->notes()) {
        if (!note) {
            continue;
        }
        if (note->tieBack()) {
            continue;
        }

        const int midi = std::clamp(note->pitch(), PIANO_MIN_MIDI, PIANO_MAX_MIDI);
        double noteStartMs = startMs;
        double noteEndMs = startMs;

        if (isGraceAfter && graceAfterAnchorMs >= 0.0) {
            noteStartMs = graceAfterAnchorMs;
            noteEndMs = graceAfterAnchorMs + GRACE_VISUAL_MS;
        } else if (isGrace) {
            noteStartMs = std::max(0.0, startMs - GRACE_VISUAL_MS);
            noteEndMs = startMs;
        } else {
            int totalTicks = std::max(1, chord->actualTicks().ticks());
            std::unordered_set<const Note*> visited;
            visited.insert(note);

            size_t curRsIdx = rsIdx;
            const RepeatSegment* curRs = (curRsIdx < rl.size()) ? rl[curRsIdx] : nullptr;
            const Note* cur = note;

            while (cur && cur->tieFor() && cur->tieFor()->endNote()) {
                const Note* nextN = cur->tieFor()->endNote();
                if (!visited.insert(nextN).second) {
                    break;
                }
                const mu::engraving::Chord* nextChord = nextN->chord();
                if (!nextChord) {
                    break;
                }
                const int nextTick = nextChord->tick().ticks();
                if (curRs && (nextTick < curRs->tick || nextTick >= curRs->endTick())) {
                    // Only follow a tie across a RepeatSegment boundary when the next
                    // segment in playback order actually contains nextTick (contiguous repeat).
                    const size_t nextRsIdx = curRsIdx + 1;
                    const RepeatSegment* nextRs = (nextRsIdx < rl.size()) ? rl[nextRsIdx] : nullptr;
                    if (nextRs && nextTick >= nextRs->tick && nextTick < nextRs->endTick()) {
                        curRsIdx = nextRsIdx;
                        curRs = nextRs;
                    } else {
                        break;
                    }
                }
                totalTicks += std::max(0, nextChord->actualTicks().ticks());
                cur = nextN;
            }
            noteEndMs = rl.utick2utime(startUtick + totalTicks) * 1000.0;
            if (noteEndMs <= noteStartMs + 10.0) {
                noteEndMs = noteStartMs + 40.0;
            }
        }

        ExportedNote en;
        en.midi = midi;
        en.tpc = note->tpc();
        en.startMs = noteStartMs;
        en.endMs = noteEndMs;
        en.staffIdx = staffIdx;
        en.isGrace = isGrace;
        fillNoteBbox(note, pageIndexMap, en);
        notes.push_back(en);

        maxEndMs = std::max(maxEndMs, noteEndMs);
    }
}

static QString sanitizeFileName(const QString& raw)
{
    QString out = raw.trimmed();
    const QString invalid = QStringLiteral("\\/:*?\"<>|");
    for (const QChar& c : invalid) {
        out.replace(c, QLatin1Char('_'));
    }
    return out.isEmpty() ? QStringLiteral("score") : out;
}
} // namespace

void MsreExporter::exportInteractive(INotationPtr notation, project::INotationWritersRegister* writers)
{
    TRACEFUNC;

    if (!notation || !notation->elements()) {
        QMessageBox::warning(nullptr,
                             reTr("Export mobile package (.msre)", "Exportar paquete móvil (.msre)"),
                             reTr("No score is currently open.", "No hay ninguna partitura abierta."));
        return;
    }

    Score* originalScore = notation->elements()->msScore();
    if (!originalScore || originalScore->nstaves() == 0) {
        QMessageBox::warning(nullptr,
                             reTr("Export mobile package (.msre)", "Exportar paquete móvil (.msre)"),
                             reTr("The score has no staves to export.", "La partitura no contiene pentagramas para exportar."));
        return;
    }

    auto revalidateScore = [&]() -> Score* {
        if (!notation || !notation->elements()) {
            return nullptr;
        }
        Score* cur = notation->elements()->msScore();
        if (!cur || cur != originalScore || cur->nstaves() == 0) {
            return nullptr;
        }
        return cur;
    };

    Score* score = originalScore;

    if (!writers) {
        QMessageBox::warning(nullptr,
                             reTr("Export mobile package (.msre)", "Exportar paquete móvil (.msre)"),
                             reTr("Could not access MuseScore's exporter registry.", "No se pudo acceder al registro de exportadores de MuseScore."));
        return;
    }

    auto svgWriter = writers->writer("svg");
    if (!svgWriter) {
        QMessageBox::warning(nullptr,
                             reTr("Export mobile package (.msre)", "Exportar paquete móvil (.msre)"),
                             reTr("SVG exporter is unavailable.", "El exportador SVG no está disponible."));
        return;
    }

    QString title = score->metaTag(u"workTitle").toQString().trimmed();
    if (title.isEmpty()) {
        title = score->name().toQString().trimmed();
    }
    if (title.isEmpty()) {
        title = reTr("Untitled", "Sin título");
    }
    const QString composer = score->metaTag(u"composer").toQString().trimmed();

    const QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString defaultPath = QDir(defaultDir).filePath(sanitizeFileName(title) + QStringLiteral(".msre"));

    QString savePath = QFileDialog::getSaveFileName(
        nullptr,
        reTr("Export mobile package (.msre)", "Exportar paquete móvil (.msre)"),
        defaultPath,
        reTr("MuseScoreRE package (*.msre)", "Paquete MuseScoreRE (*.msre)"));

    if (savePath.isEmpty()) {
        return;
    }
    if (!savePath.endsWith(QStringLiteral(".msre"), Qt::CaseInsensitive)) {
        savePath += QStringLiteral(".msre");
    }

    score = revalidateScore();
    if (!score) {
        QMessageBox::warning(nullptr,
                             reTr("Export canceled", "Exportación cancelada"),
                             reTr("The score was closed or modified before starting the export.", "La partitura fue cerrada o modificada antes de iniciar la exportación."));
        return;
    }

    const QMessageBox::StandardButton audioChoice = QMessageBox::question(
        nullptr,
        reTr("Include audio", "Incluir audio"),
        reTr("Do you want to export and include the score OGG audio in the mobile package?\n\nRecommended for real-sound playback in MuseScoreRE Player (Android).",
             "¿Deseas exportar e incluir el audio OGG de la partitura en el paquete móvil?\n\nRecomendado para reproducir con sonido real en MuseScoreRE Player (Android)."),
        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
        QMessageBox::Yes);

    if (audioChoice == QMessageBox::Cancel) {
        return;
    }

    score = revalidateScore();
    if (!score) {
        QMessageBox::warning(nullptr,
                             reTr("Export canceled", "Exportación cancelada"),
                             reTr("The score was closed or modified before starting the export.", "La partitura fue cerrada o modificada antes de iniciar la exportación."));
        return;
    }

    struct TempFileGuard {
        QString path;
        ~TempFileGuard()
        {
            if (!path.isEmpty()) {
                QFile::remove(path);
            }
        }
    };

    bool includeAudio = (audioChoice == QMessageBox::Yes);
    TempFileGuard tempOggGuard;
    bool audioExported = false;

    if (includeAudio) {
        auto oggWriter = writers->writer("ogg");
        if (oggWriter) {
            QTemporaryFile tempOgg(QDir::tempPath() + QStringLiteral("/msre_audio_XXXXXX.ogg"));
            tempOgg.setAutoRemove(false);
            if (tempOgg.open()) {
                const QString tempOggPath = tempOgg.fileName();
                tempOgg.close();
                tempOggGuard.path = tempOggPath;

                muse::io::File outFile(tempOggPath);
                outFile.setMeta("file_path", tempOggPath.toStdString());
                project::INotationWriter::Options audioOpts;
                audioOpts[project::INotationWriter::OptionKey::WAIT_FOR_COMPLETION] = muse::Val(true);

                const muse::Ret audioRet = oggWriter->write(notation, outFile, audioOpts);
                if (audioRet && QFileInfo(tempOggPath).size() > 0) {
                    audioExported = true;
                } else {
                    if (!audioRet) {
                        LOGW() << "MsreExporter: OGG audio export failed: " << audioRet.toString();
                    }
                    QFile::remove(tempOggPath);
                    tempOggGuard.path.clear();
                }
            }
        }

        if (!audioExported) {
            const auto cont = QMessageBox::warning(
                nullptr,
                reTr("Audio unavailable", "Audio no disponible"),
                reTr("Could not export OGG audio. Continue creating the .msre package without audio?", "No se pudo exportar el audio OGG. ¿Deseas continuar creando el paquete .msre sin audio?"),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes);
            if (cont != QMessageBox::Yes) {
                return;
            }
        }
    }

    // Re-validate score pointer after OGG export / warning nested event loops.
    score = revalidateScore();
    if (!score) {
        QMessageBox::warning(nullptr,
                             reTr("Export canceled", "Exportación cancelada"),
                             reTr("The score was closed or modified during audio export.", "La partitura fue cerrada o modificada durante la exportación de audio."));
        return;
    }

    // Snapshot pages & build lookup map for note bboxes.
    const std::vector<Page*>& pages = score->pages();
    std::unordered_map<const Page*, int> pageIndexMap;
    pageIndexMap.reserve(pages.size());
    for (size_t i = 0; i < pages.size(); ++i) {
        pageIndexMap[pages[i]] = static_cast<int>(i);
    }

    // Detect active rounded-label scheme.
    bool scoreUsesEnglish = false;
    for (const Staff* staff : score->staves()) {
        const StaffType* st = staff ? staff->staffType(Fraction(0, 1)) : nullptr;
        if (st && st->noteHeadScheme() == NoteHeadScheme::HEAD_PITCHNAME_ROUNDED_SQUARE) {
            scoreUsesEnglish = true;
            break;
        }
    }

    // Collect notes, measure lines, and key changes across RepeatList.
    const RepeatList& rl = score->repeatList();
    const staff_idx_t nStaves = score->nstaves();
    const size_t nTracks = nStaves * VOICES;
    const Staff* topStaff = score->staff(0);

    std::vector<ExportedNote> notes;
    std::vector<ExportedMeasureLine> measureLines;
    std::vector<ExportedKeyChange> keyChanges;
    double maxEndMs = 0.0;

    for (size_t rsIdx = 0; rsIdx < rl.size(); ++rsIdx) {
        const RepeatSegment* rs = rl[rsIdx];
        if (!rs) {
            continue;
        }
        const int tickOffset = rs->utick - rs->tick;
        // Include trailing rests / final measure length in total duration to stay synced with audio.ogg.
        const double rsEndMs = rl.utick2utime(rs->utick + rs->len()) * 1000.0;
        maxEndMs = std::max(maxEndMs, rsEndMs);

        for (const Measure* m : rs->measureList()) {
            if (!m) {
                continue;
            }
            const int mUtick = m->tick().ticks() + tickOffset;
            const double mMs = rl.utick2utime(mUtick) * 1000.0;
            measureLines.push_back({ m->no() + 1, mMs });

            if (topStaff) {
                const int mKey = int(topStaff->key(m->tick()));
                if (keyChanges.empty() || keyChanges.back().fifths != mKey) {
                    keyChanges.push_back({ mMs, mKey });
                }
            }

            for (Segment* seg = m->first(SegmentType::ChordRest); seg; seg = seg->next(SegmentType::ChordRest)) {
                const int rawTick = seg->tick().ticks();
                const int startUtick = rawTick + tickOffset;
                const double startMs = rl.utick2utime(startUtick) * 1000.0;

                for (track_idx_t tr = 0; tr < nTracks; ++tr) {
                    EngravingItem* el = seg->element(tr);
                    if (!el || !el->isChord()) {
                        continue;
                    }
                    const Chord* chord = toChord(el);
                    const int staffIdx = static_cast<int>(tr / VOICES);
                    const double parentEndMs = rl.utick2utime(startUtick + std::max(1, chord->actualTicks().ticks())) * 1000.0;

                    for (const Chord* grace : chord->graceNotes()) {
                        const double graceAnchor = (grace && grace->isGraceAfter()) ? parentEndMs : -1.0;
                        appendChordNotes(grace, staffIdx, rl, rsIdx, startUtick, startMs, pageIndexMap, notes, maxEndMs, graceAnchor);
                    }
                    appendChordNotes(chord, staffIdx, rl, rsIdx, startUtick, startMs, pageIndexMap, notes, maxEndMs);
                }
            }
        }
    }

    std::sort(notes.begin(), notes.end(), [](const ExportedNote& a, const ExportedNote& b) {
        if (a.startMs != b.startMs) {
            return a.startMs < b.startMs;
        }
        return a.midi < b.midi;
    });
    std::sort(measureLines.begin(), measureLines.end(), [](const ExportedMeasureLine& a, const ExportedMeasureLine& b) {
        return a.ms < b.ms;
    });
    std::sort(keyChanges.begin(), keyChanges.end(), [](const ExportedKeyChange& a, const ExportedKeyChange& b) {
        return a.ms < b.ms;
    });

    // Build score.json
    QJsonArray notesArr;
    for (const ExportedNote& n : notes) {
        QJsonObject obj;
        obj[QStringLiteral("midi")] = n.midi;
        obj[QStringLiteral("tpc")] = n.tpc;
        obj[QStringLiteral("startMs")] = n.startMs;
        obj[QStringLiteral("endMs")] = n.endMs;
        obj[QStringLiteral("staffIdx")] = n.staffIdx;
        obj[QStringLiteral("isGrace")] = n.isGrace;
        if (n.hasBbox) {
            QJsonObject bbox;
            bbox[QStringLiteral("page")] = n.page;
            bbox[QStringLiteral("x")] = n.x;
            bbox[QStringLiteral("y")] = n.y;
            bbox[QStringLiteral("w")] = n.w;
            bbox[QStringLiteral("h")] = n.h;
            obj[QStringLiteral("bbox")] = bbox;
        }
        notesArr.append(obj);
    }

    QJsonArray measuresArr;
    for (const ExportedMeasureLine& ml : measureLines) {
        QJsonObject obj;
        obj[QStringLiteral("measureNumber")] = ml.measureNumber;
        obj[QStringLiteral("ms")] = ml.ms;
        measuresArr.append(obj);
    }

    QJsonArray keysArr;
    for (const ExportedKeyChange& kc : keyChanges) {
        QJsonObject obj;
        obj[QStringLiteral("ms")] = kc.ms;
        obj[QStringLiteral("fifths")] = kc.fifths;
        keysArr.append(obj);
    }

    QJsonObject scoreJson;
    scoreJson[QStringLiteral("scoreUsesEnglish")] = scoreUsesEnglish;
    scoreJson[QStringLiteral("notes")] = notesArr;
    scoreJson[QStringLiteral("measureLines")] = measuresArr;
    scoreJson[QStringLiteral("keyChanges")] = keysArr;

    // Build manifest.json before streaming pages directly into the ZIP.
    const size_t pageCount = pages.size();
    const LayoutMode lm = score->layoutMode();
    const QString layoutModeStr = (lm == LayoutMode::LINE || lm == LayoutMode::SYSTEM)
                                  ? QStringLiteral("continuous")
                                  : QStringLiteral("page");

    QJsonObject prefs;
    prefs[QStringLiteral("labelMode")] = 0;
    prefs[QStringLiteral("showRightHand")] = true;
    prefs[QStringLiteral("showLeftHand")] = true;
    prefs[QStringLiteral("full88Keys")] = false;
    prefs[QStringLiteral("showKeyLabels")] = false;
    prefs[QStringLiteral("highlightScoreNotes")] = false;
    prefs[QStringLiteral("particleEffect")] = 0;
    prefs[QStringLiteral("lookaheadSeconds")] = 2.8;

    QJsonObject manifest;
    manifest[QStringLiteral("formatVersion")] = 1;
    manifest[QStringLiteral("title")] = title;
    manifest[QStringLiteral("composer")] = composer;
    manifest[QStringLiteral("durationMs")] = maxEndMs;
    manifest[QStringLiteral("layoutMode")] = layoutModeStr;
    manifest[QStringLiteral("audioFile")] = audioExported ? QJsonValue(QStringLiteral("audio.ogg")) : QJsonValue(QJsonValue::Null);
    manifest[QStringLiteral("pageCount")] = static_cast<int>(pageCount);
    manifest[QStringLiteral("preferences")] = prefs;

    // Write ZIP package atomically to a sibling temp file, streaming each SVG page directly.
    const QString tempZipPath = savePath + QStringLiteral(".msre_tmp");
    QFile::remove(tempZipPath);

    bool svgFailed = false;
    size_t failedPage = 0;
    bool audioReadFailed = false;
    bool zipFailed = false;

    const bool wasPrinting = score->printing();
    const bool wasPdfPrinting = MScore::pdfPrinting;
    const bool wasSvgPrinting = MScore::svgPrinting;

    {
        muse::ZipWriter zip(tempZipPath);

        const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
        zip.addFile("manifest.json", muse::ByteArray::fromQByteArrayNoCopy(manifestBytes));

        const QByteArray scoreBytes = QJsonDocument(scoreJson).toJson(QJsonDocument::Compact);
        zip.addFile("score.json", muse::ByteArray::fromQByteArrayNoCopy(scoreBytes));

        for (size_t i = 0; i < pageCount; ++i) {
            muse::io::Buffer buf;
            buf.open(muse::io::IODevice::WriteOnly);

            project::INotationWriter::Options opts;
            opts[project::INotationWriter::OptionKey::PAGE_NUMBER] = muse::Val(static_cast<int>(i));
            opts[project::INotationWriter::OptionKey::TRANSPARENT_BACKGROUND] = muse::Val(false);

            const muse::Ret svgRet = svgWriter->write(notation, buf, opts);
            buf.close();

            if (!svgRet || buf.data().empty()) {
                svgFailed = true;
                failedPage = i + 1;
                break;
            }

            const std::string entryName = "score_page_" + std::to_string(i) + ".svg";
            zip.addFile(entryName, buf.data());
        }

        if (!svgFailed && audioExported) {
            muse::ByteArray audioData;
            if (muse::io::File::readFile(tempOggGuard.path, audioData) && !audioData.empty()) {
                zip.addFile("audio.ogg", audioData);
            } else {
                audioReadFailed = true;
            }
        }

        zip.close();
        zipFailed = zip.hasError();
    }

    score->setPrinting(wasPrinting);
    MScore::pdfPrinting = wasPdfPrinting;
    MScore::svgPrinting = wasSvgPrinting;

    if (svgFailed) {
        QFile::remove(tempZipPath);
        QMessageBox::critical(
            nullptr,
            reTr("Export error", "Error al exportar"),
            reTr("Could not render page %1 as SVG.", "No se pudo renderizar la página %1 en formato SVG.").arg(failedPage));
        return;
    }

    if (zipFailed || audioReadFailed) {
        QFile::remove(tempZipPath);
        QMessageBox::critical(
            nullptr,
            reTr("Export error", "Error al exportar"),
            reTr("Could not save .msre file to:\n%1", "No se pudo guardar el archivo .msre en:\n%1").arg(savePath));
        return;
    }

    bool replaced = false;
#ifdef Q_OS_WIN
    replaced = MoveFileExW(
        reinterpret_cast<const wchar_t*>(tempZipPath.utf16()),
        reinterpret_cast<const wchar_t*>(savePath.utf16()),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (QFile::exists(savePath)) {
        QFile::remove(savePath);
    }
    replaced = QFile::rename(tempZipPath, savePath);
#endif

    if (!replaced) {
        QFile::remove(tempZipPath);
        QMessageBox::critical(
            nullptr,
            reTr("Export error", "Error al exportar"),
            reTr("Could not finalize .msre file at:\n%1", "No se pudo finalizar el archivo .msre en:\n%1").arg(savePath));
        return;
    }

    QMessageBox::information(
        nullptr,
        reTr("Export complete", "Exportación completada"),
        reTr("Mobile package exported successfully:\n%1\n\nSVG pages: %2\nNotes: %3\nOGG audio: %4", "Paquete móvil exportado correctamente:\n%1\n\nPáginas SVG: %2\nNotas: %3\nAudio OGG: %4")
        .arg(savePath)
        .arg(pageCount)
        .arg(notes.size())
        .arg(audioExported ? reTr("Included", "Incluido") : reTr("Not included", "No incluido")));
}
