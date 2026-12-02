#include "app/runtime/export/VideoExportHost.h"
#include "app/runtime/Shared.h"
#include "app/runtime/media/MediaJobsHost.h"
#include "app/runtime/document/DocumentSessionHost.h"
#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/runtime/shell/ShellHost.h"

#include "audio/QtPreviewSfxRuntime.h"
#include "core/chart/parser/SimaiParser.h"
#include "core/chart/ChartAssetPaths.h"
#include "core/chart/document/ChartClockCount.h"
#include "app/runtime/ContentDurationConfig.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/OperationLog.h"
#include "core/scene/PreviewSfxAssets.h"
#include "common/UiHangWatchdog.h"
#include "preview/runtime/PreviewRuntime.h"
#include "preview/stage_media/PreviewStageMediaHost.h"
#include "app/services/ExportPagePort.h"
#include "app/services/ChartBannerData.h"
#include "core/analysis/TimelineSlowRefresh.h"
#include "core/chart/model/TimelineMarkerOffset.h"
#include <QtConcurrentRun>
#include <QFutureWatcher>
#include <QPointer>
#include "app/services/AnimatedImageClipboard.h"
#include "core/analysis/MuriAnalyzer.h"
#include "export/video_export/VideoExportController.h"
#include "export/video_export/VideoExportGif.h"

#include <QtCore>
#include <QtGui>

using namespace miacode::runtime::shared;

namespace {
QString sanitizeExportFileStem(QString text, const QString& fallback = QStringLiteral("out"))
{
    text = text.trimmed();
    QString sanitized;
    sanitized.reserve(text.size());
    for (const QChar ch : text) {
        if (ch.isNull() || ch.isLowSurrogate() || ch.isHighSurrogate()) {
            continue;
        }
        if (ch.unicode() < 0x20 || QStringLiteral("<>:\"/\\|?*").contains(ch)) {
            sanitized.append(QLatin1Char('_'));
            continue;
        }
        sanitized.append(ch);
    }
    sanitized = sanitized.trimmed();
    while (!sanitized.isEmpty() && (sanitized.endsWith(QLatin1Char('.')) || sanitized.endsWith(QLatin1Char(' ')))) {
        sanitized.chop(1);
    }
    return sanitized.isEmpty() ? fallback : sanitized;
}


int difficultyIdFromCliToken(const QString& rawToken)
{
    const QString token = rawToken.trimmed().toUpper();
    if (token.isEmpty()) {
        return 0;
    }
    bool numericOk = false;
    const int numericId = token.toInt(&numericOk);
    if (numericOk && SimaiDocument::isDifficultyId(numericId)) {
        return numericId;
    }
    for (int id = 1; id <= 7; ++id) {
        if (SimaiDocument::difficultyShortName(id).compare(token, Qt::CaseInsensitive) == 0) {
            return id;
        }
        if (SimaiDocument::difficultyName(id).compare(token, Qt::CaseInsensitive) == 0) {
            return id;
        }
    }
    return 0;
}

QString resolveChartPathFromCliInput(const QString& inputPath)
{
    const QString cleaned = QDir::cleanPath(inputPath.trimmed());
    if (cleaned.isEmpty()) {
        return QString();
    }

    const QFileInfo info(cleaned);
    if (info.isFile()) {
        return info.absoluteFilePath();
    }
    if (!info.isDir()) {
        return QString();
    }

    const QDir dir(info.absoluteFilePath());
    const QStringList preferredNames{
        QStringLiteral("majdata.txt"),
        QStringLiteral("maidata.txt"),
        QStringLiteral("majdata.simai"),
        QStringLiteral("maidata.simai"),
        QStringLiteral("chart.txt"),
        QStringLiteral("chart.simai"),
    };
    for (const QString& name : preferredNames) {
        const QString candidate = dir.filePath(name);
        if (QFileInfo::exists(candidate)) {
            return QDir::cleanPath(candidate);
        }
    }

    QStringList filters;
    filters << QStringLiteral("*.simai") << QStringLiteral("*.txt");
    const QStringList files = dir.entryList(filters, QDir::Files | QDir::Readable, QDir::Name);
    if (!files.isEmpty()) {
        return QDir::cleanPath(dir.filePath(files.constFirst()));
    }
    return QString();
}

QString readTextFileWithFallbackEncoding(const QString& path, bool* usedSystemEncoding)
{
    if (usedSystemEncoding != nullptr) {
        *usedSystemEncoding = false;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }

    const QByteArray bytes = file.readAll();
    if (bytes.startsWith("\xEF\xBB\xBF")) {
        return QString::fromUtf8(bytes.mid(3));
    }

    QStringDecoder utf8Decoder(QStringConverter::Utf8);
    const QString utf8Text = utf8Decoder.decode(bytes);
    if (!utf8Decoder.hasError()) {
        return utf8Text;
    }

    if (usedSystemEncoding != nullptr) {
        *usedSystemEncoding = true;
    }
    QStringDecoder systemDecoder(QStringConverter::System);
    return systemDecoder.decode(bytes);
}

QString normalizeLanguageToken(QString token)
{
    token = token.trimmed().toLower();
    token.replace('-', '_');
    return token;
}

bool systemLanguagePrefersChinese()
{
    static const bool prefersChinese = []() {
        const QStringList uiLanguages = QLocale::system().uiLanguages();
        for (const QString& language : uiLanguages) {
            const QString token = normalizeLanguageToken(language);
            if (token.startsWith(QStringLiteral("zh"))) {
                return true;
            }
            if (token.startsWith(QStringLiteral("en"))) {
                return false;
            }
        }
        return normalizeLanguageToken(QLocale::system().name()).startsWith(QStringLiteral("zh"));
    }();
    return prefersChinese;
}

QString systemL10n(const QString& en, const QString& zh)
{
    return systemLanguagePrefersChinese() ? zh : en;
}

QString localizeExportWorkerMessageForUiLanguage(const QString& rawMessage)
{
    const QString trimmed = rawMessage.trimmed();
    if (trimmed.isEmpty()) {
        return trimmed;
    }

    static const QRegularExpression renderProgressPattern(
        QStringLiteral("^Rendering frames and encoding\\.\\.\\.\\s+(\\d+)/(\\d+)$")
    );
    const QRegularExpressionMatch renderMatch = renderProgressPattern.match(trimmed);
    if (renderMatch.hasMatch()) {
        return qtTrId("dialog.video_export.progress.rendering_count")
            .arg(renderMatch.captured(1), renderMatch.captured(2));
    }

    if (trimmed == QLatin1String("Preparing SFX track...")) {
        return qtTrId("dialog.video_export.progress.preparing_audio");
    }
    if (trimmed == QLatin1String("Starting ffmpeg...")) {
        return qtTrId("dialog.video_export.progress.starting_ffmpeg");
    }
    if (trimmed == QLatin1String("Rendering frames and encoding...")) {
        return qtTrId("dialog.video_export.progress.rendering");
    }
    if (trimmed == QLatin1String("Finalizing encoded video stream...")) {
        return qtTrId("dialog.video_export.progress.finalizing_encode");
    }
    if (trimmed == QLatin1String("Repacking MP4 for fast start...")) {
        return qtTrId("dialog.video_export.progress.repacking");
    }
    if (trimmed == QLatin1String("Collecting export summary...")) {
        return qtTrId("dialog.video_export.progress.finishing");
    }
    if (trimmed == QLatin1String("Export completed.")) {
        return qtTrId("dialog.video_export.progress.done");
    }
    return rawMessage;
}


}  // namespace

