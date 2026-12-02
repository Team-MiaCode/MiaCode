#pragma once

#include "export/video_export/VideoExportController.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class QObject;

namespace miacode {

class ExportEngine
{
public:
    // Outcome of one batch run. `canceled` means the user stopped it, which is
    // not a failure — the successes before the stop still stand.
    struct BatchResult {
        bool canceled = false;
        int successCount = 0;
        QStringList failedCharts;
        QStringList exportedFiles;
    };

    // Batch runs synchronously on the UI thread, so it reports and asks about
    // cancellation through the caller rather than returning at the end.
    struct BatchCallbacks {
        std::function<void(int percent, const QString& label)> progressChanged;
        std::function<bool()> cancellationRequested;
        std::function<void()> retrying;
    };

    virtual ~ExportEngine() = default;

    // The export task a difficulty starts from: markers, muri, render settings,
    // skin/outline, chart metadata and the intro payload. difficultyId 0 means
    // the active difficulty.
    virtual VideoExportTask buildSeedTask(int difficultyId) = 0;
    virtual std::optional<VideoExportTask> tryBuildCachedSeedTask(int difficultyId)
    {
        Q_UNUSED(difficultyId);
        return std::nullopt;
    }
    // Check isCurrent on the GUI thread before publishing shared preview state.
    // Complete while context lives; nullopt marks a stale workspace snapshot.
    using SeedTaskCallback = std::function<void(std::optional<VideoExportTask>)>;
    virtual void requestSeedTask(int difficultyId, QObject* context,
                                 std::function<bool()> isCurrent, SeedTaskCallback callback)
    {
        Q_UNUSED(context);
        if (isCurrent()) {
            callback(buildSeedTask(difficultyId));
        }
    }


    // Push the page's live edits onto the on-screen preview so what the user is
    // watching matches what the export will render.
    virtual void applySharedTaskSettings(const VideoExportTask& task) = 0;

    // Install the badge-selected difficulty as a real, playable preview source,
    // so the normal transport plays it even when it is not the active
    // difficulty. Returns false when it could not be installed.
    virtual bool startAudition(int difficultyId, const VideoExportTask& visualTask) = 0;
    // Keep the export preview mode while presenting an empty difficulty.
    virtual void clearAudition() = 0;
    virtual void stopAudition() = 0;
    // Turns the clock_count count-in of the running audition on or off without
    // reinstalling its scene.
    virtual void setAuditionClockCountEnabled(int difficultyId, bool enabled) = 0;

    // Start the single-chart export. Returns false and fills `errorMessage`
    // when the job could not be launched at all; a job that starts and later
    // fails reports through the engine's own progress path.
    virtual bool launchVideoExport(const VideoExportTask& requestedTask, int difficultyId,
                                   QString* errorMessage) = 0;

    virtual bool launchBatchExport(const VideoExportTask& templateTask,
                                   const QStringList& chartDirectories,
                                   const QList<int>& selectedDifficultyIds,
                                   const QString& outputDirectory,
                                   BatchResult* result,
                                   const BatchCallbacks& callbacks,
                                   QString* errorMessage) = 0;

    // Stops the single-chart export worker. Batch cancellation goes through
    // BatchCallbacks::cancellationRequested instead, because that run is
    // synchronous and has no worker process to signal.
    virtual void cancelVideoExport() = 0;

    // What the page needs about the document to build its difficulty list and
    // pick a default. These read the same copy the export snapshot is built
    // from, which is why they belong here rather than on ChartWorkspace — see
    // the deferred-sync hazard recorded in
    // docs/specs/ui/UI_BACKEND_SURFACE_ZH.md.
    virtual QList<int> difficultyIds() const = 0;
    virtual QString difficultyChartText(int difficultyId) const = 0;
    // Which difficulty this project was last opened on; seeds the badge.
    virtual int lastOpenedDifficultyId() const = 0;

    // The 无理 overlay options the export task is seeded from.
    virtual MuriRenderOptions muriRenderOptions() const = 0;

    // Where the live playhead is, for seeding the export range from the
    // current position.
    virtual double currentAudioClockSecond() const = 0;
    // Re-derives the negative-time intro region after an intro edit.
    virtual void refreshIntroState() = 0;
    // PV-preview audition: plays the intro up to the end of its music, then
    // returns to where it started (repeating while the page loops it).
    virtual void setIntroAuditionPlaying(bool playing) = 0;
    virtual bool introAuditionPlaying() const = 0;
    // Plays the classic intro's opening music once through the preview SFX bank.
    virtual void auditionIntroSound() {}

protected:
    ExportEngine() = default;
    ExportEngine(const ExportEngine&) = default;
    ExportEngine& operator=(const ExportEngine&) = default;
};

}  // namespace miacode
