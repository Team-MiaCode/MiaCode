#pragma once

#include "audio/runtime/AudioCommand.h"

#include <deque>
#include <mutex>
#include <optional>
#include <vector>

namespace miacode::audio {

struct EnqueueResult {
    bool accepted = false;
    bool replaced = false;
    bool coalesced = false;
    CommandError error = CommandError::None;
    quint64 retiredSequence = 0;
    std::vector<AudioCommand> invalidatedCommands;
};

// Priority-stratified, bounded command queue for AudioThread with dedicated
// slots for shutdown, device-change cutoff barriers, and manual pauses.
class CommandQueue {
public:
    static constexpr qsizetype kHighCapacity = 16;
    static constexpr qsizetype kOrderedCapacity = 128;
    static constexpr qsizetype kAuditionCapacity = 32;

    EnqueueResult enqueue(AudioCommand command);

    // Atomically advances the generation watermark, evicts stale playback work,
    // and installs the device-change pause barrier under one lock.
    EnqueueResult enqueueDeviceChangePauseBarrier(AudioCommand command);
    EnqueueResult beginShutdown(AudioCommand shutdown = makeHigh(CommandKind::Shutdown));

    std::optional<AudioCommand> takeNext();

    void invalidateBefore(quint64 generation);
    bool containsInvalidatablePlaybackGeneration(quint64 generation) const;
    bool empty() const;
    qsizetype size() const;
    bool isShuttingDown() const;

private:
    struct Entry {
        AudioCommand command;
        quint64 order = 0;
    };

    Entry makeEntry(AudioCommand command);
    EnqueueResult pushBoundedLocked(std::deque<Entry>& lane, qsizetype capacity, AudioCommand command);
    void invalidateStalePlaybackLocked(quint64 generation,
                                       std::vector<AudioCommand>* invalidatedOut = nullptr);
    std::optional<AudioCommand> takeHighLocked();

    mutable std::mutex mutex_;
    std::deque<Entry> high_;
    std::deque<Entry> ordered_;
    std::deque<Entry> auditions_;
    std::optional<Entry> shutdown_;
    std::optional<Entry> devicePause_;
    std::optional<Entry> manualPause_;

    quint64 nextOrder_ = 1;
    quint64 minimumPlaybackGeneration_ = 0;
    bool shuttingDown_ = false;
};

} // namespace miacode::audio
