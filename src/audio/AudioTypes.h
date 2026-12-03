#pragma once

#include <QString>
#include <QVector>

#include "audio/diagnostics/AudioHealth.h"

namespace miacode::audio {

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

// Collected only by AudioThread on the backend-owning thread. Backends that
// have no native health source return this empty payload without allocating a sampler.
struct AudioHealthSample {
    health::ChannelActivity mixerActivity = health::ChannelActivity::Unknown;
    health::ChannelActivity backgroundActivity = health::ChannelActivity::Unknown;
    health::BufferSnapshot buffer;
    double bgmRawSecond = -1.0;
    qint64 sampledAtMs = 0;
    quint64 sequence = 0;
    // A1 (PREVIEW_AUDIO_MASTER_MIXER_STALL_REVIEW_ZH.md): identifies the continuous BGM
    // playback segment this sample was taken during. The backend bumps this whenever the
    // BGM cursor is discontinuously repositioned (seek, live rate change) so two samples'
    // bgmRawSecond are only compared for an advance-rate probe when both carry the same
    // epoch -- otherwise a deliberate jump reads as a false underrun (or hides a real one).
    quint64 continuityEpoch = 0;
    // BGM tempo rate in effect when bgmRawSecond was sampled. bgmRawSecond is a content
    // second and advances at this rate per wall-clock second, not 1:1 with sampledAtMs.
    double bgmPlaybackRate = 1.0;
};

enum class AudioOutputMode { Realtime, Decode, Silent };

struct OutputCutoffResult {
    bool available = false;
    bool attempted = false;
    bool paused = false;
    int outputDeviceIndex = -1;
    int nativeErrorCode = 0;
    qint64 startedMonotonicNs = 0;
    qint64 finishedMonotonicNs = 0;
};

}  // namespace miacode::audio