void miacode::runtime::VideoExportHost::applySharedExportTaskSettings(const VideoExportTask& task)
{
    session_.previewShowTimestamp_ = task.showTimestamp;
    session_.previewShowObjectStatsHud_ = task.showObjectStatsHud;
    session_.exportShowObjectStatsHud_ = task.showObjectStatsHud;
    session_.previewShowChartInfoHud_ = task.showChartInfoHud;
    session_.exportShowChartInfoHud_ = task.showChartInfoHud;
    session_.previewBackgroundBrightnessOuter_ = qBound(0.0, task.backgroundBrightnessOuter, 1.0);
    session_.previewBackgroundBrightnessInner_ = qBound(0.0, task.backgroundBrightnessInner, 1.0);
    session_.previewLayoutSquareScale_ = miacode::preview_video::normalizedLayoutSquareScale(task.layoutSquareScale);
    session_.previewFireworkBrightness_ = task.fireworkBrightness;
    session_.previewFireworkStyle_ = task.fireworkStyle;
    session_.previewSmoothBrightness_ = task.smoothBrightness;
    session_.previewBackgroundScaleMode_ = task.backgroundScaleMode;
    session_.previewTapFlowSpeed_ = miacode::preview_gameplay::normalizePreviewTimingFlowSpeed(task.tapFlowSpeed);
    session_.previewTouchFlowSpeed_ = miacode::preview_gameplay::normalizePreviewTimingFlowSpeed(task.touchFlowSpeed);
    session_.previewSlideEarlierSecondAndTextOnTop_ = task.slideEarlierSecondAndTextOnTop;
    session_.previewTapJudgeTextDistance_ = task.tapJudgeTextDistance;
    session_.previewJudgeEffectStyle_ = task.judgeEffectStyle;

    if (session_.exportPreviewActive_ && task.outputWidth > 0 && task.outputHeight > 0) {
        session_.setPreviewCanvasAspectRatio(
            static_cast<double>(task.outputWidth) / static_cast<double>(task.outputHeight), false);
    }
    session_.applyPreviewStageMediaRouteVisualSettings();
    if (session_.scene_ != nullptr) {
        session_.scene_->setShowTimestamp(session_.previewShowTimestamp_);
        session_.scene_->setShowObjectStatsHud(session_.previewShowObjectStatsHud_);
        // Chart info stays exclusive to the export audition; editor preview
        // state is left untouched.
        if (session_.exportPreviewActive_) {
            session_.scene_->setShowChartInfoHud(task.showChartInfoHud);
        }
        session_.scene_->setCenterDisplayMode(session_.previewCenterDisplayMode_);
        session_.scene_->setBackgroundBrightnessOuter(session_.previewBackgroundBrightnessOuter_);
        session_.scene_->setBackgroundBrightnessInner(session_.previewBackgroundBrightnessInner_);
        session_.scene_->setLayoutSquareScale(session_.previewLayoutSquareScale_);
        session_.scene_->setFireworkBrightness(session_.previewFireworkBrightness_);
        session_.scene_->setFireworkStyle(session_.previewFireworkStyle_);
        session_.scene_->setSmoothBrightness(session_.previewSmoothBrightness_);
        session_.scene_->setBackgroundScaleMode(session_.previewBackgroundScaleMode_);
        session_.scene_->setTapFlowSpeed(session_.previewTapFlowSpeed_);
        session_.scene_->setTouchFlowSpeed(session_.previewTouchFlowSpeed_);
        session_.scene_->setSlideEarlierSecondAndTextOnTop(session_.previewSlideEarlierSecondAndTextOnTop_);
        session_.scene_->setTapJudgeTextDistance(session_.previewTapJudgeTextDistance_);
        session_.scene_->setJudgeEffectStyle(session_.previewJudgeEffectStyle_);
        session_.scene_->update();
    }

    session_.savePortableState();
    emit session_.applicationServices_.shellNotifications().presentationChanged();
    // These are the values Preview Settings shows; it is open to them only if told.
    emit session_.applicationServices_.shellNotifications().previewRenderSettingsChanged();
}

