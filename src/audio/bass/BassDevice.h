#pragma once

#include <QtGlobal>

namespace miacode::audio {

// Reference-counted lease for one initialized BASS device, independent of the
// calling thread's currently selected device.
class BassDevice final {
public:
    BassDevice() = default;
    ~BassDevice();

    BassDevice(const BassDevice&) = delete;
    BassDevice& operator=(const BassDevice&) = delete;
    BassDevice(BassDevice&& other) noexcept;
    BassDevice& operator=(BassDevice&& other) noexcept;

    static BassDevice acquire(int deviceIndex, int sampleRateHz, quint32 flags = 0, int* errorCode = nullptr);

    bool isAcquired() const noexcept { return deviceIndex_ >= 0; }
    int index() const noexcept { return deviceIndex_; }

    bool select() const noexcept;
    void release() noexcept;

private:
    explicit BassDevice(int deviceIndex) : deviceIndex_(deviceIndex) {}

    int deviceIndex_ = -1;
};

// Restores the calling thread's BASS device selection when leaving scope.
class BassDeviceSelection final {
public:
    explicit BassDeviceSelection(const BassDevice& device) noexcept;
    explicit BassDeviceSelection(int deviceIndex) noexcept;
    ~BassDeviceSelection();

    BassDeviceSelection(const BassDeviceSelection&) = delete;
    BassDeviceSelection& operator=(const BassDeviceSelection&) = delete;

    bool isSelected() const noexcept { return selected_; }

private:
    quint32 previousDevice_;
    bool selected_;
};

} // namespace miacode::audio
