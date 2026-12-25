#pragma once

#include "core/chart/model/ChartBeat.h"

#include <algorithm>
#include <QString>
#include <QVector>

namespace miacode::simai {

// IDs are vector indices local to this published version.
struct ChartEditVersion {
    quint64 revision = 0;
    quint64 documentOpenGeneration = 0;
    int difficultyId = 0;
    bool operator==(const ChartEditVersion&) const = default;
};

struct ChartSourceRange {
    int start = 0;
    int end = 0; // exclusive UTF-16 offset within the difficulty body
};

struct ChartSlideSegment {
    int startKey;
    int endKey;
    QString shape;
    ChartSourceRange shapeRange; // The end key immediately follows this range.
};

struct ChartEditNote {
    ChartSourceRange range;
    ChartSourceRange token; // enclosing shorthand or shared-head expression
    ChartSourceRange separatorBefore; // separator before this token, if any
    ChartSourceRange address; // key digit or source sensor, including C1/C2 aliases
    ChartSourceRange duration; // brackets included, or an empty insertion point after the modifiers
    double second = 0;
    double endSecond = 0;
    int slotId = -1;
    int parseOrder = -1; // joins the playback marker after time/lane sorting
    int key = 0;
    int endKey = 0;
    QString kind;
    QString touchPad;
    QString slideShape; // First shape of a standard branch.
    QVector<ChartSlideSegment> segments;
    ChartSourceRange slideHead; // Shared key and flags. token covers the entire group, range this branch.
    int groupFirst = -1;
    int branchCount = 0;
    QChar headless; // '?' or '!', preserving the original head animation
    int slideDen = 0;
    int slideNum = 0;
    double traceSecond = 0;
    bool isBreak = false;
    bool isEx = false;
    bool isMine = false;
    bool isFirework = false;
    bool starTap = false;
    bool doubleStarTap = false;
    bool headBreak = false;
    bool trackBreak = false;
    bool headEx = false;
    bool headMine = false;
    bool trackMine = false;
    bool editable = false;
};

struct ChartTempo {
    ChartBeat beat;
    double second;
    double bpm;
    ChartSourceRange range;
};

struct ChartGridSection {
    ChartBeat beat;
    double second;
    double bpm;
    int meterNumerator;
    int meterDenominator;
    int firstMeasure;
    ChartBeat gridStep(int division) const { return {meterNumerator, qint64(meterDenominator) * division}; }
};

struct BeatSlot {
    ChartBeat beat;
    int subdivision = 4;
    ChartSourceRange divisionRange;
    ChartSourceRange range; // between real commas, excluding the terminating comma
    double second = 0.0; // media time including &first
    int insertionPoint = 0;
    int firstNote = 0;
    int noteCount = 0;
    bool editable = false;
};

struct ChartEditMap {
    ChartEditVersion version;
    QString source;
    QVector<ChartTempo> tempos;
    QVector<ChartGridSection> sections;
    ChartBeat endBeat;
    int appendOffset = 0;
    bool tailEditable = true;
    int tailDivision = 4;
    bool hasExplicitDivision = false;
    QVector<BeatSlot> beatSlots;
    QVector<ChartEditNote> notes;

    // Return size() for the writable tail and -1 for an unrepresentable interval.
    // Once an accumulated fraction overflows, earlier slots retain their exact beats.
    int intervalAt(ChartBeat beat) const
    {
        if (!beat.d) return -1;
        if (endBeat.d && !(beat < endBeat)) return int(beatSlots.size());
        const auto next = std::upper_bound(beatSlots.cbegin(), beatSlots.cend(), beat,
            [](ChartBeat at, const BeatSlot& slot) { return !slot.beat.d || at < slot.beat; });
        if (next == beatSlots.cbegin()) return -1;
        if (!endBeat.d && (next == beatSlots.cend() || !next->beat.d) && (next - 1)->beat != beat)
            return -1;
        return int(next - beatSlots.cbegin()) - 1;
    }
};

} // namespace miacode::simai
