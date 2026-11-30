#include "editor/VisualChartEdit.h"

namespace miacode::editor {
namespace {

SimaiTextEditTransaction replace(int start, int end, const QString& text)
{
    SimaiTextEditTransaction tx;
    tx.hasEdit = true;
    tx.replacementStart = start;
    tx.replacementEnd = end;
    tx.replacementText = text;
    tx.anchor = tx.position = start + text.size();
    return tx;
}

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
        if (!note.editable) continue;
        const int key = chart_transform::transformedButtonLane(note.key, op);
        text[note.range.start - start] = QChar('0' + key);
        changed |= key != note.key;
    }
    return changed ? replace(start, start + text.size(), text) : SimaiTextEditTransaction{};
}

SimaiTextEditTransaction VisualChartEdit::removeTap(int id) const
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
    if (!note || !validKey(newKey) || note->key == newKey) return {};
    return replace(note->range.start, note->range.start + 1, QString::number(newKey));
}

SimaiTextEditTransaction VisualChartEdit::toggleTapModifier(int id, QChar modifier) const
{
    const auto* note = editableNote(id);
    if (!note || (modifier != 'b' && modifier != 'x')) return {};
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
