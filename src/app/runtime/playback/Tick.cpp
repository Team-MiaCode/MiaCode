#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/runtime/Shared.h"

#include "audio/AudioService.h"
#include "core/chart/parser/SimaiParser.h"
#include "app/quick_shell/QuickShellPreviewCompositeSurface.h"
#include "core/chart/ChartAssetPaths.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/OperationLog.h"
#include "core/video/PreviewGameplayConfig.h"
#include "core/video/PreviewInteractionConfig.h"
#include "preview/runtime/PreviewRuntime.h"
#include "preview/stage_media/PreviewStageMediaHost.h"
#include "core/chart/IntroConfig.h"
#include "export/video_export/VideoExportController.h"
#include "core/scene/PreviewOpacityCurves.h"
#include "core/scene/PreviewProgressStatsCache.h"
#include "core/chart/transform/ChartBatchTransform.h"
#include "core/chart/transform/ChartNormalization.h"
#include "timeline/view/Cadence.h"
#include "timeline/view/State.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriPanelEntries.h"
#include "core/analysis/MuriStaticChecker.h"

#include <QtCore>
#include <QtGui>

#include <cstdio>  // G2 Diag: std::snprintf for sync rate-change beacon lines
#include "app/runtime/playback/Playback.Internal.h"

using namespace miacode::runtime::shared;

using namespace miacode::runtime::playback_detail;

void miacode::runtime::PlaybackCoordinator::applyQtPreviewPosition(
    double second, bool centerView, double presentationLead)
{
    const bool playingAtEntry = state_.playing_;
    const bool timelineReady =
        !state_.uiFocusBridgeMode_ || state_.timeline_.timelineReady_;
    miacode::runtime::shared::writePreviewPauseSecond(
        playbackState_.pauseSecond_, second, playbackState_.playing_, "apply_qt_preview_position");
    const bool timelineShouldCenter = centerView && (!state_.playing_ || state_.previewProgressFollowEnabled_);
    if (!state_.playing_
        && state_.timeline_.stateBridge_ != nullptr
        && (state_.qtPreviewTimelineDirty_
            || state_.qtPreviewLastTimelineSecond_ < 0.0
            || !qFuzzyCompare(second + 1.0, state_.qtPreviewLastTimelineSecond_ + 1.0)
            || timelineShouldCenter)) {
        state_.qtPreviewPendingTimelineSecond_ = second;
        state_.qtPreviewPendingTimelineCenterView_ = state_.qtPreviewPendingTimelineCenterView_ || timelineShouldCenter;
        state_.qtPreviewTimelineDirty_ = true;
        if (timelineReady) {
            flushQtPreviewTimelinePosition();
        }
    }
    if (state_.scene_ != nullptr) {
        state_.scene_->setPlayheadSeconds(second + presentationLead, !state_.playing_);
    }
    setPreviewStageMediaRouteObservedPlayheadSecond(second);
    const bool suppressPausedSecondaryUi =
        !state_.playing_ && state_.suppressPausedPreviewSecondaryUiUpdates_;
    // During playback the media-host's syncPlayback already emits diagnosticsChanged on actual
    // state transitions, which runs refreshPreviewStageMediaRouteDebugState via its connected
    // lambda. Calling the refresh again here would duplicate the work on every tick.
    // For paused state, keep calling it so UI reflects changes while the user seeks.
    if (!suppressPausedSecondaryUi && !state_.playing_) {
        refreshPreviewStageMediaRouteDebugState(state_, true);
    }
    // Publishes to the v1 slider and the v2 transport both.
    publishPreviewPlayhead();
    if (playingAtEntry && !state_.playing_) {
        return;
    }
    if (!state_.playing_ && !suppressPausedSecondaryUi) {
        updatePreviewObjectStats(second);
    }
    if (state_.previewFollowEnabled_) {
        if (state_.playing_) {
            // Editor cursor now self-updates from the playback clock during playback, so
            // syncing it here every tick would be redundant ~0.5-2ms of per-frame work that
            // directly eats into the 16.67ms vsync budget. The paused branch below is kept
            // because the editor only has a clock to sample from during active playback.
        } else if (!suppressPausedSecondaryUi) {
            updatePreviewFollowDecorationForTimelineBlueLine(second, true);
        }
    }
}