VideoExportTask miacode::runtime::VideoExportHost::buildVideoExportRenderTask() const
{
    VideoExportTask task;
    task.muriRenderOptions = session_.muriRenderOptions_;
    task.staticTapOnSlideThresholdSeconds = static_cast<double>(session_.staticTapOnSlideThresholdMs_) / 1000.0;
    task.backgroundBrightnessOuter = session_.previewBackgroundBrightnessOuter_;
    task.backgroundBrightnessInner = session_.previewBackgroundBrightnessInner_;
    task.layoutSquareScale = session_.previewLayoutSquareScale_;
    task.fireworkBrightness = session_.previewFireworkBrightness_;
    task.fireworkStyle = session_.previewFireworkStyle_;
    task.smoothBrightness = session_.previewSmoothBrightness_;
    task.outlineVariant = session_.previewOutlineVariant_;
    task.backgroundScaleMode = session_.previewBackgroundScaleMode_;
    task.tapFlowSpeed = session_.previewTapFlowSpeed_;
    task.touchFlowSpeed = session_.previewTouchFlowSpeed_;
    task.slideEarlierSecondAndTextOnTop = session_.previewSlideEarlierSecondAndTextOnTop_;
    task.tapJudgeTextDistance = session_.previewTapJudgeTextDistance_;
    task.judgeEffectStyle = session_.previewJudgeEffectStyle_;
    task.showTimestamp = session_.previewShowTimestamp_;
    task.showObjectStatsHud = session_.exportShowObjectStatsHud_;
    task.showChartInfoHud = session_.exportShowChartInfoHud_;
    task.centerDisplayMode = session_.previewCenterDisplayMode_;
    return task;
}

namespace {

VideoExportTask assembleSeedTask(
    const SimaiDocument& document,
    VideoExportTask task,
    int difficultyId,
    const QString& chartPath,
    const QString& trackPath,
    const QString& skinDirectory,
    const QString& outlineImagePath,
    const QString& introSoundFileName,
    const PreviewAudioSettings& audioSettings,
    const PreviewTimingSettings& timingSettings,
    double trackDuration,
    QVector<TimelineNoteMarker> noteMarkers,
    MuriAnalysisReport muriReport)
{
    const auto previewMarkerEndSecond = [](const TimelineNoteMarker& marker) {
        double markerEnd = qMax(marker.second, marker.endSecond);
        markerEnd = qMax(markerEnd, marker.slideTraceSecond);
        markerEnd = qMax(markerEnd, marker.availableSecond);
        for (double shootSecond : marker.slideSegmentShootSeconds) {
            markerEnd = qMax(markerEnd, shootSecond);
        }
        return qMax(0.0, markerEnd);
    };
    double lastMarkerEndSecond = 0.0;
    for (const TimelineNoteMarker& marker : noteMarkers) {
        lastMarkerEndSecond = qMax(lastMarkerEndSecond, previewMarkerEndSecond(marker));
    }
    // Unified content-duration policy = max(chartEnd + tail, music).
    const double unifiedExportEndSecond = miacode::content_duration::totalContentDurationSeconds(
        lastMarkerEndSecond, trackDuration);

    task.chartPath = chartPath;
    task.trackPath = trackPath;
    // The export page reads it to offer the PV-preview intro, the cover editor
    // to offer the chart-frame PV background (same resolution as the snapshot).
    task.backgroundMediaPath = miacode::chart_assets::resolveChartVideoPath(
        chartPath, document.videoPath);
    // Seed the skin dir so the dialog's "Export Cover" chart-frame renderer can
    // load the note sprites without building a full export snapshot.
    task.skinDirectory = skinDirectory;
    task.noteMarkers = std::move(noteMarkers);
    task.muriAnalysisReport = std::move(muriReport);
    task.audioSettings = audioSettings;
    task.timingSettings = timingSettings;
    task.introSoundFileName = introSoundFileName;
    // Pair the variant with its custom-outline path (same resolver the real export
    // snapshot uses) so the cover's chart-frame ring matches the video export.
    task.outlineImagePath = outlineImagePath;
    task.contentDurationSeconds = unifiedExportEndSecond;

    const QString chartTitle = document.title;
    const QString chartDesigner = document.effectiveDesignerForSlot(difficultyId);
    QString chartDifficultyLabel;
    const SimaiDifficultyData* resolvedDifficulty = document.difficulty(difficultyId);
    if (resolvedDifficulty != nullptr) {
        const QString diffShort = SimaiDocument::difficultyShortName(difficultyId);
        const QString diffLevel = resolvedDifficulty->level.trimmed();
        if (!diffShort.isEmpty() || !diffLevel.isEmpty()) {
            chartDifficultyLabel = QStringLiteral("%1 %2")
                .arg(diffShort, diffLevel)
                .trimmed();
        }
    }
    task.chartTitle = chartTitle;
    task.chartArtist = document.artist;
    task.chartDifficultyLabel = chartDifficultyLabel;
    task.chartDesigner = chartDesigner;
    const QString exportStem = sanitizeExportFileStem(chartTitle, QStringLiteral("out"));
    const QString difficultyName = resolvedDifficulty != nullptr
        ? SimaiDocument::difficultyShortName(difficultyId).replace(':', '_')
        : QStringLiteral("chart");
    task.outputPath = QStringLiteral("%1_%2.mp4").arg(exportStem, difficultyName);
    // Seed the banner-card payload so the dialog's "Export Cover" can render the
    // difficulty card without building a full export snapshot.
    task.intro = miacode::chart_banner::forDifficulty(document, difficultyId);
    task.intro.enabled = true;
    task.intro.jacketPath = chartPath.isEmpty() ? QString()
        : miacode::chart_assets::resolveDisplayBackgroundImagePath(chartPath);
    // Seed clock_count so the dialog's "Enable clock_count (N)" checkbox shows the
    // chart's value; the checkbox then gates whether it reaches the export.
    task.clockCount = miacode::chart_clock::clockCountFromDocument(document);
    return task;
}

}  // namespace

