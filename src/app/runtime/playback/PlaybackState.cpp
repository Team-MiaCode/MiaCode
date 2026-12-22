#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/services/ApplicationServices.h"
#include "app/services/EditorSyncController.h"
#include "app/runtime/Shared.h"

#include "audio/AudioService.h"
#include "core/chart/parser/SimaiParser.h"
#include "app/quick_shell/QuickShellPreviewCompositeSurface.h"
#include "core/chart/ChartAssetPaths.h"
#include "common/DebugLog.h"
#include "common/ProcessDiagnostics.h"
#include "common/DebugOptions.h"
#include "common/OperationLog.h"
#include "core/video/PreviewGameplayConfig.h"
#include "core/video/PreviewInteractionConfig.h"
#include "audio/playback/PlaybackFlowPolicy.h"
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

void miacode::runtime::PlaybackCoordinator::cancelPreviewStartupSync(const char* cause)
{
    const bool hadStartup = state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_;
    const bool startInFlight = state_.previewStartupSyncPending_ && pendingAudioPlayback_.identity.sequence;
    audioStartTimer_.stop();
    pendingAudioPlayback_ = {};
    const bool hadPendingPause = state_.previewPendingManualPauseSequence_ != 0
        || (state_.previewPendingDevicePauseToken_ != 0 && !state_.previewDevicePauseSubmissionInProgress_);
    if (!hadStartup && !hadPendingPause) {
        return;
    }
    if (hadStartup) {
        const quint64 playbackTxn = state_.activePreviewPlaybackTransactionId_;
        appendPreviewPlaybackLog(QStringLiteral("cancel"),
            QString("txn=%1 pending=%2 late_video_pending=%3")
                .arg(playbackTxn)
                .arg(state_.previewStartupSyncPending_ ? 1 : 0)
                .arg(state_.previewLateVideoStartPending_ ? 1 : 0));
        // The worker may have started while its completion is queued on the GUI.
        if (startInFlight && state_.audioService_ && !state_.audioService_->isDeviceCutoffActive()) {
            state_.audioService_->stopAll();
        }
        if (state_.previewStageMediaHost_ != nullptr) {
            state_.previewStageMediaHost_->cancelPreparedPlaybackStart(playbackTxn);
        }
        playbackState_.previewStartupSyncPending_ = false;
        playbackState_.previewLateVideoStartPending_ = false;
        state_.previewStartupVideoPrepareStarted_ = false;
        state_.previewStartupVideoPrepared_ = false;
    }
    if (hadPendingPause) {
        appendPreviewPlaybackLog(QStringLiteral("pause_completion_superseded"),
            QString("cause=%1 manual_generation=%2 manual_txn=%3 manual_sequence=%4 manual_visual=%5 "
                    "device_token=%6 next_txn=%7")
                .arg(QString::fromLatin1(cause != nullptr ? cause : "unknown"))
                .arg(state_.previewPendingManualPauseGeneration_)
                .arg(state_.previewPendingManualPauseTransactionId_)
                .arg(state_.previewPendingManualPauseSequence_)
                .arg(state_.previewPendingManualPauseWallSecond_, 0, 'f', 6)
                .arg(state_.previewPendingDevicePauseToken_)
                .arg(state_.activePreviewPlaybackTransactionId_));
        state_.previewPendingManualPauseGeneration_ = 0;
        state_.previewPendingManualPauseTransactionId_ = 0;
        state_.previewPendingManualPauseSequence_ = 0;
        if (!state_.previewDevicePauseSubmissionInProgress_) {
            state_.previewPendingDevicePauseGeneration_ = 0;
            state_.previewPendingDevicePauseTransactionId_ = 0;
            state_.previewPendingDevicePauseSequence_ = 0;
            state_.previewPendingDevicePauseToken_ = 0;
        }
    }
}

void miacode::runtime::PlaybackCoordinator::handlePreviewStartupVideoPrepared(
    double second, quint64 transactionId)
{
    if (transactionId != state_.activePreviewPlaybackTransactionId_) {
        appendPreviewPlaybackLog(QStringLiteral("weak_video_prepare_drop"),
            QString("txn=%1 active_txn=%2 second=%3")
                .arg(transactionId)
                .arg(state_.activePreviewPlaybackTransactionId_)
                .arg(second, 0, 'f', 6));
        return;
    }
    if (!state_.previewStartupSyncPending_ && !state_.previewLateVideoStartPending_) {
        appendPreviewPlaybackLog(QStringLiteral("weak_video_prepare_drop"),
            QString("txn=%1 second=%2 reason=inactive").arg(transactionId).arg(second, 0, 'f', 6));
        return;
    }

    state_.previewStartupVideoPrepared_ = true;
    appendPreviewPlaybackLog(QStringLiteral("weak_video_prepared"),
        QString("txn=%1 second=%2 committed=%3")
            .arg(transactionId)
            .arg(second, 0, 'f', 6)
            .arg(state_.playing_ ? 1 : 0));
    if (state_.playing_ && state_.previewLateVideoStartPending_
        && state_.previewStageMediaHost_ != nullptr) {
        const double currentSecond = authoritativeAudioClockSecond();
        state_.previewStageMediaHost_->commitPreparedPlaybackStart(currentSecond);
        playbackState_.previewLateVideoStartPending_ = false;
        appendPreviewPlaybackLog(QStringLiteral("late_video_start_after_commit"),
            QString("txn=%1 second=%2").arg(transactionId).arg(currentSecond, 0, 'f', 6));
    }
}

void miacode::runtime::PlaybackCoordinator::trackAudioPlayback(
    const miacode::audio::CommandIdentity& identity, double second, bool centerView)
{
    pendingAudioPlayback_ = {identity, second, centerView};
    audioStartTimer_.start(std::chrono::milliseconds(500));
}

