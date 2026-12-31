#pragma once

#include <QString>
#include <QtGlobal>

struct VideoExportTask;

namespace miacode::video_export {

enum class VideoRateMode {
    Quality,
    Bitrate,
};

enum class VideoQualityLevel {
    High,
    Standard,
    Small,
};

inline constexpr int kVideoBitrateMinKbps = 100;
inline constexpr int kVideoBitrateMaxKbps = 100000;
inline constexpr int kVideoBitrateDefaultKbps = 8000;
inline constexpr int kVideoGopSeconds = 2;

// The export page's rate-control choice. Every video encoder argument is derived
// from this and nothing else, so what the page shows is what the encoder gets.
struct VideoEncodingSettings {
    VideoRateMode mode = VideoRateMode::Quality;
    VideoQualityLevel quality = VideoQualityLevel::Standard;
    int videoBitrateKbps = kVideoBitrateDefaultKbps;

    bool operator==(const VideoEncodingSettings&) const = default;
};

VideoEncodingSettings normalizedVideoEncodingSettings(VideoEncodingSettings settings);

QString videoRateModeToken(VideoRateMode mode);
VideoRateMode videoRateModeFromToken(const QString& token, VideoRateMode fallback);
QString videoQualityLevelToken(VideoQualityLevel level);
VideoQualityLevel videoQualityLevelFromToken(const QString& token, VideoQualityLevel fallback);

enum class VideoRateControl {
    ConstantQuality,
    AverageBitrate,
};

QString videoRateControlToken(VideoRateControl control);

struct VideoRateInputs {
    int width = 0;
    int height = 0;
    int fps = 0;
    int audioKbps = 0;
    // Encoder used to select a fallback bitrate when constant quality is unavailable.
    QString encoder;
};

struct VideoRatePlan {
    VideoRateMode mode = VideoRateMode::Quality;
    VideoQualityLevel quality = VideoQualityLevel::Standard;
    VideoRateControl control = VideoRateControl::ConstantQuality;
    // Average-bitrate target, or a fallback when constant quality is unavailable.
    qint64 videoKbps = 0;
    qint64 maxRateKbps = 0;
    qint64 bufSizeKbps = 0;
    int audioKbps = 0;
};

// The encoder's rate computation, independent of the file size estimate.
VideoRatePlan planVideoRate(const VideoEncodingSettings& settings, const VideoRateInputs& inputs);

// Immediate estimate from target bitrates and the actual output frame count.
qint64 estimateMp4SizeBytes(qint64 videoKbps, int audioKbps, int videoFrameCount, int fps);

// Quality presets use a lightweight content model; manual mode uses its target bitrate.
qint64 estimateVideoExportSizeBytes(const ::VideoExportTask& task, const QString& encoder);

// Reference target used only when an encoder cannot carry constant quality.
qint64 qualityLevelReferenceKbps(
    VideoQualityLevel level, int width, int height, int fps, const QString& encoder);

// The last working hardware encoder, else a platform default.
QString plannedVideoEncoder();

}  // namespace miacode::video_export
