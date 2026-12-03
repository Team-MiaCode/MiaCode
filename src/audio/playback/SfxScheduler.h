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
    bool pause = false;
    bool restart = true;
    double gain = 1.0;
    double sourceSeconds = 0.0;
};

class SfxScheduler final
{
public:
    ~SfxScheduler();
    // The caller holds BassMixer::Lock across the complete transport transition.
    bool armLocked(
        BassMixer& mixer, const ClockMapping& clock, const std::vector<ScheduledVoiceAction>& actions);
    void cancelLocked();
    void cancel() noexcept;

    int takeError()
    {
        return callbackError_.exchange(0, std::memory_order_acq_rel);
    }

    quint64 triggeredCount() const
    {
        return triggeredCount_.load(std::memory_order_relaxed);
    }

private:
    struct Entry
    {
        ScheduledVoiceAction action;
        SfxScheduler* owner = nullptr;
        quint32 sync = 0;
    };

    static void CALLBACK onSync(quint32 sync, quint32 channel, quint32 data, void* user);
    bool execute(const ScheduledVoiceAction& action);
    BassMixer* mixer_ = nullptr;
    std::vector<Entry> entries_;
    std::atomic_int callbackError_{0};
    std::atomic<quint64> triggeredCount_{0};
};

} // namespace miacode::audio
