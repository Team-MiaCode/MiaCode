#include "audio/bass/BassMixer.h"

#include "audio/MixFormat.h"
#include "audio/bass/BassRuntime.h"

#include <QtGlobal>

#include <stdexcept>

#ifdef Q_OS_WIN
#include <windows.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#endif

#include "bass.h"
#include "bassmix.h"

namespace miacode::audio {
namespace {

#ifdef Q_OS_WIN
struct ComInitializer {
    HRESULT result = E_FAIL;
    bool ownsCom = false;

    ComInitializer() {
        result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ownsCom = SUCCEEDED(result);
    }

    ~ComInitializer() {
        if (ownsCom) {
            CoUninitialize();
        }
    }

    bool ready() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

template <typename T>
struct ComPtr {
    T* ptr = nullptr;

    ~ComPtr() {
        if (ptr != nullptr) {
            ptr->Release();
        }
    }

    T* operator->() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
};

int resolveWindowsDefaultBassDeviceIndex() {
    ComInitializer com;
    if (!com.ready()) {
        return -1;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator.ptr)))
        || !enumerator) {
        return -1;
    }

    ComPtr<IMMDevice> endpoint;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint.ptr)) || !endpoint) {
        return -1;
    }

    LPWSTR rawEndpointId = nullptr;
    if (FAILED(endpoint->GetId(&rawEndpointId)) || rawEndpointId == nullptr) {
        return -1;
    }
    const QString endpointId = QString::fromWCharArray(rawEndpointId);
    CoTaskMemFree(rawEndpointId);

    BASS_DEVICEINFO info{};
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &info); ++deviceIndex) {
        const QString driver = info.driver != nullptr ? QString::fromLatin1(info.driver) : QString();
        if ((info.flags & BASS_DEVICE_ENABLED) != 0 && driver == endpointId) {
            return static_cast<int>(deviceIndex);
        }
    }
    return -1;
}
#endif

int selectOutputDeviceIndex(const QString& preferredDeviceId) {
    int chosenIndex = -1;
    int fallbackIndex = -1;

#ifdef Q_OS_WIN
    fallbackIndex = resolveWindowsDefaultBassDeviceIndex();
#endif

    BASS_DEVICEINFO info{};
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &info); ++deviceIndex) {
        if (!(info.flags & BASS_DEVICE_ENABLED) || info.driver == nullptr) {
            continue;
        }

        const QString driver = QString::fromUtf8(info.driver);
        if (!preferredDeviceId.isEmpty()
            && (driver == preferredDeviceId || QString::fromUtf8(info.name) == preferredDeviceId)) {
            chosenIndex = static_cast<int>(deviceIndex);
        }

#ifndef Q_OS_WIN
        if (info.flags & BASS_DEVICE_DEFAULT) {
            fallbackIndex = static_cast<int>(deviceIndex);
        }
#endif
#ifdef Q_OS_LINUX
        if (driver == QLatin1String("pipewire")) {
            fallbackIndex = static_cast<int>(deviceIndex);
        }
#endif
    }

    return chosenIndex >= 0 ? chosenIndex : fallbackIndex;
}

QString readDeviceIdentifier(int deviceIndex) {
    BASS_DEVICEINFO info{};
    if (deviceIndex < 0 || !BASS_GetDeviceInfo(static_cast<DWORD>(deviceIndex), &info)) {
        return {};
    }
    return info.driver != nullptr ? QString::fromUtf8(info.driver) : QString::fromUtf8(info.name);
}

} // namespace

// --- Device enumeration ---

QVector<OutputDeviceInfo> enumerateBassOutputDevices() {
    BassRuntime::initialize();

    QVector<OutputDeviceInfo> devices;
    BASS_DEVICEINFO info{};
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &info); ++deviceIndex) {
        if (!(info.flags & BASS_DEVICE_ENABLED) || info.driver == nullptr) {
            continue;
        }

        OutputDeviceInfo device;
        device.driver = QString::fromUtf8(info.driver);
#ifdef Q_OS_MACOS
        device.name = QString::fromUtf8(info.name);
#else
        device.name = QString::fromLocal8Bit(info.name);
#endif
        device.id = device.driver.isEmpty() ? device.name : device.driver;
        device.isDefault = (info.flags & BASS_DEVICE_DEFAULT) != 0;
        device.isEnabled = true;
        devices.push_back(std::move(device));
    }
    return devices;
}

QVector<OutputDeviceInfo> availableOutputDevices() {
    return enumerateBassOutputDevices();
}

// --- BassMixer ---