void miacode::runtime::PlaybackCoordinator::handlePreviewAudioPlaybackStarted(
    const miacode::audio::AudioCompletion& completion)
{
    using namespace miacode::audio;
    const bool seeking = completion.kind == CommandKind::SeekRetained;
    const auto pending = pendingAudioPlayback_;
    const auto& id = completion.identity;
    if (!identity_.active() || !pending.identity.sequence || !state_.audioService_
        || (seeking ? !state_.playing_ : !state_.previewStartupSyncPending_)
        || id.sequence != pending.identity.sequence || id.generation != pending.identity.generation
        || id.assetGeneration != pending.identity.assetGeneration
        || id.transactionId != pending.identity.transactionId
        || id.transactionId != state_.activePreviewPlaybackTransactionId_) {
        return;
    }
    if (state_.audioService_->isDeviceCutoffActive()) {
        // The native pause owns this interruption and carries the captured playhead.
        return;
    }
    appendPreviewPlaybackLog(QStringLiteral("audio_start_result"),
        QString("txn=%1 generation=%2 sequence=%3 seek=%4 success=%5 wait_ms=%6 work_ms=%7 error=%8 detail=%9")
            .arg(id.transactionId).arg(id.generation).arg(id.sequence).arg(seeking)
            .arg(completion.success).arg(completion.queueDelayNs / 1.0e6, 0, 'f', 3)
            .arg(completion.executionDurationNs / 1.0e6, 0, 'f', 3)
            .arg(static_cast<int>(completion.error)).arg(completion.detail));
    if (!completion.success || completion.commitMonotonicNs <= 0
        || !acceptsPlaybackCompletion(state_.audioService_->playbackGeneration(),
            state_.audioService_->assetGeneration(), state_.activePreviewPlaybackTransactionId_, completion)) {
        failPreviewAudioPlayback("audio_start_failed", completion.nativeErrorCode);
        return;
    }

    audioStartTimer_.stop();
    pendingAudioPlayback_ = {};
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const double elapsed = std::chrono::duration<double>(
        now - std::chrono::nanoseconds(completion.commitMonotonicNs)).count();
    const double rate = state_.previewPlaybackRate_;
    const double second = state_.audioService_->audibleChartPosition(rate).value_or(
        completion.value + qMax(0.0, elapsed) * rate);
    if (seeking) {
        playbackState_.qtPreviewStartSecond_ = second;
        playbackState_.qtPreviewElapsed_.restart();
        state_.audioService_->armDeviceChangeCutoffClock(second, rate, id.transactionId);
        if (state_.previewStageMediaHost_ && previewStageMediaRouteHasVideo()) {
            state_.previewStageMediaHost_->cancelPreparedPlaybackStart(id.transactionId);
            playbackState_.previewLateVideoStartPending_ = false;
            state_.previewStageMediaHost_->startPlayback(second);
        }
        applyQtPreviewPosition(second, pending.centerView);
    } else {
        playbackState_.previewStartupSyncPending_ = false;
        playbackState_.previewLateVideoStartPending_ =
            state_.previewStartupVideoPrepareStarted_ && !state_.previewStartupVideoPrepared_;
        if (state_.previewStageMediaHost_ && state_.previewStartupVideoPrepared_) {
            state_.previewStageMediaHost_->commitPreparedPlaybackStart(second);
        }
        finalizeQtPreviewPlaybackStart(second);
    }
    if (completion.audioEngineUnavailable) {
        noticeAudioProblem("preview.audio_unavailable.message", completion.nativeErrorCode);
    } else if (completion.nativeErrorCode && !state_.audioService_->hasMusic()) {
        noticeAudioProblem("preview.music_unavailable.message", completion.nativeErrorCode);
    }
}

void miacode::runtime::PlaybackCoordinator::handlePreviewAudioInterrupted(
    quint64 transaction, quint64 generation, double second, int error)
{
    if (!state_.playing_ || !state_.audioService_ || state_.audioService_->isDeviceCutoffActive()
        || state_.activePreviewPlaybackTransactionId_ != transaction
        || generation != state_.audioService_->playbackGeneration()) {
        return;
    }
    playbackState_.qtPreviewStartSecond_ = second;
    playbackState_.qtPreviewElapsed_.restart();
    failPreviewAudioPlayback("audio_output_interrupted", error);
}

void miacode::runtime::PlaybackCoordinator::failPreviewAudioPlayback(const char* reason, int nativeErrorCode)
{
    appendPreviewPlaybackLog(QString::fromLatin1(reason),
        QString("txn=%1 sequence=%2 native_error=%3").arg(state_.activePreviewPlaybackTransactionId_)
            .arg(pendingAudioPlayback_.identity.sequence).arg(nativeErrorCode));
    if (state_.playing_) {
        pauseQtPreviewPlaybackExact();
    } else {
        cancelPreviewStartupSync(reason);
        state_.activePreviewPlaybackTransactionId_ = 0;
        playbackState_.previewTransportState_ = miacode::PlaybackTransportState::Paused;
        publishPreviewPlayhead();
    }
    state_.previewPendingPlayInteractionId_ = 0;
    state_.previewPendingPlayInteractionSource_.clear();
    updatePauseButtonAppearance();
    noticeAudioProblem("preview.audio_failed.message", nativeErrorCode);
}

void miacode::runtime::PlaybackCoordinator::noticeAudioProblem(const char* messageId, int nativeErrorCode)
{
    auto text = miacode::localizedText(messageId);
    if (nativeErrorCode != 0) {
        text = text + QStringLiteral(" ")
            + miacode::localizedText("preview.audio_unavailable.error_code").arg(nativeErrorCode);
    }
    services_.uiRequests().postToast(miacode::NoticeSeverity::Warning, text);
}

void miacode::runtime::PlaybackCoordinator::pauseOrCancelForOutputDeviceChange()
{
    if (state_.playing_) {
        pauseQtPreviewPlaybackExact();
        updatePauseButtonAppearance();
    } else if (state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_) {
        cancelPreviewStartupSync("output_device_changed");
        updatePauseButtonAppearance();
    }
}

