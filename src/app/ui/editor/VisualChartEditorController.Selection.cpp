#include "app/ui/editor/VisualChartEditorController.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <algorithm>

namespace miacode::ui {
namespace {

constexpr auto selectionMime = "application/x-miacode-chart-selection";

editor::ChartClip decodeClip(const QByteArray& data)
{
    editor::ChartClip clip;
    for (const auto& row : QJsonDocument::fromJson(data).array()) {
        const auto fields = row.toArray();
        if (fields.size() != 3) return {};
        bool numOk, denOk;
        const auto num = fields[0].toString().toLongLong(&numOk);
        const auto den = fields[1].toString().toLongLong(&denOk);
        const simai::ChartBeat beat(num, den);
        const auto chord = fields[2].toString();
        if (!numOk || !denOk || !beat.d || (clip.isEmpty() ? beat.n != 0 : !(clip.last().beat < beat))
            || chord.contains('?') || chord.contains('!') || chord.isEmpty() || chord.contains(',') || chord.contains('\n')) return {};
        clip.append({beat, chord});
    }
    return clip;
}

} // namespace

bool VisualChartEditorController::canPaste() const
{
    const auto* clipboard = QGuiApplication::clipboard();
    const auto* mime = clipboard ? clipboard->mimeData() : nullptr;
    return mime && mime->hasFormat(selectionMime);
}

void VisualChartEditorController::setBoxSelectionMode(bool boxSelect)
{
    if (boxSelectionMode_ == boxSelect || playbackReadOnly()) return;
    boxSelectionMode_ = boxSelect;
    cancelPlacement();
    cancelGesture();
    emit boxSelectionModeChanged();
}

QList<int> VisualChartEditorController::noteHeadsBetween(
    double first, double last, const QList<int>& lanes, bool leftTouch, bool rightTouch) const
{
    if (!enabled_ || playbackReadOnly() || !mapReady() || !(first <= last)) return {};
    // Use the same row index as visibleRows, without materializing skins and
    // path geometry for every note between the drag origin and the viewport.
    const auto begin = std::lower_bound(latestEndSeconds_.cbegin(), latestEndSeconds_.cend(), first);
    QList<int> result;
    for (int row = int(begin - latestEndSeconds_.cbegin()); row < slotCount(); ++row) {
        const auto& slot = map_.beatSlots.at(row);
        if (slot.second > last) break;
        if (rowEndSeconds_.at(row) < first) continue;
        const int end = slot.firstNote + slot.noteCount;
        // A pair of Touch heads shares the lane side by side. Other counts
        // have a single target at the center of lane 9.
        int pads = 0;
        for (int i = slot.firstNote; i < end; ++i)
            if (!map_.notes.at(i).touchPad.isEmpty()) ++pads;
        int pad = 0;
        for (int i = slot.firstNote; i < end; ++i) {
            const auto& note = map_.notes.at(i);
            const bool touch = !note.touchPad.isEmpty();
            if (touch) ++pad;
            if (!note.editable || note.second < first || note.second > last) continue;
            const bool inside = touch && pads == 2 ? (pad == 1 ? leftTouch : rightTouch)
                                                  : lanes.contains(touch ? 9 : note.key);
            if (inside) result.append(i);
        }
    }
    return result;
}

void VisualChartEditorController::selectBox(int epoch, const QList<int>& ids)
{
    if (!enabled_ || playbackReadOnly() || !mapReady() || mapEpoch_ != epoch || map_.version != liveVersion()) return;
    QList<int> valid;
    for (int id : ids) {
        if (id < 0 || id >= map_.notes.size()) return;
        if (map_.notes[id].editable) valid.append(id);
    }
    std::sort(valid.begin(), valid.end());
    valid.erase(std::unique(valid.begin(), valid.end()), valid.end());
    cancelGesture();
    selectionPinned_ = false;
    followPlayhead();
    selected_ = -1;
    cancelPlacement();
    boxNotes_ = std::move(valid);
    emit selectionChanged();
}

QVariantMap VisualChartEditorController::selectedSource() const
{
    return inSlot(selected_) ? noteSource(mapEpoch_, selected_) : QVariantMap{};
}

QVariantMap VisualChartEditorController::noteSource(int epoch, int noteId) const
{
    if (!enabled_ || !mapReady() || epoch != mapEpoch_ || map_.version != liveVersion()
        || noteId < 0 || noteId >= map_.notes.size()) return {};
    const auto& note = map_.notes.at(noteId);
    const auto [start, end] = note.range;
    if (start < 0 || start >= end || end > map_.source.size()) return {};
    auto text = map_.source.mid(start, end - start);
    // After '*', show and copy a self-contained branch with the original
    // head. Source navigation still selects only the literal range.
    if (note.branchCount > 1 && noteId != note.groupFirst)
        text.prepend(map_.source.mid(note.slideHead.start, note.slideHead.end - note.slideHead.start));
    return {{"text", text}, {"start", start}, {"end", end}};
}

void VisualChartEditorController::selectAllNotes()
{
    if (!enabled_ || playbackReadOnly() || press_ || !mapReady() || pastePending() || pending_) return;
    QList<int> ids;
    ids.reserve(map_.notes.size());
    for (int i = 0; i < map_.notes.size(); ++i)
        if (map_.notes.at(i).editable) ids.append(i);
    selectBox(mapEpoch_, ids);
}

void VisualChartEditorController::copyBox(bool cut)
{
    if (press_ || !enabled_ || playbackReadOnly() || !mapReady() || pastePending() || pending_) return;
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    editor::ChartClip clip;
    if (boxNotes_.isEmpty()) {
        if (!inSlot(selected_) || !map_.notes.at(selected_).editable) return;
        if (cut && reportBlockedPlacement(map_.beatSlots.at(slot_).beat)) return;
        const auto text = selectedSource().value("text").toString();
        if (text.isEmpty()) return;
        clip.append({{}, text});
    } else {
        clip = edit.copySelection(boxNotes_);
    }
    // Preflight the actual paste engine on an empty score, including sparse gaps,
    // before replacing the clipboard or constructing a destructive transaction.
    const simai::ChartEditMap empty;
    if (clip.isEmpty() || !editor::VisualChartEdit{empty, empty.source, empty.version}
                              .pasteSelection({}, division_, clip).hasEdit) {
        emit pasteTooLarge();
        return;
    }
    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard) return;
    editor::SimaiTextEditTransaction tx;
    if (cut) {
        if (!boxNotes_.isEmpty()) tx = edit.removeSelection(boxNotes_);
        else if (map_.notes.at(selected_).branchCount > 1) tx = edit.removeSlide(selected_);
        else tx = edit.removeSelection({selected_});
        if (!tx.hasEdit) return;
    }
    QJsonArray rows;
    for (const auto& moment : clip)
        rows.append(QJsonArray{QString::number(moment.beat.n), QString::number(moment.beat.d), moment.notes});
    auto* mime = new QMimeData;
    const auto payload = QJsonDocument(rows).toJson(QJsonDocument::Compact);
    mime->setData(selectionMime, payload);
    if (clip.size() == 1) mime->setText(clip.first().notes);
    const auto version = map_.version;
    clipboard->setMimeData(mime);
    if (cut && version == liveVersion() && map_.version == version && clipboard->mimeData()
        && clipboard->mimeData()->data(selectionMime) == payload) submit(tx, -1);
}

