#include "app/ui/editor/VisualChartEditorController.h"

#include "app/services/AnalysisService.h"
#include "common/PixelGeometry.h"
#include "core/scene/PreviewSceneConstants.h"
#include "core/scene/PreviewSceneGeometry.h"
#include "core/scene/PreviewSceneMath.h"

#include <QLineF>
#include <algorithm>
#include <cmath>

namespace miacode::ui {
namespace scene = miacode::preview::scene;

VisualChartEditorController::VisualChartEditorController(ChartWorkspace& workspace, AnalysisService& analysis,
                                                         QObject* parent)
    : QObject(parent), workspace_(workspace), analysis_(analysis)
{
    connect(&workspace_, &ChartWorkspace::changed, this, &VisualChartEditorController::refreshSnapshot);
    connect(&analysis_, &AnalysisService::parseReady, this, &VisualChartEditorController::refreshSnapshot);
}

simai::ChartEditVersion VisualChartEditorController::liveVersion() const
{
    const auto identity = workspace_.snapshot();
    return {identity.revision, identity.documentOpenGeneration, identity.activeDifficultyId};
}

void VisualChartEditorController::setEnabled(bool value)
{
    if (enabled_ == value) return;
    enabled_ = value;
    gridParked_ = false;
    refreshSnapshot();
    emit enabledChanged();
}

void VisualChartEditorController::refreshSnapshot()
{
    if (!enabled_ && !restore_ && map_.version.difficultyId == 0) return;
    const auto& parsed = analysis_.parsedSnapshot();
    const auto version = liveVersion();
    const bool available = enabled_ && parsed.available && parsed.editMap.version == version;
    if (available && map_.version == version) return;
    if (!available && map_.version.difficultyId == 0 && !restore_) return;
    press_.reset();
    selected_ = -1;
    dragKey_ = 0;
    map_ = available ? parsed.editMap : simai::ChartEditMap{};
    slot_ = nearestSlot();
    if (restore_ && available && restore_->version == version && slot_ == restore_->slot && inSlot(restore_->note))
        selected_ = restore_->note;
    if (!enabled_ || available || (restore_ && restore_->version != version)) restore_.reset();
    emit mapChanged();
    emit slotChanged();
    emit selectionChanged();
}

int VisualChartEditorController::nearestSlot() const
{
    const auto& beats = map_.beatSlots;
    if (beats.isEmpty()) return -1;
    const auto next = std::lower_bound(beats.cbegin(), beats.cend(), playhead_,
        [](const simai::BeatSlot& beat, double second) { return beat.second < second; });
    auto closest = next;
    if (next != beats.cbegin() && (next == beats.cend() || playhead_ - (next - 1)->second <= next->second - playhead_))
        closest = next - 1;
    if (gridParked_ && std::abs(closest->second - playhead_) > 1e-7) return -1;
    return int(closest - beats.cbegin());
}

void VisualChartEditorController::setPlayhead(double second)
{
    if (!std::isfinite(second)) return;
    if (std::abs(second - playhead_) > 1e-7) gridParked_ = false;
    const bool changed = second != playhead_;
    playhead_ = second;
    if (enabled_ && changed) emit playheadChanged();
    if (enabled_ && !press_) followPlayhead();
}

void VisualChartEditorController::followPlayhead()
{
    const int slot = nearestSlot();
    if (slot_ == slot) return;
    slot_ = slot;
    selected_ = -1;
    emit slotChanged();
    emit selectionChanged();
}

bool VisualChartEditorController::inSlot(int id) const
{
    return slot_ >= 0 && id >= 0 && id < map_.notes.size() && map_.notes[id].slotId == slot_;
}

QVariantList VisualChartEditorController::notes() const
{
    return notesForSlot(slot_);
}

QVariantList VisualChartEditorController::rows(int first, int count) const
{
    QVariantList result;
    const int end = int(std::clamp<qint64>(qint64(first) + count, 0, slotCount()));
    for (int id = qMax(0, first); id < end; ++id) {
        result.append(QVariantMap{{"slotId", id}, {"second", map_.beatSlots.at(id).second},
                                  {"notes", notesForSlot(id)}});
    }
    return result;
}

QPoint VisualChartEditorController::rowRange(double start, double end) const
{
    const auto& beats = map_.beatSlots;
    const auto first = std::lower_bound(beats.cbegin(), beats.cend(), start,
        [](const auto& slot, double second) { return slot.second < second; });
    const auto last = std::upper_bound(first, beats.cend(), end,
        [](double second, const auto& slot) { return second < slot.second; });
    return {int(first - beats.cbegin()), int(last - first)};
}

void VisualChartEditorController::seekGrid(double second)
{
    if (!enabled_ || !map_.version.difficultyId || !std::isfinite(second) || map_.version != liveVersion()) return;
    cancelGesture();
    gridParked_ = true;
    const bool changed = playhead_ != second;
    playhead_ = second;
    followPlayhead();
    if (changed) emit playheadChanged();
    emit seekRequested(second);
}

void VisualChartEditorController::seekSlot(int id)
{
    if (!enabled_ || id < 0 || id >= slotCount() || map_.version != liveVersion()) return;
    seekGrid(map_.beatSlots.at(id).second);
}

void VisualChartEditorController::pressSlot(int slot, int noteId, int key)
{
    const auto version = map_.version;
    if (slot < 0 || slot >= slotCount()) return;
    if (slot != slot_ || playhead_ != map_.beatSlots.at(slot).second) seekSlot(slot);
    if (slot == slot_ && version == map_.version) press(noteId, key);
}

QVariantList VisualChartEditorController::notesForSlot(int id) const
{
    QVariantList result;
    if (id < 0) return result;
    const auto& slot = map_.beatSlots.at(id);
    for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount; ++i) {
        const auto& note = map_.notes.at(i);
        const bool slide = note.kind == "slide" || note.kind == "wifi";
        const bool star = note.starTap || slide;
        QString icon = star ? QStringLiteral("star") : note.kind;
        const bool isBreak = slide ? note.headBreak : note.isBreak;
        if (slide ? note.headMine : note.isMine) icon += "_mine";
        else if (!icon.isEmpty()) {
            if (isBreak) icon += "_break";
            else if (slot.noteCount > 1) icon += "_each";
            if (note.isEx && (star || note.kind == "hold" || note.kind == "tap")) icon += "_ex";
            if (note.doubleStarTap) icon += "_double";
        }
        if (icon == "star") icon = "slide";
        result.append(QVariantMap{{"icon", icon}, {"noteId", i}, {"key", note.key}, {"kind", note.kind},
            {"touchPad", note.touchPad}, {"editable", note.editable}, {"isBreak", note.isBreak}, {"isEx", note.isEx}});
    }
    return result;
}

