#include "common/LocalizedText.h"

#include "app/ui/Bootstrap.h"

#include "AppVersion.h"
#include "app/ui/ApplicationContext.h"
#include "app/services/update/NetworkUpdateFetcher.h"
#include "app/services/update/PreferenceUpdateStateStore.h"
#include "app/services/update/UpdateManifest.h"
#include "app/services/update/UpdateService.h"
#if defined(Q_OS_WIN)
#include "app/services/update/WindowsUpdate.h"
#endif
#include "app/services/PreferenceDocument.h"
#include "app/ui/preview/NoteImageProvider.h"
#include "app/ui/export/CoverExportWindow.h"
#include "app/ui/export/ExportSession.h"
#include "app/ui/export/AnimatedImageClipboardService.h"
#include "app/ui/chrome/WindowChrome.h"
#include "app/ui/chrome/ShortcutModel.h"
#include "app/platform/PlatformDiagnostics.h"
#include "app/runtime/Session.h"
#include "app/services/ApplicationServices.h"
#include "app/services/jobs/JobRegistry.h"
#include "app/services/net/NetService.h"
#include "media_tools/net/NetHttpTransport.h"
#include "media_tools/net/NetProvider.h"
#include "app/ui/preferences/LocaleService.h"
#include "app/ui/drop/ChartDropBridge.h"
#include "app/ui/document/DocumentModel.h"
#include "app/ui/layout/ChartLibraryModel.h"
#include "app/ui/layout/PageHost.h"
#include "app/ui/dialogs/NativeFolderPicker.h"
#include "common/DebugLog.h"
#include "common/OperationLog.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTextStream>
#include <QTimer>
#include <QtQml>