struct miacode::runtime::VideoExportHost::SeedInput {
    SimaiDocument document;
    VideoExportTask baseTask;
    int difficultyId = 0;
    QString chartPath;
    QString trackPath;
    QString skinDirectory;
    QString outlineImagePath;
    QString introSoundFileName;
    PreviewAudioSettings audioSettings;
    PreviewTimingSettings timingSettings;
    double trackDuration = 0.0;
    bool reuseTimeline = false;
    SimaiParseResult parseResult;
    TimelinePreviewRefreshState previewState;
    MuriAnalysisReport muriReport;
};

struct miacode::runtime::VideoExportHost::PreparedSeed {
    VideoExportTask task;
    int difficultyId = 0;
    QString chartText;
    miacode::simai::SimaiTimingMetadata timingMetadata;
    SimaiParseResult parseResult;
    TimelinePreviewRefreshState previewState;
    MuriAnalysisReport muriReport;
    miacode::timeline::model::Model timeline;
    bool timelineUpdated = false;
    double trackDuration = 0.0;
};

miacode::runtime::VideoExportHost::SeedInput
miacode::runtime::VideoExportHost::captureSeedInput(int difficultyId) const
{
    SeedInput input;
    input.document = session_.applicationServices_.workspace().document();
    input.difficultyId = difficultyId > 0 ? difficultyId : session_.activeDifficultyId_;
    input.baseTask = buildVideoExportRenderTask();
    input.chartPath = session_.currentFilePath_;
    input.trackPath = session_.resolveDefaultTrackPath();
    input.skinDirectory = session_.resolvePreviewSkinDir();
    input.outlineImagePath = session_.resolvePreviewCustomOutlinePath();
    input.introSoundFileName = session_.previewIntroSoundFileName_;
    input.audioSettings = session_.previewAudioSettings_;
    input.timingSettings = session_.previewTimingSettings_;
    input.trackDuration = session_.previewTrackDurationSeconds_;
    input.reuseTimeline = liveTimelineCoversDifficulty(input.difficultyId);
    if (input.reuseTimeline) {
        input.parseResult = state_.timeline_.lastTimelineParseResult_;
        input.previewState.shiftedNoteMarkers = state_.timeline_.latestTimelineNoteMarkers_;
        input.previewState.noteMarkerSignature = state_.timeline_.latestTimelineNoteMarkerSignature_;
        input.muriReport = session_.muriAnalysisReport_;
    }
    return input;
}

miacode::runtime::VideoExportHost::PreparedSeed
miacode::runtime::VideoExportHost::prepareSeed(SeedInput input)
{
    PreparedSeed result;
    result.difficultyId = input.difficultyId;
    const auto* difficulty = input.document.difficulty(input.difficultyId);
    result.chartText = difficulty != nullptr ? difficulty->chart : QString();
    result.timingMetadata = miacode::simai::buildTimingMetadata(input.document);
    bool firstOk = false;
    const double first = miacode::timeline::offset::parsedFirstSeconds(input.document.first, &firstOk);
    const double effectiveFirst = firstOk ? first : 0.0;
    if (input.reuseTimeline) {
        result.parseResult = std::move(input.parseResult);
        result.previewState = std::move(input.previewState);
        result.muriReport = std::move(input.muriReport);
    } else {
        result.parseResult = SimaiParser::parseForTimeline(result.chartText, result.timingMetadata);
        result.previewState = buildTimelinePreviewRefreshState(result.parseResult, effectiveFirst);
        result.muriReport = MuriAnalyzer::analyze(result.previewState.shiftedNoteMarkers,
            input.baseTask.muriRenderOptions, input.baseTask.staticTapOnSlideThresholdSeconds);
        result.timeline.updateFromText(result.chartText, effectiveFirst, result.timingMetadata);
        result.timelineUpdated = true;
    }
    result.trackDuration = input.trackDuration > 0 ? input.trackDuration
        : probeAudioDurationSeconds(input.trackPath);
    result.task = assembleSeedTask(
        input.document,
        std::move(input.baseTask),
        input.difficultyId,
        input.chartPath,
        input.trackPath,
        input.skinDirectory,
        input.outlineImagePath,
        input.introSoundFileName,
        input.audioSettings,
        input.timingSettings,
        result.trackDuration,
        result.previewState.shiftedNoteMarkers,
        result.muriReport);
    return result;
}


