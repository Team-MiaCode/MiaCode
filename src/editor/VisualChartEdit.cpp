#include "editor/VisualChartEdit.h"

#include "core/chart/model/ChartNoteSyntax.h"
#include "core/chart/SlideReferenceData.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace miacode::editor {
SimaiTextEditTransaction VisualChartEdit::replace(int start, int end, const QString& text)
{
    SimaiTextEditTransaction tx;
    tx.hasEdit = true;
    tx.replacementStart = start;
    tx.replacementEnd = end;
    tx.replacementText = text;
    tx.anchor = tx.position = start + text.size();
    return tx;
}

namespace {
bool validKey(int key) { return key >= 1 && key <= 8; }

} // namespace

bool VisualChartEdit::current() const
{
    return currentVersion == map.version && currentText == map.source;
}

const simai::ChartEditNote* VisualChartEdit::editableNote(int id) const
{
    if (!current() || id < 0 || id >= map.notes.size() || !map.notes.at(id).editable)
        return nullptr;
    return &map.notes.at(id);
}

SimaiTextEditTransaction VisualChartEdit::addTap(int slotId, int key, bool isBreak, bool isEx) const
{
    if (!current() || !validKey(key) || slotId < 0 || slotId >= map.beatSlots.size()) return {};
    const auto& slot = map.beatSlots.at(slotId);
    if (!slot.editable) return {};
    QString text = QString::number(key);
    if (isBreak) text += 'b';
    if (isEx) text += 'x';
    if (slot.noteCount > 0) text.prepend('/');
    return replace(slot.insertionPoint, slot.insertionPoint, text);
}

SimaiTextEditTransaction VisualChartEdit::addGridTap(simai::ChartBeat beat, int division, int key,
                                                      bool isBreak, bool isEx) const
{
    if (!validKey(key)) return {};
    QString tap = QString::number(key);
    if (isBreak) tap += 'b';
    if (isEx) tap += 'x';
    return insertMoment(beat, division, tap, {});
}

SimaiTextEditTransaction VisualChartEdit::addSlide(simai::ChartBeat beat, int division, int start,
    const QString& shape, int end, int den, int num, bool headBreak, bool headEx, bool noStar, bool slideBreak) const
{
    if (den <= 0 || num <= 0 || !slide_reference::isStandardShape(start, shape, end)) return {};
    QString token = QString::number(start);
    if (headBreak) token += 'b';
    if (headEx) token += 'x';
    if (noStar) token += '?';
    token += shape + QString::number(end);
    if (slideBreak) token += 'b';
    return insertMoment(beat, division, token + QString("[%1:%2]").arg(den).arg(num), {});
}

SimaiTextEditTransaction VisualChartEdit::updateSlideShape(int id, const QString& shape, int segment) const
{
    const auto* n = editableNote(id);
    if (!n || segment < 0 || segment >= n->segments.size() || (shape == "w" && n->segments.size() > 1)) return {};
    const auto& s = n->segments.at(segment);
    if (shape == s.shape || !slide_reference::isStandardShape(s.startKey, shape, s.endKey)) return {};
    return replace(s.shapeRange.start, s.shapeRange.end, shape);
}

SimaiTextEditTransaction VisualChartEdit::appendSlideBranch(int id, const QString& shape, int end, int den, int num) const
{
    const auto* n = editableNote(id);
    if (!n || n->slideShape.isEmpty() || den <= 0 || num <= 0 || !slide_reference::isStandardShape(n->key, shape, end)) return {};
    return replace(n->token.end, n->token.end, QString("*%1%2[%3:%4]").arg(shape).arg(end).arg(den).arg(num));
}

SimaiTextEditTransaction VisualChartEdit::appendSlideSegment(int id, const QString& shape, int end) const
{
    const auto* n = editableNote(id);
    if (!n || n->slideShape.isEmpty() || n->kind == "wifi" || shape == "w"
        || !slide_reference::isStandardShape(n->endKey, shape, end)) return {};
    const int at = n->segments.last().shapeRange.end + 1;
    return replace(at, at, shape + QString::number(end));
}

SimaiTextEditTransaction VisualChartEdit::removeLastSegment(int id) const
{
    const auto* n = editableNote(id);
    if (!n || n->segments.size() < 2) return {};
    const auto r = n->segments.last().shapeRange;
    return replace(r.start, r.end + 1, {});
}

