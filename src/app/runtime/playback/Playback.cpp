#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/services/ApplicationServices.h"
#include "app/services/EditorSyncController.h"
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
#include "timeline/view/State.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriPanelEntries.h"
#include "core/analysis/MuriStaticChecker.h"

#include <QtCore>
#include <QtGui>

#include <cstdio>
#include "app/runtime/playback/Playback.Internal.h"

using namespace miacode::runtime::shared;

using namespace miacode::runtime::playback_detail;

void miacode::runtime::PlaybackCoordinator::seekPreviewToSecond(double second, bool centerView)
{
    preview_.ensurePreviewStageMediaRouteInitialized();
    ensureAudioServicePrepared(state_);
    const double clampedSecond = qBound(0.0, second, previewDurationSeconds());
    // A chart seek leaves the negative intro region.
    if (state_.exportIntroRegionActive_) {
        exitExportIntroRegion();
    }
    if (state_.playing_ && state_.audioService_ != nullptr) {
        const double fromChartSecond = authoritativeAudioClockSecond();
        miacode::debug_log::appendLine(miacode::debug_log::Channel::Audio, QString(),
            QString("bass_clock_seek from_chart=%1 to_chart=%2 rate=%3 reason=playing_seek")
                .arg(fromChartSecond, 0, 'f', 6)
                .arg(clampedSecond, 0, 'f', 6)
                .arg(state_.previewPlaybackRate_, 0, 'f', 3));
        const AudioService::PlaybackSubmission submission =
            state_.audioService_->seekPlayback(clampedSecond, true);
        if (!submission.post.accepted) {
            appendPreviewPlaybackLog(QStringLiteral("playing_seek_submission_rejected"),
                QString("txn=%1 generation=%2 sequence=%3 error=%4")
                    .arg(submission.identity.transactionId)
                    .arg(submission.identity.generation)
                    .arg(submission.identity.sequence)
                    .arg(static_cast<int>(submission.post.error)));
            failPreviewAudioPlayback("playing_seek_submission_rejected");
            return;
        }
        trackAudioPlayback(submission.identity, clampedSecond, centerView);
        state_.qtPreviewPendingTimelineSecond_ = clampedSecond;
        state_.qtPreviewPendingTimelineCenterView_ = centerView;
        state_.qtPreviewTimelineDirty_ = true;
        state_.qtPreviewLastTimelineSecond_ = -1.0;
        if (state_.scene_ != nullptr) {
            state_.scene_->setPlayheadSeconds(clampedSecond, false);
        }
        publishPreviewPlayhead();
        appendPreviewPlaybackLog(QStringLiteral("playing_seek_requested"),
            QString("txn=%1 generation=%2 sequence=%3 visual=%4 fallback=%5")
                .arg(submission.identity.transactionId)
                .arg(submission.identity.generation)
                .arg(submission.identity.sequence)
                .arg(clampedSecond, 0, 'f', 6)
                .arg(submission.fallbackSecond, 0, 'f', 6));
        return;
    }
    if (state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_) {
        cancelPreviewStartupSync("seek_preview_to_second");
    }
    miacode::debug_log::appendLine(miacode::debug_log::Channel::Audio, QString(),
        QString("bass_clock_seek from_chart=%1 to_chart=%2 rate=%3 reason=paused_anchor")
            .arg(state_.pauseSecond_, 0, 'f', 6)
            .arg(clampedSecond, 0, 'f', 6)
            .arg(state_.previewPlaybackRate_, 0, 'f', 3));
    anchorQtPreviewPlaybackToSecond(clampedSecond, centerView);
}

