#pragma once

#include <QtGlobal>
#include <memory>

namespace miacode::audio {

class OutputMonitor final
{
public:
    OutputMonitor();
    ~OutputMonitor();
    void attach(quint32 mixer);
    void detach();
    void drain(quint64 transactionId);

private:
    struct DspState;
    std::unique_ptr<DspState> dspState_;
    quint32 mixerHandle_ = 0;
    quint32 dspHandle_ = 0;
};

} // namespace miacode::audio