SimaiTextEditTransaction VisualChartEdit::updateSlideEndpoints(int id, int start, int end) const
{
    return updateSegmentEndpoints(id, -1, start, end);
}

SimaiTextEditTransaction VisualChartEdit::updateSegmentEndpoints(int id, int segment, int start, int end) const
{
    const auto* n = editableNote(id);
    if (!n || n->segments.isEmpty() || segment < -1 || segment >= n->segments.size()
        || !validKey(start) || !validKey(end)) return {};
    // Segment starts share the preceding segment's end digit. All branches share the head digit.
    const int from = segment > 0 ? n->segments[segment - 1].shapeRange.end : n->token.start;
    const int to = segment < 0 ? n->segments.last().shapeRange.end : n->segments[segment].shapeRange.end;
    if (start == currentText[from].digitValue() && end == currentText[to].digitValue()) return {};
    const auto newKey = [&](int pos) { return pos == from ? start : pos == to ? end : currentText[pos].digitValue(); };
    for (int i = n->groupFirst; i < n->groupFirst + n->branchCount; ++i) {
        int previous = n->token.start;
        for (const auto& part : map.notes[i].segments) {
            const int target = part.shapeRange.end;
            if ((previous == from || previous == to || target == from || target == to)
                && !slide_reference::isStandardShape(newKey(previous), part.shape, newKey(target))) return {};
            previous = target;
        }
    }
    QString text = currentText.mid(from, to - from + 1);
    text.front() = QChar('0' + start);
    text.back() = QChar('0' + end);
    return replace(from, to + 1, text);
}

SimaiTextEditTransaction VisualChartEdit::resizeSlideDuration(int id, int den, int num) const
{
    const auto* n = editableNote(id);
    if (!n || n->slideShape.isEmpty() || den <= 0 || num <= 0) return {};
    return resizeDuration(id, n->kind, QString("[%1:%2]").arg(den).arg(num));
}

SimaiTextEditTransaction VisualChartEdit::toggleSlideModifiers(int id, const QString& modifier) const
{
    const auto* n = editableNote(id);
    if (!n || n->slideShape.isEmpty()) return {};
    if (modifier == "trackBreak") {
        const int pos = n->segments.last().shapeRange.end + 1;
        return replace(pos, pos + int(n->trackBreak), n->trackBreak ? QString() : QStringLiteral("b"));
    }
    if (modifier.size() != 1 || !QStringView(u"bx?!").contains(modifier.front())) return {};
    const auto flags = QStringView(currentText).sliced(n->address.end, n->slideHead.end - n->address.end);
    const int i = int(flags.indexOf(modifier));
    if (i >= 0) return replace(n->address.end + i, n->address.end + i + 1, {});
    if ((modifier == "?" || modifier == "!") && !n->headless.isNull()) {
        const int pos = n->address.end + int(flags.indexOf(n->headless));
        return replace(pos, pos + 1, modifier);
    }
    return replace(n->slideHead.end, n->slideHead.end, modifier);
}

SimaiTextEditTransaction VisualChartEdit::removeSlide(int id) const
{
    const auto* n = editableNote(id);
    if (!n || n->slideShape.isEmpty()) return {};
    if (n->branchCount == 1) return removeNote(id);
    if (id == n->groupFirst) return replace(n->slideHead.end, n->range.end + 1, {});
    return replace(n->range.start - 1, n->range.end, {});
}

SimaiTextEditTransaction VisualChartEdit::addHold(simai::ChartBeat beat, int division, int key,
    const QString& duration, bool isBreak, bool isEx) const
{
    if (!validKey(key) || !simai::isEditDuration(duration)) return {};
    QString token = QString::number(key);
    if (isBreak) token += 'b';
    if (isEx) token += 'x';
    return insertMoment(beat, division, token + 'h' + duration, {});
}

SimaiTextEditTransaction VisualChartEdit::addTouch(simai::ChartBeat beat, int division,
    const QString& sensor, bool firework) const
{
    if (!simai::isTouchSensor(sensor)) return {};
    return insertMoment(beat, division, firework ? sensor + 'f' : sensor, {});
}

SimaiTextEditTransaction VisualChartEdit::addTouchHold(simai::ChartBeat beat, int division,
    const QString& sensor, const QString& duration, bool firework) const
{
    if (!simai::isTouchSensor(sensor) || !simai::isEditDuration(duration)) return {};
    return insertMoment(beat, division, sensor + (firework ? "hf" : "h") + duration, {});
}

