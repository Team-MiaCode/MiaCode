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
    HRESULT comResult = E_FAIL;
    HRESULT endpointResult = E_FAIL;
};

DefaultOutputEndpoint resolveDefaultBassEndpoint()
{
    DefaultOutputEndpoint result;
    result.comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ownsCom = SUCCEEDED(result.comResult);
    if (FAILED(result.comResult) && result.comResult != RPC_E_CHANGED_MODE) {
        return result;
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    result.endpointResult = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (SUCCEEDED(result.endpointResult) && enumerator != nullptr) {
        IMMDevice* endpoint = nullptr;
        result.endpointResult = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint);
        if (SUCCEEDED(result.endpointResult) && endpoint != nullptr) {
            LPWSTR endpointId = nullptr;
            result.endpointResult = endpoint->GetId(&endpointId);
            if (SUCCEEDED(result.endpointResult) && endpointId != nullptr) {
                result.endpointId = QString::fromWCharArray(endpointId);
                CoTaskMemFree(endpointId);
                BASS_DEVICEINFO info{};
                for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &info); ++deviceIndex) {
                    const QString driver =
                        info.driver != nullptr ? QString::fromLatin1(info.driver) : QString();
                    if ((info.flags & BASS_DEVICE_ENABLED) != 0 && driver == result.endpointId) {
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
    BASS_DEVICEINFO info{};
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &info); ++deviceIndex) {
        if (!(info.flags & BASS_DEVICE_ENABLED) || info.driver == nullptr) {
            continue;
        }
        miacode::audio::OutputDeviceInfo device;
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

BassMixer::~BassMixer()
{
    close();
}

bool BassMixer::open(const QString& preferredDeviceId)
{
    close();
    int chosen = -1;
    int fallback = -1;
    BASS_DEVICEINFO info{};
    BassRuntime::initialize();
#ifdef Q_OS_WIN
    const DefaultOutputEndpoint endpoint = resolveDefaultBassEndpoint();
    fallback = endpoint.bassDeviceIndex;
#endif
    for (DWORD deviceIndex = 1; BASS_GetDeviceInfo(deviceIndex, &info); ++deviceIndex) {
        if (!(info.flags & BASS_DEVICE_ENABLED) || info.driver == nullptr) {
            continue;
        }
        const QString driver = QString::fromUtf8(info.driver);
        if (!preferredDeviceId.isEmpty()
            && (driver == preferredDeviceId || QString::fromUtf8(info.name) == preferredDeviceId)) {
            chosen = static_cast<int>(deviceIndex);
        }
#ifndef Q_OS_WIN
        if (info.flags & BASS_DEVICE_DEFAULT) {
            fallback = static_cast<int>(deviceIndex);
        }
#endif
#ifdef Q_OS_LINUX
        if (driver == QLatin1String("pipewire")) {
            fallback = static_cast<int>(deviceIndex);
        }
#endif
    }
    if (chosen < 0) {
        chosen = fallback;
    }
    device_ = BassDevice::acquire(chosen, miacode::audio::kMixSampleRate, 0, &errorCode_);
#ifdef Q_OS_LINUX
    if (!device_.isAcquired() && chosen >= 0) {
        device_ = BassDevice::acquire(-1, miacode::audio::kMixSampleRate, 0, &errorCode_);
    }
#endif
    if (!device_.isAcquired()) {
        return false;
    }
    if (BASS_GetDeviceInfo(static_cast<DWORD>(device_.index()), &info)) {
        deviceId_ = info.driver ? QString::fromUtf8(info.driver) : QString::fromUtf8(info.name);
    }
    return createStream(false);
}

bool BassMixer::openDecode()
{
    close();
    device_ = BassDevice::acquire(0, miacode::audio::kMixSampleRate, BASS_DEVICE_NOSPEAKER, &errorCode_);
    return device_.isAcquired() && createStream(true);
}

bool BassMixer::createStream(bool decode)
{
    decode_ = decode;
    const BassDeviceSelection selection(device_);
    if (!selection.isSelected()) {
        return false;
    }
    BassRuntime::loadCodecs();
    stream_ = BASS_Mixer_StreamCreate(miacode::audio::kMixSampleRate, miacode::audio::kMixChannels,
        BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_POSEX | (decode ? BASS_STREAM_DECODE : 0));
    if (stream_) {
        bytesPerSecond_ = static_cast<double>(BASS_ChannelSeconds2Bytes(stream_, 1.0));
        BASS_ChannelSetAttribute(stream_, BASS_ATTRIB_MIXER_THREADS, 4);
        if (decode
            || (BASS_ChannelSetAttribute(stream_, BASS_ATTRIB_BUFFER, 0.0f)
                && BASS_ChannelPlay(stream_, FALSE))) {
            if (!decode) {
                monitor_.attach(stream_);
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
    return isOpen() && (decode_ || BASS_ChannelIsActive(stream_) == BASS_ACTIVE_PLAYING);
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

void BassMixer::close()
{
    monitor_.detach();
    if (stream_) {
        BASS_StreamFree(stream_);
        stream_ = 0;
    }
    device_.release();
    deviceId_.clear();
    bytesPerSecond_ = 0.0;
    decode_ = false;
}

quint64 BassMixer::decodePosition() const
{
    if (!stream_) {
        return 0;
    }
    const QWORD position = BASS_ChannelGetPosition(stream_, BASS_POS_BYTE | BASS_POS_DECODE);
    return position != static_cast<QWORD>(-1) ? position : 0;
}

BassMixer::Lock::Lock(const BassMixer& mixer) : stream_(mixer.handle())
{
    if (stream_ && !BASS_ChannelLock(stream_, TRUE)) {
        throw std::runtime_error("BASS mixer lock failed");
    }
}

BassMixer::Lock::~Lock()
{
    if (stream_) {
        BASS_ChannelLock(stream_, FALSE);
    }
}

} // namespace miacode::audio

namespace miacode::audio {
QVector<OutputDeviceInfo> availableOutputDevices()
{
    return miacode::audio::enumerateBassOutputDevices();
}
} // namespace miacode::audio
