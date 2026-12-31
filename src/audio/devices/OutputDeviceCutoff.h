#pragma once

#include "audio/devices/OutputDevicePolicy.h"
#include "audio/runtime/AudioCommand.h"

#include <QMetaType>

namespace miacode::audio {

// Captures one physical output-route change at the moment the OS/Qt reports it.
// cutoffSecond is computed from the monotonic wall-clock anchor on the notifying thread
// before any queued GUI work can advance the visual clock.
struct OutputDeviceCutoff {
    device_change::Change change = device_change::Change::None;
    CommandIdentity identity;
    WorkerPostResult post;

    double cutoffSecond = 0.0;
    qint64 eventMonotonicNs = 0;

    // Populated once the notification reaches the GUI thread, separating GUI loop delay
    // from the native cutoff capture timestamp in diagnostics.
    qint64 guiDeliveryMonotonicNs = 0;

    qint64 emergencyPauseStartedNs = 0;
    qint64 emergencyPauseFinishedNs = 0;
    int emergencyPauseDeviceIndex = -1;
    int emergencyPauseError = 0;
    bool emergencyPauseAttempted = false;
    bool emergencyPauseSucceeded = false;

    bool armedPlaybackWasCut = false;

    // Set when a route change occurs while already paused: releases the output handle
    // without freezing the GUI again, forcing the next Play onto cold Prepare.
    bool outputRouteInvalidationOnly = false;
};

} // namespace miacode::audio

Q_DECLARE_METATYPE(miacode::audio::OutputDeviceCutoff)