void miacode::runtime::PlaybackCoordinator::handlePreviewRetainedPlaybackCompleted(
    const miacode::audio::AudioCompletion& completion)
{
    using namespace miacode::audio;
    using namespace miacode::audio::playback_flow;

    if (completion.kind == CommandKind::ManualPause || completion.kind == CommandKind::DeviceChangePause) {
        const PauseKind pauseKind =
            completion.kind == CommandKind::ManualPause ? PauseKind::Manual : PauseKind::DeviceChange;
        PauseState pending;
        pending.currentGeneration = state_.audioService_ != nullptr
            ? state_.audioService_->playbackGeneration()
            : (pauseKind == PauseKind::Manual ? state_.previewPendingManualPauseGeneration_
                                              : state_.previewPendingDevicePauseGeneration_);
        pending.deviceSequence = state_.previewAudioDeviceChangeSequence_;
        pending.pendingManualPauseGeneration = state_.previewPendingManualPauseGeneration_;
        pending.pendingManualPauseTransactionId = state_.previewPendingManualPauseTransactionId_;
        pending.pendingManualPauseSequence = state_.previewPendingManualPauseSequence_;
        pending.manualPauseVisualSecond = state_.previewPendingManualPauseWallSecond_;
        pending.pendingDevicePauseGeneration = state_.previewPendingDevicePauseGeneration_;
        pending.pendingDevicePauseTransactionId = state_.previewPendingDevicePauseTransactionId_;
        pending.pendingDevicePauseSequence = state_.previewPendingDevicePauseSequence_;
        pending.pendingDevicePauseToken = state_.previewPendingDevicePauseToken_;
        pending.devicePauseVisualSecond = state_.previewPendingDevicePauseWallSecond_;
        pending.visualSecond = state_.pauseSecond_;
        pending.authoritativeRetainedSecond = state_.previewRetainedAuthoritativeSecond_;
        pending.retainedMode = state_.previewRetainedPlaybackMode_;
        pending.retainedMusicState = state_.previewRetainedBgmState_;

        const bool degraded = !completion.success || state_.audioService_ == nullptr
            || !state_.audioService_->outputAvailable();
        const PauseDecision decision = decidePauseCompletion(pending,
            PauseCompletion{
                pauseKind,
                completion.identity.generation,
                completion.identity.transactionId,
                completion.identity.sequence,
                completion.identity.deviceSequence,
                completion.identity.pauseToken,
                completion.pauseResult.pauseSecond,
                static_cast<int>(completion.pauseResult.retainedMode),
                static_cast<int>(completion.pauseResult.retainedMusicState),
                completion.success,
                degraded,
            });
        if (!decision.matchesPending) {
            appendPreviewPlaybackLog(QStringLiteral("pause_completion_drop"),
                QString("kind=%1 txn=%2 generation=%3 sequence=%4 token=%5 reason=%6 "
                        "manual_pending=%7 device_pending=%8")
                    .arg(static_cast<int>(completion.kind))
                    .arg(completion.identity.transactionId)
                    .arg(completion.identity.generation)
                    .arg(completion.identity.sequence)
                    .arg(completion.identity.pauseToken)
                    .arg(QString::fromLatin1(pauseCompletionRejectionLabel(decision.rejectionReason)))
                    .arg(state_.previewPendingManualPauseSequence_)
                    .arg(state_.previewPendingDevicePauseToken_));
            return;
        }

        state_.previewPendingManualPauseGeneration_ = decision.state.pendingManualPauseGeneration;
        state_.previewPendingManualPauseTransactionId_ = decision.state.pendingManualPauseTransactionId;
        state_.previewPendingManualPauseSequence_ = decision.state.pendingManualPauseSequence;
        state_.previewPendingDevicePauseGeneration_ = decision.state.pendingDevicePauseGeneration;
        state_.previewPendingDevicePauseTransactionId_ = decision.state.pendingDevicePauseTransactionId;
        state_.previewPendingDevicePauseSequence_ = decision.state.pendingDevicePauseSequence;
        state_.previewPendingDevicePauseToken_ = decision.state.pendingDevicePauseToken;
        if (pauseKind == PauseKind::Manual) {
            if (!decision.commitsRetainedState) {
                appendPreviewPlaybackLog(QStringLiteral("manual_pause_completion_failed"),
                    QString("txn=%1 generation=%2 sequence=%3 success=%4 error=%5 detail=%6")
                        .arg(completion.identity.transactionId)
                        .arg(completion.identity.generation)
                        .arg(completion.identity.sequence)
                        .arg(completion.success ? 1 : 0)
                        .arg(static_cast<int>(completion.error))
                        .arg(completion.detail));
                return;
            }
            const double wallSecond = state_.previewPendingManualPauseWallSecond_;
            state_.previewRetainedAuthoritativeSecond_ = decision.state.authoritativeRetainedSecond;
            state_.previewRetainedPlaybackMode_ = decision.state.retainedMode;
            state_.previewRetainedBgmState_ = decision.state.retainedMusicState;
            appendPreviewPlaybackLog(QStringLiteral("manual_pause_completion_accepted"),
                QString(
                    "txn=%1 generation=%2 sequence=%3 visual_second=%4 backend_second=%5 delta_ms=%6 retained_mode=%7 retained_bgm=%8")
                    .arg(completion.identity.transactionId)
                    .arg(completion.identity.generation)
                    .arg(completion.identity.sequence)
                    .arg(wallSecond, 0, 'f', 6)
                    .arg(completion.pauseResult.pauseSecond, 0, 'f', 6)
                    .arg((completion.pauseResult.pauseSecond - wallSecond) * 1000.0, 0, 'f', 3)
                    .arg(state_.previewRetainedPlaybackMode_)
                    .arg(state_.previewRetainedBgmState_));
            return;
        }

        appendPreviewPlaybackLog(QStringLiteral("device_change_pause_completion_accepted"),
            QString(
                "txn=%1 generation=%2 sequence=%3 token=%4 visual_second=%5 backend_second=%6 delta_ms=%7 success=%8")
                .arg(completion.identity.transactionId)
                .arg(completion.identity.generation)
                .arg(completion.identity.sequence)
                .arg(completion.identity.pauseToken)
                .arg(state_.previewPendingDevicePauseWallSecond_, 0, 'f', 6)
                .arg(completion.pauseResult.pauseSecond, 0, 'f', 6)
                .arg((completion.pauseResult.pauseSecond - state_.previewPendingDevicePauseWallSecond_)
                        * 1000.0,
                    0, 'f', 3)
                .arg(completion.success ? 1 : 0));
        return;
    }

    if (completion.kind == CommandKind::SeekRetained) {
        handlePreviewAudioPlaybackStarted(completion);
    }
}

