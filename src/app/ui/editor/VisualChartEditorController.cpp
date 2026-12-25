#include "app/ui/editor/VisualChartEditorController.h"

#include "app/services/AnalysisService.h"
#include "common/PixelGeometry.h"
#include "core/scene/PreviewSceneConstants.h"
#include "core/chart/model/ChartNoteSyntax.h"
#include "core/chart/parser/SimaiParser.h"
#include "core/chart/SlideReferenceData.h"
#include "core/scene/PreviewSceneGeometry.h"
#include "core/scene/PreviewSceneMath.h"

#include <QLineF>
#include <QLocale>
#include <QGuiApplication>
#include <QClipboard>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace miacode::ui {
namespace {
constexpr int maxDivision = 384;

// An unrepresentable tempo change and all later changes are outside the exact prefix.
bool beforeSection(simai::ChartBeat beat, const simai::ChartGridSection& section)
{
    return !section.beat.d || beat < section.beat;
}

// One bit per physical target. A shared Slide has one head, and C1/C2
// share the center pad. A1 and outer key 1 are separate targets.
quint64 headBit(const simai::ChartEditNote& note)
{
    if (!note.headless.isNull()) return 0;
    const auto& pad = note.touchPad;
    if (pad.isEmpty())
        return note.key > 0 && note.key <= 8 ? quint64{1} << (note.key - 1) : 0;
    if (!simai::isTouchSensor(pad)) return 0;
    const int group = pad.front().unicode() - u'A' + 1;
    const int index = pad.front() == u'C' ? 0 : pad.back().digitValue() - 1;
    return quint64{1} << (8 * group + index);
}

quint64 slotHeads(const simai::ChartEditMap& map, const simai::BeatSlot& slot)
{
    quint64 heads = 0;
    for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount; ++i)
        heads |= headBit(map.notes.at(i));
    return heads;
}

double lastNoteEnd(const simai::ChartEditMap& map, const simai::BeatSlot& slot)
{
    double end = slot.second;
    for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount; ++i)
        end = std::max(end, map.notes.at(i).endSecond);
    return end;
}

QHash<int, VisualSlideAppearance> playbackSlides(const SimaiParseResult& parsed)
{
    QHash<int, VisualSlideAppearance> slides;
    // A simultaneous tap can turn the star yellow without changing the track.
    // Keep the parser's grouping, including chains with no editable segments.
    for (const auto& marker : parsed.noteMarkers) {
        if (marker.type != "slide" && marker.type != "wifi") continue;
        const auto& keys = marker.slideSegmentKeys;
        const bool chain = keys.size() > 1 || (keys.size() == 1 && keys.front().size() == 4 && keys.front()[1] == u'V');
        slides.insert(marker.parseOrder, {chain ? keys : QStringList{}, marker.headEach,
                                         marker.sameHeadSlide, marker.slideEach});
    }
    return slides;
}
} // namespace

namespace scene = miacode::preview::scene;

