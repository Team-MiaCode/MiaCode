#pragma once

#include <QtGlobal>

namespace miacode::audio {

// A lease owns one concrete BASS device, independently of the calling thread's selection.
class BassDevice final
{
public:
    BassDevice() = default;
    ~BassDevice();
    BassDevice(const BassDevice&) = delete;
    BassDevice& operator=(const BassDevice&) = delete;
    BassDevice(BassDevice&& other) noexcept;
    BassDevice& operator=(BassDevice&& other) noexcept;

    static BassDevice acquire(int deviceIndex, int sampleRateHz, quint32 flags = 0, int* errorCode = nullptr);

    bool isAcquired() const noexcept
    {
        return deviceIndex_ >= 0;
    }

    int index() const noexcept
    {
        return deviceIndex_;
    }

    bool select() const noexcept;
    void release() noexcept;

private:
    explicit BassDevice(int deviceIndex) : deviceIndex_(deviceIndex)
    {
    }

    int deviceIndex_ = -1;
};

// Restore the caller's device after a bounded decode/export operation.
class BassDeviceSelection final
{
public:
    explicit BassDeviceSelection(const BassDevice& device) noexcept;
    ~BassDeviceSelection();
    BassDeviceSelection(const BassDeviceSelection&) = delete;
    BassDeviceSelection& operator=(const BassDeviceSelection&) = delete;

    bool isSelected() const noexcept
    {
        return deviceSelected_;
    }

private:
    quint32 previousDeviceIndex_;
    bool deviceSelected_;
};

} // namespace miacode::audio
