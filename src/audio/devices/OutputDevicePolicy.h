#pragma once

#include <utility>

#include <QString>
#include <QStringList>

// Pure output-change policy. Device notifications pause playback so the next
// explicit play can rebuild its output route and shared audio anchor.
namespace miacode::audio::device_change {

struct OutputSnapshot
{
    QStringList outputIds;   // normalised (sorted) output device ids
    QString defaultOutputId; // empty when the system reports no default output
};

enum class Change {
    None,
    OutputListChanged,    // a device appeared or disappeared — 插拔设备
    DefaultOutputChanged, // the same devices, different system output — 调整设备
    Both,                 // typically unplugging the device that was the default
};

// Sorts the id list so a bare re-enumeration in a different order does not read as a
// hotplug. Qt makes no ordering promise for QMediaDevices::audioOutputs(), and an
// order-sensitive comparison would pause the preview for nothing.
inline OutputSnapshot makeOutputSnapshot(QStringList outputIds, QString defaultOutputId)
{
    outputIds.sort();
    return OutputSnapshot{std::move(outputIds), std::move(defaultOutputId)};
}

inline Change compareSnapshots(const OutputSnapshot& before, const OutputSnapshot& after)
{
    const bool outputListChanged = before.outputIds != after.outputIds;
    const bool defaultOutputChanged = before.defaultOutputId != after.defaultOutputId;
    if (outputListChanged && defaultOutputChanged) {
        return Change::Both;
    }
    if (outputListChanged) {
        return Change::OutputListChanged;
    }
    if (defaultOutputChanged) {
        return Change::DefaultOutputChanged;
    }
    return Change::None;
}

// Once the first notification pauses playback, duplicate notifications are harmless.
inline bool shouldPausePreview(Change change, bool previewPlaying)
{
    return previewPlaying && change != Change::None;
}

// BASS device numbers can move on topology changes even when the active
// endpoint survives. Rebuild on every topology change; a default-only change
// matters when following the default or temporarily using a fallback endpoint.
inline bool shouldInvalidateOutputRoute(const OutputSnapshot& before, const OutputSnapshot& after,
    const QString& preferredDeviceId, const QString& activeDeviceId)
{
    const Change change = compareSnapshots(before, after);
    if (change == Change::OutputListChanged || change == Change::Both) {
        return true;
    }
    if (change == Change::None) {
        return false;
    }
    return preferredDeviceId.isEmpty() || activeDeviceId != preferredDeviceId;
}

inline const char* changeName(Change change)
{
    switch (change) {
    case Change::OutputListChanged:
        return "output_list";
    case Change::DefaultOutputChanged:
        return "default_output";
    case Change::Both:
        return "output_list_and_default";
    case Change::None:
    default:
        return "none";
    }
}

} // namespace miacode::audio::device_change
