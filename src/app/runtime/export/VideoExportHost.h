#pragma once

#include "common/LocalizedText.h"

#include "app/runtime/Session.h"

#include "app/services/ExportEngine.h"

class QThread;

namespace miacode::runtime {

class VideoExportHost final : public miacode::ExportEngine {
public:
    // The batch types are the interface's; these aliases keep the ~20 existing
    // widget-side call sites spelled as they were.
    using BatchExportResult = miacode::ExportEngine::BatchResult;
    using BatchExportCallbacks = miacode::ExportEngine::BatchCallbacks;

    VideoExportHost(Session& session, RuntimeContext::Ui& ui, RuntimeContext::State& state);
    ~VideoExportHost() override;
    void launchSelectionGifExport(int difficultyId, double startSecond, double endSecond);

    // ---- miacode::ExportEngine ----
    VideoExportTask buildSeedTask(int difficultyId) override;
    std::optional<VideoExportTask> tryBuildCachedSeedTask(int difficultyId) override;
    void requestSeedTask(int difficultyId, QObject* context,
                         std::function<bool()> isCurrent, SeedTaskCallback callback) override;
    void applySharedTaskSettings(const VideoExportTask& task) override;
    bool startAudition(int difficultyId, const VideoExportTask& visualTask) override;
    void clearAudition() override;
    void stopAudition() override;
    void setAuditionClockCountEnabled(int difficultyId, bool enabled) override;
    bool launchVideoExport(const VideoExportTask& requestedTask, int difficultyId,
                           QString* errorMessage) override;
    bool launchBatchExport(const VideoExportTask& templateTask,
                           const QStringList& chartDirectories,
                           const QList<int>& selectedDifficultyIds,
                           const QString& outputDirectory,
                           BatchResult* result,
                           const BatchCallbacks& callbacks,
                           QString* errorMessage) override;
    void cancelVideoExport() override;
    QList<int> difficultyIds() const override;
    QString difficultyChartText(int difficultyId) const override;
    int lastOpenedDifficultyId() const override;
    MuriRenderOptions muriRenderOptions() const override;
    double currentAudioClockSecond() const override;
    void refreshIntroState() override;
    void setIntroAuditionPlaying(bool playing) override;
    bool introAuditionPlaying() const override;
    void auditionIntroSound() override;

    void applySharedExportTaskSettings(const VideoExportTask& task);
    // The three dialog entry slots take an explicit difficulty id; the
    // default 0 resolves to the active difficulty (the pre-export-page
    // behavior, used by the menu actions). The Export hub page passes its
    // selected badge — its stack page keeps activeDifficultyId_ == 0, so an
    // explicit id is the only way to target a difficulty from there.
    void onExportPreviewVideo(int difficultyId = 0);
    // Batch export is inherently multi-difficulty; the explicit id only
    // seeds the dialog's default difficulty token.
    void onBatchExportPreviewVideo(int difficultyId = 0);
    void onPackAsZip();
    // Continuation of onPackAsZip once the shell has answered the save picker.
    // An empty path means the pick was cancelled.
    void packChartToZipAtPath(const QString& chartText,
                              const QString& chartPath,
                              const miacode::LocalizedText& dialogTitle,
                              const QString& pickedPath);
    // ---- QML export shell (v2) ----
    VideoExportTask buildVideoExportSeedTaskPublic(int difficultyId = 0);
    bool startQmlExportAudition(int difficultyId, const VideoExportTask& visualTask);
    void stopQmlExportAudition();
    bool launchQmlVideoExport(const VideoExportTask& requestedTask, int difficultyId, QString* errorMessage);
    bool launchQmlBatchExport(
        const VideoExportTask& templateTask,
        const QStringList& chartDirectories,
        const QList<int>& selectedDifficultyIds,
        const QString& outputDirectory,
        BatchExportResult* result,
        const BatchExportCallbacks& callbacks,
        QString* errorMessage);

