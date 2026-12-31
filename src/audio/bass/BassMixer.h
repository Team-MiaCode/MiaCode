#pragma once

#include "audio/bass/BassDevice.h"
#include "audio/devices/OutputDevice.h"
#include "audio/diagnostics/OutputMonitor.h"

#include <QString>
#include <QVector>

#include <optional>

namespace miacode::audio {

QVector<OutputDeviceInfo> enumerateBassOutputDevices();

class BassMixer final {
public:
    class Lock final {
    public:
        explicit Lock(const BassMixer& mixer);
        ~Lock();

        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        quint32 stream_;
    };

    ~BassMixer();

    // --- Lifecycle ---

    bool open(const QString& preferredDeviceId = {}, bool startImmediately = true);
    bool openDecode();
    void close();

    // --- Transport & state ---

    bool isOpen() const { return stream_ != 0; }
    bool isRunning() const;
    bool ensureRunning();

    quint32 handle() const { return stream_; }
    int deviceIndex() const { return device_.index(); }
    QString deviceId() const { return deviceId_; }
    int errorCode() const { return errorCode_; }
    std::optional<quint64> playbackPosition() const;
    quint64 decodePosition() const;
    double bytesPerSecond() const { return bytesPerSecond_; }

    void drainDiagnostics(quint64 transactionId) { monitor_.drain(transactionId); }

private:
    bool createStream(bool decodeOnly);

    BassDevice device_;
    OutputMonitor monitor_;
    quint32 stream_ = 0;
    double bytesPerSecond_ = 0.0;
    QString deviceId_;
    int errorCode_ = 0;
    bool decodeOnly_ = false;
};

} // namespace miacode::audio
