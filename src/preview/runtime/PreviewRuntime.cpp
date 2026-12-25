#include "preview/runtime/PreviewRuntime.h"
#include "common/quick/WindowPresentation.h"
#include "core/scene/PreviewFireworkWarmupPolicy.h"
#include "core/scene/TouchPadAuthoringState.h"

#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/Mmcss.h"
#include "core/video/AssetPaths.h"
#include "core/video/PreviewGameplayConfig.h"
#include "core/video/PreviewVideoGeometryConfig.h"
#include "preview/quick_scene/PreviewTextureRepository.h"

#include <QDateTime>
#ifdef HAVE_QT_MULTIMEDIA
#include <QVideoFrame>
#endif
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointF>
#include <QQuickWindow>
#include <QScreen>
#include <QTextStream>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr int kPreviewIntervalWindowSize = 120;

double averageOrZero(double total, qint64 count)
{
    return count > 0 ? total / static_cast<double>(count) : 0.0;
}

double fpsFromAverageMs(double averageMs)
{
    return averageMs > 1e-6 ? 1000.0 / averageMs : 0.0;
}

QString pointerHex(const void* pointer)
{
    return QStringLiteral("0x%1").arg(reinterpret_cast<quintptr>(pointer), 0, 16);
}

QString logTextPreview(QString text)
{
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\t'), QLatin1Char(' '));
    text.replace(QLatin1Char('"'), QLatin1Char('\''));
    constexpr int kMaxPreviewChars = 96;
    if (text.size() > kMaxPreviewChars) {
        text = text.left(kMaxPreviewChars) + QStringLiteral("...");
    }
    return text;
}

void appendHudStateDiagLine(const QString& action, const QString& detail = QString())
{
    if (!miacode::debug_options::previewHudPaintDiagnosticsEnabled()) {
        return;
    }
    QString payload = QStringLiteral("action=%1").arg(action);
    if (!detail.trimmed().isEmpty()) {
        payload += QStringLiteral(" ") + detail.trimmed();
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("preview/hud_state"),
        payload,
        /*force=*/true);
    miacode::debug_log::flushAsyncLogWriter(100);
}

double rollingAverageMs(const QVector<double>& samples, int count)
{
    if (count <= 0) {
        return 0.0;
    }
    double sumMs = 0.0;
    for (int index = 0; index < count; ++index) {
        sumMs += samples.at(index);
    }
    return sumMs / static_cast<double>(count);
}

double rollingMaxMs(const QVector<double>& samples, int count)
{
    double maxMs = 0.0;
    for (int index = 0; index < count; ++index) {
        maxMs = qMax(maxMs, samples.at(index));
    }
    return maxMs;
}

constexpr qint64 kNonFinitePlayheadLogIntervalMs = 5000;

struct PlaybackScopeAccumulator {
    bool active = false;
    double* sumMs = nullptr;
    double* maxMs = nullptr;
    qint64* sampleCount = nullptr;
};

void recordIntervalSample(
    QElapsedTimer& timer,
    qint64& lastSampleNs,
    QVector<double>& samplesMs,
    int& writeIndex,
    int& sampleCount,
    double& sessionSumMs,
    double& sessionMaxMs,
    qint64& sessionSampleCount,
    const PlaybackScopeAccumulator& playbackScope = PlaybackScopeAccumulator{})
{
    if (!timer.isValid()) {
        timer.start();
        lastSampleNs = 0;
        return;
    }

    const qint64 nowNs = timer.nsecsElapsed();
    if (lastSampleNs >= 0) {
        const qint64 intervalNs = nowNs - lastSampleNs;
        if (intervalNs > 0) {
            const double intervalMs = static_cast<double>(intervalNs) / 1000000.0;
            if (!samplesMs.isEmpty()) {
                samplesMs[writeIndex] = intervalMs;
                writeIndex = (writeIndex + 1) % samplesMs.size();
                sampleCount = qMin(sampleCount + 1, samplesMs.size());
            }
            sessionSumMs += intervalMs;
            sessionMaxMs = qMax(sessionMaxMs, intervalMs);
            sessionSampleCount += 1;
            if (playbackScope.active
                && playbackScope.sumMs != nullptr
                && playbackScope.maxMs != nullptr
                && playbackScope.sampleCount != nullptr) {
                *playbackScope.sumMs += intervalMs;
                *playbackScope.maxMs = qMax(*playbackScope.maxMs, intervalMs);
                *playbackScope.sampleCount += 1;
            }
        }
    }
    lastSampleNs = nowNs;
}

PreviewRuntimeLayerProfileAggregate& ensureLayerProfileAggregate(
    QVector<PreviewRuntimeLayerProfileAggregate>* aggregates,
    const QString& name)
{
    Q_ASSERT(aggregates != nullptr);

    for (PreviewRuntimeLayerProfileAggregate& aggregate : *aggregates) {
        if (aggregate.name == name) {
            return aggregate;
        }
    }

    aggregates->append(PreviewRuntimeLayerProfileAggregate{name});
    return aggregates->last();
}

}  // namespace

PreviewRuntime::PreviewRuntime(QObject* parent)
    : QObject(parent)
{
    assets_ = new miacode::preview::runtime::PreviewSceneAssetRepository(this);
    refreshAssetStateFromRepository();
    presentedFrameIntervalsMs_.resize(kPreviewIntervalWindowSize);
    presentedFrameIntervalsMs_.fill(0.0);
    tickIntervalsMs_.resize(kPreviewIntervalWindowSize);
    tickIntervalsMs_.fill(0.0);
    updateRequestIntervalsMs_.resize(kPreviewIntervalWindowSize);
    updateRequestIntervalsMs_.fill(0.0);
    debugMetricsRefreshTimer_ = new QTimer(this);
    debugMetricsRefreshTimer_->setInterval(250);
    connect(debugMetricsRefreshTimer_, &QTimer::timeout, this, [this]() {
        refreshRenderMetricsSnapshot(/*emitHudIfChanged=*/true);
    });
    publishFrameStateSnapshot();
    connect(assets_, &miacode::preview::runtime::PreviewSceneAssetRepository::assetsChanged, this, [this]() {
        refreshAssetStateFromRepository();
        // Assets (incl. the firework colour ball) just became available —
        // arm the one-shot firework PSO/texture warm-up. No-op if already
        // armed/done or if the assets still aren't ready.
        armFireworkPsoWarmupIfReady();
        update();
    });
}

PreviewRuntime::~PreviewRuntime()
{
    QElapsedTimer totalTimer;
    totalTimer.start();
    qint64 profilingWriteElapsedMs = 0;
    const bool profilingWasDirty = profilingSummaryDirty_;
    if (profilingSummaryDirty_) {
        QElapsedTimer profilingWriteTimer;
        profilingWriteTimer.start();
        writeProfilingSummaryToFile();
        profilingWriteElapsedMs = profilingWriteTimer.elapsed();
    }
    miacode::debug_log::appendTimingLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("app_shutdown/preview_runtime"),
        QStringLiteral("destructor"),
        totalTimer.elapsed(),
        QStringLiteral("profiling_summary_dirty=%1 profiling_write_ms=%2")
            .arg(profilingWasDirty ? 1 : 0)
            .arg(profilingWriteElapsedMs)
    );
}

std::shared_ptr<const miacode::preview::scene::PreviewFrameState> PreviewRuntime::frameStateSnapshot() const
{
    return std::atomic_load_explicit(&publishedFrameState_, std::memory_order_acquire);
}

std::shared_ptr<const miacode::preview::scene::PreviewFrameState> PreviewRuntime::sceneFrameStateSnapshot() const
{
    return std::atomic_load_explicit(&publishedSceneFrameState_, std::memory_order_acquire);
}

void PreviewRuntime::publishFrameStateSnapshot(bool sceneFrameChanged)
{
    auto snapshot =
        std::make_shared<miacode::preview::scene::PreviewFrameState>(frameState_);
    miacode::preview::scene::refreshPreviewFrameStateHudStatsSnapshot(*snapshot);
    std::shared_ptr<const miacode::preview::scene::PreviewFrameState> publishedSnapshot =
        std::move(snapshot);
    if (sceneFrameChanged) {
        std::atomic_store_explicit(&publishedSceneFrameState_, publishedSnapshot, std::memory_order_release);
    }
    std::atomic_store_explicit(
        &publishedFrameState_,
        std::move(publishedSnapshot),
        std::memory_order_release);
}

void PreviewRuntime::setVisibleHostWindow(QQuickWindow* window)
{
    if (visibleHostWindow_ == window) {
        return;
    }
    if (auto presentation = miacode::quick::windowPresentation(visibleHostWindow_)) {
        presentation->setFrameRateRequest(this, 0.0);
    }
    visibleHostWindow_ = window;
    disconnect(hostScreenConnection_);
    if (window != nullptr) {
        hostScreenConnection_ = connect(window, &QWindow::screenChanged, this,
                                        &PreviewRuntime::bindVisibleHostScreen);
        if (!fireworkWarmupByWindow_.contains(window)) {
            fireworkWarmupByWindow_.insert(window, false);
            connect(window, &QObject::destroyed, this, [this, window] {
                fireworkWarmupByWindow_.remove(window);
            });
            connect(window, &QQuickWindow::sceneGraphInvalidated, this,
                    [this, host = QPointer<QQuickWindow>(window)] {
                if (host.isNull())
                    return;
                fireworkWarmupByWindow_.insert(host.data(), false);
                if (visibleHostWindow_ == host)
                    resetFireworkWarmupForVisibleHost();
            }, Qt::QueuedConnection);
        }
    }
    bindVisibleHostScreen();
    refreshWindowFrameRateRequest();
    resetFireworkWarmupForVisibleHost();
}

void PreviewRuntime::bindVisibleHostScreen()
{
    disconnect(hostRefreshRateConnection_);
    QScreen* screen = visibleHostWindow_ != nullptr ? visibleHostWindow_->screen() : nullptr;
    if (screen != nullptr) {
        hostRefreshRateConnection_ = connect(screen, &QScreen::refreshRateChanged, this,
                                              &PreviewRuntime::visibleHostRefreshRateChanged);
    }
    emit visibleHostRefreshRateChanged();
}

void PreviewRuntime::resetFireworkWarmupForVisibleHost()
{
    if (fireworkWarmupArmed_ && !fireworkWarmupDone_) {
        removeFireworkWarmupMarkers();
        frameState_.sceneContentRevision += 1;
    }
    fireworkWarmupArmed_ = false;
    fireworkWarmupDone_ = fireworkWarmupByWindow_.value(visibleHostWindow_.data());
    if (visibleHostWindow_ != nullptr) {
        armFireworkPsoWarmupIfReady();
        update();
    }
}

void PreviewRuntime::noteV2UiSceneRootBound(quint64 instanceId, bool visible)
{
    v2UiSceneRootVisibility_.insert(instanceId, visible);
}

void PreviewRuntime::noteV2UiSceneRootUnbound(quint64 instanceId)
{
    v2UiSceneRootVisibility_.remove(instanceId);
}

void PreviewRuntime::noteV2UiSceneRootVisibility(quint64 instanceId, bool visible)
{
    if (!v2UiSceneRootVisibility_.contains(instanceId)) {
        return;
    }
    v2UiSceneRootVisibility_.insert(instanceId, visible);
}

void PreviewRuntime::noteV2UiSceneRootFrameStateDispatch(bool visible)
{
    if (!activePlaybackProfiling_) {
        return;
    }
    ++v2UiSceneRootDispatchCount_;
    if (visible) {
        ++v2UiSceneRootVisibleDispatchCount_;
    } else {
        ++v2UiSceneRootHiddenDispatchCount_;
    }
}

void PreviewRuntime::clearVisibleHostWindow(QQuickWindow* window)
{
    if (visibleHostWindow_ != window) {
        return;
    }
    if (auto presentation = miacode::quick::windowPresentation(visibleHostWindow_)) {
        presentation->setFrameRateRequest(this, 0.0);
    }
    disconnect(hostScreenConnection_);
    disconnect(hostRefreshRateConnection_);
    visibleHostWindow_.clear();
}

void PreviewRuntime::notifyVisibleFramePresented()
{
    handlePresentedFrame();
}

void PreviewRuntime::recordRenderedFrameSwaps(const QVector<qint64>& swapTimestampsNs)
{
    for (const qint64 swapNs : swapTimestampsNs) {
        renderFpsMonitor_.record(swapNs);
    }
    refreshRenderMetricsSnapshot(/*emitHudIfChanged=*/frameState_.render.showDebugInfo);
}

