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
#include "chordpredictor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "../dom/chord.h"
#include "../dom/factory.h"
#include "../dom/harmony.h"
#include "../dom/measure.h"
#include "../dom/note.h"
#include "../dom/pitchspelling.h"
#include "../dom/score.h"
#include "../dom/segment.h"
#include "../dom/staff.h"
#include "../dom/stafftext.h"
#include "../dom/stafftype.h"
#include "../rendering/score/harmonylayout.h"
#include "../rendering/score/layoutcontext.h"
#include "../types/constants.h"
#include "../types/types.h"

namespace mu::engraving {
namespace {
struct ChordTemplate {
    const char16_t* suffix = u"";
    int intervals[4] = { 0, -1, -1, -1 };
    int count = 0;
    double parsimonyPenalty = 0.0;
};

enum TmplIdx : int {
    TMPL_MAJ    = 0,  // ""        {0,4,7}     3
    TMPL_MIN    = 1,  // "m"       {0,3,7}     3
    TMPL_DIM    = 2,  // "dim"     {0,3,6}     3
    TMPL_AUG    = 3,  // "aug"     {0,4,8}     3
    TMPL_SUS2   = 4,  // "sus2"    {0,2,7}     3
    TMPL_SUS4   = 5,  // "sus4"    {0,5,7}     3
    TMPL_DOM7   = 6,  // "7"       {0,4,7,10}  4
    TMPL_MAJ7   = 7,  // "maj7"    {0,4,7,11}  4
    TMPL_MIN7   = 8,  // "m7"      {0,3,7,10}  4
    TMPL_M7B5   = 9,  // "m7b5"    {0,3,6,10}  4
    TMPL_DIM7   = 10, // "dim7"    {0,3,6,9}   4
    TMPL_MAJ6   = 11, // "6"       {0,4,7,9}   4
    TMPL_AUG7   = 12, // "+7"      {0,4,8,10}  4
    TMPL_MMAJ7  = 13, // "m(maj7)" {0,3,7,11}  4
    TMPL_MIN6   = 14, // "m6"      {0,3,7,9}   4
    TMPL_7SUS4  = 15, // "7sus4"   {0,5,7,10}  4
    TMPL_7B5    = 16, // "7b5"     {0,4,6,10}  4
};

static constexpr ChordTemplate CHORD_TEMPLATES[] = {
    { u"",        { 0, 4, 7, -1 }, 3, 0.00 }, // TMPL_MAJ
    { u"m",       { 0, 3, 7, -1 }, 3, 0.00 }, // TMPL_MIN
    { u"dim",     { 0, 3, 6, -1 }, 3, 0.25 }, // TMPL_DIM
    { u"aug",     { 0, 4, 8, -1 }, 3, 0.35 }, // TMPL_AUG
    { u"sus2",    { 0, 2, 7, -1 }, 3, 0.65 }, // TMPL_SUS2
    { u"sus4",    { 0, 5, 7, -1 }, 3, 0.50 }, // TMPL_SUS4
    { u"7",       { 0, 4, 7, 10 }, 4, 0.16 }, // TMPL_DOM7
    { u"maj7",    { 0, 4, 7, 11 }, 4, 0.20 }, // TMPL_MAJ7
    { u"m7",      { 0, 3, 7, 10 }, 4, 0.18 }, // TMPL_MIN7
    { u"m7b5",    { 0, 3, 6, 10 }, 4, 0.32 }, // TMPL_M7B5
    { u"dim7",    { 0, 3, 6, 9  }, 4, 0.32 }, // TMPL_DIM7
    { u"6",       { 0, 4, 7, 9  }, 4, 0.30 }, // TMPL_MAJ6
    { u"+7",      { 0, 4, 8, 10 }, 4, 0.34 }, // TMPL_AUG7
    { u"m(maj7)", { 0, 3, 7, 11 }, 4, 0.38 }, // TMPL_MMAJ7
    { u"m6",      { 0, 3, 7, 9  }, 4, 0.34 }, // TMPL_MIN6
    { u"7sus4",   { 0, 5, 7, 10 }, 4, 0.36 }, // TMPL_7SUS4
    { u"7b5",     { 0, 4, 6, 10 }, 4, 0.40 }, // TMPL_7B5
};

static constexpr size_t NUM_TEMPLATES = sizeof(CHORD_TEMPLATES) / sizeof(CHORD_TEMPLATES[0]);

// =========================================================================
// Centralized Harmonic Model Parameters (single source of truth)
// =========================================================================

struct HarmonicModelParams {
    // Evidence weighting
    double shortPassingMaxBeats     = 0.25;  // <= 16th/eighth passing cutoff
    double shortPassingMult         = 0.35;  // brief off-beat attenuation
    double windowOnsetBonus         = 1.35;  // notes starting in first 25% of window
    double bassStaffMult            = 1.45;  // lower staff weighting
    int    lowRegisterMaxMidi       = 55;    // extra bass-anchor ceiling (G3)
    double lowRegisterBonus         = 1.25;  // extra weight for midi <= 55

    // Compatibility & extensions
    double nonChordPenalty          = 0.85;  // full non-chord tone penalty
    double extPenalty               = 0.08;  // upper-register 9th/11th/13th soft penalty
    double bassRootBonus            = 0.45;  // * avgWeight when fresh bass == root
    double bassChordToneBonus       = 0.14;  // * avgWeight when fresh bass in chord
    double seventhMinWeightRatio    = 0.08;  // soft threshold (prefer penalty over cliff)
    double missingSeventhPenalty    = 0.90;  // * avgWeight if 7th absent/too weak
    double sparseChordPenalty       = 1.40;  // * avgWeight when only 2 distinct chord tones

    // 4-factor composite confidence in [0, 1]
    double confWeightMargin         = 0.30;  // best vs 2nd-best margin
    double confWeightFit            = 0.30;  // absolute fit (1 - nonChordRatio/max)
    double confWeightDensity        = 0.20;  // weighted evidence density
    double confWeightBassCons       = 0.20;  // bass vs upper voice consistency
    double maxNonChordRatioFullFit  = 0.45;  // ratio where fFit reaches 0
    double refEvidenceWeight        = 1.80;  // weight where fDensity reaches 1
    double noChordConfThreshold     = 0.48;  // below this, NO_CHORD becomes competitive
    double minEvidenceWeight        = 0.08;  // silence/empty window cutoff
    int    minSimultaneousPcs       = 3;     // vertical polyphony floor (unless LH arpeggiates >=3 PCs)
    int    maxHoldWindows           = 2;     // bounded continuity decay cap

    // Bass & inversion tuning (moved from hardcoded literals)
    double rootPosMaj6Bonus         = 0.22;  // * avgWeight tie-break for root-pos maj / maj6 / m6
    double maj6SixthInBassPenalty   = 0.45;  // * avgWeight penalty for C6/A vs Am7
    double firstInvBassBonusRatio   = 0.72;  // * bassRootBonus credit for 1st inversion
    double minStableBassShare       = 0.50;  // bass PC share of bassTotalWeight to emit slash chord
    bool   includeInversions        = false; // default off; UI checkbox & explicit CLI flag control slash chords

    // Chord Viterbi transition costs (scaled consistently by avgScale[wi])
    double changeBaseCost           = 0.55;  // * avgWindowScale; genuine change easily wins
    double qualityChangeCost        = 0.10;  // same root, different quality
    double lineClichePenalty        = 0.45;  // discourage splitting line cliches / chromatic neighbor tones
    double metricStrongMidCost      = 0.16;  // changing on mid-bar primary accent
    double metricWeakCost           = 0.38;  // changing on weak subdivision
    double bassModerateCost         = 0.06;  // 3..7 semitones
    double bassLeapCost             = 0.14;  // > 7 semitones
    double fifthRelationBonus       = 0.10;  // mild circle-of-fifths pull (never forces V-I)
    double toNoChordCost            = 0.25;  // dropping to NO_CHORD (0.0 on rest/boundary)
    double fromNoChordCost          = 0.15;  // entering chord from NO_CHORD
    double holdDecayPerWindow       = 0.35;  // cost added per consecutive low-conf hold
    int    courtesyRemindMeasures   = 0;     // 0 = never repeat unchanged chords (beat-1 reminder after N bars if > 0)
};

static constexpr HarmonicModelParams HARMONIC_PARAMS {};
static constexpr int NO_CHORD_STATE = 0;
static constexpr int NUM_CHORD_STATES = 1 + 12 * int(NUM_TEMPLATES); // 0 = NO_CHORD, 1..204 = (rootPc, tmplIdx)

static std::filesystem::path chordParamsFilePath()
{
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(buf).parent_path() / L"chord_params.json";
    }
#endif
    return std::filesystem::path("chord_params.json");
}

static void writeDefaultHarmonicParams(const std::filesystem::path& path, const HarmonicModelParams& p)
{
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        return;
    }
    out << std::fixed << std::setprecision(4);
    out << "{\n";
    out << "  \"shortPassingMaxBeats\": " << p.shortPassingMaxBeats << ",\n";
    out << "  \"shortPassingMult\": " << p.shortPassingMult << ",\n";
    out << "  \"windowOnsetBonus\": " << p.windowOnsetBonus << ",\n";
    out << "  \"bassStaffMult\": " << p.bassStaffMult << ",\n";
    out << "  \"lowRegisterMaxMidi\": " << p.lowRegisterMaxMidi << ",\n";
    out << "  \"lowRegisterBonus\": " << p.lowRegisterBonus << ",\n";
    out << "  \"nonChordPenalty\": " << p.nonChordPenalty << ",\n";
    out << "  \"extPenalty\": " << p.extPenalty << ",\n";
    out << "  \"bassRootBonus\": " << p.bassRootBonus << ",\n";
    out << "  \"bassChordToneBonus\": " << p.bassChordToneBonus << ",\n";
    out << "  \"seventhMinWeightRatio\": " << p.seventhMinWeightRatio << ",\n";
    out << "  \"missingSeventhPenalty\": " << p.missingSeventhPenalty << ",\n";
    out << "  \"sparseChordPenalty\": " << p.sparseChordPenalty << ",\n";
    out << "  \"confWeightMargin\": " << p.confWeightMargin << ",\n";
    out << "  \"confWeightFit\": " << p.confWeightFit << ",\n";
    out << "  \"confWeightDensity\": " << p.confWeightDensity << ",\n";
    out << "  \"confWeightBassCons\": " << p.confWeightBassCons << ",\n";
    out << "  \"maxNonChordRatioFullFit\": " << p.maxNonChordRatioFullFit << ",\n";
    out << "  \"refEvidenceWeight\": " << p.refEvidenceWeight << ",\n";
    out << "  \"noChordConfThreshold\": " << p.noChordConfThreshold << ",\n";
    out << "  \"minEvidenceWeight\": " << p.minEvidenceWeight << ",\n";
    out << "  \"minSimultaneousPcs\": " << p.minSimultaneousPcs << ",\n";
    out << "  \"maxHoldWindows\": " << p.maxHoldWindows << ",\n";
    out << "  \"rootPosMaj6Bonus\": " << p.rootPosMaj6Bonus << ",\n";
    out << "  \"maj6SixthInBassPenalty\": " << p.maj6SixthInBassPenalty << ",\n";
    out << "  \"firstInvBassBonusRatio\": " << p.firstInvBassBonusRatio << ",\n";
    out << "  \"minStableBassShare\": " << p.minStableBassShare << ",\n";
    out << "  \"includeInversions\": " << (p.includeInversions ? "true" : "false") << ",\n";
    out << "  \"changeBaseCost\": " << p.changeBaseCost << ",\n";
    out << "  \"qualityChangeCost\": " << p.qualityChangeCost << ",\n";
    out << "  \"lineClichePenalty\": " << p.lineClichePenalty << ",\n";
    out << "  \"metricStrongMidCost\": " << p.metricStrongMidCost << ",\n";
    out << "  \"metricWeakCost\": " << p.metricWeakCost << ",\n";
    out << "  \"bassModerateCost\": " << p.bassModerateCost << ",\n";
    out << "  \"bassLeapCost\": " << p.bassLeapCost << ",\n";
    out << "  \"fifthRelationBonus\": " << p.fifthRelationBonus << ",\n";
    out << "  \"toNoChordCost\": " << p.toNoChordCost << ",\n";
    out << "  \"fromNoChordCost\": " << p.fromNoChordCost << ",\n";
    out << "  \"holdDecayPerWindow\": " << p.holdDecayPerWindow << ",\n";
    out << "  \"courtesyRemindMeasures\": " << p.courtesyRemindMeasures << "\n";
    out << "}\n";
}

static HarmonicModelParams loadOrCreateHarmonicParams()
{
    HarmonicModelParams p = HARMONIC_PARAMS;
    const std::filesystem::path path = chordParamsFilePath();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        writeDefaultHarmonicParams(path, p);
        return p;
    }

    std::ifstream in(path);
    if (!in.is_open()) {
        return p;
    }

    std::string line;
    while (std::getline(in, line)) {
        // Strip // comments
        const size_t commentPos = line.find("//");
        if (commentPos != std::string::npos) {
            line.erase(commentPos);
        }
        const size_t q1 = line.find('"');
        if (q1 == std::string::npos) {
            continue;
        }
        const size_t q2 = line.find('"', q1 + 1);
        if (q2 == std::string::npos) {
            continue;
        }
        const size_t colon = line.find(':', q2 + 1);
        if (colon == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(q1 + 1, q2 - q1 - 1);
        std::string valStr = line.substr(colon + 1);
        // Trim whitespace and trailing comma/brace
        const size_t vStart = valStr.find_first_not_of(" \t\r\n");
        if (vStart == std::string::npos) {
            continue;
        }
        const size_t vEnd = valStr.find_first_of(" \t\r\n,}", vStart);
        valStr = valStr.substr(vStart, (vEnd == std::string::npos) ? std::string::npos : (vEnd - vStart));
        if (valStr.empty()) {
            continue;
        }

        try {
            if (key == "includeInversions") {
                p.includeInversions = (valStr == "true" || valStr == "1");
                continue;
            }
            const double dv = std::stod(valStr);
            const int iv = std::stoi(valStr);
            if (key == "shortPassingMaxBeats") { p.shortPassingMaxBeats = dv; }
            else if (key == "shortPassingMult") { p.shortPassingMult = dv; }
            else if (key == "windowOnsetBonus") { p.windowOnsetBonus = dv; }
            else if (key == "bassStaffMult") { p.bassStaffMult = dv; }
            else if (key == "lowRegisterMaxMidi") { p.lowRegisterMaxMidi = iv; }
            else if (key == "lowRegisterBonus") { p.lowRegisterBonus = dv; }
            else if (key == "nonChordPenalty") { p.nonChordPenalty = dv; }
            else if (key == "extPenalty") { p.extPenalty = dv; }
            else if (key == "bassRootBonus") { p.bassRootBonus = dv; }
            else if (key == "bassChordToneBonus") { p.bassChordToneBonus = dv; }
            else if (key == "seventhMinWeightRatio") { p.seventhMinWeightRatio = dv; }
            else if (key == "missingSeventhPenalty") { p.missingSeventhPenalty = dv; }
            else if (key == "sparseChordPenalty") { p.sparseChordPenalty = dv; }
            else if (key == "confWeightMargin") { p.confWeightMargin = dv; }
            else if (key == "confWeightFit") { p.confWeightFit = dv; }
            else if (key == "confWeightDensity") { p.confWeightDensity = dv; }
            else if (key == "confWeightBassCons") { p.confWeightBassCons = dv; }
            else if (key == "maxNonChordRatioFullFit") { p.maxNonChordRatioFullFit = dv; }
            else if (key == "refEvidenceWeight") { p.refEvidenceWeight = dv; }
            else if (key == "noChordConfThreshold") { p.noChordConfThreshold = dv; }
            else if (key == "minEvidenceWeight") { p.minEvidenceWeight = dv; }
            else if (key == "minSimultaneousPcs") { p.minSimultaneousPcs = iv; }
            else if (key == "maxHoldWindows") { p.maxHoldWindows = iv; }
            else if (key == "rootPosMaj6Bonus") { p.rootPosMaj6Bonus = dv; }
            else if (key == "maj6SixthInBassPenalty") { p.maj6SixthInBassPenalty = dv; }
            else if (key == "firstInvBassBonusRatio") { p.firstInvBassBonusRatio = dv; }
            else if (key == "minStableBassShare") { p.minStableBassShare = dv; }
            else if (key == "changeBaseCost") { p.changeBaseCost = dv; }
            else if (key == "qualityChangeCost") { p.qualityChangeCost = dv; }
            else if (key == "lineClichePenalty") { p.lineClichePenalty = dv; }
            else if (key == "metricStrongMidCost") { p.metricStrongMidCost = dv; }
            else if (key == "metricWeakCost") { p.metricWeakCost = dv; }
            else if (key == "bassModerateCost") { p.bassModerateCost = dv; }
            else if (key == "bassLeapCost") { p.bassLeapCost = dv; }
            else if (key == "fifthRelationBonus") { p.fifthRelationBonus = dv; }
            else if (key == "toNoChordCost") { p.toNoChordCost = dv; }
            else if (key == "fromNoChordCost") { p.fromNoChordCost = dv; }
            else if (key == "holdDecayPerWindow") { p.holdDecayPerWindow = dv; }
            else if (key == "courtesyRemindMeasures") { p.courtesyRemindMeasures = iv; }
        } catch (...) {
            // Ignore malformed values gracefully.
        }
    }
    return p;
}

struct NoteSpan {
    int startTick = 0;
    int endTick = 0;
    int pitch = 0;
    int tpc = Tpc::TPC_INVALID;
    staff_idx_t staffIdx = 0;
    bool isBassStaff = false;
};

struct NoteEvidence {
    int midiPitch = 0;
    int tpc = Tpc::TPC_INVALID;
    staff_idx_t staffIdx = 0;
    bool isBassStaff = false;
    int startTick = 0;
    int endTick = 0;
    int overlapTicks = 0;
    double onsetBeatFraction = 0.0;
    double metricWeight = 1.0;
    bool isSustained = false;
    double fullDurationBeats = 0.0;
};

struct AnalysisWindow {
    Measure* measure = nullptr;
    Fraction startTick;
    Fraction endTick;
    bool isMeasureStart = false;
    double metricStrength = 1.0;
    bool hasSectionBoundary = false;
};

struct DetectedChord {
    int rootPc = -1;
    int templateIdx = -1;
    int rootTpc = Tpc::TPC_INVALID;
    int bassTpc = Tpc::TPC_INVALID;
    uint16_t pcMask = 0;
    int anchorTick = -1;
    double score = -1e9;
    double confidence = 0.0;
    bool valid = false;
};

static int mod12(int x)
{
    int r = x % 12;
    return r < 0 ? r + 12 : r;
}

static int preferredTpcForPitchClass(int pc, Key key,
                                     const std::array<std::array<double, 35>, 12>& tpcWeights,
                                     int chromaticDir = 0)
{
    static constexpr int FLAT_TPC[12] = {
        Tpc::TPC_C, Tpc::TPC_D_B, Tpc::TPC_D, Tpc::TPC_E_B, Tpc::TPC_E, Tpc::TPC_F,
        Tpc::TPC_G_B, Tpc::TPC_G, Tpc::TPC_A_B, Tpc::TPC_A, Tpc::TPC_B_B, Tpc::TPC_B
    };
    static constexpr int SHARP_TPC[12] = {
        Tpc::TPC_C, Tpc::TPC_C_S, Tpc::TPC_D, Tpc::TPC_D_S, Tpc::TPC_E, Tpc::TPC_F,
        Tpc::TPC_F_S, Tpc::TPC_G, Tpc::TPC_G_S, Tpc::TPC_A, Tpc::TPC_A_S, Tpc::TPC_B
    };
    static constexpr int NEUTRAL_TPC[12] = {
        Tpc::TPC_C, Tpc::TPC_C_S, Tpc::TPC_D, Tpc::TPC_E_B, Tpc::TPC_E, Tpc::TPC_F,
        Tpc::TPC_F_S, Tpc::TPC_G, Tpc::TPC_A_B, Tpc::TPC_A, Tpc::TPC_B_B, Tpc::TPC_B
    };

    const int p = mod12(pc);
    const int k = (key == Key::INVALID) ? 0 : int(key);

    // Prefer actual score TPC evidence across ALL keys (not just C major / A minor),
    // rejecting double-accidentals so e.g. F# in Bb major (D7) stays F# instead of Gb.
    int bestTpc = Tpc::TPC_INVALID;
    double bestW = 0.0;
    double totalW = 0.0;
    for (int i = 0; i < 35; ++i) {
        const int candTpc = i + Tpc::TPC_MIN;
        if (!tpcIsValid(candTpc)) {
            continue;
        }
        const double w = tpcWeights[p][i];
        totalW += w;
        if (w > bestW && std::abs(int(tpc2alter(candTpc))) <= 1) {
            bestW = w;
            bestTpc = candTpc;
        }
    }
    if (bestTpc != Tpc::TPC_INVALID && bestW > 0.01 && (totalW <= 0.0 || bestW >= 0.55 * totalW)) {
        return bestTpc;
    }

    // Fallback when score TPCs are absent/tied: key signature, then Musihacks APENDICE p.38
    // chromatic direction rule (ascending -> '#', descending -> 'b').
    if (k < 0) {
        return FLAT_TPC[p];
    }
    if (k > 0) {
        return SHARP_TPC[p];
    }
    if (chromaticDir > 0) {
        return SHARP_TPC[p];
    }
    if (chromaticDir < 0) {
        return FLAT_TPC[p];
    }
    return (bestTpc != Tpc::TPC_INVALID) ? bestTpc : NEUTRAL_TPC[p];
}