VisualChartEditorController::VisualChartEditorController(ChartWorkspace& workspace, AnalysisService& analysis,
                                                         QObject* parent)
    : QObject(parent), workspace_(workspace), analysis_(analysis)
{
    if (auto* clipboard = QGuiApplication::clipboard())
        connect(clipboard, &QClipboard::dataChanged, this, &VisualChartEditorController::clipboardChanged);
    for (const auto signal : {&VisualChartEditorController::mapChanged, &VisualChartEditorController::playheadChanged,
                              &VisualChartEditorController::divisionChanged, &VisualChartEditorController::slotChanged})
        connect(this, signal, this, &VisualChartEditorController::placementAvailabilityChanged);
    connect(&workspace_, &ChartWorkspace::changed, this, &VisualChartEditorController::refreshSnapshot);
    connect(&workspace_, &ChartWorkspace::playbackReadOnlyChanged, this, [this] {
        if (playbackReadOnly()) {
            cancelPlacement();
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
    return {workspace_.revision(), workspace_.documentOpenGeneration(), workspace_.activeDifficultyId()};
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
    cancelPlacement();
    press_.reset();
    selected_ = -1;
    boxNotes_.clear();
    segment_ = 0;
    dragKey_ = 0;
    map_ = available ? parsed.editMap : simai::ChartEditMap{};
    playbackSlides_ = available ? playbackSlides(parsed.parseResult) : QHash<int, VisualSlideAppearance>{};
    // Headless syntax is preserved for text editing only, including every shared-head branch.
    for (int i = 0; i < map_.notes.size(); ++i)
        if (!map_.notes.at(i).headless.isNull()) map_.notes[i].editable = false;
    selectionPinned_ = false;
    rowEndSeconds_.clear();
    latestEndSeconds_.clear();
    double latest = -std::numeric_limits<double>::infinity();
    for (const auto& slot : map_.beatSlots) {
        const double end = lastNoteEnd(map_, slot);
        rowEndSeconds_.append(end);
        latest = std::max(latest, end);
        latestEndSeconds_.append(latest);
    }
    slot_ = nearestSlot();
    if (restore_ && available && restore_->version == version) {
        boxNotes_ = restore_->box;
        if (restore_->appendedBeat && restore_->pinned) {
            const auto beat = *restore_->appendedBeat;
            const auto& beats = map_.beatSlots;
            const auto found = std::lower_bound(beats.cbegin(), beats.cend(), beat,
                [](const auto& slot, auto pos) { return slot.beat < pos; });
            if (found != beats.cend() && found->beat == beat) {
                const int id = int(found - beats.cbegin());
                selectionPinned_ = id != slot_;
                slot_ = id;
            }
        } else if (restore_->pinned && restore_->slot >= 0 && restore_->slot < slotCount()) {
            slot_ = restore_->slot;
            selectionPinned_ = true;
        }
    }
    if (restore_ && available && restore_->version == version && slot_ >= 0) {
        const auto& slot = map_.beatSlots.at(slot_);
        if (restore_->appendedBeat == slot.beat && slot.noteCount > 0)
            selected_ = slot.firstNote + slot.noteCount - 1;
        else if (slot_ == restore_->slot && inSlot(restore_->note))
            selected_ = restore_->note;
        if (selected_ >= 0) segment_ = std::clamp(restore_->segment, 0, std::max(0, int(map_.notes[selected_].segments.size()) - 1));
    }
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
    if (std::abs(second - playhead_) > 1e-7) {
        if (pending_ && pending_->slideStroke) cancelPlacement();
        gridParked_ = false;
        selectionPinned_ = false;
        if (restore_) restore_->pinned = false;
    }
    const bool changed = second != playhead_;
    playhead_ = second;
    if (enabled_ && changed) emit playheadChanged();
    if (enabled_ && !press_) followPlayhead();
}

void VisualChartEditorController::followPlayhead()
{
    if (selectionPinned_) return;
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
        result.append(QVariantMap{{"epoch", mapEpoch_}, {"slotId", id}, {"second", map_.beatSlots.at(id).second},
                                  {"editable", map_.beatSlots.at(id).editable}, {"notes", notesForSlot(id)}});
    }
    return result;
}

QVariantList VisualChartEditorController::visibleRows(double start, double end) const
{
    QVariantList result;
    const auto first = std::lower_bound(latestEndSeconds_.cbegin(), latestEndSeconds_.cend(), start);
    for (int i = int(first - latestEndSeconds_.cbegin()); i < slotCount(); ++i) {
        const auto& slot = map_.beatSlots.at(i);
        if (slot.second > end) break;
        if (rowEndSeconds_.at(i) >= start)
            result.append(QVariantMap{{"epoch", mapEpoch_}, {"slotId", i}, {"second", slot.second},
                                      {"editable", slot.editable}, {"notes", notesForSlot(i)}});
    }
    return result;
}

void VisualChartEditorController::setTool(const QString& value)
{
    if (playbackReadOnly() || (value != "slide" && value != "tap" && value != "hold" && value != "touch" && value != "touch_hold")) return;
    cancelPlacement();
    cancelGesture();
    restore_.reset();
    selectionPinned_ = false;
    followPlayhead();
    tool_ = value;
    boxNotes_.clear();
    segment_ = 0;
    selected_ = -1;
    emit selectionChanged();
    emit toolChanged();
}

void VisualChartEditorController::setDurationPreset(const QString& value)
{
    if (playbackReadOnly() || value == durationPreset_) return;
    if (!value.isEmpty()) {
        if (!value.startsWith('[') || !value.endsWith(']')) return;
        const auto pair = value.sliced(1, value.size() - 2).split(':');
        if (pair.size() != 2) return;
        const int den = pair.first().toInt(), num = pair.last().toInt();
        if (den < 1 || den > maxDivision || num < 1 || value != QString("[%1:%2]").arg(den).arg(num)) return;
    }
    cancelGesture();
    durationPreset_ = value;
    emit defaultsChanged();
}

bool VisualChartEditorController::placementKey(int key) const
{
    return tool_.startsWith("touch") ? key == 9 : key >= 1 && key <= 8;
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
    if (value < 1 || value > maxDivision || value == division_) return;
    cancelGesture();
    division_ = value;
    followPlayhead();
    emit divisionChanged();
}

VisualChartEditorController::GridIndex VisualChartEditorController::adjacent(double second, int div, bool forward) const
{
    if (!mapReady() || div <= 0 || div > maxDivision || !std::isfinite(second)) return {};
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

std::optional<simai::ChartSourceRange> VisualChartEditorController::readOnlyInterval(simai::ChartBeat beat) const
{
    const auto& slotsInSource = map_.beatSlots;
    const int index = map_.intervalAt(beat);
    if (index < 0) {
        const auto first = std::partition_point(slotsInSource.cbegin(), slotsInSource.cend(),
            [](const auto& slot) { return slot.beat.d != 0; });
        const int start = first == slotsInSource.cbegin() ? 0 : (first - 1)->range.start;
        return simai::ChartSourceRange{start, int(map_.source.size())};
    }
    if (index == slotsInSource.size()) {
        if (map_.tailEditable) return {};
        const int start = slotsInSource.isEmpty() ? 0 : slotsInSource.last().range.end + 1;
        return simai::ChartSourceRange{start, int(map_.source.size())};
    }
    const auto& slot = slotsInSource.at(index);
    if (slot.editable) return {};
    auto range = slot.range;
    if (slot.noteCount)
        range.start = std::clamp(map_.notes.at(slot.firstNote).token.start, range.start, range.end);
    return range;
}

bool VisualChartEditorController::reportBlockedPlacement(simai::ChartBeat beat)
{
    const auto range = readOnlyInterval(beat);
    if (!range) return false;
    emit placementBlocked(range->start, range->end);
    return true;
}

QVariantMap VisualChartEditorController::guideAt(double second, int div) const
{
    const auto index = nearestGrid(second, div);
    auto guide = guideData(index, div);
    if (index.section >= 0 && readOnlyInterval(beatOf(index, div))) guide.insert("editable", false);
    return guide;
}

QVariantList VisualChartEditorController::gridLines(double start, double end, int div, double minSpacing) const
{
    // Only sample the painted guides. Snapping, keyboard steps and edits use the full grid.
    QVariantList result;
    if (!std::isfinite(start) || !std::isfinite(end) || end <= start) return result;
    auto index = adjacent(start - 2e-7, div, true);
    if (index.section < 0) return result;
    const double gap = std::max((end - start) / 4096.0, minSpacing);
    const auto& sections = map_.sections;
    for (; index.section < sections.size(); ++index.section, index.tick = 0) {
        const auto& section = sections.at(index.section);
        if (section.second >= end) break;
        const double cell = section.gridStep(div).wholeNotes() * 240.0 / section.bpm;
        if (!(cell > 1e-7)) break;
        // Prefer a divisor of the bar. For prime grids keep a regular stride
        // within each bar rather than letting the ticks drift as the view pans.
        int stride = int(std::clamp(std::ceil(gap / cell), 1.0, double(div)));
        for (int n = stride; n <= std::min(div, 2 * stride); ++n) {
            if (div % n == 0) { stride = n; break; }
        }
        const double limit = index.section + 1 < sections.size()
            ? std::min(end, sections.at(index.section + 1).second - 1e-7) : end;
        while (timeOf(index, div) < limit) {
            const int inBar = int(index.tick % div);
            if (inBar % stride == 0) result.append(guideData(index, div));
            const int advance = std::min(stride - inBar % stride, div - inBar);
            if (result.size() >= 4096 || index.tick > std::numeric_limits<qint64>::max() - advance) return result;
            index.tick += advance;
        }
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

void VisualChartEditorController::beginGridPress(simai::ChartBeat beat, double second, int key, const QString& sensor)
{
    if (playbackReadOnly() || !placementKey(key) || !enabled_ || map_.version != liveVersion()) return;
    cancelPlacement();
    const auto version = map_.version;
    seekGrid(second);
    if (playbackReadOnly() || version != map_.version || version != liveVersion()) return;
    if (slot_ >= 0) { press(-1, key, sensor); return; }
    if (reportBlockedPlacement(beat)) return;
    press_ = Press{version, -1, -1, key, beat, division_, sensor};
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
    if (pending_ && pending_->slideStroke) cancelPlacement();
    cancelGesture();
    selectionPinned_ = false;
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
    if (noteId >= 0) {
        if (!enabled_ || version != liveVersion() || noteId >= map_.notes.size() || map_.notes.at(noteId).slotId != slot) return;
        cancelGesture();
        selectionPinned_ = true;
        if (slot != slot_) {
            slot_ = slot;
            emit slotChanged();
        }
    } else if (slot != slot_ || playhead_ != map_.beatSlots.at(slot).second) {
        seekSlot(slot);
    }
    if (slot == slot_ && version == map_.version) press(noteId, key);
}

namespace {

simai::ChartBeat beatFraction(double value, bool& exact)
{
    if (!(value > 0) || !std::isfinite(value)) return {0, 0};

    // Continued fractions recover simple beat lengths from decimal BPM/seconds
    // without printing binary floating-point noise as a long denominator.
    qint64 prevN = 0, prevD = 1, n = 1, d = 0;
    const auto limit = std::numeric_limits<int>::max();
    double rest = value;
    while (rest <= limit) {
        const auto whole = qint64(rest);
        const auto nextN = whole * n + prevN, nextD = whole * d + prevD;
        if (nextN > limit || nextD > limit) break;
        prevN = n; prevD = d;
        n = nextN; d = nextD;
        if (std::abs(double(n) / d - value) <= std::max(value * 1e-12, 1e-13)) {
            exact = true;
            return {n, d};
        }
        rest = 1.0 / (rest - double(whole));
    }
    return {n, d};
}

QString durationText(const simai::ChartEditMap& map, const simai::ChartEditNote& note, const simai::BeatSlot& slot)
{
    const auto signature = QStringView(map.source).sliced(note.duration.start, note.duration.end - note.duration.start);
    const auto body = signature.size() >= 2 ? signature.sliced(1, signature.size() - 2) : QStringView{};
    const auto colon = body.indexOf(u':');
    if (colon >= 0) {
        bool denOk, numOk;
        const int den = body.first(colon).toInt(&denOk);
        const int num = body.sliced(colon + 1).toInt(&numOk);
        const simai::ChartBeat fraction(num, den);
        if (denOk && numOk && fraction.d) return QStringLiteral("%1:%2").arg(fraction.d).arg(fraction.n);
    }

    // Absolute durations in simai are equivalent to a fraction at the head BPM,
    // even if the tail lies in another tempo section.
    const auto after = std::upper_bound(map.sections.cbegin(), map.sections.cend(), slot.beat, beforeSection);
    if (after == map.sections.cbegin()) return {};
    bool explicitSeconds = false;
    const double seconds = body.startsWith(u'#') ? body.sliced(1).toDouble(&explicitSeconds) : 0;
    const double value = (explicitSeconds ? seconds : note.endSecond - note.second) * (after - 1)->bpm / 240.0;
    if (value == 0) return QStringLiteral("1:0");
    bool exact = false;
    const auto ratio = beatFraction(value, exact);
    if (!ratio.d) return QStringLiteral("—");
    return (exact ? QString() : QStringLiteral("≈")) + QStringLiteral("%1:%2").arg(ratio.d).arg(ratio.n);
}

QVariantList slotNotes(const simai::ChartEditMap& map, const simai::BeatSlot& slot,
                       const QHash<int, VisualSlideAppearance>& slides, double offset = 0, quint64 overlaps = 0)
{
    QVariantList result;
    for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount; ++i) {
        const auto& note = map.notes.at(i);
        const bool slide = note.kind == "slide" || note.kind == "wifi";
        const auto appearance = slide ? slides.value(note.parseOrder) : VisualSlideAppearance{};
        const bool star = note.starTap || slide;
        QString icon = star ? QStringLiteral("star") : note.kind;
        const bool isBreak = slide ? note.headBreak : note.isBreak;
        if (slide ? note.headMine : note.isMine) icon += "_mine";
        else if (!icon.isEmpty()) {
            if (isBreak) icon += "_break";
            else if (slide ? appearance.headEach : slot.noteCount > 1) icon += "_each";
            if ((slide ? note.headEx : note.isEx) && (star || note.kind == "hold" || note.kind == "tap")) icon += "_ex";
            if (slide ? appearance.doubleStar : note.doubleStarTap) icon += "_double";
        }
        if (icon == "star") icon = "slide";
        const bool sustain = note.kind == "hold" || note.kind == "touch_hold";
        QVariantList segments;
        for (const auto& segment : note.segments)
            segments.append(QVariantMap{{"start", segment.startKey}, {"end", segment.endKey}, {"shape", segment.shape}});
        if (slide && segments.isEmpty()) {
            for (const QString& key : appearance.segmentKeys) {
                segments.append(QVariantMap{{"start", key.front().digitValue()}, {"end", key.back().digitValue()},
                                            {"shape", key.mid(1, key.size() - 2)}});
            }
        }
        QVariantMap properties{{"segments", segments}, {"groupFirst", note.groupFirst}, {"branchCount", note.branchCount},
            {"slideShape", note.slideShape}, {"endKey", note.endKey},
            {"headBreak", note.headBreak}, {"slideBreak", note.trackBreak},
            {"slideEach", appearance.trackEach}, {"slideMine", note.trackMine},
            {"slideDuration", note.slideShape.isEmpty() ? QString() : QString("%1:%2").arg(note.slideDen).arg(note.slideNum)},
            {"holdFraction", sustain ? map.source.mid(note.duration.start, note.duration.end - note.duration.start) : QString()},
            {"traceSecond", note.traceSecond + offset}, {"durationLabel", sustain || !note.slideShape.isEmpty() ? durationText(map, note, slot) : QString()}, {"icon", icon}, {"noteId", i}, {"key", note.key}, {"kind", note.kind},
            {"touchPad", note.touchPad}, {"sensorId", note.touchPad.isEmpty() ? QString()
                : map.source.mid(note.address.start, note.address.end - note.address.start)},
            {"second", note.second + offset}, {"endSecond", note.endSecond + offset}, {"firework", note.isFirework},
            {"editable", note.editable}, {"isBreak", note.isBreak}, {"isEx", note.isEx}};
        if (overlaps && (overlaps & headBit(note))) properties.insert("overlap", true);
        result.append(std::move(properties));
    }
    return result;
}

} // namespace

QVariantList VisualChartEditorController::notesForSlot(int id) const
{
    return id < 0 ? QVariantList{} : slotNotes(map_, map_.beatSlots.at(id), playbackSlides_);
}

void VisualChartEditorController::press(int id, int key, const QString& sensor)
{
    cancelPlacement();
    cancelGesture();
    if (playbackReadOnly() || !enabled_ || !mapReady() || map_.version != liveVersion()) return;
    if (id < 0 && selectionPinned_) {
        selectionPinned_ = false;
        followPlayhead();
    }
    if (!boxNotes_.isEmpty()) { boxNotes_.clear(); emit selectionChanged(); }
    if (id != selected_) segment_ = 0;
    if (slot_ < 0 || (id < 0 && std::abs(playhead_ - slotSecond()) > 1e-7)) {
        const auto index = nearestGrid(playhead_, division_);
        if (id < 0 && index.section >= 0) beginGridPress(beatOf(index, division_), timeOf(index, division_), key, sensor);
        return;
    }
    const auto& slot = map_.beatSlots.at(slot_);
    if (!inSlot(id)) {
        if (id != -1) return;
        if (!placementKey(key) || (key == 9 && !simai::isTouchSensor(sensor))) {
            selected_ = -1;
            emit selectionChanged();
            return;
        }
        // A press just outside a note badge still hits the occupied lane.
        for (int i = slot.firstNote; i < slot.firstNote + slot.noteCount; ++i) {
            const auto& n = map_.notes.at(i);
            if (key == 9 ? n.touchPad == sensor : n.touchPad.isEmpty() && n.key == key) { id = i; break; }
        }
    }
    selected_ = id;
    if (id >= 0 || (slot.editable && slot.beat.d)) press_ = Press{map_.version, slot_, id, key, slot.beat, division_, sensor};
    else reportBlockedPlacement(slot.beat);
    emit selectionChanged();
}

bool VisualChartEditorController::slideShapeAllowed(int start, const QString& shape, int end) const
{
    return slide_reference::isStandardShape(start, shape, end);
}

QString VisualChartEditorController::inferredSlideShape(int start, int end) const
{
    if (start < 1 || start > 8 || end < 1 || end > 8) return {};
    const int distance = std::abs(start - end);
    if (distance == 0) return QStringLiteral("<");
    return distance == 1 || distance == 7 ? QStringLiteral("^") : QStringLiteral("-");
}

QVariantList VisualChartEditorController::slidePaths(QRectF field, int start, const QString& shape, int end) const
{
    QVariantList paths;
    const QPointF center(scene::kLogicalCanvasCenter, scene::kLogicalCanvasCenter);
    for (const auto& path : SimaiParser::standardSlidePaths(start, shape, end)) {
        QVariantList points;
        points.reserve(path.size());
        for (const auto& point : path) points.append(scene::mapLogicalPointToRect(point + center, field));
        paths.append(QVariant(points));
    }
    return paths;
}

QVariantMap VisualChartEditorController::slideArtwork(QRectF field, int start, const QString& shape, int end) const
{
    if (field.isEmpty()) return {};
    const auto geometry = SimaiParser::standardSlideGeometry(start, shape, end);
    const bool fan = shape == "w";
    if (!fan && (geometry.slideTrackAreaPoints.isEmpty() || geometry.slideTrackAreaRotations.isEmpty())) return {};
    const auto& areas = fan ? geometry.wifiTrackAreaPoints : geometry.slideTrackAreaPoints.first();
    if (areas.isEmpty()) return {};
    const auto& angles = fan ? geometry.wifiTrackAreaRotations : geometry.slideTrackAreaRotations.first();
    const QPointF center(scene::kLogicalCanvasCenter, scene::kLogicalCanvasCenter);
    QVariantList arrows;
    // Match the playback layer's draw order, coordinate system and sprite sizes.
    for (int i = int(areas.size()) - 1; i >= 0; --i) {
        const auto& points = areas.at(i);
        const auto rotations = angles.value(i);
        const auto frames = geometry.wifiTrackAreaImageIndices.value(i);
        for (int j = 0; j < points.size(); ++j) {
            const auto at = scene::mapLogicalPointToRect(center + points.at(j), field);
            arrows.append(QVariantMap{{"x", at.x()}, {"y", at.y()}, {"rotation", -rotations.value(j)},
                                      {"frame", fan ? frames.value(j, j) : -1}});
        }
    }
    return {{"scale", field.width() / scene::kLogicalCanvasSize * scene::kSlideTrackScale},
            {"arrows", arrows}};
}

void VisualChartEditorController::beginSlideStroke(int key, int hitNote)
{
    if (tool_ != "slide" || key < 1 || key > 8) { cancelGesture(); return; }
    const bool extend = inSlot(selected_) && map_.notes[selected_].editable && !map_.notes[selected_].segments.isEmpty()
        && map_.notes[selected_].endKey == key && map_.notes[selected_].key != key;
    const int extensionNote = extend ? selected_ : -1;
    startSlidePress(key, hitNote < 0 && extend ? extensionNote : hitNote, extensionNote);
}

void VisualChartEditorController::beginSlideAnchor(bool tail)
{
    if (!inSlot(selected_)) return;
    const auto& note = map_.notes.at(selected_);
    if (!note.editable || note.slideShape.isEmpty() || (tail && note.kind == "wifi")) return;
    startSlidePress(tail ? note.endKey : note.key, selected_, tail ? selected_ : -1);
}

void VisualChartEditorController::startSlidePress(int key, int noteId, int extensionNote)
{
    press(noteId, key);
    if (!press_) return;
    press_->extensionNote = extensionNote;
    if (inSlot(press_->note) && !map_.notes.at(press_->note).editable) {
        cancelGesture();
        return;
    }
    press_->slideStroke = true;
    emit selectionChanged();
}

void VisualChartEditorController::finishSlideStroke(int end, bool dragged)
{
    const bool secondClick = pending_ && pending_->slideStroke;
    if (!secondClick && (!press_ || !press_->slideStroke)) return;
    const auto gesture = secondClick ? *pending_ : *press_;
    cancelGesture();
    if (gesture.slot != slot_ || gesture.version != liveVersion() || gesture.version != map_.version
        || playbackReadOnly() || !enabled_ || (tool_ != "slide" && !(dragged && inSlot(gesture.note)))) { cancelPlacement(); return; }
    if (end < 1 || end > 8) return;
    if (!secondClick && !dragged) {
        pending_ = gesture;
        emit placementChanged();
        return;
    }
    cancelPlacement();
    const auto shape = inferredSlideShape(gesture.key, end);
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    if (inSlot(gesture.extensionNote)) {
        const int id = gesture.extensionNote;
        submit(edit.appendSlideSegment(id, shape, end), id, {}, int(map_.notes[id].segments.size()));
        return;
    }
    if (inSlot(gesture.note) && !map_.notes[gesture.note].segments.isEmpty()) {
        const auto& n = map_.notes[gesture.note];
        submit(edit.appendSlideBranch(gesture.note, shape, end, slideDen_, slideNum_), n.groupFirst + n.branchCount, {}, 0);
        return;
    }
    submit(edit.addSlide(gesture.beat, gesture.division, gesture.key, shape, end, slideDen_, slideNum_,
                         defaultBreak_, defaultEx_, false, defaultSlideBreak_), -1, gesture.beat);
}

void VisualChartEditorController::selectBranch(int id)
{
    if (press_ || !inSlot(selected_) || !inSlot(id)) return;
    const auto& n = map_.notes.at(id);
    // Inspecting sibling paths is also useful for read-only Slide syntax.
    if (playbackReadOnly() || n.groupFirst < 0 || n.groupFirst != map_.notes[selected_].groupFirst) return;
    if (id != selected_) cancelPlacement();
    selected_ = id;
    segment_ = 0;
    emit selectionChanged();
}

void VisualChartEditorController::selectSegment(int index)
{
    if (!inSlot(selected_) || index < 0 || index >= map_.notes[selected_].segments.size()) return;
    segment_ = index;
    emit selectionChanged();
}

void VisualChartEditorController::addBranch()
{
    if (press_ || !inSlot(selected_)) return;
    const auto& n = map_.notes[selected_];
    if (n.segments.isEmpty()) return;
    const int end = n.endKey % 8 + 1;
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    submit(edit.appendSlideBranch(selected_, inferredSlideShape(n.key, end), end, slideDen_, slideNum_),
           n.groupFirst + n.branchCount, {}, 0);
}

void VisualChartEditorController::extendChain()
{
    if (press_ || !inSlot(selected_)) return;
    const auto& n = map_.notes[selected_];
    const int end = (n.endKey + 3) % 8 + 1;
    submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.appendSlideSegment(selected_, "-", end),
           selected_, {}, int(n.segments.size()));
}

void VisualChartEditorController::shortenChain()
{
    if (!press_ && inSlot(selected_))
        submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.removeLastSegment(selected_), selected_);
}

void VisualChartEditorController::setSlideShape(const QString& shape)
{
    if (press_ || !inSlot(selected_)) return;
    submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.updateSlideShape(selected_, shape, segment_), selected_);
}

bool VisualChartEditorController::slideEndpointsAllowed(int start, int end, int segment) const
{
    return inSlot(selected_) && editor::VisualChartEdit{map_, map_.source, liveVersion()}
        .updateSegmentEndpoints(selected_, segment < 0 ? segment_ : segment, start, end).hasEdit;
}

void VisualChartEditorController::setSlideEndpoints(int start, int end)
{
    if (press_ || !inSlot(selected_)) return;
    submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.updateSegmentEndpoints(selected_, segment_, start, end), selected_);
}

