#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/runtime/Session.h"

#include "common/DebugLog.h"
#include "common/OperationLog.h"
#include "app/runtime/latency/LatencySandboxController.h"
#include "export/video_export/VideoExportController.h" // IntroBannerSpec (export-page intro lead-in)

#include <QtCore>

namespace {

void appendPreviewInteractionLog(const QString& action, const QString& payload = QString())
{
    QString text = QStringLiteral("action=%1").arg(action);
    if (!payload.trimmed().isEmpty()) {
        text += QStringLiteral(" ") + payload.trimmed();
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime, QStringLiteral("preview/interaction"), text);
}

} // namespace

// Audition scenes own their readiness and can rebuild a stale scene here.
bool miacode::runtime::PlaybackCoordinator::ensureAuditionSceneReady()
{
    const bool current = state_.auditionSceneReady_
        && (!state_.auditionSceneStillCurrent_ || state_.auditionSceneStillCurrent_());
    if (current) {
        return true;
    }
    if (!state_.auditionSceneReinstall_) {
        return false;
    }
    // Auditions have no active difficulty for ordinary refresh/replay recovery.
    // Remove the rebuild callback before calling it to bound retries.
    const std::function<void()> reinstall = state_.auditionSceneReinstall_;
    state_.auditionSceneReady_ = false;
    state_.auditionSceneStillCurrent_ = {};
    state_.auditionSceneReinstall_ = {};
    reinstall();
    return state_.auditionSceneReady_;
}

bool miacode::runtime::PlaybackCoordinator::preparePreviewStartState()
{
    // Audition controllers install their scene synchronously and share the normal
    // transport without an active editor difficulty.
    if (state_.latencySandboxAuditionActive_ || state_.exportPreviewAuditionActive_) {
        return ensureAuditionSceneReady();
    }

    if (!hasActiveDifficulty()) {
        return false;
    }

    const auto ready = [this] {
        return state_.timeline_.latestTimelinePreviewSnapshotReady_
            && state_.timeline_.latestTimelinePreviewRevision_ == state_.timeline_.timelineRevision_;
    };
    if (!ready()) {
        // A cached parse can complete synchronously inside this request.
        requestTimelineSlowRefresh();
    }
    return ready();
}

void miacode::runtime::PlaybackCoordinator::onStopPreview()
{
    MC_OP("miacode::runtime::PlaybackCoordinator::onStopPreview");
    const bool resetToStart = state_.previewTransportState_ == miacode::PlaybackTransportState::Stopped
        && !state_.playing_ && !state_.previewStartupSyncPending_ && !state_.previewLateVideoStartPending_
        && !state_.pendingPreviewPlaybackStart_;
    // Stop the export-page intro animation if it's mid-play (it clears the
    // overlay and leaves the chart paused at 0).
    if (state_.exportIntroLeadInActive_ || state_.exportIntroPvSegmentActive_) {
        cancelExportIntroLeadIn();
    }
    // The latency page now reuses this exact transport (its synthesized test
    // chart is the preview source), so no special-casing is needed here.
    const quint64 opId = ++state_.previewInteractionSequence_;
    // A second stop resets the playhead; the first retains the audition entry point.
    double returnSecond =
        resetToStart ? 0.0 : qBound(0.0, state_.qtPreviewPlaybackReturnSecond_, previewDurationSeconds());
    if (rangePlaybackEndSeconds_ > 0.0
        && (returnSecond + 1e-6 < rangePlaybackStartSeconds_
            || returnSecond + 1e-6 >= rangePlaybackEndSeconds_)) {
        returnSecond = rangePlaybackStartSeconds_;
    }
    const bool wasActive =
        state_.playing_ || state_.previewStartupSyncPending_ || state_.previewLateVideoStartPending_;
    appendPreviewInteractionLog(QStringLiteral("stop_request"),
        QString("op=%1 source=stop_action was_active=%2 return_second=%3 current_second=%4")
            .arg(opId)
            .arg(wasActive ? 1 : 0)
            .arg(returnSecond, 0, 'f', 6)
            .arg(authoritativeAudioClockSecond(), 0, 'f', 6));
    state_.pendingPreviewPlaybackStart_ = false;
    state_.pendingPreviewPlaybackResumeFromPause_ = false;
    state_.pendingPreviewPlaybackRevision_ = 0;
    state_.pendingPreviewPlaybackDifficultyId_ = 0;
    state_.pendingPreviewPlaybackSecond_ = 0.0;
    state_.previewPendingPlayInteractionId_ = 0;
    state_.previewPendingPlayInteractionSource_.clear();
    seekPreviewDiscreteToSecond(returnSecond, true);
    playbackState_.previewTransportState_ = miacode::PlaybackTransportState::Stopped;
    publishPreviewPlayhead();
    appendPreviewInteractionLog(QStringLiteral("stop_complete"),
        QString("op=%1 source=stop_action final_second=%2").arg(opId).arg(state_.pauseSecond_, 0, 'f', 6));
}

