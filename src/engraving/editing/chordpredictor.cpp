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

static constexpr ChordTemplate CHORD_TEMPLATES[] = {
    { u"",     { 0, 4, 7, -1 }, 3, 0.00 }, // Major
    { u"m",    { 0, 3, 7, -1 }, 3, 0.00 }, // Minor
    { u"dim",  { 0, 3, 6, -1 }, 3, 0.25 }, // Diminished
    { u"aug",  { 0, 4, 8, -1 }, 3, 0.35 }, // Augmented
    { u"sus2", { 0, 2, 7, -1 }, 3, 0.65 }, // Suspended 2nd
    { u"sus4", { 0, 5, 7, -1 }, 3, 0.50 }, // Suspended 4th
    { u"7",    { 0, 4, 7, 10 }, 4, 0.16 }, // Dominant 7th
    { u"maj7", { 0, 4, 7, 11 }, 4, 0.20 }, // Major 7th
    { u"m7",   { 0, 3, 7, 10 }, 4, 0.18 }, // Minor 7th
    { u"m7b5", { 0, 3, 6, 10 }, 4, 0.32 }, // Half-diminished 7th
    { u"dim7", { 0, 3, 6, 9  }, 4, 0.32 }, // Diminished 7th
    { u"6",    { 0, 4, 7, 9  }, 4, 0.30 }, // Major 6th
    { u"+7",   { 0, 4, 8, 10 }, 4, 0.34 }, // Augmented dominant 7th (7#5)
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

    // Chord Viterbi transition costs (calibrated NOT to over-smooth mid-bar ragtime!)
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
    int    courtesyRemindMeasures   = 2;     // beat-1 courtesy repeat after N bars
};

static constexpr HarmonicModelParams HARMONIC_PARAMS {};
static constexpr int NO_CHORD_STATE = 0;
static constexpr int NUM_CHORD_STATES = 1 + 12 * int(NUM_TEMPLATES); // 0 = NO_CHORD, 1..144 = (rootPc, tmplIdx)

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