    bool buildVideoExportSnapshot(
        const VideoExportTask& requestedTask,
        VideoExportSnapshot* snapshot,
        QString* errorMessage,
        int difficultyId = 0
    );
    bool buildVideoExportSnapshotForChartDirectory(
        const QString& chartDirectory,
        int difficultyId,
        const QString& difficultyToken,
        const VideoExportTask& requestedTask,
        const QString& outputDirectory,
        VideoExportSnapshot* snapshot,
        QString* errorMessage
    );
    static bool startVideoExportWorkerProcess(
        QProcess* process,
        const VideoExportSnapshot& snapshot,
        QString* errorMessage,
        bool forceDisableOffscreenPbo = false
    );
    static bool runVideoExportWorkerSync(
        const VideoExportSnapshot& snapshot,
        bool* canceledByUser,
        QString* errorMessage,
        const std::function<void(int percent, const QString& rawMessage)>& progressCallback = {},
        const std::function<bool()>& cancellationRequested = {},
        const std::function<void()>& retryingCallback = {}
    );
    bool launchVideoExportWorker(const VideoExportSnapshot& snapshot, QString* errorMessage);
    void handleVideoExportWorkerStdout();
    void handleVideoExportWorkerStderr();
    void handleVideoExportWorkerEvent(const QJsonObject& eventObject);
    void handleVideoExportWorkerProcessFinished(int exitCode, int exitStatus);
    void cancelVideoExportWorker();
    void clearVideoExportWorkerState();
    bool exportPreviewVideoFromCli(
        const Session::CliVideoExportRequest& request,
        QString* resolvedOutputPath,
        QString* errorMessage,
        QString* details = nullptr
    );

private:
    struct SeedInput;
    struct PreparedSeed;
    SeedInput captureSeedInput(int difficultyId) const;
    static PreparedSeed prepareSeed(SeedInput input);
    void publishPreparedSeed(const PreparedSeed& prepared);
    quint64 seedRequestSequence_ = 0;
    VideoExportTask buildVideoExportRenderTask() const;
    // Banner-card payload (title/artist/designer/level/difficulty/bpm/mode/jacket)
    // for the given difficulty — seeds VideoExportTask::intro so the cover
    // composer can render the card without a full snapshot.
    IntroBannerSpec buildIntroBannerSpecForDifficulty(int difficultyId) const;
    // Seed task shared by the export dialog and the direct cover export (markers
    // + muri + render settings + skin/outline + chart metadata + intro payload).
    // difficultyId 0 = active difficulty; an explicit non-active id parses
    // that difficulty's chart directly (the live timeline belongs to the
    // active one). Callers validate the difficulty/scene_ and pause
    // playback first.
    VideoExportTask buildVideoExportSeedTask(int difficultyId = 0);
    // Parse a difficulty, stamp lastTimelineParse*, and return its markers.
    QVector<TimelineNoteMarker> parseAndPublishTimelineForDifficulty(int difficultyId);
    bool liveTimelineCoversDifficulty(int difficultyId) const;
    void ensureExportTrackDuration();
    // The preview-state bracket the export page wraps around its session:
    // exportPreviewActive_ + debug-HUD suppression + chart-info HUD on begin;
    // full restore + aspect reset on end.
    void beginExportPreviewSession(const VideoExportTask& task);
    void endExportPreviewSession();
    // Pushes the seed task's per-difficulty metadata into the preview canvas'
    // chart-info HUD. Shared by beginExportPreviewSession and the batch page's
    // in-place difficulty retarget (which keeps the session open), so the two
    // can never disagree about what the HUD shows.
    void applyExportPreviewChartInfo(const VideoExportTask& task);
    // Export-page preview audition: install the badge-selected difficulty as a
    // real, playable preview source (markers + bottom-timeline + slider + SFX),
    // so the normal transport plays/seeks it even though activeDifficultyId_==0.
    // Mirrors the latency page's installSandboxScene. Teardown clears the flag
    // and invalidates the snapshot so the next difficulty switch rebuilds.
    void installExportPreviewAuditionScene(int difficultyId);
    void applyExportAuditionClockSchedule(int difficultyId);
    void teardownExportPreviewAuditionScene();
    bool runBatchExport(
        const VideoExportTask& templateTask,
        const QStringList& chartDirectories,
        const QList<int>& selectedDifficultyIds,
        const QString& outputDirectory,
        BatchExportResult* result,
        const BatchExportCallbacks& callbacks,
        QString* errorMessage);
    // Shared shell progress for the export worker.
    void reportExportProgress(int percent, const miacode::LocalizedText& label);
    void endExportProgress(const miacode::LocalizedText& completionMessage = {});
    void finishSelectionGifExport(const QString& outputPath, bool succeeded,
                                  const miacode::LocalizedText& errorMessage = {});

    Session& session_;
    RuntimeContext::Ui& ui_;
    RuntimeContext::State& state_;
    QThread* gifExportThread_ = nullptr;
    // The page's clock_count choice; scene reinstalls reapply it.
    bool auditionClockCountEnabled_ = false;
};

}  // namespace miacode::runtime
