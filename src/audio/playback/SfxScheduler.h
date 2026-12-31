#pragma once

#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/ClockMapping.h"

#include <atomic>
#include <limits>
#include <vector>

#include "bass.h"

namespace miacode::audio {

struct ScheduledVoiceAction {
    double chartSeconds = 0.0;
    BassVoice* voice = nullptr;
    bool pauseVoice = false;
    bool restartVoice = true;
    double gain = 1.0;
    double sourceSeconds = 0.0;
};

// Installs sample-accurate BASS mixtime sync callbacks on a locked BassMixer.
class SfxScheduler final {
public:
    ~SfxScheduler();

    // Caller must hold BassMixer::Lock across the transport transition.
    bool installSyncsLocked(BassMixer& mixer, const ClockMapping& clock,
                            const std::vector<ScheduledVoiceAction>& actions,
                            quint64 throughPosition = std::numeric_limits<quint64>::max());
    bool extendLocked(quint64 currentPosition, quint64 throughPosition);
    bool needsExtension(quint64 throughPosition) const;
    void cancelLocked();
    void cancel() noexcept;

    int takeCallbackError() { return callbackError_.exchange(0, std::memory_order_acq_rel); }
    quint64 triggeredActionCount() const { return triggeredCount_.load(std::memory_order_relaxed); }

private:
    struct PositionedAction {
        quint64 position;
        ScheduledVoiceAction action;
    };

    struct SyncEntry {
        SfxScheduler* owner;
        std::size_t begin;
        std::size_t end;
        quint32 syncHandle = 0;
    };

    static void CALLBACK handlePositionSync(HSYNC sync, DWORD channel, DWORD data, void* userData);
    bool executeActions(const SyncEntry& entry);
    bool executeAction(const ScheduledVoiceAction& action);

    BassMixer* mixer_ = nullptr;
    std::vector<PositionedAction> actions_;
    std::vector<SyncEntry> entries_;
    std::size_t firstActive_ = 0;
    std::size_t nextToArm_ = 0;
    std::atomic_int callbackError_{0};
    std::atomic<quint64> triggeredCount_{0};
};

} // namespace miacode::audio