void VisualChartEditorController::setSustainDuration(int den, int num)
{
    if (press_ || !enabled_ || playbackReadOnly() || !mapReady() || map_.version != liveVersion()
        || den < 1 || den > maxDivision || num < 1) return;
    const QString value = QString("[%1:%2]").arg(den).arg(num);
    if (!inSlot(selected_)) {
        if (tool_ == "hold" || tool_ == "touch_hold") setDurationPreset(value);
        return;
    }
    const auto& note = map_.notes.at(selected_);
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    if (note.kind == "hold") submit(edit.resizeHold(selected_, value), selected_);
    else if (note.kind == "touch_hold") submit(edit.resizeTouchHold(selected_, value), selected_);
}

void VisualChartEditorController::setSlideDuration(int den, int num)
{
    if (press_ || !enabled_ || playbackReadOnly() || !mapReady() || map_.version != liveVersion() || den < 1 || den > maxDivision || num < 1) return;
    if (inSlot(selected_)) {
        submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.resizeSlideDuration(selected_, den, num), selected_);
    } else if (tool_ == "slide") {
        slideDen_ = den;
        slideNum_ = num;
        emit defaultsChanged();
    }
}

void VisualChartEditorController::move(int key)
{
    if (!press_) return;
    if (press_->slideStroke) {
        if (dragKey_ != key) { dragKey_ = key; emit selectionChanged(); }
        return;
    }
    if (!inSlot(press_->note)) return;
    const auto& note = map_.notes.at(press_->note);
    const int target = note.editable && note.touchPad.isEmpty() && key >= 1 && key <= 8 && key != note.key ? key : 0;
    if (dragKey_ == target) return;
    dragKey_ = target;
    emit selectionChanged();
}

