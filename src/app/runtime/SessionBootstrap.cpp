#include "app/runtime/Session.h"
#include "app/runtime/Shared.h"
#include "app/runtime/editor/EditorHost.h"
#include "app/runtime/media/MediaJobsHost.h"
#include "app/runtime/document/DocumentSessionHost.h"
#include "app/runtime/export/VideoExportHost.h"
#include "app/runtime/settings/SettingsHost.h"
#include "app/runtime/preview/StageMediaHost.h"
#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/runtime/playback/PlaybackSurfaceAdapters.h"
#include "app/runtime/timeline/TimelineHost.h"
#include "app/runtime/preview/PreviewHost.h"
#include "app/services/SessionGeneration.h"
#include "app/runtime/validation/ValidationHost.h"
#include "app/runtime/shell/ShellHost.h"

#include "audio/PreviewAudioDeviceWatcher.h"
#include "audio/QtPreviewSfxRuntime.h"
#include "core/chart/parser/SimaiParser.h"
#include "app/services/ShortcutRegistry.h"
#include "app/runtime/shell/WindowParityMetrics.h"
#include "app/quick_shell/QuickShellPreviewCompositeSurface.h"
#include "core/chart/ChartAssetPaths.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "core/video/PreviewInteractionConfig.h"
#include "preview/runtime/PreviewRuntime.h"
#include "preview/stage_media/PreviewStageMediaHost.h"
#include "core/scene/PreviewProgressStatsCache.h"
#include "core/chart/transform/ChartBatchTransform.h"
#include "core/chart/transform/ChartNormalization.h"
#include "timeline/view/State.h"
#include "app/services/ExportPagePort.h"
#include "app/services/JobProgressService.h"
#include "app/services/UiRequestService.h"
#include "app/runtime/latency/LatencySandboxController.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriPanelEntries.h"
#include "core/analysis/MuriStaticChecker.h"

#include <QtCore>

#include <algorithm>
#include <functional>

using namespace miacode::runtime::shared;

namespace {

void appendPreviewFramePacingDiagLog(const QString& action, const QString& payload = QString())
{
    if (!miacode::debug_options::previewFramePacingDiagnosticsEnabled()) {
        return;
    }
    QString text = QStringLiteral("action=%1").arg(action);
    if (!payload.trimmed().isEmpty()) {
        text += QStringLiteral(" ") + payload.trimmed();
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("preview/frame_pacing"),
        text,
        true
    );
}

}  // namespace

