#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>

namespace miacode::audio {

struct OutputDeviceInfo {
    // Empty id selects "System Default". Concrete endpoints use a stable platform
    // identifier (WASAPI GUID on Windows, Core Audio UID on macOS, driver/name on Linux).
    QString id;
    QString name;
    QString driver;
    bool isDefault = false;
    bool isEnabled = true;
};

QVector<OutputDeviceInfo> availableOutputDevices();

} // namespace miacode::audio

Q_DECLARE_METATYPE(miacode::audio::OutputDeviceInfo)