namespace {
const simai::ChartGridSection& headSection(const simai::ChartEditMap& map, simai::ChartBeat beat)
{
    return *std::prev(std::upper_bound(map.sections.cbegin(), map.sections.cend(), beat, beforeSection));
}
double secondAtBeat(const simai::ChartEditMap& map, simai::ChartBeat beat)
{
    const auto& section = headSection(map, beat);
    return section.second + (beat - section.beat).wholeNotes() * 240.0 / section.bpm;
}

// Use the decimal BPM as parsed by playback. Multiply rational intervals only
// after cancelling factors, so large subdivisions do not overflow prematurely.
simai::ChartBeat decimalTempo(double bpm)
{
    QString digits = QString::number(bpm, 'f', QLocale::FloatingPointShortest);
    const auto dot = digits.indexOf('.');
    qint64 scale = 1;
    if (dot >= 0) {
        for (auto i = dot + 1; i < digits.size(); ++i)
            if (qMulOverflow(scale, qint64(10), &scale)) return {0, 0};
        digits.remove(dot, 1);
    }
    bool ok;
    const auto value = digits.toLongLong(&ok);
    return ok && value > 0 ? simai::ChartBeat(value, scale) : simai::ChartBeat(0, 0);
}

simai::ChartBeat product(simai::ChartBeat a, simai::ChartBeat b)
{
    if (!a.d || !b.d) return {0, 0};
    const simai::ChartBeat left(a.n, b.d), right(b.n, a.d);
    qint64 n, d;
    if (qMulOverflow(left.n, right.n, &n) || qMulOverflow(left.d, right.d, &d)) return {0, 0};
    return {n, d};
}

simai::ChartBeat placementLength(const simai::ChartEditMap& map, simai::ChartBeat start, simai::ChartBeat end)
{
    const auto* section = &headSection(map, start);
    const auto* limit = map.sections.constData() + map.sections.size();
    const double headBpm = section->bpm;
    simai::ChartBeat length;
    while (start < end) {
        const auto next = section + 1 == limit ? end : std::min(end, section[1].beat);
        auto part = next - start;
        if (section->bpm != headBpm) {
            const auto tempo = decimalTempo(section->bpm);
            if (!tempo.d) return {0, 0};
            part = product(part, product(decimalTempo(headBpm), {tempo.d, tempo.n}));
        }
        length = length + part;
        if (!length.d) return length;
        start = next;
        ++section;
    }
    return length;
}

// Simai times both parts at the head BPM. Its standard wait uses a 1 BPM floor.
simai::ChartBeat slideTravel(const simai::ChartEditMap& map, simai::ChartBeat start, simai::ChartBeat end)
{
    const auto elapsed = placementLength(map, start, end);
    const double bpm = headSection(map, start).bpm;
    const simai::ChartBeat quarter(1, 4);
    const auto wait = bpm >= 1.0 ? quarter : product(quarter, decimalTempo(bpm));
    if (!elapsed.d || !wait.d) return {0, 0};
    return wait < elapsed ? elapsed - wait : simai::ChartBeat{};
}

}

