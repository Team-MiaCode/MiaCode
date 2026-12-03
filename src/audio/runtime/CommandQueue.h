#pragma once

#include "audio/runtime/AudioCommand.h"

#include <deque>
#include <mutex>
#include <optional>
#include <vector>

namespace miacode::audio {

struct EnqueueResult
{
    bool accepted = false;
    bool replaced = false;
    bool coalesced = false;
    CommandError error = CommandError::None;
    quint64 retiredSequence = 0;
    std::vector<AudioCommand> invalidatedCommands;
};

class CommandQueue
{
public:
    static constexpr qsizetype kHighCapacity = 16;
    static constexpr qsizetype kOrderedCapacity = 128;
    static constexpr qsizetype kAuditionCapacity = 32;

    EnqueueResult enqueue(AudioCommand command);
    // The device pause must establish its generation watermark and reserve its command
    // under one queue lock, so no old playback work can slip in between those actions.
    EnqueueResult enqueueDeviceChangePauseBarrier(AudioCommand command);
    EnqueueResult beginShutdown(AudioCommand shutdown = makeHigh(CommandKind::Shutdown));
    std::optional<AudioCommand> takeNext();

    void invalidateBefore(quint64 generation);
    bool containsInvalidatablePlaybackGeneration(quint64 generation) const;
    bool empty() const;
    qsizetype size() const;
    bool isShuttingDown() const;

private:
    struct Entry
    {
        AudioCommand command;
        quint64 enqueueOrder = 0;
    };

    Entry makeEntry(AudioCommand command);
    std::optional<AudioCommand> takeHigh();

    mutable std::mutex mutex_;
    std::deque<Entry> high_;
    std::deque<Entry> ordered_;
    std::deque<Entry> auditions_;
    std::optional<Entry> shutdown_;
    std::optional<Entry> devicePause_;
    std::optional<Entry> manualPause_;
    quint64 nextEnqueueOrder_ = 1;
    quint64 minimumPlaybackGeneration_ = 0;
    bool shuttingDown_ = false;
};

} // namespace miacode::audio