static bool containsPitchClass(const ChordTemplate& tmpl, int rootPc, int targetPc)
{
    const int rel = mod12(targetPc - rootPc);
    for (int i = 0; i < tmpl.count; ++i) {
        if (tmpl.intervals[i] == rel) {
            return true;
        }
    }
    return false;
}

static NoteSpellingType detectTargetSpelling(const Score* score)
{
    if (!score) {
        return NoteSpellingType::SOLFEGGIO;
    }
    for (const Staff* staff : score->staves()) {
        const StaffType* st = staff ? staff->staffType(Fraction(0, 1)) : nullptr;
        if (st && st->noteHeadScheme() == NoteHeadScheme::HEAD_PITCHNAME_ROUNDED_SQUARE) {
            return NoteSpellingType::STANDARD;
        }
    }
    return NoteSpellingType::SOLFEGGIO;
}

/// Dynamic metric subdivision algorithmically derived from ANY TimeSig(num, den).
/// Zero hardcoded meter list: works on 2/4, 3/4, 4/4, 6/8, 9/8, 12/8, 5/4, 7/8, 11/8, etc.
static std::vector<AnalysisWindow> buildWindows(Measure* m)
{
    std::vector<AnalysisWindow> out;
    if (!m) {
        return out;
    }

    const Fraction mStart = m->tick();
    const Fraction mLen = m->ticks();
    if (mLen <= Fraction(0, 1)) {
        return out;
    }

    const Fraction ts = m->timesig();
    const int num = std::max(1, ts.numerator());
    const int den = std::max(1, ts.denominator());
    const int fullBarTicks = std::max(1, (Constants::DIVISION * 4 * num) / den);
    const int beatTicks = std::max(1, (Constants::DIVISION * 4) / den);

    // Handle irregular/pickup (anacrusis) measures shorter than a full bar without
    // over-splitting them across the full meter's {2,2} groups.
    if (mLen.ticks() < fullBarTicks - 2) {
        const int approxBeats = (mLen.ticks() + beatTicks / 2) / beatTicks;
        if (approxBeats <= 2) {
            AnalysisWindow w;
            w.measure = m;
            w.startTick = mStart;
            w.endTick = mStart + mLen;
            w.isMeasureStart = true;
            w.metricStrength = 0.85;
            out.push_back(w);
            return out;
        }
        const int nSegs = std::max(1, approxBeats);
        for (int i = 0; i < nSegs; ++i) {
            AnalysisWindow w;
            w.measure = m;
            w.startTick = mStart + (mLen * i) / nSegs;
            w.endTick = (i + 1 == nSegs) ? (mStart + mLen) : (mStart + (mLen * (i + 1)) / nSegs);
            w.isMeasureStart = (i == 0);
            w.metricStrength = (i == 0) ? 1.00 : 0.72;
            out.push_back(w);
        }
        return out;
    }

    // Partition numerator into metric groups (sizes in numerator units).
    std::vector<int> groups;
    if (num > 3 && num % 3 == 0 && den >= 8) {
        // Compound meter: 6/8 -> 3+3, 9/8 -> 3+3+3, 12/8 -> 3+3+3+3
        groups.assign(size_t(num / 3), 3);
    } else if (num == 1) {
        groups.push_back(1);
    } else if (num == 2) {
        // 2/4 -> 1+1, 2/2 -> 1+1
        groups = { 1, 1 };
    } else if (num == 3) {
        // 3/4 -> 1+1+1, 3/8 -> 1+1+1 (Viterbi merges seamlessly when harmony holds)
        groups = { 1, 1, 1 };
    } else if (num >= 4 && num % 2 == 0) {
        // Simple even >= 4: 4/4 -> 2+2, 6/4 -> 2+2+2
        groups.assign(size_t(num / 2), 2);
    } else {
        // Asymmetric odd >= 5: greedy additive partition into groups of 2 and 3
        // 5 -> 3+2, 7 -> 2+2+3, 11 -> 3+2+2+2+2
        int rem = num;
        if (rem % 2 == 1) {
            groups.push_back(3);
            rem -= 3;
        }
        while (rem >= 2) {
            groups.push_back(2);
            rem -= 2;
        }
        if (rem > 0) {
            if (!groups.empty()) {
                groups.back() += rem;
            } else {
                groups.push_back(rem);
            }
        }
    }

    const size_t nGroups = groups.size();
    const size_t midIdx = (nGroups >= 2 && nGroups % 2 == 0) ? (nGroups / 2) : nGroups;
    int unitAcc = 0;
    for (size_t i = 0; i < nGroups; ++i) {
        const int gStart = unitAcc;
        const int gEnd = (i + 1 == nGroups) ? num : (unitAcc + groups[i]);
        unitAcc = gEnd;

        AnalysisWindow w;
        w.measure = m;
        w.startTick = mStart + (mLen * gStart) / num;
        w.endTick = (i + 1 == nGroups) ? (mStart + mLen) : (mStart + (mLen * gEnd) / num);
        w.isMeasureStart = (i == 0);
        if (i == 0) {
            w.metricStrength = 1.00;
        } else if (i == midIdx) {
            w.metricStrength = 0.82;
        } else {
            w.metricStrength = 0.68;
        }
        out.push_back(w);
    }
    return out;
}

struct WindowEvidence {
    std::vector<NoteEvidence> notes;
    std::array<double, 12> pcWeight {};
    std::array<double, 12> bassPcWeight {};
    std::array<double, 12> upperPcWeight {};
    std::array<std::array<double, 35>, 12> tpcWeights {};
    int distinctPcs = 0;
    int maxSimultaneousPcs = 0;
    int lhDistinctPcs = 0;
    double totalWeight = 0.0;
    double upperTotalWeight = 0.0;
    double bassTotalWeight = 0.0;
    int strongBassPitch = std::numeric_limits<int>::max();
    int strongBassTpc = Tpc::TPC_INVALID;
    int anyBassPitch = std::numeric_limits<int>::max();
    int anyBassTpc = Tpc::TPC_INVALID;
    int lowAccompMax = -1;
    uint16_t pcMask = 0;
    std::vector<uint16_t> sliceMasks;
    Key key = Key::C;
};

static bool hasSimultaneousAugTriad(const WindowEvidence& ev, int rootPc)
{
    const uint16_t augTriadMask = uint16_t((1u << mod12(rootPc))
                                           | (1u << mod12(rootPc + 4))
                                           | (1u << mod12(rootPc + 8)));
    for (uint16_t sm : ev.sliceMasks) {
        if ((sm & augTriadMask) == augTriadMask) {
            return true;
        }
    }
    return false;
}

struct CandidateScore {
    int state = NO_CHORD_STATE;
    int rootPc = -1;
    int templateIdx = -1;
    int effectiveBassPitch = std::numeric_limits<int>::max();
    int effectiveBassTpc = Tpc::TPC_INVALID;
    double compat = -1e9;
    double matchedWeight = 0.0;
    double nonChordRatio = 1.0;
    double bassConsistency = 0.0;
    double confidence = 0.0;
};