void PreviewRuntime::markRenderFpsDiscontinuity()
{
    renderFpsMonitor_.markDiscontinuity();
    refreshRenderMetricsSnapshot(/*emitHudIfChanged=*/frameState_.render.showDebugInfo);
}

void PreviewRuntime::syncDebugMetricsRefreshTimer()
{
    if (debugMetricsRefreshTimer_ == nullptr) {
        return;
    }
    if (frameState_.render.showDebugInfo) {
        if (!debugMetricsRefreshTimer_->isActive()) {
            debugMetricsRefreshTimer_->start();
        }
    } else {
        debugMetricsRefreshTimer_->stop();
    }
}

void PreviewRuntime::refreshRenderMetricsSnapshot(bool emitHudIfChanged)
{
    const auto metrics = renderFpsMonitor_.snapshot(
        miacode::preview::scene::PreviewFrameRateMonitor::steadyNowNs());
    const auto& prev = frameState_.renderMetrics;
    const bool changed =
        prev.active != metrics.active
        || qAbs(prev.fps - metrics.fps) >= 0.05
        || qAbs(prev.avgFrameMs - metrics.avgFrameMs) >= 0.05
        || qAbs(prev.maxFrameMs - metrics.maxFrameMs) >= 0.5
        || qAbs(prev.low1Fps - metrics.low1Fps) >= 0.05;
    frameState_.renderMetrics = metrics;
    frameState_.fpsDisplay = metrics.fps;
    if (emitHudIfChanged && changed) {
        publishFrameStateSnapshot(/*sceneFrameChanged=*/false);
        emit hudMetricsChanged();
    }
}

QQuickWindow* PreviewRuntime::visibleHostWindow() const
{
    return visibleHostWindow_.data();
}

void PreviewRuntime::requestActivate()
{
    if (visibleHostWindow_ != nullptr) {
        visibleHostWindow_->requestActivate();
    }
}

void PreviewRuntime::update()
{
    requestFrameUpdate(true);
}

void PreviewRuntime::requestFramePresentation(bool forceWindowUpdate)
{
    requestFrameUpdate(false, forceWindowUpdate);
}

void PreviewRuntime::requestFrameUpdate(bool sceneFrameChanged, bool forceWindowUpdate)
{
    updateRequestCountTotal_ += 1;
    frameState_.updateRequestCount = updateRequestCountTotal_;
    PlaybackScopeAccumulator playbackScope;
    playbackScope.active = activePlaybackProfiling_;
    playbackScope.sumMs = &playbackUpdateRequestIntervalSumMs_;
    playbackScope.maxMs = &playbackUpdateRequestIntervalMaxMs_;
    playbackScope.sampleCount = &playbackUpdateRequestIntervalSampleCount_;
    recordIntervalSample(
        updateRequestTimer_,
        lastUpdateRequestNs_,
        updateRequestIntervalsMs_,
        updateRequestIntervalWriteIndex_,
        updateRequestIntervalCount_,
        updateRequestIntervalSumMs_,
        updateRequestIntervalMaxMs_,
        updateRequestIntervalSampleCount_,
        playbackScope
    );
    pendingPresentedStatsRefresh_ = true;
    publishFrameStateSnapshot(sceneFrameChanged);
    emit frameStateChanged();
    if (visibleHostWindow_ != nullptr) {
        if (forceWindowUpdate) {
            visibleHostWindow_->update();
        } else {
            visibleHostWindow_->requestUpdate();
        }
    }
}

void PreviewRuntime::setStageMediaAvailable(bool hasMedia)
{
    if (assets_ != nullptr) {
        assets_->setStageMediaAvailable(hasMedia);
    }
    frameState_.media.stageMediaAvailable = hasMedia;
    update();
}

void PreviewRuntime::setStageMediaPresentationMode(
    miacode::preview::scene::PreviewStageMediaPresentationMode mode,
    bool requestUpdate)
{
    if (frameState_.media.presentationMode == mode) {
        return;
    }
    frameState_.media.presentationMode = mode;
    if (requestUpdate) {
        update();
    } else {
        publishFrameStateSnapshot();
    }
}

void PreviewRuntime::setExternalStageMediaState(const ExternalStageMediaState& state, bool requestUpdate)
{
    frameState_.media.externalMediaType = state.mediaType;
    frameState_.media.externalVideoPlaybackActive = state.videoPlaybackActive;
    frameState_.media.externalPlaybackSecond = qMax(0.0, state.playbackSecond);
    frameState_.media.externalClockDeltaSeconds = state.clockDeltaSeconds;
    frameState_.media.externalVideoFrameAgeMs = state.videoFrameAgeMs;
    frameState_.media.externalVideoFrameStalled = state.videoFrameStalled;
    externalStageMediaSeparateSurfaceActive_ = state.separateSurfaceActive;
    externalStageMediaHasResolvedMedia_ = state.hasResolvedMedia;
    externalStageMediaHasVideoMedia_ = state.hasVideoMedia;
    externalStageMediaMediaTypeName_ = state.mediaTypeName.trimmed().isEmpty()
        ? QStringLiteral("none")
        : state.mediaTypeName.trimmed();
    frameState_.media.externalVideoFrameCountTotal = qMax<qint64>(0, state.videoFrameCountTotal);
    frameState_.media.externalVideoFrameRate = qMax(0.0, state.videoFrameRate);
    frameState_.media.externalVideoFrameIntervalAvgMs = qMax(0.0, state.videoFrameIntervalAvgMs);
    frameState_.media.externalVideoFrameIntervalMaxMs = qMax(0.0, state.videoFrameIntervalMaxMs);
    frameState_.media.externalVideoFrameStallCount = qMax<qint64>(0, state.videoFrameStallCount);
    frameState_.media.externalVideoDecodeDesc = state.videoDecodeDesc;
    if (requestUpdate) {
        update();
    } else {
        publishFrameStateSnapshot(/*sceneFrameChanged=*/false);
        if (frameState_.render.showDebugInfo) {
            emit hudMetricsChanged();
        }
    }
}

void PreviewRuntime::setFramePacingDebugState(
    bool usesDisplayRefreshPacing,
    double targetFps,
    double displayRefreshRate)
{
    const double normalizedTargetFps = qMax(0.0, targetFps);
    const double normalizedDisplayRefreshRate = qMax(0.0, displayRefreshRate);
    const bool changed =
        frameState_.framePacingUsesDisplayRefresh != usesDisplayRefreshPacing
        || qAbs(frameState_.framePacingTargetFps - normalizedTargetFps) > 0.01
        || qAbs(frameState_.displayRefreshRate - normalizedDisplayRefreshRate) > 0.01;
    if (!changed) {
        return;
    }
    frameState_.framePacingUsesDisplayRefresh = usesDisplayRefreshPacing;
    frameState_.framePacingTargetFps = normalizedTargetFps;
    frameState_.displayRefreshRate = normalizedDisplayRefreshRate;
    refreshWindowFrameRateRequest();
    update();
}

void PreviewRuntime::refreshWindowFrameRateRequest()
{
    if (auto presentation = miacode::quick::windowPresentation(visibleHostWindow_)) {
        const double target = frameState_.framePacingTargetFps > 0.0
            ? frameState_.framePacingTargetFps : 60.0;
        presentation->setFrameRateRequest(this, activePlaybackProfiling_ ? target : 0.0);
    }
}

void PreviewRuntime::setPlayheadSeconds(double seconds, bool requestUpdate)
{
    // Keep the last finite playhead: every scene-root cursor and the firework
    // warm-up placement compare against it.
    if (!std::isfinite(seconds)) {
        ++nonFinitePlayheadIgnoredCount_;
        if (!nonFinitePlayheadLogTimer_.isValid()
            || nonFinitePlayheadLogTimer_.elapsed() >= kNonFinitePlayheadLogIntervalMs) {
            nonFinitePlayheadLogTimer_.restart();
            miacode::debug_log::appendLine(
                miacode::debug_log::Channel::Runtime,
                QStringLiteral("preview/runtime"),
                QStringLiteral("action=non_finite_playhead_ignored value=%1 kept=%2 ignored_total=%3")
                    .arg(seconds)
                    .arg(frameState_.playheadSeconds, 0, 'f', 3)
                    .arg(nonFinitePlayheadIgnoredCount_),
                false,
                miacode::debug_log::Level::Warn);
        }
        return;
    }
    frameState_.playheadSeconds = seconds;
    refreshFireworkWarmupForPlayheadChange();
    if (requestUpdate) {
        update();
    } else {
        publishFrameStateSnapshot();
    }
}

void PreviewRuntime::setHudPlayheadSecondsOverride(double seconds, bool requestUpdate)
{
    frameState_.hudPlayheadSecondsOverride = seconds;
    if (requestUpdate) {
        update();
    } else {
        publishFrameStateSnapshot();
    }
}

void PreviewRuntime::clearHudPlayheadSecondsOverride(bool requestUpdate)
{
    frameState_.hudPlayheadSecondsOverride = std::numeric_limits<double>::quiet_NaN();
    if (requestUpdate) {
        update();
    } else {
        publishFrameStateSnapshot();
    }
}

void PreviewRuntime::setIntroOverlayData(
    const QVariantMap& bannerTrack,
    const QVariantMap& bannerTemplate,
    const QUrl& backgroundImage,
    const QUrl& logoImage,
    const QVariantMap& bannerStyle)
{
    introBannerTrack_ = bannerTrack;
    introBannerTemplate_ = bannerTemplate;
    introBackgroundImage_ = backgroundImage;
    introLogoImage_ = logoImage;
    introBannerStyle_ = bannerStyle;
    emit introOverlayDataChanged();
}

void PreviewRuntime::setIntroOverlayFrame(int authoringFrame, bool active, bool requestUpdate)
{
    const int nextFrame = qMax(0, authoringFrame);
    const bool changed = introOverlayFrame_ != nextFrame || introOverlayActive_ != active;
    introOverlayFrame_ = nextFrame;
    introOverlayActive_ = active;
    if (changed) {
        emit introOverlayStateChanged();
    }
    if (requestUpdate) {
        update();
    }
}

void PreviewRuntime::setIntroHidesChart(bool hides)
{
    if (introHidesChart_ == hides) {
        return;
    }
    introHidesChart_ = hides;
    emit introOverlayStateChanged();
}

void PreviewRuntime::setIntroStillFrame(bool still)
{
    if (introStillFrame_ == still) {
        return;
    }
    introStillFrame_ = still;
    emit introOverlayStateChanged();
}

void PreviewRuntime::clearIntroOverlay(bool requestUpdate)
{
    const bool changed = introOverlayActive_ || introOverlayFrame_ != 0 || introHidesChart_;
    introOverlayActive_ = false;
    introOverlayFrame_ = 0;
    introHidesChart_ = false;
    if (changed) {
        emit introOverlayStateChanged();
    }
    if (requestUpdate) {
        update();
    }
}

void PreviewRuntime::setMediaFrame(const QImage& frame)
{
    frameState_.media.mediaFrame = frame;
    frameState_.media.resolvedStageImage = QImage();
    frameState_.media.stageMediaSerial = 0;
    frameState_.media.resolvedStageImageCacheable = false;
    frameState_.media.resolvedStageImageToImageMs = 0.0;
    frameState_.media.videoFrame = {};
    frameState_.media.retainedVideoFallbackFrame = QImage();
    setStageMediaAvailable(!frame.isNull());
}

namespace {

// Wraps a valid frame into the scene's opaque handle; an invalid frame clears it.
miacode::preview::scene::PreviewVideoFrameHandle videoFrameHandle(const QVideoFrame& frame)
{
#ifdef HAVE_QT_MULTIMEDIA
    if (frame.isValid()) {
        return miacode::preview::scene::PreviewVideoFrameHandle(
            std::make_shared<const QVideoFrame>(frame));
    }
#else
    Q_UNUSED(frame);
#endif
    return {};
}

}  // namespace

void PreviewRuntime::setVideoFrame(const QVideoFrame& frame)
{
#ifdef HAVE_QT_MULTIMEDIA
    frameState_.media.videoFrame = videoFrameHandle(frame);
    if (!frame.isValid()) {
        frameState_.media.resolvedStageImage = QImage();
        frameState_.media.resolvedStageImageCacheable = false;
        frameState_.media.resolvedStageImageToImageMs = 0.0;
    }
#else
    Q_UNUSED(frame);
#endif
    publishFrameStateSnapshot();
}