SimaiTextEditTransaction VisualChartEdit::resizeDuration(int id, QStringView kind, const QString& duration) const
{
    const auto* n = editableNote(id);
    if (!n || n->kind != kind || !simai::isEditDuration(duration)) return {};
    const auto r = n->duration;
    if (QStringView(currentText).sliced(r.start, r.end - r.start) == duration) return {};
    return replace(r.start, r.end, duration);
}

SimaiTextEditTransaction VisualChartEdit::resizeHold(int id, const QString& duration) const
{
    return resizeDuration(id, u"hold", duration);
}

SimaiTextEditTransaction VisualChartEdit::resizeTouchHold(int id, const QString& duration) const
{
    return resizeDuration(id, u"touch_hold", duration);
}

SimaiTextEditTransaction VisualChartEdit::moveHoldKey(int id, int key) const
{
    const auto* n = editableNote(id);
    if (!n || n->kind != "hold" || !validKey(key) || n->key == key) return {};
    return replace(n->address.start, n->address.end, QString::number(key));
}

SimaiTextEditTransaction VisualChartEdit::moveTouchSensor(int id, const QString& sensor) const
{
    const auto* n = editableNote(id);
    if (!n || !n->kind.startsWith("touch") || !simai::isTouchSensor(sensor)) return {};
    const auto r = n->address;
    if (QStringView(currentText).sliced(r.start, r.end - r.start) == sensor) return {};
    return replace(r.start, r.end, sensor);
}

SimaiTextEditTransaction VisualChartEdit::toggleHoldModifier(int id, QChar modifier) const
{
    const auto* n = editableNote(id);
    if (!n || n->kind != "hold" || (modifier != 'b' && modifier != 'x')) return {};
    const int start = n->address.end;
    const auto flags = QStringView(currentText).sliced(start, n->duration.start - start);
    const int index = flags.indexOf(modifier);
    return index < 0 ? replace(start, start, modifier) : replace(start + index, start + index + 1, {});
}

SimaiTextEditTransaction VisualChartEdit::toggleTouchFireworks(int id) const
{
    const auto* n = editableNote(id);
    if (!n || !n->kind.startsWith("touch")) return {};
    const int start = n->address.end, end = n->duration.start;
    const int index = QStringView(currentText).sliced(start, end - start).indexOf(u'f');
    return index < 0 ? replace(end, end, "f") : replace(start + index, start + index + 1, {});
}

SimaiTextEditTransaction VisualChartEdit::removeHold(int id) const
{
    const auto* n = editableNote(id);
    return n && n->kind == "hold" ? removeNote(id) : SimaiTextEditTransaction{};
}

SimaiTextEditTransaction VisualChartEdit::removeTouch(int id) const
{
    const auto* n = editableNote(id);
    return n && n->kind.startsWith("touch") ? removeNote(id) : SimaiTextEditTransaction{};
}

SimaiTextEditTransaction VisualChartEdit::setTempo(simai::ChartBeat beat, int division, double bpm) const
{
    if (!current() || !beat.d || division <= 0 || !std::isfinite(bpm) || bpm <= 0) return {};
    const QString value = QString::number(bpm, 'g', 15);
    for (auto it = map.tempos.crbegin(); it != map.tempos.crend(); ++it) {
        if (it->beat == beat)
            return it->bpm == bpm ? SimaiTextEditTransaction{} : replace(it->range.start + 1, it->range.end - 1, value);
    }
    const QString directive = '(' + value + ')';
    if (beat == simai::ChartBeat{}) {
        if (map.beatSlots.isEmpty())
            return replace(0, 0, directive + (map.hasExplicitDivision ? QString() : QString("{%1}").arg(division)));
        const auto& first = map.beatSlots.first();
        if (first.divisionRange.end) return replace(first.divisionRange.start, first.divisionRange.start, directive);
        const int at = first.noteCount ? map.notes.at(first.firstNote).token.start : first.range.end;
        return replace(at, at, directive + QString("{%1}").arg(first.subdivision));
    }
    return insertMoment(beat, division, {}, directive);
}

SimaiTextEditTransaction VisualChartEdit::removeTempo(simai::ChartBeat beat) const
{
    if (!current() || !beat.n || !beat.d) return {};
    for (auto it = map.tempos.crbegin(); it != map.tempos.crend(); ++it)
        if (it->beat == beat) return replace(it->range.start, it->range.end, {});
    return {};
}

