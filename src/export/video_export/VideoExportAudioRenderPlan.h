#pragma once

#include "audio/offline/OfflineAudioRenderer.h"

#include <QString>
#include <QVector>

#include "core/chart/model/TimelineData.h"

struct VideoExportTask;

namespace miacode::video_export {

struct BackgroundTrackRenderPlan {
    bool enabled = false;
    QString path;
    double mixStartSecond = 0.0;
    double sourceStartSecond = 0.0;
    double durationSeconds = 0.0;
    double gain = 1.0;
    // Linear volume ramps at the head / tail of the mixed span (0 = none).
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
};

struct ScheduledSfxPlaybackRenderPlan {
    QString kind;
    QString assetKind;
    double mixSecond = 0.0;
    double gain = 0.0;
    double maxDurationSeconds = -1.0;
};

// One stretch of the export where a single touch-hold span owns the riser, in
// mix time. Mirrors what the preview voice plays across that stretch, so
// `sourceStartSecond` (where to enter the riser sample) is non-zero whenever the
// preview voice would have been mid-sample there — see
// preview_sfx_timeline::buildTouchholdOwnershipSegments.
struct TouchholdSpanRenderPlan {
    QString kind;
    QString assetKind;
    double mixSecond = 0.0;
    double sourceStartSecond = 0.0;
    double gain = 0.0;
    double durationSeconds = 0.0;
};

// Output timeline of one export: intro pre-roll + lead-in + the selected content,
// rounded to whole frames. Shared by the audio plan, the encoder and the export
// page's size estimate so all three agree on the duration.
struct VideoExportTiming {
    double leadInSeconds = 0.0;
    double introLeadSeconds = 0.0;
    int introFrameCount = 0;
    double totalSeconds = 0.0;
    int frameCount = 0;
    double alignedTotalSeconds = 0.0;
    // Frames actually encoded; smaller than frameCount only for a capped preview export.
    int outputFrameCount = 0;
    double outputSeconds = 0.0;
};

VideoExportTiming videoExportTiming(const VideoExportTask& task);

struct VideoExportAudioRenderPlan {
    double segmentStartSecond = 0.0;
    double segmentEndSecond = 0.0;
    double leadInSeconds = 0.0;
    // Extra silent pre-roll prepended in FRONT of the lead-in for the maimai
    // track-start intro (full-range exports with intro enabled). The chart
    // timeline origin, total duration and frame count all absorb it, so the
    // existing linear frame->chart-second mapping still joins at -leadIn; the
    // first `introFrameCount` frames are the intro window (driven separately).
    double introLeadSeconds = 0.0;
    int introFrameCount = 0;
    double timelineOriginSecond = 0.0;
    double totalSeconds = 0.0;
    double alignedTotalSeconds = 0.0;
    int frameCount = 0;
    QString sfxDirectory;
    QVector<TimelineNoteMarker> exportMarkers;
    BackgroundTrackRenderPlan backgroundTrack;
    // PV-preview intro: the chosen music segment under the card hold (plus a
    // tail under the wipe for the fade-out), mixed at output 0 with the BGM's
    // loudness normalisation.
    BackgroundTrackRenderPlan introPreviewTrack;
    QVector<ScheduledSfxPlaybackRenderPlan> scheduledSfxPlaybacks;
    QVector<TouchholdSpanRenderPlan> touchholdSpanPlaybacks;
};

miacode::audio::OfflineMixPlan offlineMixPlan(const VideoExportAudioRenderPlan& plan);

bool buildVideoExportAudioRenderPlan(
    const VideoExportTask& task,
    VideoExportAudioRenderPlan* plan,
    QString* errorMessage = nullptr
);

}  // namespace miacode::video_export
