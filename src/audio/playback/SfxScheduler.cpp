#include "audio/playback/SfxScheduler.h"

#include <algorithm>

namespace miacode::audio {
namespace {

constexpr double kImmediateTriggerToleranceSeconds = 1.0e-6;

} // namespace

SfxScheduler::~SfxScheduler() {
    cancel();
}

bool SfxScheduler::installSyncsLocked(BassMixer& mixer, const ClockMapping& clock,
                                      const std::vector<ScheduledVoiceAction>& actions) {
    cancelLocked();
    callbackError_.store(0, std::memory_order_release);
    mixer_ = &mixer;

    actions_.reserve(actions.size());
    for (const auto& action : actions) {
        const quint64 position = action.chartSeconds <= clock.chartAnchor + kImmediateTriggerToleranceSeconds
            ? clock.mixerAnchor
            : clock.mixerBytePositionAt(action.chartSeconds);
        actions_.push_back({position, action});
    }
    std::stable_sort(actions_.begin(), actions_.end(), [](const auto& left, const auto& right) {
        return left.position < right.position;
    });

    // BASS may call separate syncs at the same frame in any order.
    entries_.reserve(actions.size());
    for (std::size_t begin = 0; begin < actions_.size();) {
        std::size_t end = begin + 1;
        while (end < actions_.size() && actions_[end].position == actions_[begin].position) {
            ++end;
        }
        entries_.push_back({this, begin, end});
        begin = end;
    }

    for (auto& entry : entries_) {
        const QWORD position = actions_[entry.begin].position;
        if (position == clock.mixerAnchor) {
            if (!executeActions(entry)) {
                cancelLocked();
                return false;
            }
            continue;
        }

        entry.syncHandle = BASS_ChannelSetSync(
            mixer.handle(), BASS_SYNC_POS | BASS_SYNC_MIXTIME | BASS_SYNC_ONETIME, position,
            &SfxScheduler::handlePositionSync, &entry);
        if (entry.syncHandle == 0) {
            callbackError_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
            cancelLocked();
            return false;
        }
    }
    return true;
}

void SfxScheduler::cancelLocked() {
    if (mixer_ != nullptr) {
        for (const auto& entry : entries_) {
            if (entry.syncHandle != 0) {
                BASS_ChannelRemoveSync(mixer_->handle(), entry.syncHandle);
            }
        }
    }
    entries_.clear();
    actions_.clear();
    mixer_ = nullptr;
}

void SfxScheduler::cancel() noexcept {
    if (mixer_ == nullptr) {
        return;
    }

    try {
        const BassMixer::Lock lock(*mixer_);
        cancelLocked();
    } catch (...) {
        // Invalid native mixer has no producer left; retire callback records anyway.
        cancelLocked();
    }
}

bool SfxScheduler::executeActions(const SyncEntry& entry) {
    bool succeeded = true;
    for (std::size_t index = entry.begin; index < entry.end; ++index) {
        if (!executeAction(actions_[index].action)) {
            succeeded = false;
        }
    }
    return succeeded;
}

bool SfxScheduler::executeAction(const ScheduledVoiceAction& action) {
    if (action.voice == nullptr || !action.voice->isOpen()) {
        return true;
    }

    bool succeeded = false;
    if (action.pauseVoice) {
        succeeded = action.voice->pause();
    } else if (action.restartVoice) {
        succeeded = action.voice->trigger(action.gain, action.sourceSeconds);
    } else {
        succeeded = action.voice->play();
    }

    if (!succeeded) {
        callbackError_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
    }
    triggeredCount_.fetch_add(1, std::memory_order_relaxed);
    return succeeded;
}

void CALLBACK SfxScheduler::handlePositionSync(quint32, quint32, quint32, void* userData) {
    auto* entry = static_cast<SyncEntry*>(userData);
    entry->owner->executeActions(*entry);
}

} // namespace miacode::audio
