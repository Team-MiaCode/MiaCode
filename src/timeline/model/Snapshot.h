#pragma once

#include <algorithm>
#include <limits>

#include <QString>
#include <QtGlobal>
#include <QVector>

#include "core/video/PreviewGameplayConfig.h"

namespace miacode::timeline::model {

enum class NoteKind {
    Unknown,
    Tap,
    Hold,
    Slide,
    Wifi,
    Touch,
    TouchHold,
};

enum NoteFlag : quint32 {
    IsEach = 1u << 0,
    IsBreak = 1u << 1,
    IsEx = 1u << 2,
    IsFirework = 1u << 3,
    SlideEach = 1u << 4,
    SameHeadSlide = 1u << 5,
    HeadEach = 1u << 6,
    HeadBreak = 1u << 7,
    HeadEx = 1u << 8,
    TrackBreak = 1u << 9,
    HasHeadStar = 1u << 10,
    TapUsesStarMaterial = 1u << 11,
    TapStarDouble = 1u << 12,
    SlideHeadUsesTapMaterial = 1u << 13,
    HeadlessImmediate = 1u << 14,
    IsMine = 1u << 15,
    TrackMine = 1u << 16,
};

struct Beat {
    double secondOffset = 0.0;
    int sourceCol = 1;
    int subdivisionBeats = 4;
    int subdivisionIndex = 0;
    bool major = false;

    bool operator==(const Beat&) const = default;
};

struct Note {
    double secondOffset = 0.0;
    double endSecondOffset = -1.0;
    double slideTraceSecondOffset = -1.0;
    // HS multiplier frozen when this note was parsed.
    double hsMultiplier = 1.0;
    int sourceCol = 1;
    int lane = 1;
    int endLane = 1;
    int eachGroupId = -1;
    NoteKind kind = NoteKind::Unknown;
    quint32 flags = HasHeadStar;
};

struct CursorAnchor {
    int sourceCol = 1;
    int lane = -1;
    double secondOffset = 0.0;

    bool operator==(const CursorAnchor&) const = default;
};

struct VisibleLineRange {
    int begin = 0;
    int end = 0;
};

struct VisibleNoteRef {
    int lineIndex = 0;
    int noteIndex = 0;
};

struct Line {
    int lineId = 0;
    int lineNumber = 1;
    int startPosition = 0;
    double startSecond = 0.0;
    double endSecond = 0.0;
    QVector<double> measureLineSecondOffsets;
    QVector<int> measureLineMeterNumerators;
    QVector<int> measureLineMeterDenominators;
    // Real within-measure beat step (seconds) for each measure line, i.e.
    // noteStepSeconds(bpm, denominator). Used to draw subdivision lines on the
    // true beat grid clipped to a 变拍/变BPM boundary, so a truncated measure
    // never spaces its beat lines as if it were a full measure.
    QVector<double> measureLineBeatStepSeconds;
    QVector<Beat> beats;
    QVector<Note> notes;
};

struct Snapshot {
    QVector<Line> lines;
    QVector<double> measureLineSeconds;
    QVector<int> measureLineMeterNumerators;
    QVector<int> measureLineMeterDenominators;
    // Parallel to measureLineSeconds: real within-measure beat step (seconds)
    // governing the span AFTER each measure line (see Line).
    QVector<double> measureLineBeatStepSeconds;
    QVector<double> noteVisualEndPrefixMaxWithSlideTracks;
    QVector<double> noteVisualEndPrefixMaxWithoutSlideTracks;
    double trailingMeasureLineStartSecond = 0.0;
    double trailingMeasureLineStepSeconds = 0.0;
    int trailingMeasureLineMeterNumerator = 4;
    int trailingMeasureLineMeterDenominator = 4;
    double durationSeconds = 0.0;
    double minimumSecond = -0.5;
    double maximumSecond = 1.0;

    bool hasOrderedGrid() const
    {
        return lines.size() == orderedGrid_.lines.size()
            && lines.constData() == orderedGrid_.lines.constData()
            && measureLineSeconds.size() == orderedGrid_.measures.size()
            && measureLineSeconds.constData() == orderedGrid_.measures.constData();
    }

private:
    friend class Model;
    void replaceLineNotes(int index, const Line& parsed);

