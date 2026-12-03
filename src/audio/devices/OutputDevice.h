#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>

namespace miacode::audio {

struct OutputDeviceInfo {
    // Empty id represents "System Default". For concrete endpoints this carries
    // a stable platform identifier (WASAPI endpoint GUID on Windows, Core Audio
    // UID on macOS, or ALSA/PipeWire driver/name on Linux).
    QString id;
    QString name;
    QString driver;
    bool isDefault = false;
    bool isEnabled = true;
};

QVector<OutputDeviceInfo> availableOutputDevices();

}  // namespace miacode::audio

Q_DECLARE_METATYPE(miacode::audio::OutputDeviceInfo)