void miacode::runtime::VideoExportHost::publishPreparedSeed(const PreparedSeed& prepared)
{
    auto& timeline = state_.timeline_;
    timeline.lastTimelineParseDifficultyId_ = prepared.difficultyId;
    timeline.lastTimelineParseChartText_ = prepared.chartText;
    timeline.lastTimelineParseTimingMetadata_ = prepared.timingMetadata;
    timeline.lastTimelineParseResult_ = prepared.parseResult;
    timeline.latestTimelineNoteMarkers_ = prepared.previewState.shiftedNoteMarkers;
    timeline.latestTimelineNoteMarkerSignature_ = prepared.previewState.noteMarkerSignature;
    timeline.latestTimelinePreviewSnapshotReady_ = true;
    if (prepared.timelineUpdated) {
        timeline.model_ = prepared.timeline;
    }
    session_.muriAnalysisReport_ = prepared.muriReport;
    session_.previewTrackDurationSeconds_ = prepared.trackDuration;
}

std::optional<VideoExportTask> miacode::runtime::VideoExportHost::tryBuildCachedSeedTask(int difficultyId)
{
    const int resolvedDifficultyId = difficultyId > 0 ? difficultyId : session_.activeDifficultyId_;
    if (!liveTimelineCoversDifficulty(resolvedDifficultyId)
        || session_.previewTrackDurationSeconds_ <= 0.0) {
        return std::nullopt;
    }
    const SimaiDocument& document = session_.applicationServices_.workspace().document();
    return assembleSeedTask(
        document,
        buildVideoExportRenderTask(),
        resolvedDifficultyId,
        session_.currentFilePath_,
        session_.resolveDefaultTrackPath(),
        session_.resolvePreviewSkinDir(),
        session_.resolvePreviewCustomOutlinePath(),
        session_.previewIntroSoundFileName_,
        session_.previewAudioSettings_,
        session_.previewTimingSettings_,
        session_.previewTrackDurationSeconds_,
        state_.timeline_.latestTimelineNoteMarkers_,
        session_.muriAnalysisReport_);
}

VideoExportTask miacode::runtime::VideoExportHost::buildVideoExportSeedTask(int difficultyId)
{
    const auto prepared = prepareSeed(captureSeedInput(difficultyId));
    publishPreparedSeed(prepared);
    return prepared.task;
}

void miacode::runtime::VideoExportHost::requestSeedTask(
    int difficultyId, QObject* context, std::function<bool()> isCurrent, SeedTaskCallback callback)
{
    const auto snapshot = session_.applicationServices_.workspace().snapshot();
    const quint64 sequence = ++seedRequestSequence_;
    auto* watcher = new QFutureWatcher<PreparedSeed>(&session_);
    const QPointer<QObject> receiver(context);
    QObject::connect(watcher, &QFutureWatcherBase::finished, &session_,
        [this, watcher, receiver, snapshot, sequence,
         isCurrent = std::move(isCurrent), callback = std::move(callback)]() mutable {
            watcher->deleteLater();
            if (receiver.isNull() || !isCurrent()) {
                return;
            }
            const auto current = session_.applicationServices_.workspace().snapshot();
            if (sequence != seedRequestSequence_ || snapshot.revision != current.revision
                || snapshot.documentOpenGeneration != current.documentOpenGeneration) {
                callback(std::nullopt);
                return;
            }
            const auto prepared = watcher->result();
            publishPreparedSeed(prepared);
            callback(prepared.task);
        });
    watcher->setFuture(QtConcurrent::run([input = captureSeedInput(difficultyId)]() mutable {
        return prepareSeed(std::move(input));
    }));
}

void miacode::runtime::VideoExportHost::beginExportPreviewSession(const VideoExportTask& task)
{
    ++session_.previewPaneRestoreGeneration_;
    // The export dialog/panel drives the (paused) on-screen preview. Force PV/BG
    // visible + the export's chosen outline variant for its lifetime so the
    // user sees the real exported look, ignoring the "暂停时显示判定区" pause-hide option.
    session_.exportPreviewActive_ = true;
    if (session_.previewStageMediaHost_ != nullptr) {
        session_.previewStageMediaHost_->setMissingMediaFallbackEnabled(true);
    }
    session_.applyEffectivePreviewOutlineVariantToCanvas();
    session_.applyPreviewStageMediaRouteVisualSettings();
    // While the export dialog/panel is up the debug HUD is replaced by
    // the optional chart info HUD — the debug numbers don't reach the
    // exported video anyway, and the user wants to see chart metadata
    // here. Suppress the debug HUD without clearing the persisted
    // showDebugInfo preference so it returns intact afterwards.
    if (session_.scene_ != nullptr) {
        session_.scene_->setSuppressDebugInfo(true);
        applyExportPreviewChartInfo(task);
    }
}

void miacode::runtime::VideoExportHost::applyExportPreviewChartInfo(const VideoExportTask& task)
{
    if (session_.scene_ == nullptr) {
        return;
    }
    // The seed task already carries the resolved chart metadata (built in
    // buildVideoExportSeedTask).
    session_.scene_->setChartInfo(
        task.chartTitle, task.chartArtist, task.chartDifficultyLabel, task.chartDesigner);
    session_.scene_->setShowChartInfoHud(session_.previewShowChartInfoHud_);
}

