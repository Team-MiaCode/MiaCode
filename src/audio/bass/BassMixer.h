#pragma once

#include "audio/bass/BassDevice.h"
#include "audio/diagnostics/OutputMonitor.h"
#include "audio/devices/OutputDevice.h"

#include <QString>
#include <QVector>

namespace miacode::audio {

QVector<miacode::audio::OutputDeviceInfo> enumerateBassOutputDevices();

class BassMixer final
{
public:
    ~BassMixer();
    bool open(const QString& preferredDeviceId = {});
    bool openDecode();
    bool isRunning() const;
    bool ensureRunning();
    void close();

    bool isOpen() const
    {
        return streamHandle_ != 0;
    }

    quint32 handle() const
    {
        return streamHandle_;
    }

    int deviceIndex() const
    {
        return device_.index();
    }

    QString deviceId() const
    {
        return outputDeviceId_;
    }

    int errorCode() const
    {
        return errorCode_;
    }

    quint64 decodePosition() const;

    double bytesPerSecond() const
    {
        return bytesPerSecond_;
    }

    void drainDiagnostics(quint64 transactionId)
    {
        monitor_.drain(transactionId);
    }

    class Lock final
    {
    public:
        explicit Lock(const BassMixer& mixer);
        ~Lock();
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        quint32 streamHandle_;
    };

private:
    bool createStream(bool decodeOnly);
    BassDevice device_;
    OutputMonitor monitor_;
    quint32 streamHandle_ = 0;
    double bytesPerSecond_ = 0.0;
    QString outputDeviceId_;
    int errorCode_ = 0;
    bool decodeOnly_ = false;
};

} // namespace miacode::audio