SimaiTextEditTransaction VisualChartEdit::insertMoment(simai::ChartBeat beat, int division,
                                                       const QString& tap, const QString& tempo) const
{
    if (!current() || !beat.d || !map.endBeat.d || division <= 0) return {};
    const auto& slotsInSource = map.beatSlots;
    const auto next = std::lower_bound(slotsInSource.begin(), slotsInSource.end(), beat,
        [](const auto& slot, auto target) { return slot.beat < target; });
    const bool append = !(beat < map.endBeat);
    const simai::BeatSlot* slot = nullptr;
    if (!append) {
        if (next != slotsInSource.end() && next->beat == beat) slot = &*next;
        else if (next != slotsInSource.begin()) slot = &*(next - 1);
        else return {};
    }
    return insertInterval(slot, division, {{beat, tempo.isEmpty() ? tap : tempo}}, !tempo.isEmpty());
}

SimaiTextEditTransaction VisualChartEdit::transformSlot(int slotId, chart_transform::ChartTransformOp op) const
{
    if (!current() || slotId < 0 || slotId >= map.beatSlots.size()) return {};
    const auto& slot = map.beatSlots.at(slotId);
    if (!slot.editable || !slot.noteCount) return {};
    const int start = map.notes.at(slot.firstNote).range.start;
    const int last = slot.firstNote + slot.noteCount - 1;
    QString text = currentText.mid(start, map.notes.at(last).range.end - start);
    bool changed = false;
    for (int i = slot.firstNote; i <= last; ++i) {
        const auto& note = map.notes.at(i);
        if (!note.editable || note.kind != "tap") continue;
        const int key = chart_transform::transformedButtonLane(note.key, op);
        text[note.range.start - start] = QChar('0' + key);
        changed |= key != note.key;
    }
    return changed ? replace(start, start + text.size(), text) : SimaiTextEditTransaction{};
}

SimaiTextEditTransaction VisualChartEdit::removeTap(int id) const
{
    const auto* n = editableNote(id);
    return n && n->kind == "tap" ? removeNote(id) : SimaiTextEditTransaction{};
}

SimaiTextEditTransaction VisualChartEdit::removeNote(int id) const
{
    const auto* note = editableNote(id);
    if (!note) return {};
    const auto range = note->range;
    if (range.start != note->token.start || range.end != note->token.end)
        return replace(range.start, range.end, {}); // other shorthand digits remain

    const auto& slot = map.beatSlots.at(note->slotId);
    const auto left = note->separatorBefore;
    simai::ChartSourceRange right;
    if (id + 1 < slot.firstNote + slot.noteCount) right = map.notes.at(id + 1).separatorBefore;

    // Prefer removing a slash to merging distinct backtick groups. Preserve
    // every intervening space/comment in the single native undo transaction.
    if (right.end > right.start && (left.end == left.start || currentText.at(right.start) == '/'))
        return replace(range.start, right.end, currentText.mid(range.end, right.start - range.end));
    if (left.end > left.start)
        return replace(left.start, range.end, currentText.mid(left.end, range.start - left.end));
    return replace(range.start, range.end, {});
}

SimaiTextEditTransaction VisualChartEdit::moveTapKey(int id, int newKey) const
{
    const auto* note = editableNote(id);
    if (!note || note->kind != "tap" || !validKey(newKey) || note->key == newKey) return {};
    return replace(note->range.start, note->range.start + 1, QString::number(newKey));
}

SimaiTextEditTransaction VisualChartEdit::toggleTapModifier(int id, QChar modifier) const
{
    const auto* note = editableNote(id);
    if (!note || note->kind != "tap" || (modifier != 'b' && modifier != 'x')) return {};
    const auto range = note->range;
    const QString spelling = currentText.mid(range.start, range.end - range.start);
    const int index = spelling.indexOf(modifier);
    if (index >= 0) return replace(range.start + index, range.start + index + 1, {});
    // Isolate only the modified digit; neighbouring shorthand stays verbatim.
    QString text = spelling + modifier;
    if (range.start > note->token.start) text.prepend('/');
    if (range.end < note->token.end) text.append('/');
    return replace(range.start, range.end, text);
}

} // namespace miacode::editor