void miacode::runtime::VideoExportHost::endExportPreviewSession()
{
    // Release export-owned playback before restoring the editor appearance.
    teardownExportPreviewAuditionScene();
    if (session_.scene_ != nullptr) {
        session_.scene_->setSuppressDebugInfo(false);
        session_.scene_->setShowChartInfoHud(false);
        session_.scene_->setChartInfo(QString(), QString(), QString(), QString());
    }
    // Restore normal paused-preview behaviour — the pause-hide option applies again.
    session_.exportPreviewActive_ = false;
    if (session_.previewStageMediaHost_ != nullptr) {
        session_.previewStageMediaHost_->setMissingMediaFallbackEnabled(false);
    }
    session_.applyEffectivePreviewOutlineVariantToCanvas();
    session_.applyPreviewStageMediaRouteVisualSettings();
    session_.setPreviewCanvasAspectRatio(1.0, false);
    session_.restoreSquareAfterVideoExport_ = false;
}

// Opens the pure-QML export centre on its single-export tab. Extensions reach
// this through "export.video.start" / "export/startVideoExport"; there is no
// modal export dialog behind it any more.
void miacode::runtime::VideoExportHost::onExportPreviewVideo(int difficultyId)
{
    MC_OP("miacode::runtime::VideoExportHost::onExportPreviewVideo");
    // Tab is chosen before enter() queues the first seed, which reads
    // activeTab_ when the audition starts.
    if (session_.qmlExportSession_ != nullptr) {
        session_.qmlExportSession_->setActiveTab(QStringLiteral("export"));
    }
    if (session_.documents_ == nullptr || !session_.documents_->switchToExportField()) {
        _mc_op_.fail(QStringLiteral("export field unavailable"));
        return;
    }
    // enter() queues seed one tick later and reads selectedDifficultyId_ then.
    // Set the requested id now so that tick is the only parse.
    if (!SimaiDocument::isDifficultyId(difficultyId)) {
        return;
    }
    if (session_.qmlExportSession_ != nullptr) {
        session_.qmlExportSession_->selectDifficulty(difficultyId);
    }
}

void miacode::runtime::VideoExportHost::onBatchExportPreviewVideo(int difficultyId)
{
    MC_OP("miacode::runtime::VideoExportHost::onBatchExportPreviewVideo");
    Q_UNUSED(difficultyId);
    // The Tools menu follows the same embedded page route as clicking the
    // Batch Export sub-nav. It deliberately never constructs a modal dialog.
    // Tab is chosen before enter() queues the first seed, which reads
    // activeTab_ when the audition starts.
    if (session_.qmlExportSession_ != nullptr) {
        session_.qmlExportSession_->setActiveTab(QStringLiteral("batch"));
    }
    if (session_.documents_ != nullptr) {
        session_.documents_->switchToExportField();
    }
}