void miacode::runtime::PlaybackCoordinator::onTogglePreviewPause()
{
    MC_OP("miacode::runtime::PlaybackCoordinator::onTogglePreviewPause");
    if (state_.previewStartupSyncPending_ || state_.pendingPreviewPlaybackStart_) {
        pausePlayback();
        return;
    }
    if (state_.exportIntroPvSegmentActive_) {
        // The PV-preview segment rides the transport; pausing it parks the
        // intro on the current frame.
        pauseExportIntroAdvance();
        return;
    }
    if (state_.exportIntroLeadInActive_) {
        if (exportIntroEnabled()) {
            // The intro is advancing -> pause it, keeping the static frame on screen.
            pauseExportIntroAdvance();
            return;
        }
        // Stale flag (添加片头 turned off / range left full-range while the intro
        // was advancing): heal by tearing the region down, then fall through to
        // normal chart play so the toggle is never a silent no-op.
        exitExportIntroRegion();
    }
    if (state_.exportIntroRegionActive_) {
        if (exportIntroEnabled()) {
            // Paused/scrubbed inside the intro region -> play (advance from here).
            startExportIntroAdvance(state_.exportIntroPlayheadSeconds_);
            return;
        }
        // Stale region (intro no longer enabled): heal and fall through to play.
        exitExportIntroRegion();
    }
    const quint64 opId = ++state_.previewInteractionSequence_;
    appendPreviewInteractionLog(QStringLiteral("toggle_entry"),
        QString("op=%1 playing=%2 startup_pending=%3 device_change_seq=%4 pause_second=%5 "
                "authoritative_second=%6 pending_play_op=%7")
            .arg(opId)
            .arg(state_.playing_ ? 1 : 0)
            .arg(state_.previewStartupSyncPending_ ? 1 : 0)
            .arg(state_.previewAudioDeviceChangeSequence_)
            .arg(state_.pauseSecond_, 0, 'f', 6)
            .arg(authoritativeAudioClockSecond(), 0, 'f', 6)
            .arg(state_.previewPendingPlayInteractionId_));
    if (state_.playing_) {
        appendPreviewInteractionLog(QStringLiteral("pause_request"),
            QString("op=%1 source=toggle_action current_second=%2")
                .arg(opId)
                .arg(authoritativeAudioClockSecond(), 0, 'f', 6));
        pauseQtPreviewPlaybackExact();
        appendPreviewInteractionLog(QStringLiteral("pause_complete"),
            QString("op=%1 source=toggle_action paused_second=%2")
                .arg(opId)
                .arg(state_.pauseSecond_, 0, 'f', 6));
        updatePauseButtonAppearance();
        return;
    }

    if (!hasPreviewableChart()) {
        return;
    }
    if (rangePlaybackEndSeconds_ > 0.0) {
        const bool outsideRange = state_.pauseSecond_ + 1e-6 < rangePlaybackStartSeconds_
            || state_.pauseSecond_ + 1e-6 >= rangePlaybackEndSeconds_;
        if (rangePlaybackStartSeconds_ <= 1e-6 && exportIntroEnabled()
            && (outsideRange || state_.pauseSecond_ <= 1e-6)) {
            startExportIntroAdvance(exportIntroLowerBoundSeconds());
            return;
        }
        if (outsideRange) {
            seekPreviewToSecond(rangePlaybackStartSeconds_, true);
        }
    }
    state_.previewPendingPlayInteractionId_ = opId;
    state_.previewPendingPlayInteractionSource_ = QStringLiteral("toggle_action");
    appendPreviewInteractionLog(QStringLiteral("play_request"),
        QString("op=%1 source=toggle_action requested_second=%2 device_change_seq=%3")
            .arg(opId)
            .arg(state_.pauseSecond_, 0, 'f', 6)
            .arg(state_.previewAudioDeviceChangeSequence_));
    if (!startQtPreviewPlayback(state_.pauseSecond_, true)) {
        appendPreviewInteractionLog(QStringLiteral("play_deferred"),
            QString("op=%1 source=toggle_action requested_second=%2")
                .arg(opId)
                .arg(state_.pauseSecond_, 0, 'f', 6));
        return;
    }
    updatePauseButtonAppearance();
}
