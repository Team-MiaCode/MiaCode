#include "core/chart/parser/ChartEditMapBuilder.h"
#include "core/chart/model/TimelineMarkerOffset.h"

namespace miacode::simai {

ChartEditMapBuilder::ChartEditMapBuilder(ChartEditMap& map, const QString& source, double firstSeconds)
    : map_(map), firstSeconds_(firstSeconds)
{
    map_ = {};
    map_.source = source;
}

void ChartEditMapBuilder::beginToken(int start, int length)
{
    if (map_.notes.size() > firstNote_ && pendingSeparator_.start == pendingSeparator_.end)
        valid_ = false; // missing separator between two source tokens
    token_ = {start, start + length};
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
        note.editable = marker->type == QLatin1String("tap") && !marker->isMine && !marker->tapUsesStarMaterial;
    } else {
        valid_ = false;
    }
    map_.notes.append(note);
    recordedPart_ = true;
}

void ChartEditMapBuilder::finishToken(const TimelineNoteMarker* marker)
{
    if (!recordedPart_) notePart(0, token_.end - token_.start, marker);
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

void ChartEditMapBuilder::finishSlot(int comma, double chartSecond, int errors)
{
    BeatSlot slot;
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

void ChartEditMapBuilder::finishBody()
{
    // A trailing note is visible to the lenient parser but has no confirmed beat slot.
    for (int i = firstNote_; i < map_.notes.size(); ++i) map_.notes[i].editable = false;
}

} // namespace miacode::simai