void PreviewRuntime::setResolvedStageVideoFrame(
    const QVideoFrame& frame,
    const QImage& resolvedImage,
    bool cacheable,
    quint64 serial,
    double toImageMs
)
{
    frameState_.media.videoFrame = videoFrameHandle(frame);
    frameState_.media.resolvedStageImage = resolvedImage;
    frameState_.media.resolvedStageImageCacheable = !resolvedImage.isNull() && cacheable;
    frameState_.media.stageMediaSerial = serial;
    frameState_.media.resolvedStageImageToImageMs = !resolvedImage.isNull() ? qMax(0.0, toImageMs) : 0.0;
    update();
}

void PreviewRuntime::setRetainedVideoFallbackFrame(const QImage& frame)
{
    frameState_.media.retainedVideoFallbackFrame = frame;
    update();
}

void PreviewRuntime::setNoteMarkers(const QVector<TimelineNoteMarker>& notes)
{
    frameState_.noteMarkers = notes;
    // Keep the firework warm-up marker alive across marker refreshes until
    // it has actually been presented — otherwise a marker push that lands
    // between arming and the warm-up render would drop it (and updates
    // coalesce, so the synthetic could never reach the GPU).
    if (fireworkWarmupArmed_ && !fireworkWarmupDone_) {
        appendFireworkWarmupMarker();
    }
    frameState_.sceneContentRevision += 1;
    update();
}

void PreviewRuntime::setProgressStatsCache(
    std::shared_ptr<const miacode::preview::scene::PreviewProgressStatsCache> cache
)
{
    const void* oldCache = frameState_.progressStatsCache.get();
    const void* newCache = cache.get();
    frameState_.progressStatsCache = std::move(cache);
    appendHudStateDiagLine(
        QStringLiteral("set_progress_stats_cache"),
        QStringLiteral("runtime=%1 state=%2 old_cache=%3 new_cache=%4")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(pointerHex(oldCache))
            .arg(pointerHex(newCache)));
    update();
}

void PreviewRuntime::setMuriAnalysisReport(const MuriAnalysisReport& report)
{
    // beta5 leak fix: skip the scene-revision bump + repaint when the report's CONTENT is
    // unchanged. Every preview play re-pushes the (usually identical) Muri report; the
    // unconditional sceneContentRevision bump here forced a full PreviewPreparedSceneCache +
    // QSG rebuild per play, churning RHI geometry/material resources that the threaded render
    // loop frees only lazily — the ~4MB/play growth that paged the process to multi-GB on
    // shared-memory (integrated) GPUs. `revision` is a monotonic content id stamped on every
    // fresh analysis (and on reset), so an unchanged re-apply is a true no-op. This is also a
    // correctness win: it removes a redundant full rebuild on every play even after edits.
    // See docs/PREVIEW_FRAMEDROP_DIAGNOSIS_AND_FIX_SPEC_ZH.md.
    if (report.revision == frameState_.muriAnalysisReport.revision) {
        return;
    }
    frameState_.muriAnalysisReport = report;
    frameState_.sceneContentRevision += 1;
    update();
}

void PreviewRuntime::setMuriRenderOptions(const MuriRenderOptions& options)
{
    frameState_.muriRenderOptions = options;
    frameState_.sceneContentRevision += 1;
    update();
}

void PreviewRuntime::setSkinDirectory(const QString& skinDir)
{
    if (assets_ != nullptr) {
        assets_->setSkinDirectory(skinDir);
    }
}

QString PreviewRuntime::skinDirectory() const
{
    if (assets_ == nullptr) {
        return QString();
    }
    return assets_->skinDirectory();
}

void PreviewRuntime::setOutlineVariant(PreviewOutlineVariant variant)
{
    if (assets_ != nullptr) {
        assets_->setOutlineVariant(variant);
    }
}

QUrl PreviewRuntime::outlineSensorLabelMask() const
{
    const auto path = miacode::assets::outlineRegionLabelsOverlayPath();
    if (!QFileInfo::exists(path)) return {};
    return path.startsWith(":/") ? QUrl("qrc" + path) : QUrl::fromLocalFile(path);
}

void PreviewRuntime::setOutlineImagePath(const QString& path)
{
    if (assets_ != nullptr) {
        assets_->setOutlineImagePath(path);
    }
}

void PreviewRuntime::setOutlineSelection(
    PreviewOutlineVariant variant,
    const QString& path,
    miacode::preview::runtime::PreviewOutlineImageMode imageMode)
{
    if (assets_ != nullptr) {
        assets_->setOutlineSelection(variant, path, imageMode);
    }
}

void PreviewRuntime::setBackgroundBrightness(double brightness)
{
    frameState_.render.backgroundBrightnessOuter = qBound(0.0, brightness, 1.0);
    frameState_.render.backgroundBrightnessInner = qBound(0.0, brightness, 1.0);
    update();
}

void PreviewRuntime::setBackgroundBrightnessOuter(double brightness)
{
    frameState_.render.backgroundBrightnessOuter = qBound(0.0, brightness, 1.0);
    update();
}

void PreviewRuntime::setBackgroundBrightnessInner(double brightness)
{
    frameState_.render.backgroundBrightnessInner = qBound(0.0, brightness, 1.0);
    update();
}

void PreviewRuntime::setLayoutSquareScale(double scale)
{
    const double normalized = miacode::preview_video::normalizedLayoutSquareScale(scale);
    if (normalized != layoutSquareScale()) {
        frameState_.render.layoutSquareScale = normalized;
        emit layoutSquareScaleChanged();
    }
    update();
}

void PreviewRuntime::setFireworkStyle(PreviewFireworkStyle style)
{
    if (frameState_.render.fireworkStyle == style) return;
    frameState_.render.fireworkStyle = style;
    for (bool& warmed : fireworkWarmupByWindow_) warmed = false;
    removeFireworkWarmupMarkers();
    fireworkWarmupArmed_ = false;
    fireworkWarmupDone_ = false;
    armFireworkPsoWarmupIfReady();
    update();
}

void PreviewRuntime::setFireworkBrightness(double brightness)
{
    frameState_.render.fireworkBrightness = miacode::preview_video::normalizedFireworkBrightness(brightness);
    update();
}

void PreviewRuntime::setSmoothBrightness(bool smooth)
{
    frameState_.render.smoothBrightness = smooth;
    update();
}

void PreviewRuntime::setBackgroundScaleMode(PreviewBackgroundScaleMode mode)
{
    frameState_.render.backgroundScaleMode = mode;
    update();
}

void PreviewRuntime::setTapFlowSpeed(double flowSpeed)
{
    frameState_.render.tapFlowSpeed = miacode::preview_gameplay::normalizePreviewTimingFlowSpeed(flowSpeed);
    update();
}

void PreviewRuntime::setTouchFlowSpeed(double flowSpeed)
{
    frameState_.render.touchFlowSpeed = miacode::preview_gameplay::normalizePreviewTimingFlowSpeed(flowSpeed);
    update();
}

void PreviewRuntime::setNoteFlowSpeed(double flowSpeed)
{
    const double normalizedFlowSpeed = miacode::preview_gameplay::normalizePreviewTimingFlowSpeed(flowSpeed);
    frameState_.render.tapFlowSpeed = normalizedFlowSpeed;
    frameState_.render.touchFlowSpeed = normalizedFlowSpeed;
    update();
}

void PreviewRuntime::setSlideEarlierSecondAndTextOnTop(bool enabled)
{
    frameState_.render.slideEarlierSecondAndTextOnTop = enabled;
    update();
}

void PreviewRuntime::setTapJudgeTextDistance(PreviewTapJudgeTextDistance distance)
{
    frameState_.render.tapJudgeTextDistance = distance;
    update();
}

void PreviewRuntime::setJudgeEffectStyle(PreviewJudgeEffectStyle style)
{
    frameState_.render.judgeEffectStyle = style;
    update();
}

void PreviewRuntime::setHoveredTouchPad(const QString& pad)
{
    QString hovered = frameState_.hoveredTouchPad;
    QString pressed = frameState_.pressedTouchPad;
    miacode::preview::scene::moveTouchPadAuthoringGesture(&hovered, &pressed, pad);
    if (frameState_.hoveredTouchPad == hovered && frameState_.pressedTouchPad == pressed) {
        return;
    }
    frameState_.hoveredTouchPad = hovered;
    frameState_.pressedTouchPad = pressed;
    update();
}

bool PreviewRuntime::beginTouchPadAuthoringPress(const QString& pad)
{
    if (!frameState_.touchPadAuthoringEnabled
        || !miacode::preview::scene::beginTouchPadAuthoringGesture(
            &frameState_.hoveredTouchPad, &frameState_.pressedTouchPad, pad)) {
        return false;
    }
    update();
    return true;
}

bool PreviewRuntime::finishTouchPadAuthoringPress(const QString& pad, QChar separator)
{
    const QString completed = miacode::preview::scene::finishTouchPadAuthoringGesture(
        &frameState_.hoveredTouchPad, &frameState_.pressedTouchPad, pad);
    update();
    if (completed.isEmpty()) {
        return false;
    }
    emit touchPadAuthoringClicked(completed, separator);
    return true;
}

void PreviewRuntime::cancelTouchPadAuthoringPress()
{
    if (frameState_.pressedTouchPad.isEmpty()) {
        return;
    }
    frameState_.pressedTouchPad.clear();
    update();
}

void PreviewRuntime::setTouchPadAuthoringEnabled(bool enabled)
{
    if (frameState_.touchPadAuthoringEnabled == enabled) {
        if (!enabled && (!frameState_.hoveredTouchPad.isEmpty() || !frameState_.pressedTouchPad.isEmpty())) {
            frameState_.hoveredTouchPad.clear();
            frameState_.pressedTouchPad.clear();
            update();
        }
        return;
    }
    frameState_.touchPadAuthoringEnabled = enabled;
    if (!enabled) {
        frameState_.hoveredTouchPad.clear();
        frameState_.pressedTouchPad.clear();
    }
    update();
}

void PreviewRuntime::setShowDebugInfo(bool show)
{
    requestedShowDebugInfo_ = show;
    frameState_.render.showDebugInfo = requestedShowDebugInfo_ && !suppressDebugInfo_;
    syncDebugMetricsRefreshTimer();
    if (frameState_.render.showDebugInfo) {
        refreshRenderMetricsSnapshot(/*emitHudIfChanged=*/false);
    }
    update();
}

void PreviewRuntime::setSuppressDebugInfo(bool suppress)
{
    if (suppressDebugInfo_ == suppress) {
        return;
    }
    const bool oldEffective = frameState_.render.showDebugInfo;
    suppressDebugInfo_ = suppress;
    frameState_.render.showDebugInfo = requestedShowDebugInfo_ && !suppressDebugInfo_;
    syncDebugMetricsRefreshTimer();
    if (frameState_.render.showDebugInfo) {
        refreshRenderMetricsSnapshot(/*emitHudIfChanged=*/false);
    }
    appendHudStateDiagLine(
        QStringLiteral("set_suppress_debug_info"),
        QStringLiteral("runtime=%1 state=%2 suppress=%3 requested=%4 old_effective=%5 new_effective=%6")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(suppressDebugInfo_ ? 1 : 0)
            .arg(requestedShowDebugInfo_ ? 1 : 0)
            .arg(oldEffective ? 1 : 0)
            .arg(frameState_.render.showDebugInfo ? 1 : 0));
    update();
}

void PreviewRuntime::setHudFontSettings(const miacode::preview::scene::PreviewHudFontSettings& settings)
{
    if (frameState_.hudFontSettings == settings) return;
    frameState_.hudFontSettings = settings;
    update();
}

void PreviewRuntime::setShowTimestamp(bool show)
{
    const bool oldShow = frameState_.render.showTimestamp;
    frameState_.render.showTimestamp = show;
    appendHudStateDiagLine(
        QStringLiteral("set_show_timestamp"),
        QStringLiteral("runtime=%1 state=%2 old=%3 new=%4")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(oldShow ? 1 : 0)
            .arg(frameState_.render.showTimestamp ? 1 : 0));
    update();
}

void PreviewRuntime::setShowObjectStatsHud(bool show)
{
    const bool oldRequested = requestedShowObjectStatsHud_;
    const bool oldEffective = frameState_.render.showObjectStatsHud;
    requestedShowObjectStatsHud_ = show;
    frameState_.render.showObjectStatsHud = requestedShowObjectStatsHud_ && !suppressObjectStatsHud_;
    appendHudStateDiagLine(
        QStringLiteral("set_show_object_stats_hud"),
        QStringLiteral("runtime=%1 state=%2 old_requested=%3 new_requested=%4 suppress=%5 old_effective=%6 new_effective=%7")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(oldRequested ? 1 : 0)
            .arg(requestedShowObjectStatsHud_ ? 1 : 0)
            .arg(suppressObjectStatsHud_ ? 1 : 0)
            .arg(oldEffective ? 1 : 0)
            .arg(frameState_.render.showObjectStatsHud ? 1 : 0));
    update();
}

