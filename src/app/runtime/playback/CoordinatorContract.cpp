#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/runtime/Shared.h"
#include "app/services/ApplicationServices.h"

namespace miacode::runtime {

void PlaybackCoordinator::syncPlaybackEditLock()
{
    // Edit requests can arrive before the queued play/pause UI refresh.
    const auto transport = state_.previewTransportState_;
    const bool busy = state_.playing_ || state_.previewStartupSyncPending_
        || transport == PlaybackTransportState::Playing || transport == PlaybackTransportState::Scrubbing;
    services_.workspace().setPlaybackReadOnly(identity_.active() && busy);
}

void PlaybackCoordinator::setTransportState(PlaybackTransportState state)
{
    playbackState_.previewTransportState_ = state;
    syncPlaybackEditLock();
}

void PlaybackCoordinator::setPlayingFlag(bool playing)
{
    if (playbackState_.playing_ == playing) return;
    playbackState_.playing_ = playing;
    const auto paused = state_.previewTransportState_ == PlaybackTransportState::Stopped
        ? PlaybackTransportState::Stopped : PlaybackTransportState::Paused;
    setTransportState(playing ? PlaybackTransportState::Playing : paused);
    auto& notifications = services_.shellNotifications();
    QMetaObject::invokeMethod(&notifications, [&notifications] { emit notifications.presentationChanged(); },
        Qt::QueuedConnection);
}

void PlaybackCoordinator::setDocumentRevision(quint64 revision)
{
    identity_.setDocumentRevision(revision);
}

void PlaybackCoordinator::invalidateSession()
{
    rangePlaybackStartSeconds_ = 0.0;
    rangePlaybackEndSeconds_ = 0.0;
    identity_.invalidate();
    setTransportState(PlaybackTransportState::Stopped);
}

miacode::PlaybackSnapshot PlaybackCoordinator::playbackSnapshot() const
{
    if (!identity_.active()) {
        const miacode::PlaybackCallbackStamp stamp = identity_.currentStamp();
        return {
            stamp.sessionGeneration,
            stamp.documentRevision,
            stamp.playbackSequence,
            0.0,
            0.0,
            0.0,
            1.0,
            miacode::PlaybackTransportState::Stopped,
        };
    }
    return {
        identity_.sessionGeneration(),
        identity_.documentRevision(),
        identity_.playbackSequence(),
        positionSeconds(),
        durationSeconds(),
        lowerBoundSeconds(),
        playbackRate(),
        playbackTransportState(),
    };
}

bool PlaybackCoordinator::acceptsPlaybackCallback(
    const miacode::PlaybackCallbackStamp& stamp) const
{
    return identity_.accepts(stamp);
}

double PlaybackCoordinator::currentAudioClockSecond() const
{
    return playbackSnapshot().canonicalChartTime;
}

bool PlaybackCoordinator::beginPlaybackCommand()
{
    if (!identity_.active()) {
        return false;
    }
    identity_.advanceSequence();
    return true;
}

void PlaybackCoordinator::updateScrub(double second)
{
    updateScrub(second, true);
}

void PlaybackCoordinator::endScrub(double second)
{
    endScrub(second, true);
}

// ---- miacode::PlaybackStateAuthority ----
//
// See PlaybackStateAuthority.h for what separates these from the
// PlaybackControl command overrides above: none of the three below are a
// response to a user transport command, so none of them may carry that
// path's side effects (stage-media initialization, a portable-state save, a
// wall-clock re-anchor while playing, or a transport-state change).

// Moved from EditorHost::resetPortablePreviewSettingsToDefaults /
// applyPortablePreviewSettings (EditorDisplay.cpp), which used to assign
// state_.previewPlaybackRate_ directly. The floor matches
// applyPreviewPlaybackRate's clamp (Playback.cpp) so both entry points honor
// the same lower bound; everything else that command does —
// ensurePreviewStageMediaRouteInitialized(), the toast, the live BASS tempo
// push, savePortableState() — stays out, because there is no preview backend
// yet when a portable-state load calls this.
void PlaybackCoordinator::restorePlaybackRate(double rate)
{
    playbackState_.previewPlaybackRate_ = qMax(0.25, rate);
}

// Moved from the previewStageMediaHost_ playbackPositionChanged handler
// (StageMediaRoute.cpp): the media backend reporting where it actually is
// while paused. Keeps that handler's guard verbatim — the handshake with a
// paused seek already in flight, and the "playback owns the clock while
// playing" rule — so any future caller of this port gets the same protection
// without repeating it. The debug-log diagnostics that guard produces stay at
// the call site; they are StageMediaHost's own instrumentation, not part of
// the write.
void PlaybackCoordinator::reanchorObservedSecond(double second)
{
    if (state_.playing_ || state_.pausedSeekMediaPending_) {
        return;
    }
    playbackState_.qtPreviewStartSecond_ = second;
    playbackState_.qtPreviewElapsed_.restart();
}

// Moved from the five non-command writePreviewPauseSecond call sites
// (DocumentSessionHost's page switches, VideoExportHost's export-audition
// install, LatencySandboxController's playhead re-anchor) — a silent
// relocation of the paused second with none of the surrounding UI push those
// call sites still do themselves (slider range/value, timeline bridge,
// scene). Still routes through the single writer so the backward-move log
// keeps working; the per-call-site reason string collapses to one, since the
// port carries no reason parameter.
void PlaybackCoordinator::repositionSilently(double second, const char* reason)
{
    miacode::runtime::shared::writePreviewPauseSecond(
        playbackState_.pauseSecond_, second, playbackState_.playing_, reason);
}

}  // namespace miacode::runtime
