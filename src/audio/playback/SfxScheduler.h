#pragma once

#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/ClockMapping.h"

#include <atomic>
#include <vector>

#include "bass.h"

namespace miacode::audio {

struct ScheduledVoiceAction
{
    double chartSeconds = 0.0;
    BassVoice* voice = nullptr;
    bool pauseVoice = false;
    bool restartVoice = true;
    double gain = 1.0;
    double sourceSeconds = 0.0;
};

class SfxScheduler final
{
public:
    ~SfxScheduler();
    // The caller holds BassMixer::Lock across the complete transport transition.
    bool installSyncsLocked(
        BassMixer& mixer, const ClockMapping& clockMapping, const std::vector<ScheduledVoiceAction>& actions);
    void cancelLocked();
    void cancel() noexcept;

    int takeCallbackError()
    {
        return callbackErrorCode_.exchange(0, std::memory_order_acq_rel);
    }

    quint64 triggeredActionCount() const
    {
        return triggeredActionCount_.load(std::memory_order_relaxed);
    }

private:
    struct SyncEntry
    {
        ScheduledVoiceAction action;
        SfxScheduler* owner = nullptr;
        quint32 syncHandle = 0;
    };

    static void CALLBACK handlePositionSync(
        quint32 syncHandle, quint32 channel, quint32 data, void* userData);
    bool executeAction(const ScheduledVoiceAction& action);
    BassMixer* masterMixer_ = nullptr;
    std::vector<SyncEntry> entries_;
    std::atomic_int callbackErrorCode_{0};
    std::atomic<quint64> triggeredActionCount_{0};
};

} // namespace miacode::audio
