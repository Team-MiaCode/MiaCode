#pragma once

#include "audio/diagnostics/AudioHealth.h"

#include <QString>
#include <QVector>

namespace miacode::audio {

enum class AudioOutputMode {
    Realtime,
    Decode,
    Silent,
};

enum class RetainedPlaybackMode {
    None,
    PausedExact,
    PausedAnchored,
    Invalidated,
};

enum class RetainedBgmState {
    NoneLoaded,
    LoadedUsable,
    MissingOnDiskIgnored,
};

struct PausePreviewResult {
    bool usedBackgroundTrack = false;
    double pauseSecond = 0.0;
    RetainedPlaybackMode retainedMode = RetainedPlaybackMode::None;
    RetainedBgmState retainedMusicState = RetainedBgmState::NoneLoaded;
};

// One presentation timestamp from the output mixer, including silent lead-in and tails.
struct PlaybackClockSample {
    quint64 generation = 0;
    quint64 transactionId = 0;
    qint64 sampledAtNs = 0;
    double startSecond = 0.0;
    double second = 0.0;
    double rate = 1.0;

    double positionAt(qint64 nowNs) const {
        const double elapsed = static_cast<double>(qMax<qint64>(0, nowNs - sampledAtNs)) / 1'000'000'000.0;
        return qMax(startSecond, second + elapsed * rate);
    }
};

// Sampled by AudioThread on the session-owning thread; unavailable fields keep their sentinels.
struct AudioHealthSample {
    health::ChannelActivity mixerActivity = health::ChannelActivity::Unknown;
    health::ChannelActivity backgroundActivity = health::ChannelActivity::Unknown;
    health::BufferSnapshot buffer;
    double bgmRawSecond = -1.0;
    qint64 sampledAtMs = 0;
    quint64 sequence = 0;

    // Incremented on discontinuous BGM jumps (seek, live rate change) so advance-rate
    // probes only compare samples from the same continuous segment.
    quint64 continuityEpoch = 0;

    // Content advance rate relative to wall-clock time when bgmRawSecond was captured.
    double bgmPlaybackRate = 1.0;
};

struct OutputCutoffResult {
    bool available = false;
    bool attempted = false;
    bool paused = false;
    int outputDeviceIndex = -1;
    int nativeErrorCode = 0;
    qint64 startedMonotonicNs = 0;
    qint64 finishedMonotonicNs = 0;
};

} // namespace miacode::audio
