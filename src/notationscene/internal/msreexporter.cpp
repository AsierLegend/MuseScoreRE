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

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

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

static void appendChordNotes(const Chord* chord,
                             int staffIdx,
                             const RepeatList& rl,
                             int startUtick,
                             double startMs,
                             const std::unordered_map<const Page*, int>& pageIndexMap,
                             std::vector<ExportedNote>& notes,
                             double& maxEndMs)
{
    if (!chord) {
        return;
    }

    const bool isGrace = chord->isGrace();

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
                             QObject::tr("Exportar paquete móvil (.msre)"),
                             QObject::tr("No hay ninguna partitura abierta."));
        return;
    }

    Score* score = notation->elements()->msScore();
    if (!score || score->nstaves() == 0) {
        QMessageBox::warning(nullptr,
                             QObject::tr("Exportar paquete móvil (.msre)"),
                             QObject::tr("La partitura no contiene pentagramas para exportar."));
        return;
    }

    if (!writers) {
        QMessageBox::warning(nullptr,
                             QObject::tr("Exportar paquete móvil (.msre)"),
                             QObject::tr("No se pudo acceder al registro de exportadores de MuseScore."));
        return;
    }

    auto svgWriter = writers->writer("svg");
    if (!svgWriter) {
        QMessageBox::warning(nullptr,
                             QObject::tr("Exportar paquete móvil (.msre)"),
                             QObject::tr("El exportador SVG no está disponible."));
        return;
    }

    QString title = score->metaTag(u"workTitle").toQString().trimmed();
    if (title.isEmpty()) {
        title = score->name().toQString().trimmed();
    }
    if (title.isEmpty()) {
        title = QObject::tr("Sin título");
    }
    const QString composer = score->metaTag(u"composer").toQString().trimmed();

    const QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString defaultPath = QDir(defaultDir).filePath(sanitizeFileName(title) + QStringLiteral(".msre"));

    QString savePath = QFileDialog::getSaveFileName(
        nullptr,
        QObject::tr("Exportar paquete móvil (.msre)"),
        defaultPath,
        QObject::tr("Paquete MuseScoreRE (*.msre)"));

    if (savePath.isEmpty()) {
        return;
    }
    if (!savePath.endsWith(QStringLiteral(".msre"), Qt::CaseInsensitive)) {
        savePath += QStringLiteral(".msre");
    }

    const QMessageBox::StandardButton audioChoice = QMessageBox::question(
        nullptr,
        QObject::tr("Incluir audio"),
        QObject::tr("¿Deseas exportar e incluir el audio OGG de la partitura en el paquete móvil?\n\n"
                    "Recomendado para reproducir con sonido real en MuseScoreRE Player (Android)."),
        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
        QMessageBox::Yes);

    if (audioChoice == QMessageBox::Cancel) {
        return;
    }

    bool includeAudio = (audioChoice == QMessageBox::Yes);
    muse::ByteArray audioData;
    bool audioExported = false;

    if (includeAudio) {
        auto oggWriter = writers->writer("ogg");
        if (oggWriter) {
            QTemporaryFile tempOgg(QDir::tempPath() + QStringLiteral("/msre_audio_XXXXXX.ogg"));
            tempOgg.setAutoRemove(false);
            if (tempOgg.open()) {
                const QString tempOggPath = tempOgg.fileName();
                tempOgg.close();

                muse::io::File outFile(tempOggPath);
                outFile.setMeta("file_path", tempOggPath.toStdString());
                project::INotationWriter::Options audioOpts;
                audioOpts[project::INotationWriter::OptionKey::WAIT_FOR_COMPLETION] = muse::Val(true);

                const muse::Ret audioRet = oggWriter->write(notation, outFile, audioOpts);
                if (audioRet) {
                    if (muse::io::File::readFile(tempOggPath, audioData) && !audioData.empty()) {
                        audioExported = true;
                    }
                } else {
                    LOGW() << "MsreExporter: OGG audio export failed: " << audioRet.toString();
                }

                QFile::remove(tempOggPath);
            }
        }

        if (!audioExported) {
            const auto cont = QMessageBox::warning(
                nullptr,
                QObject::tr("Audio no disponible"),
                QObject::tr("No se pudo exportar el audio OGG. ¿Deseas continuar creando el paquete .msre sin audio?"),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes);
            if (cont != QMessageBox::Yes) {
                return;
            }
        }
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

                    for (const Chord* grace : chord->graceNotes()) {
                        appendChordNotes(grace, staffIdx, rl, startUtick, startMs, pageIndexMap, notes, maxEndMs);
                    }
                    appendChordNotes(chord, staffIdx, rl, startUtick, startMs, pageIndexMap, notes, maxEndMs);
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

    // Render SVG pages natively via MuseScore's SvgWriter (restoring printing flags afterwards).
    const bool wasPrinting = score->printing();
    const bool wasPdfPrinting = MScore::pdfPrinting;
    const bool wasSvgPrinting = MScore::svgPrinting;

    std::vector<muse::ByteArray> pageSvgs;
    pageSvgs.reserve(pages.size());

    for (size_t i = 0; i < pages.size(); ++i) {
        muse::io::Buffer buf;
        buf.open(muse::io::IODevice::WriteOnly);

        project::INotationWriter::Options opts;
        opts[project::INotationWriter::OptionKey::PAGE_NUMBER] = muse::Val(static_cast<int>(i));
        opts[project::INotationWriter::OptionKey::TRANSPARENT_BACKGROUND] = muse::Val(false);

        const muse::Ret svgRet = svgWriter->write(notation, buf, opts);
        buf.close();

        if (!svgRet || buf.data().empty()) {
            score->setPrinting(wasPrinting);
            MScore::pdfPrinting = wasPdfPrinting;
            MScore::svgPrinting = wasSvgPrinting;

            QMessageBox::critical(
                nullptr,
                QObject::tr("Error al exportar"),
                QObject::tr("No se pudo renderizar la página %1 en formato SVG.").arg(i + 1));
            return;
        }

        pageSvgs.push_back(buf.data());
    }

    score->setPrinting(wasPrinting);
    MScore::pdfPrinting = wasPdfPrinting;
    MScore::svgPrinting = wasSvgPrinting;

    // Build manifest.json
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
    manifest[QStringLiteral("pageCount")] = static_cast<int>(pageSvgs.size());
    manifest[QStringLiteral("preferences")] = prefs;

    // Write ZIP package.
    muse::ZipWriter zip(savePath);

    const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
    zip.addFile("manifest.json", muse::ByteArray::fromQByteArrayNoCopy(manifestBytes));

    const QByteArray scoreBytes = QJsonDocument(scoreJson).toJson(QJsonDocument::Compact);
    zip.addFile("score.json", muse::ByteArray::fromQByteArrayNoCopy(scoreBytes));

    for (size_t i = 0; i < pageSvgs.size(); ++i) {
        const std::string entryName = "score_page_" + std::to_string(i) + ".svg";
        zip.addFile(entryName, pageSvgs[i]);
    }

    if (audioExported) {
        zip.addFile("audio.ogg", audioData);
    }

    zip.close();

    if (zip.hasError()) {
        QMessageBox::critical(
            nullptr,
            QObject::tr("Error al exportar"),
            QObject::tr("No se pudo guardar el archivo .msre en:\n%1").arg(savePath));
        return;
    }

    QMessageBox::information(
        nullptr,
        QObject::tr("Exportación completada"),
        QObject::tr("Paquete móvil exportado correctamente:\n%1\n\nPáginas SVG: %2\nNotas: %3\nAudio OGG: %4")
        .arg(savePath)
        .arg(pageSvgs.size())
        .arg(notes.size())
        .arg(audioExported ? QObject::tr("Incluido") : QObject::tr("No incluido")));
}
