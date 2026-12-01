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

void VisualChartEditorController::copyBox(bool cut)
{
    if (press_ || !enabled_ || playbackReadOnly() || boxNotes_.isEmpty()) return;
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    const auto clip = edit.copySelection(boxNotes_);
    auto* clipboard = QGuiApplication::clipboard();
    if (clip.isEmpty() || !clipboard) return;
    QJsonArray rows;
    for (const auto& moment : clip)
        rows.append(QJsonArray{QString::number(moment.beat.n), QString::number(moment.beat.d), moment.notes});
    auto* mime = new QMimeData;
    mime->setData(selectionMime, QJsonDocument(rows).toJson(QJsonDocument::Compact));
    const auto tx = cut ? edit.removeSelection(boxNotes_) : editor::SimaiTextEditTransaction{};
    const auto version = map_.version;
    clipboard->setMimeData(mime);
    if (cut && version == liveVersion() && map_.version == version) submit(tx, -1);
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
    rebuildPastePreview(beat);
    if (pasteRows_.isEmpty()) cancelPaste();
}

void VisualChartEditorController::updatePastePreview(const QVariantMap& guide)
{
    if (!paste_ || playbackReadOnly() || paste_->version != map_.version) return;
    const auto beat = placementBeat(guide);
    if (beat.d && beat != paste_->beat) rebuildPastePreview(beat);
}

void VisualChartEditorController::confirmPaste()
{
    if (!paste_ || pasteRows_.isEmpty() || !enabled_ || playbackReadOnly()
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
    pasteRows_.clear();
    emit pastePreviewChanged();
}

} // namespace miacode::ui
