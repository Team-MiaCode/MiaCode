#pragma once

#include "audio/diagnostics/OutputGlitchProbe.h"

#include <QtGlobal>

#include <array>
#include <atomic>
#include <cstddef>

// Lock-free SPSC ring: the BASS DSP callback produces events, AudioThread drains them.
namespace miacode::audio::output_glitch {

class GlitchRing {
public:
    static constexpr std::size_t kCapacity = 512;

    // Producer side (BASS DSP callback thread only).
    bool tryPush(const GlitchEvent& event) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t nextHead = advance(head);
        if (nextHead == tail_.load(std::memory_order_acquire)) {
            droppedCount_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        events_[head] = event;
        head_.store(nextHead, std::memory_order_release);
        return true;
    }

    // Consumer side (AudioThread only).
    bool tryPop(GlitchEvent* out) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }

        *out = events_[tail];
        tail_.store(advance(tail), std::memory_order_release);
        return true;
    }

    quint64 takeDroppedCount() { return droppedCount_.exchange(0, std::memory_order_relaxed); }

    // Call only after the DSP producer has been detached.
    void reset() {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
        droppedCount_.store(0, std::memory_order_relaxed);
    }

private:
    static std::size_t advance(std::size_t index) {
        const std::size_t next = index + 1;
        return next == kCapacity ? 0 : next;
    }

    std::array<GlitchEvent, kCapacity> events_{};
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
    std::atomic<quint64> droppedCount_{0};
};

} // namespace miacode::audio::output_glitch
