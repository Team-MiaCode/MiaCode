#pragma once

#include "audio/bass/BassDevice.h"
#include "audio/PreviewAudioOutputDevice.h"

#include <QString>
#include <QVector>

namespace miacode::audio {

QVector<preview_audio::PreviewAudioOutputDeviceInfo> bassOutputDevices();

class BassMixer final
{
public:
    ~BassMixer();
    bool open(const QString& preferredDeviceId = {});
    bool openDecode();
    void close();
    bool valid() const { return handle_ != 0; }
    quint32 handle() const { return handle_; }
    int deviceIndex() const { return device_.index(); }
    QString deviceId() const { return deviceId_; }
    int errorCode() const { return errorCode_; }
    quint64 decodePosition() const;
    double bytesPerSecond() const { return bytesPerSecond_; }

    class Lock final {
    public:
        explicit Lock(const BassMixer& mixer);
        ~Lock();
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
    private:
        quint32 handle_;
    };

private:
    bool create(bool decode);
    BassDevice device_;
    quint32 handle_ = 0;
    double bytesPerSecond_ = 0.0;
    QString deviceId_;
    int errorCode_ = 0;
};

}  // namespace miacode::audio
