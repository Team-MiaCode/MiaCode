#pragma once

#include <QString>
#include <QStringList>

#include <utility>

// Pure output-change policy. Device notifications pause playback so the next
// explicit play can rebuild its output route and shared audio anchor.
namespace miacode::audio::device_change {

struct OutputSnapshot {
    QStringList outputIds;   // Sorted output device IDs.
    QString defaultOutputId; // Empty when the system reports no default output.
};

enum class Change {
    None,
    OutputListChanged,    // Device hotplug (added or removed).
    DefaultOutputChanged, // Same topology, different system default endpoint.
    Both,                 // Default endpoint changed together with topology (e.g. unplugged default).
};

// Sorts outputIds so order-only re-enumeration from QMediaDevices is not treated as a hotplug.
inline OutputSnapshot makeOutputSnapshot(QStringList outputIds, QString defaultOutputId) {
    outputIds.sort();
    return OutputSnapshot{std::move(outputIds), std::move(defaultOutputId)};
}

inline Change compareSnapshots(const OutputSnapshot& before, const OutputSnapshot& after) {
    const bool listChanged = before.outputIds != after.outputIds;
    const bool defaultChanged = before.defaultOutputId != after.defaultOutputId;

    if (listChanged && defaultChanged) {
        return Change::Both;
    }
    if (listChanged) {
        return Change::OutputListChanged;
    }
    if (defaultChanged) {
        return Change::DefaultOutputChanged;
    }
    return Change::None;
}

inline bool shouldPausePreview(Change change, bool previewPlaying) {
    return previewPlaying && change != Change::None;
}

// BASS device indices can shift on any topology change even when the active endpoint survives.
// Qt can report a default endpoint after BASS has already opened that endpoint.
inline bool shouldInvalidateOutputRoute(Change change, const QString& defaultDeviceId,
                                        const QString& preferredDeviceId, const QString& activeDeviceId) {
    if (change == Change::OutputListChanged || change == Change::Both) {
        return true;
    }
    if (change == Change::None) {
        return false;
    }
    if (preferredDeviceId.isEmpty()) {
        return activeDeviceId.isEmpty() || activeDeviceId != defaultDeviceId;
    }
    return activeDeviceId != preferredDeviceId;
}

inline const char* changeName(Change change) {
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
