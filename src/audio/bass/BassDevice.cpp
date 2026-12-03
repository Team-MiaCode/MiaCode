#include "audio/bass/BassDevice.h"

#include "audio/bass/BassRuntime.h"

#include <map>
#include <mutex>
#include <utility>

#include "bass.h"

namespace miacode::audio {
namespace {

constexpr DWORD kNoDevice = static_cast<DWORD>(-1);

struct DeviceLeaseEntry {
    int referenceCount = 0;
    bool ownedByRegistry = false;
};

struct DeviceRegistry {
    std::mutex mutex;
    std::map<int, DeviceLeaseEntry> entries;
};

DeviceRegistry& deviceRegistry() {
    static DeviceRegistry registry;
    return registry;
}

void restoreDeviceSelection(DWORD previousDevice) {
    if (previousDevice != kNoDevice && BASS_GetDevice() != previousDevice) {
        BASS_SetDevice(previousDevice);
    }
}

int findDefaultOutputDeviceIndex() {
    BASS_DEVICEINFO info{};
    for (DWORD index = 1; BASS_GetDeviceInfo(index, &info); ++index) {
        constexpr DWORD kRequiredFlags = BASS_DEVICE_ENABLED | BASS_DEVICE_DEFAULT;
        if ((info.flags & kRequiredFlags) == kRequiredFlags && info.driver != nullptr) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

} // namespace

// --- BassDevice ---

BassDevice::~BassDevice() {
    release();
}

BassDevice::BassDevice(BassDevice&& other) noexcept
    : deviceIndex_(std::exchange(other.deviceIndex_, -1)) {}

BassDevice& BassDevice::operator=(BassDevice&& other) noexcept {
    if (this != &other) {
        release();
        deviceIndex_ = std::exchange(other.deviceIndex_, -1);
    }
    return *this;
}

BassDevice BassDevice::acquire(int deviceIndex, int sampleRateHz, quint32 flags, int* errorCode) {
    int initError = BASS_OK;
    if (!BassRuntime::initialize(&initError)) {
        if (errorCode != nullptr) {
            *errorCode = initError;
        }
        return {};
    }

    auto& registry = deviceRegistry();
    const std::lock_guard lock(registry.mutex);

    const DWORD previousDevice = BASS_GetDevice();
    if (deviceIndex < 0) {
        deviceIndex = findDefaultOutputDeviceIndex();
    }

    if (const auto existing = registry.entries.find(deviceIndex); existing != registry.entries.end()) {
        ++existing->second.referenceCount;
        if (errorCode != nullptr) {
            *errorCode = BASS_OK;
        }
        return BassDevice(deviceIndex);
    }

    const bool alreadyInitialized =
        deviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(deviceIndex)) != FALSE;
    if (!alreadyInitialized && !BASS_Init(deviceIndex, sampleRateHz, flags, nullptr, nullptr)) {
        initError = static_cast<int>(BASS_ErrorGetCode());
        restoreDeviceSelection(previousDevice);
        if (errorCode != nullptr) {
            *errorCode = initError;
        }
        return {};
    }

    const int resolvedDevice = static_cast<int>(BASS_GetDevice());
    registry.entries.emplace(resolvedDevice, DeviceLeaseEntry{1, !alreadyInitialized});
    restoreDeviceSelection(previousDevice);

    if (errorCode != nullptr) {
        *errorCode = BASS_OK;
    }
    return BassDevice(resolvedDevice);
}

bool BassDevice::select() const noexcept {
    return isAcquired() && BASS_SetDevice(static_cast<DWORD>(deviceIndex_)) != FALSE;
}

void BassDevice::release() noexcept {
    const int deviceIndex = std::exchange(deviceIndex_, -1);
    if (deviceIndex < 0) {
        return;
    }

    auto& registry = deviceRegistry();
    const std::lock_guard lock(registry.mutex);

    const auto entry = registry.entries.find(deviceIndex);
    if (entry == registry.entries.end() || --entry->second.referenceCount != 0) {
        return;
    }

    if (entry->second.ownedByRegistry) {
        const DWORD previousDevice = BASS_GetDevice();
        if (BASS_SetDevice(static_cast<DWORD>(deviceIndex))) {
            BASS_Free();
        }
        if (previousDevice != static_cast<DWORD>(deviceIndex)) {
            restoreDeviceSelection(previousDevice);
        }
    }

    registry.entries.erase(entry);
}

// --- BassDeviceSelection ---

BassDeviceSelection::BassDeviceSelection(const BassDevice& device) noexcept
    : BassDeviceSelection(device.index()) {}

BassDeviceSelection::BassDeviceSelection(int deviceIndex) noexcept
    : previousDevice_(BASS_GetDevice()),
      selected_(deviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(deviceIndex)) != FALSE) {}

BassDeviceSelection::~BassDeviceSelection() {
    restoreDeviceSelection(previousDevice_);
}

} // namespace miacode::audio