void VisualChartEditorController::press(int id, int key)
{
    cancelGesture();
    if (!enabled_ || slot_ < 0 || map_.version != liveVersion()) return;
    const auto& slot = map_.beatSlots.at(slot_);
    if (!inSlot(id)) {
        if (id != -1) return;
        if (key < 1 || key > 8) {
            selected_ = -1;
            emit selectionChanged();
            return;
        }
        // A press just outside a note badge still hits the occupied lane.
        for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount; ++i) {
            if (map_.notes.at(i).key == key) { id = i; break; }
        }
    }
    selected_ = id;
    if (id >= 0 || slot.editable) press_ = Press{map_.version, slot_, id, key};
    emit selectionChanged();
}

void VisualChartEditorController::move(int key)
{
    if (!press_ || !inSlot(press_->note)) return;
    const auto& note = map_.notes.at(press_->note);
    const int target = note.editable && key >= 1 && key <= 8 && key != note.key ? key : 0;
    if (dragKey_ == target) return;
    dragKey_ = target;
    emit selectionChanged();
}

void VisualChartEditorController::release(int key)
{
    if (!press_) return;
    const auto gesture = *press_;
    press_.reset();
    dragKey_ = 0;
    if (enabled_ && gesture.slot == slot_ && gesture.version == map_.version && gesture.version == liveVersion()) {
        const auto* difficulty = workspace_.document().difficulty(gesture.version.difficultyId);
        if (difficulty) {
            const editor::VisualChartEdit edit{map_, difficulty->chart, gesture.version};
            if (gesture.note >= 0) {
                submit(edit.moveTapKey(gesture.note, key), gesture.note);
            } else if (key == gesture.key) {
                const auto& slot = map_.beatSlots.at(slot_);
                submit(edit.addTap(slot_, key, defaultBreak_, defaultEx_), slot.firstNote + slot.noteCount);
            }
        }
    }
    followPlayhead();
    emit selectionChanged();
}