void miacode::runtime::PlaybackCoordinator::seekPreviewDiscreteToSecond(double second, bool centerView)
{
    QElapsedTimer totalTimer;
    totalTimer.start();
    preview_.ensurePreviewStageMediaRouteInitialized();
    ensureAudioServicePrepared(state_);
    const double clampedSecond = qBound(0.0, second, previewDurationSeconds());
    // Leave the negative-time 片头 region on any discrete seek to a chart
    // position (see seekPreviewToSecond) — keeps the region flag from going
    // stale when an arrow/jump/stop lands the playhead back at chart >= 0.
    if (state_.exportIntroRegionActive_) {
        exitExportIntroRegion();
    }
    {
        const double fromChartSecond = authoritativeAudioClockSecond();
        miacode::debug_log::appendLine(miacode::debug_log::Channel::Audio, QString(),
            QString("bass_clock_seek from_chart=%1 to_chart=%2 rate=%3 reason=discrete")
                .arg(fromChartSecond, 0, 'f', 6)
                .arg(clampedSecond, 0, 'f', 6)
                .arg(state_.previewPlaybackRate_, 0, 'f', 3));
    }
    if (state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_) {
        cancelPreviewStartupSync("seek_preview_discrete_to_second");
    } else if (state_.playing_) {
        pauseQtPreviewPlaybackForReanchor();
    }

    pausePreviewStageMediaRoutePlayback();
    stopQtPreviewTimers();
    miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_, clampedSecond,
        playbackState_.playing_, "seek_preview_discrete_to_second");
    state_.pausedPreviewMediaSeekPending_ = false;
    state_.qtPreviewPendingTimelineSecond_ = clampedSecond;
    state_.qtPreviewPendingTimelineCenterView_ = centerView;
    state_.qtPreviewTimelineDirty_ = true;
    miacode::runtime::shared::writePreviewPlayingFlag(playbackState_, services_.shellNotifications(), false);
    services_.editorSync().setPlaybackActive(false);
    services_.analysis().setDiagnosticsDeferred(false);
    if (state_.scene_ != nullptr) {
        state_.scene_->setActivePlaybackProfilingEnabled(false);
    }
    invalidatePreviewFollowBindingCache();
    state_.activePreviewPlaybackTransactionId_ = 0;
    state_.qtPreviewAwaitingFrameSwap_ = false;
    state_.qtPreviewAwaitingFrameSwapSinceMs_ = -1;
    state_.qtPreviewAwaitingFrameSwapSinceNs_ = -1;
    state_.qtPreviewDisplayRefreshTickQueued_ = false;
    state_.qtPreviewDisplayRefreshConsecutiveWatchdogs_ = 0;
    state_.qtPreviewFixedAwaitingFrame_ = false;
    state_.qtPreviewFixedAwaitingFrameSinceMs_ = -1;
    state_.qtPreviewFixedAwaitingFrameSinceNs_ = -1;
    state_.qtPreviewFixedFrameTickQueued_ = false;
    state_.qtPreviewLastVisualTickNs_ = -1;
    state_.qtPreviewNextFixedTickDueNs_ = -1;
    state_.qtPreviewFixedTickOriginNs_ = -1;
    if (ui_.previewSeekDebounceTimer_ != nullptr) {
        ui_.previewSeekDebounceTimer_->stop();
    }

    QElapsedTimer visualTimer;
    visualTimer.start();
    const quint64 generation = requestPausedPreviewVisualSeek(clampedSecond, centerView, -1, false);
    const double visualElapsedMs = visualTimer.nsecsElapsed() / 1000000.0;
    double retainedResetElapsedMs = 0.0;
    if (state_.audioService_ != nullptr) {
        QElapsedTimer retainedResetTimer;
        retainedResetTimer.start();
        state_.audioService_->resetPlayback(clampedSecond);
        retainedResetElapsedMs = retainedResetTimer.nsecsElapsed() / 1000000.0;
    }
    scheduleDeferredPreviewUiTail(
        true, false, false, false, false, true, clampedSecond, true, state_.previewFollowEnabled_);

    if (!previewStageMediaRouteHasVideo()) {
        state_.pausedSeekMediaPending_ = false;
        state_.pausedSeekMediaAckGeneration_ = generation;
        appendPreviewInteractionLog(QStringLiteral("discrete_seek_complete"),
            QString("generation=%1 second=%2 elapsed_ms=%3 visual_ms=%4 retained_ms=%5 has_video=0")
                .arg(generation)
                .arg(clampedSecond, 0, 'f', 6)
                .arg(totalTimer.nsecsElapsed() / 1000000.0, 0, 'f', 3)
                .arg(visualElapsedMs, 0, 'f', 3)
                .arg(retainedResetElapsedMs, 0, 'f', 3));
        return;
    }

    QTimer::singleShot(0, &owner_, [this, generation, clampedSecond]() {
        if (generation != state_.pausedSeekGeneration_ || state_.playing_ || state_.pausedSeekMediaPending_) {
            return;
        }
        submitPausedMediaSeek(clampedSecond, generation);
    });
    appendPreviewInteractionLog(QStringLiteral("discrete_seek_complete"),
        QString("generation=%1 second=%2 elapsed_ms=%3 visual_ms=%4 retained_ms=%5 has_video=1")
            .arg(generation)
            .arg(clampedSecond, 0, 'f', 6)
            .arg(totalTimer.nsecsElapsed() / 1000000.0, 0, 'f', 3)
            .arg(visualElapsedMs, 0, 'f', 3)
            .arg(retainedResetElapsedMs, 0, 'f', 3));
}