void miacode::runtime::PlaybackCoordinator::stopQtPreviewTimers()
{
    if (ui_.previewSeekDebounceTimer_ != nullptr) {
        ui_.previewSeekDebounceTimer_->stop();
    }
    if (ui_.qtPreviewTimer_ != nullptr) {
        ui_.qtPreviewTimer_->stop();
    }
    if (ui_.qtPreviewTimelineTimer_ != nullptr) {
        ui_.qtPreviewTimelineTimer_->stop();
    }
    if (ui_.previewStatsUiTimer_ != nullptr) {
        ui_.previewStatsUiTimer_->stop();
    }
    // Forget the render-cadence liveness marker so the next playback starts on the watchdog
    // and only hands the sampling phase over once a real afterAnimating tick has arrived.
    // Dropping the cadence flag also lets the timeline window go idle again when paused.
    state_.qtPreviewLastTimelineCadenceMs_ = -1;
    state_.qtPreviewLastTimelineCadenceFlushNs_ = -1;
    if (state_.timeline_.stateBridge_ != nullptr) {
        state_.timeline_.stateBridge_->setPlaybackCadenceActive(false);
    }
    setPreviewFixedTimerHighResolutionActive(state_, false);
}

void miacode::runtime::PlaybackCoordinator::finalizeQtPreviewPlaybackStart(double effectiveStartSecond)
{
    state_.pausedPreviewMediaSeekPending_ = false;
    // Position the clock count-in cursor for this playback start (skips ticks before
    // the start second without replaying them; the downbeat at 0 fires on the first
    // tick after the 片头 hand-off).
    resetExportAuditionClockCursor(effectiveStartSecond);
    playbackState_.qtPreviewStartSecond_ = effectiveStartSecond;
    miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_, effectiveStartSecond,
        playbackState_.playing_, "finalize_qt_preview_playback_start");
    playbackState_.qtPreviewElapsed_.restart();
    miacode::runtime::shared::writePreviewPlayingFlag(playbackState_, services_.shellNotifications(), true);
    services_.editorSync().setPlaybackActive(true);
    services_.analysis().setDiagnosticsDeferred(true);
    if (state_.audioService_ != nullptr) {
        state_.audioService_->armDeviceChangeCutoffClock(
            effectiveStartSecond, state_.previewPlaybackRate_, state_.activePreviewPlaybackTransactionId_);
    }
    // Correlate playback memory growth with the next timeline render sample.
    if (miacode::debug_options::runtimeDebugOutputEnabled()) {
        miacode::diag::leak_gauge::notePlayStartPrivateBytes(miacode::diag::processPrivateBytes());
        miacode::diag::leak_gauge::markPlayStartTimelinePresents();
    }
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
    state_.qtPreviewFramePacingDiagLastFixedGateLogMs_ = -1;
    resetQtPreviewFixedFramePacing();
    // Doc 4.4: activate active-playback profiling so realtime FPS stats aren't polluted by
    // paused/closed-window intervals.
    if (state_.scene_ != nullptr) {
        state_.scene_->setActivePlaybackProfilingEnabled(true);
    }
    setPreviewFixedTimerHighResolutionActive(state_, !previewCanvasUsesFrameSwappedPacing());
    if (state_.scene_ != nullptr && previewCanvasUsesFrameSwappedPacing()) {
        requestNextDisplayRefreshPreviewFrame();
    } else {
        requestNextFixedIntervalPreviewFrame();
    }
    // Start on the watchdog: the first afterAnimating tick claims the sampling phase.
    state_.qtPreviewLastTimelineCadenceMs_ = -1;
    state_.qtPreviewLastTimelineCadenceFlushNs_ = -1;
    if (state_.timeline_.stateBridge_ != nullptr) {
        state_.timeline_.stateBridge_->setPlaybackCadenceActive(true);
    }
    if (ui_.qtPreviewTimelineTimer_ != nullptr && !ui_.qtPreviewTimelineTimer_->isActive()) {
        ui_.qtPreviewTimelineTimer_->start();
    }
    if (ui_.previewStatsUiTimer_ != nullptr && !ui_.previewStatsUiTimer_->isActive()) {
        ui_.previewStatsUiTimer_->start();
    }
    invalidatePreviewFollowBindingCache();
    syncEditorCursorToPreviewSecond(effectiveStartSecond, false);
    publishPreviewPlayhead();
    scheduleDeferredPreviewUiTail(true, false, false, false, true, false, effectiveStartSecond, false, false);
    if (state_.previewPendingPlayInteractionId_ != 0) {
        appendPreviewInteractionLog(QStringLiteral("play_complete"),
            QString("op=%1 source=%2 effective_second=%3 txn=%4")
                .arg(state_.previewPendingPlayInteractionId_)
                .arg(state_.previewPendingPlayInteractionSource_)
                .arg(effectiveStartSecond, 0, 'f', 6)
                .arg(state_.activePreviewPlaybackTransactionId_));
        state_.previewPendingPlayInteractionId_ = 0;
        state_.previewPendingPlayInteractionSource_.clear();
    }
}

void miacode::runtime::PlaybackCoordinator::submitManualPause(quint64 transaction, double second)
{
    const AudioService::PauseSubmission request =
        state_.audioService_->requestManualPause(transaction, second);
    if (request.post.accepted) {
        state_.previewPendingManualPauseGeneration_ = request.identity.generation;
        state_.previewPendingManualPauseTransactionId_ = request.identity.transactionId;
        state_.previewPendingManualPauseSequence_ = request.identity.sequence;
        state_.previewPendingManualPauseWallSecond_ = request.visualFallbackSecond;
        appendPreviewPlaybackLog(QStringLiteral("manual_pause_submitted"),
            QString("txn=%1 generation=%2 sequence=%3 visual_second=%4")
                .arg(request.identity.transactionId)
                .arg(request.identity.generation)
                .arg(request.identity.sequence)
                .arg(request.visualFallbackSecond, 0, 'f', 6));
    } else {
        state_.audioService_->stopAll();
        noticeAudioProblem("preview.audio_failed.message", 0);
        appendPreviewPlaybackLog(QStringLiteral("manual_pause_submission_rejected"),
            QString("txn=%1 error=%2").arg(transaction).arg(static_cast<int>(request.post.error)));
    }
}