void VisualChartEditorController::cancelPlacement()
{
    cancelPaste();
    if (!pending_) return;
    pending_.reset();
    emit placementChanged();
}

void VisualChartEditorController::rebuildPastePreview(simai::ChartBeat beat)
{
    auto& paste = *paste_;
    paste.beat = beat;
    paste.blockedSecond.reset();
    paste.overlapCount = 0;
    paste.firstOverlapKey = 0;
    paste.firstOverlapPad.clear();
    paste.rows.clear();
    paste.rows.reserve(paste.clip.size());

    // Both sequences are ordered. Walk adjacent heads directly and binary-search
    // sparse gaps. Never infer a match from two rounded playback times.
    const auto& beats = map_.beatSlots;
    auto target = beats.cbegin();
    const auto& sections = map_.sections;
    auto section = sections.cbegin();
    QVector<QPair<int, double>> tempoChanges;
    for (const auto& moment : std::as_const(paste.clip)) {
        const auto position = beat + moment.beat;
        if (!position.d) break;
        if (section + 1 != sections.cend() && !beforeSection(position, section[1])) {
            section = std::prev(std::upper_bound(section + 1, sections.cend(), position, beforeSection));
        }
        if (paste.tempoSensitive && (tempoChanges.isEmpty() || section->bpm != tempoChanges.constLast().second))
            tempoChanges.append({int(paste.rows.size()), section->bpm});
        const double second = section->second + (position - section->beat).wholeNotes() * 240.0 / section->bpm;
        if (target != beats.cend() && target->beat < position) {
            ++target;
            if (target != beats.cend() && target->beat < position)
                target = std::lower_bound(target, beats.cend(), position,
                    [](const auto& slot, auto pos) { return slot.beat < pos; });
        }
        const auto occupied = target != beats.cend() && target->beat == position
            ? slotHeads(map_, *target) : 0;
        paste.rows.append({second, second, second, occupied});
        // Read-only intervals block writing. Occupied keys only need a warning.
        if (paste.checkReadOnly && !paste.blockedSecond && readOnlyInterval(position))
            paste.blockedSecond = second;
    }

    // The clipboard cannot change during a preview. Only rebuild its source
    // string and parse durations when a head crosses a tempo boundary.
    if (paste.rows.size() != paste.clip.size()) {
        paste.rows.clear();
        emit pastePreviewChanged();
        return;
    }
    if (paste.tempoSensitive && tempoChanges != paste.tempoChanges) {
        paste.tempoChanges = tempoChanges;
        QString source = QStringLiteral("{4}");
        auto change = tempoChanges.cbegin();
        for (int i = 0; i < paste.rows.size(); ++i) {
            if (change != tempoChanges.cend() && change->first == i) {
                source += QStringLiteral("(%1)").arg(QString::number(change->second, 'f', QLocale::FloatingPointShortest));
                ++change;
            }
            source += paste.clip.at(i).notes;
            source += u',';
        }
        paste.previewMap = {};
        const auto parsed = SimaiParser::parseForTimeline(source, {}, paste.previewMap, 0);
        if (!parsed.ok) paste.previewMap = {};
        paste.previewSlides = playbackSlides(parsed);
        // Plain heads have no tempo-dependent interval. The absolute target
        // times above still follow every tempo change in the destination.
        const auto& preview = paste.previewMap;
        paste.tempoSensitive = !parsed.ok || std::any_of(preview.notes.cbegin(), preview.notes.cend(),
            [&preview](const auto& note) {
                return (note.kind != "tap" && note.kind != "touch")
                    || note.slotId < 0 || note.slotId >= preview.beatSlots.size()
                    || note.second != preview.beatSlots.at(note.slotId).second;
            });
    }
    const auto& previewSlots = paste.previewMap.beatSlots;
    if (paste.rows.size() != previewSlots.size()) {
        paste.rows.clear();
    } else {
        double latest = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < previewSlots.size(); ++i) {
            const auto& slot = previewSlots.at(i);
            auto& row = paste.rows[i];
            row.endSecond = row.second + (lastNoteEnd(paste.previewMap, slot) - slot.second);
            row.latestEnd = latest = std::max(latest, row.endSecond);
            if (!row.overlapHeads) continue;
            row.overlapHeads &= slotHeads(paste.previewMap, slot);
            if (!row.overlapHeads) continue;
            if (!paste.overlapCount) {
                for (int j = slot.firstNote; j < slot.firstNote + slot.noteCount; ++j) {
                    const auto& note = paste.previewMap.notes.at(j);
                    if (row.overlapHeads & headBit(note)) {
                        paste.firstOverlapKey = note.key;
                        paste.firstOverlapPad = note.touchPad;
                        break;
                    }
                }
            }
            paste.overlapCount += std::popcount(row.overlapHeads);
        }
    }
    emit pastePreviewChanged();
}

