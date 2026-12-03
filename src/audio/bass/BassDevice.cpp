#include "audio/bass/BassDevice.h"

#include "audio/bass/BassRuntime.h"

#include <map>
#include <mutex>
#include <utility>

#include "bass.h"

namespace miacode::audio {
namespace {

constexpr DWORD kNoDevice = static_cast<DWORD>(-1);

struct DeviceEntry
{
    int references = 0;
    bool owned = false;
};

struct DeviceRegistry
{
    std::mutex mutex;
    std::map<int, DeviceEntry> devices;
};

DeviceRegistry& deviceRegistry()
{
    static DeviceRegistry registry;
    return registry;
}

void restoreDeviceSelection(DWORD previousDevice)
{
    if (previousDevice != kNoDevice && BASS_GetDevice() != previousDevice) {
        BASS_SetDevice(previousDevice);
    }
}

int defaultOutputDeviceIndex()
{
    BASS_DEVICEINFO info{};
    for (DWORD index = 1; BASS_GetDeviceInfo(index, &info); ++index) {
        if ((info.flags & (BASS_DEVICE_ENABLED | BASS_DEVICE_DEFAULT))
                == (BASS_DEVICE_ENABLED | BASS_DEVICE_DEFAULT)
            && info.driver != nullptr) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

} // namespace

BassDevice::~BassDevice()
{
    release();
}

BassDevice::BassDevice(BassDevice&& other) noexcept : deviceIndex_(std::exchange(other.deviceIndex_, -1))
{
}

BassDevice& BassDevice::operator=(BassDevice&& other) noexcept
{
    if (this != &other) {
        release();
        deviceIndex_ = std::exchange(other.deviceIndex_, -1);
    }
    return *this;
}

BassDevice BassDevice::acquire(int deviceIndex, int sampleRateHz, quint32 flags, int* errorCode)
{
    int initializationError = 0;
    if (!BassRuntime::initialize(&initializationError)) {
        if (errorCode) {
            *errorCode = initializationError;
        }
        return {};
    }
    auto& state = deviceRegistry();
    const std::lock_guard lock(state.mutex);
    const DWORD previousDevice = BASS_GetDevice();
    if (deviceIndex < 0) {
        deviceIndex = defaultOutputDeviceIndex();
    }
    auto entry = state.devices.find(deviceIndex);
    if (entry != state.devices.end()) {
        ++entry->second.references;
        if (errorCode) {
            *errorCode = BASS_OK;
        }
        return BassDevice(deviceIndex);
    }
    const bool alreadyInitialized =
        deviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(deviceIndex)) != FALSE;
    if (!alreadyInitialized && !BASS_Init(deviceIndex, sampleRateHz, flags, nullptr, nullptr)) {
        initializationError = static_cast<int>(BASS_ErrorGetCode());
        restoreDeviceSelection(previousDevice);
        if (errorCode) {
            *errorCode = initializationError;
        }
        return {};
    }
    const int resolvedDevice = static_cast<int>(BASS_GetDevice());
    state.devices.emplace(resolvedDevice, DeviceEntry{1, !alreadyInitialized});
    restoreDeviceSelection(previousDevice);
    if (errorCode) {
        *errorCode = BASS_OK;
    }
    return BassDevice(resolvedDevice);
}

bool BassDevice::select() const noexcept
{
    return isAcquired() && BASS_SetDevice(static_cast<DWORD>(deviceIndex_)) != FALSE;
}

void BassDevice::release() noexcept
{
    const int deviceIndex = std::exchange(deviceIndex_, -1);
    if (deviceIndex < 0) {
        return;
    }
    auto& state = deviceRegistry();
    const std::lock_guard lock(state.mutex);
    const auto entry = state.devices.find(deviceIndex);
    if (entry == state.devices.end() || --entry->second.references != 0) {
        return;
    }
    if (entry->second.owned) {
        const DWORD previousDevice = BASS_GetDevice();
        if (BASS_SetDevice(static_cast<DWORD>(deviceIndex))) {
            BASS_Free();
        }
        if (previousDevice != static_cast<DWORD>(deviceIndex)) {
            restoreDeviceSelection(previousDevice);
        }
    }
    state.devices.erase(entry);
}

BassDeviceSelection::BassDeviceSelection(const BassDevice& device) noexcept
    : previousDevice_(BASS_GetDevice()), selected_(device.select())
{
}

BassDeviceSelection::~BassDeviceSelection()
{
    restoreDeviceSelection(previousDevice_);
}

} // namespace miacode::audio
