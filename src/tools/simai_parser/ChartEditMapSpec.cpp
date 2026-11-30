#include "core/chart/model/ChartEditMap.h"
#include "core/chart/parser/SimaiParser.h"

#include <QDebug>

namespace {

bool checkSlots()
{
    const QString text = QStringLiteral("|| \U0001F3B5 ,\r\n(120){4},12,|| 3/4\r\n(240){8}3bx,,E");
    miacode::simai::ChartEditMap map;
    const auto parsed = SimaiParser::parseForTimeline(text, {}, map, -0.25);
    const auto playback = SimaiParser::parseForTimeline(text);
    if (!parsed.ok || map.beatSlots.size() != 4 || map.notes.size() != 3
        || playback.beatMarkers.size() != map.beatSlots.size()) return false;

    const double times[] = {-0.25, 0.25, 0.75, 0.875};
    int previousEnd = -1;
    for (int i = 0; i < map.beatSlots.size(); ++i) {
        const auto& slot = map.beatSlots[i];
        if (!slot.editable || slot.range.start != previousEnd + 1 || text.at(slot.range.end) != ','
            || slot.second != times[i] || slot.second != playback.beatMarkers[i].second - 0.25)
            return false;
        previousEnd = slot.range.end;
    }
    const auto& first = map.beatSlots.first();
    const auto& last = map.beatSlots.last();
    const auto& a = map.notes[0];
    const auto& b = map.notes[1];
    const auto& modified = map.notes[2];
    return map.source == text && first.insertionPoint == text.indexOf(QStringLiteral("{4},")) + 3
        && last.insertionPoint == last.range.end && last.noteCount == 0
        && a.key == 1 && b.key == 2 && a.slotId == 1 && b.slotId == 1
        && a.range.start == text.indexOf(QStringLiteral("12,")) && a.range.end == b.range.start
        && b.range.end == a.token.end && a.token.start == b.token.start
        && modified.editable && modified.key == 3 && modified.isBreak && modified.isEx
        && text.sliced(modified.range.start, modified.range.end - modified.range.start) == "3bx";
}

bool checkReadOnly()
{
    const QString text = QStringLiteral("(120){4}5bq2[4:1]*p8[4:1],7h[4:1],C,1//2,3h[,4");
    miacode::simai::ChartEditMap map;
    const auto parsed = SimaiParser::parseForTimeline(text, {}, map, 0);
    if (map.beatSlots.size() != 5 || map.notes.size() != 8 || parsed.noteMarkers.size() != 7)
        return false;
    for (const auto& note : map.notes) if (note.editable) return false;
    const auto& first = map.notes[0];
    const auto& branch = map.notes[1];
    return first.key == 5 && branch.key == 5 && first.headBreak && branch.headBreak
        && first.range.end == text.indexOf('*') && branch.range.start == first.range.end + 1
        && branch.range.end == text.indexOf(',') && first.token.end == branch.token.end
        && first.endKey == 2 && branch.endKey == 8 && first.parseOrder != branch.parseOrder
        && map.notes[2].kind == "hold" && map.notes[3].touchPad == "C"
        && !map.beatSlots[3].editable && !map.beatSlots[4].editable
        && map.notes[6].parseOrder == -1 && map.notes.last().slotId == -1;
}
}

int main()
{
    if (!checkSlots()) { qCritical() << "slot ranges, UTF-16, BPM, meter or first offset"; return 1; }
    if (!checkReadOnly()) { qCritical() << "read-only branch or malformed range"; return 1; }
    return 0;
}