void miacode::runtime::PlaybackCoordinator::pauseQtPreviewPlaybackExact(
    PauseSecondSource pauseSecondSource, bool centerTimeline)
{
    const bool wasPlaying = state_.playing_;
    const quint64 playbackTxn = state_.activePreviewPlaybackTransactionId_;
    const bool deviceChangePause = pauseSecondSource == PauseSecondSource::AudioPosition
        || pauseSecondSource == PauseSecondSource::NativeDeviceCutoff;
    const bool nativeDeviceCutoff = pauseSecondSource == PauseSecondSource::NativeDeviceCutoff;
    if (!wasPlaying && state_.previewStartupSyncPending_) {
        cancelPreviewStartupSync("pause_during_start");
        state_.activePreviewPlaybackTransactionId_ = 0;
        pausePreviewStageMediaRoutePlayback();
        publishPreviewPlayhead();
        return;
    }
    if (!wasPlaying || state_.audioService_ == nullptr) {
        stopQtPreviewPlayback(true);
        return;
    }

    // Freeze the visual clock immediately. The audio session independently confirms
    // its common mixer pause position and retains it for the next resume.
    const double wallClockPauseSecond =
        deviceChangePause ? state_.previewPendingDevicePauseWallSecond_ : authoritativeAudioClockSecond();
    const bool pendingSeek = pendingAudioPlayback_.identity.sequence != 0;
    // Disarming happens before the GUI freezes. A later Qt/IMM duplicate observes
    // the same physical cutoff as already handled and cannot create a second clock
    // sample or a second worker pause.
    state_.audioService_->disarmDeviceChangeCutoffClock();
    cancelPreviewStartupSync("pause_qt_preview_playback_exact");
    if (!deviceChangePause && pendingSeek) {
        // The seek may still be queued. Retain its requested position, not the previous mixer cursor.
        state_.audioService_->resetPlayback(wallClockPauseSecond);
    } else if (!deviceChangePause) {
        submitManualPause(playbackTxn, wallClockPauseSecond);
    }
    pausePreviewStageMediaRoutePlayback();
    stopQtPreviewTimers();
    miacode::runtime::shared::writePreviewPlayingFlag(playbackState_, services_.shellNotifications(), false);
    services_.editorSync().setPlaybackActive(false);
    services_.analysis().setDiagnosticsDeferred(false);
    miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_, wallClockPauseSecond,
        playbackState_.playing_, "pause_qt_preview_playback_exact");
    if (state_.scene_) {
        state_.scene_->setPlayheadSeconds(wallClockPauseSecond, false);
    }
    state_.pausedPreviewMediaSeekPending_ = false;
    // This is deliberately inline with changing playing_.  Deferring the
    // visibility policy through the UI-tail QTimer made the pause-hide PV/BG setting
    // expose a stale playing frame after a device cutoff had already frozen the chart.
    QElapsedTimer visualStateTimer;
    visualStateTimer.start();
    preview_.applyEffectivePreviewOutlineVariantToCanvas();
    applyPreviewStageMediaRouteVisualSettings(state_);
    appendPreviewPlaybackLog(QStringLiteral("pause_visual_state_applied"),
        QString("txn=%1 source=%2 inline=1 elapsed_ms=%3")
            .arg(playbackTxn)
            .arg(nativeDeviceCutoff
                    ? QStringLiteral("native_device_cutoff")
                    : (deviceChangePause ? QStringLiteral("device") : QStringLiteral("manual")))
            .arg(visualStateTimer.elapsed()));
    appendPreviewPlaybackLog(QStringLiteral("pause_exact"),
        QString("txn=%1 pause_second=%2 source=%3")
            .arg(playbackTxn)
            .arg(state_.pauseSecond_, 0, 'f', 6)
            .arg(nativeDeviceCutoff
                    ? QStringLiteral("native_device_cutoff")
                    : (deviceChangePause ? QStringLiteral("device") : QStringLiteral("manual"))));
    state_.qtPreviewPendingTimelineSecond_ = state_.pauseSecond_;
    // Scroll gestures retain their viewport; their target is applied by the same input event.
    state_.qtPreviewPendingTimelineCenterView_ = centerTimeline && state_.previewProgressFollowEnabled_;
    state_.qtPreviewTimelineDirty_ = true;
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
    flushQtPreviewTimelinePosition();
    if (state_.timeline_.stateBridge_ != nullptr) {
        state_.timeline_.stateBridge_->focusPlayhead(false);
        state_.timeline_.stateBridge_->setPlayheadUpperLimitSeconds(previewDurationSeconds());
    }
    publishPreviewPlayhead();
    // Sample resource growth once per pause when runtime diagnostics are enabled.
    if (miacode::debug_options::runtimeDebugOutputEnabled()) {
        // Correlate playback memory growth with the next timeline render sample.
        const qint64 pausePrivBytes = miacode::diag::processPrivateBytes();
        const qint64 playStartPrivBytes = miacode::diag::leak_gauge::playStartPrivateBytes();
        const qint64 dPlayKb = (pausePrivBytes >= 0 && playStartPrivBytes >= 0)
            ? (pausePrivBytes - playStartPrivBytes) / 1024
            : 0;
        miacode::debug_log::appendLine(miacode::debug_log::Channel::Runtime,
            QStringLiteral("preview/resource_gauge"),
            QStringLiteral("reason=pause_exact txn=%1 d_play_kb=%2 "
                           "inflight=%3 inflight_peak=%4 presents_in_play=%5 %6 %7")
                .arg(playbackTxn)
                .arg(dPlayKb)
                .arg(miacode::diag::leak_gauge::inflightDepth())
                .arg(miacode::diag::leak_gauge::inflightPeak())
                .arg(miacode::diag::leak_gauge::timelinePresentsSincePlayStart())
                .arg(miacode::diag::processResourceGaugePayload())
                .arg(state_.scene_ != nullptr ? state_.scene_->resourceGaugePayload()
                                              : QStringLiteral("scene_revision=-")));
        miacode::diag::leak_gauge::armRenderSample(pausePrivBytes, playbackTxn);
    }
    scheduleDeferredPreviewUiTail(
        false, true, true, false, false, true, state_.pauseSecond_, true, state_.previewFollowEnabled_);

    if (deviceChangePause) {
        if (nativeDeviceCutoff) {
            state_.previewDevicePauseSubmissionInProgress_ = false;
            appendPreviewPlaybackLog(QStringLiteral("device_change_pause_already_submitted"),
                QString("txn=%1 generation=%2 sequence=%3 token=%4 visual_second=%5")
                    .arg(state_.previewPendingDevicePauseTransactionId_)
                    .arg(state_.previewPendingDevicePauseGeneration_)
                    .arg(state_.previewPendingDevicePauseSequence_)
                    .arg(state_.previewPendingDevicePauseToken_)
                    .arg(state_.previewPendingDevicePauseWallSecond_, 0, 'f', 6));
            return;
        }
        const AudioService::DevicePauseRequest request = state_.audioService_->requestDeviceChangePause(
            state_.previewPendingDevicePauseTransactionId_, state_.previewAudioDeviceChangeSequence_,
            state_.previewPendingDevicePauseToken_, state_.previewPendingDevicePauseWallSecond_);
        state_.previewDevicePauseSubmissionInProgress_ = false;
        if (request.post.accepted) {
            state_.previewPendingDevicePauseGeneration_ = request.identity.generation;
            state_.previewPendingDevicePauseSequence_ = request.identity.sequence;
            appendPreviewPlaybackLog(QStringLiteral("device_change_pause_submitted"),
                QString("txn=%1 generation=%2 sequence=%3 token=%4 visual_second=%5")
                    .arg(request.identity.transactionId)
                    .arg(request.identity.generation)
                    .arg(request.identity.sequence)
                    .arg(request.identity.pauseToken)
                    .arg(state_.previewPendingDevicePauseWallSecond_, 0, 'f', 6));
        } else {
            appendPreviewPlaybackLog(QStringLiteral("device_change_pause_submission_rejected"),
                QString("txn=%1 token=%2 error=%3")
                    .arg(state_.previewPendingDevicePauseTransactionId_)
                    .arg(state_.previewPendingDevicePauseToken_)
                    .arg(static_cast<int>(request.post.error)));
            state_.previewPendingDevicePauseGeneration_ = 0;
            state_.previewPendingDevicePauseTransactionId_ = 0;
            state_.previewPendingDevicePauseSequence_ = 0;
            state_.previewPendingDevicePauseToken_ = 0;
        }
        return;
    }

}

