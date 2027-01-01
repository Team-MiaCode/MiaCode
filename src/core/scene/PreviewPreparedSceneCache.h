#pragma once

#include <QBitArray>
#include <QVector>

#include "core/analysis/MuriTypes.h"
#include "core/scene/PreviewChartReviewLayerState.h"
#include "core/scene/PreviewFrameState.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace miacode::preview::scene {

struct PreviewPreparedSceneCacheKey {
    quint64 sceneContentRevision = 0;
    quint64 storageGeneration = 0;
    double tapFlowSpeed = 0.0;
    double touchFlowSpeed = 0.0;
    RenderMode renderMode = RenderMode::Native;
    bool showSlideTracks = true;
    bool showJudgeMarkers = false;
    bool showTouchTrail = false;
    bool slideEarlierSecondAndTextOnTop = miacode::preview_gameplay::kPreviewSlideEarlierSecondAndTextOnTop;
    PreviewTapJudgeTextDistance tapJudgeTextDistance = PreviewTapJudgeTextDistance::Inner;
    bool showChartReviewSlideJudgeOverlay = false;
    bool showChartReviewTapJudgeOverlay = false;
    bool showChartReviewBreakJudgeOverlay = false;
    bool showChartReviewTouchJudgeOverlay = false;

    bool operator==(const PreviewPreparedSceneCacheKey& other) const
    {
        return sceneContentRevision == other.sceneContentRevision
            && storageGeneration == other.storageGeneration
            && qFuzzyCompare(tapFlowSpeed + 1.0, other.tapFlowSpeed + 1.0)
            && qFuzzyCompare(touchFlowSpeed + 1.0, other.touchFlowSpeed + 1.0)
            && renderMode == other.renderMode
            && showJudgeMarkers == other.showJudgeMarkers
            && showTouchTrail == other.showTouchTrail
            && showSlideTracks == other.showSlideTracks
            && slideEarlierSecondAndTextOnTop == other.slideEarlierSecondAndTextOnTop
            && tapJudgeTextDistance == other.tapJudgeTextDistance
            && showChartReviewSlideJudgeOverlay == other.showChartReviewSlideJudgeOverlay
            && showChartReviewTapJudgeOverlay == other.showChartReviewTapJudgeOverlay
            && showChartReviewBreakJudgeOverlay == other.showChartReviewBreakJudgeOverlay
            && showChartReviewTouchJudgeOverlay == other.showChartReviewTouchJudgeOverlay;
    }
};

struct PreviewPreparedIntervalBlock {
    int firstIndex = 0;
    int endIndex = 0;
    double activeStart = 0.0;
    double activeEnd = 0.0;
};

struct PreviewPreparedMarkerEntry {
    int markerIndex = -1;
    double activeStart = 0.0;
    double activeEnd = 0.0;
    int headRepresentativeMarkerIndex = -1;
};

struct PreviewPreparedChartReviewEntry {
    PreviewChartReviewPreparedEvent event;
    double activeStart = 0.0;
    double activeEnd = 0.0;
};

struct PreviewPreparedMaimuriDxJudgeEntry {
    MuriJudgeSpriteEvent event;
    QVector<int> markerIndices;
    double activeStart = 0.0;
    double activeEnd = 0.0;
};

template <typename EntryT>
struct PreviewPreparedLayerWindow {
    QVector<EntryT> entries;
    QVector<int> activationOrder;
    QVector<int> deactivationOrder;
    QVector<int> drawOrder;
    QVector<int> drawOrderRanks;

    // A binary tree over consecutive blocks of activationOrder. A long hold
    // keeps its own block live without forcing a seek to scan the whole song.
    static constexpr int kBlockSize = 32;
    QVector<double> blockMaxEnds;

    void clear()
    {
        entries.clear();
        activationOrder.clear();
        deactivationOrder.clear();
        drawOrder.clear();
        drawOrderRanks.clear();
        blockMaxEnds.clear();
    }
};

struct PreviewLayerWindowCursor {
    bool valid = false;
    double lastPlayhead = 0.0;
    int nextActivationIndex = 0;
    int nextDeactivationIndex = 0;
    QVector<int> activePreparedIndices;
    QBitArray activePreparedMembership;

    void reset(bool releaseStorage = false)
    {
        if (releaseStorage) {
            *this = PreviewLayerWindowCursor();
            return;
        }
        valid = false;
        lastPlayhead = 0.0;
        nextActivationIndex = 0;
        nextDeactivationIndex = 0;
        activePreparedIndices.clear();
        activePreparedMembership.clear();
    }
};

class PreviewPreparedSceneCache
{
public:
    bool sync(const PreviewFrameState& state);
    void reset();