void miacode::runtime::PlaybackCoordinator::applyPreviewPlaybackRate(double rate)
{
    preview_.ensurePreviewStageMediaRouteInitialized();
    const double clampedRate = qMax(0.25, rate);
    // Write the rate request before entering media or audio operations.
    {
        char buf[200];
        std::snprintf(buf, sizeof(buf), "ui/rate/enter from=%.3f requested=%.3f clamped=%.3f playing=%d",
            state_.previewPlaybackRate_, rate, clampedRate, state_.playing_ ? 1 : 0);
        miacode::oplog::appendStartupBeaconLine(buf);
    }
    if (qFuzzyCompare(state_.previewPlaybackRate_ + 1.0, clampedRate + 1.0)) {
        miacode::oplog::appendStartupBeaconLine("ui/rate/exit reason=noop_same_rate");
        return;
    }
    // Sample the chart position before changing the host playback rate.
    const double chartNow = authoritativeAudioClockSecond();
    const bool wasPlaying = state_.playing_;
    miacode::debug_log::appendLine(miacode::debug_log::Channel::Audio, QString(),
        QString("bass_clock_set_rate from=%1 to=%2 while_playing=%3 chart_now=%4")
            .arg(state_.previewPlaybackRate_, 0, 'f', 3)
            .arg(clampedRate, 0, 'f', 3)
            .arg(wasPlaying ? 1 : 0)
            .arg(chartNow, 0, 'f', 6));
    playbackState_.previewPlaybackRate_ = clampedRate;
    // Reanchor the host clock so the rate change preserves its current position.
    if (wasPlaying) {
        playbackState_.qtPreviewStartSecond_ = chartNow;
        playbackState_.qtPreviewElapsed_.restart();
        if (state_.audioService_ != nullptr) {
            state_.audioService_->armDeviceChangeCutoffClock(
                chartNow, state_.previewPlaybackRate_, state_.activePreviewPlaybackTransactionId_);
        }
    }
    miacode::oplog::appendStartupBeaconLine("ui/rate/qt_media_about_to_call");
    applyPreviewStageMediaRoutePlaybackRate(state_, state_.previewPlaybackRate_, "ui_rate_change");
    miacode::oplog::appendStartupBeaconLine("ui/rate/qt_media_returned");
    if (state_.audioService_ != nullptr) {
        if (wasPlaying) {
            // The audio worker updates music and the sound schedule in one transition.
            miacode::oplog::appendStartupBeaconLine("ui/rate/bass_live_about_to_call");
            state_.audioService_->changePlaybackRate(state_.previewPlaybackRate_, chartNow);
            miacode::oplog::appendStartupBeaconLine("ui/rate/bass_live_returned");
        } else {
            miacode::oplog::appendStartupBeaconLine("ui/rate/bass_paused_about_to_call");
            state_.audioService_->setPlaybackRate(state_.previewPlaybackRate_);
            miacode::oplog::appendStartupBeaconLine("ui/rate/bass_paused_returned");
            if (!state_.previewStartupSyncPending_ && !state_.previewLateVideoStartPending_
                && !state_.timeline_.latestTimelineNoteMarkers_.isEmpty()) {
                miacode::oplog::appendStartupBeaconLine("ui/rate/bass_apply_paused_about_to_call");
                state_.audioService_->configureTimeline(state_.timeline_.latestTimelineNoteMarkers_,
                    state_.previewPlaybackRate_, state_.previewTimingSettings_);
                miacode::oplog::appendStartupBeaconLine("ui/rate/bass_apply_paused_returned");
            }
        }
    }
    preferences_.savePortableState();
    // Restart a partially prepared session so it uses the new rate.
    if (state_.previewStartupSyncPending_) {
        miacode::oplog::appendStartupBeaconLine("ui/rate/restart_cycle_about_to_call");
        stopQtPreviewPlayback(true);
        startQtPreviewPlayback(state_.pauseSecond_, true);
        miacode::oplog::appendStartupBeaconLine("ui/rate/restart_cycle_returned");
    }
    miacode::oplog::appendStartupBeaconLine("ui/rate/exit reason=ok");
}

