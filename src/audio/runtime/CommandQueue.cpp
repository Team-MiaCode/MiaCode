#include "audio/runtime/CommandQueue.h"

#include <algorithm>
#include <utility>

namespace miacode::audio {
namespace {

EnqueueResult acceptedResult(bool replaced = false, bool coalesced = false, quint64 retiredSequence = 0) {
    return {true, replaced, coalesced, CommandError::None, retiredSequence, {}};
}

EnqueueResult rejectedResult(CommandError error) {
    return {false, false, false, error, 0, {}};
}

bool isStalePlaybackCommand(const AudioCommand& command, quint64 minGeneration) {
    return commandPolicy(command.kind).invalidatedByPlaybackBoundary
        && command.identity.generation < minGeneration;
}

bool matchesInvalidatableGeneration(const AudioCommand& command, quint64 generation) {
    return commandPolicy(command.kind).invalidatedByPlaybackBoundary
        && command.identity.generation == generation;
}

template <typename Container>
void eraseStaleFromLane(Container& entries, quint64 minGeneration,
                        std::vector<AudioCommand>* invalidatedOut) {
    const auto newEnd = std::remove_if(entries.begin(), entries.end(), [&](auto& entry) {
        if (!isStalePlaybackCommand(entry.command, minGeneration)) {
            return false;
        }
        if (invalidatedOut != nullptr) {
            invalidatedOut->push_back(std::move(entry.command));
        }
        return true;
    });
    entries.erase(newEnd, entries.end());
}

template <typename Entry>
void resetStaleSlot(std::optional<Entry>& slot, quint64 minGeneration,
                    std::vector<AudioCommand>* invalidatedOut) {
    if (!slot || !isStalePlaybackCommand(slot->command, minGeneration)) {
        return;
    }
    if (invalidatedOut != nullptr) {
        invalidatedOut->push_back(std::move(slot->command));
    }
    slot.reset();
}

template <typename Container>
bool laneContainsGeneration(const Container& entries, quint64 generation) {
    return std::any_of(entries.begin(), entries.end(), [generation](const auto& entry) {
        return matchesInvalidatableGeneration(entry.command, generation);
    });
}

template <typename Entry>
bool slotContainsGeneration(const std::optional<Entry>& slot, quint64 generation) {
    return slot && matchesInvalidatableGeneration(slot->command, generation);
}

} // namespace

// --- Producer operations ---

EnqueueResult CommandQueue::enqueue(AudioCommand command) {
    if (command.kind == CommandKind::Shutdown) {
        return beginShutdown(std::move(command));
    }

    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return rejectedResult(CommandError::ShuttingDown);
    }
    if (isStalePlaybackCommand(command, minimumPlaybackGeneration_)) {
        return rejectedResult(CommandError::Stale);
    }

    if (command.kind == CommandKind::DeviceChangePause) {
        if (devicePause_) {
            if (canCoalesce(devicePause_->command, command)) {
                return acceptedResult(false, true, command.identity.sequence);
            }
            return rejectedResult(CommandError::QueueFull);
        }
        devicePause_ = makeEntry(std::move(command));
        return acceptedResult();
    }

    if (command.kind == CommandKind::ManualPause) {
        if (!manualPause_) {
            manualPause_ = makeEntry(std::move(command));
            return acceptedResult();
        }
        return pushBoundedLocked(high_, kHighCapacity, std::move(command));
    }

    switch (commandClass(command.kind)) {
    case CommandClass::High:
        return pushBoundedLocked(high_, kHighCapacity, std::move(command));
    case CommandClass::Ordered:
        return pushBoundedLocked(ordered_, kOrderedCapacity, std::move(command));
    case CommandClass::Audition:
        return pushBoundedLocked(auditions_, kAuditionCapacity, std::move(command));
    }
    return rejectedResult(CommandError::EngineFailure);
}

EnqueueResult CommandQueue::enqueueDeviceChangePauseBarrier(AudioCommand command) {
    if (command.kind != CommandKind::DeviceChangePause) {
        return rejectedResult(CommandError::EngineFailure);
    }

    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return rejectedResult(CommandError::ShuttingDown);
    }
    if (devicePause_) {
        return rejectedResult(CommandError::QueueFull);
    }

    EnqueueResult result = acceptedResult();
    invalidateStalePlaybackLocked(command.identity.generation, &result.invalidatedCommands);
    devicePause_ = makeEntry(std::move(command));
    return result;
}

