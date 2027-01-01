#include "export/video_export/VideoExportEncoding.h"

#include "audio/MixFormat.h"
#include "core/chart/ChartAssetPaths.h"
#include "export/video_export/EncoderProbeCache.h"
#include "export/video_export/VideoExportAudioRenderPlan.h"
#include "export/video_export/VideoExportSettings.h"

#include <QtMath>

#include <cmath>

namespace miacode::video_export {
namespace {

// Average bits per pixel per frame of each quality level (high, standard, small)
// with the settings in VideoExportEncoderProfiles.cpp. Measured 2026-11-13 on 30 s
// chart exports at 1080x1080@60 with a PV and a still background, at VMAF about
// 97.5 / 94.5 / 89. Encoders without their own row use the libx264 row.
constexpr double kX264BitsPerPixel[] = {0.066, 0.040, 0.0275};
constexpr double kAmfBitsPerPixel[] = {0.114, 0.077, 0.052};
constexpr double kMediaFoundationBitsPerPixel[] = {0.185, 0.125, 0.070};

}  // namespace

VideoEncodingSettings normalizedVideoEncodingSettings(VideoEncodingSettings settings)
{
    settings.videoBitrateKbps = qBound(kVideoBitrateMinKbps, settings.videoBitrateKbps, kVideoBitrateMaxKbps);
    return settings;
}

QString videoRateModeToken(VideoRateMode mode)
{
    switch (mode) {
    case VideoRateMode::Bitrate:
        return QStringLiteral("bitrate");
    case VideoRateMode::Quality:
    default:
        return QStringLiteral("quality");
    }
}

VideoRateMode videoRateModeFromToken(const QString& token, VideoRateMode fallback)
{
    for (const VideoRateMode mode : {VideoRateMode::Quality, VideoRateMode::Bitrate}) {
        if (token.compare(videoRateModeToken(mode), Qt::CaseInsensitive) == 0) {
            return mode;
        }
    }
    return fallback;
}

QString videoQualityLevelToken(VideoQualityLevel level)
{
    switch (level) {
    case VideoQualityLevel::High:
        return QStringLiteral("high");
    case VideoQualityLevel::Small:
        return QStringLiteral("small");
    case VideoQualityLevel::Standard:
    default:
        return QStringLiteral("standard");
    }
}

VideoQualityLevel videoQualityLevelFromToken(const QString& token, VideoQualityLevel fallback)
{
    for (const VideoQualityLevel level :
         {VideoQualityLevel::High, VideoQualityLevel::Standard, VideoQualityLevel::Small}) {
        if (token.compare(videoQualityLevelToken(level), Qt::CaseInsensitive) == 0) {
            return level;
        }
    }
    return fallback;
}

QString videoRateControlToken(VideoRateControl control)
{
    switch (control) {
    case VideoRateControl::AverageBitrate:
        return QStringLiteral("abr");
    case VideoRateControl::ConstantQuality:
    default:
        return QStringLiteral("cq");
    }
}

qint64 qualityLevelReferenceKbps(
    VideoQualityLevel level, int width, int height, int fps, const QString& encoder)
{
    const double* table = encoder.endsWith(QLatin1String("_amf"))
        ? kAmfBitsPerPixel
        : (encoder.endsWith(QLatin1String("_mf")) ? kMediaFoundationBitsPerPixel : kX264BitsPerPixel);
    const double bitsPerPixel = table[static_cast<int>(level)];
    const double pixelsPerSecond =
        static_cast<double>(qMax(1, width)) * qMax(1, height) * qMax(1, fps);
    return qMax<qint64>(1, qRound64(bitsPerPixel * pixelsPerSecond / 1000.0));
}

QString plannedVideoEncoder()
{
    const auto cache = encoderProbeCache();
    const QString preferred = cache ? cache->preferredHardwareEncoder().trimmed().toLower() : QString();
    if (!preferred.isEmpty()) {
        return preferred;
    }
#ifdef Q_OS_MACOS
    return QStringLiteral("h264_videotoolbox");
#else
    return QStringLiteral("libx264");
#endif
}

qint64 estimateMp4SizeBytes(qint64 videoKbps, int audioKbps, int videoFrameCount, int fps)
{
    if (videoKbps <= 0 || audioKbps <= 0 || videoFrameCount <= 0 || fps <= 0) {
        return -1;
    }
    const double videoSeconds = static_cast<double>(videoFrameCount) / fps;
    constexpr int kAacSamplesPerPacket = 1024;
    // AAC rounds to complete packets and includes one encoder-delay packet.
    const qint64 audioPackets = static_cast<qint64>(std::ceil(
        videoSeconds * miacode::audio::kMixSampleRate / kAacSamplesPerPacket)) + 1;
    const double audioSeconds = static_cast<double>(audioPackets * kAacSamplesPerPacket)
        / miacode::audio::kMixSampleRate;
    const qint64 payloadBytes = qRound64(125.0 * (videoKbps * videoSeconds + audioKbps * audioSeconds));
    // MP4 headers, sample-size/chunk-offset tables and video sync entries.
    const qint64 keyframes = (static_cast<qint64>(videoFrameCount) + fps * kVideoGopSeconds - 1)
        / (fps * kVideoGopSeconds);
    const qint64 overheadBytes = 2048 + 8 * (videoFrameCount + audioPackets) + 4 * keyframes;
    return payloadBytes + overheadBytes;
}

namespace {

struct QualitySizeProfile {
    double chartKbps = 0.0;
    double videoKbps = 0.0;
    double noteKbps = chartKbps;
};

bool isH264Nvenc(const QString& encoder)
{
    return encoder == QLatin1String("h264_nvenc");
}

QualitySizeProfile qualitySizeProfile(VideoQualityLevel quality, const QString& encoder)
{
    // H.264 NVENC CQ spends much more on moving notes than on still artwork.
    // Separate 1080-square @ 60 fps references for the field, PV and notes
    // (high, standard, small). Size estimates only, never the ABR fallback.
    if (isH264Nvenc(encoder)) {
        constexpr QualitySizeProfile profiles[] = {
            {560.0, 4000.0, 3000.0}, {450.0, 2000.0, 1850.0}, {330.0, 1100.0, 1200.0}};
        return profiles[static_cast<int>(quality)];
    }
    // 1080-square @ 60 fps, two taps/second, still background. VideoToolbox's
    // q:v scale differs from CRF. Calibrated with actual exports, 2026-12-02.
    // videoKbps is the additional moving-background cost at the same settings.
    if (encoder.endsWith(QLatin1String("_videotoolbox"))) {
        constexpr QualitySizeProfile profiles[] = {{2200.0, 3300.0}, {1200.0, 1140.0}, {650.0, 420.0}};
        return profiles[static_cast<int>(quality)];
    }
    // The earlier mixed-content reference represents denser charts with a PV.
    // Keep its encoder/quality ratios, using the measured still-chart baseline.
    const double chartKbps = qualityLevelReferenceKbps(quality, 1080, 1080, 60, encoder) * 0.25;
    return {chartKbps, chartKbps * 0.75};
}

struct NoteActivity {
    double density = 0.0;
    double fireworkShare = 0.0;
};

NoteActivity noteActivity(const VideoExportTask& task, double bodySeconds)
{
    if (bodySeconds <= 0.0) {
        return {};
    }
    const double start = task.exportStartSeconds;
    const double end = start + bodySeconds;
    double events = 0.0;
    double fireworkSeconds = 0.0;
    double lastFirework = start - 1.0;
    for (const auto& marker : task.noteMarkers) {
        const bool slide = marker.type == QLatin1String("slide");
        const bool wifi = marker.type == QLatin1String("wifi");
        const bool hold = marker.type == QLatin1String("hold");
        const bool touchHold = marker.type == QLatin1String("touch_hold");
        if (marker.second >= start && marker.second < end) {
            // Tracks and held bodies change more pixels than a tap sprite.
            double weight = 1.0;
            if (wifi) {
                weight = 3.0;
            } else if (slide) {
                weight = 2.0;
            } else if (touchHold) {
                weight = 1.5;
            } else if (hold) {
                weight = 1.25;
            }
            events += weight + (marker.isFirework ? 0.5 : 0.0);
            if (marker.isFirework) {
                // Touch holds fire at release. The shared effect layer can show
                // only one burst at a time, with about one second of high motion.
                const double trigger = touchHold ? marker.endSecond : marker.second;
                if (trigger >= start && trigger < end) {
                    const double gap = std::abs(trigger - lastFirework);
                    fireworkSeconds += qMin(1.0, qMin(end - trigger, gap));
                    lastFirework = trigger;
                }
            }
        }
        if ((slide || wifi || hold || touchHold) && marker.endSecond > marker.second) {
            const double visibleSeconds = qMax(0.0, qMin(end, marker.endSecond) - qMax(start, marker.second));
            events += visibleSeconds * 0.5;
        }
    }
    return {events / bodySeconds, qMin(1.0, fireworkSeconds / bodySeconds)};
}

qint64 estimatedQualityVideoKbps(const VideoExportTask& task, const VideoExportTiming& timing,
                               const QString& encoder)
{
    const int introFrames = qMin(timing.outputFrameCount, timing.introFrameCount);
    const int leadFrames = qMin(timing.outputFrameCount - introFrames, qRound(timing.leadInSeconds * task.fps));
    const int bodyFrames = timing.outputFrameCount - introFrames - leadFrames;
    const double bodySeconds = static_cast<double>(bodyFrames) / task.fps;
    auto [activity, fireworkShare] = noteActivity(task, bodySeconds);
    const double fieldScale = static_cast<double>(qMin(task.outputWidth, task.outputHeight)) / 1080.0;
    const double mediaScale = std::sqrt(static_cast<double>(task.outputWidth) * task.outputHeight) / 1080.0;
    const bool nvenc = isH264Nvenc(encoder);
    if (nvenc) {
        // Overlapping notes change fewer new pixels. The measured rate bends
        // near eight weighted events/s at 1080p, earlier on smaller fields.
        const double knee = 8.0 * std::sqrt(qMin(1.0, fieldScale));
        if (activity > knee) {
            activity = knee * (2.0 - knee / activity);
        }
    }
    const double frameRateScale = std::pow(static_cast<double>(task.fps) / 60.0, nvenc ? 0.7 : 0.6);
    const double codecScale = encoder.startsWith(QLatin1String("hevc_")) ? 0.75 : 1.0;
    const auto profile = qualitySizeProfile(task.encoding.quality, encoder);
    const double reference = profile.chartKbps * frameRateScale * codecScale;
    const bool hasVideo = miacode::chart_assets::isVideoBackgroundPath(task.backgroundMediaPath);
    const bool hasImage = !task.backgroundMediaPath.isEmpty() && !hasVideo;
    // Still artwork adds keyframe detail even when none of its pixels move.
    const double staticRate = reference * mediaScale * (hasImage ? 0.36 : 0.16);
    constexpr double kReferenceNotesPerSecond = 2.0;
    const double noteReference = profile.noteKbps * frameRateScale * codecScale;
    const double notesRate = noteReference * fieldScale * 0.84 * activity / kReferenceNotesPerSecond;
    // Moving backgrounds and bursts scale with pixel area on H.264 NVENC.
    const double videoScale = nvenc ? mediaScale * mediaScale : mediaScale;
    // Measured separately with and without the full-field particle effect.
    const double fireworkScale = task.fireworkStyle == PreviewFireworkStyle::Modern ? 4.0 : 5.0;
    const double fireworkRate = nvenc ? noteReference * videoScale * fireworkShare * fireworkScale : 0.0;
    const double mediaRate = hasVideo ? profile.videoKbps * frameRateScale * codecScale * videoScale : 0.0;
    const double introRate = reference * mediaScale * 0.75
        + (task.intro.pvPreview ? mediaRate : 0.0);
    const double averageRate = (introFrames * introRate + leadFrames * staticRate
        + bodyFrames * (staticRate + notesRate + mediaRate + fireworkRate)) / timing.outputFrameCount;
    return qMax<qint64>(1, qRound64(averageRate));
}

}  // namespace

qint64 estimateVideoExportSizeBytes(const VideoExportTask& task, const QString& encoder)
{
    if (task.outputWidth <= 0 || task.outputHeight <= 0 || task.fps <= 0) {
        return -1;
    }
    const auto timing = videoExportTiming(task);
    const auto encoding = normalizedVideoEncodingSettings(task.encoding);
    const qint64 videoKbps = encoding.mode == VideoRateMode::Bitrate
        ? encoding.videoBitrateKbps : estimatedQualityVideoKbps(task, timing, encoder);
    return estimateMp4SizeBytes(videoKbps, normalizedVideoExportAudioBitrateKbps(task.audioBitrateKbps),
                                timing.outputFrameCount, task.fps);
}

VideoRatePlan planVideoRate(const VideoEncodingSettings& requested, const VideoRateInputs& inputs)
{
    const VideoEncodingSettings settings = normalizedVideoEncodingSettings(requested);

    VideoRatePlan plan;
    plan.mode = settings.mode;
    plan.quality = settings.quality;
    plan.audioKbps = inputs.audioKbps;
    switch (settings.mode) {
    case VideoRateMode::Bitrate:
        plan.control = VideoRateControl::AverageBitrate;
        plan.videoKbps = settings.videoBitrateKbps;
        plan.maxRateKbps = qRound64(plan.videoKbps * 1.5);
        plan.bufSizeKbps = plan.videoKbps * 2;
        break;
    case VideoRateMode::Quality:
    default:
        plan.control = VideoRateControl::ConstantQuality;
        plan.videoKbps = qualityLevelReferenceKbps(
            settings.quality, inputs.width, inputs.height, inputs.fps, inputs.encoder);
        plan.maxRateKbps = qRound64(plan.videoKbps * 1.5);
        plan.bufSizeKbps = plan.videoKbps * 2;
        break;
    }
    return plan;
}

}  // namespace miacode::video_export
