#pragma once

#include "audio/AudioTypes.h"

#include <atomic>
#include <mutex>

namespace miacode::audio {

// Shared emergency-pause bridge between one AudioService and its PlaybackSession.
// Native route notifications can silence the mixer without owning stream handles.
class BassOutputCutoff final {
public:
    class ResumeGuard final {
    public:
        ResumeGuard(BassOutputCutoff& cutoff, quint64 generation);

        bool isAllowed() const { return allowed_; }

    private:
        std::unique_lock<std::mutex> lock_;
        bool allowed_;
    };

    bool arm(quint32 mixerHandle, int deviceIndex, quint64 generation);
    void disarm();
    OutputCutoffResult pause();
    void setPlaybackBoundary(quint64 generation);
    bool allowsPlayback(quint64 generation) const;

private:
    std::atomic<quint64> playbackBoundary_{0};
    std::mutex mutex_;
    quint32 mixerHandle_ = 0;
    int deviceIndex_ = -1;
};

} // namespace miacode::audio
