#pragma once

#include <QString>
#include <QtGlobal>

// Pure audio health policy: channel activity, stall edges, advance-rate probes,
// and log formatting. Backend channel queries live in PlaybackSession.
namespace miacode::audio::health {

inline constexpr double kHealthSampleIntervalSeconds = 5.0;

// Below this ratio, BGM progress is treated as under-delivery (allows normal ~1 Hz timer jitter).
inline constexpr double kAdvanceProbeUnderrunThreshold = 0.97;

// --- Channel activity ---

enum class ChannelActivity {
    Unknown,
    Stopped,
    Playing,
    Stalled,
    Paused,
    PausedDevice,
};

inline const char* activityName(ChannelActivity activity) {
    switch (activity) {
    case ChannelActivity::Stopped:
        return "stopped";
    case ChannelActivity::Playing:
        return "playing";
    case ChannelActivity::Stalled:
        return "stalled";
    case ChannelActivity::Paused:
        return "paused";
    case ChannelActivity::PausedDevice:
        return "paused_device";
    case ChannelActivity::Unknown:
    default:
        return "unknown";
    }
}

inline bool isUnderrun(ChannelActivity activity) {
    return activity == ChannelActivity::Stalled;
}

// --- Stall tracking ---

enum class StallEdge {
    None,
    Begin,
    End,
};

// Latches stall state so a multi-second underrun logs only its begin/end edges and duration.
struct StallTracker {
    bool stalled = false;
    quint64 stallCount = 0;
    double stallStartSecond = -1.0;
};

inline StallEdge updateStall(StallTracker* tracker, bool stalledNow, double second) {
    if (tracker == nullptr || stalledNow == tracker->stalled) {
        return StallEdge::None;
    }

    tracker->stalled = stalledNow;
    if (stalledNow) {
        tracker->stallStartSecond = second;
        tracker->stallCount += 1;
        return StallEdge::Begin;
    }
    return StallEdge::End;
}

inline qint64 stallDurationMs(const StallTracker& tracker, double second) {
    if (tracker.stallStartSecond < 0.0) {
        return -1;
    }
    const double elapsed = second - tracker.stallStartSecond;
    return elapsed > 0.0 ? static_cast<qint64>(elapsed * 1000.0) : 0;
}

// Throttle periodic health logs; backward seeks trigger an immediate sample.
inline bool shouldLogHealth(double second, double lastLoggedSecond,
                            double intervalSeconds = kHealthSampleIntervalSeconds) {
    if (lastLoggedSecond < 0.0) {
        return true;
    }
    const double delta = second - lastLoggedSecond;
    return delta < 0.0 || delta >= intervalSeconds;
}

// --- Advance-rate probe ---

// Compares music-source advance against wall-clock time to detect silence hidden
// by a nonstop mixer.
struct AdvanceProbe {
    bool valid = false;
    double advanceRatio = -1.0; // (deltaBgmRaw) / (deltaWall * rate) when valid.
    bool underrunEstimate = false;
};

inline AdvanceProbe computeAdvanceProbe(ChannelActivity previousActivity, double previousBgmRawSecond,
                                        qint64 previousSampledAtMs, quint64 previousContinuityEpoch,
                                        ChannelActivity currentActivity, double currentBgmRawSecond,
                                        qint64 currentSampledAtMs, quint64 currentContinuityEpoch,
                                        double playbackRate) {
    AdvanceProbe result;
    if (previousActivity != ChannelActivity::Playing || currentActivity != ChannelActivity::Playing
        || previousContinuityEpoch != currentContinuityEpoch) {
        return result;
    }

    const double elapsedSeconds = static_cast<double>(currentSampledAtMs - previousSampledAtMs) / 1000.0;
    const double rate = playbackRate > 0.0 ? playbackRate : 1.0;
    const double expectedAdvance = elapsedSeconds * rate;
    if (expectedAdvance <= 0.0) {
        return result;
    }

    result.valid = true;
    result.advanceRatio = (currentBgmRawSecond - previousBgmRawSecond) / expectedAdvance;
    result.underrunEstimate = result.advanceRatio < kAdvanceProbeUnderrunThreshold;
    return result;
}

// --- Buffer snapshot & log payloads ---

// Native BASS device/buffer metrics; -1 marks an unavailable field.
struct BufferSnapshot {
    qint64 minBufferMs = -1;    // BASS_INFO::minbuf
    qint64 initLatencyMs = -1;  // BASS_INFO::latency
    qint64 configBufferMs = -1; // BASS_CONFIG_BUFFER
    qint64 updatePeriodMs = -1; // BASS_CONFIG_UPDATEPERIOD
    qint64 updateThreads = -1;  // BASS_CONFIG_UPDATETHREADS
    qint64 deviceFreq = -1;     // BASS_INFO::freq
    qint64 bufferedBytes = -1;  // BASS_DATA_AVAILABLE on the mixer
    qint64 bufferedMs = -1;
};

inline QString healthPayload(quint64 transactionId, double second, ChannelActivity mixerActivity,
                             ChannelActivity backgroundActivity, const StallTracker& tracker,
                             const BufferSnapshot& buffers, bool mmcssRegisteredOnAudioThreads,
                             const QString& appMmcssTaskClass, const AdvanceProbe& advanceProbe) {
    return QStringLiteral(
               "bass_audio_health txn=%1 second=%2 mixer_active=%3 bgm_active=%4 underrun=%5 "
               "stall_count=%6 stall_ms=%7 buffered_ms=%8 buffered_bytes=%9 config_buffer_ms=%10 "
               "min_buffer_ms=%11 update_period_ms=%12 update_threads=%13 init_latency_ms=%14 "
               "device_freq=%15 bass_mmcss_registered_by_app=%16 app_mmcss_task_class=%17 "
               "advance_ratio=%18 underrun_est=%19")
        .arg(transactionId)
        .arg(second, 0, 'f', 3)
        .arg(QLatin1String(activityName(mixerActivity)))
        .arg(QLatin1String(activityName(backgroundActivity)))
        .arg((isUnderrun(mixerActivity) || isUnderrun(backgroundActivity)) ? 1 : 0)
        .arg(tracker.stallCount)
        .arg(stallDurationMs(tracker, second))
        .arg(buffers.bufferedMs)
        .arg(buffers.bufferedBytes)
        .arg(buffers.configBufferMs)
        .arg(buffers.minBufferMs)
        .arg(buffers.updatePeriodMs)
        .arg(buffers.updateThreads)
        .arg(buffers.initLatencyMs)
        .arg(buffers.deviceFreq)
        .arg(mmcssRegisteredOnAudioThreads ? 1 : 0)
        .arg(appMmcssTaskClass.isEmpty() ? QStringLiteral("(none)") : appMmcssTaskClass)
        .arg(advanceProbe.advanceRatio, 0, 'f', 3)
        .arg(advanceProbe.underrunEstimate ? 1 : 0);
}

inline QString stallEdgePayload(StallEdge edge, quint64 transactionId, double second,
                                ChannelActivity mixerActivity, ChannelActivity backgroundActivity,
                                const StallTracker& tracker) {
    return QStringLiteral("bass_audio_stall edge=%1 txn=%2 second=%3 mixer_active=%4 bgm_active=%5 "
                          "stall_count=%6 stall_ms=%7")
        .arg(edge == StallEdge::Begin ? QStringLiteral("begin") : QStringLiteral("end"))
        .arg(transactionId)
        .arg(second, 0, 'f', 3)
        .arg(QLatin1String(activityName(mixerActivity)))
        .arg(QLatin1String(activityName(backgroundActivity)))
        .arg(tracker.stallCount)
        .arg(stallDurationMs(tracker, second));
}

} // namespace miacode::audio::health