static WindowEvidence extractWindowEvidence(const std::vector<NoteSpan>& spans,
                                            size_t& scanCursor,
                                            std::vector<size_t>& activeSpans,
                                            const AnalysisWindow& w,
                                            const Staff* topStaff,
                                            const HarmonicModelParams& p)
{
    WindowEvidence ev;
    const int wStart = w.startTick.ticks();
    const int wEnd = w.endTick.ticks();
    const int wLen = std::max(1, wEnd - wStart);
    const int strongCutoff = wStart + std::max(1, wLen / 4);
    ev.key = topStaff ? topStaff->key(w.startTick) : Key::C;

    // Monotonic sliding window over spans (sorted by startTick): O(W + S + overlaps) total.
    size_t writeIdx = 0;
    for (size_t i = 0; i < activeSpans.size(); ++i) {
        const size_t idx = activeSpans[i];
        if (spans[idx].endTick > wStart) {
            activeSpans[writeIdx++] = idx;
        }
    }
    activeSpans.resize(writeIdx);
    while (scanCursor < spans.size() && spans[scanCursor].startTick < wEnd) {
        if (spans[scanCursor].endTick > wStart) {
            activeSpans.push_back(scanCursor);
        }
        ++scanCursor;
    }

    for (size_t idx : activeSpans) {
        const NoteSpan& sp = spans[idx];
        const int overlapTicks = std::min(sp.endTick, wEnd) - std::max(sp.startTick, wStart);
        if (overlapTicks <= 0) {
            continue;
        }

        const int fullDur = sp.endTick - sp.startTick;
        const double fullDurBeats = double(fullDur) / double(Constants::DIVISION);
        const double onsetFrac = std::clamp(double(sp.startTick - wStart) / double(wLen), 0.0, 1.0);
        const bool isSustained = (sp.startTick < wStart);

        double weight = double(overlapTicks) / double(Constants::DIVISION);
        const bool isShortPassing = (fullDurBeats <= p.shortPassingMaxBeats) && (onsetFrac > 0.15);
        if (isShortPassing) {
            weight *= p.shortPassingMult;
        }
        if (sp.startTick >= wStart && sp.startTick < strongCutoff) {
            weight *= p.windowOnsetBonus;
        }
        if (sp.isBassStaff) {
            weight *= p.bassStaffMult;
        }
        if (sp.pitch <= p.lowRegisterMaxMidi) {
            weight *= p.lowRegisterBonus;
        }

        NoteEvidence ne;
        ne.midiPitch = sp.pitch;
        ne.tpc = sp.tpc;
        ne.staffIdx = sp.staffIdx;
        ne.isBassStaff = sp.isBassStaff;
        ne.startTick = sp.startTick;
        ne.endTick = sp.endTick;
        ne.overlapTicks = overlapTicks;
        ne.onsetBeatFraction = onsetFrac;
        ne.metricWeight = weight;
        ne.isSustained = isSustained;
        ne.fullDurationBeats = fullDurBeats;
        ev.notes.push_back(ne);

        const int pc = mod12(sp.pitch);
        ev.pcWeight[pc] += weight;
        ev.totalWeight += weight;
        if (sp.isBassStaff) {
            ev.bassPcWeight[pc] += weight;
            ev.bassTotalWeight += weight;
            if (sp.pitch > ev.lowAccompMax) {
                ev.lowAccompMax = sp.pitch;
            }
            if (sp.pitch < ev.anyBassPitch) {
                ev.anyBassPitch = sp.pitch;
                ev.anyBassTpc = sp.tpc;
            }
            if (sp.startTick >= wStart && sp.startTick < strongCutoff && sp.pitch < ev.strongBassPitch) {
                ev.strongBassPitch = sp.pitch;
                ev.strongBassTpc = sp.tpc;
            }
        } else {
            ev.upperPcWeight[pc] += weight;
            ev.upperTotalWeight += weight;
        }

        if (tpcIsValid(sp.tpc)) {
            const int ti = sp.tpc - Tpc::TPC_MIN;
            if (ti >= 0 && ti < 35) {
                ev.tpcWeights[pc][ti] += weight;
            }
        }
    }

    for (int pc = 0; pc < 12; ++pc) {
        if (ev.pcWeight[pc] > 0.01) {
            ++ev.distinctPcs;
        }
        if (ev.bassPcWeight[pc] > 0.01) {
            ++ev.lhDistinctPcs;
        }
        if (ev.totalWeight > 0.0 && ev.pcWeight[pc] > 0.08 * ev.totalWeight) {
            ev.pcMask |= uint16_t(1u << pc);
        }
    }

    // Measure true simultaneous vertical polyphony by sweeping elementary slices inside [wStart, wEnd).
    if (!ev.notes.empty()) {
        std::vector<int> boundaries;
        boundaries.reserve(ev.notes.size() * 2 + 2);
        boundaries.push_back(wStart);
        boundaries.push_back(wEnd);
        for (const NoteEvidence& ne : ev.notes) {
            boundaries.push_back(std::max(ne.startTick, wStart));
            boundaries.push_back(std::min(ne.endTick, wEnd));
        }
        std::sort(boundaries.begin(), boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

        for (size_t i = 0; i + 1 < boundaries.size(); ++i) {
            const int s0 = boundaries[i];
            const int s1 = boundaries[i + 1];
            if (s1 <= s0) {
                continue;
            }
            uint16_t sliceMask = 0;
            for (const NoteEvidence& ne : ev.notes) {
                if (ne.startTick < s1 && ne.endTick > s0) {
                    sliceMask |= uint16_t(1u << mod12(ne.midiPitch));
                }
            }
            if (sliceMask != 0 && std::find(ev.sliceMasks.begin(), ev.sliceMasks.end(), sliceMask) == ev.sliceMasks.end()) {
                ev.sliceMasks.push_back(sliceMask);
            }
            int count = 0;
            uint16_t m = sliceMask;
            while (m) {
                count += (m & 1u);
                m >>= 1;
            }
            if (count > ev.maxSimultaneousPcs) {
                ev.maxSimultaneousPcs = count;
            }
        }
    }

    return ev;
}

static CandidateScore scoreWindowCandidate(const WindowEvidence& ev,
                                           int rootPc,
                                           int tmplIdx,
                                           const HarmonicModelParams& p)
{
    CandidateScore cs;
    cs.state = 1 + rootPc * int(NUM_TEMPLATES) + tmplIdx;
    cs.rootPc = rootPc;
    cs.templateIdx = tmplIdx;

    const ChordTemplate& tmpl = CHORD_TEMPLATES[tmplIdx];
    const double avgWeight = ev.totalWeight / 3.0;

    double matched = 0.0;
    int distinctPresent = 0;
    int lhMatchedCount = 0;
    for (int k = 0; k < tmpl.count; ++k) {
        const int tonePc = mod12(rootPc + tmpl.intervals[k]);
        if (ev.pcWeight[tonePc] > 0.01) {
            matched += ev.pcWeight[tonePc];
            ++distinctPresent;
        }
        if (ev.bassPcWeight[tonePc] > 0.01) {
            ++lhMatchedCount;
        }
    }

    // Soft extension role per Musihacks APENDICE pp. 51-58:
    //   - Upper-register 9th (2) on non-dim chords, 13th (9) on non-dim/non-6 chords
    //   - Natural 11th (5) ONLY on minor/sus chords (avoid-note m9 clash over major/dom 3rd!)
    //   - #11 (6) on maj/maj7/6/dom7/7b5 (Lydian/altered dominant)
    //   - b9 (1), #9 (3), b13 (8) on dom7/aug7/7b5 when core root+3rd+7th are present
    //   - Never soften the bass note itself.
    double softExtWeight = 0.0;
    const bool hasClearAccomp = (lhMatchedCount >= 3 || distinctPresent >= 3);
    const bool isDimLike = (tmplIdx == TMPL_DIM || tmplIdx == TMPL_M7B5 || tmplIdx == TMPL_DIM7);
    const bool isMinorOrSus = (tmplIdx == TMPL_MIN || tmplIdx == TMPL_MIN7 || tmplIdx == TMPL_MMAJ7
                               || tmplIdx == TMPL_MIN6 || tmplIdx == TMPL_SUS2 || tmplIdx == TMPL_SUS4
                               || tmplIdx == TMPL_7SUS4);
    const bool allowsSharp11 = (tmplIdx == TMPL_MAJ || tmplIdx == TMPL_MAJ7 || tmplIdx == TMPL_MAJ6
                                || tmplIdx == TMPL_DOM7 || tmplIdx == TMPL_7B5);
    const bool isDomSeventhWithCore = (tmplIdx == TMPL_DOM7 || tmplIdx == TMPL_AUG7 || tmplIdx == TMPL_7B5)
                                      && ev.pcWeight[mod12(rootPc)] > 0.01
                                      && ev.pcWeight[mod12(rootPc + 4)] > 0.01
                                      && ev.pcWeight[mod12(rootPc + 10)] > 0.01;
    const int strongBassPitch = ev.strongBassPitch;
    const int strongBassPc = (strongBassPitch != std::numeric_limits<int>::max())
                             ? mod12(strongBassPitch) : -1;
    if (hasClearAccomp && !isDimLike) {
        for (const NoteEvidence& ne : ev.notes) {
            if (strongBassPitch != std::numeric_limits<int>::max() && ne.midiPitch == strongBassPitch) {
                continue;
            }
            const int pc = mod12(ne.midiPitch);
            const int rel = mod12(pc - rootPc);
            if (containsPitchClass(tmpl, rootPc, pc)) {
                continue;
            }
            const bool isNinth = (rel == 2);
            const bool isThirteenth = (rel == 9 && tmplIdx != TMPL_MAJ6 && tmplIdx != TMPL_MIN6);
            const bool isNatEleventh = (rel == 5 && isMinorOrSus);
            const bool isSharp11 = (rel == 6 && allowsSharp11);
            const bool isDomTension = isDomSeventhWithCore && (rel == 1 || rel == 3 || rel == 8)
                                      && strongBassPc != mod12(rootPc + rel);
            if (!isNinth && !isThirteenth && !isNatEleventh && !isSharp11 && !isDomTension) {
                continue;
            }
            const bool isUpperRegister = (!ne.isBassStaff)
                                         || (ev.lowAccompMax >= 0 && ne.midiPitch >= ev.lowAccompMax + 12);
            if (isUpperRegister) {
                softExtWeight += ne.metricWeight;
            }
        }
    }

    const double nonChord = std::max(0.0, ev.totalWeight - matched);
    const double effectiveNonChord = std::max(0.0, nonChord - softExtWeight);
    double parsimony = tmpl.parsimonyPenalty;
    if ((tmplIdx == TMPL_AUG || tmplIdx == TMPL_AUG7)
        && hasSimultaneousAugTriad(ev, rootPc)
        && (tmplIdx == TMPL_AUG || ev.pcWeight[mod12(rootPc + 10)] > 0.06 * ev.totalWeight)) {
        parsimony = 0.16;
    }
    double compat = matched - p.nonChordPenalty * effectiveNonChord - p.extPenalty * softExtWeight
                    - parsimony * avgWeight;

    // Soft penalties for sparse chords, missing 3rd, or weak/missing 7th.
    if (distinctPresent <= 1) {
        compat -= 2.0 * p.sparseChordPenalty * avgWeight;
    } else if (distinctPresent == 2) {
        compat -= p.sparseChordPenalty * avgWeight;
        if (tmpl.count == 4) {
            // Prevent bare 2-note scale steps (e.g. {D,E} -> E7/D, {F,G} -> G7/F) from
            // hallucinating 4-note dominant/seventh chords missing both 3rd and 5th.
            compat -= 1.80 * avgWeight;
        }
    }
    if (tmpl.count == 4) {
        const int thirdPc = mod12(rootPc + tmpl.intervals[1]);
        if (ev.pcWeight[thirdPc] <= 0.01) {
            // Seventh/dominant chords require their defining 3rd (or 4th for 7sus4);
            // e.g. {B,D,E} without G# must never become E7/B.
            compat -= 1.60 * avgWeight;
        }
        const int extPc = mod12(rootPc + tmpl.intervals[3]);
        // Compare 7th weight against accompaniment/core weight (not inflated busy RH totalWeight)
        // so rapid 16th-note melodies don't erase a genuine sustained LH 7th (C7 -> C).
        const double refWeight = std::max(ev.bassTotalWeight, matched * 0.75);
        if (refWeight > 0.0 && ev.pcWeight[extPc] <= p.seventhMinWeightRatio * refWeight) {
            compat -= p.missingSeventhPenalty * avgWeight;
        }
    } else if (tmpl.count == 3 && distinctPresent == 2) {
        if (tmplIdx == TMPL_SUS2 || tmplIdx == TMPL_SUS4) {
            // Bare 2-note scale steps ({D,E}, {F,G}) must not hallucinate incomplete sus2/sus4 chords.
            compat -= 1.60 * avgWeight;
        } else {
            const int thirdPc = mod12(rootPc + tmpl.intervals[1]);
            if (ev.pcWeight[thirdPc] <= 0.01) {
                compat -= 0.45 * avgWeight;
            }
        }
    }

    // Bass voice consistency (without forcing lowest pitch to always be root).
    const int effBassPitch = (ev.strongBassPitch != std::numeric_limits<int>::max()) ? ev.strongBassPitch : ev.anyBassPitch;
    const int effBassTpc = (ev.strongBassPitch != std::numeric_limits<int>::max()) ? ev.strongBassTpc : ev.anyBassTpc;
    cs.effectiveBassPitch = effBassPitch;
    cs.effectiveBassTpc = effBassTpc;

    double bassCons = 0.5;
    if (effBassPitch != std::numeric_limits<int>::max()) {
        const int bPc = mod12(effBassPitch);
        const int bRel = mod12(bPc - rootPc);
        if (bPc == rootPc) {
            compat += p.bassRootBonus * avgWeight;
            if (tmplIdx == TMPL_MAJ || tmplIdx == TMPL_MAJ6 || tmplIdx == TMPL_MIN6) {
                compat += p.rootPosMaj6Bonus * avgWeight;
            }
            bassCons = 1.0;
        } else if (containsPitchClass(tmpl, rootPc, bPc)) {
            if ((tmplIdx == TMPL_MAJ6 && bRel == 9) || (tmplIdx == TMPL_MIN6 && bRel == 9)) {
                // C6/A -> Am7, Cm6/A -> Am7b5
                compat -= p.maj6SixthInBassPenalty * avgWeight;
                bassCons = 0.50;
            } else if (bRel == 3 || bRel == 4) {
                // Strong credit for 1st-inversion chords (3rd in bass, e.g. D7/F#)
                compat += (p.bassRootBonus * p.firstInvBassBonusRatio) * avgWeight;
                bassCons = 0.88;
            } else {
                compat += p.bassChordToneBonus * avgWeight;
                bassCons = 0.80;
            }
        } else {
            bassCons = 0.15;
        }
    }

    cs.compat = compat;
    cs.matchedWeight = matched;
    cs.nonChordRatio = (ev.totalWeight > 0.0) ? (effectiveNonChord / ev.totalWeight) : 1.0;
    cs.bassConsistency = bassCons;
    return cs;
}

static bool hasSectionBoundaryBetween(const Measure* prevM, const Measure* curM);

/// Global Viterbi chord decoder over all analysis windows 0..W-1.
/// State 0 = NO_CHORD, states 1..144 = (rootPc, templateIdx).
/// Strictly independent of detectKeysViterbi().
static std::vector<DetectedChord> decodeChordsViterbi(const std::vector<AnalysisWindow>& windows,
                                                      const std::vector<NoteSpan>& spans,
                                                      const Staff* topStaff,
                                                      bool hasMultipleStaves,
                                                      const HarmonicModelParams& p)
{
    const size_t W = windows.size();
    std::vector<DetectedChord> out(W);
    if (W == 0) {
        return out;
    }

    // Step 1: extract evidence & score candidates per window.
    std::vector<WindowEvidence> evidences(W);
    std::vector<std::array<CandidateScore, NUM_CHORD_STATES> > candScores(W);
    std::vector<std::vector<int> > activeStates(W);
    std::vector<double> emitCost(W * NUM_CHORD_STATES, 1e9);
    std::vector<double> windowConf(W, 0.0);
    std::vector<bool> windowSilent(W, true);
    std::vector<double> avgScale(W, 1.0);

    size_t scanCursor = 0;
    std::vector<size_t> activeSpans;
    for (size_t wi = 0; wi < W; ++wi) {
        evidences[wi] = extractWindowEvidence(spans, scanCursor, activeSpans, windows[wi], topStaff, p);
    }

    // Detect measures whose LH accompaniment outlines a clear >=3-PC arpeggiated chord
    // (so genuine arpeggios like Do, Fa, Rem, Sol7 are preserved even when maxSimultaneousPcs < 3).
    // Also record measure-level pitch-class and bass weights for cross-window harmonic checks.
    std::vector<bool> measureHasLhArpeggio(W, false);
    std::vector<std::array<double, 12> > measurePcW(W);
    std::vector<std::array<double, 12> > measureBassW(W);
    for (size_t wi = 0; wi < W;) {
        Measure* m = windows[wi].measure;
        size_t wEndIdx = wi;
        std::array<double, 12> mBassW {};
        std::array<double, 12> mAllW {};
        double mBassTotal = 0.0;
        while (wEndIdx < W && windows[wEndIdx].measure == m) {
            for (int pc = 0; pc < 12; ++pc) {
                mBassW[pc] += evidences[wEndIdx].bassPcWeight[pc];
                mAllW[pc] += evidences[wEndIdx].pcWeight[pc];
                mBassTotal += evidences[wEndIdx].bassPcWeight[pc];
            }
            ++wEndIdx;
        }
        int mBassDistinct = 0;
        for (int pc = 0; pc < 12; ++pc) {
            if (mBassW[pc] > 0.01) {
                ++mBassDistinct;
            }
        }
        bool isArp = false;
        if (mBassDistinct >= 3 && mBassTotal > 0.01) {
            for (int rootPc = 0; rootPc < 12 && !isArp; ++rootPc) {
                if (mBassW[rootPc] <= 0.01) {
                    continue;
                }
                for (size_t ti = 0; ti < NUM_TEMPLATES; ++ti) {
                    const ChordTemplate& tmpl = CHORD_TEMPLATES[ti];
                    double matched = 0.0;
                    int cnt = 0;
                    for (int k = 0; k < tmpl.count; ++k) {
                        const int tonePc = mod12(rootPc + tmpl.intervals[k]);
                        if (mBassW[tonePc] > 0.01) {
                            matched += mBassW[tonePc];
                            ++cnt;
                        }
                    }
                    if (cnt >= 3 && (matched / mBassTotal) >= 0.85) {
                        isArp = true;
                        break;
                    }
                }
            }
        }
        for (size_t j = wi; j < wEndIdx; ++j) {
            measureHasLhArpeggio[j] = isArp;
            measurePcW[j] = mAllW;
            measureBassW[j] = mBassW;
        }
        wi = wEndIdx;
    }

    for (size_t wi = 0; wi < W; ++wi) {
        const WindowEvidence& ev = evidences[wi];
        avgScale[wi] = std::max(0.5, ev.totalWeight / 3.0);

        activeStates[wi].push_back(NO_CHORD_STATE);
        int upperDistinct = 0;
        for (int pc = 0; pc < 12; ++pc) {
            if (ev.upperPcWeight[pc] > 0.01) {
                ++upperDistinct;
            }
        }
        const bool sparseMelodyOnly = hasMultipleStaves
                                      && ev.bassTotalWeight <= p.minEvidenceWeight
                                      && upperDistinct < 3;
        const bool isMonophonicOrOctaves = (ev.maxSimultaneousPcs < p.minSimultaneousPcs)
                                           && !(ev.lhDistinctPcs >= 3 || measureHasLhArpeggio[wi]);
        if (ev.totalWeight <= p.minEvidenceWeight || ev.distinctPcs < 2 || sparseMelodyOnly || isMonophonicOrOctaves) {
            windowSilent[wi] = true;
            windowConf[wi] = 0.0;
            emitCost[wi * NUM_CHORD_STATES + NO_CHORD_STATE] = 0.0;
            continue;
        }
        windowSilent[wi] = false;

        double bestCompat = -1e9;
        double secondCompat = -1e9;
        int bestState = NO_CHORD_STATE;

        for (int rootPc = 0; rootPc < 12; ++rootPc) {
            if (ev.pcWeight[rootPc] <= 0.01) {
                continue;
            }
            for (size_t ti = 0; ti < NUM_TEMPLATES; ++ti) {
                // Require defining altered fifth (and root+3rd for aug/aug7; softer #5 threshold when
                // {0,4,8} sound simultaneously in a vertical slice so 4-staff doubled chords stay detectable;
                // all 4 tones for dim7 so brief triplet passing notes never invent spurious dim7 chords).
                if (ti == 3 || ti == 12) {
                    const bool hasSimulAug = hasSimultaneousAugTriad(ev, rootPc)
                                             && (ti == 3 || ev.pcWeight[mod12(rootPc + 10)] > 0.06 * ev.totalWeight);
                    const double sharp5Threshold = (hasSimulAug ? 0.06 : 0.14) * ev.totalWeight;
                    const double coreThreshold = (hasSimulAug ? 0.06 : p.seventhMinWeightRatio) * ev.totalWeight;
                    if (ev.pcWeight[mod12(rootPc)] <= coreThreshold
                        || ev.pcWeight[mod12(rootPc + 4)] <= coreThreshold
                        || ev.pcWeight[mod12(rootPc + 8)] <= sharp5Threshold) {
                        continue;
                    }
                }
                if (ti == 10
                    && (ev.pcWeight[mod12(rootPc)] <= p.seventhMinWeightRatio * ev.totalWeight
                        || ev.pcWeight[mod12(rootPc + 3)] <= p.seventhMinWeightRatio * ev.totalWeight
                        || ev.pcWeight[mod12(rootPc + 6)] <= p.seventhMinWeightRatio * ev.totalWeight
                        || ev.pcWeight[mod12(rootPc + 9)] <= p.seventhMinWeightRatio * ev.totalWeight)) {
                    continue;
                }
                if ((ti == 2 || ti == 9)
                    && ev.pcWeight[mod12(rootPc + 6)] <= p.seventhMinWeightRatio * ev.totalWeight) {
                    continue;
                }
                // Require complete 3-PC triad for sus2/sus4 (never emit Resus2 on {D,E} or Fasus2 on {F,G}).
                if ((ti == TMPL_SUS2 || ti == TMPL_SUS4)
                    && (ev.pcWeight[mod12(rootPc + CHORD_TEMPLATES[ti].intervals[1])] <= 0.01
                        || ev.pcWeight[mod12(rootPc + CHORD_TEMPLATES[ti].intervals[2])] <= 0.01)) {
                    continue;
                }
                // Plain maj/min triads require their defining 3rd (never invent Re major on {D,E} or Fa on {F,G}).
                if ((ti == TMPL_MAJ || ti == TMPL_MIN)
                    && ev.pcWeight[mod12(rootPc + CHORD_TEMPLATES[ti].intervals[1])] <= 0.01) {
                    continue;
                }
                // Guard against incomplete minor triads missing the 5th:
                //   - When the tritone/b5th (e.g. F natural against Bm in D-F-B-D) appears in the
                //     same measure (even in beat 1) and the perfect 5th never appears.
                //   - When the window only has <= 2 distinct PCs and the 5th never appears in the measure
                //     (e.g. chromatic passing {B, D} over C-D-E-C -> never invent Bm).
                if (ti == TMPL_MIN && ev.pcWeight[mod12(rootPc + 7)] <= 0.01
                    && measurePcW[wi][mod12(rootPc + 7)] <= 0.01) {
                    if (measurePcW[wi][mod12(rootPc + 6)] > 0.01 || ev.distinctPcs <= 2) {
                        continue;
                    }
                }
                // Guard against incomplete m7 missing its 5th when the measure's bass outlines
                // the dominant7 a minor 3rd above (e.g. {E,G,D} labeled Em7 over G-D-F-D bass -> G7).
                if (ti == TMPL_MIN7
                    && measurePcW[wi][mod12(rootPc + 7)] <= 0.01
                    && measureBassW[wi][mod12(rootPc + 3)] > 0.01
                    && measurePcW[wi][mod12(rootPc + 1)] > 0.01) {
                    continue;
                }
                // Seventh/dominant/6th chords require their defining 3rd (or 4th for 7sus4) and >= 3 PCs,
                // EXCEPT a clear bass-outlined dom7 shell (root + 5th + b7 in the measure, e.g. G-D-F -> G7).
                if (CHORD_TEMPLATES[ti].count == 4) {
                    const ChordTemplate& t4 = CHORD_TEMPLATES[ti];
                    int cnt4 = 0;
                    for (int k = 0; k < 4; ++k) {
                        if (ev.pcWeight[mod12(rootPc + t4.intervals[k])] > 0.01) {
                            ++cnt4;
                        }
                    }
                    const bool isDomShellInMeasure = (ti == TMPL_DOM7)
                                                     && measureBassW[wi][rootPc] > 0.01
                                                     && measureBassW[wi][mod12(rootPc + 7)] > 0.01
                                                     && measureBassW[wi][mod12(rootPc + 10)] > 0.01;
                    if (!isDomShellInMeasure && (cnt4 < 3 || ev.pcWeight[mod12(rootPc + t4.intervals[1])] <= 0.01)) {
                        continue;
                    }
                }
                CandidateScore cs = scoreWindowCandidate(ev, rootPc, int(ti), p);
                candScores[wi][cs.state] = cs;
                activeStates[wi].push_back(cs.state);
                emitCost[wi * NUM_CHORD_STATES + cs.state] = -cs.compat;

                if (cs.compat > bestCompat) {
                    secondCompat = bestCompat;
                    bestCompat = cs.compat;
                    bestState = cs.state;
                } else if (cs.compat > secondCompat) {
                    secondCompat = cs.compat;
                }
            }
        }

        if (bestState == NO_CHORD_STATE) {
            windowSilent[wi] = true;
            emitCost[wi * NUM_CHORD_STATES + NO_CHORD_STATE] = 0.0;
            continue;
        }

        // 4-factor composite confidence in [0, 1].
        // When computing margin vs 2nd-best, ignore strict-subset triads (e.g. F#dim inside D7/F#)
        // so an unambiguous 1st-inversion 7th chord doesn't lose margin to its own upper/lower triad.
        const CandidateScore& bestCs = candScores[wi][bestState];
        const int bestRoot = bestCs.rootPc;
        const ChordTemplate& bestTmpl = CHORD_TEMPLATES[bestCs.templateIdx];
        double effectiveSecond = -1e9;
        for (int st : activeStates[wi]) {
            if (st == NO_CHORD_STATE || st == bestState) {
                continue;
            }
            const CandidateScore& cs = candScores[wi][st];
            const ChordTemplate& ct = CHORD_TEMPLATES[cs.templateIdx];
            bool isSubset = (ct.count < bestTmpl.count);
            if (isSubset) {
                for (int k = 0; k < ct.count; ++k) {
                    if (!containsPitchClass(bestTmpl, bestRoot, mod12(cs.rootPc + ct.intervals[k]))) {
                        isSubset = false;
                        break;
                    }
                }
            }
            if (!isSubset && cs.compat > effectiveSecond) {
                effectiveSecond = cs.compat;
            }
        }
        const double margin = (effectiveSecond > -1e8) ? std::max(0.0, bestCompat - effectiveSecond) : avgScale[wi];
        const double fMargin = std::clamp(margin / std::max(0.5, avgScale[wi]), 0.0, 1.0);
        const double fFit = std::clamp(1.0 - bestCs.nonChordRatio / std::max(0.05, p.maxNonChordRatioFullFit), 0.0, 1.0);
        const double fDensity = std::clamp(ev.totalWeight / std::max(0.1, p.refEvidenceWeight), 0.0, 1.0);
        const double fBassCons = std::clamp(bestCs.bassConsistency, 0.0, 1.0);

        const double conf = p.confWeightMargin * fMargin
                            + p.confWeightFit * fFit
                            + p.confWeightDensity * fDensity
                            + p.confWeightBassCons * fBassCons;
        windowConf[wi] = conf;

        // Calibrate NO_CHORD emission relative to bestCompat.
        if (conf < p.noChordConfThreshold) {
            // Ambiguous/sparse: NO_CHORD is competitive against low-confidence guesses.
            emitCost[wi * NUM_CHORD_STATES + NO_CHORD_STATE] = -bestCompat - 0.10 * avgScale[wi];
        } else {
            // Confident harmony: NO_CHORD is clearly worse than the best chord.
            emitCost[wi * NUM_CHORD_STATES + NO_CHORD_STATE] = -bestCompat + 0.65 * avgScale[wi] + 0.50;
        }
    }

    // Step 2: Global Viterbi DP with bounded continuity decay on low-confidence windows.
    const double INF = std::numeric_limits<double>::infinity();
    std::vector<std::array<double, NUM_CHORD_STATES> > dp(W);
    std::vector<std::array<int, NUM_CHORD_STATES> > parent(W);
    std::vector<std::array<int, NUM_CHORD_STATES> > holdCount(W);

    for (size_t wi = 0; wi < W; ++wi) {
        dp[wi].fill(INF);
        parent[wi].fill(-1);
        holdCount[wi].fill(0);
    }

    for (int st : activeStates[0]) {
        dp[0][st] = emitCost[st];
        holdCount[0][st] = (st != NO_CHORD_STATE && windowConf[0] < p.noChordConfThreshold) ? 1 : 0;
    }

    for (size_t wi = 1; wi < W; ++wi) {
        const AnalysisWindow& w = windows[wi];
        const bool boundary = w.hasSectionBoundary;
        const bool isLowConf = (windowSilent[wi] || windowConf[wi] < p.noChordConfThreshold);
        const double metricCost = w.isMeasureStart ? 0.0
                                                   : (w.metricStrength >= 0.80 ? p.metricStrongMidCost : p.metricWeakCost);

        // Allow holding the previous active chord across a brief low-conf window (capped at maxHoldWindows).
        if (!boundary && isLowConf) {
            for (int prevSt : activeStates[wi - 1]) {
                if (prevSt == NO_CHORD_STATE || dp[wi - 1][prevSt] >= INF * 0.5) {
                    continue;
                }
                if (holdCount[wi - 1][prevSt] < p.maxHoldWindows
                    && std::find(activeStates[wi].begin(), activeStates[wi].end(), prevSt) == activeStates[wi].end()) {
                    activeStates[wi].push_back(prevSt);
                    candScores[wi][prevSt] = candScores[wi - 1][prevSt];
                    emitCost[wi * NUM_CHORD_STATES + prevSt] = emitCost[wi * NUM_CHORD_STATES + NO_CHORD_STATE]
                                                               + p.holdDecayPerWindow * double(holdCount[wi - 1][prevSt] + 1) * avgScale[wi];
                }
            }
        }

        for (int st : activeStates[wi]) {
            const double em = emitCost[wi * NUM_CHORD_STATES + st];
            if (em >= INF * 0.5) {
                continue;
            }
            const int rootPc = (st == NO_CHORD_STATE) ? -1 : ((st - 1) / int(NUM_TEMPLATES));
            const int curBass = (st == NO_CHORD_STATE) ? std::numeric_limits<int>::max()
                                                       : candScores[wi][st].effectiveBassPitch;

            double bestVal = INF;
            int bestPrev = -1;
            int bestHold = 0;

            for (int prevSt : activeStates[wi - 1]) {
                const double prevDp = dp[wi - 1][prevSt];
                if (prevDp >= INF * 0.5) {
                    continue;
                }

                double trans = 0.0;
                int nextHold = 0;
                const double scale = avgScale[wi];
                const double scaledMetricCost = metricCost * scale;
                if (prevSt == st) {
                    trans = 0.0;
                    if (st != NO_CHORD_STATE && isLowConf) {
                        if (boundary || holdCount[wi - 1][prevSt] >= p.maxHoldWindows) {
                            trans = 10.0 * scale; // Force drop to NO_CHORD past cap or section boundary.
                        } else {
                            nextHold = holdCount[wi - 1][prevSt] + 1;
                            trans = p.holdDecayPerWindow * double(nextHold) * scale;
                        }
                    }
                } else if (st == NO_CHORD_STATE) {
                    trans = (boundary || windowSilent[wi]) ? 0.0 : (p.toNoChordCost * scale);
                } else if (prevSt == NO_CHORD_STATE) {
                    trans = boundary ? 0.0 : (p.fromNoChordCost * scale);
                } else {
                    const int prevRoot = (prevSt - 1) / int(NUM_TEMPLATES);
                    const int prevTmpl = (prevSt - 1) % int(NUM_TEMPLATES);
                    const int curTmpl = (st - 1) % int(NUM_TEMPLATES);
                    if (prevRoot == rootPc) {
                        trans = p.qualityChangeCost * scale + 0.5 * scaledMetricCost;
                        // Chromatic neighbor / line cliche suppression: when the bass stays identical
                        // and the chord merely changes to an aug/sus color alteration over the same root.
                        const int prevBass = candScores[wi - 1][prevSt].effectiveBassPitch;
                        if (prevBass != std::numeric_limits<int>::max()
                            && curBass != std::numeric_limits<int>::max()
                            && prevBass == curBass
                            && prevTmpl != curTmpl
                            && (curTmpl == TMPL_AUG || curTmpl == TMPL_SUS2 || curTmpl == TMPL_SUS4)) {
                            trans += p.lineClichePenalty * scale;
                        }
                    } else {
                        trans = p.changeBaseCost * scale + scaledMetricCost;
                        const int rootDist = mod12(prevRoot - rootPc);
                        if (rootDist == 7) {
                            // Mild circle-of-fifths pull (e.g. V->I, ii->V) without overriding other styles.
                            trans = std::max(0.0, trans - p.fifthRelationBonus * scale);
                        }
                        const int prevBass = candScores[wi - 1][prevSt].effectiveBassPitch;
                        if (curBass != std::numeric_limits<int>::max()
                            && prevBass != std::numeric_limits<int>::max()) {
                            const int bDist = std::abs(curBass - prevBass);
                            if (bDist >= 3 && bDist <= 7) {
                                trans += p.bassModerateCost * scale;
                            } else if (bDist > 7) {
                                trans += p.bassLeapCost * scale;
                            }
                        }
                    }
                }

                const double candVal = prevDp + trans + em;
                if (candVal < bestVal) {
                    bestVal = candVal;
                    bestPrev = prevSt;
                    bestHold = nextHold;
                }
            }

            dp[wi][st] = bestVal;
            parent[wi][st] = bestPrev;
            holdCount[wi][st] = bestHold;
        }
    }

    // Step 3: Backtrack optimal state sequence.
    int bestLast = NO_CHORD_STATE;
    double bestLastVal = INF;
    for (int st : activeStates[W - 1]) {
        if (dp[W - 1][st] < bestLastVal) {
            bestLastVal = dp[W - 1][st];
            bestLast = st;
        }
    }

    std::vector<int> path(W, NO_CHORD_STATE);
    int cur = bestLast;
    for (size_t wi = W; wi-- > 0 && cur >= 0;) {
        path[wi] = cur;
        cur = parent[wi][cur];
    }

    // Step 4: Materialize DetectedChord entries (inverting per-window bass + anchor tick).
    for (size_t wi = 0; wi < W; ++wi) {
        const int st = path[wi];
        if (st == NO_CHORD_STATE) {
            continue;
        }
        const WindowEvidence& ev = evidences[wi];
        const int rootPc = (st - 1) / int(NUM_TEMPLATES);
        const int tmplIdx = (st - 1) % int(NUM_TEMPLATES);
        const ChordTemplate& tmpl = CHORD_TEMPLATES[tmplIdx];

        DetectedChord dc;
        dc.rootPc = rootPc;
        dc.templateIdx = tmplIdx;
        dc.rootTpc = preferredTpcForPitchClass(rootPc, ev.key, ev.tpcWeights);
        dc.pcMask = ev.pcMask;
        dc.confidence = windowConf[wi];
        dc.score = candScores[wi][st].compat;
        dc.valid = true;

        // Anchor to earliest onset of a chord tone in this window (prefer bass staff).
        int earliestBassOnset = std::numeric_limits<int>::max();
        int earliestAnyOnset = std::numeric_limits<int>::max();
        const int wStart = windows[wi].startTick.ticks();
        for (const NoteEvidence& ne : ev.notes) {
            if (ne.startTick < wStart) {
                continue;
            }
            if (!containsPitchClass(tmpl, rootPc, mod12(ne.midiPitch))) {
                continue;
            }
            if (ne.isBassStaff && ne.startTick < earliestBassOnset) {
                earliestBassOnset = ne.startTick;
            }
            if (ne.startTick < earliestAnyOnset) {
                earliestAnyOnset = ne.startTick;
            }
        }
        if (earliestBassOnset != std::numeric_limits<int>::max()) {
            dc.anchorTick = earliestBassOnset;
        } else if (earliestAnyOnset != std::numeric_limits<int>::max()) {
            dc.anchorTick = earliestAnyOnset;
        } else {
            dc.anchorTick = wStart;
        }

        // Inversion bass derived cleanly from rootTpc using circle-of-fifths offsets
        // (e.g. Bbdim7 + min3rd -> Db instead of C#, D7 + maj3rd -> F#).
        // Only emit a slash bass when the bass PC is stable (holds >= minStableBassShare of bass weight).
        dc.bassTpc = Tpc::TPC_INVALID;
        if (ev.strongBassPitch != std::numeric_limits<int>::max() && ev.strongBassTpc != Tpc::TPC_INVALID) {
            const int bPc = mod12(ev.strongBassPitch);
            const double bassShare = (ev.bassTotalWeight > 0.0) ? (ev.bassPcWeight[bPc] / ev.bassTotalWeight) : 0.0;
            if (bPc != rootPc && containsPitchClass(tmpl, rootPc, bPc) && bassShare >= p.minStableBassShare) {
                const int bRel = mod12(bPc - rootPc);
                int derivedTpc = Tpc::TPC_INVALID;
                if (tpcIsValid(dc.rootTpc)) {
                    switch (bRel) {
                    case 2: derivedTpc = dc.rootTpc + 2; break;                          // sus2 maj 2nd
                    case 3: derivedTpc = dc.rootTpc - 3; break;                          // min 3rd
                    case 4: derivedTpc = dc.rootTpc + 4; break;                          // maj 3rd
                    case 5: derivedTpc = dc.rootTpc - 1; break;                          // sus4 perf 4th
                    case 6: derivedTpc = dc.rootTpc - 6; break;                          // dim 5th
                    case 7: derivedTpc = dc.rootTpc + 1; break;                          // perf 5th
                    case 8: derivedTpc = dc.rootTpc + 8; break;                          // aug 5th
                    case 9: derivedTpc = (tmplIdx == TMPL_DIM7) ? (dc.rootTpc - 9)       // dim7
                                                                : (dc.rootTpc + 3); break; // maj 6th / m6
                    case 10: derivedTpc = dc.rootTpc - 2; break;                         // min 7th
                    case 11: derivedTpc = dc.rootTpc + 5; break;                         // maj 7th
                    default: break;
                    }
                }
                if (derivedTpc >= Tpc::TPC_MIN && derivedTpc <= Tpc::TPC_MAX && tpcIsValid(derivedTpc)) {
                    dc.bassTpc = derivedTpc;
                } else {
                    dc.bassTpc = preferredTpcForPitchClass(bPc, ev.key, ev.tpcWeights);
                }
            }
        }

        out[wi] = dc;
    }

    // Step 5: Post-decode harmonic polish (strictly before detectKeysViterbi / classifyRomanNumeral).
    auto deriveBassTpcFromRoot = [](int rootTpc, int bRel, int tmplIdx) -> int {
        if (!tpcIsValid(rootTpc)) {
            return Tpc::TPC_INVALID;
        }
        int derived = Tpc::TPC_INVALID;
        switch (bRel) {
        case 2: derived = rootTpc + 2; break;                          // sus2 maj 2nd
        case 3: derived = rootTpc - 3; break;                          // min 3rd
        case 4: derived = rootTpc + 4; break;                          // maj 3rd
        case 5: derived = rootTpc - 1; break;                          // sus4 perf 4th
        case 6: derived = rootTpc - 6; break;                          // dim 5th
        case 7: derived = rootTpc + 1; break;                          // perf 5th
        case 8: derived = rootTpc + 8; break;                          // aug 5th
        case 9: derived = (tmplIdx == TMPL_DIM7) ? (rootTpc - 9)             // dim7
                                                 : (rootTpc + 3); break;     // maj 6th / m6
        case 10: derived = rootTpc - 2; break;                         // min 7th
        case 11: derived = rootTpc + 5; break;                         // maj 7th
        default: break;
        }
        return (derived >= Tpc::TPC_MIN && derived <= Tpc::TPC_MAX && tpcIsValid(derived))
               ? derived : Tpc::TPC_INVALID;
    };

    // 5a. Symmetrical dim7 enharmonic root disambiguation by upward semitone resolution
    //     (APENDICE pp.44-49: e.g. Bbdim7/Db -> Dm/A becomes C#dim7 -> Dm/A).
    //     Strictly stops at section boundaries / repeats so Section A never respells into Section B.
    for (size_t wi = 0; wi < W; ++wi) {
        DetectedChord& dc = out[wi];
        if (!dc.valid || dc.templateIdx != TMPL_DIM7) {
            continue;
        }
        // Find next valid chord with a distinct root/template within the same section.
        const DetectedChord* nextDc = nullptr;
        for (size_t j = wi + 1; j < W; ++j) {
            if (windows[j].hasSectionBoundary) {
                break;
            }
            if (!out[j].valid) {
                continue;
            }
            if (out[j].rootPc != dc.rootPc || out[j].templateIdx != dc.templateIdx) {
                nextDc = &out[j];
                break;
            }
        }
        if (!nextDc) {
            continue;
        }
        // Skip common-tone dim7 (e.g. Cdim7 -> C).
        if (mod12(nextDc->rootPc - dc.rootPc) % 3 == 0) {
            continue;
        }
        const int newRootPc = mod12(nextDc->rootPc - 1);
        if (mod12(newRootPc - dc.rootPc) % 3 != 0) {
            continue;
        }

        const int oldBassPc = tpcIsValid(dc.bassTpc) ? mod12(tpc2pitch(dc.bassTpc)) : dc.rootPc;
        const int ascM2Tpc = tpcIsValid(nextDc->rootTpc) ? (nextDc->rootTpc + 5) : Tpc::TPC_INVALID;
        int newRootTpc = Tpc::TPC_INVALID;
        if (ascM2Tpc >= Tpc::TPC_MIN && ascM2Tpc <= Tpc::TPC_MAX && tpcIsValid(ascM2Tpc)
            && std::abs(int(tpc2alter(ascM2Tpc))) <= 1) {
            newRootTpc = ascM2Tpc;
        } else {
            newRootTpc = preferredTpcForPitchClass(newRootPc, evidences[wi].key, evidences[wi].tpcWeights, +1);
        }

        dc.rootPc = newRootPc;
        dc.rootTpc = newRootTpc;
        if (oldBassPc == newRootPc) {
            dc.bassTpc = Tpc::TPC_INVALID;
        } else {
            const int bRel = mod12(oldBassPc - newRootPc);
            const int dt = deriveBassTpcFromRoot(newRootTpc, bRel, dc.templateIdx);
            dc.bassTpc = tpcIsValid(dt) ? dt
                                        : preferredTpcForPitchClass(oldBassPc, evidences[wi].key, evidences[wi].tpcWeights, +1);
        }
    }

    // 5b. Chromatic passing bass attenuation on weak-beat windows.
    //     Keep real 1st inversions (bRel 3/4) and descending/ascending chromatic bass line cliches
    //     where the upper triad holds steady (APENDICE p.39).
    for (size_t wi = 1; wi + 1 < W; ++wi) {
        DetectedChord& dc = out[wi];
        const DetectedChord& prev = out[wi - 1];
        const DetectedChord& next = out[wi + 1];
        if (!dc.valid || !prev.valid || !next.valid) {
            continue;
        }
        if (!tpcIsValid(dc.bassTpc) || windows[wi].metricStrength >= 0.90) {
            continue;
        }
        const int curB = tpc2pitch(dc.bassTpc);
        const int prevB = tpcIsValid(prev.bassTpc) ? tpc2pitch(prev.bassTpc) : tpc2pitch(prev.rootTpc);
        const int nextB = tpcIsValid(next.bassTpc) ? tpc2pitch(next.bassTpc) : tpc2pitch(next.rootTpc);
        const bool chromStep = (curB - prevB == 1 && nextB - curB == 1)
                               || (curB - prevB == -1 && nextB - curB == -1);
        if (!chromStep) {
            continue;
        }
        const int bRel = mod12(curB - dc.rootPc);
        const bool isLineCliche = (dc.rootPc == prev.rootPc && (prev.rootPc == next.rootPc || bRel == 3 || bRel == 4 || bRel == 10 || bRel == 11));
        if ((bRel != 3 && bRel != 4) && !isLineCliche) {
            dc.bassTpc = Tpc::TPC_INVALID;
        }
    }

    // 5c. Arpeggio / ambiguous-dyad absorption within the same measure:
    //     When beat 1 only contains an incomplete dyad (e.g. {E, G} labeled Em missing B)
    //     and every sounded PC in beat 1 belongs to beat 2's full chord (e.g. C = {C, E, G}),
    //     unify beat 1 into beat 2's chord (e.g. E-G | C-E -> C/E -> C).
    for (size_t wi = 0; wi + 1 < W; ++wi) {
        DetectedChord& curDc = out[wi];
        const DetectedChord& next = out[wi + 1];
        if (!curDc.valid || !next.valid || curDc.rootPc == next.rootPc) {
            continue;
        }
        if (windows[wi].measure != windows[wi + 1].measure) {
            continue;
        }
        const WindowEvidence& ev = evidences[wi];
        int curDistinct = 0;
        bool curComplete = true;
        const ChordTemplate& curTmpl = CHORD_TEMPLATES[curDc.templateIdx];
        for (int k = 0; k < curTmpl.count; ++k) {
            if (ev.pcWeight[mod12(curDc.rootPc + curTmpl.intervals[k])] <= 0.01) {
                curComplete = false;
                break;
            }
        }
        if (curComplete) {
            continue;
        }
        const ChordTemplate& nextTmpl = CHORD_TEMPLATES[next.templateIdx];
        bool allInNext = true;
        for (int pc = 0; pc < 12; ++pc) {
            if (ev.pcWeight[pc] > 0.01) {
                ++curDistinct;
                if (!containsPitchClass(nextTmpl, next.rootPc, pc)) {
                    allInNext = false;
                    break;
                }
            }
        }
        if (curDistinct >= 1 && curDistinct <= 2 && allInNext) {
            curDc.rootPc = next.rootPc;
            curDc.rootTpc = next.rootTpc;
            curDc.templateIdx = next.templateIdx;
            // Recompute stable slash bass for the absorbed chord if applicable.
            curDc.bassTpc = Tpc::TPC_INVALID;
            if (ev.strongBassPitch != std::numeric_limits<int>::max() && ev.strongBassTpc != Tpc::TPC_INVALID) {
                const int bPc = mod12(ev.strongBassPitch);
                const double bassShare = (ev.bassTotalWeight > 0.0) ? (ev.bassPcWeight[bPc] / ev.bassTotalWeight) : 0.0;
                if (bPc != curDc.rootPc && containsPitchClass(nextTmpl, curDc.rootPc, bPc) && bassShare >= p.minStableBassShare) {
                    const int dt = deriveBassTpcFromRoot(curDc.rootTpc, mod12(bPc - curDc.rootPc), curDc.templateIdx);
                    curDc.bassTpc = tpcIsValid(dt) ? dt : ev.strongBassTpc;
                }
            }
        } else if (curDc.templateIdx == TMPL_MIN
                   && ev.pcWeight[mod12(curDc.rootPc + 7)] <= 0.01
                   && next.rootPc == mod12(curDc.rootPc + 3)
                   && next.templateIdx == TMPL_MAJ
                   && ev.strongBassPitch != std::numeric_limits<int>::max()
                   && mod12(ev.strongBassPitch) == next.rootPc) {
            // e.g. beat 1 {C, A} with C in bass (incomplete Am missing E) -> beat 2 C major: absorb into C.
            curDc.rootPc = next.rootPc;
            curDc.rootTpc = next.rootTpc;
            curDc.templateIdx = next.templateIdx;
            curDc.bassTpc = Tpc::TPC_INVALID;
        }
    }

    // 5c-bis. Backward ambiguous-dyad absorption within the same measure:
    //     When beat 2 only contains an incomplete dyad missing its 5th (e.g. {G, E} labeled Em missing B)
    //     and every sounded PC in beat 2 belongs to beat 1's chord (e.g. C / C6), unify into beat 1.
    for (size_t wi = 1; wi < W; ++wi) {
        DetectedChord& curDc = out[wi];
        const DetectedChord& prev = out[wi - 1];
        if (!curDc.valid || !prev.valid || curDc.rootPc == prev.rootPc) {
            continue;
        }
        if (windows[wi].measure != windows[wi - 1].measure) {
            continue;
        }
        const WindowEvidence& ev = evidences[wi];
        const ChordTemplate& curTmpl = CHORD_TEMPLATES[curDc.templateIdx];
        bool curComplete = true;
        for (int k = 0; k < curTmpl.count; ++k) {
            if (ev.pcWeight[mod12(curDc.rootPc + curTmpl.intervals[k])] <= 0.01) {
                curComplete = false;
                break;
            }
        }
        if (curComplete) {
            continue;
        }
        int curDistinct = 0;
        const ChordTemplate& prevTmpl = CHORD_TEMPLATES[prev.templateIdx];
        bool allInPrev = true;
        for (int pc = 0; pc < 12; ++pc) {
            if (ev.pcWeight[pc] > 0.01) {
                ++curDistinct;
                if (!containsPitchClass(prevTmpl, prev.rootPc, pc)) {
                    allInPrev = false;
                    break;
                }
            }
        }
        if (curDistinct >= 1 && curDistinct <= 2 && allInPrev) {
            curDc.rootPc = prev.rootPc;
            curDc.rootTpc = prev.rootTpc;
            curDc.templateIdx = prev.templateIdx;
            curDc.bassTpc = Tpc::TPC_INVALID;
        }
    }

    // 5c-ter. Incomplete minor triad missing 5th directly adjacent to a chord whose root is
    //     the minor 3rd/b6th below (e.g. {E, G} labeled Em next to C major, or {B, D} missing F#).
    for (size_t wi = 0; wi < W; ++wi) {
        DetectedChord& curDc = out[wi];
        if (!curDc.valid || curDc.templateIdx != TMPL_MIN) {
            continue;
        }
        const WindowEvidence& ev = evidences[wi];
        if (ev.pcWeight[mod12(curDc.rootPc + 7)] > 0.01) {
            continue;
        }
        // Check if beat-1 incomplete minor triad (e.g. {C, A} labeled Am) has the following
        // relative-major root (C) in the bass on beat 1 -> absorb into C (C-A-G-E -> C).
        if (wi + 1 < W && windows[wi].measure == windows[wi + 1].measure
            && out[wi + 1].valid && out[wi + 1].rootPc == mod12(curDc.rootPc + 3)
            && (out[wi + 1].templateIdx == TMPL_MAJ || out[wi + 1].templateIdx == TMPL_MAJ6
                || out[wi + 1].templateIdx == TMPL_DOM7 || out[wi + 1].templateIdx == TMPL_MAJ7)
            && ev.distinctPcs <= 2 && ev.bassPcWeight[out[wi + 1].rootPc] > 0.01) {
            curDc.rootPc = out[wi + 1].rootPc;
            curDc.rootTpc = out[wi + 1].rootTpc;
            curDc.templateIdx = out[wi + 1].templateIdx;
            curDc.bassTpc = Tpc::TPC_INVALID;
            continue;
        }
        // Check if neighboring chord in same/adjacent bar is the relative major (rootPc - 3)
        // and covers our tones, or if the b5th sounded in the previous window (same measure).
        const int relMajRoot = mod12(curDc.rootPc + 8); // e.g. Em (4) -> C (0)
        auto matchesRelMaj = [&](size_t j) {
            return out[j].valid && !windows[std::max(wi, j)].hasSectionBoundary
                   && out[j].rootPc == relMajRoot
                   && (out[j].templateIdx == TMPL_MAJ || out[j].templateIdx == TMPL_MAJ6
                       || out[j].templateIdx == TMPL_DOM7 || out[j].templateIdx == TMPL_MAJ7);
        };
        const bool neighborHasC = (wi > 0 && matchesRelMaj(wi - 1)) || (wi + 1 < W && matchesRelMaj(wi + 1));
        if (neighborHasC && ev.pcWeight[mod12(curDc.rootPc + 7)] <= 0.01) {
            const size_t src = (wi > 0 && matchesRelMaj(wi - 1)) ? (wi - 1) : (wi + 1);
            curDc.rootPc = out[src].rootPc;
            curDc.rootTpc = out[src].rootTpc;
            curDc.templateIdx = out[src].templateIdx;
            curDc.bassTpc = Tpc::TPC_INVALID;
        }
    }

    // 5d. Same-root 7th persistence (blues / ragtime ostinato smoothing):
    //     In a contiguous run of same-root chords (e.g. F -> F7 -> F -> F7 -> F, or C -> C7 -> C)
    //     with no contradicting major-7th / third, sustain the dominant7 / minor7 quality so the
    //     label doesn't flicker every time the melody leaves the 7th for a beat.
    //     Also smooth brief passing-bass maj7 / weak 6th flickers back into plain major.
    auto sameBarDist = [&](size_t a, size_t b) -> int {
        int bars = 0;
        const Measure* prevM = windows[a].measure;
        for (size_t k = a + 1; k <= b; ++k) {
            if (windows[k].measure != prevM) {
                ++bars;
                prevM = windows[k].measure;
            }
        }
        return bars;
    };
    for (size_t wi = 0; wi < W;) {
        if (!out[wi].valid) {
            ++wi;
            continue;
        }
        const int runRoot = out[wi].rootPc;
        const bool runIsMajFamily = (out[wi].templateIdx == TMPL_MAJ || out[wi].templateIdx == TMPL_DOM7);
        const bool runIsMinFamily = (out[wi].templateIdx == TMPL_MIN || out[wi].templateIdx == TMPL_MIN7);
        if (!runIsMajFamily && !runIsMinFamily) {
            ++wi;
            continue;
        }
        const int target7Tmpl = runIsMajFamily ? TMPL_DOM7 : TMPL_MIN7;
        const int plainTmpl = runIsMajFamily ? TMPL_MAJ : TMPL_MIN;
        const int maj7Pc = mod12(runRoot + 11);

        std::vector<size_t> runIdx;
        std::vector<size_t> sevIdx;
        bool hasConflict = false;
        size_t j = wi;
        int silentGap = 0;
        while (j < W) {
            if (j > wi && windows[j].hasSectionBoundary) {
                break;
            }
            if (!out[j].valid) {
                if (++silentGap > 1) {
                    break;
                }
                ++j;
                continue;
            }
            silentGap = 0;
            if (out[j].rootPc != runRoot || (out[j].templateIdx != plainTmpl && out[j].templateIdx != target7Tmpl)) {
                break;
            }
            if (evidences[j].totalWeight > 0.01 && evidences[j].pcWeight[maj7Pc] > 0.12 * evidences[j].totalWeight) {
                hasConflict = true;
            }
            runIdx.push_back(j);
            if (out[j].templateIdx == target7Tmpl) {
                sevIdx.push_back(j);
            }
            ++j;
        }
        if (!hasConflict && !sevIdx.empty() && runIdx.size() >= 2) {
            for (size_t idx : runIdx) {
                if (out[idx].templateIdx != plainTmpl) {
                    continue;
                }
                bool near7 = false;
                for (size_t sIdx : sevIdx) {
                    const size_t lo = std::min(idx, sIdx);
                    const size_t hi = std::max(idx, sIdx);
                    if (sameBarDist(lo, hi) <= 4) {
                        near7 = true;
                        break;
                    }
                }
                if (near7) {
                    out[idx].templateIdx = target7Tmpl;
                }
            }
        }
        wi = (j > wi) ? j : (wi + 1);
    }

    // 5d-bis. Brief passing-tone maj7 / weak-6th smoothing inside a plain major chord bar.
    for (size_t wi = 0; wi < W; ++wi) {
        DetectedChord& curDc = out[wi];
        if (!curDc.valid) {
            continue;
        }
        if (curDc.templateIdx == TMPL_MAJ7 || curDc.templateIdx == TMPL_MAJ6) {
            const int extPc = mod12(curDc.rootPc + (curDc.templateIdx == TMPL_MAJ7 ? 11 : 9));
            const WindowEvidence& ev = evidences[wi];
            const bool weakExt = (ev.totalWeight > 0.01 && ev.pcWeight[extPc] < 0.25 * ev.totalWeight);
            const bool prevSameMaj = (wi > 0 && out[wi - 1].valid && !windows[wi].hasSectionBoundary
                                      && out[wi - 1].rootPc == curDc.rootPc && out[wi - 1].templateIdx == TMPL_MAJ);
            const bool nextSameMaj = (wi + 1 < W && out[wi + 1].valid && !windows[wi + 1].hasSectionBoundary
                                      && out[wi + 1].rootPc == curDc.rootPc && out[wi + 1].templateIdx == TMPL_MAJ);
            if (weakExt && (prevSameMaj || nextSameMaj)) {
                curDc.templateIdx = TMPL_MAJ;
            }
        }
    }

    return out;
}

static std::vector<NoteSpan> collectNoteSpans(const Score* score, int rangeStartTick, int rangeEndTick)
{
    std::vector<NoteSpan> spans;
    if (!score) {
        return spans;
    }

    const staff_idx_t nStaves = score->nstaves();
    const bool hasMultipleStaves = nStaves > 1;
    const int lookbackTick = std::max(0, rangeStartTick - Constants::DIVISION * 16);

    std::map<std::pair<track_idx_t, int>, size_t> activeTies;

    for (Segment* seg = score->firstSegment(SegmentType::ChordRest); seg; seg = seg->next1(SegmentType::ChordRest)) {
        const int segTick = seg->tick().ticks();
        if (segTick >= rangeEndTick) {
            break;
        }
        if (segTick < lookbackTick) {
            continue;
        }

        const size_t nTracks = nStaves * VOICES;
        for (track_idx_t tr = 0; tr < nTracks; ++tr) {
            EngravingItem* el = seg->element(tr);
            if (!el || !el->isChord()) {
                continue;
            }
            const Chord* chord = toChord(el);
            const staff_idx_t sIdx = tr / VOICES;
            bool isBassStaff = true;
            if (hasMultipleStaves) {
                if (nStaves >= 4) {
                    const Staff* st = score->staff(sIdx);
                    const ClefType ct = st ? st->clef(seg->tick()) : ClefType::G;
                    isBassStaff = (ct == ClefType::F || ct == ClefType::F_8VA || ct == ClefType::F_15MA
                                   || ct == ClefType::F8_VB || ct == ClefType::F15_MB || ct == ClefType::F_B);
                } else {
                    isBassStaff = (sIdx > 0);
                }
            }
            const int durTicks = std::max(1, chord->actualTicks().ticks());
            const int endTick = segTick + durTicks;

            for (const Note* note : chord->notes()) {
                if (!note) {
                    continue;
                }
                const int pitch = note->pitch();
                const int tpc = note->tpc1();
                if (!tpcIsValid(tpc) || pitch < 0) {
                    continue;
                }

                const auto key = std::make_pair(tr, pitch);
                if (note->tieBack()) {
                    auto it = activeTies.find(key);
                    if (it != activeTies.end() && spans[it->second].endTick >= segTick - 2) {
                        spans[it->second].endTick = std::max(spans[it->second].endTick, endTick);
                        continue;
                    }
                }

                NoteSpan span;
                span.startTick = segTick;
                span.endTick = endTick;
                span.pitch = pitch;
                span.tpc = tpc;
                span.staffIdx = sIdx;
                span.isBassStaff = isBassStaff;
                activeTies[key] = spans.size();
                spans.push_back(span);
            }
        }
    }

    return spans;
}

static void resolveRange(const Score* score, const Fraction& startTick, const Fraction& endTick,
                         int& outStart, int& outEnd)
{
    const Measure* firstM = score->firstMeasure();
    const Measure* lastM = score->lastMeasure();
    if (!firstM || !lastM) {
        outStart = 0;
        outEnd = 0;
        return;
    }

    const int scoreStart = firstM->tick().ticks();
    const int scoreEnd = lastM->endTick().ticks();
    outStart = (startTick >= Fraction(0, 1)) ? std::max(scoreStart, startTick.ticks()) : scoreStart;
    outEnd = (endTick >= Fraction(0, 1) && endTick > startTick) ? std::min(scoreEnd, endTick.ticks()) : scoreEnd;
}

// =========================================================================
// Tonal Function (Roman Numeral) Classification
// =========================================================================

struct EmittedChord {
    Measure* measure = nullptr;
    Fraction attachTick;
    int rootPc = -1;
    int templateIdx = -1;
    int rootTpc = Tpc::TPC_INVALID;
    int bassTpc = Tpc::TPC_INVALID;
    uint16_t pcMask = 0;
    Key key = Key::C;
};

struct LocalKey {
    int tonicPc = 0;
    bool isMinor = false;
};

static bool isMajNoDom7Tmpl(int t)
{
    return t == TMPL_MAJ || t == TMPL_AUG || t == TMPL_SUS2 || t == TMPL_SUS4
           || t == TMPL_MAJ7 || t == TMPL_MAJ6;
}

static bool isDomTmpl(int t)
{
    // Strictly dominant-7th qualities (plain triads I/IV/V are handled by isDomTriadOrSeventh).
    return t == TMPL_DOM7 || t == TMPL_AUG7 || t == TMPL_7B5 || t == TMPL_7SUS4;
}

static bool isDomTriadOrSeventh(int t)
{
    return t == TMPL_MAJ || t == TMPL_AUG || t == TMPL_SUS4 || isDomTmpl(t);
}

static bool isMinTmpl(int t)
{
    return t == TMPL_MIN || t == TMPL_MIN7 || t == TMPL_MMAJ7 || t == TMPL_MIN6;
}

static bool isDimTmpl(int t)
{
    return t == TMPL_DIM || t == TMPL_M7B5 || t == TMPL_DIM7;
}

static bool isTriadTmpl(int t)
{
    // Pure triads that take 6 / 6/4 figured-bass inversions (NOT sus2/sus4 which keep explicit sus labels).
    return t == TMPL_MAJ || t == TMPL_MIN || t == TMPL_DIM || t == TMPL_AUG;
}

static int bassIntervalFromRoot(const EmittedChord& dc)
{
    if (!tpcIsValid(dc.bassTpc) || dc.bassTpc == dc.rootTpc) {
        return 0;
    }
    return mod12(tpc2pitch(dc.bassTpc) - tpc2pitch(dc.rootTpc));
}

static int effectiveBassPc(const EmittedChord& dc)
{
    if (tpcIsValid(dc.bassTpc)) {
        return mod12(tpc2pitch(dc.bassTpc));
    }
    return dc.rootPc;
}

static String romanSuffix(int t, bool useDegForDim)
{
    switch (t) {
    case TMPL_MAJ:   return u"";
    case TMPL_MIN:   return u"";
    case TMPL_DIM:   return useDegForDim ? u"\u00B0" : u"\u266D5"; // ° or ♭5
    case TMPL_AUG:   return u"+";
    case TMPL_SUS2:  return u"sus2";
    case TMPL_SUS4:  return u"sus4";
    case TMPL_DOM7:  return u"7";
    case TMPL_MAJ7:  return u"maj7";
    case TMPL_MIN7:  return u"7";
    case TMPL_M7B5:  return u"\u00F8";  // ø (half-diminished)
    case TMPL_DIM7:  return u"\u00B07"; // °7 (diminished 7th)
    case TMPL_MAJ6:  return u"(6)";     // disambiguates maj6 from 1st-inversion triad I6
    case TMPL_AUG7:  return u"+7";
    case TMPL_MMAJ7: return u"(maj7)";
    case TMPL_MIN6:  return u"(6)";     // disambiguates m6 from 1st-inversion triad i6
    case TMPL_7SUS4: return u"7sus4";
    case TMPL_7B5:   return u"7\u266D5";
    default:         return u"";
    }
}

/// Formats `[acc][Numeral][quality(+,ø,°,maj)][figure][/target]` per figured-bass rules.
/// Reserves bare `6` exclusively for 1st-inversion triads; major-6th/m6 use `(6)`, sus keeps explicit label.
static String formatRoman(const String& numeral, int t, bool useDegForDim, int bassRel,
                          const char16_t* target = u"")
{
    if (bassRel <= 0 || t == TMPL_MAJ6 || t == TMPL_MIN6
        || t == TMPL_SUS2 || t == TMPL_SUS4 || t == TMPL_7SUS4) {
        return numeral + romanSuffix(t, useDegForDim) + target;
    }

    String fig;
    if (isTriadTmpl(t)) {
        if (bassRel == 3 || bassRel == 4) {
            fig = u"6";
        } else if (bassRel == 6 || bassRel == 7 || bassRel == 8) {
            fig = u"6/4";
        }
    } else {
        if (bassRel == 3 || bassRel == 4) {
            fig = u"6/5";
        } else if (bassRel == 6 || bassRel == 7) {
            fig = u"4/3";
        } else if (bassRel == 9 || bassRel == 10 || bassRel == 11) {
            fig = u"4/2";
        }
    }

    if (fig.isEmpty()) {
        return numeral + romanSuffix(t, useDegForDim) + target;
    }

    String qual;
    if (t == TMPL_DIM) {
        qual = u"\u00B0";
    } else if (t == TMPL_AUG) {
        qual = u"+";
    } else if (t == TMPL_MAJ7) {
        qual = u"maj";
    } else if (t == TMPL_MMAJ7) {
        qual = u"(maj)";
    } else if (t == TMPL_M7B5) {
        qual = u"\u00F8";
    } else if (t == TMPL_DIM7) {
        qual = u"\u00B0";
    } else if (t == TMPL_AUG7) {
        qual = u"+";
    } else if (t == TMPL_7B5) {
        qual = u"(\u266D5)";
    }

    return numeral + qual + fig + target;
}

static bool isDiatonicInKey(int rootPc, int t, int tonicPc, bool isMinor, bool& outIsTonic)
{
    const int rel = mod12(rootPc - tonicPc);
    outIsTonic = false;
    if (!isMinor) {
        if (rel == 0 && isMajNoDom7Tmpl(t)) {
            outIsTonic = true;
            return true;
        }
        return (rel == 2 && isMinTmpl(t))
               || (rel == 4 && isMinTmpl(t))
               || (rel == 5 && isMajNoDom7Tmpl(t))
               || (rel == 7 && isDomTriadOrSeventh(t))
               || (rel == 7 && (t == TMPL_SUS2 || t == TMPL_MAJ6))
               || (rel == 9 && isMinTmpl(t))
               || (rel == 11 && (t == TMPL_DIM || t == TMPL_M7B5));
    }
    if (rel == 0 && isMinTmpl(t)) {
        outIsTonic = true;
        return true;
    }
    return (rel == 2 && (t == TMPL_DIM || t == TMPL_M7B5))
           || (rel == 3 && (isMajNoDom7Tmpl(t) || t == TMPL_AUG)) // incl. harmonic minor ♭III+
           || (rel == 5 && isMinTmpl(t))
           || (rel == 7 && (isMinTmpl(t) || isDomTriadOrSeventh(t))) // incl. harmonic minor V
           || (rel == 8 && isMajNoDom7Tmpl(t))
           || (rel == 10 && (t == TMPL_MAJ || t == TMPL_SUS2 || t == TMPL_SUS4
                             || t == TMPL_DOM7 || t == TMPL_MAJ6 || t == TMPL_AUG7 || t == TMPL_7SUS4))
           || (rel == 11 && isDimTmpl(t)); // incl. harmonic minor vii°
}

static bool isGeneratedKeyMarker(const EngravingItem* item)
{
    if (!item || !item->isStaffText() || item->staffIdx() != 0) {
        return false;
    }
    const StaffText* st = toStaffText(item);
    if (st->frameType() != FrameType::SQUARE) {
        return false;
    }
    const Color c = st->color();
    if (c.red() != 0x4D || c.green() != 0x55 || c.blue() != 0x62) {
        return false;
    }
    const String txt = st->plainText().simplified();
    // Matches "(→ )?<noteName> (Mayor|menor|Major|minor)" (ASCII b/# and Unicode ♭/♯)
    static const std::wregex KEY_MARKER_RE(
        L"^(\u2192\\s+)?([A-G]|Do|Re|Mi|Fa|Sol|La|Si)[b#\u266D\u266F]?\\s+(Mayor|menor|Major|minor)$");
    return std::regex_match(txt.toStdWString(), KEY_MARKER_RE);
}

static int tonicTpcForKey(int tonicPc, bool isMinor)
{
    // Standard spelling by key signature (prefer common flat/sharp spellings)
    static constexpr int MAJ_TPC[12] = {
        Tpc::TPC_C, Tpc::TPC_D_B, Tpc::TPC_D, Tpc::TPC_E_B, Tpc::TPC_E, Tpc::TPC_F,
        Tpc::TPC_F_S, Tpc::TPC_G, Tpc::TPC_A_B, Tpc::TPC_A, Tpc::TPC_B_B, Tpc::TPC_B
    };
    static constexpr int MIN_TPC[12] = {
        Tpc::TPC_C, Tpc::TPC_C_S, Tpc::TPC_D, Tpc::TPC_E_B, Tpc::TPC_E, Tpc::TPC_F,
        Tpc::TPC_F_S, Tpc::TPC_G, Tpc::TPC_G_S, Tpc::TPC_A, Tpc::TPC_B_B, Tpc::TPC_B
    };
    const int p = mod12(tonicPc);
    return isMinor ? MIN_TPC[p] : MAJ_TPC[p];
}

static String formatKeyMarkerText(int tonicPc, bool isMinor, NoteSpellingType spelling, bool isChange)
{
    const int tpc = tonicTpcForKey(tonicPc, isMinor);
    String name = tpc2name(tpc, spelling, NoteCaseType::CAPITAL);
    name.replace(u"b", u"\u266D");
    name.replace(u"#", u"\u266F");
    String modeStr;
    if (spelling == NoteSpellingType::SOLFEGGIO) {
        modeStr = isMinor ? u"menor" : u"Mayor";
    } else {
        modeStr = isMinor ? u"minor" : u"Major";
    }
    return (isChange ? String(u"\u2192 ") : String()) + name + u" " + modeStr;
}

static void insertKeyMarker(Score* score, Segment* seg, const String& markerText)
{
    if (!score || !seg || markerText.isEmpty()) {
        return;
    }
    StaffText* st = Factory::createStaffText(seg, TextStyleType::STAFF);
    st->setTrack(0);
    st->setPlacement(PlacementV::ABOVE);
    st->setProperty(Pid::PLAY, false);
    st->setAutoplace(true);
    st->setXmlText(markerText);
    st->setFamily(u"Edwin");
    st->setPropertyFlags(Pid::FONT_FACE, PropertyFlags::UNSTYLED);
    st->setBold(true);
    st->setPropertyFlags(Pid::FONT_STYLE, PropertyFlags::UNSTYLED);
    st->setSize(8.2);
    st->setPropertyFlags(Pid::FONT_SIZE, PropertyFlags::UNSTYLED);
    st->setColor(Color(0x4D, 0x55, 0x62)); // #4D5562
    st->setPropertyFlags(Pid::COLOR, PropertyFlags::UNSTYLED);
    st->setAlign(Align(AlignH::LEFT, AlignV::BASELINE));
    st->setPosition(AlignH::LEFT);
    st->setPropertyFlags(Pid::POSITION, PropertyFlags::UNSTYLED);
    st->setFrameType(FrameType::SQUARE);
    st->setPropertyFlags(Pid::FRAME_TYPE, PropertyFlags::UNSTYLED);
    st->setFrameRound(Spatium(3.0));
    st->setPropertyFlags(Pid::FRAME_ROUND, PropertyFlags::UNSTYLED);
    st->setFrameWidth(Spatium(0.08));
    st->setPropertyFlags(Pid::FRAME_WIDTH, PropertyFlags::UNSTYLED);
    st->setPaddingWidth(Spatium(0.25));
    st->setPropertyFlags(Pid::FRAME_PADDING, PropertyFlags::UNSTYLED);
    st->setFrameColor(Color(0xC8, 0xCD, 0xD6)); // #C8CDD6
    st->setPropertyFlags(Pid::FRAME_FG_COLOR, PropertyFlags::UNSTYLED);
    st->setBgColor(Color(0xF8, 0xF9, 0xFB)); // soft neutral pill tint
    st->setPropertyFlags(Pid::FRAME_BG_COLOR, PropertyFlags::UNSTYLED);
    st->setParent(seg);
    score->doUndoAddElement(st);
}

static bool hasSectionBoundaryBetween(const Measure* prevM, const Measure* curM)
{
    if (!curM) {
        return false;
    }
    if (curM->repeatStart()) {
        return true;
    }
    if (!prevM || prevM == curM) {
        return false;
    }
    for (const Measure* pm = prevM; pm && pm != curM; pm = pm->nextMeasure()) {
        if (pm != prevM && pm->repeatStart()) {
            return true;
        }
        if (pm->repeatEnd() || pm->sectionBreak()) {
            return true;
        }
        const BarLineType bt = pm->endBarLineType();
        if (bt == BarLineType::DOUBLE
            || bt == BarLineType::END_REPEAT
            || bt == BarLineType::END_START_REPEAT
            || bt == BarLineType::END) {
            return true;
        }
    }
    return false;
}

/// Checks whether a secondary dominant V/target resolves directly (to target),
/// deceptively (to vi/target = target+9), or via a valid dominant chain (V/target -> V/next -> next)
/// within the same section.
static bool hasValidSecondaryDomResolution(int domRel,
                                           int targetRel,
                                           const EmittedChord* nextDc,
                                           const EmittedChord* nextDc2,
                                           int tonicPc)
{
    if (!nextDc) {
        return false;
    }
    const int nextRel = mod12(nextDc->rootPc - tonicPc);
    const int nextT = nextDc->templateIdx;
    // Direct resolution to tonicized target or deceptive resolution (+9 semitones = vi/target).
    if (nextRel == targetRel) {
        return true;
    }
    if (nextRel == mod12(targetRel + 9) && isMinTmpl(nextT)) {
        return true;
    }
    // Same-root quality sustain/change followed by target (e.g. V/ii -> V7/ii -> ii).
    if (nextRel == domRel && nextDc2 && mod12(nextDc2->rootPc - tonicPc) == targetRel) {
        return true;
    }
    // Secondary dominant chain (e.g. V/V -> V7/I -> I, or V/vi -> V/ii -> ii).
    if (nextRel == targetRel && isDomTriadOrSeventh(nextT)) {
        return true;
    }
    // V/V -> I6/4 -> V cadential 6/4 interpolation.
    if (targetRel == 7 && nextRel == 0 && (nextT == TMPL_MAJ || nextT == TMPL_MIN)
        && effectiveBassPc(*nextDc) == mod12(tonicPc + 7)) {
        return true;
    }
    return false;
}

static bool hasValidSubV7Resolution(int targetRel,
                                    const EmittedChord* nextDc,
                                    const EmittedChord* nextDc2,
                                    int tonicPc)
{
    if (nextDc && mod12(nextDc->rootPc - tonicPc) == targetRel) {
        return true;
    }
    if (nextDc && nextDc2 && mod12(nextDc2->rootPc - tonicPc) == targetRel
        && (nextDc->templateIdx == TMPL_DOM7 || nextDc->templateIdx == TMPL_SUS4 || nextDc->templateIdx == TMPL_7SUS4)) {
        return true;
    }
    return false;
}

static bool isRelatedSecondaryII(int rel, int t, int nextRel, int nextT, bool isMinor)
{
    if (!isDomTriadOrSeventh(nextT)) {
        return false;
    }
    const bool isSubdomPrep = (isMinTmpl(t) || t == TMPL_DIM || t == TMPL_M7B5);
    if (!isMinor) {
        if (rel == 4 && isSubdomPrep && nextRel == 9) { return true; } // ii/ii
        if (rel == 6 && isSubdomPrep && nextRel == 11) { return true; } // ii/iii
        if (rel == 7 && isMinTmpl(t) && nextRel == 0 && isDomTmpl(nextT)) { return true; } // ii/IV
        if (rel == 9 && isSubdomPrep && nextRel == 2) { return true; } // ii/V (allows ø/dim!)
        if (rel == 11 && isSubdomPrep && nextRel == 4) { return true; } // ii/vi
    } else {
        if (rel == 7 && isSubdomPrep && nextRel == 0 && isDomTmpl(nextT)) { return true; } // ii/iv
        if (rel == 9 && isSubdomPrep && nextRel == 2) { return true; } // ii/V
        if (rel == 10 && isMinTmpl(t) && nextRel == 3 && isDomTmpl(nextT)) { return true; } // ii/bVI
        if (rel == 0 && isMinTmpl(t) && nextRel == 5 && isDomTmpl(nextT)) { return true; } // ii/bVII
        if (rel == 5 && isMinTmpl(t) && nextRel == 10 && isDomTmpl(nextT)) { return true; } // ii/bIII
    }
    return false;
}

/// Post-key-detection polish:
///  1. Symmetrical aug (TMPL_AUG) root disambiguation using the Viterbi-detected local key.
///  2. Function-aware flat spelling for bVI / bII / bIII / bVII (e.g. G#maj7 -> Abmaj7 in C major).
static void polishAugAndEnharmonicSpelling(std::vector<EmittedChord>& chords,
                                           const std::vector<LocalKey>& localKeys)
{
    static constexpr int FLAT_TPC[12] = {
        Tpc::TPC_C, Tpc::TPC_D_B, Tpc::TPC_D, Tpc::TPC_E_B, Tpc::TPC_E, Tpc::TPC_F,
        Tpc::TPC_G_B, Tpc::TPC_G, Tpc::TPC_A_B, Tpc::TPC_A, Tpc::TPC_B_B, Tpc::TPC_B
    };

    auto deriveBassTpc = [](int rootTpc, int bRel, int tmplIdx) -> int {
        if (!tpcIsValid(rootTpc)) {
            return Tpc::TPC_INVALID;
        }
        int derived = Tpc::TPC_INVALID;
        switch (bRel) {
        case 2: derived = rootTpc + 2; break;
        case 3: derived = rootTpc - 3; break;
        case 4: derived = rootTpc + 4; break;
        case 5: derived = rootTpc - 1; break;
        case 6: derived = rootTpc - 6; break;
        case 7: derived = rootTpc + 1; break;
        case 8: derived = rootTpc + 8; break;
        case 9: derived = (tmplIdx == TMPL_DIM7) ? (rootTpc - 9) : (rootTpc + 3); break;
        case 10: derived = rootTpc - 2; break;
        case 11: derived = rootTpc + 5; break;
        default: break;
        }
        return (derived >= Tpc::TPC_MIN && derived <= Tpc::TPC_MAX && tpcIsValid(derived))
               ? derived : Tpc::TPC_INVALID;
    };

    const size_t N = chords.size();
    for (size_t i = 0; i < N; ++i) {
        EmittedChord& ec = chords[i];
        const LocalKey& lk = localKeys[i];
        const int oldBassPc = tpcIsValid(ec.bassTpc) ? mod12(tpc2pitch(ec.bassTpc)) : ec.rootPc;

        // 1. Augmented triad enharmonic root disambiguation in detected local key.
        if (ec.templateIdx == TMPL_AUG) {
            const EmittedChord* nextDc = (i + 1 < N && !hasSectionBoundaryBetween(ec.measure, chords[i + 1].measure))
                                         ? &chords[i + 1] : nullptr;
            const int cands[3] = { ec.rootPc, mod12(ec.rootPc + 4), mod12(ec.rootPc + 8) };
            int bestRoot = ec.rootPc;
            int bestPrio = -1;
            for (int candR : cands) {
                const int rel = mod12(candR - lk.tonicPc);
                int prio = 0;
                if (rel == 7) {
                    prio = 4; // V+
                } else if (!lk.isMinor && rel == 0 && nextDc && mod12(nextDc->rootPc - candR) == 5) {
                    prio = 3; // I+ -> IV
                } else if ((!lk.isMinor && rel == 5) || (lk.isMinor && rel == 3)) {
                    prio = 2; // IV+ or harmonic minor bIII+
                } else if (candR == ec.rootPc && candR == oldBassPc) {
                    prio = 1;
                }
                if (prio > bestPrio) {
                    bestPrio = prio;
                    bestRoot = candR;
                }
            }
            if (bestRoot != ec.rootPc) {
                ec.rootPc = bestRoot;
                ec.rootTpc = FLAT_TPC[mod12(bestRoot)];
                if (oldBassPc == bestRoot) {
                    ec.bassTpc = Tpc::TPC_INVALID;
                } else {
                    const int dt = deriveBassTpc(ec.rootTpc, mod12(oldBassPc - bestRoot), ec.templateIdx);
                    ec.bassTpc = tpcIsValid(dt) ? dt : FLAT_TPC[mod12(oldBassPc)];
                }
            }
        }

        // 2. Function-aware flat spelling for bII, bIII, bVI, bVII (fixes G#maj7 -> Abmaj7, C#maj7 -> Dbmaj7).
        const int rel = mod12(ec.rootPc - lk.tonicPc);
        const bool isFlatDegree = (rel == 1 && (isMajNoDom7Tmpl(ec.templateIdx) || ec.templateIdx == TMPL_DOM7))
                                  || (rel == 3 && (isMajNoDom7Tmpl(ec.templateIdx) || ec.templateIdx == TMPL_DOM7))
                                  || (rel == 8 && (isMajNoDom7Tmpl(ec.templateIdx) || ec.templateIdx == TMPL_DOM7))
                                  || (rel == 10 && (isMajNoDom7Tmpl(ec.templateIdx) || ec.templateIdx == TMPL_DOM7));
        if (isFlatDegree && tpcIsValid(ec.rootTpc) && static_cast<int>(tpc2alter(ec.rootTpc)) > 0) {
            ec.rootTpc = FLAT_TPC[mod12(ec.rootPc)];
            if (tpcIsValid(ec.bassTpc)) {
                const int bRel = mod12(oldBassPc - ec.rootPc);
                const int dt = deriveBassTpc(ec.rootTpc, bRel, ec.templateIdx);
                ec.bassTpc = tpcIsValid(dt) ? dt : FLAT_TPC[mod12(oldBassPc)];
            }
        }
    }
}

/// Two-pass global Viterbi DP over all 24 keys (12 major + 12 minor) across the entire emitted score.
/// Calibrated per spec #28 so brief ragtime chromaticism stays anchored in the home key while
/// written KeySig changes and genuine long unwritten modulations switch cleanly.
static std::vector<LocalKey> detectKeysViterbi(const std::vector<EmittedChord>& chords)
{
    const size_t N = chords.size();
    std::vector<LocalKey> out(N, LocalKey { 0, false });
    if (N == 0) {
        return out;
    }

    // Pass 1: feature extraction across all emitted chords 0..N-1.
    std::vector<bool> hasKeySigChange(N, false);
    std::vector<bool> hasDoubleBarOrRepeat(N, false);
    for (size_t i = 1; i < N; ++i) {
        hasKeySigChange[i] = (chords[i].key != chords[i - 1].key);
        hasDoubleBarOrRepeat[i] = hasSectionBoundaryBetween(chords[i - 1].measure, chords[i].measure);
    }

    auto isTonicInKey = [](const EmittedChord& c, int tonicPc, bool isMinor) -> bool {
        const int rel = mod12(c.rootPc - tonicPc);
        if (rel != 0) {
            return false;
        }
        return (!isMinor && isMajNoDom7Tmpl(c.templateIdx))
               || (isMinor && isMinTmpl(c.templateIdx));
    };

    auto chordClassCost = [&](size_t i, int tonicPc, bool isMinor) -> double {
        const EmittedChord& dc = chords[i];
        const EmittedChord* nextDc = (i + 1 < N) ? &chords[i + 1] : nullptr;
        const EmittedChord* nextDc2 = (i + 2 < N) ? &chords[i + 2] : nullptr;
        const int rel = mod12(dc.rootPc - tonicPc);
        const int t = dc.templateIdx;
        const int bPc = effectiveBassPc(dc);
        const bool hasNext = (nextDc != nullptr);
        const int nextRel = hasNext ? mod12(nextDc->rootPc - tonicPc) : -1;
        const int nextT = hasNext ? nextDc->templateIdx : -1;
        const int nextBassPc = hasNext ? effectiveBassPc(*nextDc) : -1;
        const bool hasNext2 = (nextDc2 != nullptr);
        const int next2Rel = hasNext2 ? mod12(nextDc2->rootPc - tonicPc) : -1;

        const int prevRel = (i > 0) ? mod12(chords[i - 1].rootPc - tonicPc) : -1;
        const bool nextInSameSec = hasNext && !hasDoubleBarOrRepeat[i + 1];
        const bool next2InSameSec = hasNext2 && nextInSameSec && !hasDoubleBarOrRepeat[i + 2];
        const EmittedChord* sNext = nextInSameSec ? nextDc : nullptr;
        const EmittedChord* sNext2 = next2InSameSec ? nextDc2 : nullptr;

        // 1. Tonic / diatonic (incl. harmonic minor V, V7, vii°, vii°7, ♭III+, ♭VII+7)
        bool isTonic = false;
        if (isDiatonicInKey(dc.rootPc, t, tonicPc, isMinor, isTonic)) {
            return isTonic ? -0.45 : 0.00;
        }

        // 1b. Related secondary ii/x (synced with classifyRomanNumeral)
        if (sNext && isRelatedSecondaryII(rel, t, mod12(sNext->rootPc - tonicPc), sNext->templateIdx, isMinor)) {
            return 0.70;
        }

        // 1c. Neapolitan ♭II (no longer penalized as 2.50 foreign!)
        if (rel == 1 && isMajNoDom7Tmpl(t)) {
            return 0.95;
        }

        // 2. Augmented sixth (It+6 / Fr+6 / Ger+6 resolving to V or cadential I6/4)
        if (sNext) {
            const int b6 = mod12(tonicPc + 8);
            const int t1 = tonicPc;
            const int s4 = mod12(tonicPc + 6);
            const int d2 = mod12(tonicPc + 2);
            const int b3 = mod12(tonicPc + 3);
            const int sNextRel = mod12(sNext->rootPc - tonicPc);
            const int sNextT = sNext->templateIdx;
            const int sNextBassPc = effectiveBassPc(*sNext);
            const bool resolvesToV = (sNextRel == 7 && isDomTriadOrSeventh(sNextT));
            const bool resolvesToCad64 = (sNextRel == 0 && (sNextT == TMPL_MAJ || sNextT == TMPL_MIN)
                                          && sNextBassPc == mod12(tonicPc + 7));
            auto hasPc = [&](int p) { return (dc.pcMask & uint16_t(1u << p)) != 0; };
            if ((bPc == b6 || dc.rootPc == b6) && (resolvesToV || resolvesToCad64)
                && hasPc(b6) && hasPc(t1) && hasPc(s4)) {
                const bool hasD2 = hasPc(d2);
                const bool hasB3 = hasPc(b3);
                if (hasD2 != hasB3 || (!hasD2 && !hasB3)) {
                    return 0.90;
                }
            }
        }

        // 3. Secondary dominant (V/x, V7/x, V+7/x, V7b5/x, V7sus4/x) — requires resolution or chain!
        if (isDomTriadOrSeventh(t)) {
            const bool hasValidChain = (prevRel >= 0 && isDomTriadOrSeventh(chords[i - 1].templateIdx)
                                        && mod12(chords[i - 1].rootPc - dc.rootPc) == 7);
            auto checkSec = [&](int r, int target) {
                return rel == r && (hasValidSecondaryDomResolution(r, target, sNext, sNext2, tonicPc) || hasValidChain);
            };
            if (!isMinor) {
                if (checkSec(9, 2) || checkSec(11, 4)
                    || (isDomTmpl(t) && checkSec(0, 5))
                    || checkSec(2, 7) || checkSec(4, 9)) {
                    return 1.00;
                }
            } else {
                if ((isDomTmpl(t) && checkSec(0, 5)) || checkSec(2, 7)
                    || (isDomTmpl(t) && checkSec(3, 8))
                    || (isDomTmpl(t) && checkSec(5, 10))
                    || (isDomTmpl(t) && checkSec(10, 3))) {
                    return 1.00;
                }
            }
        }

        // 4. Tritone substitution (subV7 / subV7/x) — requires resolution!
        if (t == TMPL_DOM7 || t == TMPL_7B5) {
            if (rel == 1 && hasValidSubV7Resolution(0, sNext, sNext2, tonicPc)) {
                return 1.10;
            }
            if ((rel == 8 && hasValidSubV7Resolution(7, sNext, sNext2, tonicPc))
                || (rel == 3 && hasValidSubV7Resolution(2, sNext, sNext2, tonicPc))
                || (rel == 10 && hasValidSubV7Resolution(9, sNext, sNext2, tonicPc))
                || (rel == 6 && hasValidSubV7Resolution(5, sNext, sNext2, tonicPc))
                || (rel == 5 && hasValidSubV7Resolution(4, sNext, sNext2, tonicPc))) {
                return 1.10;
            }
        }

        // 5. Modal interchange / borrowed (parallel minor in major, parallel major/Dorian in minor)
        if (!isMinor) {
            if ((rel == 0 && isMinTmpl(t))
                || (rel == 2 && (t == TMPL_DIM || t == TMPL_M7B5))
                || (rel == 3 && (isMajNoDom7Tmpl(t) || t == TMPL_DOM7))
                || (rel == 5 && isMinTmpl(t))
                || (rel == 7 && isMinTmpl(t))
                || (rel == 8 && (isMajNoDom7Tmpl(t) || t == TMPL_DOM7))
                || (rel == 10 && (isMajNoDom7Tmpl(t) || t == TMPL_DOM7))) {
                return 1.10;
            }
        } else {
            if ((rel == 0 && isMajNoDom7Tmpl(t))
                || (rel == 2 && isMinTmpl(t))
                || (rel == 4 && isMinTmpl(t))
                || (rel == 5 && isMajNoDom7Tmpl(t))
                || (rel == 9 && (isMinTmpl(t) || t == TMPL_DIM || t == TMPL_M7B5))) {
                return 1.10;
            }
        }

        // 6. Secondary leading-tone (vii°/x, viiø/x, vii°7/x)
        if (isDimTmpl(t)) {
            if (!isMinor) {
                if (rel == 1 || rel == 3 || rel == 4 || rel == 6 || rel == 8) {
                    return 1.15;
                }
            } else {
                if (rel == 4 || rel == 6 || rel == 7 || rel == 9) {
                    return 1.15;
                }
            }
        }

        // 7. Completely foreign chromatic chord
        return 2.50;
    };

    auto emitCost = [&](size_t i, int k) -> double {
        const int tonicPc = k % 12;
        const bool isMinor = (k >= 12);
        double cost = chordClassCost(i, tonicPc, isMinor);

        // Cadence bonus when (i-1 -> i) resolves authentically into tonic of key k.
        if (i > 0 && isTonicInKey(chords[i], tonicPc, isMinor)) {
            const EmittedChord& prev = chords[i - 1];
            if (prev.rootPc != chords[i].rootPc || prev.templateIdx != chords[i].templateIdx) {
                const int prevRel = mod12(prev.rootPc - tonicPc);
                const int pt = prev.templateIdx;
                if (prevRel == 7 && (pt == 6 || pt == 12)) {
                    cost -= 2.50; // V7 / V+7 -> I/i
                } else if (prevRel == 7 && (pt == 0 || pt == 3 || pt == 5)) {
                    cost -= 1.80; // V -> I/i
                } else if (prevRel == 11 && (pt == 2 || pt == 9 || pt == 10)) {
                    cost -= 1.30; // vii°(7) -> I/i
                }
            }
        }

        // Written KeySig anchor (small so genuine long unwritten modulations still win).
        const int wk = (chords[i].key == Key::INVALID) ? 0 : int(chords[i].key);
        const int majT = mod12(wk * 7);
        const int minT = mod12(majT + 9);
        if (!isMinor && tonicPc == majT) {
            cost -= 0.25;
        } else if (isMinor && tonicPc == minT) {
            cost -= 0.18;
        }

        // First / last chord tonic anchor.
        if (i == 0 && isTonicInKey(chords[i], tonicPc, isMinor)) {
            cost -= 2.00;
        }
        if (i + 1 == N && isTonicInKey(chords[i], tonicPc, isMinor)) {
            cost -= 2.50;
        }

        return cost;
    };

    // Pass 2: Global minimum-cost Viterbi DP.
    constexpr int NUM_KEYS = 24;
    std::vector<std::array<double, NUM_KEYS> > dp(N);
    std::vector<std::array<int, NUM_KEYS> > parent(N);

    for (int k = 0; k < NUM_KEYS; ++k) {
        dp[0][k] = emitCost(0, k);
        parent[0][k] = -1;
    }

    // Scale key-change transition costs by harmonic density (chords per measure) so fast
    // ragtime pieces don't modulate ~4x more easily per bar than slow chorales.
    size_t uniqueMeasures = 1;
    for (size_t i = 1; i < N; ++i) {
        if (chords[i].measure != chords[i - 1].measure) {
            ++uniqueMeasures;
        }
    }
    const double chordsPerMeasure = double(N) / double(std::max<size_t>(1, uniqueMeasures));
    const double keyTransScale = std::clamp(chordsPerMeasure, 0.75, 2.50);

    for (size_t i = 1; i < N; ++i) {
        const int wk = (chords[i].key == Key::INVALID) ? 0 : int(chords[i].key);
        const int majT = mod12(wk * 7);
        const int minT = mod12(majT + 9);
        const bool keySigChg = hasKeySigChange[i];
        const bool barChg = hasDoubleBarOrRepeat[i];

        for (int k = 0; k < NUM_KEYS; ++k) {
            const int tonicPc = k % 12;
            const bool isMinor = (k >= 12);
            const bool matchesSig = (!isMinor && tonicPc == majT) || (isMinor && tonicPc == minT);
            const double em = emitCost(i, k);

            double bestVal = std::numeric_limits<double>::infinity();
            int bestPrev = 0;
            for (int prevK = 0; prevK < NUM_KEYS; ++prevK) {
                double trans = 0.0;
                if (prevK != k) {
                    if (keySigChg && matchesSig) {
                        trans = 1.50;
                    } else if (barChg) {
                        trans = 5.00 * keyTransScale;
                    } else {
                        trans = 9.00 * keyTransScale;
                    }
                }
                const double candVal = dp[i - 1][prevK] + trans + em;
                if (candVal < bestVal) {
                    bestVal = candVal;
                    bestPrev = prevK;
                }
            }
            dp[i][k] = bestVal;
            parent[i][k] = bestPrev;
        }
    }

    // Backtrack from global minimum at step N-1.
    int bestK = 0;
    for (int k = 1; k < NUM_KEYS; ++k) {
        if (dp[N - 1][k] < dp[N - 1][bestK]) {
            bestK = k;
        }
    }
    int curK = bestK;
    for (size_t i = N; i-- > 0;) {
        out[i] = LocalKey { curK % 12, curK >= 12 };
        curK = parent[i][curK];
    }

    return out;
}

struct RomanResult {
    String text;
    Color color;
};

static RomanResult classifyRomanNumeral(const EmittedChord& dc,
                                        const EmittedChord* nextDc,
                                        const EmittedChord* nextDc2,
                                        int tonicPc,
                                        bool isMinor,
                                        bool includeInversions)
{
    static const Color COL_MAJ_TONIC(0x2E, 0x9E, 0x30);       // #2E9E30
    static const Color COL_MAJ_MEDIANT(0x6E, 0x78, 0x22);     // #6E7822
    static const Color COL_MAJ_SUBDOM(0x0A, 0x42, 0xC8);      // #0A42C8
    static const Color COL_MAJ_DOM(0xC6, 0x34, 0x0B);         // #C6340B
    static const Color COL_MINOR_MODE(0x76, 0x13, 0xA9);      // #7613A9
    static const Color COL_SEC_DOM(0x9E, 0x21, 0x11);         // #9E2111
    static const Color COL_SEC_II(0x14, 0x56, 0xC0);          // #1456C0
    static const Color COL_HARM_MIN_DOM(0xB2, 0x2A, 0x0E);    // #B22A0E
    static const Color COL_BIII_AUG(0xA3, 0x49, 0xA4);        // #A349A4
    static const Color COL_SEC_LT(0x8F, 0x1D, 0x2C);          // #8F1D2C
    static const Color COL_AUG6(0x9A, 0x1B, 0x66);            // #9A1B66
    static const Color COL_SUBV(0xA6, 0x3A, 0x0B);            // #A63A0B
    static const Color COL_NEAPOLITAN(0x40, 0x2A, 0xC8);      // #402AC8
    static const Color COL_BORROW_MAJ(0x2A, 0x9D, 0x6F);      // #2A9D6F
    static const Color COL_FALLBACK(0x4D, 0x55, 0x62);        // #4D5562

    const int rel = mod12(dc.rootPc - tonicPc);
    const int t = dc.templateIdx;
    const int bassRel = includeInversions ? bassIntervalFromRoot(dc) : 0;
    const int bPc = effectiveBassPc(dc);
    const bool nextInSameSec = (nextDc != nullptr) && !hasSectionBoundaryBetween(dc.measure, nextDc->measure);
    const EmittedChord* sNext = nextInSameSec ? nextDc : nullptr;
    const bool next2InSameSec = nextInSameSec && (nextDc2 != nullptr)
                                && !hasSectionBoundaryBetween(nextDc->measure, nextDc2->measure);
    const EmittedChord* sNext2 = next2InSameSec ? nextDc2 : nullptr;
    const int nextRel = sNext ? mod12(sNext->rootPc - tonicPc) : -1;
    const int nextT = sNext ? sNext->templateIdx : -1;
    const int nextBassPc = sNext ? effectiveBassPc(*sNext) : -1;

    // ------------------------------------------------------------------
    // 1. Contextual Related Secondary ii (ii/x, ii7/x, ii♭5/x, iiø/x)
    //    Supported in BOTH major and minor keys (including iiø/V).
    //    STRICTLY only when nextChord is its secondary dominant V/x or V7/x!
    // ------------------------------------------------------------------
    if (sNext && isRelatedSecondaryII(rel, t, nextRel, nextT, isMinor)) {
        if (!isMinor) {
            if (rel == 4) { return { formatRoman(u"ii", t, false, bassRel, u"/ii"), COL_SEC_II }; }
            if (rel == 6) { return { formatRoman(u"ii", t, false, bassRel, u"/iii"), COL_SEC_II }; }
            if (rel == 7) { return { formatRoman(u"ii", t, false, bassRel, u"/IV"), COL_SEC_II }; }
            if (rel == 9) { return { formatRoman(u"ii", t, false, bassRel, u"/V"), COL_SEC_II }; }
            if (rel == 11) { return { formatRoman(u"ii", t, false, bassRel, u"/vi"), COL_SEC_II }; }
        } else {
            if (rel == 7) { return { formatRoman(u"ii", t, false, bassRel, u"/iv"), COL_SEC_II }; }
            if (rel == 9) { return { formatRoman(u"ii", t, false, bassRel, u"/V"), COL_SEC_II }; }
            if (rel == 10) { return { formatRoman(u"ii", t, false, bassRel, u"/\u266DVI"), COL_SEC_II }; }
            if (rel == 0) { return { formatRoman(u"ii", t, false, bassRel, u"/\u266DVII"), COL_SEC_II }; }
            if (rel == 5) { return { formatRoman(u"ii", t, false, bassRel, u"/\u266DIII"), COL_SEC_II }; }
        }
    }

    // ------------------------------------------------------------------
    // 2. Augmented Sixths (It+6, Fr+6, Ger+6) resolving to V or I6/4 (i6/4)
    //    Checked BEFORE subV7 / ♭VI7 / borrowed / fallback!
    // ------------------------------------------------------------------
    if (sNext) {
        const int b6 = mod12(tonicPc + 8);
        const int t1 = tonicPc;
        const int s4 = mod12(tonicPc + 6);
        const int d2 = mod12(tonicPc + 2);
        const int b3 = mod12(tonicPc + 3);
        const bool resolvesToV = (nextRel == 7 && isDomTriadOrSeventh(nextT));
        const bool resolvesToCadential64 = (nextRel == 0 && (nextT == TMPL_MAJ || nextT == TMPL_MIN)
                                            && nextBassPc == mod12(tonicPc + 7));
        auto hasPc = [&](int p) { return (dc.pcMask & uint16_t(1u << p)) != 0; };
        if ((bPc == b6 || dc.rootPc == b6) && (resolvesToV || resolvesToCadential64)
            && hasPc(b6) && hasPc(t1) && hasPc(s4)) {
            if (hasPc(b3) && !hasPc(d2)) {
                return { u"Ger+6", COL_AUG6 };
            }
            if (hasPc(d2) && !hasPc(b3)) {
                return { u"Fr+6", COL_AUG6 };
            }
            if (!hasPc(d2) && !hasPc(b3)) {
                return { u"It+6", COL_AUG6 };
            }
        }
    }

    // ------------------------------------------------------------------
    // 3. Diatonic to Current Mode
    // ------------------------------------------------------------------
    if (!isMinor) {
        if (rel == 0 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"I", t, false, bassRel), COL_MAJ_TONIC };
        }
        if (rel == 2 && isMinTmpl(t)) {
            return { formatRoman(u"ii", t, false, bassRel), COL_MAJ_SUBDOM };
        }
        if (rel == 4 && isMinTmpl(t)) {
            return { formatRoman(u"iii", t, false, bassRel), COL_MAJ_MEDIANT };
        }
        if (rel == 5 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"IV", t, false, bassRel), COL_MAJ_SUBDOM };
        }
        if (rel == 7 && (isDomTriadOrSeventh(t) || t == TMPL_SUS2 || t == TMPL_MAJ6)) {
            return { formatRoman(u"V", t, false, bassRel), COL_MAJ_DOM };
        }
        if (rel == 9 && isMinTmpl(t)) {
            return { formatRoman(u"vi", t, false, bassRel), COL_MAJ_TONIC };
        }
        if (rel == 11 && (t == TMPL_DIM || t == TMPL_M7B5)) {
            return { formatRoman(u"vii", t, false, bassRel), COL_MAJ_DOM };
        }
    } else {
        if (rel == 0 && isMinTmpl(t)) {
            return { formatRoman(u"i", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 2 && (t == TMPL_DIM || t == TMPL_M7B5)) {
            return { formatRoman(u"ii", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 3 && t == TMPL_AUG) {
            // Harmonic minor ♭III+
            return { formatRoman(u"\u266DIII", t, false, bassRel), COL_BIII_AUG };
        }
        if (rel == 3 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"\u266DIII", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 5 && isMinTmpl(t)) {
            return { formatRoman(u"iv", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 7 && isMinTmpl(t)) {
            return { formatRoman(u"v", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 7 && isDomTriadOrSeventh(t)) {
            // Harmonic minor V
            return { formatRoman(u"V", t, true, bassRel), COL_HARM_MIN_DOM };
        }
        if (rel == 8 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"\u266DVI", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 10 && (t == TMPL_MAJ || t == TMPL_SUS2 || t == TMPL_SUS4
                          || t == TMPL_DOM7 || t == TMPL_MAJ6 || t == TMPL_AUG7 || t == TMPL_7SUS4)) {
            if (isDomTmpl(t) && hasValidSecondaryDomResolution(10, 3, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/\u266DIII"), COL_SEC_DOM };
            }
            return { formatRoman(u"\u266DVII", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 11 && isDimTmpl(t)) {
            // Harmonic minor vii°
            return { formatRoman(u"vii", t, true, bassRel), COL_HARM_MIN_DOM };
        }
    }

    // ------------------------------------------------------------------
    // 4. Secondary Dominants (V/x, V7/x, inverted V6/5/x, V4/3/x, V4/2/x)
    //    STRICTLY requires direct resolution, deceptive resolution (vi/x),
    //    or dominant chain within the same section!
    // ------------------------------------------------------------------
    if (isDomTriadOrSeventh(t)) {
        if (!isMinor) {
            if (rel == 9 && hasValidSecondaryDomResolution(9, 2, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/ii"), COL_SEC_DOM };
            }
            if (rel == 11 && hasValidSecondaryDomResolution(11, 4, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/iii"), COL_SEC_DOM };
            }
            if (rel == 0 && isDomTmpl(t) && hasValidSecondaryDomResolution(0, 5, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/IV"), COL_SEC_DOM };
            }
            if (rel == 2 && hasValidSecondaryDomResolution(2, 7, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/V"), COL_SEC_DOM };
            }
            if (rel == 4 && hasValidSecondaryDomResolution(4, 9, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/vi"), COL_SEC_DOM };
            }
        } else {
            if (rel == 0 && isDomTmpl(t) && hasValidSecondaryDomResolution(0, 5, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/iv"), COL_SEC_DOM };
            }
            if (rel == 2 && hasValidSecondaryDomResolution(2, 7, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/V"), COL_SEC_DOM };
            }
            if (rel == 3 && isDomTmpl(t) && hasValidSecondaryDomResolution(3, 8, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/\u266DVI"), COL_SEC_DOM };
            }
            if (rel == 5 && isDomTmpl(t) && hasValidSecondaryDomResolution(5, 10, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/\u266DVII"), COL_SEC_DOM };
            }
            if (rel == 10 && isDomTmpl(t) && hasValidSecondaryDomResolution(10, 3, sNext, sNext2, tonicPc)) {
                return { formatRoman(u"V", t, true, bassRel, u"/\u266DIII"), COL_SEC_DOM };
            }
        }
    }

    // ------------------------------------------------------------------
    // 5. Secondary Leading-Tone (vii°/x, vii°7/x, viiø/x)
    // ------------------------------------------------------------------
    if (isDimTmpl(t)) {
        if (!isMinor) {
            if (rel == 1) {
                return { formatRoman(u"vii", t, true, bassRel, u"/ii"), COL_SEC_LT };
            }
            if (rel == 3) {
                return { formatRoman(u"vii", t, true, bassRel, u"/iii"), COL_SEC_LT };
            }
            if (rel == 4) {
                return { formatRoman(u"vii", t, true, bassRel, u"/IV"), COL_SEC_LT };
            }
            if (rel == 6) {
                return { formatRoman(u"vii", t, true, bassRel, u"/V"), COL_SEC_LT };
            }
            if (rel == 8) {
                return { formatRoman(u"vii", t, true, bassRel, u"/vi"), COL_SEC_LT };
            }
        } else {
            if (rel == 4) {
                return { formatRoman(u"vii", t, true, bassRel, u"/iv"), COL_SEC_LT };
            }
            if (rel == 6) {
                return { formatRoman(u"vii", t, true, bassRel, u"/V"), COL_SEC_LT };
            }
            if (rel == 7) {
                return { formatRoman(u"vii", t, true, bassRel, u"/\u266DVI"), COL_SEC_LT };
            }
            if (rel == 9) {
                return { formatRoman(u"vii", t, true, bassRel, u"/\u266DVII"), COL_SEC_LT };
            }
        }
    }

    // ------------------------------------------------------------------
    // 6. Tritone Substitutions (subV7, subV7/x) & Neapolitan (♭II)
    //    STRICTLY requires resolution within the same section!
    // ------------------------------------------------------------------
    if (rel == 1 && (t == TMPL_DOM7 || t == TMPL_7B5) && hasValidSubV7Resolution(0, sNext, sNext2, tonicPc)) {
        return { u"subV7", COL_SUBV };
    }
    if (rel == 1 && isMajNoDom7Tmpl(t)) {
        return { formatRoman(u"\u266DII", t, false, bassRel), COL_NEAPOLITAN };
    }
    if (t == TMPL_DOM7 || t == TMPL_7B5) {
        if (rel == 8 && hasValidSubV7Resolution(7, sNext, sNext2, tonicPc)) {
            return { u"subV7/V", COL_SUBV };
        }
        if (rel == 3 && hasValidSubV7Resolution(2, sNext, sNext2, tonicPc)) {
            return { u"subV7/ii", COL_SUBV };
        }
        if (rel == 10 && hasValidSubV7Resolution(9, sNext, sNext2, tonicPc)) {
            return { u"subV7/vi", COL_SUBV };
        }
        if (rel == 6 && hasValidSubV7Resolution(5, sNext, sNext2, tonicPc)) {
            return { u"subV7/IV", COL_SUBV };
        }
        if (rel == 5 && hasValidSubV7Resolution(4, sNext, sNext2, tonicPc)) {
            return { u"subV7/iii", COL_SUBV };
        }
    }

    // ------------------------------------------------------------------
    // 7. Borrowed / Modal Interchange (parallel mode)
    // ------------------------------------------------------------------
    if (!isMinor) {
        if (rel == 0 && isMinTmpl(t)) {
            return { formatRoman(u"i", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 2 && (t == TMPL_DIM || t == TMPL_M7B5)) {
            return { formatRoman(u"ii", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 3 && (isMajNoDom7Tmpl(t) || t == TMPL_DOM7)) {
            return { formatRoman(u"\u266DIII", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 5 && isMinTmpl(t)) {
            return { formatRoman(u"iv", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 7 && isMinTmpl(t)) {
            return { formatRoman(u"v", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 8 && (isMajNoDom7Tmpl(t) || t == TMPL_DOM7)) {
            return { formatRoman(u"\u266DVI", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 10 && (isMajNoDom7Tmpl(t) || t == TMPL_DOM7)) {
            return { formatRoman(u"\u266DVII", t, false, bassRel), COL_MINOR_MODE };
        }
    } else {
        if (rel == 0 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"I", t, false, bassRel), COL_BORROW_MAJ };
        }
        if (rel == 2 && isMinTmpl(t)) {
            return { formatRoman(u"ii", t, false, bassRel), COL_BORROW_MAJ };
        }
        if (rel == 4 && isMinTmpl(t)) {
            return { formatRoman(u"iii", t, false, bassRel), COL_BORROW_MAJ };
        }
        if (rel == 5 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"IV", t, false, bassRel), COL_BORROW_MAJ };
        }
        if (rel == 9 && (isMinTmpl(t) || t == TMPL_DIM || t == TMPL_M7B5)) {
            return { formatRoman(u"vi", t, false, bassRel), COL_BORROW_MAJ };
        }
    }

    // ------------------------------------------------------------------
    // 8. Chromatic Fallback
    // ------------------------------------------------------------------
    static const char16_t* const UPPER_DEG[12] = {
        u"I", u"\u266DII", u"II", u"\u266DIII", u"III", u"IV",
        u"\u266FIV", u"V", u"\u266DVI", u"VI", u"\u266DVII", u"VII"
    };
    static const char16_t* const LOWER_DEG[12] = {
        u"i", u"\u266Dii", u"ii", u"\u266Diii", u"iii", u"iv",
        u"\u266Fiv", u"v", u"\u266Dvi", u"vi", u"\u266Dvii", u"vii"
    };

    const bool lower = isMinTmpl(t) || isDimTmpl(t);
    return { formatRoman(lower ? LOWER_DEG[rel] : UPPER_DEG[rel], t, true, bassRel), COL_FALLBACK };
}
} // namespace

size_t ChordPredictor::clearChords(Score* score, const Fraction& startTick, const Fraction& endTick)
{
    if (!score) {
        return 0;
    }

    int rangeStart = 0;
    int rangeEnd = 0;
    resolveRange(score, startTick, endTick, rangeStart, rangeEnd);
    if (rangeEnd <= rangeStart) {
        return 0;
    }

    std::vector<EngravingItem*> toRemove;
    for (Segment* seg = score->firstSegment(SegmentType::ChordRest); seg; seg = seg->next1(SegmentType::ChordRest)) {
        const int segTick = seg->tick().ticks();
        if (segTick < rangeStart) {
            continue;
        }
        if (segTick >= rangeEnd) {
            break;
        }
        for (EngravingItem* ann : seg->annotations()) {
            if (ann && ann->staffIdx() == 0 && (ann->isHarmony() || isGeneratedKeyMarker(ann))) {
                toRemove.push_back(ann);
            }
        }
    }

    for (EngravingItem* item : toRemove) {
        score->undoRemoveElement(item);
    }
    return toRemove.size();
}

size_t ChordPredictor::predictChords(Score* score, const Fraction& startTick, const Fraction& endTick,
                                     ChordPredictionMode mode, bool includeInversions)
{
    if (!score || score->nstaves() == 0) {
        return 0;
    }

    int rangeStart = 0;
    int rangeEnd = 0;
    resolveRange(score, startTick, endTick, rangeStart, rangeEnd);
    if (rangeEnd <= rangeStart) {
        return 0;
    }

    // 1. Remove any previous Harmony elements on staff 0 in the target range inside the same undo macro.
    clearChords(score, Fraction::fromTicks(rangeStart), Fraction::fromTicks(rangeEnd));

    // 2. Match chord spelling and typography to the active notehead label scheme.
    const NoteSpellingType spelling = detectTargetSpelling(score);
    score->undoChangeStyleVal(Sid::chordSymbolSpelling, PropertyValue::fromValue(spelling));
    score->undoChangeStyleVal(Sid::chordSymbolAFontFace, PropertyValue(String(u"Poppins")));
    score->undoChangeStyleVal(Sid::chordSymbolAFontStyle, PropertyValue(int(FontStyle::Bold)));
    score->undoChangeStyleVal(Sid::chordSymbolAFontSize, PropertyValue(9.0));
    score->undoChangeStyleVal(Sid::chordSymbolAAlign, PropertyValue::fromValue(Align(AlignH::LEFT, AlignV::BASELINE)));

    // Use Edwin for tonal function (Roman numeral) labels because it contains
    // U+266D (♭), U+266F (♯), U+00B0 (°), and U+00F8 (ø) natively (unlike Poppins or Campania).
    score->undoChangeStyleVal(Sid::romanNumeralPlacement, PropertyValue::fromValue(PlacementV::ABOVE));
    score->undoChangeStyleVal(Sid::romanNumeralFontFace, PropertyValue(String(u"Edwin")));
    score->undoChangeStyleVal(Sid::romanNumeralFontStyle, PropertyValue(int(FontStyle::Normal)));
    score->undoChangeStyleVal(Sid::romanNumeralFontSize, PropertyValue(8.0));
    score->undoChangeStyleVal(Sid::romanNumeralAlign, PropertyValue::fromValue(Align(AlignH::HCENTER, AlignV::BASELINE)));
    score->undoChangeStyleVal(Sid::romanNumeralColor, PropertyValue::fromValue(Color(0x3B, 0x52, 0x78)));

    // 3. Build windows for every measure in range.
    std::vector<AnalysisWindow> windows;
    for (Measure* m = score->firstMeasure(); m; m = m->nextMeasure()) {
        const int mStart = m->tick().ticks();
        const int mEnd = m->endTick().ticks();
        if (mEnd <= rangeStart) {
            continue;
        }
        if (mStart >= rangeEnd) {
            break;
        }
        std::vector<AnalysisWindow> mw = buildWindows(m);
        for (const AnalysisWindow& w : mw) {
            if (w.endTick.ticks() > rangeStart && w.startTick.ticks() < rangeEnd) {
                windows.push_back(w);
            }
        }
    }
    if (windows.empty()) {
        return 0;
    }

    // Mark section boundaries between consecutive windows (barlines / repeats / key signature changes).
    const Staff* topStaff = score->staff(0);
    for (size_t i = 1; i < windows.size(); ++i) {
        const bool barBnd = hasSectionBoundaryBetween(windows[i - 1].measure, windows[i].measure);
        const bool keyBnd = topStaff && (topStaff->key(windows[i].startTick) != topStaff->key(windows[i - 1].startTick));
        windows[i].hasSectionBoundary = (barBnd || keyBnd);
    }

    // 4. Collect sounded note spans (with tie merging) across all staves.
    const std::vector<NoteSpan> spans = collectNoteSpans(score, rangeStart, rangeEnd);
    if (spans.empty()) {
        return 0;
    }

    // 5. Global Viterbi chord decoder across all windows (independent of detectKeysViterbi).
    const HarmonicModelParams params = loadOrCreateHarmonicParams();
    const bool effIncludeInversions = includeInversions;
    const bool hasMultipleStaves = (score->nstaves() > 1);
    const std::vector<DetectedChord> detected = decodeChordsViterbi(windows, spans, topStaff, hasMultipleStaves, params);

    // 6. Deduplicate consecutive identical effective chords (skip NO_CHORD; keep courtesy reminder after N bars).
    std::vector<EmittedChord> emitted;
    int lastOutRootTpc = Tpc::TPC_INVALID;
    int lastOutRootPc = -1;
    int lastOutTemplateIdx = -1;
    int lastOutDisplayedBassTpc = Tpc::TPC_INVALID;
    Measure* lastOutMeasure = nullptr;
    int lastOutMeasureIdx = -999;
    Measure* lastSeenMeasure = nullptr;
    int currentMeasureIdx = -1;

    for (size_t wi = 0; wi < windows.size(); ++wi) {
        const AnalysisWindow& w = windows[wi];
        Measure* m = w.measure;
        if (!m) {
            continue;
        }
        if (m != lastSeenMeasure) {
            lastSeenMeasure = m;
            ++currentMeasureIdx;
        }

        const DetectedChord& dc = detected[wi];
        if (!dc.valid) {
            // Reset dedup state across NO_CHORD / silence so re-entering a chord emits cleanly.
            lastOutRootTpc = Tpc::TPC_INVALID;
            lastOutRootPc = -1;
            lastOutTemplateIdx = -1;
            lastOutDisplayedBassTpc = Tpc::TPC_INVALID;
            lastOutMeasure = nullptr;
            continue;
        }

        int dispBassTpc = effIncludeInversions ? dc.bassTpc : Tpc::TPC_INVALID;
        // Suppress beat-2 oom-pah alternating /5th bass when beat 1 of the same measure
        // already emitted the same chord in root position (e.g. C -> C/G stays C),
        // while keeping genuine inversions (e.g. C -> C/E).
        if (!w.isMeasureStart && lastOutMeasure == m
            && dc.rootPc == lastOutRootPc && dc.templateIdx == lastOutTemplateIdx
            && !tpcIsValid(lastOutDisplayedBassTpc) && tpcIsValid(dispBassTpc)
            && mod12(tpc2pitch(dispBassTpc) - tpc2pitch(dc.rootTpc)) == 7) {
            dispBassTpc = Tpc::TPC_INVALID;
        }

        const bool sameChord = (dc.rootTpc == lastOutRootTpc
                                && dc.templateIdx == lastOutTemplateIdx
                                && dispBassTpc == lastOutDisplayedBassTpc);
        const bool courtesyReminder = (params.courtesyRemindMeasures > 0
                                       && w.isMeasureStart
                                       && (currentMeasureIdx - lastOutMeasureIdx) >= params.courtesyRemindMeasures);
        if (sameChord && !courtesyReminder) {
            continue;
        }

        const Fraction attachTick = (dc.anchorTick >= 0) ? Fraction::fromTicks(dc.anchorTick) : w.startTick;
        const Key key = topStaff ? topStaff->key(attachTick) : Key::C;

        EmittedChord ec;
        ec.measure = m;
        ec.attachTick = attachTick;
        ec.rootPc = dc.rootPc;
        ec.templateIdx = dc.templateIdx;
        ec.rootTpc = dc.rootTpc;
        ec.bassTpc = dispBassTpc;
        ec.pcMask = dc.pcMask;
        ec.key = key;
        emitted.push_back(ec);

        lastOutRootTpc = dc.rootTpc;
        lastOutRootPc = dc.rootPc;
        lastOutTemplateIdx = dc.templateIdx;
        lastOutDisplayedBassTpc = dispBassTpc;
        lastOutMeasure = m;
        lastOutMeasureIdx = currentMeasureIdx;
    }

    const bool wantChords = (mode == ChordPredictionMode::ChordsAndFunctions || mode == ChordPredictionMode::ChordsOnly);
    const bool wantFunctions = (mode == ChordPredictionMode::ChordsAndFunctions || mode == ChordPredictionMode::FunctionsOnly);

    // 6. Global two-pass Viterbi DP key detection across the entire emitted score,
    // then polish aug roots & enharmonic flat spelling using the detected keys.
    const std::vector<LocalKey> localKeys = detectKeysViterbi(emitted);
    polishAugAndEnharmonicSpelling(emitted, localKeys);
    rendering::score::LayoutContext layoutCtx(score);
    size_t added = 0;
    bool hasPrevEmittedKey = false;
    LocalKey prevEmittedKey { 0, false };

    for (size_t i = 0; i < emitted.size(); ++i) {
        const EmittedChord& ec = emitted[i];
        const LocalKey& lk = localKeys[i];
        const EmittedChord* nextEc = (i + 1 < emitted.size()
                                      && localKeys[i + 1].tonicPc == lk.tonicPc
                                      && localKeys[i + 1].isMinor == lk.isMinor)
                                     ? &emitted[i + 1] : nullptr;
        const EmittedChord* nextEc2 = (i + 2 < emitted.size()
                                       && localKeys[i + 2].tonicPc == lk.tonicPc
                                       && localKeys[i + 2].isMinor == lk.isMinor)
                                      ? &emitted[i + 2] : nullptr;

        Segment* seg = ec.measure->getSegment(SegmentType::ChordRest, ec.attachTick);
        if (!seg) {
            continue;
        }

        double chordCenterX = 0.0;
        if (wantChords) {
            String rootStr = tpc2name(ec.rootTpc, spelling, NoteCaseType::AUTO);
            String chordText = rootStr + String(CHORD_TEMPLATES[ec.templateIdx].suffix);
            if (effIncludeInversions && tpcIsValid(ec.bassTpc) && ec.bassTpc != ec.rootTpc) {
                chordText += u"/" + tpc2name(ec.bassTpc, spelling, NoteCaseType::AUTO);
            }

            // Chord symbol MUST be added first so it anchors to the aligned baseline,
            // and the Roman numeral second so SystemLayout autoplaces it cleanly ABOVE the chord symbol.
            Harmony* h = Factory::createHarmony(seg);
            h->setTrack(0);
            h->setHarmonyType(HarmonyType::STANDARD);
            h->setPlacement(PlacementV::ABOVE);
            h->setProperty(Pid::PLAY, false);
            h->setHarmony(chordText);
            h->setParent(seg);
            score->doUndoAddElement(h);

            if (wantFunctions) {
                rendering::score::HarmonyLayout::layoutHarmony(h, h->mutldata(), layoutCtx);
                chordCenterX = h->ldata()->pos().x() + h->ldata()->bbox().center().x();
            }
        }

        if (wantFunctions) {
            const RomanResult roman = classifyRomanNumeral(ec, nextEc, nextEc2, lk.tonicPc, lk.isMinor, effIncludeInversions);
            if (!roman.text.isEmpty()) {
                Harmony* rn = Factory::createHarmony(seg);
                rn->setTrack(0);
                rn->setHarmonyType(HarmonyType::ROMAN);
                rn->setPlacement(PlacementV::ABOVE);
                rn->setProperty(Pid::PLAY, false);
                rn->setHarmony(roman.text);
                rn->setColor(roman.color);
                rn->setPropertyFlags(Pid::COLOR, PropertyFlags::UNSTYLED);
                rn->setAlign(Align(AlignH::HCENTER, AlignV::BASELINE));
                if (wantChords) {
                    // Use AlignH::LEFT position so both h and rn share the exact same Segment origin x = 0
                    // (avoiding noteheadWidth/2 double-shift), then offset rn to match h's exact visual center.
                    rn->setPosition(AlignH::LEFT);
                    rn->setPropertyFlags(Pid::POSITION, PropertyFlags::UNSTYLED);
                    rn->setOffset(PointF(0.0, rn->offset().y()));
                    rn->setPropertyFlags(Pid::OFFSET, PropertyFlags::UNSTYLED);
                    rn->setParent(seg);

                    rendering::score::HarmonyLayout::layoutHarmony(rn, rn->mutldata(), layoutCtx);
                    const double rnCenterX = rn->ldata()->pos().x() + rn->ldata()->bbox().center().x();
                    rn->setOffset(PointF(chordCenterX - rnCenterX, rn->offset().y()));
                } else {
                    rn->setPosition(AlignH::HCENTER);
                    rn->setPropertyFlags(Pid::POSITION, PropertyFlags::UNSTYLED);
                    rn->setOffset(PointF(0.5 * rn->symWidth(SymId::noteheadBlack), rn->offset().y()));
                    rn->setPropertyFlags(Pid::OFFSET, PropertyFlags::UNSTYLED);
                    rn->setParent(seg);
                }
                score->doUndoAddElement(rn);
            }

            // Insert visual key/modulation marker (StaffText) cleanly above Roman numerals:
            // initial key marker at m1 / rangeStart (no arrow); modulation markers at the new key's first chord ("→ ").
            if (!hasPrevEmittedKey
                || lk.tonicPc != prevEmittedKey.tonicPc
                || lk.isMinor != prevEmittedKey.isMinor) {
                const String markerText = formatKeyMarkerText(lk.tonicPc, lk.isMinor, spelling, hasPrevEmittedKey);
                Segment* markerSeg = seg;
                if (!hasPrevEmittedKey) {
                    const Fraction startF = Fraction::fromTicks(rangeStart);
                    Measure* firstRangeM = score->tick2measure(startF);
                    if (!firstRangeM) {
                        firstRangeM = score->firstMeasure();
                    }
                    if (firstRangeM) {
                        Segment* startSeg = firstRangeM->getSegment(SegmentType::ChordRest, firstRangeM->tick());
                        if (startSeg) {
                            markerSeg = startSeg;
                        }
                    }
                }
                insertKeyMarker(score, markerSeg, markerText);
                prevEmittedKey = lk;
                hasPrevEmittedKey = true;
            }
        }

        ++added;
    }

    return added;
}

muse::String ChordPredictor::dumpChordsReport(Score* score, bool includeInversions)
{
    if (!score || score->nstaves() == 0) {
        return u"Error: empty score\n";
    }

    int rangeStart = 0;
    int rangeEnd = 0;
    resolveRange(score, Fraction(-1, 1), Fraction(-1, 1), rangeStart, rangeEnd);
    if (rangeEnd <= rangeStart) {
        return u"Error: empty range\n";
    }

    const HarmonicModelParams params = loadOrCreateHarmonicParams();
    const bool effIncludeInversions = includeInversions;
    const NoteSpellingType spelling = detectTargetSpelling(score);

    std::vector<AnalysisWindow> windows;
    for (Measure* m = score->firstMeasure(); m; m = m->nextMeasure()) {
        if (m->endTick().ticks() <= rangeStart) {
            continue;
        }
        if (m->tick().ticks() >= rangeEnd) {
            break;
        }
        std::vector<AnalysisWindow> mw = buildWindows(m);
        for (const AnalysisWindow& w : mw) {
            if (w.endTick.ticks() > rangeStart && w.startTick.ticks() < rangeEnd) {
                windows.push_back(w);
            }
        }
    }
    if (windows.empty()) {
        return u"Compas | Tiempo | Acorde | Funcion | Tonalidad\n";
    }

    const Staff* topStaff = score->staff(0);
    for (size_t i = 1; i < windows.size(); ++i) {
        const bool barBnd = hasSectionBoundaryBetween(windows[i - 1].measure, windows[i].measure);
        const bool keyBnd = topStaff && (topStaff->key(windows[i].startTick) != topStaff->key(windows[i - 1].startTick));
        windows[i].hasSectionBoundary = (barBnd || keyBnd);
    }

    const std::vector<NoteSpan> spans = collectNoteSpans(score, rangeStart, rangeEnd);
    const bool hasMultipleStaves = (score->nstaves() > 1);
    const std::vector<DetectedChord> detected = decodeChordsViterbi(windows, spans, topStaff, hasMultipleStaves, params);

    // Map windows -> deduplicated emitted chords while tracking which windows are NO_CHORD.
    struct ReportSlot {
        int measureNo = 0;
        double beatNo = 1.0;
        bool isNoChord = false;
        size_t emittedIdx = 0;
    };
    std::vector<ReportSlot> reportSlots;
    std::vector<EmittedChord> emitted;

    int lastOutRootTpc = Tpc::TPC_INVALID;
    int lastOutRootPc = -1;
    int lastOutTemplateIdx = -1;
    int lastOutDisplayedBassTpc = Tpc::TPC_INVALID;
    Measure* lastOutMeasure = nullptr;
    int lastOutMeasureIdx = -999;
    Measure* lastSeenMeasure = nullptr;
    int currentMeasureIdx = -1;

    for (size_t wi = 0; wi < windows.size(); ++wi) {
        const AnalysisWindow& w = windows[wi];
        Measure* m = w.measure;
        if (!m) {
            continue;
        }
        if (m != lastSeenMeasure) {
            lastSeenMeasure = m;
            ++currentMeasureIdx;
        }

        const int measureNo = currentMeasureIdx + 1;
        const int beatTicks = std::max(1, (Constants::DIVISION * 4) / std::max(1, m->timesig().denominator()));
        const double beatNo = 1.0 + double(w.startTick.ticks() - m->tick().ticks()) / double(beatTicks);

        const DetectedChord& dc = detected[wi];
        if (!dc.valid) {
            lastOutRootTpc = Tpc::TPC_INVALID;
            lastOutRootPc = -1;
            lastOutTemplateIdx = -1;
            lastOutDisplayedBassTpc = Tpc::TPC_INVALID;
            lastOutMeasure = nullptr;
            reportSlots.push_back(ReportSlot { measureNo, beatNo, true, 0 });
            continue;
        }

        int dispBassTpc = effIncludeInversions ? dc.bassTpc : Tpc::TPC_INVALID;
        if (!w.isMeasureStart && lastOutMeasure == m
            && dc.rootPc == lastOutRootPc && dc.templateIdx == lastOutTemplateIdx
            && !tpcIsValid(lastOutDisplayedBassTpc) && tpcIsValid(dispBassTpc)
            && mod12(tpc2pitch(dispBassTpc) - tpc2pitch(dc.rootTpc)) == 7) {
            dispBassTpc = Tpc::TPC_INVALID;
        }

        const bool sameChord = (dc.rootTpc == lastOutRootTpc
                                && dc.templateIdx == lastOutTemplateIdx
                                && dispBassTpc == lastOutDisplayedBassTpc);
        const bool courtesyReminder = (params.courtesyRemindMeasures > 0
                                       && w.isMeasureStart
                                       && (currentMeasureIdx - lastOutMeasureIdx) >= params.courtesyRemindMeasures);
        if (sameChord && !courtesyReminder) {
            continue;
        }

        const Fraction attachTick = (dc.anchorTick >= 0) ? Fraction::fromTicks(dc.anchorTick) : w.startTick;
        const Key key = topStaff ? topStaff->key(attachTick) : Key::C;

        EmittedChord ec;
        ec.measure = m;
        ec.attachTick = attachTick;
        ec.rootPc = dc.rootPc;
        ec.templateIdx = dc.templateIdx;
        ec.rootTpc = dc.rootTpc;
        ec.bassTpc = dispBassTpc;
        ec.pcMask = dc.pcMask;
        ec.key = key;

        const double attachBeat = 1.0 + double(attachTick.ticks() - m->tick().ticks()) / double(beatTicks);
        reportSlots.push_back(ReportSlot { measureNo, attachBeat, false, emitted.size() });
        emitted.push_back(ec);

        lastOutRootTpc = dc.rootTpc;
        lastOutRootPc = dc.rootPc;
        lastOutTemplateIdx = dc.templateIdx;
        lastOutDisplayedBassTpc = dispBassTpc;
        lastOutMeasure = m;
        lastOutMeasureIdx = currentMeasureIdx;
    }

    const std::vector<LocalKey> localKeys = detectKeysViterbi(emitted);
    polishAugAndEnharmonicSpelling(emitted, localKeys);
    std::ostringstream oss;
    oss << "Compas | Tiempo | Acorde | Funcion | Tonalidad\n";
    oss << std::fixed << std::setprecision(1);

    for (const ReportSlot& rs : reportSlots) {
        if (rs.isNoChord) {
            oss << rs.measureNo << " | " << rs.beatNo << " | (NO_CHORD) | - | -\n";
            continue;
        }
        const size_t i = rs.emittedIdx;
        const EmittedChord& ec = emitted[i];
        const LocalKey& lk = localKeys[i];
        const EmittedChord* nextEc = (i + 1 < emitted.size()
                                      && localKeys[i + 1].tonicPc == lk.tonicPc
                                      && localKeys[i + 1].isMinor == lk.isMinor)
                                     ? &emitted[i + 1] : nullptr;
        const EmittedChord* nextEc2 = (i + 2 < emitted.size()
                                       && localKeys[i + 2].tonicPc == lk.tonicPc
                                       && localKeys[i + 2].isMinor == lk.isMinor)
                                      ? &emitted[i + 2] : nullptr;

        String rootStr = tpc2name(ec.rootTpc, spelling, NoteCaseType::AUTO);
        String chordText = rootStr + String(CHORD_TEMPLATES[ec.templateIdx].suffix);
        if (effIncludeInversions && tpcIsValid(ec.bassTpc) && ec.bassTpc != ec.rootTpc) {
            chordText += u"/" + tpc2name(ec.bassTpc, spelling, NoteCaseType::AUTO);
        }
        const RomanResult roman = classifyRomanNumeral(ec, nextEc, nextEc2, lk.tonicPc, lk.isMinor, effIncludeInversions);
        const String keyText = formatKeyMarkerText(lk.tonicPc, lk.isMinor, spelling, false);

        oss << rs.measureNo << " | " << rs.beatNo << " | "
            << chordText.toStdString() << " | "
            << roman.text.toStdString() << " | "
            << keyText.toStdString() << "\n";
    }

    return String::fromStdString(oss.str());
}
} // namespace mu::engraving