void miacode::runtime::PlaybackCoordinator::applyPreviewAudioDeviceCutoff(
    const miacode::audio::OutputDeviceCutoff& cutoff)
{
    using miacode::audio::device_change::Change;

    if (cutoff.change == Change::None || !state_.audioService_
        || (!state_.audioService_->isDeviceCutoffActive()
            && cutoff.identity.generation < state_.audioService_->playbackGeneration())) {
        return;
    }
    state_.previewAudioDeviceChangeSequence_ =
        qMax(state_.previewAudioDeviceChangeSequence_, cutoff.identity.deviceSequence);
    if (!cutoff.armedPlaybackWasCut) {
        if (cutoff.outputRouteInvalidationOnly
            && (state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_)) {
            const double cancelSecond = authoritativeAudioClockSecond();
            appendPreviewPlaybackLog(QStringLiteral("device_route_invalidated_during_startup"),
                QString("device_change_seq=%1 txn=%2 cancel_second=%3")
                    .arg(cutoff.identity.deviceSequence)
                    .arg(state_.activePreviewPlaybackTransactionId_)
                    .arg(cancelSecond, 0, 'f', 6));
            cancelPreviewStartupSync("device_route_invalidated_during_startup");
            pausePreviewStageMediaRoutePlayback();
            stopQtPreviewTimers();
            miacode::runtime::shared::writePreviewPlayingFlag(
                playbackState_, services_.shellNotifications(), false);
            services_.editorSync().setPlaybackActive(false);
            services_.analysis().setDiagnosticsDeferred(false);
            miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_, cancelSecond,
                playbackState_.playing_, "device_route_invalidated_during_startup");
            state_.activePreviewPlaybackTransactionId_ = 0;
            publishPreviewPlayhead();
            updatePauseButtonAppearance();
        }
        return;
    }
    if (state_.previewPendingDevicePauseToken_ != 0) {
        appendPreviewPlaybackLog(QStringLiteral("device_change_pause_coalesced"),
            QString("device_change_seq=%1 pending_txn=%2 token=%3 wall_second=%4 source=native")
                .arg(cutoff.identity.deviceSequence)
                .arg(state_.previewPendingDevicePauseTransactionId_)
                .arg(state_.previewPendingDevicePauseToken_)
                .arg(state_.previewPendingDevicePauseWallSecond_, 0, 'f', 6));
        return;
    }
    if (!miacode::audio::device_change::shouldPausePreview(cutoff.change, state_.playing_)) {
        appendPreviewPlaybackLog(QStringLiteral("device_change_ignored"),
            QString("device_change_seq=%1 change=%2 playing=%3 cutoff_second=%4 source=native")
                .arg(cutoff.identity.deviceSequence)
                .arg(QLatin1String(miacode::audio::device_change::changeName(cutoff.change)))
                .arg(state_.playing_ ? 1 : 0)
                .arg(cutoff.cutoffSecond, 0, 'f', 6));
        return;
    }

    // Preserve the identity created on the native callback thread. This GUI path
    // only freezes visuals at that captured time; it never posts a second pause.
    state_.previewPendingDevicePauseGeneration_ = cutoff.identity.generation;
    state_.previewPendingDevicePauseTransactionId_ = cutoff.identity.transactionId;
    state_.previewPendingDevicePauseSequence_ = cutoff.identity.sequence;
    state_.previewPendingDevicePauseToken_ = cutoff.identity.pauseToken;
    state_.previewPendingDevicePauseWallSecond_ = cutoff.cutoffSecond;
    state_.previewDevicePauseSubmissionInProgress_ = true;
    appendPreviewPlaybackLog(QStringLiteral("device_change_pause_begin"),
        QString("device_change_seq=%1 txn=%2 change=%3 cutoff_second=%4 event_ns=%5 "
                "gui_delivery_ns=%6 gui_delay_ms=%7 emergency_attempted=%8 emergency_ok=%9 "
                "emergency_device=%10 emergency_error=%11 emergency_begin_ns=%12 emergency_end_ns=%13 "
                "generation=%14 sequence=%15 token=%16 posted=%17 source=native")
            .arg(cutoff.identity.deviceSequence)
            .arg(cutoff.identity.transactionId)
            .arg(QLatin1String(miacode::audio::device_change::changeName(cutoff.change)))
            .arg(cutoff.cutoffSecond, 0, 'f', 6)
            .arg(cutoff.eventMonotonicNs)
            .arg(cutoff.guiDeliveryMonotonicNs)
            .arg(cutoff.eventMonotonicNs > 0 && cutoff.guiDeliveryMonotonicNs > 0
                    ? static_cast<double>(cutoff.guiDeliveryMonotonicNs - cutoff.eventMonotonicNs)
                        / 1'000'000.0
                    : -1.0,
                0, 'f', 3)
            .arg(cutoff.emergencyPauseAttempted ? 1 : 0)
            .arg(cutoff.emergencyPauseSucceeded ? 1 : 0)
            .arg(cutoff.emergencyPauseDeviceIndex)
            .arg(cutoff.emergencyPauseError)
            .arg(cutoff.emergencyPauseStartedNs)
            .arg(cutoff.emergencyPauseFinishedNs)
            .arg(cutoff.identity.generation)
            .arg(cutoff.identity.sequence)
            .arg(cutoff.identity.pauseToken)
            .arg(cutoff.post.accepted ? 1 : 0));
    pauseQtPreviewPlaybackExact(PauseSecondSource::NativeDeviceCutoff);
    // The worker can finish a tiny pause transaction before its queued GUI event is
    // delivered. Replay the retained completion from the runtime in that race so the
    // pending identity is not left behind; the later queued duplicate is harmlessly
    // rejected by the normal identity check.
    if (state_.audioService_ != nullptr) {
        if (const auto completed =
                state_.audioService_->takeCompletedDeviceChangeCutoff(cutoff.identity.sequence)) {
            handlePreviewRetainedPlaybackCompleted(*completed);
        }
    }
    appendPreviewPlaybackLog(QStringLiteral("device_change_pause_complete"),
        QString("device_change_seq=%1 txn=%2 generation=%3 sequence=%4 token=%5 playing=%6 "
                "pause_second=%7 source=native")
            .arg(cutoff.identity.deviceSequence)
            .arg(state_.previewPendingDevicePauseTransactionId_)
            .arg(state_.previewPendingDevicePauseGeneration_)
            .arg(state_.previewPendingDevicePauseSequence_)
            .arg(state_.previewPendingDevicePauseToken_)
            .arg(state_.playing_ ? 1 : 0)
            .arg(state_.pauseSecond_, 0, 'f', 6));
    updatePauseButtonAppearance();
}

