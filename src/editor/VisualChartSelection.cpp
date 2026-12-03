#include "editor/VisualChartEdit.h"
#include "core/chart/parser/SimaiParser.h"

#include <QSet>
#include <algorithm>
#include <limits>

namespace miacode::editor {
using simai::ChartBeat;
using simai::ChartSourceRange;

SimaiTextEditTransaction VisualChartEdit::joinChanges(QVector<SimaiTextEditTransaction> changes) const
{
    if (changes.isEmpty()) return {};
    std::stable_sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) {
        return a.replacementStart < b.replacementStart;
    });
    const int start = changes.first().replacementStart;
    int pos = start;
    QString result;
    for (const auto& change : changes) {
        if (!change.hasEdit || change.replacementStart < pos) return {};
        result += QStringView(currentText).sliced(pos, change.replacementStart - pos);
        result += change.replacementText;
        pos = change.replacementEnd;
    }
    return replace(start, pos, result);
}

QVector<int> VisualChartEdit::selectedOperands(QVector<int> ids) const
{
    if (!current()) return {};
    for (int& id : ids) {
        if (id < 0 || id >= map.notes.size()) return {};
        const auto& n = map.notes.at(id);
        if (!n.editable) return {};
        if (n.groupFirst >= 0) id = n.groupFirst; // A box selects the common star as one musical operand.
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

ChartClip VisualChartEdit::copySelection(QVector<int> ids) const
{
    ChartClip clip;
    ChartBeat origin;
    int previousSlot = -1;
    int previousId = -1;
    for (int id : selectedOperands(std::move(ids))) {
        const auto& n = map.notes.at(id);
        const auto beat = map.beatSlots.at(n.slotId).beat;
        if (clip.isEmpty()) origin = beat;
        if (n.slotId != previousSlot) {
            clip.append({beat - origin, {}});
        } else {
            // Keep distinct simultaneous groups distinct when intervening notes were omitted.
            QChar separator = u'/';
            for (int j = previousId + 1; j <= id; ++j) {
                const auto r = map.notes.at(j).separatorBefore;
                if (r.end > r.start && currentText[r.start] == u'\x60') separator = u'\x60';
            }
            clip.last().notes += separator;
        }
        const auto r = n.groupFirst >= 0 ? n.token : n.range;
        clip.last().notes += QStringView(currentText).sliced(r.start, r.end - r.start);
        previousSlot = n.slotId;
        previousId = id;
    }
    return clip;
}

namespace {

bool validChords(const QStringList& chords)
{
    // Reparse the compact selection once, independently of the destination document.
    if (chords.isEmpty()) return false;
    const QString probe = QStringLiteral("(120){4}") + chords.join(',') + ',';
    simai::ChartEditMap parsed;
    const auto result = SimaiParser::parseForTimeline(probe, {}, parsed, 0);
    if (!result.ok || parsed.beatSlots.size() != chords.size()) return false;
    QVector<int> ids;
    for (int i = 0; i < parsed.notes.size(); ++i) ids.append(i);
    const auto canonical = VisualChartEdit{parsed, probe, parsed.version}.copySelection(std::move(ids));
    if (canonical.size() != chords.size()) return false;
    for (int i = 0; i < chords.size(); ++i)
        if (canonical[i].notes != chords[i]) return false;
    return true;
}

} // namespace

SimaiTextEditTransaction VisualChartEdit::transformSelection(QVector<int> ids, chart_transform::ChartTransformOp op) const
{
    QVector<SimaiTextEditTransaction> changes;
    QStringList mappedSlides;
    for (int id : selectedOperands(std::move(ids))) {
        const auto& n = map.notes.at(id);
        const auto r = n.groupFirst >= 0 ? n.token : n.range;
        const auto spelling = currentText.mid(r.start, r.end - r.start);
        const auto mapped = chart_transform::transformChartText(spelling, op);
        if (mapped == spelling) continue;
        if (n.groupFirst >= 0) mappedSlides.append(mapped);
        changes.append(replace(r.start, r.end, mapped));
    }
    if (!mappedSlides.isEmpty() && !validChords(mappedSlides)) return {};
    return joinChanges(std::move(changes));
}

SimaiTextEditTransaction VisualChartEdit::removeSelection(QVector<int> ids) const
{
    const auto operands = selectedOperands(std::move(ids));
    QSet<int> removed(operands.begin(), operands.end());
    QVector<SimaiTextEditTransaction> changes;
    int previousSlot = -1;
    for (int id : operands) {
        const auto& selected = map.notes.at(id);
        if (selected.slotId == previousSlot) continue;
        previousSlot = selected.slotId;
        const auto& slot = map.beatSlots.at(previousSlot);
        QVector<ChartSourceRange> separators;
        bool hasLeft = false;
        const auto flushSeparators = [&](bool hasRight) {
            int keep = -1;
            if (hasLeft && hasRight && !separators.isEmpty()) {
                keep = 0;
                for (int k = 0; k < separators.size(); ++k)
                    if (currentText[separators[k].start] == u'\x60') { keep = k; break; }
            }
            for (int k = 0; k < separators.size(); ++k)
                if (k != keep) changes.append(replace(separators[k].start, separators[k].end, {}));
            separators.clear();
        };
        for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount;) {
            const auto& first = map.notes.at(i);
            if (first.separatorBefore.end > first.separatorBefore.start) separators.append(first.separatorBefore);
            bool retained = false;
            do {
                const auto& n = map.notes.at(i);
                const int operand = n.groupFirst >= 0 ? n.groupFirst : i;
                if (!removed.contains(operand)) retained = true;
                else if (operand == i) {
                    const auto r = n.groupFirst >= 0 ? n.token : n.range;
                    changes.append(replace(r.start, r.end, {}));
                }
                ++i;
            } while (i < slot.firstNote + slot.noteCount && map.notes.at(i).token.start == first.token.start);
            if (retained) { flushSeparators(true); hasLeft = true; }
        }
        flushSeparators(false);
    }
    return joinChanges(std::move(changes));
}

// All moments in one original comma interval share the least common subdivision.
// Copy original source (including comments) once, then restore its original cadence.
SimaiTextEditTransaction VisualChartEdit::insertInterval(const simai::BeatSlot* slot, int division,
                                                        const ChartClip& moments, bool tempo) const
{
    if (moments.isEmpty() || division <= 0 || (slot ? !slot->editable : !map.tailEditable)) return {};
    const auto base = slot ? slot->beat : map.endBeat;
    const int original = slot ? slot->subdivision : division;
    const auto divisor = [](qint64 d) { return QString("{%1}").arg(d); };
    const bool atSlot = slot && moments.first().beat == base;
    if (atSlot && moments.size() == 1) {
        const auto& item = moments.first().notes;
        if (tempo) {
            const int at = slot->noteCount ? map.notes.at(slot->firstNote).token.start : slot->range.end;
            return replace(at, at, item + divisor(original));
        }
        return replace(slot->insertionPoint, slot->insertionPoint, (slot->noteCount ? "/" + item : item));
    }
    qint64 fine = original;
    for (const auto& moment : moments) {
        const auto gap = moment.beat - base;
        if (!gap.d || qMulOverflow(fine / std::gcd(fine, gap.d), gap.d, &fine)
            || fine > std::numeric_limits<int>::max()) return {};
    }
    int start, end;
    QString text, suffix;
    qint64 cursor = 0;
    if (slot) {
        const auto old = slot->divisionRange;
        const int operand = slot->noteCount ? map.notes.at(slot->firstNote).token.start : slot->range.end;
        start = old.end ? old.start : operand;
        end = slot->range.end + 1;
        const int afterDirective = old.end ? old.end : operand;
        text = divisor(fine) + currentText.mid(afterDirective, end - afterDirective);
        if (atSlot) text.insert(divisor(fine).size() + slot->insertionPoint - afterDirective,
                                (slot->noteCount ? "/" : "") + moments.first().notes);
        cursor = 1;
    } else {
        start = end = map.appendOffset;
        const int line = start ? currentText.lastIndexOf('\n', start - 1) + 1 : 0;
        const int newline = line ? line - 1 : currentText.indexOf('\n', start);
        const QString eol = newline > 0 && currentText[newline - 1] == '\r' ? "\r\n" : "\n";
        if (start > line && currentText.mid(line, start - line).contains("||")) text += eol;
        if (map.beatSlots.isEmpty() && map.tempos.isEmpty()) text += "(120)";
        if ((!map.hasExplicitDivision && map.beatSlots.isEmpty()) || map.tailDivision != fine) text += divisor(fine);
        if (start == line && start < currentText.size()) suffix = eol;
    }
    for (int i = atSlot ? 1 : 0; i < moments.size(); ++i) {
        const auto cells = (moments[i].beat - base).scaled(fine);
        if (cells.d != 1 || cells.n < cursor || cells.n > std::numeric_limits<int>::max()) return {};
        text += QString(cells.n - cursor, ',') + moments[i].notes;
        if (tempo) text += divisor(fine);
        text += ',';
        cursor = cells.n + 1;
    }
    if (slot) {
        if (cursor > fine / original) return {};
        text += QString(fine / original - cursor, ',') + divisor(original);
    }
    return replace(start, end, text + suffix);
}

SimaiTextEditTransaction VisualChartEdit::pasteSelection(ChartBeat beat, int division, const ChartClip& clip) const
{
    if (!current() || !beat.d || !map.endBeat.d || clip.isEmpty() || clip.first().beat != ChartBeat{}) return {};
    QVector<SimaiTextEditTransaction> changes;
    QStringList chords;
    for (int i = 0; i < clip.size(); ++i) {
        if (!clip[i].beat.d || (i && !(clip[i - 1].beat < clip[i].beat))) return {};
        chords.append(clip[i].notes);
    }
    if (!validChords(chords)) return {};
    int interval = -2;
    ChartClip moments;
    const auto flush = [&] {
        auto change = insertInterval(interval < 0 ? nullptr : &map.beatSlots.at(interval), division, moments, false);
        if (!change.hasEdit) return false;
        changes.append(change);
        moments.clear();
        return true;
    };
    for (const auto& entry : clip) {
        const auto at = beat + entry.beat;
        if (!at.d || entry.notes.isEmpty()) return {};
        const auto next = std::upper_bound(map.beatSlots.cbegin(), map.beatSlots.cend(), at,
            [](auto b, const auto& slot) { return b < slot.beat; });
        const int index = at < map.endBeat ? int(next - map.beatSlots.cbegin()) - 1 : -1;
        if (index != interval && !moments.isEmpty() && !flush()) return {};
        interval = index;
        moments.append({at, entry.notes});
    }
    if (!flush()) return {};
    return joinChanges(std::move(changes));
}

} // namespace miacode::editor
