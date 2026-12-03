#pragma once

#include <QtGlobal>

#include <memory>

namespace miacode::audio {

// Attaches a read-only BASS DSP probe to a live mixer and drains detected glitches
// into the audio debug log from AudioThread.
class OutputMonitor final {
public:
    OutputMonitor();
    ~OutputMonitor();

    void attach(quint32 mixerHandle);
    void detach();
    void drain(quint64 transactionId);

private:
    struct DspState;

    std::unique_ptr<DspState> state_;
    quint32 mixerHandle_ = 0;
    quint32 dspHandle_ = 0;
};

} // namespace miacode::audio
