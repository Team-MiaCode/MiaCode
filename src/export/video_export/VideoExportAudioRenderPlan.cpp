#include "export/video_export/VideoExportAudioRenderPlan.h"

#include "export/video_export/VideoExportController.h"

#include "audio/MixFormat.h"
#include "core/scene/PreviewSfxAssets.h"
#include "core/scene/PreviewSfxSemantics.h"
#include "core/scene/PreviewSfxTimeline.h"
#include "core/chart/IntroConfig.h"
#include "export/video_export/VideoExportConfig.h"
#include "audio/AudioSettings.h"

#include <QDir>
#include <QFileInfo>
#include <QtMath>

#include <algorithm>

namespace {

constexpr double kTimelineEpsilonSeconds = miacode::preview_sfx_timeline::kTimelineEpsilonSeconds;

QString normalizePath(const QString& path)
{
    return path.isEmpty() ? QString() : QDir::cleanPath(path);
}

bool noteMarkerOverlapsRange(const TimelineNoteMarker& marker, double startSecond, double endSecond)
{
    if (endSecond <= startSecond) {
        return true;
    }
    // Keep the original timing of notes that span the cut, including their SFX.
    const double noteEnd = marker.endSecond < 0.0 ? marker.second : qMax(marker.second, marker.endSecond);
    return noteEnd + kTimelineEpsilonSeconds >= startSecond
        && marker.second <= endSecond + kTimelineEpsilonSeconds;
}

QVector<TimelineNoteMarker> filteredMarkersForRange(
    const QVector<TimelineNoteMarker>& markers,
    double startSecond,
    double endSecond
)
{
    QVector<TimelineNoteMarker> filtered;
    filtered.reserve(markers.size());
    for (const TimelineNoteMarker& marker : markers) {
        if (noteMarkerOverlapsRange(marker, startSecond, endSecond)) {
            filtered.append(marker);
        }
    }
    return filtered;
}

QString resolveSfxDirectory()
{
    return normalizePath(miacode::preview_sfx::resolveSfxDirectory());
}

QVector<miacode::video_export::TouchholdSpanRenderPlan> buildTouchholdSpanPlaybacks(
    const QVector<miacode::preview_sfx_timeline::TouchholdSpan>& spans,
    double timelineOriginSecond,
    double totalSeconds,
    double gain
)
{
    if (gain <= 0.0) {
        return {};
    }

    // Preview owns ONE riser voice and reconciles it to the latest-wins owner
    // (reconcileTouchholdVoice in both audio backends). Export has no voice, so it
    // mixes one clip per ownership segment, entering the sample at the same offset
    // the voice would have seeked to. That makes a seamless join, an overlap and a
    // nesting all restart/resume identically on both sides. Do NOT collapse these
    // back into one merged span: that made the second of two adjacent touch-holds
    // sound like a continuation of the first instead of its own riser.
    const auto segments = miacode::preview_sfx_timeline::buildTouchholdOwnershipSegments(spans);

    QVector<miacode::video_export::TouchholdSpanRenderPlan> playbacks;
    playbacks.reserve(segments.size());
    for (const auto& segment : segments) {
        double mixSecond = segment.startSecond - timelineOriginSecond;
        double sourceStartSecond = segment.sourceOffsetSecond;
        if (mixSecond < 0.0) {
            // Already running when the exported timeline opens — same as seeking
            // into the middle of the touch-hold in preview.
            sourceStartSecond += -mixSecond;
            mixSecond = 0.0;
        }
        const double mixEndSecond = qMin(segment.endSecond - timelineOriginSecond, totalSeconds);
        if (mixEndSecond <= mixSecond + kTimelineEpsilonSeconds) {
            continue;
        }

        miacode::video_export::TouchholdSpanRenderPlan playback;
        playback.kind = QStringLiteral("touchhold");
        playback.assetKind = QStringLiteral("touchhold");
        playback.mixSecond = mixSecond;
        playback.sourceStartSecond = sourceStartSecond;
        playback.durationSeconds = mixEndSecond - mixSecond;
        playback.gain = gain;
        playbacks.append(playback);
    }
    return playbacks;
}

void suppressSfxBeforePreRangeEnd(
    double preRangeEndSecond,
    miacode::video_export::VideoExportAudioRenderPlan* plan
)
{
    // Partial-range exports always emit a fixed pre-range before the
    // chart segment proper begins (currently kPartialRangePreloadSeconds
    // = 1.5 s — see VideoExportConfig.h). The pre-range is a frozen
    // state: chart playfield, HUD timestamp, AND BGM are all held on
    // the segment-start moment while a translucent pause glyph sits
    // on top (drawLeadInPauseOverlay in VideoExportController.cpp).
    // SFX in the pre-range would sound like artificial early hits, so
    // they're stripped from the audio plan here regardless of where
    // BGM mix start lands.
    //
    // Point-in-time SFX (tap, judge, answer, break, clock, …) are
    // dropped entirely when their mix second falls before the cutoff.
    // Sustained touchhold spans get their start clamped to the cutoff
    // so a touchhold that begins inside the pre-range still produces
    // audio for the part that overlaps the playable segment, but is
    // dropped if it ends before the segment starts.
    if (plan == nullptr || preRangeEndSecond <= kTimelineEpsilonSeconds) {
        return;
    }

    auto& scheduled = plan->scheduledSfxPlaybacks;
    scheduled.erase(
        std::remove_if(
            scheduled.begin(),
            scheduled.end(),
            [preRangeEndSecond](const miacode::video_export::ScheduledSfxPlaybackRenderPlan& playback) {
                return playback.mixSecond + kTimelineEpsilonSeconds < preRangeEndSecond;
            }
        ),
        scheduled.end()
    );

    auto& spans = plan->touchholdSpanPlaybacks;
    spans.erase(
        std::remove_if(
            spans.begin(),
            spans.end(),
            [preRangeEndSecond](const miacode::video_export::TouchholdSpanRenderPlan& span) {
                return span.mixSecond + span.durationSeconds + kTimelineEpsilonSeconds <= preRangeEndSecond;
            }
        ),
        spans.end()
    );
    for (miacode::video_export::TouchholdSpanRenderPlan& span : spans) {
        if (span.mixSecond + kTimelineEpsilonSeconds < preRangeEndSecond) {
            const double endSecond = span.mixSecond + span.durationSeconds;
            // Enter the riser where the preview voice would be after seeking to the
            // segment boundary, not back at the sample start.
            span.sourceStartSecond += preRangeEndSecond - span.mixSecond;
            span.mixSecond = preRangeEndSecond;
            span.durationSeconds = qMax(0.0, endSecond - preRangeEndSecond);
        }
    }
}

void appendClockCountPlaybacks(
    const VideoExportTask& task,
    const AudioSettings& audioSettings,
    miacode::video_export::VideoExportAudioRenderPlan* plan
)
{
    if (plan == nullptr
        || !task.fullRangeExport
        || !task.clockCountEnabled
        || task.clockCount <= 0
        || !qIsFinite(task.clockBpm)
        || task.clockBpm <= 0.0) {
        return;
    }

    const double chartZeroMixSecond = -plan->timelineOriginSecond;
    const double quarterNoteSeconds = 60.0 / task.clockBpm;
    if (!qIsFinite(chartZeroMixSecond) || !qIsFinite(quarterNoteSeconds) || quarterNoteSeconds <= 0.0) {
        return;
    }

    const double gain = qMax(0.0, previewSfxVolumeForKind(audioSettings, QStringLiteral("clock")));
    if (gain <= 0.0) {
        return;
    }

    plan->scheduledSfxPlaybacks.reserve(plan->scheduledSfxPlaybacks.size() + task.clockCount);
    for (int index = 0; index < task.clockCount; ++index) {
        const double mixSecond = chartZeroMixSecond + quarterNoteSeconds * index;
        if (mixSecond + kTimelineEpsilonSeconds < 0.0
            || mixSecond > plan->alignedTotalSeconds + kTimelineEpsilonSeconds) {
            continue;
        }

        miacode::video_export::ScheduledSfxPlaybackRenderPlan scheduled;
        scheduled.kind = QStringLiteral("clock");
        scheduled.assetKind = QStringLiteral("clock");
        scheduled.mixSecond = mixSecond;
        scheduled.gain = gain;
        plan->scheduledSfxPlaybacks.append(scheduled);
    }
}

}  // namespace