double miacode::runtime::PlaybackCoordinator::playbackClockSecond(double* wallSecond, bool* hasAudioClock) const
{
    const double elapsed = static_cast<double>(state_.qtPreviewElapsed_.nsecsElapsed()) / 1'000'000'000.0;
    const double fallback = state_.qtPreviewStartSecond_ + elapsed * state_.previewPlaybackRate_;
    const auto audio = state_.audioService_ != nullptr
        ? state_.audioService_->audibleChartPosition(state_.previewPlaybackRate_)
        : std::nullopt;
    if (wallSecond) *wallSecond = fallback;
    if (hasAudioClock) *hasAudioClock = audio.has_value();
    return audio.value_or(fallback);
}

double miacode::runtime::PlaybackCoordinator::authoritativeAudioClockSecond() const
{
    if (pendingAudioPlayback_.identity.sequence != 0) {
        return pendingAudioPlayback_.second;
    }
    return state_.playing_ ? playbackClockSecond(nullptr, nullptr) : state_.pauseSecond_;
}

bool miacode::runtime::PlaybackCoordinator::startQtPreviewPlayback(double second, bool resumeFromPause)
{
    state_.pendingPreviewPlaybackStart_ = false;
    if (!preparePreviewStartState()) {
        state_.pendingPreviewPlaybackStart_ = hasActiveDifficulty();
        state_.pendingPreviewPlaybackResumeFromPause_ = resumeFromPause;
        state_.pendingPreviewPlaybackRevision_ = state_.timeline_.timelineRevision_;
        state_.pendingPreviewPlaybackDifficultyId_ = activeDifficultyId();
        state_.pendingPreviewPlaybackSecond_ = qBound(0.0, second, previewDurationSeconds());
        return false;
    }

    cancelPreviewStartupSync("start_qt_preview_playback");
    preview_.ensurePreviewStageMediaRouteInitialized();
    const quint64 playbackTxn = ++state_.previewPlaybackTransactionCounter_;
    state_.activePreviewPlaybackTransactionId_ = playbackTxn;
    bool forceFreshAudioPrepare = false;
    if (state_.audioService_ != nullptr) {
        state_.audioService_->setPlaybackTransactionId(playbackTxn);
        // Only an explicit Play request reopens command submission after a physical
        // device cutoff. Reopen before applyLatestTimelinePreviewStateToPausedPreview()
        // so timeline configuration is accepted for the recovery play.
        forceFreshAudioPrepare = state_.audioService_->beginManualPlaybackAfterDeviceCutoff();
        ensureAudioServicePrepared(state_);
    }
    if (state_.previewStageMediaHost_ != nullptr) {
        state_.previewStageMediaHost_->setPlaybackTransactionId(playbackTxn);
    }
    // Reapply the current normal or audition mix on every play request.
    preview_.applyPreviewAudioSettingsToRuntime();
    applyLatestTimelinePreviewStateToPausedPreview();
    const double requestedSecond = qBound(0.0, second, previewDurationSeconds());
    if (state_.previewPendingPlayInteractionId_ != 0) {
        appendPreviewInteractionLog(QStringLiteral("play_dispatch"),
            QString("op=%1 source=%2 requested_second=%3 resume=%4")
                .arg(state_.previewPendingPlayInteractionId_)
                .arg(state_.previewPendingPlayInteractionSource_)
                .arg(requestedSecond, 0, 'f', 6)
                .arg(resumeFromPause ? 1 : 0));
    }
    const double startSecond = (!resumeFromPause && requestedSecond <= kTimelineZeroSecondTolerance)
        ? previewVisualLeadInStartSecond(state_.timeline_.latestTimelineNoteMarkers_, requestedSecond,
              state_.previewTapFlowSpeed_, state_.previewTouchFlowSpeed_)
        : requestedSecond;
    const bool hasVideoMedia = previewStageMediaRouteHasVideo();
    const auto applyPlaybackClockState = [this](double initialSecond) {
        playbackState_.qtPreviewStartSecond_ = initialSecond;
        miacode::runtime::shared::writePreviewPauseSecond(
            playbackState_.pauseSecond_, initialSecond, playbackState_.playing_, "start_qt_preview_playback");
        state_.qtPreviewLastTimelineSecond_ = initialSecond;
        state_.qtPreviewPendingTimelineSecond_ = initialSecond;
        state_.qtPreviewPendingTimelineCenterView_ = state_.previewProgressFollowEnabled_;
        state_.qtPreviewTimelineDirty_ = false;
        state_.qtPreviewFramePacingDiagLastTickNs_ = -1;
        state_.qtPreviewFramePacingDiagLastTickLogMs_ = -1;
        state_.qtPreviewFramePacingDiagLastRequestLogMs_ = -1;
        state_.qtPreviewFramePacingDiagLastPresentLogMs_ = -1;
        state_.qtPreviewFramePacingDiagLastTickSecond_ = -1.0;
        state_.qtPreviewFramePacingDiagLastTickFallbackSecond_ = -1.0;
        state_.qtPreviewFramePacingDiagLastTickAudioSecond_ = -1.0;
        state_.qtPreviewDisplayRefreshFrameRequestSeq_ = 0;
        state_.qtPreviewDisplayRefreshFramePresentSeq_ = 0;
        state_.qtPreviewDisplayRefreshConsecutiveWatchdogs_ = 0;
    };

    state_.qtPreviewPlaybackReturnSecond_ = requestedSecond;
    const double playbackEndSecond = qMax(0.0, previewPlaybackEndSeconds());
    state_.qtPreviewPlaybackEndSecond_ =
        rangePlaybackEndSeconds_ > 0.0 ? rangePlaybackEndSeconds_ : playbackEndSecond;
    applyPreviewStageMediaRoutePlaybackRate(state_, state_.previewPlaybackRate_, "playback_start_prepare");
    state_.pausedSeekMediaPending_ = false;
    state_.pausedSeekMediaSubmittedGeneration_ = 0;
    state_.pausedSeekMediaAckGeneration_ = 0;
    playbackState_.previewStartupSyncPending_ = true;
    playbackState_.previewLateVideoStartPending_ = false;
    state_.previewStartupVideoPrepareStarted_ = state_.previewStageMediaHost_ != nullptr;
    state_.previewStartupVideoPrepared_ = false;
    appendPreviewPlaybackLog(QStringLiteral("start_request"),
        QString("txn=%1 requested=%2 resume=%3 rate=%4 has_video=%5 duration=%6")
            .arg(playbackTxn)
            .arg(startSecond, 0, 'f', 6)
            .arg(resumeFromPause ? 1 : 0)
            .arg(state_.previewPlaybackRate_, 0, 'f', 3)
            .arg(hasVideoMedia ? 1 : 0)
            .arg(previewDurationSeconds(), 0, 'f', 6));

    if (!state_.audioService_ || (!state_.audioServicePrepared_ && !state_.audioServicePreparationSequence_)) {
        failPreviewAudioPlayback("audio_load_rejected");
        return false;
    }
    const auto submission = state_.audioService_->startPlayback(
        startSecond, resumeFromPause && !forceFreshAudioPrepare, state_.previewPlaybackRate_);
    if (!submission.post.accepted) {
        failPreviewAudioPlayback("audio_submission_rejected");
        return false;
    }
    trackAudioPlayback(submission.identity, startSecond, state_.previewProgressFollowEnabled_);
    applyPlaybackClockState(startSecond);
    state_.pausedPreviewMediaSeekPending_ = false;
    state_.qtPreviewPendingTimelineSecond_ = startSecond;
    state_.qtPreviewPendingTimelineCenterView_ = state_.previewProgressFollowEnabled_;
    state_.qtPreviewTimelineDirty_ = true;
    state_.qtPreviewLastTimelineSecond_ = -1.0;
    if (state_.timeline_.stateBridge_ != nullptr) {
        state_.timeline_.stateBridge_->setPlaybackEntrySeconds(state_.qtPreviewPlaybackReturnSecond_);
        state_.timeline_.stateBridge_->setPlayheadUpperLimitSeconds(state_.qtPreviewPlaybackEndSecond_);
        state_.timeline_.stateBridge_->setPlayheadSeconds(
            startSecond, state_.previewProgressFollowEnabled_);
    }
    if (state_.scene_ != nullptr) {
        if (!resumeFromPause) {
            state_.scene_->resetProfilingSession();
        }
        state_.scene_->setPlayheadSeconds(startSecond, true);
    }
    if (state_.previewStageMediaHost_ != nullptr) {
        state_.previewStageMediaHost_->preparePlaybackStart(startSecond, playbackTxn);
    }
    return true;
}

