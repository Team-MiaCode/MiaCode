#include "audio/devices/OutputDeviceMonitor.h"

#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/UiHangWatchdog.h"

#include <QAudioDevice>
#include <QElapsedTimer>
#include <QMediaDevices>
#include <QMetaObject>

#include <chrono>

#ifdef Q_OS_WIN
#include <mmdeviceapi.h>
#include <objbase.h>

#include <atomic>
#endif

namespace {

using miacode::audio::device_change::OutputSnapshot;
using miacode::audio::device_change::changeName;
using miacode::audio::device_change::compareSnapshots;
using miacode::audio::device_change::makeOutputSnapshot;

constexpr double kNsPerMs = 1'000'000.0;

qint64 monotonicNowNs() {
    return static_cast<qint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

double delayMs(qint64 startNs, qint64 endNs) {
    return startNs > 0 ? static_cast<double>(endNs - startNs) / kNsPerMs : -1.0;
}

QString labelOrFallback(const QString& value, const char* fallback = "(none)") {
    return value.isEmpty() ? QString::fromLatin1(fallback) : value;
}

void logAudioDevice(const QString& payload) {
    if (!miacode::debug_options::audioDebugOutputEnabled()) {
        return;
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Audio, QStringLiteral("preview/audio_device"), payload);
}

OutputSnapshot captureQtOutputSnapshot(const char* source) {
    // Track synchronous Qt Multimedia enumeration so hang logs distinguish it from GUI backlog.
    MIACODE_HANG_PHASE("audio/device_qt_snapshot", QString::fromUtf8(source));

    QElapsedTimer elapsed;
    const bool trace = miacode::debug_options::audioDebugOutputEnabled();
    if (trace) {
        elapsed.start();
        logAudioDevice(QStringLiteral("action=qt_snapshot_begin source=%1").arg(QLatin1String(source)));
    }

    const QList<QAudioDevice> outputs = QMediaDevices::audioOutputs();
    QStringList outputIds;
    outputIds.reserve(outputs.size());
    for (const QAudioDevice& output : outputs) {
        outputIds.append(QString::fromUtf8(output.id()));
    }

    OutputSnapshot snapshot =
        makeOutputSnapshot(std::move(outputIds), QString::fromUtf8(QMediaDevices::defaultAudioOutput().id()));

    if (trace) {
        logAudioDevice(
            QStringLiteral("action=qt_snapshot_end source=%1 elapsed_ms=%2 outputs=%3 default_output=%4")
                .arg(QLatin1String(source))
                .arg(elapsed.elapsed())
                .arg(snapshot.outputIds.size())
                .arg(labelOrFallback(snapshot.defaultOutputId)));
    }
    return snapshot;
}

#ifdef Q_OS_WIN

bool shouldCutForNativeChange(OutputDeviceMonitor::Change change, const QString& deviceId,
                              const QString& preferredDeviceId, const QString& activeDeviceId) {
    if (change != OutputDeviceMonitor::Change::DefaultOutputChanged) {
        // Any topology change can renumber BASS devices, including the active endpoint.
        return true;
    }
    if (!preferredDeviceId.isEmpty() && activeDeviceId == preferredDeviceId) {
        return false;
    }
    if (preferredDeviceId.isEmpty() && !deviceId.isEmpty() && !activeDeviceId.isEmpty()
        && deviceId == activeDeviceId) {
        return false;
    }
    return true;
}

class NativeEndpointNotificationClient final : public IMMNotificationClient {
public:
    explicit NativeEndpointNotificationClient(OutputDeviceMonitor* owner) : owner_(owner) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        *object = nullptr;
        if (riid == IID_IUnknown || riid == __uuidof(IMMNotificationClient)) {
            *object = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return references_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    // Waits for any in-flight callback to finish using owner_ before clearing it.
    void detachOwner() {
        const std::lock_guard lock(ownerMutex_);
        owner_ = nullptr;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR deviceId, DWORD newState) override {
        notifyOwner(OutputDeviceMonitor::Change::OutputListChanged, toQString(deviceId),
                    newState != DEVICE_STATE_ACTIVE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR deviceId) override {
        notifyOwner(OutputDeviceMonitor::Change::OutputListChanged, toQString(deviceId), false);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR deviceId) override {
        notifyOwner(OutputDeviceMonitor::Change::OutputListChanged, toQString(deviceId), true);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role,
                                                     LPCWSTR defaultDeviceId) override {
        if (flow != eRender || (role != eConsole && role != eMultimedia)) {
            return S_OK;
        }
        notifyOwner(OutputDeviceMonitor::Change::DefaultOutputChanged, toQString(defaultDeviceId), false);
        return S_OK;
    }

private:
    ~NativeEndpointNotificationClient() = default;

    static QString toQString(LPCWSTR text) {
        return text != nullptr ? QString::fromWCharArray(text) : QString();
    }

    void notifyOwner(OutputDeviceMonitor::Change change, const QString& deviceId,
                     bool deviceBecameUnavailable) {
        const std::lock_guard lock(ownerMutex_);
        if (owner_ != nullptr) {
            owner_->handleNativeOutputChanged(change, deviceId, deviceBecameUnavailable);
        }
    }

    std::mutex ownerMutex_;
    OutputDeviceMonitor* owner_ = nullptr;
    std::atomic<ULONG> references_{1};
};

#endif

} // namespace

// --- Lifecycle ---

OutputDeviceMonitor::OutputDeviceMonitor(QObject* parent) : QObject(parent) {
#ifdef Q_OS_WIN
    registerWindowsNotificationClient();
#else
    enableQtFallback();
    logAudioDevice(QStringLiteral("action=native_registration supported=0"));
#endif
}

OutputDeviceMonitor::~OutputDeviceMonitor() {
#ifdef Q_OS_WIN
    unregisterWindowsNotificationClient();
#endif
    setDirectCutoffHandler({});
}

#ifdef Q_OS_WIN
void OutputDeviceMonitor::registerWindowsNotificationClient() {
    constexpr HRESULT kStepNotAttempted = static_cast<HRESULT>(0xFFFFFFFFu);
    HRESULT enumeratorResult = kStepNotAttempted;
    HRESULT registerResult = kStepNotAttempted;

    // Match the GUI thread's STA apartment used by Qt shell integration.
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    nativeComInitialized_ = SUCCEEDED(comResult);

    if (SUCCEEDED(comResult) || comResult == RPC_E_CHANGED_MODE) {
        IMMDeviceEnumerator* enumerator = nullptr;
        enumeratorResult = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                            __uuidof(IMMDeviceEnumerator),
                                            reinterpret_cast<void**>(&enumerator));
        if (SUCCEEDED(enumeratorResult) && enumerator != nullptr) {
            auto* client = new NativeEndpointNotificationClient(this);
            registerResult = enumerator->RegisterEndpointNotificationCallback(client);
            if (SUCCEEDED(registerResult)) {
                nativeEndpointNotificationClient_ = client;
            } else {
                client->Release();
            }
            enumerator->Release();
        }
    }

    if (nativeEndpointNotificationClient_ == nullptr) {
        enableQtFallback();
    }

    if (miacode::debug_options::audioDebugOutputEnabled()) {
        const bool registered = nativeEndpointNotificationClient_ != nullptr;
        logAudioDevice(
            QStringLiteral("action=native_registration com_hr=0x%1 com_owned=%2 enumerator_hr=0x%3 "
                           "register_hr=0x%4 registered=%5 source=%6 fallback_outputs=%7 "
                           "fallback_default_output=%8")
                .arg(static_cast<quint32>(comResult), 8, 16, QLatin1Char('0'))
                .arg(nativeComInitialized_ ? 1 : 0)
                .arg(static_cast<quint32>(enumeratorResult), 8, 16, QLatin1Char('0'))
                .arg(static_cast<quint32>(registerResult), 8, 16, QLatin1Char('0'))
                .arg(registered ? 1 : 0)
                .arg(registered ? QStringLiteral("core_audio") : QStringLiteral("qt_fallback"))
                .arg(snapshot_.outputIds.size())
                .arg(labelOrFallback(snapshot_.defaultOutputId)));
    }
}

void OutputDeviceMonitor::unregisterWindowsNotificationClient() {
    auto* client = static_cast<NativeEndpointNotificationClient*>(nativeEndpointNotificationClient_);
    if (client != nullptr) {
        IMMDeviceEnumerator* enumerator = nullptr;
        const HRESULT result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                                __uuidof(IMMDeviceEnumerator),
                                                reinterpret_cast<void**>(&enumerator));
        if (SUCCEEDED(result) && enumerator != nullptr) {
            enumerator->UnregisterEndpointNotificationCallback(client);
            enumerator->Release();
        }

        client->detachOwner();
        client->Release();
        nativeEndpointNotificationClient_ = nullptr;
    }

    if (nativeComInitialized_) {
        CoUninitialize();
    }
}
#endif

// --- Configuration ---

void OutputDeviceMonitor::setDirectCutoffHandler(DirectCutoffHandler handler) {
    const std::lock_guard lock(directCutoffHandlerMutex_);
    directCutoffHandler_ = std::move(handler);
}

void OutputDeviceMonitor::setOutputRoutingPolicy(const QString& preferredDeviceId,
                                                 const QString& activeDeviceId) {
    const std::lock_guard lock(routingPolicyMutex_);
    preferredOutputDeviceId_ = preferredDeviceId.trimmed();
    activeOutputDeviceId_ = activeDeviceId.trimmed();
}

// --- Notification handling ---

void OutputDeviceMonitor::enableQtFallback() {
    if (mediaDevices_ != nullptr) {
        return;
    }

    mediaDevices_ = new QMediaDevices(this);
    snapshot_ = captureQtOutputSnapshot("qt_fallback_constructor");
    connect(mediaDevices_, &QMediaDevices::audioOutputsChanged, this,
            &OutputDeviceMonitor::handleAudioOutputsChanged, Qt::AutoConnection);
}

OutputDeviceMonitor::RoutingPolicy OutputDeviceMonitor::currentRoutingPolicy() {
    const std::lock_guard lock(routingPolicyMutex_);
    return {preferredOutputDeviceId_, activeOutputDeviceId_};
}

OutputDeviceMonitor::DeviceCutoff OutputDeviceMonitor::requestDirectCutoff(Change change) {
    DirectCutoffHandler handler;
    {
        const std::lock_guard lock(directCutoffHandlerMutex_);
        handler = directCutoffHandler_;
    }

    DeviceCutoff cutoff;
    if (handler) {
        cutoff = handler(change);
    }
    cutoff.change = change;
    return cutoff;
}

void OutputDeviceMonitor::emitCutoffSignals(const DeviceCutoff& cutoff) {
    if (cutoff.armedPlaybackWasCut) {
        emit deviceCutoffRequested(cutoff);
    } else {
        emit outputRouteInvalidated(cutoff);
    }
    emit outputConfigurationChanged(cutoff.change);
}

void OutputDeviceMonitor::handleNativeOutputChanged(Change change, const QString& deviceId,
                                                    bool deviceBecameUnavailable) {
#ifdef Q_OS_WIN
    Q_UNUSED(deviceBecameUnavailable);

    const RoutingPolicy policy = currentRoutingPolicy();
    if (!shouldCutForNativeChange(change, deviceId, policy.preferredDeviceId, policy.activeDeviceId)) {
        QMetaObject::invokeMethod(this, [this] { emit outputDevicesChanged(); }, Qt::QueuedConnection);
        return;
    }

    // Queue the audio cutoff barrier synchronously on the Core Audio MTA thread before
    // posting GUI work so the OS cannot move a default-following stream in the meantime.
    const DeviceCutoff cutoff = requestDirectCutoff(change);
    QMetaObject::invokeMethod(
        this,
        [this, cutoff] {
            emit outputDevicesChanged();
            deliverNativeOutputChange(cutoff);
        },
        Qt::QueuedConnection);
#else
    Q_UNUSED(change);
    Q_UNUSED(deviceId);
    Q_UNUSED(deviceBecameUnavailable);
#endif
}

void OutputDeviceMonitor::deliverNativeOutputChange(const DeviceCutoff& cutoff) {
    DeviceCutoff delivered = cutoff;
    delivered.guiDeliveryMonotonicNs = monotonicNowNs();

    if (miacode::debug_options::audioDebugOutputEnabled()) {
        logAudioDevice(
            QStringLiteral("action=native_output_event change=%1 cutoff_armed=%2 cutoff_posted=%3 "
                           "cutoff_second=%4 event_ns=%5 gui_delivery_ns=%6 gui_delay_ms=%7 "
                           "route_only=%8 emergency_attempted=%9 emergency_ok=%10 emergency_device=%11 "
                           "emergency_error=%12 emergency_begin_ns=%13 emergency_end_ns=%14 generation=%15 "
                           "sequence=%16 source=core_audio")
                .arg(QLatin1String(changeName(delivered.change)))
                .arg(delivered.armedPlaybackWasCut ? 1 : 0)
                .arg(delivered.post.accepted ? 1 : 0)
                .arg(delivered.cutoffSecond, 0, 'f', 6)
                .arg(delivered.eventMonotonicNs)
                .arg(delivered.guiDeliveryMonotonicNs)
                .arg(delayMs(delivered.eventMonotonicNs, delivered.guiDeliveryMonotonicNs), 0, 'f', 3)
                .arg(delivered.outputRouteInvalidationOnly ? 1 : 0)
                .arg(delivered.emergencyPauseAttempted ? 1 : 0)
                .arg(delivered.emergencyPauseSucceeded ? 1 : 0)
                .arg(delivered.emergencyPauseDeviceIndex)
                .arg(delivered.emergencyPauseError)
                .arg(delivered.emergencyPauseStartedNs)
                .arg(delivered.emergencyPauseFinishedNs)
                .arg(delivered.identity.generation)
                .arg(delivered.identity.sequence));
    }

    emitCutoffSignals(delivered);
}

void OutputDeviceMonitor::handleAudioOutputsChanged() {
    const OutputSnapshot previous = snapshot_;
    OutputSnapshot current = captureQtOutputSnapshot("qt_signal");
    const Change change = compareSnapshots(previous, current);
    if (change == Change::None) {
        return;
    }

    snapshot_ = std::move(current);
    emit outputDevicesChanged();

    const RoutingPolicy policy = currentRoutingPolicy();
    if (!miacode::audio::device_change::shouldInvalidateOutputRoute(
            previous, snapshot_, policy.preferredDeviceId, policy.activeDeviceId)) {
        if (miacode::debug_options::audioDebugOutputEnabled()) {
            logAudioDevice(
                QStringLiteral("action=outputs_changed_ignored_unrelated change=%1 "
                               "default_before=%2 default_after=%3 preferred=%4 active=%5")
                    .arg(QLatin1String(changeName(change)))
                    .arg(labelOrFallback(previous.defaultOutputId))
                    .arg(labelOrFallback(snapshot_.defaultOutputId))
                    .arg(labelOrFallback(policy.preferredDeviceId, "(default)"))
                    .arg(labelOrFallback(policy.activeDeviceId)));
        }
        return;
    }

    DeviceCutoff cutoff = requestDirectCutoff(change);
    cutoff.guiDeliveryMonotonicNs = monotonicNowNs();

    if (miacode::debug_options::audioDebugOutputEnabled()) {
        logAudioDevice(
            QStringLiteral("action=outputs_changed change=%1 outputs_before=%2 outputs_after=%3 "
                           "default_before=%4 default_after=%5 cutoff_armed=%6 cutoff_posted=%7 "
                           "cutoff_second=%8 event_ns=%9 gui_delivery_ns=%10 gui_delay_ms=%11 "
                           "route_only=%12 generation=%13 sequence=%14")
                .arg(QLatin1String(changeName(change)))
                .arg(previous.outputIds.size())
                .arg(snapshot_.outputIds.size())
                .arg(labelOrFallback(previous.defaultOutputId))
                .arg(labelOrFallback(snapshot_.defaultOutputId))
                .arg(cutoff.armedPlaybackWasCut ? 1 : 0)
                .arg(cutoff.post.accepted ? 1 : 0)
                .arg(cutoff.cutoffSecond, 0, 'f', 6)
                .arg(cutoff.eventMonotonicNs)
                .arg(cutoff.guiDeliveryMonotonicNs)
                .arg(delayMs(cutoff.eventMonotonicNs, cutoff.guiDeliveryMonotonicNs), 0, 'f', 3)
                .arg(cutoff.outputRouteInvalidationOnly ? 1 : 0)
                .arg(cutoff.identity.generation)
                .arg(cutoff.identity.sequence));
    }

    emitCutoffSignals(cutoff);
}