void miacode::runtime::PlaybackCoordinator::pausePreviewForAudioDeviceChange(
    miacode::audio::device_change::Change change)
{
    const quint64 deviceChangeSequence = ++state_.previewAudioDeviceChangeSequence_;
    if (change == miacode::audio::device_change::Change::None) {
        appendPreviewPlaybackLog(QStringLiteral("device_change_ignored"),
            QString("device_change_seq=%1 change=none playing=%2")
                .arg(deviceChangeSequence)
                .arg(state_.playing_ ? 1 : 0));
        return;
    }
    if (state_.previewPendingDevicePauseToken_ != 0) {
        appendPreviewPlaybackLog(QStringLiteral("device_change_pause_coalesced"),
            QString("device_change_seq=%1 pending_txn=%2 token=%3 wall_second=%4")
                .arg(deviceChangeSequence)
                .arg(state_.previewPendingDevicePauseTransactionId_)
                .arg(state_.previewPendingDevicePauseToken_)
                .arg(state_.previewPendingDevicePauseWallSecond_, 0, 'f', 6));
        return;
    }
    if (!miacode::audio::device_change::shouldPausePreview(change, state_.playing_)) {
        appendPreviewPlaybackLog(QStringLiteral("device_change_ignored"),
            QString("device_change_seq=%1 change=%2 playing=%3 startup_pending=%4 pause_second=%5")
                .arg(deviceChangeSequence)
                .arg(QLatin1String(miacode::audio::device_change::changeName(change)))
                .arg(state_.playing_ ? 1 : 0)
                .arg(state_.previewStartupSyncPending_ ? 1 : 0)
                .arg(state_.pauseSecond_, 0, 'f', 6));
        return;
    }

    state_.previewPendingDevicePauseTransactionId_ = state_.activePreviewPlaybackTransactionId_;
    state_.previewPendingDevicePauseToken_ = deviceChangeSequence;
    state_.previewPendingDevicePauseWallSecond_ = authoritativeAudioClockSecond();
    state_.previewDevicePauseSubmissionInProgress_ = true;
    appendPreviewPlaybackLog(QStringLiteral("device_change_pause_begin"),
        QString("device_change_seq=%1 txn=%2 change=%3 playing=%4 startup_pending=%5 "
                "pause_second=%6 authoritative_second=%7 pending_play_op=%8")
            .arg(deviceChangeSequence)
            .arg(state_.previewPendingDevicePauseTransactionId_)
            .arg(QLatin1String(miacode::audio::device_change::changeName(change)))
            .arg(state_.playing_ ? 1 : 0)
            .arg(state_.previewStartupSyncPending_ ? 1 : 0)
            .arg(state_.pauseSecond_, 0, 'f', 6)
            .arg(state_.previewPendingDevicePauseWallSecond_, 0, 'f', 6)
            .arg(state_.previewPendingPlayInteractionId_));
    pauseQtPreviewPlaybackExact(PauseSecondSource::AudioPosition);
    if (state_.previewDevicePauseSubmissionInProgress_) {
        state_.previewDevicePauseSubmissionInProgress_ = false;
        appendPreviewPlaybackLog(QStringLiteral("device_change_pause_submission_skipped"),
            QString("device_change_seq=%1 txn=%2 reason=no_runtime")
                .arg(deviceChangeSequence)
                .arg(state_.previewPendingDevicePauseTransactionId_));
        state_.previewPendingDevicePauseGeneration_ = 0;
        state_.previewPendingDevicePauseTransactionId_ = 0;
        state_.previewPendingDevicePauseSequence_ = 0;
        state_.previewPendingDevicePauseToken_ = 0;
    }
    appendPreviewPlaybackLog(QStringLiteral("device_change_pause_complete"),
        QString("device_change_seq=%1 txn=%2 generation=%3 sequence=%4 token=%5 playing=%6 pause_second=%7")
            .arg(deviceChangeSequence)
            .arg(state_.previewPendingDevicePauseTransactionId_)
            .arg(state_.previewPendingDevicePauseGeneration_)
            .arg(state_.previewPendingDevicePauseSequence_)
            .arg(state_.previewPendingDevicePauseToken_)
            .arg(state_.playing_ ? 1 : 0)
            .arg(state_.pauseSecond_, 0, 'f', 6));
    updatePauseButtonAppearance();
}

