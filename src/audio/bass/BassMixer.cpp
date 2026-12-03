#include "audio/bass/BassMixer.h"

#include "audio/bass/BassRuntime.h"
#include "audio/MixFormat.h"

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
#ifdef Q_OS_WIN
namespace {

struct DefaultOutputEndpoint
{
    int bassDeviceIndex = -1;
    QString endpointId;
    HRESULT comInitializationResult = E_FAIL;
    HRESULT endpointResolutionResult = E_FAIL;
};

DefaultOutputEndpoint resolveDefaultBassEndpoint()
{
    DefaultOutputEndpoint result;
    result.comInitializationResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ownsCom = SUCCEEDED(result.comInitializationResult);
    if (FAILED(result.comInitializationResult) && result.comInitializationResult != RPC_E_CHANGED_MODE) {
        return result;
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    result.endpointResolutionResult = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (SUCCEEDED(result.endpointResolutionResult) && enumerator != nullptr) {
        IMMDevice* endpoint = nullptr;
        result.endpointResolutionResult = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint);
        if (SUCCEEDED(result.endpointResolutionResult) && endpoint != nullptr) {
            LPWSTR endpointId = nullptr;
            result.endpointResolutionResult = endpoint->GetId(&endpointId);
            if (SUCCEEDED(result.endpointResolutionResult) && endpointId != nullptr) {
                result.endpointId = QString::fromWCharArray(endpointId);
                CoTaskMemFree(endpointId);
                BASS_DEVICEINFO deviceInfo{};
                for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &deviceInfo); ++deviceIndex) {
                    const QString driverId =
                        deviceInfo.driver != nullptr ? QString::fromLatin1(deviceInfo.driver) : QString();
                    if ((deviceInfo.flags & BASS_DEVICE_ENABLED) != 0 && driverId == result.endpointId) {
                        result.bassDeviceIndex = static_cast<int>(deviceIndex);
                        break;
                    }
                }
            }
            endpoint->Release();
        }
        enumerator->Release();
    }
    if (ownsCom) {
        CoUninitialize();
    }
    return result;
}

} // namespace
#endif

QVector<miacode::audio::OutputDeviceInfo> enumerateBassOutputDevices()
{
    BassRuntime::initialize();
    QVector<miacode::audio::OutputDeviceInfo> devices;
    BASS_DEVICEINFO deviceInfo{};
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &deviceInfo); ++deviceIndex) {
        if (!(deviceInfo.flags & BASS_DEVICE_ENABLED) || deviceInfo.driver == nullptr) {
            continue;
        }
        miacode::audio::OutputDeviceInfo outputDevice;
        outputDevice.driver = QString::fromUtf8(deviceInfo.driver);
#ifdef Q_OS_MACOS
        outputDevice.name = QString::fromUtf8(deviceInfo.name);
#else
        outputDevice.name = QString::fromLocal8Bit(deviceInfo.name);
#endif
        outputDevice.id = outputDevice.driver.isEmpty() ? outputDevice.name : outputDevice.driver;
        outputDevice.isDefault = (deviceInfo.flags & BASS_DEVICE_DEFAULT) != 0;
        outputDevice.isEnabled = true;
        devices.push_back(std::move(outputDevice));
    }
    return devices;
}

BassMixer::~BassMixer()
{
    close();
}

bool BassMixer::open(const QString& preferredDeviceId)
{
    close();
    int selectedDeviceIndex = -1;
    int defaultDeviceIndex = -1;
    BASS_DEVICEINFO deviceInfo{};
    BassRuntime::initialize();
#ifdef Q_OS_WIN
    const DefaultOutputEndpoint endpoint = resolveDefaultBassEndpoint();
    defaultDeviceIndex = endpoint.bassDeviceIndex;
#endif
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &deviceInfo); ++deviceIndex) {
        if (!(deviceInfo.flags & BASS_DEVICE_ENABLED) || deviceInfo.driver == nullptr) {
            continue;
        }
        const QString driverId = QString::fromUtf8(deviceInfo.driver);
        if (!preferredDeviceId.isEmpty()
            && (driverId == preferredDeviceId || QString::fromUtf8(deviceInfo.name) == preferredDeviceId)) {
            selectedDeviceIndex = static_cast<int>(deviceIndex);
        }
#ifndef Q_OS_WIN
        if (deviceInfo.flags & BASS_DEVICE_DEFAULT) {
            defaultDeviceIndex = static_cast<int>(deviceIndex);
        }
#endif
#ifdef Q_OS_LINUX
        if (driverId == QLatin1String("pipewire")) {
            defaultDeviceIndex = static_cast<int>(deviceIndex);
        }
#endif
    }
    if (selectedDeviceIndex < 0) {
        selectedDeviceIndex = defaultDeviceIndex;
    }
    device_ = BassDevice::acquire(selectedDeviceIndex, miacode::audio::kMixSampleRate, 0, &errorCode_);
