#include "audio/playback/SfxScheduler.h"

#include "bass.h"

namespace miacode::audio {

SfxScheduler::~SfxScheduler()
{
    cancel();
}

bool SfxScheduler::armLocked(
    BassMixer& mixer, const ClockMapping& clock, const std::vector<ScheduledVoiceAction>& actions)
{
    cancelLocked();
    callbackError_.store(0, std::memory_order_release);
    mixer_ = &mixer;
    entries_.reserve(actions.size());
    for (const auto& action : actions) {
        entries_.push_back({action, this, 0});
    }
    // Every entry has a stable address before any callback can observe it.
    for (auto& entry : entries_) {
        if (entry.action.chartSeconds <= clock.chartSeconds + 1.0e-6) {
            if (!execute(entry.action)) {
                cancelLocked();
                return false;
            }
            continue;
        }
        entry.sync =
            BASS_ChannelSetSync(mixer.handle(), BASS_SYNC_POS | BASS_SYNC_MIXTIME | BASS_SYNC_ONETIME,
                clock.positionAt(entry.action.chartSeconds), &SfxScheduler::onSync, &entry);
        if (!entry.sync) {
            callbackError_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
            cancelLocked();
            return false;
        }
    }
    return true;
}

void SfxScheduler::cancelLocked()
{
    if (mixer_) {
        for (const auto& entry : entries_) {
            if (entry.sync) {
                BASS_ChannelRemoveSync(mixer_->handle(), entry.sync);
            }
        }
    }
    entries_.clear();
    mixer_ = nullptr;
}

void SfxScheduler::cancel() noexcept
{
    if (!mixer_) {
        return;
    }
    try {
        const BassMixer::Lock lock(*mixer_);
        cancelLocked();
    } catch (...) {
        // An invalid native mixer has no producer left; retire its callback records.
        cancelLocked();
    }
}

bool SfxScheduler::execute(const ScheduledVoiceAction& action)
{
    if (!action.voice || !action.voice->valid()) {
        return true;
    }
    const bool success = action.pause
        ? action.voice->pause()
        : (action.restart ? action.voice->trigger(action.gain, action.sourceSeconds) : action.voice->play());
    if (!success) {
        callbackError_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
    }
    triggeredCount_.fetch_add(1, std::memory_order_relaxed);
    return success;
}

void CALLBACK SfxScheduler::onSync(quint32, quint32, quint32, void* user)
{
    auto* entry = static_cast<Entry*>(user);
    entry->owner->execute(entry->action);
}

} // namespace miacode::audio
