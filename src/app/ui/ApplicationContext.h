#pragma once

#include "app/ui/document/CommandService.h"
#include "app/ui/document/DocumentModel.h"
#include "app/ui/document/AnalysisModel.h"
#include "app/ui/layout/PageHost.h"
#include "app/ui/editor/EditorController.h"
#include "app/ui/editor/VisualChartEditorController.h"
#include "app/ui/chrome/ShortcutModel.h"
#include "app/ui/preview/PreviewModel.h"
#include "app/ui/shell/ShellLifecycle.h"
#include "app/ui/timeline/TimelineModel.h"
#include "app/ui/chrome/PlatformChrome.h"
#include "app/ui/layout/WorkbenchSettings.h"
#include "app/ui/media/MediaToolsModel.h"
#include "app/ui/preferences/PreferencesModel.h"
#include "app/ui/preferences/AppBackgroundModel.h"
#include "app/ui/preview/AudioSettingsModel.h"
#include "app/ui/preview/PreviewSettingsModel.h"
#include "app/ui/latency/LatencyModel.h"
#include "app/ui/pet/PetOverlayController.h"
#include "app/ui/net/NetModel.h"
#include "app/ui/net/NetUploadModel.h"
#include "app/services/ApplicationServices.h"
#include "app/services/ImageResourceModel.h"

#include <QObject>

// Root contract injected into MiaCode.UI. Every visual component reaches the
// application through these cohesive service objects.
namespace miacode::ui {

class ApplicationContext final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject* document READ document CONSTANT)
    Q_PROPERTY(QObject* analysis READ analysis CONSTANT)
    Q_PROPERTY(QObject* preferences READ preferences CONSTANT)
    Q_PROPERTY(QObject* appBackground READ appBackground CONSTANT)
    Q_PROPERTY(QObject* preview READ preview CONSTANT)
    Q_PROPERTY(QObject* commands READ commands CONSTANT)
    // Root-window close contract; the polling shell controller it replaced
    // is gone, so this is deliberately small.
    Q_PROPERTY(QObject* shell READ shell CONSTANT)
    Q_PROPERTY(QObject* timeline READ timeline CONSTANT)
    Q_PROPERTY(QObject* pages READ pages CONSTANT)
    Q_PROPERTY(QObject* editor READ editor CONSTANT)
    Q_PROPERTY(QObject* visualChartEditor READ visualChartEditor CONSTANT)
    Q_PROPERTY(QObject* editorSync READ editorSync CONSTANT)
    Q_PROPERTY(QObject* shortcuts READ shortcuts CONSTANT)
    Q_PROPERTY(QObject* windowChrome READ windowChrome CONSTANT)
    Q_PROPERTY(QObject* detachedPreviewWindowChrome READ detachedPreviewWindowChrome CONSTANT)
    Q_PROPERTY(QObject* chartDropBridge READ chartDropBridge NOTIFY chartDropBridgeChanged)
    Q_PROPERTY(QObject* platform READ platform CONSTANT)
    // Shared Widgets-free UI boundary, hosted once by MainView.qml.
    Q_PROPERTY(QObject* uiRequests READ uiRequests CONSTANT)
    Q_PROPERTY(QObject* jobProgress READ jobProgress CONSTANT)
    Q_PROPERTY(QObject* imageResources READ imageResources CONSTANT)
    Q_PROPERTY(QObject* mediaTools READ mediaTools CONSTANT)
    Q_PROPERTY(QObject* preferencesModel READ preferencesModel CONSTANT)
    Q_PROPERTY(QObject* audioSettings READ audioSettings CONSTANT)
    Q_PROPERTY(QObject* previewSettings READ previewSettings CONSTANT)
    Q_PROPERTY(QObject* latency READ latency CONSTANT)
    Q_PROPERTY(QObject* pet READ pet CONSTANT)
    Q_PROPERTY(QObject* update READ update CONSTANT)
    Q_PROPERTY(QObject* net READ net CONSTANT)
    Q_PROPERTY(QObject* netUpload READ netUpload CONSTANT)

public:
    explicit ApplicationContext(miacode::ApplicationServices& services,
                                   QObject* parent = nullptr);

    QObject* document();
    QObject* analysis();
    QObject* preferences();
    QObject* appBackground();
    QObject* preview();
    QObject* commands();
    QObject* shell();
    QObject* timeline();
    QObject* pages();
    QObject* editor();
    QObject* visualChartEditor() { return &visualChartEditor_; }
    QObject* editorSync();
    QObject* shortcuts();
    QObject* windowChrome() const;
    QObject* detachedPreviewWindowChrome() const;
    QObject* chartDropBridge() const;
    QObject* platform();
    QObject* uiRequests();
    QObject* jobProgress();
    QObject* imageResources();
    QObject* mediaTools();
    QObject* preferencesModel();
    QObject* audioSettings();
    QObject* previewSettings();
    QObject* latency();
    QObject* pet();
    QObject* update();
    QObject* net();
    QObject* netUpload() { return &netUpload_; }
    void setWindowChrome(QObject* chrome);
    void setDetachedPreviewWindowChrome(QObject* chrome);
    void setChartDropBridge(QObject* bridge);

signals:
    void chartDropBridgeChanged();

private:
    miacode::ApplicationServices& services_;
    ImageResourceModel imageResources_;
    WorkbenchSettings preferences_;
    miacode::ui::AppBackgroundModel appBackground_;
    DocumentModel document_;
    AnalysisModel analysis_;
    PreviewModel preview_;
    miacode::ui::TimelineModel timeline_;
    CommandService commands_;
    PageHost pages_;
    miacode::ui::EditorController editor_;
    VisualChartEditorController visualChartEditor_;
    miacode::ui::ShortcutModel shortcuts_;
    PlatformChrome platform_;
    miacode::ui::MediaToolsModel mediaTools_;
    miacode::ui::PreferencesModel preferencesModel_;
    miacode::ui::AudioSettingsModel audioSettings_;
    miacode::ui::PreviewSettingsModel previewSettings_;
    miacode::ui::LatencyModel latency_;
    miacode::ui::PetOverlayController pet_;
    NetModel net_;
    NetUploadModel netUpload_;
    miacode::ui::ShellLifecycle lifecycle_;
    QObject* windowChrome_ = nullptr;
    QObject* detachedPreviewWindowChrome_ = nullptr;
    QObject* chartDropBridge_ = nullptr;
};
} // namespace miacode::ui
