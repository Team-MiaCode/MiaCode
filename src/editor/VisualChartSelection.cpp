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
    qsizetype remaining = maxPasteCharacters;
    int previousSlot = -1;
    int previousId = -1;
    for (int id : selectedOperands(std::move(ids))) {
        const auto& n = map.notes.at(id);
        const auto beat = map.beatSlots.at(n.slotId).beat;
        const auto r = n.groupFirst >= 0 ? n.token : n.range;
        // Each operand also needs a separator or a terminating comma.
        if (r.end - r.start >= remaining) return {};
        remaining -= r.end - r.start + 1;
        if (clip.isEmpty()) origin = beat;
        if (n.slotId != previousSlot) {
            const auto offset = beat - origin;
            if (!offset.d || (!clip.isEmpty() && !(clip.last().beat < offset))) return {};
            clip.append({offset, {}});
        } else {
            // Keep distinct simultaneous groups distinct when intervening notes were omitted.
            QChar separator = u'/';
            for (int j = previousId + 1; j <= id; ++j) {
                const auto r = map.notes.at(j).separatorBefore;
                if (r.end > r.start && currentText[r.start] == u'\x60') separator = u'\x60';
            }
            clip.last().notes += separator;
        }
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

namespace {

SimaiTextEditTransaction tooLarge(PasteError* error)
{
    if (error) *error = PasteError::TooLarge;
    return {};
}

// Retain the existing notation for compact runs. Sparse gaps can use local
// subdivisions instead of propagating a common denominator across the chart.
int compactDivision(const ChartClip& moments, ChartBeat base, int original, bool inSlot, qsizetype budget)
{
    qint64 fine = original;
    for (const auto& moment : moments) {
        const auto gap = moment.beat - base;
        if (!gap.d || qMulOverflow(fine / std::gcd(fine, gap.d), gap.d, &fine)
            || fine > std::numeric_limits<int>::max()) return 0;
    }
    const ChartBeat span = inSlot ? ChartBeat(1, original) : moments.last().beat - base;
    const auto cells = span.scaled(fine);
    return cells.d == 1 && cells.n <= qMin(budget / 2, 8 * moments.size()) ? int(fine) : 0;
}

// Emit each gap on its own grid. A whole-note or binary beat between two
// unrelated tuplets often needs hundreds of commas instead of their LCM.
bool writeSparseGap(ChartBeat from, ChartBeat to, const auto& write)
{
    const auto gap = to - from;
    const auto usable = [](ChartBeat run) {
        return run.n > 0 && run.d > 0 && run.d <= std::numeric_limits<int>::max();
    };
    if (usable(gap) && (gap.d == 1 || gap.n <= 8)) return write(gap.d, gap.n);

    const qint64 firstWhole = from.n / from.d + (from.n % from.d != 0);
    const qint64 lastWhole = to.n / to.d;
    if (firstWhole <= lastWhole) {
        const qint64 leading = from.n % from.d ? from.d - from.n % from.d : 0;
        const qint64 whole = lastWhole - firstWhole, trailing = to.n % to.d;
        qint64 splitCost;
        const bool overflow = qAddOverflow(leading, whole, &splitCost)
            || qAddOverflow(splitCost, trailing, &splitCost);
        const bool unsupported = (leading && from.d > std::numeric_limits<int>::max())
            || (trailing && to.d > std::numeric_limits<int>::max());
        if (usable(gap) && (unsupported || overflow || gap.n <= splitCost)) return write(gap.d, gap.n);
        return (!leading || write(from.d, leading)) && (!whole || write(1, whole))
            && (!trailing || write(to.d, trailing));
    }

    // Work in the local bar so a late chart position cannot overflow the pivot.
    const ChartBeat a(from.n % from.d, from.d), b(to.n % to.d, to.d);
    for (int division = 2; division <= 384; division *= 2) {
        const auto cells = a.scaled(division);
        if (!cells.d) break;
        const ChartBeat pivot(cells.n / cells.d + 1, division);
        if (!(pivot < b)) continue;
        const auto left = pivot - a, right = b - pivot;
        if (usable(left) && usable(right)
            && (!usable(gap) || (left.n < gap.n && right.n < gap.n - left.n)))
            return write(left.d, left.n) && write(right.d, right.n);
        break;
    }
    return usable(gap) && write(gap.d, gap.n);
}

} // namespace

SimaiTextEditTransaction VisualChartEdit::insertInterval(const simai::BeatSlot* slot, int division,
    const ChartClip& moments, bool tempo, qsizetype budget, PasteError* error) const
{
    if (moments.isEmpty() || division <= 0 || (slot ? !slot->editable : !map.tailEditable)) return {};
    const auto base = slot ? slot->beat : map.endBeat;
    const int original = slot ? slot->subdivision : division;
    const bool atBase = moments.first().beat == base;
    if (slot && atBase && moments.size() == 1) {
        const auto& item = moments.first().notes;
        const int at = tempo && slot->noteCount ? map.notes.at(slot->firstNote).token.start : slot->insertionPoint;
        const QString delimiter = tempo ? QString("{%1}").arg(original) : QString();
        const bool chord = !tempo && slot->noteCount;
        if (item.size() + delimiter.size() + int(chord) > budget) return tooLarge(error);
        return replace(at, at, chord ? "/" + item : item + delimiter);
    }

    int start = map.appendOffset, end = start, body = start;
    QString prefix, suffix;
    if (slot) {
        const auto old = slot->divisionRange;
        const int operand = slot->noteCount ? map.notes.at(slot->firstNote).token.start : slot->range.end;
        start = old.end ? old.start : operand;
        body = old.end ? old.end : operand;
        end = slot->range.end + 1;
    } else {
        const int line = start ? currentText.lastIndexOf('\n', start - 1) + 1 : 0;
        const int newline = line ? line - 1 : currentText.indexOf('\n', start);
        const QString eol = newline > 0 && currentText[newline - 1] == '\r' ? "\r\n" : "\n";
        if (start > line && QStringView(currentText).sliced(line, start - line).contains(u"||")) prefix += eol;
        if (map.beatSlots.isEmpty() && map.tempos.isEmpty()) prefix += "(120)";
        if (start == line && start < currentText.size()) suffix = eol;
    }

    int uniform = compactDivision(moments, base, original, slot != nullptr, budget);
    const auto source = QStringView(currentText);
    // Size the exact output first, including preserved comments and directives.
    // Only the second pass materializes commas.
    const auto render = [&](QString* output) -> qsizetype {
        qsizetype size = 0;
        const auto append = [&](QStringView text) {
            if (text.size() > budget - size) return false;
            size += text.size();
            if (output) output->append(text);
            return true;
        };
        if (!append(prefix)) return -1;
        int active = slot || (!map.hasExplicitDivision && map.beatSlots.isEmpty()) ? 0 : map.tailDivision;
        int moment = atBase ? 0 : -1;
        ChartBeat at = base;
        do {
            const bool first = at == base;
            bool writeOperand = true;
            const auto emitRun = [&](qint64 den, qint64 commas) {
                if (den <= 0 || den > std::numeric_limits<int>::max() || commas <= 0 || commas > budget - size)
                    return false;
                const QStringView item = moment < 0 ? QStringView{} : QStringView(moments[moment].notes);
                const bool bpm = writeOperand && tempo && !item.isEmpty();
                if (bpm && !append(item)) return false;
                if ((active != den || bpm) && !append(QString("{%1}").arg(den))) return false;
                active = int(den);
                if (writeOperand && first && slot) {
                    const int split = atBase ? slot->insertionPoint : slot->range.end;
                    if (!append(source.sliced(body, split - body))) return false;
                    if (atBase && slot->noteCount && !append(u"/")) return false;
                    if (!append(item) || !append(source.sliced(split, slot->range.end - split))) return false;
                } else if (writeOperand && !bpm && !append(item)) return false;
                writeOperand = false;
                if (commas > budget - size) return false;
                size += commas;
                if (output) output->append(QString(commas, u','));
                return true;
            };

            const bool last = moment + 1 == moments.size();
            if (last && !slot) {
                if (!emitRun(uniform ? uniform : division, 1)) return -1;
                break;
            }
            const auto next = last ? base + ChartBeat(1, original) : moments[moment + 1].beat;
            if (!next.d || !(at < next)) return -1;
            if (uniform) {
                const auto cells = (next - at).scaled(uniform);
                if (cells.d != 1 || !emitRun(uniform, cells.n)) return -1;
            } else if (!writeSparseGap(at, next, emitRun)) {
                return -1;
            }
            at = next;
            ++moment;
        } while (moment < moments.size());
        if (slot && active != original && !append(QString("{%1}").arg(original))) return -1;
        return append(suffix) ? size : -1;
    };

    qsizetype size = render(nullptr);
    if (size < 0 && uniform) {
        uniform = 0;
        size = render(nullptr);
    }
    if (size < 0) return tooLarge(error);
    QString text;
    text.reserve(size);
    render(&text);
    return replace(start, end, text);
}

SimaiTextEditTransaction VisualChartEdit::pasteSelection(ChartBeat beat, int division, const ChartClip& clip,
                                                        PasteError* error) const
{
    if (error) *error = PasteError::None;
    if (!current() || !beat.d || clip.isEmpty() || clip.first().beat != ChartBeat{}) return {};
    QVector<SimaiTextEditTransaction> changes;
    QStringList chords;
    qsizetype inputSize = 0;
    for (int i = 0; i < clip.size(); ++i) {
        if (!clip[i].beat.d || (i && !(clip[i - 1].beat < clip[i].beat))) return {};
        if (clip[i].notes.size() >= maxPasteCharacters - inputSize) return tooLarge(error);
        inputSize += clip[i].notes.size() + 1;
        chords.append(clip[i].notes);
    }
    if (!validChords(chords)) return {};
    int interval = -2;
    ChartClip moments;
    qsizetype remaining = maxPasteCharacters;
    const auto flush = [&] {
        auto change = insertInterval(interval < 0 ? nullptr : &map.beatSlots.at(interval), division, moments, false, remaining, error);
        if (!change.hasEdit) return false;
        const auto untouched = changes.isEmpty() ? 0 : change.replacementStart - changes.last().replacementEnd;
        if (change.replacementText.size() + untouched > remaining) {
            tooLarge(error);
            return false;
        }
        remaining -= change.replacementText.size() + untouched;
        changes.append(change);
        moments.clear();
        return true;
    };
    for (const auto& entry : clip) {
        const auto at = beat + entry.beat;
        if (!at.d) return tooLarge(error);
        if (entry.notes.isEmpty()) return {};
        const int target = map.intervalAt(at);
        if (target < 0) return {};
        const int index = target == map.beatSlots.size() ? -1 : target;
        if (index != interval && !moments.isEmpty() && !flush()) return {};
        interval = index;
        moments.append({at, entry.notes});
    }
    if (!flush()) return {};
    return joinChanges(std::move(changes));
}

} // namespace miacode::editor