QVariantMap VisualChartEditorController::pasteInfo() const
{
    if (!paste_ || paste_->rows.isEmpty()) return {};
    QVariantMap info{{"second", paste_->rows.first().second}, {"endSecond", paste_->rows.last().latestEnd},
                     {"count", int(paste_->previewMap.notes.size())}};
    if (paste_->blockedSecond) info.insert("blockedSecond", *paste_->blockedSecond);
    if (paste_->overlapCount) {
        info.insert("overlapCount", paste_->overlapCount);
        info.insert("overlapKey", paste_->firstOverlapKey);
        info.insert("overlapPad", paste_->firstOverlapPad);
    }
    return info;
}

QVariantList VisualChartEditorController::pasteRows() const
{
    const auto infinity = std::numeric_limits<double>::infinity();
    return visiblePasteRows(-infinity, infinity);
}

QVariantList VisualChartEditorController::visiblePasteRows(double start, double end) const
{
    if (!paste_ || !(start <= end)) return {};
    const auto& rows = paste_->rows;
    const auto first = std::lower_bound(rows.cbegin(), rows.cend(), start,
        [](const auto& row, double time) { return row.latestEnd < time; });
    QVariantList result;
    for (auto it = first; it != rows.cend() && it->second <= end; ++it) {
        if (it->endSecond < start) continue;
        const auto& slot = paste_->previewMap.beatSlots.at(it - rows.cbegin());
        result.append(QVariantMap{{"second", it->second}, {"notes", slotNotes(
            paste_->previewMap, slot, paste_->previewSlides, it->second - slot.second, it->overlapHeads)}});
    }
    return result;
}

double VisualChartEditorController::placementStartSecond() const
{
    return pending_ ? secondAtBeat(map_, pending_->beat) : 0;
}

void VisualChartEditorController::parkHoldStart()
{
    if (!press_ || tool_ != "hold" || press_->note >= 0 || playbackReadOnly() || press_->version != liveVersion()) {
        cancelGesture();
        return;
    }
    pending_ = *press_;
    cancelGesture();
    emit placementChanged();
}

simai::ChartBeat VisualChartEditorController::placementBeat(const QVariantMap& target) const
{
    if (target.value("epoch", -1).toInt() != mapEpoch_) return {0, 0};
    const int slot = target.value("slotId", -1).toInt();
    if (slot >= 0 && slot < slotCount()) return map_.beatSlots.at(slot).beat;
    const GridIndex index{target.value("section", -1).toInt(), target.value("tick", -1).toLongLong()};
    if (target.value("division").toInt() != division_ || index.section < 0
        || index.section >= map_.sections.size() || index.tick < 0) return {0, 0};
    return beatOf(index, division_);
}

void VisualChartEditorController::beginTimelineSlide(const QVariantMap& target, int key)
{
    if (tool_ != "slide" || !enabled_ || playbackReadOnly() || !mapReady() || key < 1 || key > 8
        || map_.version != liveVersion()) return;
    const auto beat = placementBeat(target);
    if (!beat.d || reportBlockedPlacement(beat)) return;
    cancelGesture();
    pending_ = Press{map_.version, target.value("slotId", -1).toInt(), -1, key, beat, division_, {}};
    selected_ = -1;
    segment_ = 0;
    boxNotes_.clear();
    emit selectionChanged();
    emit placementChanged();
}