BassMixer::~BassMixer() {
    close();
}

bool BassMixer::open(const QString& preferredDeviceId, bool startImmediately) {
    close();
    BassRuntime::initialize();

    const int chosenDevice = selectOutputDeviceIndex(preferredDeviceId);
    device_ = BassDevice::acquire(chosenDevice, kMixSampleRate, 0, &errorCode_);
#ifdef Q_OS_LINUX
    if (!device_.isAcquired() && chosenDevice >= 0) {
        device_ = BassDevice::acquire(-1, kMixSampleRate, 0, &errorCode_);
    }
#endif
    if (!device_.isAcquired()) {
        return false;
    }

    deviceId_ = readDeviceIdentifier(device_.index());
    if (!createStream(false) || (startImmediately && !ensureRunning())) {
        close();
        return false;
    }
    return true;
}

bool BassMixer::openDecode() {
    close();
    device_ = BassDevice::acquire(0, kMixSampleRate, BASS_DEVICE_NOSPEAKER, &errorCode_);
    return device_.isAcquired() && createStream(true);
}

void BassMixer::close() {
    monitor_.detach();
    if (stream_ != 0) {
        BASS_StreamFree(stream_);
        stream_ = 0;
    }
    device_.release();
    deviceId_.clear();
    bytesPerSecond_ = 0.0;
    decodeOnly_ = false;
}

bool BassMixer::createStream(bool decodeOnly) {
    decodeOnly_ = decodeOnly;

    const BassDeviceSelection selection(device_);
    if (!selection.isSelected()) {
        return false;
    }

    BassRuntime::loadCodecs();

    BASS_INFO info{};
    const DWORD sampleRate = !decodeOnly && BASS_GetInfo(&info) && info.freq ? info.freq : kMixSampleRate;
    const DWORD flags = BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_POSEX
        | (decodeOnly ? BASS_STREAM_DECODE : 0);
    stream_ = BASS_Mixer_StreamCreate(sampleRate, kMixChannels, flags);
    if (stream_ == 0) {
        errorCode_ = static_cast<int>(BASS_ErrorGetCode());
        close();
        return false;
    }

    bytesPerSecond_ = static_cast<double>(BASS_ChannelSeconds2Bytes(stream_, 1.0));
    BASS_ChannelSetAttribute(stream_, BASS_ATTRIB_MIXER_THREADS, 4);

    if (!decodeOnly) {
        if (!BASS_ChannelSetAttribute(stream_, BASS_ATTRIB_BUFFER, 0.0f)) {
            errorCode_ = static_cast<int>(BASS_ErrorGetCode());
            close();
            return false;
        }
        monitor_.attach(stream_);
    }

    return true;
}

bool BassMixer::isRunning() const {
    return isOpen() && (decodeOnly_ || BASS_ChannelIsActive(stream_) == BASS_ACTIVE_PLAYING);
}

bool BassMixer::ensureRunning() {
    if (isRunning()) {
        return true;
    }
    if (!isOpen()) {
        return false;
    }

    const BassDeviceSelection selection(device_);
    if (!selection.isSelected()) {
        return false;
    }

    if (BASS_ChannelIsActive(stream_) == BASS_ACTIVE_PAUSED_DEVICE && !BASS_Start()) {
        errorCode_ = static_cast<int>(BASS_ErrorGetCode());
        return false;
    }
    if (BASS_ChannelPlay(stream_, FALSE) && isRunning()) {
        return true;
    }

    errorCode_ = static_cast<int>(BASS_ErrorGetCode());
    return false;
}

std::optional<quint64> BassMixer::playbackPosition() const {
    const QWORD position = BASS_ChannelGetPosition(stream_, BASS_POS_BYTE);
    if (position == static_cast<QWORD>(-1)) {
        return std::nullopt;
    }
    return position;
}

quint64 BassMixer::decodePosition() const {
    if (stream_ == 0) {
        return 0;
    }
    const QWORD position = BASS_ChannelGetPosition(stream_, BASS_POS_BYTE | BASS_POS_DECODE);
    return position != static_cast<QWORD>(-1) ? position : 0;
}

// --- BassMixer::Lock ---

BassMixer::Lock::Lock(const BassMixer& mixer) : stream_(mixer.handle()) {
    if (stream_ != 0 && !BASS_ChannelLock(stream_, TRUE)) {
        throw std::runtime_error("BASS mixer lock failed");
    }
}

BassMixer::Lock::~Lock() {
    if (stream_ != 0) {
        BASS_ChannelLock(stream_, FALSE);
    }
}

} // namespace miacode::audio
