#include "app/ui/editor/VisualChartEditorController.h"

#include "app/services/AnalysisService.h"
#include "common/PixelGeometry.h"
#include "core/scene/PreviewSceneConstants.h"
#include "core/scene/PreviewSceneGeometry.h"
#include "core/scene/PreviewSceneMath.h"

#include <QLineF>
#include <algorithm>
#include <cmath>
#include <limits>

namespace miacode::ui {
namespace scene = miacode::preview::scene;

VisualChartEditorController::VisualChartEditorController(ChartWorkspace& workspace, AnalysisService& analysis,
                                                         QObject* parent)
    : QObject(parent), workspace_(workspace), analysis_(analysis)
{
    connect(&workspace_, &ChartWorkspace::changed, this, &VisualChartEditorController::refreshSnapshot);
    connect(&workspace_, &ChartWorkspace::playbackReadOnlyChanged, this, [this] {
        if (playbackReadOnly()) {
            restore_.reset();
            cancelGesture();
        }
        emit playbackReadOnlyChanged();
    });
    connect(&analysis_, &AnalysisService::parseReady, this, &VisualChartEditorController::refreshSnapshot);
}

bool VisualChartEditorController::playbackReadOnly() const
{
    return workspace_.playbackReadOnly();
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
    ++mapEpoch_;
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
    const double distance = std::abs(closest->second - playhead_);
    if (distance > 1e-7) {
        if (gridParked_) return -1;
        // A transport seek can land on an unwritten subdivision just like a wheel step.
        const auto guide = nearestGrid(playhead_, division_);
        if (guide.section >= 0 && std::abs(timeOf(guide, division_) - playhead_) + 1e-7 < distance) return -1;
    }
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

void VisualChartEditorController::setDivision(int value)
{
    if (value < 1 || value > 32 || value == division_) return;
    cancelGesture();
    division_ = value;
    followPlayhead();
    emit divisionChanged();
}

VisualChartEditorController::GridIndex VisualChartEditorController::adjacent(double second, int div, bool forward) const
{
    if (!mapReady() || div <= 0 || div > 32 || !std::isfinite(second)) return {};
    const double probe = second + (forward ? 1e-7 : -1e-7);
    const auto& sections = map_.sections;
    const auto next = std::upper_bound(sections.begin(), sections.end(), probe,
        [](double t, const auto& section) { return t < section.second; });
    if (next == sections.begin()) return forward ? GridIndex{0, 0} : GridIndex{};
    const auto& section = *(next - 1);
    const double spacing = section.gridStep(div).wholeNotes() * 240.0 / section.bpm;
    if (!(spacing > 1e-7)) return {};
    const double cells = (probe - section.second) / spacing;
    if (cells >= double(std::numeric_limits<qint64>::max())) return {};
    GridIndex result{int(next - sections.begin() - 1), qint64(std::floor(cells)) + int(forward)};
    if (forward && next != sections.end() && timeOf(result, div) >= next->second - 1e-7)
        return {result.section + 1, 0};
    return result;
}

double VisualChartEditorController::timeOf(GridIndex index, int div) const
{
    const auto& section = map_.sections.at(index.section);
    return section.second + section.gridStep(div).wholeNotes() * double(index.tick) * 240.0 / section.bpm;
}

simai::ChartBeat VisualChartEditorController::beatOf(GridIndex index, int div) const
{
    if (index.section < 0) return {0, 0};
    const auto& section = map_.sections.at(index.section);
    return section.beat + section.gridStep(div).scaled(index.tick);
}

VisualChartEditorController::GridIndex VisualChartEditorController::nearestGrid(double second, int div) const
{
    const auto before = adjacent(second + 2e-7, div, false);
    const auto after = adjacent(second - 2e-7, div, true);
    if (before.section < 0) return after;
    if (after.section < 0) return before;
    return second - timeOf(before, div) <= timeOf(after, div) - second ? before : after;
}

simai::ChartBeat VisualChartEditorController::currentBeat() const
{
    if (slot_ >= 0 && std::abs(slotSecond() - playhead_) < 1e-7) return map_.beatSlots.at(slot_).beat;
    return beatOf(nearestGrid(playhead_, division_), division_);
}

QVariantMap VisualChartEditorController::positionAt(double second) const
{
    const auto& sections = map_.sections;
    const auto next = std::upper_bound(sections.cbegin(), sections.cend(), second + 1e-7,
        [](double t, const auto& section) { return t < section.second; });
    if (next == sections.cbegin()) return {};
    const auto& section = *(next - 1);
    const double beatSeconds = 240.0 / section.bpm / section.meterDenominator;
    const double barSeconds = beatSeconds * section.meterNumerator;
    const double elapsed = second - section.second;
    const double bars = std::floor((elapsed + 1e-7) / barSeconds);
    const double inBar = std::max(0.0, elapsed - bars * barSeconds);
    return {{"measure", section.firstMeasure + bars}, {"beat", 1.0 + inBar / beatSeconds},
            {"bpm", section.bpm}, {"downbeat", inBar < 1e-7}};
}

QVariantMap VisualChartEditorController::guideData(GridIndex index, int div) const
{
    if (index.section < 0) return {};
    const auto& section = map_.sections.at(index.section);
    const qint64 inBar = index.tick % div;
    const qint64 quarters = 4 * inBar * section.meterNumerator;
    const qint64 denominator = qint64(div) * section.meterDenominator;
    QString level;
    QString label;
    if (!inBar) {
        level = QStringLiteral("bar");
        label = QString::number(section.firstMeasure + index.tick / div);
    } else if (quarters % denominator == 0) {
        level = QStringLiteral("quarter");
        label = QStringLiteral(".") + QString::number(1 + quarters / denominator);
    } else if (2 * quarters % denominator == 0) {
        level = QStringLiteral("eighth");
    } else {
        level = div % 3 == 0 ? QStringLiteral("triplet") : QStringLiteral("fine");
    }
    return {{"second", timeOf(index, div)}, {"section", index.section}, {"tick", index.tick},
            {"division", div}, {"epoch", mapEpoch_}, {"level", level}, {"label", label}};
}

QVariantMap VisualChartEditorController::guideAt(double second, int div) const
{
    return guideData(nearestGrid(second, div), div);
}

QVariantList VisualChartEditorController::gridLines(double start, double end, int div) const
{
    QVariantList result;
    double previous = start - 2e-7;
    for (;;) {
        const auto index = adjacent(previous, div, true);
        if (index.section < 0) break;
        const double time = timeOf(index, div);
        if (!(time > previous && time < end)) break;
        result.append(guideData(index, div));
        // More lines than screen pixels are indistinguishable at this zoom.
        previous = time + (end - start) / 4096.0;
    }
    return result;
}

double VisualChartEditorController::stepSecond(double second, int div, int steps) const
{
    while (steps) {
        const bool forward = steps > 0;
        const auto index = adjacent(second, div, forward);
        if (index.section < 0) break;
        second = timeOf(index, div);
        steps += forward ? -1 : 1;
    }
    return second;
}

void VisualChartEditorController::beginGridPress(simai::ChartBeat beat, double second, int key)
{
    if (playbackReadOnly() || !beat.d || key < 1 || key > 8 || !enabled_ || map_.version != liveVersion()) return;
    const auto version = map_.version;
    seekGrid(second);
    if (playbackReadOnly() || version != map_.version || version != liveVersion()) return;
    if (slot_ >= 0) { press(-1, key); return; }
    press_ = Press{version, -1, -1, key, beat, division_};
    selected_ = -1;
    emit selectionChanged();
}

void VisualChartEditorController::pressGuide(const QVariantMap& guide, int key)
{
    const GridIndex index{guide.value("section", -1).toInt(), guide.value("tick", -1).toLongLong()};
    if (guide.value("epoch", -1).toInt() != mapEpoch_ || guide.value("division").toInt() != division_
        || index.section < 0 || index.section >= map_.sections.size() || index.tick < 0) return;
    beginGridPress(beatOf(index, division_), timeOf(index, division_), key);
}

QVariantList VisualChartEditorController::tempos() const
{
    QVariantList result;
    if (mapReady() && (map_.tempos.isEmpty() || map_.tempos.first().beat.n))
        result.append(QVariantMap{{"second", firstSeconds()}, {"bpm", initialBpm()}, {"initial", true},
                                  {"index", -1}, {"epoch", mapEpoch_}});
    for (int i = 0; i < map_.tempos.size(); ++i) {
        const auto& tempo = map_.tempos.at(i);
        // Multiple directives at one instant have only one effective BPM.
        if (i + 1 < map_.tempos.size() && map_.tempos.at(i + 1).beat == tempo.beat) continue;
        result.append(QVariantMap{{"second", tempo.second}, {"bpm", tempo.bpm}, {"initial", !tempo.beat.n},
                                  {"index", i}, {"epoch", mapEpoch_}});
    }
    return result;
}

void VisualChartEditorController::setStartBpm(double value)
{
    if (mapReady()) submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.setTempo({}, division_, value), -1);
}

void VisualChartEditorController::setPointBpm(double value)
{
    if (mapReady()) submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.setTempo(currentBeat(), division_, value), -1);
}

