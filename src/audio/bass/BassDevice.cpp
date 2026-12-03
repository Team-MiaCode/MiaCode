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
    int leaseCount = 0;
    bool ownsInitialization = false;
};

struct DeviceRegistry
{
    std::mutex mutex;
    std::map<int, DeviceEntry> deviceLeases;
};

DeviceRegistry& deviceRegistry()
{
    static DeviceRegistry registryInstance;
    return registryInstance;
}

void restoreDeviceSelection(DWORD previousDeviceIndex)
{
    if (previousDeviceIndex != kNoDevice && BASS_GetDevice() != previousDeviceIndex) {
        BASS_SetDevice(previousDeviceIndex);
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
    auto& registryState = deviceRegistry();
    const std::lock_guard lock(registryState.mutex);
    const DWORD previousDeviceIndex = BASS_GetDevice();
    if (deviceIndex < 0) {
        deviceIndex = defaultOutputDeviceIndex();
    }
    auto leaseEntry = registryState.deviceLeases.find(deviceIndex);
    if (leaseEntry != registryState.deviceLeases.end()) {
        ++leaseEntry->second.leaseCount;
        if (errorCode) {
            *errorCode = BASS_OK;
        }
        return BassDevice(deviceIndex);
    }
    const bool alreadyInitialized =
        deviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(deviceIndex)) != FALSE;
    if (!alreadyInitialized && !BASS_Init(deviceIndex, sampleRateHz, flags, nullptr, nullptr)) {
        initializationError = static_cast<int>(BASS_ErrorGetCode());
        restoreDeviceSelection(previousDeviceIndex);
        if (errorCode) {
            *errorCode = initializationError;
        }
        return {};
    }
    const int resolvedDeviceIndex = static_cast<int>(BASS_GetDevice());
    registryState.deviceLeases.emplace(resolvedDeviceIndex, DeviceEntry{1, !alreadyInitialized});
    restoreDeviceSelection(previousDeviceIndex);
    if (errorCode) {
        *errorCode = BASS_OK;
    }
    return BassDevice(resolvedDeviceIndex);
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
    auto& registryState = deviceRegistry();
    const std::lock_guard lock(registryState.mutex);
    const auto leaseEntry = registryState.deviceLeases.find(deviceIndex);
    if (leaseEntry == registryState.deviceLeases.end() || --leaseEntry->second.leaseCount != 0) {
        return;
    }
    if (leaseEntry->second.ownsInitialization) {
        const DWORD previousDeviceIndex = BASS_GetDevice();
        if (BASS_SetDevice(static_cast<DWORD>(deviceIndex))) {
            BASS_Free();
        }
        if (previousDeviceIndex != static_cast<DWORD>(deviceIndex)) {
            restoreDeviceSelection(previousDeviceIndex);
        }
    }
    registryState.deviceLeases.erase(leaseEntry);
}

BassDeviceSelection::BassDeviceSelection(const BassDevice& device) noexcept
    : previousDeviceIndex_(BASS_GetDevice()), deviceSelected_(device.select())
{
}

BassDeviceSelection::~BassDeviceSelection()
{
    restoreDeviceSelection(previousDeviceIndex_);
}

} // namespace miacode::audio