void VisualChartEditorController::releaseDelete()
{
    if (!press_) return;
    const auto gesture = *press_;
    press_.reset();
    dragKey_ = 0;
    if (enabled_ && inSlot(gesture.note) && gesture.slot == slot_ &&
        gesture.version == map_.version && gesture.version == liveVersion())
        removeSelected();
    followPlayhead();
    emit selectionChanged();
}

void VisualChartEditorController::cancelGesture()
{
    if (!press_) return;
    press_.reset();
    dragKey_ = 0;
    followPlayhead();
    emit selectionChanged();
}

void VisualChartEditorController::removeSelected()
{
    if (press_ || !inSlot(selected_)) return;
    const auto* difficulty = workspace_.document().difficulty(map_.version.difficultyId);
    if (difficulty) submit(editor::VisualChartEdit{map_, difficulty->chart, liveVersion()}.removeTap(selected_), -1);
}

void VisualChartEditorController::toggleModifier(const QString& modifier)
{
    if (!enabled_ || press_ || slot_ < 0 || map_.version != liveVersion()
        || (modifier != "b" && modifier != "x")) return;
    if (!inSlot(selected_)) {
        bool& value = modifier == "b" ? defaultBreak_ : defaultEx_;
        value = !value;
        emit defaultsChanged();
        return;
    }
    const auto* difficulty = workspace_.document().difficulty(map_.version.difficultyId);
    if (difficulty) submit(editor::VisualChartEdit{map_, difficulty->chart, liveVersion()}
        .toggleTapModifier(selected_, modifier.front()), selected_);
}

void VisualChartEditorController::transformSlot(const QString& action)
{
    using Op = chart_transform::ChartTransformOp;
    static const QHash<QString, Op> actions{{"mirror_lr", Op::MirrorLeftRight}, {"mirror_ud", Op::MirrorUpDown},
                                           {"rotate_cw_45", Op::Rotate45Clockwise}, {"rotate_ccw_45", Op::Rotate45CounterClockwise}};
    const auto op = actions.constFind(action);
    if (!enabled_ || press_ || slot_ < 0 || op == actions.cend()) return;
    const auto* difficulty = workspace_.document().difficulty(map_.version.difficultyId);
    if (difficulty) submit(editor::VisualChartEdit{map_, difficulty->chart, liveVersion()}
        .transformSlot(slot_, op.value()), selected_);
}

void VisualChartEditorController::submit(const editor::SimaiTextEditTransaction& transaction, int nextSelection)
{
    if (!transaction.hasEdit) return;
    // The bridge commits synchronously. The workspace change clears the old
    // gesture immediately, then parseReady may restore this one selected item.
    const auto version = map_.version;
    auto next = version;
    ++next.revision;
    if (nextSelection >= 0) restore_ = Selection{next, slot_, nextSelection};
    emit transactionRequested(version, transaction);
    if (liveVersion() != next) restore_.reset();
}

void VisualChartEditorController::requestHistory(bool redo)
{
    if (enabled_) { cancelGesture(); emit historyRequested(redo); }
}

QRectF VisualChartEditorController::playfield(QSizeF size, double scale) const
{
    return scene::playfieldRectForStage(scene::stageRectForSize(pixel_geometry::coveringSize(size)), scale);
}

QPointF VisualChartEditorController::targetCenter(QRectF field, int key, const QString& pad) const
{
    const QPointF center(scene::kLogicalCanvasCenter, scene::kLogicalCanvasCenter);
    const auto logical = pad.isEmpty() ? center + scene::laneUnitVector(key) * scene::kLogicalDistanceEdge
                                       : scene::touchPadLogicalPoint(pad);
    return scene::mapLogicalPointToRect(logical, field);
}

int VisualChartEditorController::ringKey(QRectF field, QPointF point) const
{
    const QLineF radial(field.center(), point);
    const qreal radius = scene::mapLogicalLengthToRect(scene::kLogicalDistanceEdge, field);
    if (!field.contains(point) || std::abs(radial.length() - radius) > field.width() * 0.055) return 0;
    int best = 1;
    qreal bestDistance = QLineF(point, targetCenter(field, best, {})).length();
    for (int key = 2; key <= 8; ++key) {
        const qreal distance = QLineF(point, targetCenter(field, key, {})).length();
        if (distance < bestDistance) { best = key; bestDistance = distance; }
    }
    return best;
}

} // namespace miacode::ui