std::pair<int, int> VisualChartEditorController::timelineSlideDuration(simai::ChartBeat end) const
{
    if (!end.d) return {};
    const auto duration = slideTravel(map_, pending_->beat, end);
    if (!duration.d) return {};
    if (!duration.n) return {slideDen_, slideNum_};
    if (duration.d > std::numeric_limits<int>::max() || duration.n > std::numeric_limits<int>::max()) return {};
    return {int(duration.d), int(duration.n)};
}

QVariantMap VisualChartEditorController::timelineSlidePreview(const QVariantMap& target, int key) const
{
    if (!timelineSlidePending() || key < 1 || key > 8) return {};
    const auto [den, num] = timelineSlideDuration(placementBeat(target));
    if (!den) return {};
    const double bpm = headSection(map_, pending_->beat).bpm;
    const double trace = placementStartSecond() + 60.0 / std::max(1.0, bpm);
    const QString shape = inferredSlideShape(pending_->key, key);
    return {{"kind", "slide"}, {"key", pending_->key}, {"endKey", key},
        {"second", placementStartSecond()}, {"traceSecond", trace},
        {"endSecond", trace + 240.0 * num / (bpm * den)}, {"slideBreak", defaultSlideBreak_},
        {"noteId", -2}, {"groupFirst", -2},
        {"segments", QVariantList{QVariantMap{{"shape", shape}, {"end", key}}}}};
}

void VisualChartEditorController::finishTimelineSlide(const QVariantMap& target, int key)
{
    if (!timelineSlidePending() || playbackReadOnly() || !enabled_ || key < 1 || key > 8
        || pending_->version != map_.version || pending_->version != liveVersion()) return;
    const auto start = *pending_;
    const auto [den, num] = timelineSlideDuration(placementBeat(target));
    if (!den) return;
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    const auto tx = edit.addSlide(start.beat, start.division, start.key, inferredSlideShape(start.key, key),
                                  key, den, num, defaultBreak_, defaultEx_, false, defaultSlideBreak_);
    cancelPlacement();
    submit(tx, -1, start.beat);
}

void VisualChartEditorController::finishHoldPlacement(const QVariantMap& target)
{
    if (!pending_ || tool_ != "hold" || !enabled_ || playbackReadOnly()
        || pending_->version != map_.version || pending_->version != liveVersion()) return;
    const auto endBeat = placementBeat(target);
    const auto start = *pending_;
    if (!endBeat.d || endBeat < start.beat) return;
    const auto length = endBeat == start.beat ? simai::ChartBeat(1, 384) : placementLength(map_, start.beat, endBeat);
    const bool fitsSimai = length.d > 0 && length.d <= std::numeric_limits<int>::max()
        && length.n <= std::numeric_limits<int>::max();
    // Some decimal tempo ratios exceed simai's integer fields; its seconds form
    // can still represent the endpoints at the precision used by playback.
    const QString duration = fitsSimai ? QString("[%1:%2]").arg(length.d).arg(length.n)
        : QString("[#%1]").arg(QString::number(secondAtBeat(map_, endBeat) - placementStartSecond(), 'g', 17));
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    const auto tx = edit.addHold(start.beat, start.division, start.key, duration, defaultBreak_, defaultEx_);
    cancelPlacement();
    submit(tx, -1);
}

QString VisualChartEditorController::durationAt(const Press& gesture, std::optional<double> tail) const
{
    if (!tail) return durationPreset_.isEmpty() ? QString("[%1:1]").arg(gesture.division) : durationPreset_;
    const auto index = nearestGrid(*tail, gesture.division);
    if (index.section < 0) return {};
    const auto endBeat = beatOf(index, gesture.division);
    const auto& section = headSection(map_, gesture.beat);
    const double head = gesture.slot >= 0 ? map_.beatSlots.at(gesture.slot).second
        : section.second + (gesture.beat - section.beat).wholeNotes() * 240.0 / section.bpm;
    const bool ringHold = gesture.note >= 0 ? map_.notes.at(gesture.note).kind == "hold" : tool_ == "hold";
    if (ringHold && (endBeat == gesture.beat || *tail == head))
        return QStringLiteral("[384:1]");
    const double end = *tail <= head ? head : std::max(head, timeOf(index, gesture.division));
    if (gesture.note >= 0 && std::abs(end - map_.notes.at(gesture.note).endSecond) < 1e-8) return {};
    const double seconds = end - head;
    if (seconds <= 1e-8) return QStringLiteral("");
    const auto length = endBeat - gesture.beat;
    if (length.d && length.d <= std::numeric_limits<int>::max() && length.n <= std::numeric_limits<int>::max()
        && std::abs(length.wholeNotes() * 240.0 / section.bpm - seconds) < 1e-8)
        return QString("[%1:%2]").arg(length.d).arg(length.n);
    // Across a tempo change simai measures the full duration at the head BPM.
    return QString("[#%1]").arg(QString::number(seconds, 'g', 16));
}

void VisualChartEditorController::release(int key, const QString& sensor)
{
    finishPress(key, sensor, std::nullopt);
}

void VisualChartEditorController::releaseTail(double targetSecond)
{
    if (press_ && std::isfinite(targetSecond)) finishPress(press_->key, {}, targetSecond);
    else cancelGesture();
}