bool miacode::runtime::VideoExportHost::runBatchExport(
    const VideoExportTask& templateTask,
    const QStringList& chartDirectories,
    const QList<int>& selectedDifficultyIds,
    const QString& outputDirectory,
    BatchExportResult* result,
    const BatchExportCallbacks& callbacks,
    QString* errorMessage)
{
    if (result == nullptr) {
        return false;
    }
    *result = BatchExportResult{};
    if (errorMessage != nullptr) {
        errorMessage->clear();
    }
    if (chartDirectories.isEmpty()) {
        if (errorMessage != nullptr) {
            *errorMessage = qtTrId("dialog.batch_export.error.no_chart_dirs");
        }
        return false;
    }
    if (selectedDifficultyIds.isEmpty()) {
        if (errorMessage != nullptr) {
            *errorMessage = qtTrId("dialog.batch_export.error.no_difficulties");
        }
        return false;
    }
    if (outputDirectory.trimmed().isEmpty()) {
        if (errorMessage != nullptr) {
            *errorMessage = qtTrId("dialog.batch_export.error.no_output_dir");
        }
        return false;
    }
    if (!QDir().mkpath(outputDirectory)) {
        if (errorMessage != nullptr) {
            *errorMessage = qtTrId("dialog.batch_export.error.output_dir_create_failed")
                + QStringLiteral("\n") + QDir::toNativeSeparators(outputDirectory);
        }
        return false;
    }

    struct BatchExportJob {
        QString chartDirectory;
        int difficultyId = 0;
        QString difficultyToken;
        QString displayName;
    };
    QVector<BatchExportJob> jobs;
    jobs.reserve(chartDirectories.size() * selectedDifficultyIds.size());
    for (const QString& chartDirectory : chartDirectories) {
        const QFileInfo directoryInfo(QDir::cleanPath(chartDirectory));
        const QString folderName = directoryInfo.fileName();
        const QString trackPath = miacode::chart_assets::resolveTrackPathForDirectory(directoryInfo.absoluteFilePath());
        const QString chartPath = resolveChartPathFromCliInput(directoryInfo.absoluteFilePath());
        if (trackPath.isEmpty() || chartPath.isEmpty()) {
            result->failedCharts.append(QDir::toNativeSeparators(chartDirectory) + QStringLiteral(" - ")
                + qtTrId(trackPath.isEmpty() ? "dialog.batch_export.error.missing_track_file" : "dialog.batch_export.error.missing_chart_file"));
            continue;
        }
        bool usedSystemEncoding = false;
        const QString chartText = readTextFileWithFallbackEncoding(chartPath, &usedSystemEncoding);
        if (chartText.isNull()) {
            result->failedCharts.append(QDir::toNativeSeparators(chartDirectory) + QStringLiteral(" - ")
                + qtTrId("dialog.batch_export.error.read_chart_failed")
                    .arg(QFileInfo(chartPath).fileName()));
            continue;
        }
        const SimaiDocument document = SimaiDocument::fromText(chartText);
        int matchedDifficulties = 0;
        for (int difficultyId : selectedDifficultyIds) {
            if (document.difficulty(difficultyId) == nullptr) {
                continue;
            }
            ++matchedDifficulties;
            const QString token = SimaiDocument::difficultyShortName(difficultyId);
            jobs.append({chartDirectory, difficultyId, token,
                         QStringLiteral("%1 [%2]").arg(
                             document.title.trimmed().isEmpty() ? folderName : document.title.trimmed(), token)});
        }
        if (matchedDifficulties == 0) {
            QStringList requested;
            for (int difficultyId : selectedDifficultyIds) {
                requested.append(SimaiDocument::difficultyShortName(difficultyId));
            }
            result->failedCharts.append(QDir::toNativeSeparators(chartDirectory) + QStringLiteral(" - ")
                + qtTrId("dialog.batch_export.error.no_selected_difficulties_in_folder")
                    .arg(requested.join(QStringLiteral(", "))));
        }
    }

    const int totalJobs = qMax(1, jobs.size());
    for (int index = 0; index < jobs.size(); ++index) {
        const BatchExportJob& job = jobs.at(index);
        if (callbacks.cancellationRequested && callbacks.cancellationRequested()) {
            result->canceled = true;
            break;
        }

        VideoExportSnapshot snapshot;
        QString failureText;
        if (!buildVideoExportSnapshotForChartDirectory(
                job.chartDirectory,
                job.difficultyId,
                job.difficultyToken,
                templateTask,
                outputDirectory,
                &snapshot,
                &failureText)) {
            result->failedCharts.append(job.displayName + QStringLiteral(" - ") + failureText);
            continue;
        }
        const QString outputFileName = QFileInfo(snapshot.outputPath).fileName();
        if (callbacks.progressChanged) {
            callbacks.progressChanged(
                qRound(static_cast<double>(index) * 100.0 / totalJobs),
                QStringLiteral("%1\n%2").arg(outputFileName,
                    qtTrId("dialog.batch_export.progress.exporting_named")
                        .arg(index + 1).arg(jobs.size()).arg(job.displayName)));
        }
        bool canceledThisItem = false;
        const auto updateBatchProgress = [&callbacks, index, totalJobs, &outputFileName](
                                             int percent,
                                             const QString& rawMessage) {
            if (!callbacks.progressChanged) {
                return;
            }
            const double overall = (static_cast<double>(index) + qBound(0, percent, 100) / 100.0)
                / static_cast<double>(totalJobs);
            callbacks.progressChanged(
                qBound(0, qRound(overall * 100.0), 100),
                QStringLiteral("%1\n%2")
                    .arg(outputFileName, localizeExportWorkerMessageForUiLanguage(rawMessage)));
        };
        if (!runVideoExportWorkerSync(
                snapshot,
                &canceledThisItem,
                &failureText,
                updateBatchProgress,
                callbacks.cancellationRequested,
                callbacks.retrying)) {
            if (canceledThisItem) {
                result->canceled = true;
                break;
            }
            result->failedCharts.append(job.displayName + QStringLiteral(" - ") + failureText);
            continue;
        }
        ++result->successCount;
        for (const auto& outputPath : videoExportOutputPaths(snapshot.outputPath, snapshot.outputMode)) {
            result->exportedFiles.append(QFileInfo(outputPath).fileName());
        }
    }
    if (callbacks.progressChanged) {
        callbacks.progressChanged(100, QString());
    }
    return true;
}

void miacode::runtime::VideoExportHost::ensureExportTrackDuration()
{
    if (session_.previewTrackDurationSeconds_ > 0.0) {
        return;
    }
    session_.previewTrackDurationSeconds_ =
        probeAudioDurationSeconds(session_.resolveDefaultTrackPath());
}

bool miacode::runtime::VideoExportHost::liveTimelineCoversDifficulty(int difficultyId) const
{
    if (difficultyId <= 0 || !session_.state_.timeline_.latestTimelinePreviewSnapshotReady_
        || session_.state_.timeline_.lastTimelineParseDifficultyId_ != difficultyId) {
        return false;
    }
    const SimaiDifficultyData* difficulty =
        session_.applicationServices_.workspace().document().difficulty(difficultyId);
    if (difficulty == nullptr || session_.state_.timeline_.lastTimelineParseChartText_ != difficulty->chart) {
        return false;
    }
    const miacode::simai::SimaiTimingMetadata timingMetadata =
        miacode::simai::buildTimingMetadata(session_.applicationServices_.workspace().document());
    return session_.state_.timeline_.lastTimelineParseTimingMetadata_ == timingMetadata;
}

VideoExportTask miacode::runtime::VideoExportHost::buildVideoExportSeedTaskPublic(int difficultyId)
{
    return buildVideoExportSeedTask(difficultyId);
}