void PreviewRuntime::setCenterDisplayMode(miacode::preview_gameplay::CenterDisplayMode mode)
{
    const auto oldMode = frameState_.render.centerDisplayMode;
    frameState_.render.centerDisplayMode = mode;
    appendHudStateDiagLine(
        QStringLiteral("set_center_display_mode"),
        QStringLiteral("runtime=%1 state=%2 old=%3 new=%4")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(static_cast<int>(oldMode))
            .arg(static_cast<int>(frameState_.render.centerDisplayMode)));
    update();
}

void PreviewRuntime::setSuppressObjectStatsHud(bool suppress)
{
    if (suppressObjectStatsHud_ == suppress) {
        return;
    }
    const bool oldEffective = frameState_.render.showObjectStatsHud;
    suppressObjectStatsHud_ = suppress;
    frameState_.render.showObjectStatsHud = requestedShowObjectStatsHud_ && !suppressObjectStatsHud_;
    appendHudStateDiagLine(
        QStringLiteral("set_suppress_object_stats_hud"),
        QStringLiteral("runtime=%1 state=%2 suppress=%3 requested=%4 old_effective=%5 new_effective=%6")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(suppressObjectStatsHud_ ? 1 : 0)
            .arg(requestedShowObjectStatsHud_ ? 1 : 0)
            .arg(oldEffective ? 1 : 0)
            .arg(frameState_.render.showObjectStatsHud ? 1 : 0));
    update();
}

bool PreviewRuntime::showTimestamp() const
{
    return frameState_.render.showTimestamp;
}

bool PreviewRuntime::showObjectStatsHud() const
{
    return frameState_.render.showObjectStatsHud;
}

void PreviewRuntime::setShowChartInfoHud(bool show)
{
    if (frameState_.render.showChartInfoHud == show) {
        return;
    }
    const bool oldShow = frameState_.render.showChartInfoHud;
    frameState_.render.showChartInfoHud = show;
    appendHudStateDiagLine(
        QStringLiteral("set_show_chart_info_hud"),
        QStringLiteral("runtime=%1 state=%2 old=%3 new=%4 title_len=%5 artist_len=%6 diff_len=%7 designer_len=%8")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(oldShow ? 1 : 0)
            .arg(frameState_.render.showChartInfoHud ? 1 : 0)
            .arg(frameState_.chartTitle.size())
            .arg(frameState_.chartArtist.size())
            .arg(frameState_.chartDifficultyLabel.size())
            .arg(frameState_.chartDesigner.size()));
    update();
}

void PreviewRuntime::setChartInfo(const QString& title,
                                  const QString& artist,
                                  const QString& difficultyLabel,
                                  const QString& designer)
{
    if (frameState_.chartTitle == title
        && frameState_.chartArtist == artist
        && frameState_.chartDifficultyLabel == difficultyLabel
        && frameState_.chartDesigner == designer) {
        return;
    }
    frameState_.chartTitle = title;
    frameState_.chartArtist = artist;
    frameState_.chartDifficultyLabel = difficultyLabel;
    frameState_.chartDesigner = designer;
    appendHudStateDiagLine(
        QStringLiteral("set_chart_info"),
        QStringLiteral(
            "runtime=%1 state=%2 title_len=%3 artist_len=%4 diff_len=%5 designer_len=%6 title_preview=\"%7\" artist_preview=\"%8\" diff_preview=\"%9\" designer_preview=\"%10\"")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(frameState_.chartTitle.size())
            .arg(frameState_.chartArtist.size())
            .arg(frameState_.chartDifficultyLabel.size())
            .arg(frameState_.chartDesigner.size())
            .arg(logTextPreview(frameState_.chartTitle))
            .arg(logTextPreview(frameState_.chartArtist))
            .arg(logTextPreview(frameState_.chartDifficultyLabel))
            .arg(logTextPreview(frameState_.chartDesigner)));
    update();
}

bool PreviewRuntime::showChartInfoHud() const
{
    return frameState_.render.showChartInfoHud;
}

void PreviewRuntime::setUseMineSkin(bool enabled)
{
    if (frameState_.render.useMineSkin == enabled) {
        return;
    }
    frameState_.render.useMineSkin = enabled;
    update();
}

bool PreviewRuntime::useMineSkin() const
{
    return frameState_.render.useMineSkin;
}

miacode::preview_gameplay::CenterDisplayMode PreviewRuntime::centerDisplayMode() const
{
    return frameState_.render.centerDisplayMode;
}

void PreviewRuntime::reset(bool releaseStorage)
{
    appendHudStateDiagLine(
        QStringLiteral("reset"),
        QStringLiteral("runtime=%1 state=%2 old_progress_stats=%3 old_chart_title_len=%4 old_show_chart_info=%5")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(pointerHex(frameState_.progressStatsCache.get()))
            .arg(frameState_.chartTitle.size())
            .arg(frameState_.render.showChartInfoHud ? 1 : 0));
    const auto presentationMode = frameState_.media.presentationMode;
    if (releaseStorage) {
        frameState_.noteMarkers = QVector<TimelineNoteMarker>();
        ++frameState_.sceneStorageGeneration;
    } else {
        frameState_.noteMarkers.clear();
    }
    frameState_.progressStatsCache.reset();
    frameState_.muriAnalysisReport = MuriAnalysisReport();
    frameState_.playheadSeconds = 0.0;
    frameState_.hudPlayheadSecondsOverride = std::numeric_limits<double>::quiet_NaN();
    // Advance, never rewind: without a storage-generation bump a rewound revision
    // lets the next content reach a revision some PreviewQuickSceneRoot already
    // cached for other markers, and that root's prepared cache skips the rebuild
    // (issue #48: notes vanish while the statistics stay correct).
    frameState_.sceneContentRevision += 1;
    // Restore the invariant "armed-but-not-done ⇒ exactly one synthetic in
    // noteMarkers, centred on fireworkWarmupCenterSecond_". The clear above drops
    // it, and refreshFireworkWarmupForPlayheadChange() no longer re-adds it on
    // every playhead change — it only fires once the playhead has consumed its
    // slack, so without this the warm-up could sit un-drawable (and therefore
    // never confirm) until the playhead happened to travel far enough. Mirrors
    // the same guard in setNoteMarkers().
    if (fireworkWarmupArmed_ && !fireworkWarmupDone_) {
        appendFireworkWarmupMarker();
    }
    clearIntroOverlay(false);
    frameState_.media = miacode::preview::scene::PreviewMediaFrameState();
    frameState_.media.presentationMode = presentationMode;
    frameState_.fpsDisplay = 0.0;
    frameState_.renderMetrics = {};
    frameState_.tickCount = 0;
    frameState_.updateRequestCount = 0;
    frameState_.presentedFrameCount = 0;
    frameState_.cpuFallbackCount = 0;
    frameState_.usedGpuRendererThisFrame = false;
    if (assets_ != nullptr) {
        assets_->setStageMediaAvailable(false);
    }
    refreshAssetStateFromRepository();
    resetProfilingSession();
    pendingPresentedStatsRefresh_ = true;
    update();
}

void PreviewRuntime::noteTickForProfiling()
{
    tickCountTotal_ += 1;
    frameState_.tickCount = tickCountTotal_;
    PlaybackScopeAccumulator playbackScope;
    playbackScope.active = activePlaybackProfiling_;
    playbackScope.sumMs = &playbackTickIntervalSumMs_;
    playbackScope.maxMs = &playbackTickIntervalMaxMs_;
    playbackScope.sampleCount = &playbackTickIntervalSampleCount_;
    recordIntervalSample(
        tickTimer_,
        lastTickNs_,
        tickIntervalsMs_,
        tickIntervalWriteIndex_,
        tickIntervalCount_,
        tickIntervalSumMs_,
        tickIntervalMaxMs_,
        tickIntervalSampleCount_,
        playbackScope
    );
    publishFrameStateSnapshot();
}

QString PreviewRuntime::resourceGaugePayload() const
{
    // `tex_fresh` guards every cached_tex* / creates field on this line.
    //
    // Those come from notePresentedTextureStats(), which only ever runs on a present
    // and only when preview-profile output is on. A caller on the GUI thread can
    // therefore read them at a moment when they describe nothing: reset() (and
    // setFrameSize) arm pendingPresentedStatsRefresh_ and zero
    // cachedTextureCreateTotal_, and handlePresentedFrame() is what disarms it. A
    // chart switch runs reset() and samples immediately, so before this flag existed
    // it printed a confident `cached_tex=0 cached_tex_creates=0` that a reader could
    // not distinguish from a genuinely empty repository.
    //
    // tex_fresh=0 means "no present has refreshed these since the last reset/resize;
    // ignore them". It does NOT mean the repository is empty.
    int v2UiSceneRootVisibleCount = 0;
    for (auto it = v2UiSceneRootVisibility_.cbegin(); it != v2UiSceneRootVisibility_.cend(); ++it) {
        if (it.value()) {
            ++v2UiSceneRootVisibleCount;
        }
    }
    return QStringLiteral(
               "scene_revision=%1 tex_fresh=%2 cached_tex=%3 cached_tex_kb=%4 transient_tex=%5 "
               "cached_tex_creates=%6 transient_tex_creates=%7 sprite_max=%8 present_total=%9 "
               "v2ui_roots=%10 v2ui_roots_visible=%11 v2ui_root_dispatch=%12 "
               "v2ui_root_dispatch_visible=%13 v2ui_root_dispatch_hidden=%14")
        .arg(static_cast<qulonglong>(frameState_.sceneContentRevision))
        .arg(pendingPresentedStatsRefresh_ ? 0 : 1)
        .arg(latestCachedTextureCount_)
        .arg(latestCachedTextureBytes_ / 1024)
        .arg(latestTransientTextureCount_)
        .arg(cachedTextureCreateTotal_)
        .arg(transientTextureCreateTotal_)
        .arg(spriteCountMax_)
        .arg(presentedFrameCountTotal_)
        .arg(v2UiSceneRootVisibility_.size())
        .arg(v2UiSceneRootVisibleCount)
        .arg(v2UiSceneRootDispatchCount_)
        .arg(v2UiSceneRootVisibleDispatchCount_)
        .arg(v2UiSceneRootHiddenDispatchCount_);
}