static int preferredTpcForPitchClass(int pc, Key key, const std::array<std::array<double, 35>, 12>& tpcWeights)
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
    if (k < 0) {
        return FLAT_TPC[p];
    }
    if (k > 0) {
        return SHARP_TPC[p];
    }

    // In C major / A minor, prefer the most strongly represented real TPC in the window.
    int bestTpc = NEUTRAL_TPC[p];
    double bestW = 0.0;
    for (int i = 0; i < 35; ++i) {
        const int candTpc = i + Tpc::TPC_MIN;
        if (tpcWeights[p][i] > bestW && tpcIsValid(candTpc)) {
            bestW = tpcWeights[p][i];
            bestTpc = candTpc;
        }
    }
    return bestTpc;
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

    for (const NoteSpan& sp : spans) {
        if (sp.startTick >= wEnd) {
            break;
        }
        if (sp.endTick <= wStart) {
            continue;
        }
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

    // Soft extension role: upper-register 9th (2), 11th (5), 13th (9) over a clear accompaniment chord,
    // plus flat-9th (1) on dominant 7th / aug7 chords when root+3rd+7th are present and bass != b9.
    double softExtWeight = 0.0;
    const bool hasClearAccomp = (lhMatchedCount >= 3 || distinctPresent >= 3);
    const bool isDomSeventhWithCore = (tmplIdx == 6 || tmplIdx == 12)
                                      && ev.pcWeight[mod12(rootPc)] > 0.01
                                      && ev.pcWeight[mod12(rootPc + 4)] > 0.01
                                      && ev.pcWeight[mod12(rootPc + 10)] > 0.01;
    const int strongBassPc = (ev.strongBassPitch != std::numeric_limits<int>::max())
                             ? mod12(ev.strongBassPitch) : -1;
    if (hasClearAccomp) {
        static constexpr int EXT_INTERVALS[3] = { 2, 5, 9 };
        for (const NoteEvidence& ne : ev.notes) {
            const int pc = mod12(ne.midiPitch);
            const int rel = mod12(pc - rootPc);
            if (containsPitchClass(tmpl, rootPc, pc)) {
                continue;
            }
            const bool isExtInterval = (rel == EXT_INTERVALS[0] || rel == EXT_INTERVALS[1] || rel == EXT_INTERVALS[2]);
            const bool isDomFlat9 = isDomSeventhWithCore && rel == 1
                                    && strongBassPc != mod12(rootPc + 1);
            if (!isExtInterval && !isDomFlat9) {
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
    if ((tmplIdx == 3 || tmplIdx == 12)
        && hasSimultaneousAugTriad(ev, rootPc)
        && (tmplIdx == 3 || ev.pcWeight[mod12(rootPc + 10)] > 0.06 * ev.totalWeight)) {
        parsimony = 0.16;
    }
    double compat = matched - p.nonChordPenalty * effectiveNonChord - p.extPenalty * softExtWeight
                    - parsimony * avgWeight;

    // Soft penalties (no hard cliffs) for sparse 2-note chords or weak/missing 7th.
    if (distinctPresent <= 1) {
        compat -= 2.0 * p.sparseChordPenalty * avgWeight;
    } else if (distinctPresent == 2) {
        compat -= p.sparseChordPenalty * avgWeight;
    }
    if (tmpl.count == 4) {
        const int extPc = mod12(rootPc + tmpl.intervals[3]);
        if (ev.pcWeight[extPc] <= p.seventhMinWeightRatio * ev.totalWeight) {
            compat -= p.missingSeventhPenalty * avgWeight;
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
            if (tmplIdx == 0 || tmplIdx == 11) {
                // Modest tie-break so root-position major / major-6th (e.g. C6 with C in bass)
                // cleanly beats relative m7 in 1st inversion (Am7/C).
                compat += 0.22 * avgWeight;
            }
            bassCons = 1.0;
        } else if (containsPitchClass(tmpl, rootPc, bPc)) {
            if (tmplIdx == 11 && bRel == 9) {
                // C6/A is almost always better analyzed as root-position Am7 (vi7).
                compat -= 0.45 * avgWeight;
                bassCons = 0.50;
            } else if (bRel == 3 || bRel == 4) {
                // Strong credit for 1st-inversion chords (3rd in bass, e.g. D7/F#)
                compat += (p.bassRootBonus * 0.72) * avgWeight;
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

    for (size_t wi = 0; wi < W; ++wi) {
        evidences[wi] = extractWindowEvidence(spans, windows[wi], topStaff, p);
    }

    // Detect measures whose LH accompaniment outlines a clear >=3-PC arpeggiated chord
    // (so genuine arpeggios like Do, Fa, Rem, Sol7 are preserved even when maxSimultaneousPcs < 3).
    std::vector<bool> measureHasLhArpeggio(W, false);
    for (size_t wi = 0; wi < W;) {
        Measure* m = windows[wi].measure;
        size_t wEndIdx = wi;
        std::array<double, 12> mBassW {};
        double mBassTotal = 0.0;
        while (wEndIdx < W && windows[wEndIdx].measure == m) {
            for (int pc = 0; pc < 12; ++pc) {
                mBassW[pc] += evidences[wEndIdx].bassPcWeight[pc];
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
                    emitCost[wi * NUM_CHORD_STATES + prevSt] = emitCost[wi * NUM_CHORD_STATES + NO_CHORD_STATE]
                                                               + p.holdDecayPerWindow * double(holdCount[wi - 1][prevSt] + 1);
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
                if (prevSt == st) {
                    trans = 0.0;
                    if (st != NO_CHORD_STATE && isLowConf) {
                        if (boundary || holdCount[wi - 1][prevSt] >= p.maxHoldWindows) {
                            trans = 10.0; // Force drop to NO_CHORD past cap or section boundary.
                        } else {
                            nextHold = holdCount[wi - 1][prevSt] + 1;
                            trans = p.holdDecayPerWindow * double(nextHold);
                        }
                    }
                } else if (st == NO_CHORD_STATE) {
                    trans = (boundary || windowSilent[wi]) ? 0.0 : p.toNoChordCost;
                } else if (prevSt == NO_CHORD_STATE) {
                    trans = boundary ? 0.0 : p.fromNoChordCost;
                } else {
                    const int prevRoot = (prevSt - 1) / int(NUM_TEMPLATES);
                    const int prevTmpl = (prevSt - 1) % int(NUM_TEMPLATES);
                    const int curTmpl = (st - 1) % int(NUM_TEMPLATES);
                    if (prevRoot == rootPc) {
                        trans = p.qualityChangeCost + 0.5 * metricCost;
                        // Chromatic neighbor / line cliche suppression: when the bass stays identical
                        // and the chord merely changes to an aug/sus color alteration over the same root.
                        const int prevBass = candScores[wi - 1][prevSt].effectiveBassPitch;
                        if (prevBass != std::numeric_limits<int>::max()
                            && curBass != std::numeric_limits<int>::max()
                            && prevBass == curBass
                            && prevTmpl != curTmpl
                            && (curTmpl == 3 || curTmpl == 4 || curTmpl == 5)) {
                            trans += p.lineClichePenalty;
                        }
                    } else {
                        trans = p.changeBaseCost * avgScale[wi] + metricCost;
                        const int rootDist = mod12(prevRoot - rootPc);
                        if (rootDist == 7) {
                            // Mild circle-of-fifths pull (e.g. V->I, ii->V) without overriding other styles.
                            trans = std::max(0.0, trans - p.fifthRelationBonus);
                        }
                        const int prevBass = candScores[wi - 1][prevSt].effectiveBassPitch;
                        if (curBass != std::numeric_limits<int>::max()
                            && prevBass != std::numeric_limits<int>::max()) {
                            const int bDist = std::abs(curBass - prevBass);
                            if (bDist >= 3 && bDist <= 7) {
                                trans += p.bassModerateCost;
                            } else if (bDist > 7) {
                                trans += p.bassLeapCost;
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
        dc.bassTpc = Tpc::TPC_INVALID;
        if (ev.strongBassPitch != std::numeric_limits<int>::max() && ev.strongBassTpc != Tpc::TPC_INVALID) {
            const int bPc = mod12(ev.strongBassPitch);
            if (bPc != rootPc && containsPitchClass(tmpl, rootPc, bPc)) {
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
                    case 9: derivedTpc = (tmplIdx == 10) ? (dc.rootTpc - 9)              // dim7
                                                         : (dc.rootTpc + 3); break;      // maj 6th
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
        case 9: derived = (tmplIdx == 10) ? (rootTpc - 9)              // dim7
                                          : (rootTpc + 3); break;      // maj 6th
        case 10: derived = rootTpc - 2; break;                         // min 7th
        case 11: derived = rootTpc + 5; break;                         // maj 7th
        default: break;
        }
        return (derived >= Tpc::TPC_MIN && derived <= Tpc::TPC_MAX && tpcIsValid(derived))
               ? derived : Tpc::TPC_INVALID;
    };

    // 5a. Symmetrical dim7 enharmonic root disambiguation by upward semitone resolution
    //     (e.g. Bbdim7/Db -> Dm/A becomes C#dim7 -> Dm/A, vii°7/ii -> ii6/4).
    for (size_t wi = 0; wi < W; ++wi) {
        DetectedChord& dc = out[wi];
        if (!dc.valid || dc.templateIdx != 10) {
            continue;
        }
        // Find next valid chord with a distinct root/template.
        const DetectedChord* nextDc = nullptr;
        for (size_t j = wi + 1; j < W; ++j) {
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
            newRootTpc = preferredTpcForPitchClass(newRootPc, evidences[wi].key, evidences[wi].tpcWeights);
        }

        dc.rootPc = newRootPc;
        dc.rootTpc = newRootTpc;
        if (oldBassPc == newRootPc) {
            dc.bassTpc = Tpc::TPC_INVALID;
        } else {
            const int bRel = mod12(oldBassPc - newRootPc);
            const int dt = deriveBassTpcFromRoot(newRootTpc, bRel, dc.templateIdx);
            dc.bassTpc = tpcIsValid(dt) ? dt
                                        : preferredTpcForPitchClass(oldBassPc, evidences[wi].key, evidences[wi].tpcWeights);
        }
    }

    // 5a2. Symmetrical aug (t == 3) enharmonic root disambiguation in the active key
    //      (e.g. B+ -> G+ / V+ in C major; C+ -> F in C major -> I+).
    for (size_t wi = 0; wi < W; ++wi) {
        DetectedChord& dc = out[wi];
        if (!dc.valid || dc.templateIdx != 3) {
            continue;
        }
        const int wk = (evidences[wi].key == Key::INVALID) ? 0 : int(evidences[wi].key);
        const int majT = mod12(wk * 7);
        const int minT = mod12(majT + 9);
        const int oldBassPc = tpcIsValid(dc.bassTpc) ? mod12(tpc2pitch(dc.bassTpc)) : dc.rootPc;

        const DetectedChord* nextDc = nullptr;
        for (size_t j = wi + 1; j < W; ++j) {
            if (!out[j].valid) {
                continue;
            }
            if (out[j].rootPc != dc.rootPc || out[j].templateIdx != dc.templateIdx) {
                nextDc = &out[j];
                break;
            }
        }

        const int cands[3] = { dc.rootPc, mod12(dc.rootPc + 4), mod12(dc.rootPc + 8) };
        int bestRoot = dc.rootPc;
        int bestPrio = -1;
        for (int candR : cands) {
            const int relMaj = mod12(candR - majT);
            const int relMin = mod12(candR - minT);
            int prio = 0;
            if (relMaj == 7 || relMin == 7) {
                prio = 4; // V+ (highest priority)
            } else if (relMaj == 0 && nextDc && mod12(nextDc->rootPc - candR) == 5) {
                prio = 3; // I+ resolving to IV
            } else if (relMaj == 5 || relMin == 3) {
                prio = 2; // IV+ or harmonic minor bIII+
            } else if (candR == dc.rootPc && candR == oldBassPc) {
                prio = 1; // keep existing root if it matches bass
            }
            if (prio > bestPrio) {
                bestPrio = prio;
                bestRoot = candR;
            }
        }

        if (bestRoot != dc.rootPc) {
            const int newRootTpc = preferredTpcForPitchClass(bestRoot, evidences[wi].key, evidences[wi].tpcWeights);
            dc.rootPc = bestRoot;
            dc.rootTpc = newRootTpc;
            if (oldBassPc == bestRoot) {
                dc.bassTpc = Tpc::TPC_INVALID;
            } else {
                const int bRel = mod12(oldBassPc - bestRoot);
                const int dt = deriveBassTpcFromRoot(newRootTpc, bRel, dc.templateIdx);
                dc.bassTpc = tpcIsValid(dt) ? dt
                                            : preferredTpcForPitchClass(oldBassPc, evidences[wi].key, evidences[wi].tpcWeights);
            }
        }
    }

    // 5b. Chromatic passing bass attenuation on weak-beat windows.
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
        if ((bRel != 3 && bRel != 4) || dc.rootPc == prev.rootPc) {
            dc.bassTpc = Tpc::TPC_INVALID;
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
    const int lookbackTick = std::max(0, rangeStartTick - Constants::DIVISION * 8);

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
                const int tpc = note->tpc();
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
    return t == 0 || t == 3 || t == 4 || t == 5 || t == 7 || t == 11;
}

static bool isDomTmpl(int t)
{
    return t == 0 || t == 3 || t == 5 || t == 6 || t == 12;
}

static bool isMinTmpl(int t)
{
    return t == 1 || t == 8;
}

static bool isDimTmpl(int t)
{
    return t == 2 || t == 9 || t == 10;
}

static bool isTriadTmpl(int t)
{
    return t >= 0 && t <= 5;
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
    case 0: return u"";        // major
    case 1: return u"";        // minor
    case 2: return useDegForDim ? u"\u00B0" : u"\u266D5"; // ° or ♭5
    case 3: return u"+";       // aug
    case 4: return u"sus2";    // sus2
    case 5: return u"sus4";    // sus4
    case 6: return u"7";       // dom7
    case 7: return u"maj7";    // maj7
    case 8: return u"7";       // m7
    case 9: return u"\u00F8";  // ø (half-diminished)
    case 10: return u"\u00B07"; // °7 (diminished 7th)
    case 11: return u"6";      // maj6
    case 12: return u"+7";     // aug7 (7#5)
    default: return u"";
    }
}

/// Formats `[acc][Numeral][quality(+,ø,°,maj)][figure][/target]` per figured-bass rules.
static String formatRoman(const String& numeral, int t, bool useDegForDim, int bassRel,
                          const char16_t* target = u"")
{
    if (bassRel <= 0) {
        return numeral + romanSuffix(t, useDegForDim) + target;
    }

    String fig;
    if (isTriadTmpl(t)) {
        if (bassRel == 2 || bassRel == 3 || bassRel == 4 || bassRel == 5) {
            fig = u"6";
        } else if (bassRel == 6 || bassRel == 7 || bassRel == 8) {
            fig = u"6/4";
        }
    } else if (t == 11) {
        // Major-6th chords do not use 7th-chord figured-bass inversions (avoid I4/2 on C6/A, I4/3 on C6/G).
        return numeral + romanSuffix(t, useDegForDim) + target;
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
    if (t == 2) {
        // Always use ° for inverted dim triads (vii°6, vii°6/4, ii°6)
        qual = u"\u00B0";
    } else if (t == 3) {
        qual = u"+";
    } else if (t == 7) {
        qual = u"maj";
    } else if (t == 9) {
        qual = u"\u00F8";
    } else if (t == 10) {
        qual = u"\u00B0";
    } else if (t == 12) {
        qual = u"+";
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
               || (rel == 7 && (t == 0 || t == 3 || t == 4 || t == 5 || t == 6 || t == 11 || t == 12))
               || (rel == 9 && isMinTmpl(t))
               || (rel == 11 && (t == 2 || t == 9));
    }
    if (rel == 0 && isMinTmpl(t)) {
        outIsTonic = true;
        return true;
    }
    return (rel == 2 && (t == 2 || t == 9))
           || (rel == 3 && (isMajNoDom7Tmpl(t) || t == 3)) // incl. harmonic minor ♭III+
           || (rel == 5 && isMinTmpl(t))
           || (rel == 7 && (isMinTmpl(t) || isDomTmpl(t))) // incl. harmonic minor V
           || (rel == 8 && isMajNoDom7Tmpl(t))
           || (rel == 10 && (t == 0 || t == 4 || t == 5 || t == 6 || t == 11))
           || (rel == 11 && isDimTmpl(t));                 // incl. harmonic minor vii°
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
        if (pm->repeatEnd()) {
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

        // 1. Tonic / diatonic (incl. harmonic minor V, V7, vii°, vii°7, ♭III+)
        bool isTonic = false;
        if (isDiatonicInKey(dc.rootPc, t, tonicPc, isMinor, isTonic)) {
            return isTonic ? -0.45 : 0.00;
        }

        // 2. Augmented sixth (It+6 / Fr+6 / Ger+6 resolving to V or cadential I6/4)
        if (hasNext) {
            const int b6 = mod12(tonicPc + 8);
            const int t1 = tonicPc;
            const int s4 = mod12(tonicPc + 6);
            const int d2 = mod12(tonicPc + 2);
            const int b3 = mod12(tonicPc + 3);
            const bool resolvesToV = (nextRel == 7 && isDomTmpl(nextT));
            const bool resolvesToCad64 = (nextRel == 0 && (nextT == 0 || nextT == 1)
                                          && nextBassPc == mod12(tonicPc + 7));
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

        // 3. Secondary dominant (V/x, V7/x, V+7/x)
        if (isDomTmpl(t)) {
            if (!isMinor) {
                if (rel == 9 || rel == 11 || (rel == 0 && (t == 6 || t == 12)) || rel == 2 || rel == 4) {
                    return 1.00;
                }
            } else {
                if ((rel == 0 && (t == 6 || t == 12)) || rel == 2 || (rel == 3 && (t == 6 || t == 12))
                    || (rel == 5 && (t == 6 || t == 12)) || (rel == 10 && (t == 6 || t == 12) && hasNext && nextRel == 3)) {
                    return 1.00;
                }
            }
        }

        // 4. Tritone substitution (subV7 / subV7/x)
        if (t == 6) {
            if (rel == 1) {
                return 1.10;
            }
            if (hasNext || hasNext2) {
                auto resolvesTo = [&](int targetRel) {
                    return (hasNext && nextRel == targetRel) || (hasNext2 && next2Rel == targetRel);
                };
                if ((rel == 8 && resolvesTo(7))
                    || (rel == 3 && resolvesTo(2))
                    || (rel == 10 && resolvesTo(9))
                    || (rel == 6 && resolvesTo(5))
                    || (rel == 5 && resolvesTo(4))) {
                    return 1.10;
                }
            }
        }

        // 5. Modal interchange / borrowed (parallel minor in major, parallel major/Dorian in minor)
        if (!isMinor) {
            if ((rel == 0 && isMinTmpl(t))
                || (rel == 2 && (t == 2 || t == 9))
                || (rel == 3 && (isMajNoDom7Tmpl(t) || t == 6))
                || (rel == 5 && isMinTmpl(t))
                || (rel == 7 && isMinTmpl(t))
                || (rel == 8 && (isMajNoDom7Tmpl(t) || t == 6))
                || (rel == 10 && (isMajNoDom7Tmpl(t) || t == 6))) {
                return 1.10;
            }
        } else {
            if ((rel == 0 && isMajNoDom7Tmpl(t))
                || (rel == 2 && isMinTmpl(t))
                || (rel == 4 && isMinTmpl(t))
                || (rel == 5 && isMajNoDom7Tmpl(t))
                || (rel == 9 && (isMinTmpl(t) || t == 2 || t == 9))) {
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
                        trans = 5.00;
                    } else {
                        trans = 9.00;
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
    const bool hasNext = (nextDc != nullptr);
    const int nextRel = hasNext ? mod12(nextDc->rootPc - tonicPc) : -1;
    const int nextT = hasNext ? nextDc->templateIdx : -1;
    const int nextBassPc = hasNext ? effectiveBassPc(*nextDc) : -1;
    const bool hasNext2 = (nextDc2 != nullptr);
    const int next2Rel = hasNext2 ? mod12(nextDc2->rootPc - tonicPc) : -1;

    // ------------------------------------------------------------------
    // 1. Contextual Related Secondary ii (ii/x, ii7/x, ii♭5/x, iiø/x)
    //    STRICTLY only when nextChord is its secondary dominant V/x or V7/x!
    //    Diatonic iii/iii7/vi/vi7 stay diatonic before subV7/x or target x.
    // ------------------------------------------------------------------
    if (!isMinor && hasNext && isDomTmpl(nextT)) {
        if (rel == 4 && (isMinTmpl(t) || t == 2 || t == 9) && nextRel == 9) {
            return { formatRoman(u"ii", t, false, bassRel, u"/ii"), COL_SEC_II };
        }
        if (rel == 6 && (isMinTmpl(t) || t == 2 || t == 9) && nextRel == 11) {
            return { formatRoman(u"ii", t, false, bassRel, u"/iii"), COL_SEC_II };
        }
        if (rel == 7 && isMinTmpl(t) && nextRel == 0 && (nextT == 6 || nextT == 12)) {
            return { formatRoman(u"ii", t, false, bassRel, u"/IV"), COL_SEC_II };
        }
        if (rel == 9 && isMinTmpl(t) && nextRel == 2) {
            return { formatRoman(u"ii", t, false, bassRel, u"/V"), COL_SEC_II };
        }
        if (rel == 11 && (isMinTmpl(t) || t == 2 || t == 9) && nextRel == 4) {
            return { formatRoman(u"ii", t, false, bassRel, u"/vi"), COL_SEC_II };
        }
    }

    // ------------------------------------------------------------------
    // 2. Augmented Sixths (It+6, Fr+6, Ger+6) resolving to V or I6/4 (i6/4)
    //    Checked BEFORE subV7 / ♭VI7 / borrowed / fallback!
    // ------------------------------------------------------------------
    if (hasNext) {
        const int b6 = mod12(tonicPc + 8);
        const int t1 = tonicPc;
        const int s4 = mod12(tonicPc + 6);
        const int d2 = mod12(tonicPc + 2);
        const int b3 = mod12(tonicPc + 3);
        const bool resolvesToV = (nextRel == 7 && isDomTmpl(nextT));
        const bool resolvesToCadential64 = (nextRel == 0 && (nextT == 0 || nextT == 1)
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
        if (rel == 7 && (t == 0 || t == 3 || t == 4 || t == 5 || t == 6 || t == 11 || t == 12)) {
            return { formatRoman(u"V", t, false, bassRel), COL_MAJ_DOM };
        }
        if (rel == 9 && isMinTmpl(t)) {
            return { formatRoman(u"vi", t, false, bassRel), COL_MAJ_TONIC };
        }
        if (rel == 11 && (t == 2 || t == 9)) {
            return { formatRoman(u"vii", t, false, bassRel), COL_MAJ_DOM };
        }
    } else {
        if (rel == 0 && isMinTmpl(t)) {
            return { formatRoman(u"i", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 2 && (t == 2 || t == 9)) {
            return { formatRoman(u"ii", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 3 && t == 3) {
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
        if (rel == 7 && isDomTmpl(t)) {
            // Harmonic minor V
            return { formatRoman(u"V", t, true, bassRel), COL_HARM_MIN_DOM };
        }
        if (rel == 8 && isMajNoDom7Tmpl(t)) {
            return { formatRoman(u"\u266DVI", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 10 && (t == 0 || t == 4 || t == 5 || t == 6 || t == 11 || t == 12)) {
            if ((t == 6 || t == 12) && hasNext && nextRel == 3 && isMajNoDom7Tmpl(nextT)) {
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
    // ------------------------------------------------------------------
    if (isDomTmpl(t)) {
        if (!isMinor) {
            if (rel == 9) {
                return { formatRoman(u"V", t, true, bassRel, u"/ii"), COL_SEC_DOM };
            }
            if (rel == 11) {
                return { formatRoman(u"V", t, true, bassRel, u"/iii"), COL_SEC_DOM };
            }
            if (rel == 0 && (t == 6 || t == 12)) {
                return { formatRoman(u"V", t, true, bassRel, u"/IV"), COL_SEC_DOM };
            }
            if (rel == 2) {
                return { formatRoman(u"V", t, true, bassRel, u"/V"), COL_SEC_DOM };
            }
            if (rel == 4) {
                return { formatRoman(u"V", t, true, bassRel, u"/vi"), COL_SEC_DOM };
            }
        } else {
            if (rel == 0 && (t == 6 || t == 12)) {
                return { formatRoman(u"V", t, true, bassRel, u"/iv"), COL_SEC_DOM };
            }
            if (rel == 2) {
                return { formatRoman(u"V", t, true, bassRel, u"/V"), COL_SEC_DOM };
            }
            if (rel == 3 && (t == 6 || t == 12)) {
                return { formatRoman(u"V", t, true, bassRel, u"/\u266DVI"), COL_SEC_DOM };
            }
            if (rel == 5 && (t == 6 || t == 12)) {
                return { formatRoman(u"V", t, true, bassRel, u"/\u266DVII"), COL_SEC_DOM };
            }
            if (rel == 10 && (t == 6 || t == 12) && hasNext && nextRel == 3) {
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
    // ------------------------------------------------------------------
    if (rel == 1 && t == 6) {
        return { u"subV7", COL_SUBV };
    }
    if (rel == 1 && isMajNoDom7Tmpl(t)) {
        return { formatRoman(u"\u266DII", t, false, bassRel), COL_NEAPOLITAN };
    }
    if (t == 6 && (hasNext || hasNext2)) {
        auto resolvesTo = [&](int targetRel) {
            return (hasNext && nextRel == targetRel) || (hasNext2 && next2Rel == targetRel);
        };
        if (rel == 8 && resolvesTo(7)) {
            return { u"subV7/V", COL_SUBV };
        }
        if (rel == 3 && resolvesTo(2)) {
            return { u"subV7/ii", COL_SUBV };
        }
        if (rel == 10 && resolvesTo(9)) {
            return { u"subV7/vi", COL_SUBV };
        }
        if (rel == 6 && resolvesTo(5)) {
            return { u"subV7/IV", COL_SUBV };
        }
        if (rel == 5 && resolvesTo(4)) {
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
        if (rel == 2 && (t == 2 || t == 9)) {
            return { formatRoman(u"ii", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 3 && (isMajNoDom7Tmpl(t) || t == 6)) {
            return { formatRoman(u"\u266DIII", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 5 && isMinTmpl(t)) {
            return { formatRoman(u"iv", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 7 && isMinTmpl(t)) {
            return { formatRoman(u"v", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 8 && (isMajNoDom7Tmpl(t) || t == 6)) {
            return { formatRoman(u"\u266DVI", t, false, bassRel), COL_MINOR_MODE };
        }
        if (rel == 10 && (isMajNoDom7Tmpl(t) || t == 6)) {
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
        if (rel == 9 && isMinTmpl(t)) {
            return { formatRoman(u"vi", t, false, bassRel), COL_BORROW_MAJ };
        }
        if (rel == 9 && (t == 2 || t == 9)) {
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

        int dispBassTpc = includeInversions ? dc.bassTpc : Tpc::TPC_INVALID;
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
        const bool courtesyReminder = (w.isMeasureStart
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
        ec.bassTpc = dc.bassTpc;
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
    // then insert chord symbols, color-coded Roman numerals, and key/modulation markers per mode.
    const std::vector<LocalKey> localKeys = detectKeysViterbi(emitted);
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
            if (includeInversions && tpcIsValid(ec.bassTpc) && ec.bassTpc != ec.rootTpc) {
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
                rendering::score::LayoutContext layoutCtx(score);
                rendering::score::HarmonyLayout::layoutHarmony(h, h->mutldata(), layoutCtx);
                chordCenterX = h->ldata()->pos().x() + h->ldata()->bbox().center().x();
            }
        }

        if (wantFunctions) {
            const RomanResult roman = classifyRomanNumeral(ec, nextEc, nextEc2, lk.tonicPc, lk.isMinor, includeInversions);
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

                    rendering::score::LayoutContext layoutCtx(score);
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

        int dispBassTpc = includeInversions ? dc.bassTpc : Tpc::TPC_INVALID;
        if (!w.isMeasureStart && lastOutMeasure == m
            && dc.rootPc == lastOutRootPc && dc.templateIdx == lastOutTemplateIdx
            && !tpcIsValid(lastOutDisplayedBassTpc) && tpcIsValid(dispBassTpc)
            && mod12(tpc2pitch(dispBassTpc) - tpc2pitch(dc.rootTpc)) == 7) {
            dispBassTpc = Tpc::TPC_INVALID;
        }

        const bool sameChord = (dc.rootTpc == lastOutRootTpc
                                && dc.templateIdx == lastOutTemplateIdx
                                && dispBassTpc == lastOutDisplayedBassTpc);
        const bool courtesyReminder = (w.isMeasureStart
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
        ec.bassTpc = dc.bassTpc;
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
        if (includeInversions && tpcIsValid(ec.bassTpc) && ec.bassTpc != ec.rootTpc) {
            chordText += u"/" + tpc2name(ec.bassTpc, spelling, NoteCaseType::AUTO);
        }
        const RomanResult roman = classifyRomanNumeral(ec, nextEc, nextEc2, lk.tonicPc, lk.isMinor, includeInversions);
        const String keyText = formatKeyMarkerText(lk.tonicPc, lk.isMinor, spelling, false);

        oss << rs.measureNo << " | " << rs.beatNo << " | "
            << chordText.toStdString() << " | "
            << roman.text.toStdString() << " | "
            << keyText.toStdString() << "\n";
    }

    return String::fromStdString(oss.str());
}
} // namespace mu::engraving