void miacode::runtime::PlaybackCoordinator::finishQtPreviewPlaybackAndReturnToEntry()
{
    stopQtPreviewPlayback(true);
    if (rangePlaybackEndSeconds_ > 0.0) {
        if (rangePlaybackStartSeconds_ <= kTimelineZeroSecondTolerance && exportIntroEnabled()) {
            enterExportIntroRegion(exportIntroLowerBoundSeconds());
        } else {
            seekPreviewToSecond(rangePlaybackStartSeconds_, true);
        }
    }
    playbackState_.previewTransportState_ = miacode::PlaybackTransportState::Stopped;
    publishPreviewPlayhead();
}

void miacode::runtime::PlaybackCoordinator::stopQtPreviewPlayback(bool keepPosition)
{
    const bool wasPlaying = state_.playing_;
    const bool hadStartupSync = state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_;
    const quint64 playbackTxn = state_.activePreviewPlaybackTransactionId_;
    miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_,
        authoritativeAudioClockSecond(), playbackState_.playing_, "stop_qt_preview_playback");
    cancelPreviewStartupSync("stop_qt_preview_playback");
    pausePreviewStageMediaRoutePlayback();
    stopQtPreviewTimers();
    if (!keepPosition) {
        miacode::runtime::shared::writePreviewPauseSecond(
            playbackState_.pauseSecond_, 0.0, playbackState_.playing_, "stop_qt_preview_playback");
    }
    state_.pausedPreviewMediaSeekPending_ = false;
    if (wasPlaying || hadStartupSync) {
        appendPreviewPlaybackLog(QStringLiteral("stop"),
            QString("txn=%1 keep_position=%2 pause_second=%3")
                .arg(playbackTxn)
                .arg(keepPosition ? 1 : 0)
                .arg(state_.pauseSecond_, 0, 'f', 6));
        state_.qtPreviewPendingTimelineSecond_ = state_.pauseSecond_;
        // Spec: 任意 → 点击停止 → 停止位 (= 暂停-R 且 R = L), Timeline 聚焦 R.
        // Stop must request R-centring so the timeline jumps back to
        // L=R = the playback entry point.
        state_.qtPreviewPendingTimelineCenterView_ = true;
        state_.qtPreviewTimelineDirty_ = true;
    }
    miacode::runtime::shared::writePreviewPlayingFlag(playbackState_, services_.shellNotifications(), false);
    services_.editorSync().setPlaybackActive(false);
    services_.analysis().setDiagnosticsDeferred(false);
    if (state_.scene_ != nullptr) {
        state_.scene_->setActivePlaybackProfilingEnabled(false);
    }
    invalidatePreviewFollowBindingCache();
    state_.activePreviewPlaybackTransactionId_ = 0;
    state_.qtPreviewAwaitingFrameSwap_ = false;
    state_.qtPreviewAwaitingFrameSwapSinceMs_ = -1;
    state_.qtPreviewAwaitingFrameSwapSinceNs_ = -1;
    state_.qtPreviewDisplayRefreshTickQueued_ = false;
    state_.qtPreviewDisplayRefreshConsecutiveWatchdogs_ = 0;
    state_.qtPreviewFixedAwaitingFrame_ = false;
    state_.qtPreviewFixedAwaitingFrameSinceMs_ = -1;
    state_.qtPreviewFixedAwaitingFrameSinceNs_ = -1;
    state_.qtPreviewFixedFrameTickQueued_ = false;
    state_.qtPreviewLastVisualTickNs_ = -1;
    state_.qtPreviewNextFixedTickDueNs_ = -1;
    state_.qtPreviewFixedTickOriginNs_ = -1;
    requestPausedPreviewSeek(state_.pauseSecond_, false, true);
    if (state_.audioService_ != nullptr) {
        state_.audioService_->disarmDeviceChangeCutoffClock();
        state_.audioService_->resetPlayback(state_.pauseSecond_);
    }
    publishPreviewPlayhead();
    scheduleDeferredPreviewUiTail(
        true, true, true, wasPlaying, true, false, state_.pauseSecond_, false, false);
}