void PreviewRuntime::notePresentedTextureStats(const PreviewTextureStats& stats)
{
    if (!miacode::debug_options::previewProfileOutputEnabled()) {
        return;
    }
    latestCachedTextureCount_ = stats.cachedTextureCount;
    latestCachedTextureBytes_ = stats.cachedTextureBytes;
    latestTransientTextureCount_ = stats.transientTextureCount;
    profilingSummaryDirty_ = true;
    profiledTextureFrameCount_ += 1;
    cachedTextureHitTotal_ += stats.cachedHitCount;
    cachedTextureCreateTotal_ += stats.cachedCreateCount;
    transientTextureHitTotal_ += stats.transientHitCount;
    transientTextureCreateTotal_ += stats.transientCreateCount;
    spriteCountTotal_ += stats.spriteCount;
    spriteBatchCountTotal_ += stats.spriteBatchCount;
    spriteCountMax_ = qMax(spriteCountMax_, stats.spriteCount);
    spriteBatchCountMax_ = qMax(spriteBatchCountMax_, stats.spriteBatchCount);
    if (stats.spriteCount > 0 || stats.spriteBatchCount > 0) {
        profiledActiveSpriteFrameCount_ += 1;
    }

    double frameLayerBuildTotalMs = 0.0;
    for (const PreviewTextureLayerStats& layerStat : stats.layerStats) {
        PreviewRuntimeLayerProfileAggregate& aggregate =
            ensureLayerProfileAggregate(&layerProfileAggregates_, layerStat.name);
        aggregate.spriteCountSum += layerStat.spriteCount;
        aggregate.spriteBatchCountSum += layerStat.spriteBatchCount;
        aggregate.spriteRunCountSum += layerStat.spriteRunCount;
        aggregate.spriteGeometryReallocCountSum += layerStat.spriteGeometryReallocCount;
        aggregate.spriteVerticesRequiredSum += layerStat.spriteVerticesRequired;
        aggregate.spriteVerticesCapacitySum += layerStat.spriteVerticesCapacity;
        aggregate.spriteScratchReserveGrowCountSum += layerStat.spriteScratchReserveGrowCount;
        aggregate.candidateCountSum += layerStat.candidateCount;
        aggregate.activeCountSum += layerStat.activeCount;
        aggregate.buildMsSum += layerStat.buildMs;
        aggregate.spriteCountMax = qMax(aggregate.spriteCountMax, layerStat.spriteCount);
        aggregate.spriteBatchCountMax = qMax(aggregate.spriteBatchCountMax, layerStat.spriteBatchCount);
        aggregate.spriteRunCountMax = qMax(aggregate.spriteRunCountMax, layerStat.spriteRunCount);
        aggregate.spriteGeometryReallocCountMax =
            qMax(aggregate.spriteGeometryReallocCountMax, layerStat.spriteGeometryReallocCount);
        aggregate.spriteVerticesRequiredMax = qMax(aggregate.spriteVerticesRequiredMax, layerStat.spriteVerticesRequired);
        aggregate.spriteVerticesCapacityMax = qMax(aggregate.spriteVerticesCapacityMax, layerStat.spriteVerticesCapacity);
        aggregate.spriteScratchReserveGrowCountMax =
            qMax(aggregate.spriteScratchReserveGrowCountMax, layerStat.spriteScratchReserveGrowCount);
        aggregate.candidateCountMax = qMax(aggregate.candidateCountMax, layerStat.candidateCount);
        aggregate.activeCountMax = qMax(aggregate.activeCountMax, layerStat.activeCount);
        aggregate.buildMsMax = qMax(aggregate.buildMsMax, layerStat.buildMs);
        if (layerStat.spriteCount > 0 || layerStat.spriteBatchCount > 0 || layerStat.activeCount > 0) {
            aggregate.spriteActiveFrameCount += 1;
        }
        frameLayerBuildTotalMs += layerStat.buildMs;
    }

    layerBuildMsTotal_ += frameLayerBuildTotalMs;
    layerBuildMsMax_ = qMax(layerBuildMsMax_, frameLayerBuildTotalMs);
    if (frameLayerBuildTotalMs >= peakFrameLayerBuildMs_) {
        peakFrameLayerBuildMs_ = frameLayerBuildTotalMs;
        peakFrameSpriteCount_ = stats.spriteCount;
        peakFrameSpriteBatchCount_ = stats.spriteBatchCount;
    }

    const PreviewStageBackgroundFrameProfile& stageBackground = stats.stageBackground;
    stageBackgroundProfile_.mediaFrameCount += stageBackground.mediaFrameCount;
    stageBackgroundProfile_.dimFrameCount += stageBackground.dimFrameCount;
    stageBackgroundProfile_.videoFrameCount += stageBackground.videoFrameCount;
    stageBackgroundProfile_.staticImageFrameCount += stageBackground.staticImageFrameCount;
    stageBackgroundProfile_.dimUniformUpdateCount += stageBackground.dimUniformUpdateCount;

    if (stageBackground.mediaToImageMs > 0.0 || stageBackground.videoFrameCount > 0) {
        stageBackgroundProfile_.mediaToImageMsSum += stageBackground.mediaToImageMs;
        stageBackgroundProfile_.mediaToImageMsMax =
            qMax(stageBackgroundProfile_.mediaToImageMsMax, stageBackground.mediaToImageMs);
        stageBackgroundProfile_.mediaToImageSampleCount += 1;
    }
    if (stageBackground.mediaTextureMs > 0.0 || stageBackground.mediaFrameCount > 0) {
        stageBackgroundProfile_.mediaTextureMsSum += stageBackground.mediaTextureMs;
        stageBackgroundProfile_.mediaTextureMsMax =
            qMax(stageBackgroundProfile_.mediaTextureMsMax, stageBackground.mediaTextureMs);
        stageBackgroundProfile_.mediaTextureSampleCount += 1;
    }
    if (stageBackground.dimUniformUpdateMs > 0.0 || stageBackground.dimUniformUpdateCount > 0) {
        stageBackgroundProfile_.dimUniformUpdateMsSum += stageBackground.dimUniformUpdateMs;
        stageBackgroundProfile_.dimUniformUpdateMsMax =
            qMax(stageBackgroundProfile_.dimUniformUpdateMsMax, stageBackground.dimUniformUpdateMs);
        stageBackgroundProfile_.dimUniformUpdateSampleCount += 1;
    }
    if (stageBackground.nodeUpdateMs > 0.0
        || stageBackground.mediaFrameCount > 0
        || stageBackground.dimFrameCount > 0) {
        stageBackgroundProfile_.nodeUpdateMsSum += stageBackground.nodeUpdateMs;
        stageBackgroundProfile_.nodeUpdateMsMax =
            qMax(stageBackgroundProfile_.nodeUpdateMsMax, stageBackground.nodeUpdateMs);
        stageBackgroundProfile_.nodeUpdateSampleCount += 1;
    }
}

void PreviewRuntime::noteFixedTimerPacingMetrics(
    qint64 latenessNs,
    bool softLate,
    bool hardResync,
    qint64 presentMissedSlots)
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    if (latenessNs > 0) {
        const double latenessMs = static_cast<double>(latenessNs) / 1000000.0;
        fixedTimerLateWakeupCount_ += 1;
        fixedTimerLatenessSumMs_ += latenessMs;
        fixedTimerLatenessMaxMs_ = qMax(fixedTimerLatenessMaxMs_, latenessMs);
        fixedTimerLatenessSampleCount_ += 1;
    }
    if (softLate) {
        fixedTimerSoftLateCount_ += 1;
    }
    if (hardResync) {
        fixedTimerHardResyncCount_ += 1;
    }
    if (presentMissedSlots > 0) {
        fixedTimerPresentMissedSlotCount_ += presentMissedSlots;
    }
}

void PreviewRuntime::notePreviewClockMetrics(
    double audioDeltaSeconds,
    double visualDeltaSeconds,
    double audioMinusFallbackSeconds,
    bool hasAudioClock,
    bool audioLargeStep,
    bool visualLargeStep)
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    if (hasAudioClock) {
        if (qIsFinite(audioDeltaSeconds) && audioDeltaSeconds > 0.0) {
            audioClockDeltaMaxMs_ = qMax(audioClockDeltaMaxMs_, audioDeltaSeconds * 1000.0);
        }
        if (qIsFinite(audioMinusFallbackSeconds)) {
            const double deltaMs = audioMinusFallbackSeconds * 1000.0;
            audioVsFallbackSumMs_ += deltaMs;
            audioVsFallbackMaxAbsMs_ = qMax(audioVsFallbackMaxAbsMs_, qAbs(deltaMs));
            audioVsFallbackSampleCount_ += 1;
        }
        if (audioLargeStep) {
            audioClockLargeStepCount_ += 1;
        }
    }
    if (visualLargeStep) {
        visualTimeLargeStepCount_ += 1;
    }
    Q_UNUSED(visualDeltaSeconds);
}

void PreviewRuntime::noteFixedTimerHighResolutionRequest(bool requested)
{
    if (!requested || fixedTimerHighResRequested_) {
        return;
    }
    fixedTimerHighResRequested_ = true;
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
}

void PreviewRuntime::noteFixedTimerHighResolutionBeginResult(bool ok)
{
    if (!ok || fixedTimerHighResBeginOk_) {
        return;
    }
    fixedTimerHighResBeginOk_ = true;
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
}

void PreviewRuntime::noteFixedTimerHighResolutionStopState(bool activeAtStop)
{
    if (!activeAtStop || fixedTimerHighResActiveAtStop_) {
        return;
    }
    fixedTimerHighResActiveAtStop_ = true;
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
}

void PreviewRuntime::notePreviewPacingTick(qint64 wallDeltaNs, double playheadDeltaSeconds, double speedRatio)
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    if (qIsFinite(speedRatio) && speedRatio > 0.0) {
        tickSpeedRatioMax_ = qMax(tickSpeedRatioMax_, speedRatio);
        if (speedRatio > 1.5 && wallDeltaNs > 0 && playheadDeltaSeconds > 0.0) {
            tickLargeStepCount_ += 1;
        }
    }
}

void PreviewRuntime::noteDisplayRefreshFrameRequest()
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    displayRefreshRequestCount_ += 1;
}

void PreviewRuntime::noteDisplayRefreshFramePresentation(qint64 waitNs, bool matchedRequest)
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    if (!matchedRequest) {
        return;
    }
    displayRefreshPresentedAfterRequestCount_ += 1;
    if (waitNs <= 0) {
        return;
    }
    const double waitMs = static_cast<double>(waitNs) / 1000000.0;
    displayRefreshPresentWaitSumMs_ += waitMs;
    displayRefreshPresentWaitMaxMs_ = qMax(displayRefreshPresentWaitMaxMs_, waitMs);
    displayRefreshPresentWaitSampleCount_ += 1;
}

void PreviewRuntime::noteDisplayRefreshWatchdogTimeout()
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    displayRefreshWatchdogTimeoutCount_ += 1;
}

void PreviewRuntime::noteDisplayRefreshQueuedTick()
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    displayRefreshQueuedTickCount_ += 1;
}

void PreviewRuntime::noteDisplayRefreshTimerFallbackTick()
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    displayRefreshTimerFallbackTickCount_ += 1;
}

void PreviewRuntime::noteFixedGateVisualTick(qint64 gateWaitNs)
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    fixedGateVisualTickCount_ += 1;
    if (gateWaitNs > 0) {
        const double waitMs = static_cast<double>(gateWaitNs) / 1000000.0;
        fixedGatePresentGateWaitSumMs_ += waitMs;
        fixedGatePresentGateWaitMaxMs_ = qMax(fixedGatePresentGateWaitMaxMs_, waitMs);
        fixedGatePresentGateWaitSampleCount_ += 1;
    }
}

void PreviewRuntime::noteFixedGatePresentWithoutTick(qint64 gateWaitNs)
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    fixedGatePresentWithoutTickCount_ += 1;
    Q_UNUSED(gateWaitNs);
}

void PreviewRuntime::noteFixedGateWatchdogKick()
{
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    fixedGateWatchdogKickCount_ += 1;
}

void PreviewRuntime::noteFixedGateMissedTargetSlots(qint64 count)
{
    if (count <= 0) {
        return;
    }
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
    fixedGateMissedTargetSlotsCount_ += count;
}

void PreviewRuntime::setActivePlaybackProfilingEnabled(bool enabled)
{
    if (activePlaybackProfiling_ == enabled) {
        return;
    }
    activePlaybackProfiling_ = enabled;
    refreshWindowFrameRateRequest();
    renderFpsMonitor_.markDiscontinuity();
    if (enabled) {
        // Reset playback-scope accumulators so pause gaps don't leak into the next run.
        playbackPresentedFrameIntervalSumMs_ = 0.0;
        playbackPresentedFrameIntervalMaxMs_ = 0.0;
        playbackPresentedFrameIntervalSampleCount_ = 0;
        playbackUpdateRequestIntervalSumMs_ = 0.0;
        playbackUpdateRequestIntervalMaxMs_ = 0.0;
        playbackUpdateRequestIntervalSampleCount_ = 0;
        playbackTickIntervalSumMs_ = 0.0;
        playbackTickIntervalMaxMs_ = 0.0;
        playbackTickIntervalSampleCount_ = 0;
        v2UiSceneRootDispatchCount_ = 0;
        v2UiSceneRootVisibleDispatchCount_ = 0;
        v2UiSceneRootHiddenDispatchCount_ = 0;
    }
    if (miacode::debug_options::previewProfileOutputEnabled()) {
        profilingSummaryDirty_ = true;
    }
}