namespace miacode::ui {
namespace {

void appendUiRuntimeLog(const QString& action, const QString& payload = QString())
{
    QString text = QStringLiteral("action=%1").arg(action);
    if (!payload.trimmed().isEmpty()) {
        text += QStringLiteral(" ") + payload.trimmed();
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("ui"),
        text);
}

} // namespace

Bootstrap::Bootstrap(const QIcon& appIcon, QObject* parent)
    : QObject(parent)
    , appIcon_(appIcon)
{
}

Bootstrap::~Bootstrap()
{
    if (applicationServices_) applicationServices_->analysis().shutdown();
    delete coverWindow_.data();
    releaseRootWindowResources();
    engine_.reset();
    detachedPreviewWindowChrome_.reset();
    windowChrome_.reset();
    if (jobRegistry_) jobRegistry_->cancelAll();
    if (netService_) { netService_->setPreviewOpenHandler({}); netService_->setDocumentSnapshotHandler({}); }
    applicationContext_.reset();
    backend_.reset();
    if (jobRegistry_) jobRegistry_->cancelAll();
    if (applicationServices_) applicationServices_->setNetService(nullptr);
    netService_.reset();
    netProvider_.reset();
    netTransport_.reset();
    jobRegistry_.reset();
#if defined(Q_OS_WIN)
    windowsUpdate_.reset();
#endif
    // Last: the services outlive everything that borrows them.
    applicationServices_.reset();
}

bool Bootstrap::start(const QString& startupOpenTarget)
{
    miacode::oplog::appendStartupBeaconLine("ui/start_enter");
    appendUiRuntimeLog(QStringLiteral("start_enter"));
    // Distance-field glyphs stay sharp when the whole interface is scaled.
    QQuickWindow::setTextRenderType(QQuickWindow::QtTextRendering);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    QQuickWindow::setDefaultAlphaBuffer(true);
#endif

    applicationServices_ = std::make_unique<miacode::ApplicationServices>();
    installNativeFolderPicker(applicationServices_->uiRequests());
    connect(&miacode::LocaleService::instance(), &miacode::LocaleService::languageChanged,
            this, [this](const QString&) {
        applicationServices_->uiRequests().retranslate();
        applicationServices_->jobProgress().retranslate();
        applicationServices_->setValidationLocale(miacode::uiValidationLocale());
    });
    // 更新检查在这里组装：ApplicationServices 只链 Core 与 Gui，而偏好存储的
    // 生产实现会把 PreferenceDocument 拖进链接闭包，所以这两个具体实现由
    // Bootstrap 持有，装配体那边只拿到抽象端口。
    updateStateStore_ = std::make_unique<miacode::update::PreferenceUpdateStateStore>();
    updateFetcher_ = std::make_unique<miacode::update::NetworkUpdateFetcher>(this);
    miacode::update::UpdateEnvironment updateEnvironment;
    updateEnvironment.versionText = QStringLiteral(MIACODE_VERSION_STRING);
    updateEnvironment.major = MIACODE_VERSION_MAJOR;
    updateEnvironment.platformKey = miacode::update::currentPlatformKey();
    updateEnvironment.languageToken = PreferenceDocument::resolvedLanguageToken();
    updateService_ = std::make_unique<miacode::update::UpdateService>(
        *updateFetcher_, *updateStateStore_, std::move(updateEnvironment));
    connect(&miacode::LocaleService::instance(), &miacode::LocaleService::languageChanged,
            updateService_.get(), &miacode::update::UpdateService::setLanguageToken);
    applicationServices_->setUpdateFetcher(updateFetcher_.get());
    applicationServices_->setUpdateService(updateService_.get());
#if defined(Q_OS_WIN)
    windowsUpdate_ = std::make_unique<miacode::update::WindowsUpdate>(
        *updateFetcher_, applicationServices_->jobProgress(), applicationServices_->uiRequests());
    updateService_->setOneClickUpdateSupported(windowsUpdate_->available());
    connect(updateService_.get(), &miacode::update::UpdateService::oneClickUpdateRequested,
            windowsUpdate_.get(), &miacode::update::WindowsUpdate::start, Qt::QueuedConnection);
    connect(windowsUpdate_.get(), &miacode::update::WindowsUpdate::restartRequested, this, [this]() {
        if (rootWindow_) {
            rootWindow_->close();
        } else {
            windowsUpdate_->closeCancelled();
        }
    });
#endif
    jobRegistry_ = std::make_unique<miacode::JobRegistry>();
    netTransport_ = std::make_unique<miacode::net::NetHttpTransport>();
    netProvider_ = std::make_unique<miacode::net::NetProvider>(*netTransport_);
    netService_ = std::make_unique<miacode::NetService>(*jobRegistry_, *netProvider_);
    applicationServices_->setNetService(netService_.get());
    // The runtime creates its export page through this factory while it
    // assembles, parented to the session; range requests drive its playback.
    applicationServices_->setExportPageFactory(
        [services = applicationServices_.get()](QObject* parent) -> miacode::ExportPagePort* {
            auto* session = new miacode::ui::ExportSession(
                services->shellNotifications(), services->uiRequests(),
                services->jobProgress(), services->previewAppearance(),
                services->exportEngineSlot(), services->previewSurfaceSlot(),
                parent);
            services->setExportPageSession(session);
            QObject::connect(session, &miacode::ui::ExportSession::playbackRangeRequested,
                parent, [services](bool enabled, double startSecond, double endSecond) {
                    if (auto* control = services->playbackControl(); control != nullptr) {
                        control->setPlaybackRangeEnabled(enabled, startSecond, endSecond);
                    }
                });
            return session;
        });
    applicationServices_->setAnimatedImageClipboard(
        new AnimatedImageClipboardService(applicationServices_.get()));
    backend_ = std::make_unique<Session>(*applicationServices_);
    backend_->setBackendActive(true);
    appendUiRuntimeLog(QStringLiteral("backend_ready"));

    applicationContext_ = std::make_unique<ApplicationContext>(*applicationServices_, this);
    QObject::connect(static_cast<PageHost*>(applicationContext_->pages()),
        &PageHost::coverWindowRequested, this, &Bootstrap::openCoverExportWindow);
    auto* const document = static_cast<DocumentModel*>(applicationContext_->document());
    // Picks that name no folder of their own open where 打开 would: the
    // remembered document folder, then the current chart's.
    applicationServices_->uiRequests().setDefaultStartFolder(
        [document = QPointer<DocumentModel>(document)]() {
            return document ? document->fileDialogLocation(false).value(QStringLiteral("folder")).toUrl().toLocalFile()
                            : QString();
        });
    QObject::connect(document, &DocumentModel::documentStateChanged, this,
        [this, document, chartPath = document->currentFilePath(),
         generation = document->documentOpenGeneration()]() mutable {
        const QString nextPath = document->currentFilePath();
        const auto nextGeneration = document->documentOpenGeneration();
        const bool changed = chartPath != nextPath || generation != nextGeneration;
        chartPath = nextPath;
        generation = nextGeneration;
        if (coverWindow_ && !document->hasDocument()) {
            coverWindow_->close();
        } else if (coverWindow_ && changed) {
            coverWindow_->refreshDocument(document->currentDifficultyId());
        }
    });
    QObject::connect(
        static_cast<miacode::ui::ShellLifecycle*>(applicationContext_->shell()),
        &miacode::ui::ShellLifecycle::rootCloseAccepted,
        this,
        [this](const QString& source) {
            beginAcceptedRootWindowShutdown(source);
        });
#if defined(Q_OS_WIN)
    connect(static_cast<ShellLifecycle*>(applicationContext_->shell()), &ShellLifecycle::closeDecided,
            windowsUpdate_.get(), [this](bool accepted) {
        if (!accepted) {
            windowsUpdate_->closeCancelled();
        }
    });
#endif
    engine_ = std::make_unique<QQmlApplicationEngine>(this);
    miacode::LocaleService::instance().setQmlEngine(engine_.get());
    engine_->addImportPath(QCoreApplication::applicationDirPath() + QStringLiteral("/qml"));
    registerNoteImageProvider(
        engine_.get(), static_cast<PreviewModel*>(applicationContext_->preview()));
    ChartLibraryModel::registerCoverProvider(*engine_);

    windowChrome_ = std::make_unique<WindowChrome>(this);
    if (auto* settings = qobject_cast<WorkbenchSettings*>(applicationContext_->preferences())) {
        windowChrome_->setBlurMaterialsEnabled(settings->blurMaterialsEnabled());
        connect(settings, &WorkbenchSettings::blurMaterialsEnabledChanged, this, [this, settings] {
            windowChrome_->setBlurMaterialsEnabled(settings->blurMaterialsEnabled());
            if (detachedPreviewWindowChrome_) {
                detachedPreviewWindowChrome_->setBlurMaterialsEnabled(settings->blurMaterialsEnabled());
            }
        });
    }
    applicationContext_->setWindowChrome(windowChrome_.get());

    QObject::connect(
        engine_.get(),
        &QQmlApplicationEngine::warnings,
        this,
        [](const QList<QQmlError>& warnings) {
            for (const QQmlError& warning : warnings) {
                appendUiRuntimeLog(QStringLiteral("qml_warning"), warning.toString());
            }
        });
    QObject::connect(
        engine_.get(),
        &QQmlApplicationEngine::objectCreationFailed,
        this,
        [](const QUrl& url) {
            appendUiRuntimeLog(QStringLiteral("qml_object_creation_failed"), url.toString());
            QTextStream(stderr) << "[QmlUi QML] object creation failed for " << url.toString() << '\n';
            QTextStream(stderr).flush();
        });


    engine_->setInitialProperties({
        {QStringLiteral("applicationContext"),
         QVariant::fromValue(static_cast<QObject*>(applicationContext_.get()))},
    });

    appendUiRuntimeLog(QStringLiteral("load_begin"), QStringLiteral("MiaCode.UI/Main"));
    miacode::oplog::appendStartupBeaconLine("ui/before_qml_load");
    engine_->loadFromModule(QStringLiteral("MiaCode.UI"), QStringLiteral("Main"));
    // The engine loaded Qt's system-locale catalogs while starting; put the
    // interface catalog back in front and retranslate what it built.
    miacode::LocaleService::instance().prioritizeTranslator();
    miacode::oplog::appendStartupBeaconLine("ui/after_qml_load");

    if (engine_->rootObjects().isEmpty()) {
        appendUiRuntimeLog(QStringLiteral("load_failed"));
        QTextStream(stderr) << "[QmlUi QML] no root object created for MiaCode.UI/Main\n";
        QTextStream(stderr).flush();
        releaseRootWindowResources();
        engine_.reset();
        applicationContext_.reset();
            backend_.reset();
        return false;
    }

    if (QQuickWindow* window = qobject_cast<QQuickWindow*>(engine_->rootObjects().constFirst());
        window != nullptr) {
        rootWindow_ = window;
        const auto activateRootWindow = [window]() {
            window->setWindowStates(window->windowStates() & ~Qt::WindowMinimized);
            window->setVisible(true);
            window->raise();
            window->requestActivate();
        };
        QObject::connect(
            static_cast<ShellLifecycle*>(applicationContext_->shell()),
            &ShellLifecycle::closeConfirmationRequested, window, activateRootWindow);
        QObject::connect(
            &applicationServices_->shellNotifications(),
            &miacode::ShellNotifications::videoExportCompleted, window, activateRootWindow);
        // The QML root owns the visual drop surface. The bridge is only a
        // window-level event adapter and the sole owner of the OS drag route.
        if (!rootLifecycle_.registerRoot()) {
            releaseRootWindowResources();
            return false;
        }
        backend_->attachRootWindow(window);
        if (QQuickItem* rootItem = window->contentItem(); rootItem != nullptr) {
            rootItem->setFlag(QQuickItem::ItemAcceptsDrops, true);
        }
        if (!rootLifecycle_.installRootEventFilter()) {
            releaseRootWindowResources();
            return false;
        }
        chartDropBridge_ = std::make_unique<miacode::ui::ChartDropBridge>(
            *window,
            [window]() {
                if (QQuickItem* contentItem = window->contentItem(); contentItem != nullptr) {
                    contentItem->setFlag(QQuickItem::ItemAcceptsDrops, true);
                }
            },
            [this](const QStringList& paths, quint64 requestId, quint64 generation,
                   std::function<void(const miacode::ui::ChartDropResult&)> done) {
                auto* document = qobject_cast<DocumentModel*>(applicationContext_->document());
                if (document == nullptr || paths.size() != 1) {
                    if (done) {
                        done({requestId, generation, false, true, false, 0, 1, {}});
                    }
                    return;
                }
                document->handleDroppedFile(paths.first(), [done, requestId, generation]() {
                    if (done) {
                        done({requestId, generation, true, true, false, 0, 0, {}});
                    }
                });
            },
            [](const miacode::ui::ChartDropResult&) {},
            this);
        applicationContext_->setChartDropBridge(chartDropBridge_.get());
        if (!rootLifecycle_.installDropBridge()) {
            releaseRootWindowResources();
            return false;
        }
        QObject::connect(window, &QObject::destroyed, this, [this]() {
            // QObject destruction can arrive outside the accepted-close path;
            // never touch the dying QQuickWindow while releasing its overlay.
            rootWindow_ = nullptr;
            releaseRootWindowResources();
        });
        if (!appIcon_.isNull()) {
            window->setIcon(appIcon_);
        }
        miacode::app::entry::bindHighPerformanceQuickGraphicsDevice(
            window, QStringLiteral("qml_ui_root_window"), /*preferVideoShareDevice=*/false);
        miacode::app::entry::logQuickWindowGpuDevice(
            window, QStringLiteral("qml_ui_root_window"));

        if (auto* previewWindow = window->findChild<QQuickWindow*>(
                QStringLiteral("detachedPreviewWindow")); previewWindow != nullptr) {
            detachedPreviewWindowChrome_ = std::make_unique<WindowChrome>(this);
            detachedPreviewWindowChrome_->setBlurMaterialsEnabled(windowChrome_->blurMaterialsEnabled());
            previewWindow->setIcon(appIcon_);
            detachedPreviewWindowChrome_->attach(previewWindow, QStringLiteral("preview_window"));
            previewWindow->setProperty("windowChrome",
                QVariant::fromValue<QObject*>(detachedPreviewWindowChrome_.get()));
        }

        window->setVisible(false);
        windowChrome_->attach(window);
        appendUiRuntimeLog(QStringLiteral("window_chrome_attached"));
        // Appearance follows the palette; backdrop lifetime belongs to chrome.
        if (auto* settings = qobject_cast<WorkbenchSettings*>(applicationContext_->preferences());
            settings != nullptr) {
            QObject::connect(settings, &WorkbenchSettings::themeChanged, this, [this]() {
                if (rootWindow_ != nullptr) {
                    windowChrome_->refreshNativeTheme();
                }
                if (detachedPreviewWindowChrome_) {
                    detachedPreviewWindowChrome_->refreshNativeTheme();
                }
            });
        }
        if (!rootLifecycle_.canShowRoot()) {
            releaseRootWindowResources();
            return false;
        }
#if defined(Q_OS_WIN)
        connect(window, &QQuickWindow::frameSwapped, windowsUpdate_.get(),
                &miacode::update::WindowsUpdate::confirmStartup,
                Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
#endif
        windowChrome_->showRestored();
        window->raise();
        window->requestActivate();
        backend_->setRootWindowFrameGeometry(window->frameGeometry());
        // The stage-media route defers its first chart-path load until the
        // frontend window is ready. UIv2 has no native surface host to forward
        // that readiness notification, so release the shared backend gate here
        // after the QML root window has been created and shown.
        backend_->noteRootWindowReady();
    }

    if (!startupOpenTarget.trimmed().isEmpty() && applicationContext_ != nullptr) {
        auto* document = qobject_cast<DocumentModel*>(applicationContext_->document());
        if (document != nullptr) {
            document->openFile(QUrl::fromLocalFile(startupOpenTarget.trimmed()));
        }
    }

    if (miacode::update::UpdateService* updates = applicationServices_->updateService()) {
        updates->scheduleStartupCheck();
    }

    appendUiRuntimeLog(QStringLiteral("start_ok"));
    miacode::oplog::appendStartupBeaconLine("ui/start_ok");
    return true;
}

void Bootstrap::openCoverExportWindow(int difficultyId)
{
    if (coverWindow_) {
        coverWindow_->raise();
        return;
    }
    if (rootWindow_.isNull() || applicationServices_->exportEngine() == nullptr) {
        return;
    }
    auto* preferences = static_cast<WorkbenchSettings*>(applicationContext_->preferences());
    auto* window = new CoverExportWindow(*applicationServices_->exportEngine(),
        applicationServices_->playbackControlSlot(),
        *preferences, *static_cast<ShortcutModel*>(applicationContext_->shortcuts()), appIcon_, this);
    coverWindow_ = window;
    if (!window->show(rootWindow_, difficultyId)) {
        delete window;
        applicationServices_->uiRequests().postNotice(miacode::NoticeSeverity::Error,
            miacode::localizedText("cover.window.title"),
            miacode::localizedText("cover.cover_export_failed_1")
                .arg(miacode::localizedText("cover.window_creation_failed")));
    }
}

void Bootstrap::beginAcceptedRootWindowShutdown(const QString& source)
{
    if (acceptedRootWindowShutdownStarted_) {
        return;
    }
    acceptedRootWindowShutdownStarted_ = true;
#if defined(Q_OS_WIN)
    windowsUpdate_->startInstaller();
#endif
    if (applicationServices_) applicationServices_->analysis().shutdown();
    appendUiRuntimeLog(QStringLiteral("shutdown_begin"), source);

    if (qApp != nullptr) {
        qApp->setQuitOnLastWindowClosed(false);
    }
    if (!rootWindow_.isNull()) {
        windowChrome_->saveWindowState();
        if (detachedPreviewWindowChrome_) {
            detachedPreviewWindowChrome_->saveWindowState();
        }
        rootWindow_->hide();
    }
    if (applicationServices_ != nullptr && applicationServices_->documentBridge() != nullptr
        && applicationServices_->previewSurface() != nullptr) {
        applicationServices_->previewSurface()->prepareForShutdown();
    }

    QTimer::singleShot(0, this, [this, source]() {
        destroyAcceptedRootWindowResourcesAndQuit(source);
    });
}

void Bootstrap::destroyAcceptedRootWindowResourcesAndQuit(const QString& source)
{
    if (acceptedRootWindowDestroyStarted_) {
        return;
    }
    // Capture/export can be inside a nested event loop. Keep the application
    // services alive until the independent window finishes and destroys itself.
    if (coverWindow_) {
        QObject::connect(coverWindow_, &QObject::destroyed, this, [this, source] {
            destroyAcceptedRootWindowResourcesAndQuit(source);
        }, Qt::QueuedConnection);
        coverWindow_->close();
        return;
    }
    acceptedRootWindowDestroyStarted_ = true;
    appendUiRuntimeLog(QStringLiteral("shutdown_destroy"), source);

    releaseRootWindowResources();
    engine_.reset();
    detachedPreviewWindowChrome_.reset();
    windowChrome_.reset();
    applicationContext_.reset();
    backend_.reset();
#if defined(Q_OS_WIN)
    windowsUpdate_.reset();
#endif
    // Last: the services outlive everything that borrows them.
    applicationServices_.reset();

    if (qApp != nullptr) {
        qApp->quit();
    }
}

void Bootstrap::releaseRootWindowResources()
{
    if (!rootLifecycle_.beginRelease()) {
        return;
    }
    if (chartDropBridge_ != nullptr) {
        chartDropBridge_->release();
    }
    if (backend_ != nullptr) {
        backend_->attachRootWindow(nullptr);
    }
    if (applicationContext_ != nullptr) {
        applicationContext_->setChartDropBridge(nullptr);
    }
    chartDropBridge_.reset();
    rootWindow_ = nullptr;
}

} // namespace miacode::ui
