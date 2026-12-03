#include "audio/playback/SfxScheduler.h"

#include "bass.h"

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

    // Populate all entries first so every SyncEntry address stays stable once callbacks are armed.
    entries_.reserve(actions.size());
    for (const auto& action : actions) {
        entries_.push_back({action, this, 0});
    }

    for (auto& entry : entries_) {
        if (entry.action.chartSeconds <= clock.chartAnchor + kImmediateTriggerToleranceSeconds) {
            if (!executeAction(entry.action)) {
                cancelLocked();
                return false;
            }
            continue;
        }

        const QWORD syncBytePosition = clock.mixerBytePositionAt(entry.action.chartSeconds);
        entry.syncHandle = BASS_ChannelSetSync(
            mixer.handle(), BASS_SYNC_POS | BASS_SYNC_MIXTIME | BASS_SYNC_ONETIME, syncBytePosition,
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
    entry->owner->executeAction(entry->action);
}

} // namespace miacode::audio