    const PreviewPreparedSceneCacheKey& key() const { return key_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& guideLayer() const { return guideLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& headLayer() const { return headLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& slideLikeLayer() const { return slideLikeLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& judgeEffectLayer() const { return judgeEffectLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& judgeFireworkLayer() const { return judgeFireworkLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& touchLayer() const { return touchLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& touchJudgeLayer() const { return touchJudgeLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& touchHoldLayer() const { return touchHoldLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedChartReviewEntry>& chartReviewLayer() const { return chartReviewLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedMaimuriDxJudgeEntry>& maimuriDxJudgeLayer() const { return maimuriDxJudgeLayer_; }

    const PreviewPreparedLayerWindow<PreviewPreparedIntervalBlock>& muriPadLayer() const { return muriPadLayer_; }
    const PreviewPreparedLayerWindow<PreviewPreparedIntervalBlock>& muriActionLayer() const { return muriActionLayer_; }

    void collectMuriPadIndices(const PreviewFrameState& state,
        const QVector<int>& activeBlocks, QVector<int>* indices) const;
    void collectMuriActionIndices(const PreviewFrameState& state,
        const QVector<int>& activeBlocks, QVector<int>* indices) const;

    void collectMarkers(
        const QVector<TimelineNoteMarker>& sourceMarkers,
        const PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry>& layer,
        const QVector<int>& activePreparedIndices,
        QVector<TimelineNoteMarker>* outMarkers,
        QVector<int>* outMarkerIndices = nullptr
    ) const;

    void collectChartReviewEvents(
        const QVector<int>& activePreparedIndices,
        PreviewChartReviewPreparedEvents* outEvents
    ) const;

    void collectMaimuriDxJudgeData(
        const QVector<int>& activePreparedIndices,
        QVector<MuriJudgeSpriteEvent>* outEvents,
        QVector<int>* outMarkerIndices
    ) const;

private:
    void rebuild(const PreviewFrameState& state);

    PreviewPreparedSceneCacheKey key_;
    PreviewPreparedLayerWindow<PreviewPreparedIntervalBlock> muriPadLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedIntervalBlock> muriActionLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> guideLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> headLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> slideLikeLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> judgeEffectLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> judgeFireworkLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> touchLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> touchJudgeLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> touchHoldLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedChartReviewEntry> chartReviewLayer_;
    PreviewPreparedLayerWindow<PreviewPreparedMaimuriDxJudgeEntry> maimuriDxJudgeLayer_;
};

template <typename EntryT>
inline void finalizePreparedLayerWindow(PreviewPreparedLayerWindow<EntryT>* layer)
{
    Q_ASSERT(layer != nullptr);

    layer->activationOrder.resize(layer->entries.size());
    layer->deactivationOrder.resize(layer->entries.size());
    for (int index = 0; index < layer->entries.size(); ++index) {
        layer->activationOrder[index] = index;
        layer->deactivationOrder[index] = index;
    }

    const auto sortByTime = [&entries = layer->entries](QVector<int>& order, auto field) {
        const auto earlier = [&entries, field](int a, int b) {
            return entries.at(a).*field < entries.at(b).*field;
        };
        if (!std::is_sorted(order.cbegin(), order.cend(), earlier)) {
            std::stable_sort(order.begin(), order.end(), earlier);
        }
    };
    sortByTime(layer->activationOrder, &EntryT::activeStart);
    sortByTime(layer->deactivationOrder, &EntryT::activeEnd);

    constexpr int blockSize = PreviewPreparedLayerWindow<EntryT>::kBlockSize;
    layer->blockMaxEnds.clear();
    if (layer->entries.size() <= blockSize) return;
    const qsizetype blocks = (layer->entries.size() + blockSize - 1) / blockSize;
    int leaves = 1;
    while (leaves < blocks) leaves *= 2;
    layer->blockMaxEnds.fill(-std::numeric_limits<double>::infinity(), 2 * leaves);
    auto* ends = layer->blockMaxEnds.data();
    for (int i = 0; i < layer->activationOrder.size(); ++i) {
        double& end = ends[leaves + i / blockSize];
        end = std::max(end, layer->entries.at(layer->activationOrder.at(i)).activeEnd);
    }
    for (int i = leaves - 1; i > 0; --i) {
        ends[i] = std::max(ends[2 * i], ends[2 * i + 1]);
    }
}

template <typename EntryT>
inline void syncPreviewLayerWindowCursor(
    const PreviewPreparedLayerWindow<EntryT>& layer,
    double playheadSeconds,
    PreviewLayerWindowCursor* cursor
)
{
    Q_ASSERT(cursor != nullptr);

    // NaN fails every comparison below, so the forward walk would drain both
    // indices to the end of the layer and leave a valid cursor that no later
    // forward playhead can reactivate. Invalidate instead: the next finite
    // playhead rebuilds the active set from scratch.
    if (!std::isfinite(playheadSeconds)) {
        cursor->reset();
        return;
    }

    constexpr double kEpsilon = 1e-6;
    const auto resetForTime = [&layer, &cursor, playheadSeconds]() {
        cursor->activePreparedIndices.clear();
        cursor->activePreparedMembership.fill(false, layer.entries.size());
        const double activationTarget = playheadSeconds + kEpsilon;
        const int startedCount = static_cast<int>(std::upper_bound(
            layer.activationOrder.begin(),
            layer.activationOrder.end(),
            activationTarget,
            [&layer](double value, int preparedIndex) {
                return value < layer.entries[preparedIndex].activeStart;
            }) - layer.activationOrder.begin());
        // An entry on the inclusive end boundary is still visible. Its
        // deactivation must remain queued for the next forward frame.
        const int endedCount = static_cast<int>(std::lower_bound(
            layer.deactivationOrder.begin(),
            layer.deactivationOrder.end(),
            playheadSeconds,
            [&layer](int preparedIndex, double value) {
                return layer.entries[preparedIndex].activeEnd + kEpsilon < value;
            }) - layer.deactivationOrder.begin());
        cursor->nextActivationIndex = startedCount;
        cursor->nextDeactivationIndex = endedCount;
        constexpr int blockSize = PreviewPreparedLayerWindow<EntryT>::kBlockSize;
        const auto collectRange = [&](int first, int last) {
            for (int i = first; i < last; ++i) {
                const int preparedIndex = layer.activationOrder[i];
                if (layer.entries[preparedIndex].activeEnd + kEpsilon >= playheadSeconds) {
                    cursor->activePreparedIndices.append(preparedIndex);
                    cursor->activePreparedMembership.setBit(preparedIndex, true);
                }
            }
        };
        if (layer.blockMaxEnds.isEmpty()) {
            collectRange(0, startedCount);
        } else {
            const auto visit = [&](const auto& self, int node, int first, int blocks) -> void {
                if (first >= startedCount || layer.blockMaxEnds[node] + kEpsilon < playheadSeconds) return;
                if (blocks == 1) {
                    collectRange(first, first + std::min(blockSize, startedCount - first));
                    return;
                }
                self(self, 2 * node, first, blocks / 2);
                self(self, 2 * node + 1, first + (blocks / 2) * blockSize, blocks / 2);
            };
            visit(visit, 1, 0, static_cast<int>(layer.blockMaxEnds.size() / 2));
        }
        std::sort(cursor->activePreparedIndices.begin(), cursor->activePreparedIndices.end());
        cursor->valid = true;
        cursor->lastPlayhead = playheadSeconds;
    };

    if (layer.entries.isEmpty()) {
        cursor->reset();
        cursor->valid = true;
        cursor->lastPlayhead = playheadSeconds;
        return;
    }

    if (!cursor->valid || playheadSeconds < cursor->lastPlayhead) {
        resetForTime();
        return;
    }

    // A large forward seek crosses both starts and ends. Avoid replaying
    // every skipped event, but keep the cheaper incremental path for playback.
    constexpr int seekThreshold = 512;
    const qsizetype probe = qsizetype(cursor->nextActivationIndex) + seekThreshold;
    const qsizetype retireProbe = qsizetype(cursor->nextDeactivationIndex) + seekThreshold;
    if (probe < layer.activationOrder.size() && retireProbe < layer.deactivationOrder.size()
        && layer.entries[layer.activationOrder[probe]].activeStart <= playheadSeconds + kEpsilon
        && layer.entries[layer.deactivationOrder[retireProbe]].activeEnd + kEpsilon < playheadSeconds) {
        resetForTime();
        return;
    }

    bool removed = false;
    while (cursor->nextDeactivationIndex < layer.deactivationOrder.size()) {
        const int preparedIndex = layer.deactivationOrder[cursor->nextDeactivationIndex];
        if (layer.entries[preparedIndex].activeEnd + kEpsilon >= playheadSeconds) break;
        removed |= cursor->activePreparedMembership.testBit(preparedIndex);
        cursor->activePreparedMembership.setBit(preparedIndex, false);
        ++cursor->nextDeactivationIndex;
    }
    // Retiring a dense group compacts storage once instead of shifting it per note.
    if (removed) {
        auto& active = cursor->activePreparedIndices;
        active.erase(std::remove_if(active.begin(), active.end(), [&cursor](int index) {
            return !cursor->activePreparedMembership.testBit(index);
        }), active.end());
    }
    const int existingCount = cursor->activePreparedIndices.size();
    while (cursor->nextActivationIndex < layer.activationOrder.size()) {
        const int preparedIndex = layer.activationOrder[cursor->nextActivationIndex];
        if (layer.entries[preparedIndex].activeStart > playheadSeconds + kEpsilon) {
            break;
        }
        if (layer.entries[preparedIndex].activeEnd + kEpsilon >= playheadSeconds) {
            cursor->activePreparedMembership.setBit(preparedIndex, true);
            cursor->activePreparedIndices.append(preparedIndex);
        }
        ++cursor->nextActivationIndex;
    }
    if (cursor->activePreparedIndices.size() > existingCount) {
        auto& active = cursor->activePreparedIndices;
        std::sort(active.begin() + existingCount, active.end());
        std::inplace_merge(active.begin(), active.begin() + existingCount, active.end());
    }
    cursor->valid = true;
    cursor->lastPlayhead = playheadSeconds;
}

}  // namespace miacode::preview::scene
