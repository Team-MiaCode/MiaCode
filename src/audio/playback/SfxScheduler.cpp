#include "audio/playback/SfxScheduler.h"

#include "bass.h"

namespace miacode::audio {

SfxScheduler::~SfxScheduler()
{
    cancel();
}

bool SfxScheduler::installSyncsLocked(
    BassMixer& mixer, const ClockMapping& clockMapping, const std::vector<ScheduledVoiceAction>& actions)
{
    cancelLocked();
    callbackErrorCode_.store(0, std::memory_order_release);
    masterMixer_ = &mixer;
    entries_.reserve(actions.size());
    for (const auto& action : actions) {
        entries_.push_back({action, this, 0});
    }
    // Every entry has a stable address before any callback can observe it.
    for (auto& entry : entries_) {
        if (entry.action.chartSeconds <= clockMapping.anchorChartSeconds + 1.0e-6) {
            if (!executeAction(entry.action)) {
                cancelLocked();
                return false;
            }
            continue;
        }
        entry.syncHandle =
            BASS_ChannelSetSync(mixer.handle(), BASS_SYNC_POS | BASS_SYNC_MIXTIME | BASS_SYNC_ONETIME,
                clockMapping.mixerBytePositionAt(entry.action.chartSeconds),
                &SfxScheduler::handlePositionSync, &entry);
        if (!entry.syncHandle) {
            callbackErrorCode_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
            cancelLocked();
            return false;
        }
    }
    return true;
}

void SfxScheduler::cancelLocked()
{
    if (masterMixer_) {
        for (const auto& entry : entries_) {
            if (entry.syncHandle) {
                BASS_ChannelRemoveSync(masterMixer_->handle(), entry.syncHandle);
            }
        }
    }
    entries_.clear();
    masterMixer_ = nullptr;
}

void SfxScheduler::cancel() noexcept
{
    if (!masterMixer_) {
        return;
    }
    try {
        const BassMixer::Lock lock(*masterMixer_);
        cancelLocked();
    } catch (...) {
        // An invalid native mixer has no producer left; retire its callback records.
        cancelLocked();
    }
}

bool SfxScheduler::executeAction(const ScheduledVoiceAction& action)
{
    if (!action.voice || !action.voice->isOpen()) {
        return true;
    }
    const bool success = action.pauseVoice
        ? action.voice->pause()
        : (action.restartVoice ? action.voice->trigger(action.gain, action.sourceSeconds)
                               : action.voice->play());
    if (!success) {
        callbackErrorCode_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
    }
    triggeredActionCount_.fetch_add(1, std::memory_order_relaxed);
    return success;
}

void CALLBACK SfxScheduler::handlePositionSync(quint32, quint32, quint32, void* userData)
{
    auto* entry = static_cast<SyncEntry*>(userData);
    entry->owner->executeAction(entry->action);
}

} // namespace miacode::audio
