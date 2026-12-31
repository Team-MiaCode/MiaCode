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
                                      const std::vector<ScheduledVoiceAction>& actions,
                                      quint64 throughPosition) {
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

    return extendLocked(clock.mixerAnchor, throughPosition);
}

bool SfxScheduler::needsExtension(quint64 throughPosition) const {
    return nextToArm_ < entries_.size() && actions_[entries_[nextToArm_].begin].position <= throughPosition;
}

bool SfxScheduler::extendLocked(quint64 currentPosition, quint64 throughPosition) {
    // The entries stay at stable addresses. Only the lookahead window owns
    // native callbacks, so pausing a long chart has bounded mixer-lock cost.
    while (firstActive_ < nextToArm_ && entries_[firstActive_].syncHandle == 0) {
        ++firstActive_;
    }
    while (needsExtension(throughPosition)) {
        auto& entry = entries_[nextToArm_++];
        const QWORD position = actions_[entry.begin].position;
        if (position <= currentPosition) {
            if (!executeActions(entry)) {
                cancelLocked();
                return false;
            }
            continue;
        }

        entry.syncHandle = BASS_ChannelSetSync(
            mixer_->handle(), BASS_SYNC_POS | BASS_SYNC_MIXTIME | BASS_SYNC_ONETIME, position,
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
        for (std::size_t index = firstActive_; index < nextToArm_; ++index) {
            const auto& entry = entries_[index];
            if (entry.syncHandle != 0) {
                BASS_ChannelRemoveSync(mixer_->handle(), entry.syncHandle);
            }
        }
    }
    entries_.clear();
    actions_.clear();
    firstActive_ = 0;
    nextToArm_ = 0;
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

void CALLBACK SfxScheduler::handlePositionSync(HSYNC, DWORD, DWORD, void* userData) {
    auto* entry = static_cast<SyncEntry*>(userData);
    entry->syncHandle = 0;
    entry->owner->executeActions(*entry);
}

} // namespace miacode::audio
