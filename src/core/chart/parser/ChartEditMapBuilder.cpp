#include "core/chart/parser/ChartEditMapBuilder.h"
#include "core/chart/model/TimelineMarkerOffset.h"
#include "core/chart/model/ChartNoteSyntax.h"

#include <QRegularExpression>
#include <algorithm>

namespace miacode::simai {

namespace {

void mapSlideBranch(ChartEditNote& note, QStringView branch, const TimelineNoteMarker& marker)
{
    const bool hasHead = note.range.start == note.token.start;
    static const QRegularExpression signature(QStringLiteral(
        R"(\A(?:([1-8][bx?!]*))?((?:(?:pp|qq|V[1-8]|[-^<>pqszvw])[1-8])+)(b?)\[([0-9]+):([0-9]+)\]\z)"));
    const auto match = signature.matchView(branch);
    if (!match.hasMatch() || (match.capturedLength(1) > 0) != hasHead) return;
    note.slideDen = match.capturedView(4).toInt();
    note.slideNum = match.capturedView(5).toInt();
    if (note.slideDen <= 0 || note.slideNum <= 0) return;
    if (hasHead) note.slideHead = {note.token.start, note.range.start + int(match.capturedEnd(1))};

    int start = note.key;
    const auto chain = match.capturedView(2);
    const int offset = note.range.start + int(match.capturedStart(2));
    for (int i = 0; i < chain.size();) {
        const int begin = i++;
        if (chain[begin] == u'V' || ((chain[begin] == u'p' || chain[begin] == u'q') && chain[i] == chain[begin])) ++i;
        const int end = chain[i].digitValue();
        note.segments.append({start, end, chain.sliced(begin, i - begin).toString(), {offset + begin, offset + i}});
        start = end;
        ++i;
    }
    // Require agreement with the actual parser, including its single-segment wifi rule.
    if (note.segments.size() != marker.slideSegmentKeys.size() || start != marker.endLane) return;
    note.slideShape = note.segments.first().shape;
    if (!marker.hasHeadStar) note.headless = marker.headlessImmediate ? u'!' : u'?';
    note.editable = true;
}

} // namespace

ChartEditMapBuilder::ChartEditMapBuilder(ChartEditMap& map, const QString& source, double firstSeconds)
    : map_(map), firstSeconds_(firstSeconds)
{
    map_ = {};
    map_.source = source;
    map_.appendOffset = int(source.size());
}

void ChartEditMapBuilder::beginToken(int start, int length)
{
    if (map_.notes.size() > firstNote_ && pendingSeparator_.start == pendingSeparator_.end)
        valid_ = false; // missing separator between two source tokens
    token_ = {start, start + length};
    tokenFirstNote_ = map_.notes.size();
    recordedPart_ = false;
}

void ChartEditMapBuilder::notePart(int offsetInToken, int length, const TimelineNoteMarker* marker)
{
    ChartEditNote note;
    note.token = token_;
    note.range.start = token_.start + offsetInToken;
    note.range.end = note.range.start + length;
    if (!recordedPart_) note.separatorBefore = pendingSeparator_;
    if (marker) {
        note.parseOrder = marker->parseOrder;
        note.key = marker->lane;
        note.endKey = marker->endLane;
        note.kind = marker->type;
        note.touchPad = marker->touchPad;
        note.isBreak = marker->isBreak;
        note.isEx = marker->isEx || marker->headEx;
        note.isMine = marker->isMine || marker->trackMine || marker->headMine;
        note.isFirework = marker->isFirework;
        note.starTap = marker->tapUsesStarMaterial;
        note.doubleStarTap = marker->tapStarDouble;
        note.headBreak = marker->headBreak;
        note.trackBreak = marker->trackBreak;
        note.headEx = marker->headEx;
        note.headMine = marker->headMine;
        note.trackMine = marker->trackMine;
        note.second = marker->second + firstSeconds_;
        const bool hold = note.kind == "hold" || note.kind == "touch_hold";
        const bool touch = note.kind == "touch" || note.kind == "touch_hold";
        const bool slide = note.kind == "slide" || note.kind == "wifi";
        note.endSecond = hold || slide ? marker->endSecond + firstSeconds_ : note.second;
        const QStringView token = QStringView(map_.source).sliced(note.range.start, length);
        const int addressSize = touch && token.size() > 1 && token[1].isDigit() ? 2 : 1;
        note.address = {note.range.start, note.range.start + addressSize};
        const auto bracket = token.indexOf(u'[');
        const int durationStart = bracket < 0 ? length : int(bracket);
        note.duration = {note.range.start + durationStart, note.range.end};
        note.editable = note.kind == "tap" && !note.isMine && !note.starTap;
        if (slide) {
            note.traceSecond = marker->slideTraceSecond + firstSeconds_;
            mapSlideBranch(note, token, *marker);
        }
        if ((hold || touch) && note.range.start == note.token.start && note.range.end == note.token.end
            && !note.isMine && !note.starTap && durationStart >= addressSize
            && (!touch || isTouchSensor(token.first(addressSize).toString().toUpper()))
            && isEditDuration(token.sliced(durationStart))) {
            const auto flags = token.sliced(addressSize, durationStart - addressSize);
            const QStringView allowed = touch ? QStringView(u"hf") : QStringView(u"hbx");
            note.editable = std::all_of(flags.begin(), flags.end(), [&](QChar c) {
                return allowed.contains(c) && flags.count(c) == 1;
            }) && flags.contains(u'h') == hold;
        }
    } else {
        valid_ = false;
    }
    map_.notes.append(note);
    recordedPart_ = true;
}

void ChartEditMapBuilder::finishToken(const TimelineNoteMarker* marker)
{
    if (!recordedPart_) notePart(0, token_.end - token_.start, marker);
    auto begin = map_.notes.begin() + tokenFirstNote_;
    if (begin->kind == "slide" || begin->kind == "wifi") {
        const auto end = map_.notes.end();
        const bool complete = std::all_of(begin, end, [](const auto& n) { return n.editable && !n.segments.isEmpty(); });
        for (auto it = begin; it != end; ++it) {
            it->editable = complete;
            it->groupFirst = tokenFirstNote_;
            it->branchCount = int(end - begin);
            it->slideHead = begin->slideHead;
            it->address = {token_.start, token_.start + 1};
            if (!complete) it->slideShape.clear();
        }
    }
    pendingSeparator_ = {};
    lineHasOperand_ = true;
}

void ChartEditMapBuilder::separator(int position, int length)
{
    if (!lineHasOperand_) valid_ = false;
    pendingSeparator_ = {position, position + length};
    lineHasOperand_ = false;
}

void ChartEditMapBuilder::endLine()
{
    if (pendingSeparator_.start != pendingSeparator_.end) valid_ = false;
    lineHasOperand_ = false;
}

void ChartEditMapBuilder::section(double second, double bpm, int numerator, int denominator, int firstMeasure)
{
    ChartGridSection section{map_.endBeat, second + firstSeconds_, bpm, numerator, denominator, firstMeasure};
    if (!map_.sections.isEmpty() && map_.sections.last().beat == section.beat)
        map_.sections.last() = section;
    else map_.sections.append(section);
}

void ChartEditMapBuilder::tempo(int start, int end, double second, double bpm)
{
    map_.tempos.append({map_.endBeat, second + firstSeconds_, bpm, {start, end}});
}

void ChartEditMapBuilder::subdivision(int start, int end, int value)
{
    divisionRange_ = {start, end};
    map_.tailDivision = value;
    map_.hasExplicitDivision = true;
}

void ChartEditMapBuilder::finishSlot(int comma, double chartSecond, int errors, int division)
{
    BeatSlot slot;
    slot.beat = map_.endBeat;
    slot.subdivision = division;
    slot.divisionRange = divisionRange_;
    divisionRange_ = {};
    map_.endBeat = map_.endBeat + ChartBeat(1, division);
    map_.appendOffset = int(map_.source.size());
    slot.range = {slotStart_, comma};
    slot.second = timeline::offset::shiftedTimelineSecond(chartSecond, firstSeconds_,
        timeline::offset::NonFiniteHandling::PassThrough);
    slot.firstNote = firstNote_;
    slot.noteCount = map_.notes.size() - firstNote_;
    slot.insertionPoint = slot.noteCount ? map_.notes.constLast().token.end : comma;
    slot.editable = valid_ && errors == previousErrors_ && pendingSeparator_.start == pendingSeparator_.end;
    for (int i = firstNote_; i < map_.notes.size(); ++i) {
        map_.notes[i].slotId = map_.beatSlots.size();
        map_.notes[i].editable &= slot.editable;
    }
    map_.beatSlots.append(slot);
    slotStart_ = comma + 1;
    firstNote_ = map_.notes.size();
    previousErrors_ = errors;
    pendingSeparator_ = {};
    lineHasOperand_ = false;
    valid_ = true;
}

void ChartEditMapBuilder::finishBody(int errors)
{
    map_.tailEditable = valid_ && errors == previousErrors_ && map_.notes.size() == firstNote_;
    // A trailing note is visible to the lenient parser but has no confirmed beat slot.
    for (int i = firstNote_; i < map_.notes.size(); ++i) map_.notes[i].editable = false;
}

} // namespace miacode::simai