Session::Session(miacode::ApplicationServices& services, QObject* parent)
    : QObject(parent)
    , applicationServices_(services)
{
    editorSyncController_ = &applicationServices_.editorSync();
    connect(editorSyncController_, &miacode::EditorSyncController::editorContextChanged,
            this, &Session::refreshEditorAuthoringContext);
    connect(editorSyncController_, &miacode::EditorSyncController::caretLocationPublished,
            this, &Session::onEditorCaretLocationPublished);
    connect(editorSyncController_, &miacode::EditorSyncController::pointerInteractionStarted,
            this, &Session::handleEditorPointerInteraction);
    connect(editorSyncController_, &miacode::EditorSyncController::touchPadControlHoldChanged,
            this, &Session::setTouchPadAuthoringCtrlHold);
    connect(editorSyncController_, &miacode::EditorSyncController::touchPadPreviewAnchorPublished,
            this, &Session::applyTouchPadAuthoringPreviewAnchor);
    connect(editorSyncController_, &miacode::EditorSyncController::previewSeekPublished,
            this, &Session::seekPreviewToEditorLocation);
    connect(editorSyncController_, &miacode::EditorSyncController::selectionRangeExportRequested,
            this, &Session::requestSelectionRangeExport);
    connect(editorSyncController_, &miacode::EditorSyncController::selectionRangeGifExportRequested,
            this, &Session::requestSelectionRangeGifExport);

    // The preview appearance values live in the application assembly; this
    // window owns the live surfaces and the settings file, so it is what reacts
    // when one of them moves. Restore paths write through
    // PreviewAppearanceState::values() instead, which stays silent — reloading
    // a document must not look like a user edit and must not rewrite settings.
    miacode::PreviewAppearanceState& previewAppearance =
        applicationServices_.previewAppearance();
    connect(&previewAppearance, &miacode::PreviewAppearanceState::skinChanged,
            this, &Session::onPreviewAppearanceSkinChanged);
    connect(&previewAppearance, &miacode::PreviewAppearanceState::judgeEffectStyleChanged,
            this, &Session::onPreviewAppearanceJudgeEffectStyleChanged);
    connect(&previewAppearance, &miacode::PreviewAppearanceState::introSoundChanged,
            this, &Session::onPreviewAppearanceIntroSoundChanged);

    QElapsedTimer startupStageTimer;
    startupStageTimer.start();
    qint64 startupLastMs = 0;
    const auto logStartupStage = [&](const QString& stageName) {
        const qint64 nowMs = startupStageTimer.elapsed();
        const qint64 deltaMs = nowMs - startupLastMs;
        startupLastMs = nowMs;
        appendStartupTimingStage(QString("runtime/%1").arg(stageName), nowMs, deltaMs);
    };
    configureRuntimeDebugOutput();
    logStartupStage("configure_runtime_debug_output");
    quickShellStartupStageMediaLoadDeferred_ = true;

    editor_ = std::make_unique<miacode::runtime::EditorHost>(*this, ui_, state_);
    documents_ = std::make_unique<miacode::runtime::DocumentSessionHost>(*this, ui_, state_);
    mediaJobs_ = std::make_unique<miacode::runtime::MediaJobsHost>(*this, ui_, state_);
    videoExport_ = std::make_unique<miacode::runtime::VideoExportHost>(*this, ui_, state_);
    // The export page reaches the engine through the assembly's slot, never
    // through this window's member. Cleared at the top of ~Session so the
    // page cannot call into a half-destroyed section.
    applicationServices_.setExportEngine(videoExport_.get());

    // Relay the window's push notifications into the assembly so the QML models
    // can subscribe without holding a Session&. Nothing waits on a result
    // here, so a relay changes nothing about the contract — unlike the handler
    // hooks on DocumentBridge, which need an answer back.
    {
        miacode::ShellNotifications& notify = applicationServices_.shellNotifications();
        connect(this, &Session::presentationChanged,
                &notify, &miacode::ShellNotifications::presentationChanged);
        connect(this, &Session::previewPlayheadChanged,
                &notify, &miacode::ShellNotifications::previewPlayheadChanged);
        connect(this, &Session::previewSkinDirectoryChanged,
                &notify, &miacode::ShellNotifications::previewSkinDirectoryChanged);
        connect(this, &Session::documentReplaced,
                &notify, &miacode::ShellNotifications::documentReplaced);
        connect(this, &Session::editorPreferencesChanged,
                &notify, &miacode::ShellNotifications::editorPreferencesChanged);
        connect(this, &Session::muriPromptPreferenceChanged,
                &notify, &miacode::ShellNotifications::muriPromptPreferenceChanged);
        connect(this, &Session::videoExportWorkerRunningChanged,
                &notify, &miacode::ShellNotifications::videoExportWorkerRunningChanged);
        connect(this, &Session::normalizeWholeChartRequested,
                &notify, &miacode::ShellNotifications::normalizeWholeChartRequested);
        connect(this, &Session::mediaToolsRequested,
                &notify, &miacode::ShellNotifications::mediaToolsRequested);
        connect(this, &Session::preferencesRequested,
                &notify, &miacode::ShellNotifications::preferencesRequested);
        connect(this, &Session::coverExportRequested,
                &notify, &miacode::ShellNotifications::coverExportRequested);
        connect(this, &Session::selectionRangeExportPageRequested,
                &notify, &miacode::ShellNotifications::selectionRangeExportPageRequested);
    }
    settings_ = std::make_unique<miacode::runtime::SettingsHost>(*this, ui_, state_);
    stageMedia_ = std::make_unique<miacode::runtime::StageMediaHost>(*this, ui_, state_);
    validation_ = std::make_unique<miacode::runtime::ValidationHost>(*this, ui_, state_);
    shell_ = std::make_unique<miacode::runtime::ShellHost>(*this);
    const quint64 sessionGeneration = miacode::nextSessionGeneration();
    playback_ = std::make_unique<miacode::runtime::PlaybackCoordinator>(
        *this, applicationServices_, ui_, state_, runtimeContext_.playback, *this, *validation_,
        *documents_, *this, sessionGeneration);
    playbackPreviewSurface_ =
        std::make_unique<miacode::runtime::PlaybackPreviewSurfaceAdapter>(*playback_);
    playbackTimelineSurface_ =
        std::make_unique<miacode::runtime::PlaybackTimelineSurfaceAdapter>(*playback_);
    timelineHost_ = std::make_unique<miacode::runtime::TimelineHost>(
        *playbackTimelineSurface_, sessionGeneration);
    previewHost_ = std::make_unique<miacode::runtime::PreviewHost>(
        *playbackPreviewSurface_, *playback_, *playback_);
    const quint64 initialWorkspaceRevision = applicationServices_.workspace().snapshot().revision;
    playback_->setDocumentRevision(initialWorkspaceRevision);
    timelineHost_->setDocumentRevision(initialWorkspaceRevision);
    applicationServices_.setPlaybackControl(playback_.get());
    applicationServices_.setPlaybackStateAuthority(playback_.get());
    connect(&applicationServices_.workspace(), &miacode::ChartWorkspace::changed,
            this, [this](quint64 revision) {
                documents_->syncRuntimeFromWorkspace();
                playback_->setDocumentRevision(revision);
                timelineHost_->setDocumentRevision(revision);
            });
    // unique_ptr owns it; pass no QObject parent to avoid double-delete.
    latencySandboxController_ = std::make_unique<miacode::latency::LatencySandboxController>(this, nullptr);
    applicationServices_.setEditorPageRouter(documents_.get());
    applicationServices_.setMediaToolsEngine(mediaJobs_.get());
    applicationServices_.setLatencyEngine(latencySandboxController_.get());
    applicationServices_.setTimelineSurface(timelineHost_.get());
    applicationServices_.setPreviewSurface(previewHost_.get());
    applicationServices_.setPreferencesStore(settings_.get());
    applicationServices_.setDocumentBridge(documents_.get());
    logStartupStage("sections_ready");

    previewWarmupPool_ = new QThreadPool(this);
    previewWarmupPool_->setObjectName(QStringLiteral("PreviewWarmupPool"));
    previewWarmupPool_->setMaxThreadCount(2);
    previewWarmupPool_->setExpiryTimeout(-1);
    logStartupStage("preview_warmup_pool_ready");

    updateWindowTitle();

    ui_.uiRequests_ = &applicationServices_.uiRequests();
    ui_.jobProgress_ = &applicationServices_.jobProgress();
    connect(ui_.jobProgress_, &miacode::JobProgressService::cancellationRequested,
            this, [this](quint64 token) {
                if (videoExport_ != nullptr && token == videoExportJobToken_
                    && videoExportJobToken_ != 0) {
                    videoExport_->cancelVideoExportWorker();
                }
            });
    if (const auto& createExportPage = applicationServices_.exportPageFactory()) {
        ui_.qmlExportSession_ = createExportPage(this);
    }
    logStartupStage("runtime_pages_ready");

    scene_ = new PreviewRuntime(this);
    connect(scene_, &PreviewRuntime::touchPadAuthoringClicked, this, [this](const QString& pad, QChar separator) {
        if (editorSyncController_ != nullptr) {
            editorSyncController_->requestTouchPadAuthoring(pad, separator);
        }
    });
    logStartupStage("preview_canvas_created");
    applyEffectivePreviewOutlineVariantToCanvas();
    applyPreviewSkinDirectoryToSurfaces();
    updatePreviewStageMediaPresentationMode(false);
    if (previewUsesStageMediaHostRoute()) {
        ensurePreviewStageMediaRouteInitialized();
    }
    logStartupStage("preview_skin_async_dispatched");

    previewSfxRuntime_ = new QtPreviewSfxRuntime(this);
    connect(previewSfxRuntime_,
            &QtPreviewSfxRuntime::commandCompleted,
            this,
            [this](const QtPreviewSfxRuntime::Completion& completion) {
                using namespace miacode::preview_audio;
                if (completion.kind != CommandKind::ReloadAssets
                    || completion.identity.sequence != state_.previewSfxRuntimePreparationSequence_
                    || !acceptsAssetCompletion(
                        state_.previewSfxRuntimePreparationAssetGeneration_, completion)) {
                    return;
                }
                state_.previewSfxRuntimePrepared_ = completion.success
                    && previewSfxRuntime_ != nullptr
                    && previewSfxRuntime_->audioEngineInitialized();
                state_.previewSfxRuntimePreparationAssetGeneration_ = 0;
                state_.previewSfxRuntimePreparationSequence_ = 0;
            });
    connect(previewSfxRuntime_,
            &QtPreviewSfxRuntime::previewPrepared,
            this,
            [this](const QtPreviewSfxRuntime::Completion& completion) {
                if (playback_ != nullptr) {
                    playback_->handlePreviewAudioPrepared(completion);
                }
            });
    connect(previewSfxRuntime_,
            &QtPreviewSfxRuntime::previewPlaybackStarted,
            this,
            [this](const QtPreviewSfxRuntime::Completion& completion) {
                if (playback_ != nullptr) {
                    playback_->handlePreviewAudioPlaybackStarted(completion);
                }
            });
    connect(previewSfxRuntime_,
            &QtPreviewSfxRuntime::retainedPlaybackCompleted,
            this,
            [this](const QtPreviewSfxRuntime::Completion& completion) {
                if (playback_ != nullptr) {
                    playback_->handlePreviewRetainedPlaybackCompleted(completion);
                }
            });
    connect(previewSfxRuntime_,
            &QtPreviewSfxRuntime::previewPlaybackPaused,
            this,
            [this](const QtPreviewSfxRuntime::Completion& completion) {
                if (playback_ != nullptr) {
                    playback_->handlePreviewRetainedPlaybackCompleted(completion);
                }
            });
    logStartupStage("preview_sfx_runtime_created");
    previewAudioDeviceWatcher_ = new PreviewAudioDeviceWatcher(this);
    previewAudioDeviceWatcher_->setDirectCutoffHandler(
        [runtime = previewSfxRuntime_](PreviewAudioDeviceWatcher::Change) {
            return runtime != nullptr
                ? runtime->requestDeviceChangeCutoff()
                : miacode::preview_audio::PreviewAudioDeviceCutoff{};
        });
    connect(previewSfxRuntime_,
            &QtPreviewSfxRuntime::commandCompleted,
            this,
            [this](const QtPreviewSfxRuntime::Completion&) {
                if (previewAudioDeviceWatcher_ != nullptr && previewSfxRuntime_ != nullptr) {
                    previewAudioDeviceWatcher_->setOutputRoutingPolicy(
                        state_.audioOutputDeviceIdPreference_,
                        previewSfxRuntime_->activeOutputDeviceId());
                }
            });
    connect(previewAudioDeviceWatcher_,
            &PreviewAudioDeviceWatcher::deviceCutoffRequested,
            this,
            [this](const PreviewAudioDeviceWatcher::DeviceCutoff& cutoff) {
                if (playback_ != nullptr) {
                    playback_->applyPreviewAudioDeviceCutoff(cutoff);
                }
            });
    connect(previewAudioDeviceWatcher_,
            &PreviewAudioDeviceWatcher::outputRouteInvalidated,
            this,
            [this](const PreviewAudioDeviceWatcher::DeviceCutoff& cutoff) {
                if (playback_ != nullptr) {
                    playback_->applyPreviewAudioDeviceCutoff(cutoff);
                }
            });
    connect(previewAudioDeviceWatcher_,
            &PreviewAudioDeviceWatcher::outputDevicesChanged,
            this,
            [&notifications = services.shellNotifications()]() {
                emit notifications.audioOutputDevicesChanged();
            });
    logStartupStage("preview_audio_device_watcher_created");
    connect(scene_, &PreviewRuntime::visibleHostRefreshRateChanged, this,
            &Session::refreshPreviewFrameRateTimers, Qt::QueuedConnection);
    connect(&services.shellNotifications(), &miacode::ShellNotifications::presentationChanged,
            this, [this] {
                if (playback_ != nullptr) playback_->refreshWindowPresentationRequests();
            });
#ifdef Q_OS_MACOS
    connect(scene_, &PreviewRuntime::framePreparing, this, [this] {
        playback_->onPreviewCanvasFramePreparing();
    });
#endif
    connect(scene_, &PreviewRuntime::framePresented, this, [this]() {
        playback_->handlePreviewStartupCanvasPresented();
        if (!playing_) {
            return;
        }
        if (previewCanvasUsesFrameSwappedPacing()) {
            const bool matchedRequest = qtPreviewAwaitingFrameSwap_;
            const qint64 nowNs = qtPreviewWatchdogElapsed_.nsecsElapsed();
            const qint64 nowMs = qtPreviewWatchdogElapsed_.elapsed();
            const qint64 waitNs =
                matchedRequest && qtPreviewAwaitingFrameSwapSinceNs_ >= 0
                    ? qMax<qint64>(0, nowNs - qtPreviewAwaitingFrameSwapSinceNs_)
                    : 0;
            qtPreviewDisplayRefreshFramePresentSeq_ += 1;
            if (scene_ != nullptr) {
                scene_->noteDisplayRefreshFramePresentation(waitNs, matchedRequest);
            }
            if (miacode::debug_options::previewFramePacingDiagnosticsEnabled()) {
                const qint64 sampleMs = miacode::debug_options::previewFramePacingDiagnosticSampleMs();
                if (!matchedRequest
                    || qtPreviewFramePacingDiagLastPresentLogMs_ < 0
                    || nowMs - qtPreviewFramePacingDiagLastPresentLogMs_ >= sampleMs) {
                    qtPreviewFramePacingDiagLastPresentLogMs_ = nowMs;
                    appendPreviewFramePacingDiagLog(
                        matchedRequest ? QStringLiteral("display_present") : QStringLiteral("display_orphan_present"),
                        QStringLiteral("request_seq=%1 present_seq=%2 wait_ms=%3 queued=%4")
                            .arg(qtPreviewDisplayRefreshFrameRequestSeq_)
                            .arg(qtPreviewDisplayRefreshFramePresentSeq_)
                            .arg(static_cast<double>(waitNs) / 1000000.0, 0, 'f', 3)
                            .arg(qtPreviewDisplayRefreshTickQueued_ ? 1 : 0)
                    );
                }
            }
            if (!matchedRequest) {
                return;
            }
            qtPreviewAwaitingFrameSwap_ = false;
            qtPreviewAwaitingFrameSwapSinceMs_ = -1;
            qtPreviewAwaitingFrameSwapSinceNs_ = -1;
            qtPreviewDisplayRefreshConsecutiveWatchdogs_ = 0;
            if (qtPreviewDisplayRefreshTickQueued_) {
                return;
            }
            qtPreviewDisplayRefreshTickQueued_ = true;
            if (scene_ != nullptr) {
                scene_->noteDisplayRefreshQueuedTick();
            }
            qtPreviewDisplayRefreshTickQueued_ = false;
            if (playing_
                && previewCanvasUsesFrameSwappedPacing()
                && !qtPreviewAwaitingFrameSwap_) {
                onQtPreviewTick();
            }
            return;
        }
        const bool matchedRequest = qtPreviewFixedAwaitingFrame_;
        const qint64 nowNs = qtPreviewWatchdogElapsed_.nsecsElapsed();
        const qint64 nowMs = qtPreviewWatchdogElapsed_.elapsed();
        const qint64 waitNs =
            matchedRequest && qtPreviewFixedAwaitingFrameSinceNs_ >= 0
                ? qMax<qint64>(0, nowNs - qtPreviewFixedAwaitingFrameSinceNs_)
                : 0;
        qtPreviewFixedGateFramePresentSeq_ += 1;
        if (miacode::debug_options::previewFramePacingDiagnosticsEnabled()) {
            const qint64 sampleMs = miacode::debug_options::previewFramePacingDiagnosticSampleMs();
            if (!matchedRequest
                || qtPreviewFramePacingDiagLastPresentLogMs_ < 0
                || nowMs - qtPreviewFramePacingDiagLastPresentLogMs_ >= sampleMs) {
                qtPreviewFramePacingDiagLastPresentLogMs_ = nowMs;
                appendPreviewFramePacingDiagLog(
                    matchedRequest
                        ? QStringLiteral("fixed_gate_present")
                        : QStringLiteral("fixed_gate_orphan_present"),
                    QStringLiteral("request_seq=%1 present_seq=%2 wait_ms=%3 queued=%4")
                        .arg(qtPreviewFixedGateFrameRequestSeq_)
                        .arg(qtPreviewFixedGateFramePresentSeq_)
                        .arg(static_cast<double>(waitNs) / 1000000.0, 0, 'f', 3)
                        .arg(qtPreviewFixedFrameTickQueued_ ? 1 : 0)
                );
            }
        }
        if (!matchedRequest || playback_->previewCanvasUsesFramePreparationPacing()) {
            return;
        }
        qtPreviewFixedAwaitingFrame_ = false;
        qtPreviewFixedAwaitingFrameSinceMs_ = -1;
        qtPreviewFixedAwaitingFrameSinceNs_ = -1;
        if (qtPreviewFixedFrameTickQueued_) {
            return;
        }
        qtPreviewFixedFrameTickQueued_ = true;
        qtPreviewFixedFrameTickQueued_ = false;
        advanceFixedIntervalGateAfterPresent();
    });
    logStartupStage("preview_runtime_ready");

    state_.timeline_.stateBridge_ = new miacode::timeline::view::State(this, editorFont());
    state_.timeline_.stateBridge_->setShowSlideTracks(true);
    state_.timeline_.stateBridge_->setSkinDirectory(resolvePreviewSkinDir());
    state_.timeline_.stateBridge_->setViewportLockEnabled(previewViewportLockEnabled_);
    state_.timeline_.stateBridge_->setFollowProgressEnabled(previewProgressFollowEnabled_);
    state_.timeline_.stateBridge_->setTimelineSyncEnabled(state_.timeline_.timelineSyncEnabled_);
    state_.timeline_.stateBridge_->setZoomWheelShortcuts(
        {miacode::ui::ShortcutRegistry::instance().shortcutText(
            QStringLiteral("timeline.zoom_in"),
            QStringLiteral("Ctrl+WheelUp"))},
        {miacode::ui::ShortcutRegistry::instance().shortcutText(
            QStringLiteral("timeline.zoom_out"),
            QStringLiteral("Ctrl+WheelDown"))});
    connect(state_.timeline_.stateBridge_,
            &miacode::timeline::view::State::renderCadenceTick,
            this,
            &Session::onTimelineRenderCadenceTick);
    connect(state_.timeline_.stateBridge_, &miacode::timeline::view::State::zoomScaleChanged, this, [this](double) {
        savePortableState();
    });
    connect(state_.timeline_.stateBridge_, &miacode::timeline::view::State::waveformBrightnessChanged, this, [this](double) {
        savePortableState();
    });
    connect(state_.timeline_.stateBridge_, &miacode::timeline::view::State::measureLineBrightnessChanged, this, [this](double) {
        savePortableState();
    });
    logStartupStage("timeline_ready");

    finishFrameBootstrap(logStartupStage);
}

miacode::latency::LatencySandboxController* Session::latencySandboxController() const
{
    return latencySandboxController_.get();
}