#ifdef Q_OS_LINUX
    if (!device_.isAcquired() && selectedDeviceIndex >= 0) {
        device_ = BassDevice::acquire(-1, miacode::audio::kMixSampleRate, 0, &errorCode_);
    }
#endif
    if (!device_.isAcquired()) {
        return false;
    }
    if (BASS_GetDeviceInfo(static_cast<DWORD>(device_.index()), &deviceInfo)) {
        outputDeviceId_ =
            deviceInfo.driver ? QString::fromUtf8(deviceInfo.driver) : QString::fromUtf8(deviceInfo.name);
    }
    return createStream(false);
}

bool BassMixer::openDecode()
{
    close();
    device_ = BassDevice::acquire(0, miacode::audio::kMixSampleRate, BASS_DEVICE_NOSPEAKER, &errorCode_);
    return device_.isAcquired() && createStream(true);
}

bool BassMixer::createStream(bool decodeOnly)
{
    decodeOnly_ = decodeOnly;
    const BassDeviceSelection selection(device_);
    if (!selection.isSelected()) {
        return false;
    }
    BassRuntime::loadCodecs();
    streamHandle_ = BASS_Mixer_StreamCreate(miacode::audio::kMixSampleRate, miacode::audio::kMixChannels,
        BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_POSEX | (decodeOnly ? BASS_STREAM_DECODE : 0));
    if (streamHandle_) {
        bytesPerSecond_ = static_cast<double>(BASS_ChannelSeconds2Bytes(streamHandle_, 1.0));
        BASS_ChannelSetAttribute(streamHandle_, BASS_ATTRIB_MIXER_THREADS, 4);
        if (decodeOnly
            || (BASS_ChannelSetAttribute(streamHandle_, BASS_ATTRIB_BUFFER, 0.0f)
                && BASS_ChannelPlay(streamHandle_, FALSE))) {
            if (!decodeOnly) {
                monitor_.attach(streamHandle_);
            }
            return true;
        }
    }
    errorCode_ = static_cast<int>(BASS_ErrorGetCode());
    close();
    return false;
}

bool BassMixer::isRunning() const
{
    return isOpen() && (decodeOnly_ || BASS_ChannelIsActive(streamHandle_) == BASS_ACTIVE_PLAYING);
}

bool BassMixer::ensureRunning()
{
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
    if (BASS_ChannelIsActive(streamHandle_) == BASS_ACTIVE_PAUSED_DEVICE && !BASS_Start()) {
        errorCode_ = static_cast<int>(BASS_ErrorGetCode());
        return false;
    }
    if (BASS_ChannelPlay(streamHandle_, FALSE) && isRunning()) {
        return true;
    }
    errorCode_ = static_cast<int>(BASS_ErrorGetCode());
    return false;
}

void BassMixer::close()
{
    monitor_.detach();
    if (streamHandle_) {
        BASS_StreamFree(streamHandle_);
        streamHandle_ = 0;
    }
    device_.release();
    outputDeviceId_.clear();
    bytesPerSecond_ = 0.0;
    decodeOnly_ = false;
}

quint64 BassMixer::decodePosition() const
{
    if (!streamHandle_) {
        return 0;
    }
    const QWORD decodedBytePosition = BASS_ChannelGetPosition(streamHandle_, BASS_POS_BYTE | BASS_POS_DECODE);
    return decodedBytePosition != static_cast<QWORD>(-1) ? decodedBytePosition : 0;
}

BassMixer::Lock::Lock(const BassMixer& mixer) : streamHandle_(mixer.handle())
{
    if (streamHandle_ && !BASS_ChannelLock(streamHandle_, TRUE)) {
        throw std::runtime_error("BASS mixer lock failed");
    }
}

BassMixer::Lock::~Lock()
{
    if (streamHandle_) {
        BASS_ChannelLock(streamHandle_, FALSE);
    }
}

} // namespace miacode::audio

namespace miacode::audio {
QVector<OutputDeviceInfo> availableOutputDevices()
{
    return miacode::audio::enumerateBassOutputDevices();
}
} // namespace miacode::audio