EnqueueResult CommandQueue::beginShutdown(AudioCommand shutdown) {
    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return rejectedResult(CommandError::ShuttingDown);
    }

    shutdown.kind = CommandKind::Shutdown;
    shutdown_ = makeEntry(std::move(shutdown));
    shuttingDown_ = true;
    return acceptedResult();
}

// --- Consumer operations ---

std::optional<AudioCommand> CommandQueue::takeNext() {
    std::lock_guard lock(mutex_);

    if (std::optional<AudioCommand> highCommand = takeHighLocked()) {
        return highCommand;
    }
    if (!ordered_.empty()) {
        AudioCommand command = std::move(ordered_.front().command);
        ordered_.pop_front();
        return command;
    }
    if (!auditions_.empty()) {
        AudioCommand command = std::move(auditions_.front().command);
        auditions_.pop_front();
        return command;
    }
    return std::nullopt;
}

// --- Invalidation & queries ---

void CommandQueue::invalidateBefore(quint64 generation) {
    std::lock_guard lock(mutex_);
    invalidateStalePlaybackLocked(generation);
}

bool CommandQueue::containsInvalidatablePlaybackGeneration(quint64 generation) const {
    std::lock_guard lock(mutex_);
    return laneContainsGeneration(high_, generation) || laneContainsGeneration(ordered_, generation)
        || laneContainsGeneration(auditions_, generation) || slotContainsGeneration(shutdown_, generation)
        || slotContainsGeneration(devicePause_, generation)
        || slotContainsGeneration(manualPause_, generation);
}

bool CommandQueue::empty() const {
    return size() == 0;
}

qsizetype CommandQueue::size() const {
    std::lock_guard lock(mutex_);
    return static_cast<qsizetype>(high_.size() + ordered_.size() + auditions_.size())
        + (shutdown_ ? 1 : 0) + (devicePause_ ? 1 : 0) + (manualPause_ ? 1 : 0);
}

bool CommandQueue::isShuttingDown() const {
    std::lock_guard lock(mutex_);
    return shuttingDown_;
}

// --- Private helpers ---

CommandQueue::Entry CommandQueue::makeEntry(AudioCommand command) {
    return Entry{std::move(command), nextOrder_++};
}

EnqueueResult CommandQueue::pushBoundedLocked(std::deque<Entry>& lane, qsizetype capacity,
                                              AudioCommand command) {
    if (static_cast<qsizetype>(lane.size()) >= capacity) {
        return rejectedResult(CommandError::QueueFull);
    }
    lane.push_back(makeEntry(std::move(command)));
    return acceptedResult();
}

void CommandQueue::invalidateStalePlaybackLocked(quint64 generation,
                                                 std::vector<AudioCommand>* invalidatedOut) {
    minimumPlaybackGeneration_ = std::max(minimumPlaybackGeneration_, generation);
    eraseStaleFromLane(high_, minimumPlaybackGeneration_, invalidatedOut);
    eraseStaleFromLane(ordered_, minimumPlaybackGeneration_, invalidatedOut);
    eraseStaleFromLane(auditions_, minimumPlaybackGeneration_, invalidatedOut);
    resetStaleSlot(shutdown_, minimumPlaybackGeneration_, invalidatedOut);
    resetStaleSlot(devicePause_, minimumPlaybackGeneration_, invalidatedOut);
    resetStaleSlot(manualPause_, minimumPlaybackGeneration_, invalidatedOut);
}

std::optional<AudioCommand> CommandQueue::takeHighLocked() {
    // Shutdown and device-change barriers always preempt ordinary high-priority commands
    // so no stale playback work can touch a newly switched output route.
    if (shutdown_) {
        AudioCommand command = std::move(shutdown_->command);
        shutdown_.reset();
        return command;
    }
    if (devicePause_) {
        AudioCommand command = std::move(devicePause_->command);
        devicePause_.reset();
        return command;
    }

    const bool hasOrdinaryHigh = !high_.empty();
    const bool hasManualPause = manualPause_.has_value();
    if (!hasOrdinaryHigh && !hasManualPause) {
        return std::nullopt;
    }

    if (hasManualPause && (!hasOrdinaryHigh || manualPause_->order < high_.front().order)) {
        AudioCommand command = std::move(manualPause_->command);
        manualPause_.reset();
        return command;
    }

    AudioCommand command = std::move(high_.front().command);
    high_.pop_front();
    return command;
}

} // namespace miacode::audio