void miacode::runtime::PlaybackCoordinator::syncPausedPreviewMediaTimestamps(double second)
{
    seekPreviewStageMediaRouteWhilePaused(second);
}

qint64 miacode::runtime::PlaybackCoordinator::timelineCadenceWatchdogThresholdMs() const
{
    return miacode::timeline::cadence::watchdogThresholdMs(
        timelineTargetFrameIntervalNs() / 1000000);
}

void miacode::runtime::PlaybackCoordinator::onTimelineRenderCadenceTick()
{
    if (!state_.playing_) {
        return;
    }
    state_.qtPreviewLastTimelineCadenceMs_ = state_.qtPreviewWatchdogElapsed_.elapsed();
    const qint64 nowNs = state_.qtPreviewWatchdogElapsed_.nsecsElapsed();
    const qint64 targetIntervalNs = timelineTargetFrameIntervalNs();
#ifdef Q_OS_MACOS
    // At display refresh rate, Metal vsync already paces afterAnimating; gating
    // again would skip frames whenever a presentation callback arrives slightly early.
    const QScreen* rootScreen = state_.rootWindow_ != nullptr && state_.rootWindow_->screen() != nullptr
        ? state_.rootWindow_->screen()
        : QGuiApplication::primaryScreen();
    const double rootRefreshHz = rootScreen != nullptr && qIsFinite(rootScreen->refreshRate())
            && rootScreen->refreshRate() >= 1.0
        ? rootScreen->refreshRate()
        : 60.0;
    const qint64 displayIntervalNs = qRound64(1000000000.0 / rootRefreshHz);
    if (targetIntervalNs <= displayIntervalNs) {
        state_.qtPreviewLastTimelineCadenceFlushNs_ = nowNs;
    } else
#endif
    if (!miacode::timeline::cadence::renderCadenceShouldFlush(
            nowNs,
            targetIntervalNs,
            &state_.qtPreviewLastTimelineCadenceFlushNs_)) {
        return;
    }
    flushQtPreviewTimelinePosition();
}

void miacode::runtime::PlaybackCoordinator::onTimelineCadenceWatchdogTick()
{
    miacode::timeline::cadence::ArbitrationState arbitration;
    arbitration.playing = state_.playing_;
    arbitration.lastCadenceMs = state_.qtPreviewLastTimelineCadenceMs_;
    arbitration.nowMs = state_.qtPreviewWatchdogElapsed_.elapsed();
    arbitration.thresholdMs = timelineCadenceWatchdogThresholdMs();
    if (!miacode::timeline::cadence::watchdogShouldFlush(arbitration)) {
        // Render cadence is alive and owns the sampling phase; stay out of its way.
        return;
    }
    flushQtPreviewTimelinePosition();
}

void miacode::runtime::PlaybackCoordinator::flushQtPreviewTimelinePosition()
{
    if (state_.playing_) {
        const double second = qMax(0.0, authoritativeAudioClockSecond());
        double presentedSecond = second;
        if (state_.timeline_.stateBridge_ != nullptr && !pendingAudioPlayback_.identity.sequence) {
            // All playback drivers use the same presentation coordinate, including
            // watchdog and deferred bridge flushes between render-cadence ticks.
            // Chart geometry, waveform samples and editor follow retain audio seconds.
            presentedSecond += state_.timeline_.stateBridge_->presentationLeadSeconds()
                * qMax(0.0, state_.previewPlaybackRate_);
            const double duration = previewDurationSeconds();
            if (duration > 0.0) presentedSecond = qMin(presentedSecond, duration);
        }
        // The timeline item can be hidden while validation or Muri is the
        // foreground bottom tab. Its render state may pause in that state,
        // but code-follow is an editor/playback concern and must continue on
        // this cadence. Update QSG state whenever the bridge is usable; run
        // the editor follow independently so tab visibility never suppresses
        // it.
        if (state_.timeline_.stateBridge_ != nullptr && timelineReady()) {
            state_.timeline_.stateBridge_->setPlayheadSeconds(
                presentedSecond, state_.previewProgressFollowEnabled_);
            state_.timeline_.stateBridge_->focusPlayhead(false);
        }
        state_.qtPreviewLastTimelineSecond_ = second;
        // Follow-preview cursor sync runs on the timeline tick (throttled to timeline target
        // FPS, typically 30-60Hz) rather than on the per-frame preview tick. This keeps the
        // editor cursor tracking the playhead without eating into the preview render budget.
        if (state_.previewFollowEnabled_) {
            syncEditorCursorToPreviewSecond(second, state_.previewViewportLockEnabled_, false);
        }
        return;
    }
    if (state_.timeline_.stateBridge_ == nullptr || !timelineReady()) {
        return;
    }
    if (!state_.qtPreviewTimelineDirty_) {
        return;
    }
    state_.timeline_.stateBridge_->setPlayheadSeconds(
        state_.qtPreviewPendingTimelineSecond_,
        state_.qtPreviewPendingTimelineCenterView_);
    state_.qtPreviewLastTimelineSecond_ = state_.qtPreviewPendingTimelineSecond_;
    state_.qtPreviewPendingTimelineCenterView_ = false;
    state_.qtPreviewTimelineDirty_ = false;
}