bool miacode::runtime::VideoExportHost::startQmlExportAudition(int difficultyId, const VideoExportTask& visualTask)
{
    if (!SimaiDocument::isDifficultyId(difficultyId)
        || session_.applicationServices_.workspace().document().difficulty(difficultyId) == nullptr
        || session_.scene_ == nullptr) {
        return false;
    }
    session_.playback_->pausePlayback();

    beginExportPreviewSession(visualTask);
    const double aspectRatio =
        (visualTask.outputWidth > 0 && visualTask.outputHeight > 0)
            ? (static_cast<double>(visualTask.outputWidth)
               / static_cast<double>(visualTask.outputHeight))
            : 1.0;
    session_.setPreviewCanvasAspectRatio(aspectRatio, false);
    auditionClockCountEnabled_ = visualTask.clockCountEnabled;
    installExportPreviewAuditionScene(difficultyId);
    if (session_.scene_ != nullptr) {
        session_.scene_->setBackgroundBrightnessOuter(visualTask.backgroundBrightnessOuter);
        session_.scene_->setBackgroundBrightnessInner(visualTask.backgroundBrightnessInner);
        session_.scene_->setLayoutSquareScale(visualTask.layoutSquareScale);
        session_.scene_->setFireworkBrightness(visualTask.fireworkBrightness);
        session_.scene_->setFireworkStyle(visualTask.fireworkStyle);
        session_.scene_->setSmoothBrightness(visualTask.smoothBrightness);
        session_.scene_->setBackgroundScaleMode(visualTask.backgroundScaleMode);
        session_.scene_->setTapFlowSpeed(visualTask.tapFlowSpeed);
        session_.scene_->setTouchFlowSpeed(visualTask.touchFlowSpeed);
        session_.scene_->setShowTimestamp(visualTask.showTimestamp);
        session_.scene_->setShowObjectStatsHud(visualTask.showObjectStatsHud);
        session_.scene_->setShowChartInfoHud(visualTask.showChartInfoHud);
    }
    session_.refreshExportIntroState();
    return true;
}

void miacode::runtime::VideoExportHost::stopQmlExportAudition()
{
    endExportPreviewSession();
}

void miacode::runtime::VideoExportHost::applyExportAuditionClockSchedule(int difficultyId)
{
    const SimaiDocument& document = session_.applicationServices_.workspace().document();
    const SimaiDifficultyData* difficulty = document.difficulty(difficultyId);
    if (difficulty == nullptr) {
        session_.clearExportAuditionClockSchedule();
        return;
    }
    session_.setExportAuditionClockSchedule(
        auditionClockCountEnabled_ ? miacode::chart_clock::clockCountFromDocument(document) : 0,
        miacode::chart_clock::clockBpmForChart(document, difficulty->chart));
}

void miacode::runtime::VideoExportHost::setAuditionClockCountEnabled(int difficultyId, bool enabled)
{
    auditionClockCountEnabled_ = enabled;
    if (!session_.exportPreviewAuditionActive_) {
        return;
    }
    applyExportAuditionClockSchedule(difficultyId);
    // Skip ticks already behind the playhead so a toggle mid-playback does not replay them.
    session_.playback_->resetExportAuditionClockCursor(currentAudioClockSecond());
}

void miacode::runtime::VideoExportHost::launchSelectionGifExport(
    int difficultyId, double startSecond, double endSecond)
{
    auto& requests = session_.applicationServices_.uiRequests();
    auto* clipboard = session_.applicationServices_.animatedImageClipboard();
    if (session_.applicationServices_.jobProgress().active()) {
        requests.postToast(miacode::NoticeSeverity::Information,
            miacode::localizedText("job_progress.busy"));
        return;
    }
    if (clipboard == nullptr || !qIsFinite(startSecond) || !qIsFinite(endSecond)
        || endSecond <= startSecond) {
        requests.postToast(miacode::NoticeSeverity::Error,
            miacode::localizedText("export.gif.clipboard_unavailable"));
        return;
    }
    QString error;
    const QString outputPath = clipboard->reserveGifPath(&error);
    if (outputPath.isEmpty()) {
        requests.postToast(miacode::NoticeSeverity::Error, miacode::LocalizedText(error));
        return;
    }
    session_.playback_->pausePlayback();
    VideoExportTask task = buildVideoExportRenderTask();
    task.showObjectStatsHud = session_.previewShowObjectStatsHud_;
    task.showChartInfoHud = session_.previewShowChartInfoHud_;
    miacode::video_export::applyGifExportSettings(task);
    task.outputPath = outputPath;
    task.exportStartSeconds = startSecond;
    task.contentDurationSeconds = endSecond - startSecond;
    VideoExportSnapshot snapshot;
    if (!buildVideoExportSnapshot(task, &snapshot, &error, difficultyId)
        || !launchVideoExportWorker(snapshot, &error)) {
        finishSelectionGifExport(outputPath, false, miacode::LocalizedText(error));
    }
}

bool miacode::runtime::VideoExportHost::launchQmlVideoExport(
    const VideoExportTask& requestedTask,
    int difficultyId,
    QString* errorMessage)
{
    if (session_.applicationServices_.jobProgress().active()) {
        if (errorMessage != nullptr) *errorMessage = qtTrId("job_progress.busy");
        return false;
    }
    session_.playback_->pausePlayback();
    VideoExportTask task = requestedTask;
    applySharedExportTaskSettings(task);
    VideoExportSnapshot snapshot;
    if (!buildVideoExportSnapshot(task, &snapshot, errorMessage, difficultyId)
        || !launchVideoExportWorker(snapshot, errorMessage)) {
        return false;
    }
    return true;
}

bool miacode::runtime::VideoExportHost::launchQmlBatchExport(
    const VideoExportTask& templateTask,
    const QStringList& chartDirectories,
    const QList<int>& selectedDifficultyIds,
    const QString& outputDirectory,
    BatchExportResult* result,
    const BatchExportCallbacks& callbacks,
    QString* errorMessage)
{
    session_.playback_->pausePlayback();
    VideoExportTask requestedTask = templateTask;
    applySharedExportTaskSettings(requestedTask);
    requestedTask.exportStartSeconds = 0.0;
    requestedTask.fullRangeExport = true;
    return runBatchExport(
        requestedTask,
        chartDirectories,
        selectedDifficultyIds,
        outputDirectory,
        result,
        callbacks,
        errorMessage);
}