    // These are implicitly shared references to the validated buffers. A
    // detached or manually constructed snapshot falls back to a linear scan.
    struct {
        QVector<Line> lines;
        QVector<double> measures;
    } orderedGrid_;
};

inline constexpr double kFireworkDuration =
    miacode::preview_gameplay::kFireworkMaxDurationSeconds;

inline bool flagSet(const Note& note, NoteFlag flag)
{
    return (note.flags & static_cast<quint32>(flag)) != 0u;
}

inline double absoluteSecond(const Line& line, double secondOffset)
{
    return line.startSecond + secondOffset;
}

inline double noteBodyEndSecond(
    const Line& line,
    const Note& note,
    bool includeSlideTracks = true)
{
    const double startSecond = absoluteSecond(line, note.secondOffset);
    const double endSecond = note.endSecondOffset >= 0.0
        ? absoluteSecond(line, note.endSecondOffset)
        : startSecond;
    double visualEnd = startSecond;
    if ((note.kind == NoteKind::Hold || note.kind == NoteKind::TouchHold)
        && endSecond > startSecond) {
        visualEnd = qMax(visualEnd, endSecond);
    }
    if (includeSlideTracks
        && (note.kind == NoteKind::Slide || note.kind == NoteKind::Wifi)) {
        visualEnd = qMax(visualEnd, endSecond);
    }
    return visualEnd;
}

inline double noteExportVisualEndSecond(
    const Line& line,
    const Note& note,
    bool includeSlideTracks = true)
{
    const double startSecond = absoluteSecond(line, note.secondOffset);
    const double endSecond = note.endSecondOffset >= 0.0
        ? absoluteSecond(line, note.endSecondOffset)
        : startSecond;
    double visualEnd = noteBodyEndSecond(line, note, includeSlideTracks);
    if (note.kind == NoteKind::Tap
        || note.kind == NoteKind::Hold
        || note.kind == NoteKind::Slide
        || note.kind == NoteKind::Wifi) {
        const double effectSecond = note.kind == NoteKind::Hold ? endSecond : startSecond;
        visualEnd = qMax(visualEnd, effectSecond + miacode::preview_gameplay::kJudgeEffectDurationSeconds);
    } else if (note.kind == NoteKind::Touch) {
        visualEnd = qMax(visualEnd, startSecond + miacode::preview_gameplay::kJudgeEffectTouchDurationSeconds);
    } else if (note.kind == NoteKind::TouchHold) {
        visualEnd = qMax(visualEnd, endSecond + miacode::preview_gameplay::kJudgeEffectDurationSeconds);
    }
    if (flagSet(note, IsFirework)
        && (note.kind == NoteKind::Touch || note.kind == NoteKind::TouchHold)) {
        const double triggerSecond = (note.kind == NoteKind::TouchHold && endSecond > startSecond)
            ? endSecond
            : startSecond;
        visualEnd = qMax(visualEnd, triggerSecond + kFireworkDuration);
    }
    return visualEnd;
}

inline double lineVisualEndSecond(const Line& line, bool includeSlideTracks)
{
    double visualEnd = -std::numeric_limits<double>::infinity();
    for (const Note& note : line.notes) {
        const double startSecond = absoluteSecond(line, note.secondOffset);
        const double endSecond = note.endSecondOffset >= 0.0
            ? absoluteSecond(line, note.endSecondOffset)
            : startSecond;
        visualEnd = qMax(visualEnd, startSecond);

        if ((note.kind == NoteKind::Hold || note.kind == NoteKind::TouchHold)
            && endSecond > startSecond) {
            visualEnd = qMax(visualEnd, endSecond);
        }
        if (includeSlideTracks
            && (note.kind == NoteKind::Slide || note.kind == NoteKind::Wifi)) {
            visualEnd = qMax(visualEnd, endSecond);
        }
        if (flagSet(note, IsFirework)
            && (note.kind == NoteKind::Touch || note.kind == NoteKind::TouchHold)) {
            const double triggerSecond = (note.kind == NoteKind::TouchHold && endSecond > startSecond)
                ? endSecond
                : startSecond;
            visualEnd = qMax(visualEnd, triggerSecond + kFireworkDuration);
        }
    }
    return visualEnd;
}

inline VisibleLineRange visibleNoteLineRange(
    const QVector<Line>& lines,
    const QVector<double>& noteVisualEndPrefixMax,
    double startSecond,
    double endSecond)
{
    VisibleLineRange range;
    if (lines.isEmpty()) {
        return range;
    }

    const double boundedStart = qMin(startSecond, endSecond);
    const double boundedEnd = qMax(startSecond, endSecond);
    const auto endIt = std::upper_bound(
        lines.cbegin(),
        lines.cend(),
        boundedEnd,
        [](double targetSecond, const Line& line) {
            return targetSecond < line.startSecond;
        });
    range.end = static_cast<int>(std::distance(lines.cbegin(), endIt));
    if (range.end <= 0 || noteVisualEndPrefixMax.size() < range.end) {
        range.begin = range.end;
        return range;
    }

    const auto beginIt = std::lower_bound(
        noteVisualEndPrefixMax.cbegin(),
        noteVisualEndPrefixMax.cbegin() + range.end,
        boundedStart,
        [](double prefixVisualEnd, double targetSecond) {
            return prefixVisualEnd < targetSecond;
        });
    range.begin = static_cast<int>(std::distance(noteVisualEndPrefixMax.cbegin(), beginIt));
    return range;
}

inline QVector<VisibleNoteRef> visibleNotePaintOrder(
    const QVector<Line>& lines,
    const VisibleLineRange& range)
{
    QVector<VisibleNoteRef> refs;
    if (lines.isEmpty()) {
        return refs;
    }

    const int begin = qBound(0, range.begin, lines.size());
    const int end = qBound(begin, range.end, lines.size());
    int reserveCount = 0;
    for (int lineIndex = begin; lineIndex < end; ++lineIndex) {
        reserveCount += lines.at(lineIndex).notes.size();
    }
    refs.reserve(reserveCount);

    for (int lineIndex = begin; lineIndex < end; ++lineIndex) {
        const Line& line = lines.at(lineIndex);
        for (int noteIndex = 0; noteIndex < line.notes.size(); ++noteIndex) {
            refs.append(VisibleNoteRef{lineIndex, noteIndex});
        }
    }
    return refs;
}

inline quint64 locationId(int lineNumber, int sourceCol)
{
    const quint32 linePart = static_cast<quint32>(lineNumber > 0 ? lineNumber : 0);
    const quint32 colPart = static_cast<quint32>(sourceCol > 0 ? sourceCol : 0);
    return (static_cast<quint64>(linePart) << 32) | static_cast<quint64>(colPart);
}

inline quint64 locationId(const Line& line, const Note& note)
{
    return locationId(line.lineNumber, note.sourceCol);
}

}  // namespace miacode::timeline::model