void miacode::runtime::PlaybackCoordinator::onQtPreviewTick()
{
    if (!state_.playing_) {
        return;
    }
    if (pendingAudioPlayback_.identity.sequence) {
        applyQtPreviewPosition(pendingAudioPlayback_.second, false);
        if (previewCanvasUsesFrameSwappedPacing()) {
            requestNextDisplayRefreshPreviewFrame();
        } else {
            requestNextFixedIntervalPreviewFrame();
        }
        return;
    }
    double fallbackSecond = 0.0;
    bool hasAudioClock = false;
    const double second = playbackClockSecond(&fallbackSecond, &hasAudioClock);
    onQtPreviewTickAtSecond(second, fallbackSecond, hasAudioClock);
}

void miacode::runtime::PlaybackCoordinator::onQtPreviewTickAtSecond(double second, double fallbackSecond, bool hasAudioClock)
{
    if (!state_.playing_) {
        return;
    }
    if (state_.exportIntroPvSegmentActive_) {
        // The transport plays the 片头 PV segment: the second drives the intro,
        // not the chart, the timeline or the playback range.
        tickExportIntroPvSegment(second);
        if (state_.playing_) {
            if (previewCanvasUsesFrameSwappedPacing()) {
                requestNextDisplayRefreshPreviewFrame();
            } else {
                requestNextFixedIntervalPreviewFrame();
            }
        }
        return;
    }
    const bool diagEnabled = miacode::debug_options::previewFramePacingDiagnosticsEnabled();
    QElapsedTimer tickProfileTimer;
    qint64 syncMediaElapsedNs = 0;
    qint64 applyPositionElapsedNs = 0;
    qint64 drainEventsElapsedNs = 0;
    if (diagEnabled) {
        tickProfileTimer.start();
    }
    syncPreviewStageMediaRoutePlayback(second);
    if (diagEnabled) {
        syncMediaElapsedNs = tickProfileTimer.nsecsElapsed();
    }
    const double playbackEndSecond = previewPlaybackEndSeconds();
    if (playbackEndSecond > 0.0
        && second + kTimelineZeroSecondTolerance >= playbackEndSecond) {
        second = playbackEndSecond;
        applyQtPreviewPosition(second, true);
        if (!state_.playing_) {
            return;
        }
        finishQtPreviewPlaybackAndReturnToEntry();
        return;
    }

    const qint64 tickNowNs = state_.qtPreviewWatchdogElapsed_.nsecsElapsed();
    qint64 wallDeltaNs = 0;
    double playheadDeltaSeconds = 0.0;
    double fallbackDeltaSeconds = 0.0;
    double audioDeltaSeconds = 0.0;
    double expectedDeltaSeconds = 0.0;
    double speedRatio = 0.0;
    if (state_.qtPreviewFramePacingDiagLastTickNs_ >= 0
        && state_.qtPreviewFramePacingDiagLastTickSecond_ >= 0.0) {
        wallDeltaNs = qMax<qint64>(0, tickNowNs - state_.qtPreviewFramePacingDiagLastTickNs_);
        playheadDeltaSeconds = qMax(0.0, second - state_.qtPreviewFramePacingDiagLastTickSecond_);
        expectedDeltaSeconds =
            (static_cast<double>(wallDeltaNs) / 1000000000.0) * qMax(0.0, state_.previewPlaybackRate_);
        if (expectedDeltaSeconds > 1e-6) {
            speedRatio = playheadDeltaSeconds / expectedDeltaSeconds;
        }
        if (state_.qtPreviewFramePacingDiagLastTickFallbackSecond_ >= 0.0) {
            fallbackDeltaSeconds =
                qMax(0.0, fallbackSecond - state_.qtPreviewFramePacingDiagLastTickFallbackSecond_);
        }
        if (hasAudioClock && state_.qtPreviewFramePacingDiagLastTickAudioSecond_ >= 0.0) {
            audioDeltaSeconds =
                qMax(0.0, second - state_.qtPreviewFramePacingDiagLastTickAudioSecond_);
        }
    }
    state_.qtPreviewFramePacingDiagLastTickNs_ = tickNowNs;
    state_.qtPreviewFramePacingDiagLastTickSecond_ = second;
    state_.qtPreviewFramePacingDiagLastTickFallbackSecond_ = fallbackSecond;
    if (hasAudioClock) {
        state_.qtPreviewFramePacingDiagLastTickAudioSecond_ = second;
    } else {
        state_.qtPreviewFramePacingDiagLastTickAudioSecond_ = -1.0;
    }
    const double audioMinusFallbackSeconds = hasAudioClock ? (second - fallbackSecond) : 0.0;
    const bool largeStep = speedRatio > 1.5 && playheadDeltaSeconds > 0.0;
    const bool audioLargeStep =
        hasAudioClock
        && audioDeltaSeconds > 0.0
        && ((expectedDeltaSeconds > 1e-6 && audioDeltaSeconds > expectedDeltaSeconds * 1.5)
            || audioDeltaSeconds > 0.050);
    const qint64 beforeNotesNs = diagEnabled ? tickProfileTimer.nsecsElapsed() : 0;
    qint64 notesElapsedNs = 0;
    if (state_.scene_ != nullptr) {
        state_.scene_->notePreviewPacingTick(wallDeltaNs, playheadDeltaSeconds, speedRatio);
        state_.scene_->notePreviewClockMetrics(
            audioDeltaSeconds,
            playheadDeltaSeconds,
            audioMinusFallbackSeconds,
            hasAudioClock,
            audioLargeStep,
            largeStep
        );
        state_.scene_->noteTickForProfiling();
    }
    if (diagEnabled) {
        notesElapsedNs = tickProfileTimer.nsecsElapsed() - beforeNotesNs;
    }
    const qint64 beforeApplyNs = diagEnabled ? tickProfileTimer.nsecsElapsed() : 0;
    // Only the scene needs a lead for the time between sampling and presentation.
    const double presentationLead = miacode::debug_options::previewVisualLookaheadVsyncs()
        * (previewCanvasTargetFrameIntervalNs() / 1.0e9) * state_.previewPlaybackRate_;
    applyQtPreviewPosition(second, true, presentationLead);
    if (!state_.playing_) {
        return;
    }
    if (diagEnabled) {
        applyPositionElapsedNs = tickProfileTimer.nsecsElapsed() - beforeApplyNs;
    }
    const qint64 beforeDrainNs = diagEnabled ? tickProfileTimer.nsecsElapsed() : 0;
    maybeFireExportAuditionClockTicks(second);
    if (diagEnabled) {
        drainEventsElapsedNs = tickProfileTimer.nsecsElapsed() - beforeDrainNs;
    }
    if (diagEnabled && wallDeltaNs > 0) {
        const qint64 totalTickElapsedNs = tickProfileTimer.nsecsElapsed();
        const qint64 nowMs = state_.qtPreviewWatchdogElapsed_.elapsed();
        const qint64 sampleMs = miacode::debug_options::previewFramePacingDiagnosticSampleMs();
        // Rate-limit ALL tick log writes to sampleMs cadence (default 1s). Even "anomaly" log
        // events — largeStep / audioLargeStep — used to fire per-tick when audio jitters, and
        // each appendLine call is a GUI-thread mutex+file-write that can stall 0-50ms on slow
        // disk I/O. The classification is kept (still labeled tick_large_step vs tick_sample)
        // so we can see how often anomalies happen, but we only emit one log per sampleMs.
        const bool isAnomaly = largeStep || audioLargeStep;
        if (state_.qtPreviewFramePacingDiagLastTickLogMs_ < 0
            || nowMs - state_.qtPreviewFramePacingDiagLastTickLogMs_ >= sampleMs) {
            state_.qtPreviewFramePacingDiagLastTickLogMs_ = nowMs;
            qint64 previewTickCount = 0;
            if (state_.scene_ != nullptr) {
                const auto snapshot = state_.scene_->frameStateSnapshot();
                if (snapshot != nullptr) {
                    previewTickCount = snapshot->tickCount;
                }
            }
            appendPreviewFramePacingDiagLog(
                isAnomaly ? QStringLiteral("tick_large_step") : QStringLiteral("tick_sample"),
                QStringLiteral(
                    "tick=%1 wall_ms=%2 playhead_delta_ms=%3 speed_ratio=%4 second=%5 mode=%6 "
                    "fallback_delta_ms=%7 audio_delta_ms=%8 audio_minus_fallback_ms=%9 time_authority=%10 "
                    "tick_exec_ms=%11 sync_media_ms=%12 notes_ms=%13 apply_position_ms=%14 drain_events_ms=%15"
                )
                    .arg(previewTickCount)
                    .arg(static_cast<double>(wallDeltaNs) / 1000000.0, 0, 'f', 3)
                    .arg(playheadDeltaSeconds * 1000.0, 0, 'f', 3)
                    .arg(speedRatio, 0, 'f', 4)
                    .arg(second, 0, 'f', 6)
                    .arg(previewCanvasUsesFrameSwappedPacing()
                        ? QStringLiteral("display_refresh")
                        : QStringLiteral("fixed_interval"))
                    .arg(fallbackDeltaSeconds * 1000.0, 0, 'f', 3)
                    .arg(hasAudioClock ? QString::number(audioDeltaSeconds * 1000.0, 'f', 3) : QStringLiteral("na"))
                    .arg(hasAudioClock
                        ? QString::number(audioMinusFallbackSeconds * 1000.0, 'f', 3)
                        : QStringLiteral("na"))
                    .arg(hasAudioClock ? QStringLiteral("audio") : QStringLiteral("elapsed_fallback"))
                    .arg(static_cast<double>(totalTickElapsedNs) / 1000000.0, 0, 'f', 3)
                    .arg(static_cast<double>(syncMediaElapsedNs) / 1000000.0, 0, 'f', 3)
                    .arg(static_cast<double>(notesElapsedNs) / 1000000.0, 0, 'f', 3)
                    .arg(static_cast<double>(applyPositionElapsedNs) / 1000000.0, 0, 'f', 3)
                    .arg(static_cast<double>(drainEventsElapsedNs) / 1000000.0, 0, 'f', 3)
            );
        }
    }
    // NOTE: qtPreviewLastVisualTickNs_ is managed by advanceFixedIntervalGateAfterPresent BEFORE
    // the tick runs, using phase-locked advancement (prev + targetInterval). Assigning nowNs
    // here would push the baseline forward by the tick's work latency (2-5ms), causing every
    // other present at 60Hz to miss the gate and halving effective tick rate.
    if (previewCanvasUsesFrameSwappedPacing()) {
        requestNextDisplayRefreshPreviewFrame();
    } else {
        requestNextFixedIntervalPreviewFrame();
    }
}

void miacode::runtime::PlaybackCoordinator::jumpToNearestTimelineNote(double second, int lane)
{
    int line = 1;
    int col = 1;
    if (!resolveNearestTimelineNote(second, lane, &line, &col, nullptr)) {
        return;
    }
    if (!moveEditorCursorToTimelineLocation(line, col, true, true, true, false)) {
        return;
    }
}