void PreviewRuntime::resetProfilingSession()
{
    presentTimer_.invalidate();
    lastPresentedNs_ = -1;
    presentedFrameIntervalsMs_.fill(0.0);
    presentedFrameIntervalWriteIndex_ = 0;
    presentedFrameIntervalCount_ = 0;
    presentedFrameIntervalSumMs_ = 0.0;
    presentedFrameIntervalMaxMs_ = 0.0;
    presentedFrameIntervalSampleCount_ = 0;
    tickTimer_.invalidate();
    lastTickNs_ = -1;
    tickIntervalsMs_.fill(0.0);
    tickIntervalWriteIndex_ = 0;
    tickIntervalCount_ = 0;
    tickIntervalSumMs_ = 0.0;
    tickIntervalMaxMs_ = 0.0;
    tickIntervalSampleCount_ = 0;
    updateRequestTimer_.invalidate();
    lastUpdateRequestNs_ = -1;
    updateRequestIntervalsMs_.fill(0.0);
    updateRequestIntervalWriteIndex_ = 0;
    updateRequestIntervalCount_ = 0;
    updateRequestIntervalSumMs_ = 0.0;
    updateRequestIntervalMaxMs_ = 0.0;
    updateRequestIntervalSampleCount_ = 0;
    frameState_.fpsDisplay = 0.0;
    frameState_.renderMetrics = {};
    renderFpsMonitor_.reset();
    frameState_.tickCount = 0;
    frameState_.updateRequestCount = 0;
    frameState_.presentedFrameCount = 0;
    publishFrameStateSnapshot();
    profilingSummaryDirty_ = false;
    profiledTextureFrameCount_ = 0;
    profiledActiveSpriteFrameCount_ = 0;
    cachedTextureHitTotal_ = 0;
    cachedTextureCreateTotal_ = 0;
    transientTextureHitTotal_ = 0;
    transientTextureCreateTotal_ = 0;
    spriteCountTotal_ = 0;
    spriteBatchCountTotal_ = 0;
    spriteCountMax_ = 0;
    spriteBatchCountMax_ = 0;
    layerBuildMsTotal_ = 0.0;
    layerBuildMsMax_ = 0.0;
    peakFrameSpriteCount_ = 0;
    peakFrameSpriteBatchCount_ = 0;
    peakFrameLayerBuildMs_ = 0.0;
    layerProfileAggregates_.clear();
    stageBackgroundProfile_ = PreviewRuntimeStageBackgroundAggregate();
    tickCountTotal_ = 0;
    updateRequestCountTotal_ = 0;
    presentedFrameCountTotal_ = 0;
    fixedTimerLateWakeupCount_ = 0;
    fixedTimerCatchupTickCount_ = 0;
    fixedTimerSkippedIntervalCount_ = 0;
    fixedTimerSoftLateCount_ = 0;
    fixedTimerHardResyncCount_ = 0;
    fixedTimerPresentMissedSlotCount_ = 0;
    fixedTimerHighResRequested_ = false;
    fixedTimerHighResBeginOk_ = false;
    fixedTimerHighResActiveAtStop_ = false;
    fixedTimerLatenessSumMs_ = 0.0;
    fixedTimerLatenessMaxMs_ = 0.0;
    fixedTimerLatenessSampleCount_ = 0;
    displayRefreshRequestCount_ = 0;
    displayRefreshPresentedAfterRequestCount_ = 0;
    displayRefreshWatchdogTimeoutCount_ = 0;
    displayRefreshQueuedTickCount_ = 0;
    displayRefreshTimerFallbackTickCount_ = 0;
    displayRefreshPresentWaitSumMs_ = 0.0;
    displayRefreshPresentWaitMaxMs_ = 0.0;
    displayRefreshPresentWaitSampleCount_ = 0;
    tickSpeedRatioMax_ = 0.0;
    tickLargeStepCount_ = 0;
    audioClockDeltaMaxMs_ = 0.0;
    audioClockLargeStepCount_ = 0;
    audioVsFallbackSumMs_ = 0.0;
    audioVsFallbackMaxAbsMs_ = 0.0;
    audioVsFallbackSampleCount_ = 0;
    visualTimeLargeStepCount_ = 0;
    playbackPresentedFrameIntervalSumMs_ = 0.0;
    playbackPresentedFrameIntervalMaxMs_ = 0.0;
    playbackPresentedFrameIntervalSampleCount_ = 0;
    playbackUpdateRequestIntervalSumMs_ = 0.0;
    playbackUpdateRequestIntervalMaxMs_ = 0.0;
    playbackUpdateRequestIntervalSampleCount_ = 0;
    playbackTickIntervalSumMs_ = 0.0;
    playbackTickIntervalMaxMs_ = 0.0;
    playbackTickIntervalSampleCount_ = 0;
    fixedGateVisualTickCount_ = 0;
    fixedGatePresentWithoutTickCount_ = 0;
    fixedGatePresentGateWaitSumMs_ = 0.0;
    fixedGatePresentGateWaitMaxMs_ = 0.0;
    fixedGatePresentGateWaitSampleCount_ = 0;
    fixedGateMissedTargetSlotsCount_ = 0;
    fixedGateWatchdogKickCount_ = 0;
}