void VisualChartEditorController::pasteBox()
{
    if (!enabled_ || playbackReadOnly() || press_ || !mapReady()) return;
    const auto version = map_.version;
    const auto* clipboard = QGuiApplication::clipboard();
    const auto* mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime || !mime->hasFormat(selectionMime)) return;
    auto clip = decodeClip(mime->data(selectionMime));
    const auto beat = currentBeat();
    if (clip.isEmpty() || !beat.d || version != liveVersion() || version != map_.version) return;
    cancelPlacement();
    paste_.emplace();
    paste_->version = version;
    paste_->clip = std::move(clip);
    // A valid document needs no per-head interval checks during pointer motion.
    paste_->checkReadOnly = !map_.endBeat.d || !map_.tailEditable || std::any_of(map_.beatSlots.cbegin(), map_.beatSlots.cend(),
        [](const auto& slot) { return !slot.editable; });
    rebuildPastePreview(beat);
    if (paste_ && paste_->rows.isEmpty()) cancelPaste();
}

void VisualChartEditorController::updatePastePreview(const QVariantMap& guide)
{
    if (!paste_ || playbackReadOnly() || paste_->version != map_.version) return;
    const auto beat = placementBeat(guide);
    if (beat.d && beat != paste_->beat) rebuildPastePreview(beat);
}

void VisualChartEditorController::alignPasteToPlayhead()
{
    if (!paste_ || !enabled_ || playbackReadOnly() || !mapReady()
        || paste_->version != map_.version || paste_->version != liveVersion()) return;
    // The cursor can be on a real slot between grid lines. Reuse the
    // captured clip, even if another application has changed the clipboard.
    const auto beat = currentBeat();
    if (beat.d && beat != paste_->beat) rebuildPastePreview(beat);
}

void VisualChartEditorController::confirmPaste()
{
    if (!paste_ || paste_->blockedSecond || paste_->rows.isEmpty() || !enabled_ || playbackReadOnly()
        || paste_->version != map_.version || paste_->version != liveVersion()) return;
    editor::PasteError error;
    const auto tx = editor::VisualChartEdit{map_, map_.source, paste_->version}
        .pasteSelection(paste_->beat, division_, paste_->clip, &error);
    if (!tx.hasEdit) {
        if (error == editor::PasteError::TooLarge) emit pasteTooLarge();
        return;
    }
    cancelPaste();
    submit(tx, -1);
}

void VisualChartEditorController::cancelPaste()
{
    if (!paste_) return;
    paste_.reset();
    emit pastePreviewChanged();
}

} // namespace miacode::ui
