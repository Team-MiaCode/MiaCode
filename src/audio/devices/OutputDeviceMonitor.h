#pragma once

#include "audio/devices/OutputDeviceCutoff.h"
#include "audio/devices/OutputDevicePolicy.h"

#include <QObject>

#include <functional>
#include <mutex>

class QMediaDevices;

// Detects audio output topology and default-endpoint changes and coordinates
// immediate audio cutoff barriers before notifying the GUI thread.
class OutputDeviceMonitor : public QObject {
    Q_OBJECT

public:
    using Change = miacode::audio::device_change::Change;
    using DeviceCutoff = miacode::audio::OutputDeviceCutoff;

    // Invoked synchronously, potentially from a Windows Core Audio MTA thread.
    // Must only post the audio-worker cutoff barrier without touching GUI state.
    using DirectCutoffHandler = std::function<DeviceCutoff(Change)>;

    explicit OutputDeviceMonitor(QObject* parent = nullptr);
    ~OutputDeviceMonitor() override;

    void setDirectCutoffHandler(DirectCutoffHandler handler);
    void setOutputRoutingPolicy(const QString& preferredDeviceId, const QString& activeDeviceId);

    // Entry point for the Windows Core Audio endpoint notification callback.
    void handleNativeOutputChanged(Change change, const QString& deviceId = QString(),
                                   bool deviceBecameUnavailable = false);

signals:
    void deviceCutoffRequested(const OutputDeviceMonitor::DeviceCutoff& cutoff);
    void outputRouteInvalidated(const OutputDeviceMonitor::DeviceCutoff& cutoff);
    void outputConfigurationChanged(Change change);
    void outputDevicesChanged();

private:
    struct RoutingPolicy {
        QString preferredDeviceId;
        QString activeDeviceId;
    };

    // Portability fallback. On Windows this is only enabled if Core Audio registration
    // fails, because synchronous QMediaDevices enumeration can block in AudioSes.
    void enableQtFallback();
    RoutingPolicy currentRoutingPolicy();
    DeviceCutoff requestDirectCutoff(Change change);
    void emitCutoffSignals(const DeviceCutoff& cutoff);
    void deliverNativeOutputChange(const DeviceCutoff& cutoff);
    void handleAudioOutputsChanged();

#ifdef Q_OS_WIN
    void registerWindowsNotificationClient();
    void unregisterWindowsNotificationClient();
#endif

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