namespace miacode::video_export {

VideoExportTiming videoExportTiming(const VideoExportTask& task)
{
    const int fps = qMax(1, task.fps);
    VideoExportTiming timing;
    // Full-range exports front-pad a 2 s count-down lead-in before chart 0 (the
    // playfield previews chart-time -leadIn → 0 with the HUD ramping -2s → 0s). The
    // maimai intro is an ADDITIONAL front-pad ON TOP of that lead-in: the wipe
    // retract hands off to the live lead-in preview, which then runs out to chart 0
    // (music + clock_count). So the intro does NOT replace the lead-in.
    timing.leadInSeconds = task.fullRangeExport
        ? miacode::video_export::kLeadInSeconds
        : miacode::video_export::kPartialRangePreloadSeconds;
    // Pre-roll maimai track-start intro: extra padding in FRONT of the lead-in
    // (full-range exports only). The chart timeline origin, total duration and
    // frame count all absorb it, so the existing linear frame->chart-second
    // mapping still reaches -leadIn at frame introFrameCount and chart 0 at the
    // same wall-time as the rendered intro hand-off. The classic window is
    // silence here (the opening SFX is mixed later); the PV preview carries its
    // music segment as introPreviewTrack.
    timing.introLeadSeconds = (task.fullRangeExport && task.intro.enabled)
        ? introDurationSeconds(task.intro)
        : 0.0;
    timing.introFrameCount = timing.introLeadSeconds > 0.0
        ? qMax(0, qRound(timing.introLeadSeconds * fps))
        : 0;
    timing.totalSeconds =
        timing.introLeadSeconds + timing.leadInSeconds + qMax(0.0, task.contentDurationSeconds);
    timing.frameCount = qMax(1, qRound(timing.totalSeconds * fps));
    timing.alignedTotalSeconds = static_cast<double>(timing.frameCount) / fps;
    // Dev preview cap: encode only the leading frames, keeping the full timeline.
    timing.outputFrameCount = task.previewMaxOutputSeconds > 0.0
        ? qBound(1, qRound(task.previewMaxOutputSeconds * fps), timing.frameCount)
        : timing.frameCount;
    timing.outputSeconds = static_cast<double>(timing.outputFrameCount) / fps;
    return timing;
}

bool buildVideoExportAudioRenderPlan(
    const VideoExportTask& task,
    VideoExportAudioRenderPlan* plan,
    QString* errorMessage
)
{
    if (plan == nullptr) {
        if (errorMessage != nullptr) {
            *errorMessage = QStringLiteral("audio render plan output is null");
        }
        return false;
    }

    AudioSettings normalizedAudioSettings = task.audioSettings;
    normalizedAudioSettings.normalize();
    PreviewTimingSettings normalizedTimingSettings = task.timingSettings;
    normalizedTimingSettings.normalize();

    const VideoExportTiming timing = videoExportTiming(task);
    VideoExportAudioRenderPlan built;
    built.segmentStartSecond = qMax(0.0, task.exportStartSeconds);
    built.segmentEndSecond = built.segmentStartSecond + qMax(0.0, task.contentDurationSeconds);
    built.leadInSeconds = timing.leadInSeconds;
    built.introLeadSeconds = timing.introLeadSeconds;
    built.introFrameCount = timing.introFrameCount;
    built.timelineOriginSecond =
        built.segmentStartSecond - built.leadInSeconds - built.introLeadSeconds;
    built.totalSeconds = timing.totalSeconds;
    built.frameCount = timing.frameCount;
    built.alignedTotalSeconds = timing.alignedTotalSeconds;
    built.sfxDirectory = resolveSfxDirectory();
    built.exportMarkers = filteredMarkersForRange(
        task.noteMarkers,
        built.timelineOriginSecond,
        built.segmentEndSecond);

    // Empty note windows still carry the selected duration and background track.
    const QString normalizedTrackPath = (task.trackPath.isEmpty() || !QFileInfo::exists(task.trackPath))
        ? QString()
        : normalizePath(task.trackPath);
    if (!normalizedTrackPath.isEmpty()) {
        BackgroundTrackRenderPlan backgroundPlan;
        backgroundPlan.enabled = true;
        backgroundPlan.path = normalizedTrackPath;
        backgroundPlan.gain = qMax(0.0, previewTrackVolume(normalizedAudioSettings));
        if (!task.fullRangeExport) {
            // Partial-range pre-roll is a frozen state: chart, HUD and audio
            // all sit on the segment-start moment while drawLeadInPauseOverlay
            // shows the pause glyph. BGM joins the mix once the preload window
            // expires, sourcing from segmentStart (i.e. exportStartSeconds),
            // so the viewer hears the music from the exact second the playfield
            // unfreezes. Pre-G2 (the older "keep BGM audible during pre-range")
            // behaviour was deliberately removed per user request — the
            // freeze-then-go reading is cleaner than a silent chart with
            // running music.
            backgroundPlan.sourceStartSecond = qMax(0.0, task.exportStartSeconds);
            backgroundPlan.mixStartSecond = built.leadInSeconds;
            backgroundPlan.durationSeconds = qMax(0.0, built.alignedTotalSeconds - built.leadInSeconds);
        } else if (built.timelineOriginSecond < -kTimelineEpsilonSeconds) {
            // Full-range with a negative timeline origin: chart 0 is offset
            // by the 2 s count-down lead-in. BGM still starts at chart 0
            // (source second 0) so the music's natural intro lands at the
            // right beat; we just delay the mix by leadInSeconds.
            backgroundPlan.sourceStartSecond = 0.0;
            backgroundPlan.mixStartSecond = -built.timelineOriginSecond;
            backgroundPlan.durationSeconds = qMax(0.0, built.alignedTotalSeconds + built.timelineOriginSecond);
        } else {
            // Full-range with timelineOrigin ≥ 0 (e.g. user chose to skip
            // the count-in via flags): BGM starts at frame zero, from the
            // origin's source position.
            backgroundPlan.sourceStartSecond = qMax(0.0, built.timelineOriginSecond);
            backgroundPlan.mixStartSecond = 0.0;
            backgroundPlan.durationSeconds = built.alignedTotalSeconds;
        }
        if (backgroundPlan.durationSeconds > kTimelineEpsilonSeconds && backgroundPlan.gain > 0.0) {
            built.backgroundTrack = backgroundPlan;
        }
        if (built.introLeadSeconds > 0.0 && task.intro.pvPreview && built.backgroundTrack.enabled) {
            BackgroundTrackRenderPlan introPlan;
            introPlan.enabled = true;
            introPlan.path = normalizedTrackPath;
            introPlan.gain = built.backgroundTrack.gain;
            introPlan.sourceStartSecond = qMax(0.0, task.intro.pvPreviewStartSeconds);
            introPlan.mixStartSecond = 0.0;
            introPlan.durationSeconds =
                miacode::intro::kPvPreviewHoldSeconds + miacode::intro::kPvPreviewAudioTailSeconds;
            introPlan.fadeInSeconds = miacode::intro::kPvPreviewAudioFadeInSeconds;
            introPlan.fadeOutSeconds = miacode::intro::kPvPreviewAudioFadeOutSeconds;
            built.introPreviewTrack = introPlan;
        }
    }

    QVector<miacode::preview_sfx_timeline::Event> events;
    QVector<miacode::preview_sfx_timeline::TouchholdSpan> touchholdSpans;
    miacode::preview_sfx_timeline::buildTimeline(
        built.exportMarkers,
        1.0,
        normalizedTimingSettings,
        &events,
        &touchholdSpans,
        normalizedAudioSettings.mineSfxEnabled);

    const QVector<miacode::preview_sfx_timeline::ScheduledPlayback> scheduledPlaybacks =
        miacode::preview_sfx_timeline::buildScheduledPlaybacks(
            events,
            normalizedAudioSettings.breakSlideTailCheerMuted);
    built.scheduledSfxPlaybacks.reserve(scheduledPlaybacks.size());
    for (const auto& playback : scheduledPlaybacks) {
        if (!miacode::preview_sfx_timeline::scheduledPlaybackSurvivesTimelineOriginClamp(
                playback,
                built.timelineOriginSecond)) {
            continue;
        }

        const double gain =
            qMax(0.0, playback.gain) * qMax(0.0, previewSfxVolumeForKind(normalizedAudioSettings, playback.kind));
        if (gain <= 0.0) {
            continue;
        }

        ScheduledSfxPlaybackRenderPlan scheduled;
        scheduled.kind = playback.kind;
        scheduled.assetKind = previewSfxNormalizedKind(
            playback.kind == QLatin1String("break_slide_finish")
                ? QStringLiteral("break_slide")
                : playback.kind == QLatin1String("break_slide_tail_break")
                    ? QStringLiteral("break")
                    : playback.kind);
        scheduled.mixSecond =
            miacode::preview_sfx_timeline::scheduledPlaybackMixSecond(playback, built.timelineOriginSecond);
        scheduled.gain = gain;
        if (playback.nextSameKindSecond >= 0.0) {
            const double maskWindowSeconds = qMax(0.0, playback.nextSameKindSecond - playback.second);
            // A later same-kind trigger supersedes this one. Realtime preview makes
            // every note-SFX kind monophonic (one voice per kind, latest-wins), so a
            // supersede that lands within a single mixer sample cuts this first hit
            // off inaudibly. The export mixer cannot express a sub-sample truncation
            // length: BASS rounds it to zero bytes and then treats zero as "no limit,"
            // playing the whole sample and doubling the SFX (e.g. a hold tail whose end
            // lands microseconds before a coincident tap). Drop the masked hit here so
            // export matches preview instead of emitting a full, un-truncated overlap.
            if (maskWindowSeconds * miacode::audio::kMixSampleRate < 1.0) {
                continue;
            }
            scheduled.maxDurationSeconds = maskWindowSeconds;
        }
        built.scheduledSfxPlaybacks.append(scheduled);
    }
    appendClockCountPlaybacks(task, normalizedAudioSettings, &built);

    built.touchholdSpanPlaybacks = buildTouchholdSpanPlaybacks(
        touchholdSpans,
        built.timelineOriginSecond,
        built.alignedTotalSeconds,
        qMax(0.0, previewSfxVolumeForKind(normalizedAudioSettings, QStringLiteral("touchhold"))));

    if (!task.fullRangeExport) {
        suppressSfxBeforePreRangeEnd(built.leadInSeconds, &built);
    }

    if (built.sfxDirectory.isEmpty()
        && (!built.scheduledSfxPlaybacks.isEmpty() || !built.touchholdSpanPlaybacks.isEmpty())) {
        if (errorMessage != nullptr) {
            *errorMessage = QStringLiteral("preview SFX directory could not be resolved");
        }
        return false;
    }

    *plan = built;
    return true;
}

miacode::audio::OfflineMixPlan offlineMixPlan(const VideoExportAudioRenderPlan& plan)
{
    miacode::audio::OfflineMixPlan mix;
    mix.durationSeconds = plan.alignedTotalSeconds;
    using miacode::audio::PastEndPolicy;
    const auto addTrack = [&](const BackgroundTrackRenderPlan& track, const QString& label,
                              PastEndPolicy pastEndPolicy) {
        if (!track.enabled) {
            return;
        }
        mix.clips.push_back({track.path, track.mixStartSecond, track.sourceStartSecond,
            track.durationSeconds, track.gain, track.fadeInSeconds, track.fadeOutSeconds, true, label,
            pastEndPolicy});
    };
    addTrack(plan.backgroundTrack, QStringLiteral("bgm"), PastEndPolicy::Fail);
    addTrack(plan.introPreviewTrack, QStringLiteral("bgm_intro"), PastEndPolicy::Skip);
    for (const auto& playback : plan.scheduledSfxPlaybacks) {
        mix.clips.push_back({miacode::preview_sfx::assetFilePathForKind(plan.sfxDirectory, playback.assetKind),
            playback.mixSecond, 0.0,
            playback.maxDurationSeconds >= 0.0 ? playback.maxDurationSeconds : plan.alignedTotalSeconds,
            playback.gain, 0.0, 0.0, false, QStringLiteral("sfx:") + playback.kind});
    }
    for (const auto& span : plan.touchholdSpanPlaybacks) {
        mix.clips.push_back({miacode::preview_sfx::assetFilePathForKind(plan.sfxDirectory, span.assetKind),
            span.mixSecond, span.sourceStartSecond, span.durationSeconds, span.gain,
            0.0, 0.0, false, QStringLiteral("touchhold")});
    }
    return mix;
}

}  // namespace miacode::video_export