void VisualChartEditorController::removePointBpm()
{
    if (mapReady()) submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.removeTempo(currentBeat()), -1);
}

void VisualChartEditorController::activateTempo(int index, int epoch, bool remove)
{
    if (!mapReady() || mapEpoch_ != epoch || index < -1 || index >= map_.tempos.size()) return;
    if (index == -1) {
        if (!remove) seekGrid(firstSeconds());
        return;
    }
    const auto tempo = map_.tempos.at(index);
    if (remove) submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.removeTempo(tempo.beat), -1);
    else seekGrid(tempo.second);
}

void VisualChartEditorController::setBadgeBpm(int index, int epoch, double bpm)
{
    if (!mapReady() || mapEpoch_ != epoch || index < -1 || index >= map_.tempos.size()) return;
    if (index == -1) { setStartBpm(bpm); return; }
    const auto beat = map_.tempos.at(index).beat;
    submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.setTempo(beat, division_, bpm), -1);
}

void VisualChartEditorController::setOffset(double value)
{
    if (!mapReady() || map_.version != liveVersion() || !std::isfinite(value) || firstSeconds() == value) return;
    editor::SimaiTextEditTransaction tx;
    tx.hasEdit = true;
    tx.firstMetadata = QString::number(value, 'g', 15);
    submit(tx, -1);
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
    if (playbackReadOnly() || slot < 0 || slot >= slotCount()) return;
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
    if (playbackReadOnly() || !enabled_ || !mapReady() || map_.version != liveVersion()) return;
    if (slot_ < 0 || (id < 0 && std::abs(playhead_ - slotSecond()) > 1e-7)) {
        const auto index = nearestGrid(playhead_, division_);
        if (id < 0 && index.section >= 0) beginGridPress(beatOf(index, division_), timeOf(index, division_), key);
        return;
    }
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
    if (id >= 0 || slot.editable) press_ = Press{map_.version, slot_, id, key, slot.beat, division_};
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
            } else if (key == gesture.key && gesture.slot < 0) {
                submit(edit.addGridTap(gesture.beat, gesture.division, key, defaultBreak_, defaultEx_), -1);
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
    if (playbackReadOnly() || !enabled_ || press_ || !mapReady() || map_.version != liveVersion()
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
    if (playbackReadOnly() || !transaction.hasEdit) return;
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
    if (enabled_ && !playbackReadOnly()) { cancelGesture(); emit historyRequested(redo); }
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
