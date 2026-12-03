#pragma once

#include <QObject>

#include "audio/devices/OutputDevicePolicy.h"
#include "audio/devices/OutputDeviceCutoff.h"

#include <functional>
#include <mutex>

class QMediaDevices;

// Reports output changes after comparing normalized device snapshots.
// The consumer owns playback state and decides how to handle each change.
class OutputDeviceMonitor : public QObject
{
    Q_OBJECT

public:
    using Change = miacode::audio::device_change::Change;
    using DeviceCutoff = miacode::audio::OutputDeviceCutoff;
    // This callback is deliberately synchronous and must be safe to invoke on
    // Core Audio's MTA callback thread.  It only posts an audio-worker barrier;
    // GUI work remains on this QObject's thread through deviceCutoffRequested.
    using DirectCutoffHandler = std::function<DeviceCutoff(Change)>;

    explicit OutputDeviceMonitor(QObject* parent = nullptr);
    ~OutputDeviceMonitor() override;

    void setDirectCutoffHandler(DirectCutoffHandler handler);
    void setOutputRoutingPolicy(const QString& preferredDeviceId, const QString& activeDeviceId);

    // Called by the Windows Core Audio endpoint callback. The callback itself may
    // run outside the Qt GUI thread; it first posts the audio cutoff barrier, then
    // queues only the GUI-freeze notification back to this QObject's thread.
    void handleNativeOutputChanged(
        Change change, const QString& deviceId = QString(), bool deviceBecameUnavailable = false);

signals:
    void deviceCutoffRequested(const OutputDeviceMonitor::DeviceCutoff& cutoff);
    void outputRouteInvalidated(const OutputDeviceMonitor::DeviceCutoff& cutoff);
    void outputConfigurationChanged(Change change);
    void outputDevicesChanged();

private:
    // QMediaDevices is the portability fallback. On Windows it is created only when
    // Core Audio endpoint notification registration is unavailable: enumerating Qt's
    // output list synchronously on the GUI thread may block in AudioSes during a
    // hotplug, whereas IMMNotificationClient already tells us that the topology moved.
    void enableQtFallback();
    DeviceCutoff requestDirectCutoff(Change change);
    void deliverNativeOutputChange(const DeviceCutoff& cutoff);
    void handleAudioOutputsChanged();

    QMediaDevices* mediaDevices_ = nullptr;
    miacode::audio::device_change::OutputSnapshot snapshot_;
    void* nativeEndpointNotificationClient_ = nullptr;
    bool nativeComInitialized_ = false;
    std::mutex directCutoffHandlerMutex_;
    DirectCutoffHandler directCutoffHandler_;
    std::mutex routingPolicyMutex_;
    QString preferredOutputDeviceId_;
    QString activeOutputDeviceId_;
};
