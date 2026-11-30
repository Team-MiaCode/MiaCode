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
    for (int i = 0; i < map.notes.size(); ++i)
        if (map.notes[i].editable != (i == 2 || i == 3)) return false;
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
bool holdAndTouchRanges()
{
    const QString source = QStringLiteral("|| 🎵\r\n(120){4}1h/2bh[8:3]/3xh[16:5],C1/C2hf[#0.75]/E8f,");
    miacode::simai::ChartEditMap map;
    SimaiParser::parseForTimeline(source, {}, map, 1.25);
    if (map.notes.size() != 6 || map.beatSlots.size() != 2) return false;
    const QStringList addresses{"1", "2", "3", "C1", "C2", "E8"};
    const QStringList durations{"", "[8:3]", "[16:5]", "", "[#0.75]", ""};
    for (int i = 0; i < map.notes.size(); ++i) {
        const auto& n = map.notes[i];
        if (!n.editable || source.mid(n.address.start, n.address.end - n.address.start) != addresses[i]
            || source.mid(n.duration.start, n.duration.end - n.duration.start) != durations[i]) return false;
    }
    return map.notes[0].endSecond == 1.25 && map.notes[1].endSecond == 2.0
        && map.notes[1].isBreak && map.notes[2].isEx && map.notes[4].endSecond == 2.5
        && map.notes[4].touchPad == "C" && map.notes[4].isFirework && map.notes[5].isFirework;
}

}

int main()
{
    if (!holdAndTouchRanges()) { qCritical() << "hold and touch source ranges"; return 1; }
    if (!checkSlots()) { qCritical() << "slot ranges, UTF-16, BPM, meter or first offset"; return 1; }
    if (!checkReadOnly()) { qCritical() << "read-only branch or malformed range"; return 1; }
    return 0;
}