void miacode::runtime::PlaybackCoordinator::emitChartSwitchResourceGauge()
{
    // Sample at the next timeline presentation to measure resources retained when
    // entering this chart, including accumulation from previous switches.
    if (!miacode::debug_options::runtimeDebugOutputEnabled()) {
        return;
    }
    // Disjoint from the playback transaction sequence (a small counter starting at
    // 1), so the render-thread `timeline/leak_gauge txn=` value pairs with exactly
    // one `preview/resource_gauge` line and never straddles the two sources.
    constexpr quint64 kChartSwitchGaugeTxnBase = 1ULL << 32;
    const quint64 gaugeTxn = kChartSwitchGaugeTxnBase + (++state_.chartSwitchGaugeTxnCounter_);
    const qint64 switchPrivBytes = miacode::diag::processPrivateBytes();
    miacode::debug_log::appendLine(miacode::debug_log::Channel::Runtime,
        QStringLiteral("preview/resource_gauge"),
        QStringLiteral("reason=chart_switch txn=%1 switch_seq=%2 difficulty=%3 "
                       "inflight=%4 inflight_peak=%5 %6 %7")
            .arg(gaugeTxn)
            .arg(state_.chartSwitchGaugeTxnCounter_)
            .arg(state_.activeDifficultyId_)
            .arg(miacode::diag::leak_gauge::inflightDepth())
            .arg(miacode::diag::leak_gauge::inflightPeak())
            .arg(miacode::diag::processResourceGaugePayload())
            .arg(state_.scene_ != nullptr ? state_.scene_->resourceGaugePayload()
                                          : QStringLiteral("scene_revision=-")));
    miacode::diag::leak_gauge::armRenderSample(switchPrivBytes, gaugeTxn);
}

void miacode::runtime::PlaybackCoordinator::pauseQtPreviewPlaybackForReanchor()
{
    const bool wasPlaying = state_.playing_;
    const quint64 playbackTxn = state_.activePreviewPlaybackTransactionId_;
    if (!wasPlaying || state_.audioService_ == nullptr) {
        stopQtPreviewPlayback(true);
        return;
    }

    QElapsedTimer timer;
    timer.start();
    const double wallClockPauseSecond = authoritativeAudioClockSecond();
    miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_, wallClockPauseSecond,
        playbackState_.playing_, "pause_qt_preview_playback_for_reanchor");
    state_.audioService_->disarmDeviceChangeCutoffClock();
    cancelPreviewStartupSync("pause_qt_preview_playback_for_reanchor");
    submitManualPause(playbackTxn, wallClockPauseSecond);
    pausePreviewStageMediaRoutePlayback();
    stopQtPreviewTimers();
    state_.pausedPreviewMediaSeekPending_ = false;
    state_.qtPreviewPendingTimelineSecond_ = state_.pauseSecond_;
    // Spec: pause-for-reanchor lands in 暂停-R, so request R-centring.
    state_.qtPreviewPendingTimelineCenterView_ = true;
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
    if (state_.timeline_.stateBridge_ != nullptr) {
        state_.timeline_.stateBridge_->setPlayheadUpperLimitSeconds(previewDurationSeconds());
    }
    appendPreviewPlaybackLog(QStringLiteral("pause_for_reanchor"),
        QString("txn=%1 pause_second=%2 elapsed_ms=%3")
            .arg(playbackTxn)
            .arg(state_.pauseSecond_, 0, 'f', 6)
            .arg(timer.nsecsElapsed() / 1000000.0, 0, 'f', 3));
}

void miacode::runtime::PlaybackCoordinator::softStopQtPreviewPlaybackToSecond(double second, bool centerView)
{
    const double clampedSecond = qBound(0.0, second, previewDurationSeconds());
    if (state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_) {
        stopQtPreviewPlayback(true);
    } else if (state_.playing_) {
        pauseQtPreviewPlaybackExact();
    }
    anchorQtPreviewPlaybackToSecond(clampedSecond, centerView);
}

void miacode::runtime::PlaybackCoordinator::anchorQtPreviewPlaybackToSecond(double second, bool centerView)
{
    const double clampedSecond = qBound(0.0, second, previewDurationSeconds());
    preview_.ensurePreviewStageMediaRouteInitialized();
    cancelPreviewStartupSync("anchor_qt_preview_playback_to_second");
    pausePreviewStageMediaRoutePlayback();
    stopQtPreviewTimers();
    miacode::runtime::shared::writePreviewPauseSecond(playbackState_.pauseSecond_, clampedSecond,
        playbackState_.playing_, "anchor_qt_preview_playback_to_second");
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
    requestPausedPreviewSeek(clampedSecond, centerView, true);
    if (state_.audioService_ != nullptr) {
        appendPreviewPlaybackLog(QStringLiteral("retained_reset_submitted"),
            QString("cause=anchor_qt_preview_playback_to_second target=%1 generation_before=%2 "
                    "manual_pause_generation=%3 manual_pause_txn=%4 manual_pause_sequence=%5")
                .arg(clampedSecond, 0, 'f', 6)
                .arg(state_.audioService_->playbackGeneration())
                .arg(state_.previewPendingManualPauseGeneration_)
                .arg(state_.previewPendingManualPauseTransactionId_)
                .arg(state_.previewPendingManualPauseSequence_));
        state_.audioService_->resetPlayback(clampedSecond);
    }
    scheduleDeferredPreviewUiTail(
        true, false, false, false, false, true, clampedSecond, true, state_.previewFollowEnabled_);
}

void miacode::runtime::PlaybackCoordinator::updatePauseButtonAppearance()
{
    // Notify the QML transport about both normal playback and intro lead-in changes.
    QMetaObject::invokeMethod(
        &services_.shellNotifications(),
        [this]() { emit services_.shellNotifications().presentationChanged(); }, Qt::QueuedConnection);
}