QString PreviewRuntime::writeProfilingSummaryToFile()
{
    if (!miacode::debug_options::previewProfileOutputEnabled()
        || presentedFrameIntervalSampleCount_ <= 0) {
        return QString();
    }

    const QString summaryPath = miacode::debug_log::previewProfileSummaryPath();
    const QFileInfo summaryInfo(summaryPath);
    if (!summaryInfo.absolutePath().isEmpty()) {
        QDir().mkpath(summaryInfo.absolutePath());
    }

    QFile file(summaryPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        miacode::debug_log::appendLine(
            miacode::debug_log::Channel::Runtime,
            QStringLiteral("preview_profile"),
            QStringLiteral("failed_to_open path=%1").arg(summaryPath)
        );
        return QString();
    }

    const double presentWindowAvgMs = rollingAverageMs(presentedFrameIntervalsMs_, presentedFrameIntervalCount_);
    const double presentWindowMaxMs = rollingMaxMs(presentedFrameIntervalsMs_, presentedFrameIntervalCount_);
    const double presentSessionAvgMs =
        averageOrZero(presentedFrameIntervalSumMs_, presentedFrameIntervalSampleCount_);
    const double tickSessionAvgMs = averageOrZero(tickIntervalSumMs_, tickIntervalSampleCount_);
    const double updateRequestSessionAvgMs =
        averageOrZero(updateRequestIntervalSumMs_, updateRequestIntervalSampleCount_);
    QTextStream stream(&file);
    stream << "timestamp=" << QDateTime::currentDateTime().toString(Qt::ISODate) << '\n';
    stream << "profile_scope=session_accumulated" << '\n';
    stream << "frame_samples=" << presentedFrameIntervalSampleCount_ << '\n';
    stream << "present_window_samples=" << presentedFrameIntervalCount_ << '\n';
    stream << "presented_total=" << presentedFrameCountTotal_ << '\n';
    stream << "present_avg_ms=" << QString::number(presentSessionAvgMs, 'f', 4) << '\n';
    stream << "present_max_ms=" << QString::number(presentedFrameIntervalMaxMs_, 'f', 4) << '\n';
    stream << "present_window_avg_ms=" << QString::number(presentWindowAvgMs, 'f', 4) << '\n';
    stream << "present_window_max_ms=" << QString::number(presentWindowMaxMs, 'f', 4) << '\n';
    stream << "fps=" << QString::number(frameState_.fpsDisplay, 'f', 4) << '\n';
    stream << "present_session_fps=" << QString::number(fpsFromAverageMs(presentSessionAvgMs), 'f', 4) << '\n';
    stream << "tick_total=" << tickCountTotal_ << '\n';
    stream << "tick_avg_ms=" << QString::number(tickSessionAvgMs, 'f', 4) << '\n';
    stream << "tick_max_ms=" << QString::number(tickIntervalMaxMs_, 'f', 4) << '\n';
    stream << "tick_fps=" << QString::number(fpsFromAverageMs(rollingAverageMs(tickIntervalsMs_, tickIntervalCount_)), 'f', 4) << '\n';
    stream << "tick_session_fps=" << QString::number(fpsFromAverageMs(tickSessionAvgMs), 'f', 4) << '\n';
    stream << "update_requests_total=" << updateRequestCountTotal_ << '\n';
    stream << "update_request_avg_ms=" << QString::number(updateRequestSessionAvgMs, 'f', 4) << '\n';
    stream << "update_request_max_ms=" << QString::number(updateRequestIntervalMaxMs_, 'f', 4) << '\n';
    stream << "update_request_fps=" << QString::number(fpsFromAverageMs(rollingAverageMs(updateRequestIntervalsMs_, updateRequestIntervalCount_)), 'f', 4) << '\n';
    stream << "update_request_session_fps="
           << QString::number(fpsFromAverageMs(updateRequestSessionAvgMs), 'f', 4) << '\n';
    stream << "fixed_timer.late_wakeups=" << fixedTimerLateWakeupCount_ << '\n';
    stream << "fixed_timer.lateness_avg_ms="
           << QString::number(averageOrZero(fixedTimerLatenessSumMs_, fixedTimerLatenessSampleCount_), 'f', 4)
           << '\n';
    stream << "fixed_timer.lateness_max_ms=" << QString::number(fixedTimerLatenessMaxMs_, 'f', 4) << '\n';
    stream << "fixed_timer.catchup_ticks_total=" << fixedTimerCatchupTickCount_ << '\n';
    stream << "fixed_timer.skipped_intervals_total=" << fixedTimerSkippedIntervalCount_ << '\n';
    stream << "fixed_timer.soft_late_total=" << fixedTimerSoftLateCount_ << '\n';
    stream << "fixed_timer.hard_resync_total=" << fixedTimerHardResyncCount_ << '\n';
    stream << "fixed_timer.present_missed_slots_total=" << fixedTimerPresentMissedSlotCount_ << '\n';
    stream << "fixed_timer.high_res_resolution_enabled="
           << (fixedTimerHighResBeginOk_ ? 1 : 0) << '\n';
    stream << "fixed_timer.high_res_requested=" << (fixedTimerHighResRequested_ ? 1 : 0) << '\n';
    stream << "fixed_timer.high_res_begin_ok=" << (fixedTimerHighResBeginOk_ ? 1 : 0) << '\n';
    stream << "fixed_timer.high_res_active_at_stop=" << (fixedTimerHighResActiveAtStop_ ? 1 : 0) << '\n';
    stream << "logic.skipped_ticks_total=0" << '\n';
    stream << "frame_pacing.mode="
           << (frameState_.framePacingUsesDisplayRefresh ? "display_refresh" : "fixed_interval") << '\n';
    stream << "frame_pacing.target_fps=" << QString::number(frameState_.framePacingTargetFps, 'f', 4) << '\n';
    stream << "frame_pacing.display_refresh_rate=" << QString::number(frameState_.displayRefreshRate, 'f', 4)
           << '\n';
    stream << "display_refresh.requests_total=" << displayRefreshRequestCount_ << '\n';
    stream << "display_refresh.presented_after_request_total="
           << displayRefreshPresentedAfterRequestCount_ << '\n';
    stream << "display_refresh.watchdog_timeouts_total=" << displayRefreshWatchdogTimeoutCount_ << '\n';
    stream << "display_refresh.queued_ticks_total=" << displayRefreshQueuedTickCount_ << '\n';
    stream << "display_refresh.timer_fallback_ticks_total="
           << displayRefreshTimerFallbackTickCount_ << '\n';
    stream << "display_refresh.present_wait_avg_ms="
           << QString::number(
                  averageOrZero(displayRefreshPresentWaitSumMs_, displayRefreshPresentWaitSampleCount_),
                  'f',
                  4
              )
           << '\n';
    stream << "display_refresh.present_wait_max_ms="
           << QString::number(displayRefreshPresentWaitMaxMs_, 'f', 4) << '\n';
    stream << "tick.speed_ratio_max=" << QString::number(tickSpeedRatioMax_, 'f', 4) << '\n';
    stream << "tick.large_step_count=" << tickLargeStepCount_ << '\n';
    stream << "audio_clock.delta_max_ms=" << QString::number(audioClockDeltaMaxMs_, 'f', 4) << '\n';
    stream << "audio_clock.large_step_total=" << audioClockLargeStepCount_ << '\n';
    stream << "audio_clock.audio_vs_fallback_avg_ms="
           << QString::number(averageOrZero(audioVsFallbackSumMs_, audioVsFallbackSampleCount_), 'f', 4)
           << '\n';
    stream << "audio_clock.audio_vs_fallback_max_abs_ms="
           << QString::number(audioVsFallbackMaxAbsMs_, 'f', 4) << '\n';
    stream << "visual_time.large_step_total=" << visualTimeLargeStepCount_ << '\n';
    const double playbackPresentAvgMs =
        averageOrZero(playbackPresentedFrameIntervalSumMs_, playbackPresentedFrameIntervalSampleCount_);
    const double playbackUpdateRequestAvgMs =
        averageOrZero(playbackUpdateRequestIntervalSumMs_, playbackUpdateRequestIntervalSampleCount_);
    const double playbackTickAvgMs =
        averageOrZero(playbackTickIntervalSumMs_, playbackTickIntervalSampleCount_);
    stream << "playback_present_samples=" << playbackPresentedFrameIntervalSampleCount_ << '\n';
    stream << "playback_present_avg_ms=" << QString::number(playbackPresentAvgMs, 'f', 4) << '\n';
    stream << "playback_present_max_ms=" << QString::number(playbackPresentedFrameIntervalMaxMs_, 'f', 4)
           << '\n';
    stream << "playback_present_fps=" << QString::number(fpsFromAverageMs(playbackPresentAvgMs), 'f', 4)
           << '\n';
    stream << "playback_update_request_samples=" << playbackUpdateRequestIntervalSampleCount_ << '\n';
    stream << "playback_update_request_avg_ms=" << QString::number(playbackUpdateRequestAvgMs, 'f', 4)
           << '\n';
    stream << "playback_update_request_max_ms="
           << QString::number(playbackUpdateRequestIntervalMaxMs_, 'f', 4) << '\n';
    stream << "playback_update_request_fps="
           << QString::number(fpsFromAverageMs(playbackUpdateRequestAvgMs), 'f', 4) << '\n';
    stream << "playback_tick_samples=" << playbackTickIntervalSampleCount_ << '\n';
    stream << "playback_tick_avg_ms=" << QString::number(playbackTickAvgMs, 'f', 4) << '\n';
    stream << "playback_tick_max_ms=" << QString::number(playbackTickIntervalMaxMs_, 'f', 4) << '\n';
    stream << "playback_tick_fps=" << QString::number(fpsFromAverageMs(playbackTickAvgMs), 'f', 4)
           << '\n';
    stream << "fixed_gate.visual_ticks_total=" << fixedGateVisualTickCount_ << '\n';
    stream << "fixed_gate.present_without_tick_total=" << fixedGatePresentWithoutTickCount_ << '\n';
    stream << "fixed_gate.present_gate_wait_avg_ms="
           << QString::number(
                  averageOrZero(fixedGatePresentGateWaitSumMs_, fixedGatePresentGateWaitSampleCount_),
                  'f',
                  4
              )
           << '\n';
    stream << "fixed_gate.present_gate_wait_max_ms="
           << QString::number(fixedGatePresentGateWaitMaxMs_, 'f', 4) << '\n';
    stream << "fixed_gate.missed_target_slots_total=" << fixedGateMissedTargetSlotsCount_ << '\n';
    stream << "fixed_gate.watchdog_kick_total=" << fixedGateWatchdogKickCount_ << '\n';
    {
        // Async log writer overhead. Caller-thread cost is `log_writer.max_enqueue_ms` —
        // anything well under 1ms means logging is not on the hot path. The `total_io_ms`
        // and `worker_max_batch_ms` figures live on the worker thread and reflect the
        // actual file I/O cost, which doesn't block GUI/render frames.
        const miacode::debug_log::LogWriterStats logStats =
            miacode::debug_log::logWriterStatsSnapshot();
        const auto nsToMs = [](quint64 ns) {
            return static_cast<double>(ns) / 1000000.0;
        };
        stream << "log_writer.async_enabled=" << (logStats.asyncEnabled ? 1 : 0) << '\n';
        stream << "log_writer.worker_running=" << (logStats.workerRunning ? 1 : 0) << '\n';
        stream << "log_writer.enqueued_total=" << logStats.enqueuedCount << '\n';
        stream << "log_writer.written_total=" << logStats.writtenCount << '\n';
        stream << "log_writer.dropped_total=" << logStats.droppedCount << '\n';
        stream << "log_writer.queue_size_current=" << logStats.currentQueueSize << '\n';
        stream << "log_writer.queue_size_peak=" << logStats.peakQueueSize << '\n';
        stream << "log_writer.max_enqueue_ms="
               << QString::number(nsToMs(logStats.maxEnqueueTimeNs), 'f', 4) << '\n';
        stream << "log_writer.worker_max_batch_ms="
               << QString::number(nsToMs(logStats.maxBatchTimeNs), 'f', 4) << '\n';
        stream << "log_writer.worker_total_io_ms="
               << QString::number(nsToMs(logStats.totalIoTimeNs), 'f', 4) << '\n';
    }
    {
        // MMCSS (Windows multimedia scheduler) registration status. Surfaced here because
        // the original mmcss_register log line lives in the runtime debug log, which gets
        // trimmed mid-session — but the summary file is rewritten in full and never
        // truncated, so this is the reliable place to confirm MMCSS actually took.
        const miacode::mmcss::LastRegistrationStatus mmStatus =
            miacode::mmcss::lastRegistrationStatus();
        stream << "mmcss.ever_attempted=" << (mmStatus.everAttempted ? 1 : 0) << '\n';
        stream << "mmcss.ever_registered=" << (mmStatus.everRegistered ? 1 : 0) << '\n';
        stream << "mmcss.last_task_class="
               << (mmStatus.lastTaskClass.isEmpty() ? QStringLiteral("(none)") : mmStatus.lastTaskClass)
               << '\n';
        stream << "mmcss.last_skip_reason="
               << (mmStatus.lastSkipReason.isEmpty() ? QStringLiteral("(ok)") : mmStatus.lastSkipReason)
               << '\n';
        stream << "mmcss.last_errno=" << mmStatus.lastErrorCode << '\n';
    }
    stream << "ratio.present_per_tick="
           << QString::number(
                  tickCountTotal_ > 0
                      ? static_cast<double>(presentedFrameCountTotal_) / static_cast<double>(tickCountTotal_)
                      : 0.0,
                  'f',
                  4
              )
           << '\n';
    stream << "ratio.update_requests_per_tick="
           << QString::number(
                  tickCountTotal_ > 0
                      ? static_cast<double>(updateRequestCountTotal_) / static_cast<double>(tickCountTotal_)
                      : 0.0,
                  'f',
                  4
              )
           << '\n';
    stream << "external_stage_media.separate_surface_active="
           << (externalStageMediaSeparateSurfaceActive_ ? 1 : 0) << '\n';
    stream << "external_stage_media.has_resolved_media="
           << (externalStageMediaHasResolvedMedia_ ? 1 : 0) << '\n';
    stream << "external_stage_media.has_video_media="
           << (externalStageMediaHasVideoMedia_ ? 1 : 0) << '\n';
    stream << "external_stage_media.media_type=" << externalStageMediaMediaTypeName_ << '\n';
    stream << "external_stage_media.video_frames_total=" << frameState_.media.externalVideoFrameCountTotal << '\n';
    stream << "external_stage_media.video_frame_rate="
           << QString::number(frameState_.media.externalVideoFrameRate, 'f', 4) << '\n';
    stream << "external_stage_media.video_frame_interval_avg_ms="
           << QString::number(frameState_.media.externalVideoFrameIntervalAvgMs, 'f', 4) << '\n';
    stream << "external_stage_media.video_frame_interval_max_ms="
           << QString::number(frameState_.media.externalVideoFrameIntervalMaxMs, 'f', 4) << '\n';
    stream << "external_stage_media.video_frame_stalls_total="
           << frameState_.media.externalVideoFrameStallCount << '\n';
    stream << "ratio.present_per_video_frame="
           << QString::number(
                  frameState_.media.externalVideoFrameCountTotal > 0
                      ? static_cast<double>(presentedFrameCountTotal_)
                            / static_cast<double>(frameState_.media.externalVideoFrameCountTotal)
                      : 0.0,
                  'f',
                  4
              )
           << '\n';
    stream << "texture_profiled_frames=" << profiledTextureFrameCount_ << '\n';
    stream << "texture_active_sprite_frames=" << profiledActiveSpriteFrameCount_ << '\n';
    stream << "texture_cached_hits_total=" << cachedTextureHitTotal_ << '\n';
    stream << "texture_cached_creates_total=" << cachedTextureCreateTotal_ << '\n';
    stream << "texture_transient_hits_total=" << transientTextureHitTotal_ << '\n';
    stream << "texture_transient_creates_total=" << transientTextureCreateTotal_ << '\n';
    stream << "sprite_count_avg=" << QString::number(averageOrZero(static_cast<double>(spriteCountTotal_), profiledTextureFrameCount_), 'f', 4) << '\n';
    stream << "sprite_count_max=" << spriteCountMax_ << '\n';
    stream << "sprite_batch_count_avg=" << QString::number(averageOrZero(static_cast<double>(spriteBatchCountTotal_), profiledTextureFrameCount_), 'f', 4) << '\n';
    stream << "sprite_batch_count_max=" << spriteBatchCountMax_ << '\n';
    stream << "stage_bg.media_frames=" << stageBackgroundProfile_.mediaFrameCount << '\n';
    stream << "stage_bg.dim_frames=" << stageBackgroundProfile_.dimFrameCount << '\n';
    stream << "stage_bg.video_frames=" << stageBackgroundProfile_.videoFrameCount << '\n';
    stream << "stage_bg.static_image_frames=" << stageBackgroundProfile_.staticImageFrameCount << '\n';
    stream << "stage_bg.dim_uniform_updates=" << stageBackgroundProfile_.dimUniformUpdateCount << '\n';
    stream << "stage_bg.media_to_image_avg_ms="
           << QString::number(
                  averageOrZero(stageBackgroundProfile_.mediaToImageMsSum, stageBackgroundProfile_.mediaToImageSampleCount),
                  'f',
                  4
              )
           << '\n';
    stream << "stage_bg.media_to_image_max_ms="
           << QString::number(stageBackgroundProfile_.mediaToImageMsMax, 'f', 4) << '\n';
    stream << "stage_bg.media_texture_avg_ms="
           << QString::number(
                  averageOrZero(stageBackgroundProfile_.mediaTextureMsSum, stageBackgroundProfile_.mediaTextureSampleCount),
                  'f',
                  4
              )
           << '\n';
    stream << "stage_bg.media_texture_max_ms="
           << QString::number(stageBackgroundProfile_.mediaTextureMsMax, 'f', 4) << '\n';
    stream << "stage_bg.dim_uniform_update_avg_ms="
           << QString::number(
                  averageOrZero(
                      stageBackgroundProfile_.dimUniformUpdateMsSum,
                      stageBackgroundProfile_.dimUniformUpdateSampleCount
                  ),
                  'f',
                  4
              )
           << '\n';
    stream << "stage_bg.dim_uniform_update_max_ms="
           << QString::number(stageBackgroundProfile_.dimUniformUpdateMsMax, 'f', 4) << '\n';
    stream << "stage_bg.node_update_avg_ms="
           << QString::number(
                  averageOrZero(stageBackgroundProfile_.nodeUpdateMsSum, stageBackgroundProfile_.nodeUpdateSampleCount),
                  'f',
                  4
              )
           << '\n';
    stream << "stage_bg.node_update_max_ms="
           << QString::number(stageBackgroundProfile_.nodeUpdateMsMax, 'f', 4) << '\n';
    stream << "layer_build_total_avg_ms=" << QString::number(averageOrZero(layerBuildMsTotal_, profiledTextureFrameCount_), 'f', 4) << '\n';
    stream << "layer_build_total_max_ms=" << QString::number(layerBuildMsMax_, 'f', 4) << '\n';
    stream << "peak_frame.sprite_count=" << peakFrameSpriteCount_ << '\n';
    stream << "peak_frame.sprite_batch_count=" << peakFrameSpriteBatchCount_ << '\n';
    stream << "peak_frame.layer_build_total_ms=" << QString::number(peakFrameLayerBuildMs_, 'f', 4) << '\n';
    for (const PreviewRuntimeLayerProfileAggregate& layerStat : layerProfileAggregates_) {
        stream << "layer." << layerStat.name << ".sprite_count_avg="
               << QString::number(averageOrZero(static_cast<double>(layerStat.spriteCountSum), profiledTextureFrameCount_), 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".sprite_count_max=" << layerStat.spriteCountMax << '\n';
        stream << "layer." << layerStat.name << ".sprite_batch_count_avg="
               << QString::number(averageOrZero(static_cast<double>(layerStat.spriteBatchCountSum), profiledTextureFrameCount_), 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".sprite_batch_count_max=" << layerStat.spriteBatchCountMax << '\n';
        stream << "layer." << layerStat.name << ".sprite_run_count_avg="
               << QString::number(averageOrZero(static_cast<double>(layerStat.spriteRunCountSum), profiledTextureFrameCount_), 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".sprite_run_count_max=" << layerStat.spriteRunCountMax << '\n';
        stream << "layer." << layerStat.name << ".sprite_geometry_realloc_count_avg="
               << QString::number(
                      averageOrZero(static_cast<double>(layerStat.spriteGeometryReallocCountSum), profiledTextureFrameCount_),
                      'f',
                      4
                  )
               << '\n';
        stream << "layer." << layerStat.name << ".sprite_geometry_realloc_count_max="
               << layerStat.spriteGeometryReallocCountMax << '\n';
        stream << "layer." << layerStat.name << ".sprite_vertices_required_avg="
               << QString::number(
                      averageOrZero(static_cast<double>(layerStat.spriteVerticesRequiredSum), profiledTextureFrameCount_),
                      'f',
                      4
                  )
               << '\n';
        stream << "layer." << layerStat.name << ".sprite_vertices_required_max="
               << layerStat.spriteVerticesRequiredMax << '\n';
        stream << "layer." << layerStat.name << ".sprite_vertices_capacity_avg="
               << QString::number(
                      averageOrZero(static_cast<double>(layerStat.spriteVerticesCapacitySum), profiledTextureFrameCount_),
                      'f',
                      4
                  )
               << '\n';
        stream << "layer." << layerStat.name << ".sprite_vertices_capacity_max="
               << layerStat.spriteVerticesCapacityMax << '\n';
        stream << "layer." << layerStat.name << ".sprite_scratch_reserve_grow_count_avg="
               << QString::number(
                      averageOrZero(
                          static_cast<double>(layerStat.spriteScratchReserveGrowCountSum),
                          profiledTextureFrameCount_
                      ),
                      'f',
                      4
                  )
               << '\n';
        stream << "layer." << layerStat.name << ".sprite_scratch_reserve_grow_count_max="
               << layerStat.spriteScratchReserveGrowCountMax << '\n';
        stream << "layer." << layerStat.name << ".candidate_count_avg="
               << QString::number(averageOrZero(static_cast<double>(layerStat.candidateCountSum), profiledTextureFrameCount_), 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".candidate_count_max=" << layerStat.candidateCountMax << '\n';
        stream << "layer." << layerStat.name << ".active_count_avg="
               << QString::number(averageOrZero(static_cast<double>(layerStat.activeCountSum), profiledTextureFrameCount_), 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".active_count_max=" << layerStat.activeCountMax << '\n';
        stream << "layer." << layerStat.name << ".build_ms_avg="
               << QString::number(averageOrZero(layerStat.buildMsSum, profiledTextureFrameCount_), 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".build_ms_max="
               << QString::number(layerStat.buildMsMax, 'f', 4) << '\n';
        stream << "layer." << layerStat.name << ".active_sprite_frames=" << layerStat.spriteActiveFrameCount << '\n';
    }
    file.close();
    profilingSummaryDirty_ = false;
    return file.fileName();
}

bool PreviewRuntime::hasCoreSkinAssetsLoadedForDebug() const
{
    return assets_ != nullptr && assets_->hasCoreSkinAssetsLoaded();
}

void PreviewRuntime::setFrameSize(const QSize& size)
{
    const QSize safeSize(qMax(1, size.width()), qMax(1, size.height()));
    if (frameSize_ == safeSize) {
        return;
    }
    const QSize oldSize = frameSize_;
    frameSize_ = safeSize;
    appendHudStateDiagLine(
        QStringLiteral("set_frame_size"),
        QStringLiteral("runtime=%1 state=%2 old=%3x%4 new=%5x%6")
            .arg(pointerHex(this))
            .arg(pointerHex(&frameState_))
            .arg(oldSize.width())
            .arg(oldSize.height())
            .arg(frameSize_.width())
            .arg(frameSize_.height()));
    pendingPresentedStatsRefresh_ = true;
    update();
}

void PreviewRuntime::handlePresentedFrame()
{
    presentedFrameCountTotal_ += 1;
    frameState_.presentedFrameCount = presentedFrameCountTotal_;
    updatePresentedFrameStats();
    pendingPresentedStatsRefresh_ = false;
    // Firework warm-up completion. PRIMARY criterion: a PRESENTED frame has
    // contained a firework node since the warm-up was armed (its draw signal
    // advanced past the arm-time snapshot). That draw is what binds the
    // material pipeline (PSO compiled on first use) and samples the colour-ball
    // texture (uploaded on first use), and the swap is what proves the work
    // completed rather than merely being recorded (audit §6D-2) — counting bare
    // presents was the historical bug
    // (presents accrue even on frames where the synthetic was outside its
    // lifecycle window and never drawn). The present-count delta is a BACKSTOP
    // only: if the firework never renders (layer disabled / non-rendering
    // surface) abandon the warm-up after a generous cap so the synthetic marker
    // and the per-playhead re-center work don't linger the whole session.
    if (fireworkWarmupArmed_ && !fireworkWarmupDone_
        && fireworkWarmupArmPresentCount_ >= 0) {
        constexpr qint64 kFireworkWarmupMaxPresents = 240;  // backstop ≈ 2-4 s
        const bool fireworkDrawn =
            fireworkLayerDrawSignal_ != fireworkWarmupArmDrawSignal_;
        const bool warmupTimedOut =
            (presentedFrameCountTotal_ - fireworkWarmupArmPresentCount_) >= kFireworkWarmupMaxPresents;
        if (fireworkDrawn || warmupTimedOut) {
            const qint64 warmupElapsedMs = fireworkWarmupElapsed_.isValid()
                ? fireworkWarmupElapsed_.elapsed() : -1;
            const qint64 warmupPresents =
                presentedFrameCountTotal_ - fireworkWarmupArmPresentCount_;
            fireworkWarmupDone_ = true;
            if (visibleHostWindow_ != nullptr)
                fireworkWarmupByWindow_.insert(visibleHostWindow_.data(), true);
            removeFireworkWarmupMarkers();
            frameState_.sceneContentRevision += 1;
            update();
            miacode::debug_log::appendLine(
                miacode::debug_log::Channel::Runtime,
                QStringLiteral("preview/runtime"),
                QStringLiteral("action=firework_pso_warmup_done reason=%1 present_count=%2 "
                               "elapsed_ms=%3 presents_since_arm=%4")
                    .arg(fireworkDrawn ? QStringLiteral("drawn") : QStringLiteral("timeout"))
                    .arg(presentedFrameCountTotal_)
                    .arg(warmupElapsedMs)
                    .arg(warmupPresents));
        }
    }
    publishFrameStateSnapshot(false);
    emit framePresented();
}

void PreviewRuntime::refreshAssetStateFromRepository()
{
    if (assets_ == nullptr) {
        return;
    }
    const bool hadLabels = outlineHasSensorLabels();
    frameState_.assets = assets_->assetState();
    frameState_.skin = assets_->skinAssets();
    frameState_.judgeOverlay = assets_->judgeOverlayAssets();
    frameState_.judgeEffect = assets_->judgeEffectAssets();
    if (hadLabels != outlineHasSensorLabels()) {
        emit outlineHasSensorLabelsChanged();
    }
}

void PreviewRuntime::armFireworkPsoWarmupIfReady()
{
    if (visibleHostWindow_ == nullptr || fireworkWarmupDone_ || fireworkWarmupArmed_) {
        return;
    }
    // Warm the selected style after its textures and particle data are available.
    const bool fireworkAssetsReady = frameState_.render.fireworkStyle == PreviewFireworkStyle::Standard
        ? frameState_.judgeEffect.standardFirework.effect != nullptr
        : !frameState_.judgeEffect.modernFireworkColorBallImage.isNull();
    if (assets_ == nullptr || !assets_->hasCoreSkinAssetsLoaded() || !fireworkAssetsReady) {
        return;
    }
    fireworkWarmupArmed_ = true;
    fireworkWarmupArmPresentCount_ = presentedFrameCountTotal_;
    fireworkWarmupElapsed_.restart();
    // Snapshot the layer draw signal: completion needs it to advance past this,
    // i.e. a firework node emitted AFTER this arm (see handlePresentedFrame).
    fireworkWarmupArmDrawSignal_ = fireworkLayerDrawSignal_;
    removeFireworkWarmupMarkers();  // guarantee exactly one synthetic
    appendFireworkWarmupMarker();
    frameState_.sceneContentRevision += 1;
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("preview/runtime"),
        QStringLiteral("action=firework_pso_warmup_arm playhead=%1 present_count=%2")
            .arg(frameState_.playheadSeconds, 0, 'f', 3)
            .arg(presentedFrameCountTotal_));
    // The caller flushes via update().
}

void PreviewRuntime::appendFireworkWarmupMarker()
{
    // This marker uses an off-canvas touchPoint as its identity. The layer
    // builder places its transparent warm-up quad at the playfield centre so
    // the renderer submits the firework pipeline and texture bindings.
    // `second` places the trigger inside the active colour-ball interval.
    TimelineNoteMarker synth;
    synth.type = QStringLiteral("touch");
    synth.isFirework = true;
    synth.second = miacode::preview::scene::fireworkWarmupMarkerSecond(frameState_.playheadSeconds);
    synth.endSecond = -1.0;
    synth.touchPoint = QPointF(
        miacode::preview::scene::kFireworkWarmupOffscreenCoordinate,
        miacode::preview::scene::kFireworkWarmupOffscreenCoordinate);  // off-screen, non-zero
    synth.lane = 1;
    frameState_.noteMarkers.append(synth);
    // Anchor for refreshFireworkWarmupForPlayheadChange()'s slack test.
    fireworkWarmupCenterSecond_ = frameState_.playheadSeconds;
}

void PreviewRuntime::removeFireworkWarmupMarkers()
{
    QVector<TimelineNoteMarker>& markers = frameState_.noteMarkers;
    markers.erase(
        std::remove_if(
            markers.begin(),
            markers.end(),
            [](const TimelineNoteMarker& marker) {
                return miacode::preview::scene::isFireworkWarmupMarker(marker);
            }),
        markers.end());
}

void PreviewRuntime::notifyFireworkLayerPresentedNode()
{
    ++fireworkLayerDrawSignal_;
}

void PreviewRuntime::refreshFireworkWarmupForPlayheadChange()
{
    // The synthetic warm-up marker's lifecycle window is fixed relative to its
    // trigger second (set from the playhead at append time). A seek / negative
    // pre-roll / play-start moves the live playhead and would strand the
    // synthetic outside its window so the firework layer never draws it (and
    // the warm-up never confirms). While armed-but-not-done, re-center it on the
    // current playhead, bumping the scene-content revision so the prepared-scene
    // cache rebuilds the window. No-op once warm-up is done, so this is free on
    // the playback hot path.
    if (!fireworkWarmupArmed_ || fireworkWarmupDone_) {
        return;
    }
    // ...but only once the playhead has actually consumed its slack. This used to
    // re-centre on EVERY playhead change, i.e. once per preview frame (60-180 Hz)
    // for as long as the warm-up stayed armed — and it stays armed until a frame
    // that actually draws the synthetic is presented, which on an idle paused
    // preview does not happen until the user's first playback. Each re-centre
    // rewrites the whole marker vector and bumps sceneContentRevision, which
    // invalidates PreviewPreparedSceneCache and forces a full ten-layer rebuild
    // (two stable_sorts per layer plus a cursor reset). That per-frame rebuild was
    // the bulk of the "first playback after startup stutters" report, and it came
    // back mid-session on every visible-window rebind (F11) because that re-arms.
    //
    // The slack test lives in core/scene/PreviewFireworkWarmupPolicy.h and is
    // calibrated against the layer's real lifecycle window by
    // preview_firework_warmup_policy_spec. Seeks / pre-roll jumps are orders of
    // magnitude larger than the slack, so they still force a re-centre and the
    // cross-chain-linkage contract holds.
    if (!miacode::preview::scene::fireworkWarmupNeedsRecenter(
            frameState_.playheadSeconds, fireworkWarmupCenterSecond_)) {
        return;
    }
    removeFireworkWarmupMarkers();
    appendFireworkWarmupMarker();
    frameState_.sceneContentRevision += 1;
}

void PreviewRuntime::updatePresentedFrameStats()
{
    PlaybackScopeAccumulator playbackScope;
    playbackScope.active = activePlaybackProfiling_;
    playbackScope.sumMs = &playbackPresentedFrameIntervalSumMs_;
    playbackScope.maxMs = &playbackPresentedFrameIntervalMaxMs_;
    playbackScope.sampleCount = &playbackPresentedFrameIntervalSampleCount_;
    recordIntervalSample(
        presentTimer_,
        lastPresentedNs_,
        presentedFrameIntervalsMs_,
        presentedFrameIntervalWriteIndex_,
        presentedFrameIntervalCount_,
        presentedFrameIntervalSumMs_,
        presentedFrameIntervalMaxMs_,
        presentedFrameIntervalSampleCount_,
        playbackScope
    );
    frameState_.usedGpuRendererThisFrame = true;
    frameState_.cpuFallbackCount = 0;
}