void VisualChartEditorController::finishPress(int key, const QString& sensor, std::optional<double> tail)
{
    if (!press_) return;
    const auto gesture = *press_;
    press_.reset();
    dragKey_ = 0;
    if (enabled_ && !playbackReadOnly() && gesture.slot == slot_
        && gesture.version == map_.version && gesture.version == liveVersion()) {
        const editor::VisualChartEdit edit{map_, map_.source, gesture.version};
        editor::SimaiTextEditTransaction tx;
        if (gesture.note >= 0) {
            const int selection = gesture.note;
            const auto& note = map_.notes.at(selection);
            if (tail && !note.slideShape.isEmpty()) {
                const auto grid = nearestGrid(*tail, gesture.division);
                if (grid.section >= 0) {
                    const auto travel = slideTravel(map_, gesture.beat, beatOf(grid, gesture.division));
                    if (travel.n > 0 && travel.d > 0 && travel.d <= std::numeric_limits<int>::max()
                        && travel.n <= std::numeric_limits<int>::max()
                        && std::abs(timeOf(grid, gesture.division) - note.endSecond) > 1e-8)
                        tx = edit.resizeSlideDuration(selection, int(travel.d), int(travel.n));
                }
            } else if (!tail && !note.slideShape.isEmpty())
                tx = edit.updateSlideEndpoints(selection, key, note.endKey);
            else if (tail && (note.kind == "hold" || note.kind == "touch_hold")) {
                const auto duration = durationAt(gesture, tail);
                if (!duration.isNull()) tx = note.kind == "hold" ? edit.resizeHold(selection, duration)
                                                               : edit.resizeTouchHold(selection, duration);
            } else if (!tail && !note.touchPad.isEmpty() && !sensor.isEmpty() && sensor != note.touchPad)
                tx = edit.moveTouchSensor(selection, sensor);
            else if (!tail && note.kind == "hold") tx = edit.moveHoldKey(selection, key);
            else if (!tail) tx = edit.moveTapKey(selection, key);
            submit(tx, selection);
        } else if (key == gesture.key && placementKey(key) && (sensor.isEmpty() || sensor == gesture.sensor)) {
            if (tool_ == "tap" && !tail)
                tx = edit.addGridTap(gesture.beat, gesture.division, key, defaultBreak_, defaultEx_);
            else if (tool_ == "hold" || tool_ == "touch_hold") {
                const auto duration = durationAt(gesture, tail);
                if (!duration.isNull()) tx = tool_ == "hold"
                    ? edit.addHold(gesture.beat, gesture.division, key, duration, defaultBreak_, defaultEx_)
                    : edit.addTouchHold(gesture.beat, gesture.division, gesture.sensor, duration, defaultFirework_);
            } else if (tool_ == "touch" && !tail)
                tx = edit.addTouch(gesture.beat, gesture.division, gesture.sensor, defaultFirework_);
            // A new subdivision has no slot ID until the updated chart is parsed.
            // Restore by beat just as for a two-click hold or slide.
            submit(tx, -1, gesture.beat);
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

void VisualChartEditorController::removeSelectedSlideGroup()
{
    if (press_ || !inSlot(selected_) || map_.notes.at(selected_).slideShape.isEmpty()) return;
    const editor::VisualChartEdit edit{map_, map_.source, liveVersion()};
    submit(edit.removeSelection({selected_}), -1);
}

void VisualChartEditorController::removeSelected()
{
    if (press_) return;
    if (!boxNotes_.isEmpty()) {
        submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.removeSelection(boxNotes_), -1);
        return;
    }
    if (!inSlot(selected_)) return;
    const auto* difficulty = workspace_.document().difficulty(map_.version.difficultyId);
    if (!difficulty) return;
    const editor::VisualChartEdit edit{map_, difficulty->chart, liveVersion()};
    const auto& note = map_.notes.at(selected_);
    if (!note.touchPad.isEmpty()) submit(edit.removeTouch(selected_), -1);
    else if (!note.slideShape.isEmpty())
        submit(edit.removeSlide(selected_), note.branchCount > 1 ? std::min(selected_, note.groupFirst + note.branchCount - 2) : -1, {}, 0);
    else if (note.kind == "hold") submit(edit.removeHold(selected_), -1);
    else submit(edit.removeTap(selected_), -1);
}

void VisualChartEditorController::toggleModifier(const QString& modifier)
{
    if (playbackReadOnly() || !enabled_ || press_ || !mapReady() || map_.version != liveVersion()
        || (modifier != "b" && modifier != "x" && modifier != "f" && modifier != "trackBreak")) return;
    if (!inSlot(selected_)) {
        if (modifier == "trackBreak") {
            if (tool_ != "slide") return;
            defaultSlideBreak_ = !defaultSlideBreak_;
            emit defaultsChanged();
            return;
        }
        if (tool_.startsWith("touch") != (modifier == "f")) return;
        bool& value = modifier == "f" ? defaultFirework_ : modifier == "b" ? defaultBreak_ : defaultEx_;
        value = !value;
        emit defaultsChanged();
        return;
    }
    const auto* difficulty = workspace_.document().difficulty(map_.version.difficultyId);
    if (!difficulty) return;
    const editor::VisualChartEdit edit{map_, difficulty->chart, liveVersion()};
    if (!map_.notes.at(selected_).slideShape.isEmpty()) {
        submit(edit.toggleSlideModifiers(selected_, modifier), selected_);
    } else if (modifier == "f") submit(edit.toggleTouchFireworks(selected_), selected_);
    else if (map_.notes.at(selected_).kind == "hold") submit(edit.toggleHoldModifier(selected_, modifier.front()), selected_);
    else submit(edit.toggleTapModifier(selected_, modifier.front()), selected_);
}

bool VisualChartEditorController::transformSelected(const QString& action)
{
    using Op = chart_transform::ChartTransformOp;
    static const QHash<QString, Op> actions{{"mirror_lr", Op::MirrorLeftRight}, {"mirror_ud", Op::MirrorUpDown},
                                           {"rotate_180", Op::Rotate180},
                                           {"rotate_cw_45", Op::Rotate45Clockwise}, {"rotate_ccw_45", Op::Rotate45CounterClockwise}};
    const auto op = actions.constFind(action);
    if (!enabled_ || playbackReadOnly() || press_ || pending_ || pastePending() || op == actions.cend()) return false;
    const bool box = !boxNotes_.isEmpty();
    if (!box && (!inSlot(selected_) || !map_.notes.at(selected_).editable)) return false;
    const auto ids = box ? boxNotes_ : QList<int>{selected_};
    return submit(editor::VisualChartEdit{map_, map_.source, liveVersion()}.transformSelection(ids, op.value()),
                  box ? -1 : selected_, {}, box ? 0 : segment_, box);
}

bool VisualChartEditorController::submit(const editor::SimaiTextEditTransaction& transaction, int nextSelection,
                                          std::optional<simai::ChartBeat> appendedBeat, int nextSegment, bool restoreBox)
{
    if (playbackReadOnly() || !transaction.hasEdit) return false;
    // The bridge commits synchronously. The workspace change clears the old
    // gesture immediately, then parseReady may restore this one selected item.
    const auto version = map_.version;
    auto next = version;
    ++next.revision;
    if (nextSelection >= 0 || appendedBeat || restoreBox)
        restore_ = Selection{next, slot_, nextSelection, appendedBeat, nextSegment < 0 ? segment_ : nextSegment,
                             restoreBox ? boxNotes_ : QList<int>{}, selectionPinned_ || appendedBeat.has_value()};
    emit transactionRequested(version, transaction);
    const bool committed = liveVersion() == next;
    if (!committed) restore_.reset();
    return committed;
}

void VisualChartEditorController::requestHistory(bool redo)
{
    if (!enabled_ || playbackReadOnly()) return;
    const bool cancelOnly = !redo && (paste_ || pending_ || press_);
    cancelPlacement();
    cancelGesture();
    if (!cancelOnly) emit historyRequested(redo);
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

QString VisualChartEditorController::sensorAt(QRectF field, QPointF point) const
{
    if (field.width() <= 0 || !field.contains(point)) return {};
    return scene::touchPadTokenAtLogicalPoint((point - field.topLeft()) * (scene::kLogicalCanvasSize / field.width()));
}

double VisualChartEditorController::sensorRadius(QRectF field, const QString& pad) const
{
    return scene::mapLogicalLengthToRect(pad == "C" ? scene::kTouchPadCenterHitRadiusLogical
                                                    : scene::kTouchPadHitRadiusLogical, field);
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
