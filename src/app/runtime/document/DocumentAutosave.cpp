#include "common/LocalizedText.h"
#include "app/runtime/document/DocumentRecovery.h"
#include "common/FileWriteFailure.h"

#include "app/services/ChartWorkspaceFileService.h"
#include "app/services/UiRequestService.h"
#include "app/runtime/document/DocumentSessionHost.h"
#include "app/runtime/Shared.h"
#include "app/runtime/editor/EditorHost.h"

#include "audio/AudioService.h"
#include "core/chart/parser/SimaiParser.h"
#include "app/quick_shell/QuickShellPreviewCompositeSurface.h"
#include "core/chart/ChartAssetPaths.h"
#include "common/CrashRecovery.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/OperationLog.h"
#include "audio/waveform/WaveformCache.h"
#include "preview/runtime/PreviewRuntime.h"
#include "preview/stage_media/PreviewStageMediaHost.h"
#include "core/scene/PreviewProgressStatsCache.h"
#include "core/chart/transform/ChartBatchTransform.h"
#include "core/chart/transform/ChartNormalization.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriPanelEntries.h"
#include "core/analysis/MuriStaticChecker.h"

#include <algorithm>

#include <QtCore>
#include <QtGui>

using namespace miacode::runtime::shared;
#include "app/runtime/document/DocumentFlow.Internal.h"

using namespace miacode::runtime::document_detail;

namespace {

constexpr qint64 kAutosaveUnsetTimestampMs = -1;
constexpr char kAutosaveMetadataSchema[] = "miacode_autosave_v2";

QString autosaveMetadataFilePath(const QString& autosaveDirectoryPath)
{
    return QDir(autosaveDirectoryPath).filePath(QStringLiteral("autosave.json"));
}

QString autosaveTimestampStringUtc(qint64 msecsSinceEpoch)
{
    return QDateTime::fromMSecsSinceEpoch(
               msecsSinceEpoch,
               QTimeZone(QTimeZone::UTC))
        .toString(QStringLiteral("yyyy-MM-dd-HH-mm-ss"));
}

QString autosaveTimestampStringUtcNow()
{
    return autosaveTimestampStringUtc(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch());
}

QString backupRestoreEntryLabel(const BackupRestoreEntry& entry)
{
    if (!entry.modifiedAt.isValid()) {
        return QFileInfo(entry.filePath).fileName();
    }
    const auto time = entry.modifiedAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (entry.filePath.endsWith(kBeforeRestoreDisk))
        return qtTrId("dialog.restore_backup.before_disk").arg(time);
    if (entry.filePath.endsWith(kBeforeRestoreDraft))
        return qtTrId("dialog.restore_backup.before_draft").arg(time);
    return time;
}

bool ensureDirectoryExists(const QString& directoryPath)
{
    if (directoryPath.isEmpty()) {
        return false;
    }
    QDir dir(directoryPath);
    return dir.exists() || QDir().mkpath(directoryPath);
}

}  // namespace

void miacode::runtime::DocumentSessionHost::resetAutosaveState(const QString& referenceText)
{
    const auto& workspace = session_.applicationServices_.workspace();
    const bool dirty = workspace.state().sourceDirty;
    // loadDocument() supplies the live text, which can be a restored draft.
    autosaveReferenceText_ = dirty ? workspace.savedSourceText() : referenceText;
    state_.autosaveReferenceContentSignature_ = autosaveContentSignature(autosaveReferenceText_);
    if (!state_.autosaveLastLatestContentSignature_.isEmpty() && !workspace.isNetPreview()) {
        const bool pendingAutosave = state_.pendingAbnormalExitBackupRestoreChartPath_ == state_.currentFilePath_
            && !state_.pendingAbnormalExitBackupRestorePath_.isEmpty()
            && state_.pendingAbnormalExitBackupRestorePath_ == latestAutosavePathForChart(state_.currentFilePath_);
        miacode::crash_recovery::updateSessionMarker(state_.currentFilePath_, pendingAutosave);
    }
    state_.autosaveLastLatestContentSignature_.clear();
    state_.autosaveLastHistoryContentSignature_.clear();
    state_.autosaveLastHistorySnapshotMs_ = kAutosaveUnsetTimestampMs;
    state_.autosaveDirtySinceMs_ = kAutosaveUnsetTimestampMs;

    // A partial save must not discard the remaining unsaved difficulties.
    if (!dirty || handledCrash_.chart != state_.currentFilePath_) handledCrash_ = {};
    if (!dirty) cleanupCrashRecoveryForCleanExit();
}

void miacode::runtime::DocumentSessionHost::cleanupCrashRecoveryForCleanExit()
{
    // A CLI export does not own the editor's recovery file.
    if (session_.purpose_ != Session::Purpose::Interactive) return;
    if (!state_.currentFilePath_.isEmpty()) {
        const QString recoveryPath =
            miacode::crash_recovery::crashRecoveryFilePath(state_.currentFilePath_);
        const bool preservePendingRestore =
            !state_.pendingAbnormalExitBackupRestorePath_.isEmpty()
            && !recoveryPath.isEmpty()
            && QDir::cleanPath(state_.pendingAbnormalExitBackupRestorePath_)
                == QDir::cleanPath(recoveryPath);
        if (!preservePendingRestore && recoveryPath != unreadableRecoveryPath_) {
            miacode::crash_recovery::deleteRecoveryFile(state_.currentFilePath_);
        }
    }
    miacode::crash_recovery::clearSnapshot();
}

QString miacode::runtime::DocumentSessionHost::resolveAutosaveDirectoryPath() const
{
    return autosaveEntryDirectoryPathForFile(state_.currentFilePath_);
}

QVariantList miacode::runtime::DocumentSessionHost::backupDocumentEntries()
{
    QVariantList rows;
    const QList<BackupRestoreEntry> entries =
        backupRestoreEntriesForAutosaveDirectory(resolveAutosaveDirectoryPath());
    QSet<QString> usedLabels;
    for (const BackupRestoreEntry& entry : entries) {
        QString label = backupRestoreEntryLabel(entry);
        // Two snapshots can share a timestamp label; the file name breaks the
        // tie, exactly as the Widgets menu did.
        if (usedLabels.contains(label)) {
            label = QStringLiteral("%1  %2").arg(label, QFileInfo(entry.filePath).fileName());
        }
        usedLabels.insert(label);
        rows.append(QVariantMap{
            {QStringLiteral("path"), entry.filePath},
            {QStringLiteral("label"), label},
        });
    }
    return rows;
}

void miacode::runtime::DocumentSessionHost::restoreBackupFilePath(const QString& path, bool mentionAbnormalExit)
{
    auto* requests = session_.uiRequestService();
    const auto& workspace = session_.applicationServices_.workspace();
    const auto current = workspace.state();
    if (!requests || !current.hasDocument || workspace.isNetPreview() || current.filePath.isEmpty()
        || state_.currentFilePath_ != current.filePath
        || restorePromptGeneration_ == current.documentOpenGeneration) return;

    const auto title = miacode::localizedText("dialog.restore_backup.title");
    const QFileInfo info(path);
    const QString displayPath = QDir::toNativeSeparators(path);
    if (!info.isFile()) {
        requests->postNotice(miacode::NoticeSeverity::Warning, title,
                             miacode::localizedText("dialog.restore_backup.missing").arg(displayPath));
        return;
    }
    // Until the user decides, a clean close must not erase a failed/pending recovery.
    const auto recoveryPath = miacode::crash_recovery::crashRecoveryFilePath(current.filePath);
    const bool crash = !recoveryPath.isEmpty() && QDir::cleanPath(path) == QDir::cleanPath(recoveryPath);
    if (crash) unreadableRecoveryPath_ = recoveryPath;
    const auto bytes = readSnapshotBytes(path);
    if (!bytes) {
        requests->postNotice(miacode::NoticeSeverity::Error, title,
                             miacode::localizedText("dialog.restore_backup.read_failed").arg(displayPath));
        return;
    }
    const auto backup = parseBackup(*bytes, path.endsWith(kBeforeRestoreDisk));
    if (!backup) {
        requests->postNotice(miacode::NoticeSeverity::Error, title,
                             miacode::localizedText("dialog.restore_backup.invalid"), displayPath);
        return;
    }

    const auto label = backupRestoreEntryLabel({path, info.lastModified()});
    auto message = miacode::localizedText(mentionAbnormalExit
        ? "dialog.restore_backup.abnormal_exit_confirm" : "dialog.restore_backup.confirm").arg(label);
    QStringList removed;
    for (int id : workspace.document().difficultyIds()) {
        if (!backup->difficulty(id)) removed.append(SimaiDocument::difficultyName(id));
    }
    if (!removed.isEmpty()) {
        message = message + QStringLiteral("\n\n")
            + miacode::localizedText("dialog.restore_backup.removed").arg(removed.join(QStringLiteral(" / ")));
    }
    // Hold the exact version described in the prompt, even for the rolling .bak.
    restorePromptGeneration_ = current.documentOpenGeneration;
    const QPointer<Session> guard(&session_);
    requests->requestConfirmation(title, message, title,
        [guard, backup = *backup, current, crash, mentionAbnormalExit,
         crashBytes = crash ? *bytes : QByteArray{}](bool accepted) {
            if (!guard || !guard->documents_) return;
            auto& host = *guard->documents_;
            if (host.restorePromptGeneration_ != current.documentOpenGeneration) return;
            host.restorePromptGeneration_ = 0;
            if (guard->state_.currentFilePath_ != current.filePath
                || !restoreRequestIsCurrent(current, guard->applicationServices_.workspace().state())) return;
            if (accepted && !host.applyBackupFile(backup)) return;
            if (crash) {
                host.handledCrash_ = {current.filePath, crashBytes};
                host.unreadableRecoveryPath_.clear();
            } else if (mentionAbnormalExit) {
                if (accepted && guard->applicationServices_.workspace().state().sourceDirty)
                    host.runAutosaveCheck(false);
                else
                    miacode::crash_recovery::updateSessionMarker(current.filePath);
            }
        });
}

bool miacode::runtime::DocumentSessionHost::applyBackupFile(const SimaiDocument& backup)
{
    auto* requests = session_.uiRequestService();
    if (!requests) return false;
    auto& workspace = session_.applicationServices_.workspace();
    const auto title = miacode::localizedText("dialog.restore_backup.title");
    const auto directory = resolveAutosaveDirectoryPath();
    const auto history = directory.isEmpty() ? QString() : autosaveHistoryDirectoryPath(directory);
    const auto result = restoreBackup(workspace, backup, history);
    if (result != RestoreResult::Loaded) {
        const bool chartFailed = result == RestoreResult::ChartReadFailed;
        requests->postNotice(miacode::NoticeSeverity::Error, title,
            miacode::localizedText("dialog.restore_backup.snapshot_failed"),
            QDir::toNativeSeparators(chartFailed ? state_.currentFilePath_ : history));
        return false;
    }
    reconcileUnifiedDocumentDesigner(
        miacode::DocumentBridge::UnifiedDesignerReconcileReason::SourceReplaced);
    loadDocument();
    rebuildAutosaveMetadata(directory);
    noteDocumentEditedForAutosave();
    requests->postNotice(miacode::NoticeSeverity::Information, title,
                         miacode::localizedText("status.restore_backup.loaded"));
    return true;
}

void miacode::runtime::DocumentSessionHost::schedulePendingAbnormalExitBackupRestore()
{
    if (state_.pendingAbnormalExitBackupRestorePath_.isEmpty()
        || state_.pendingAbnormalExitBackupRestoreScheduled_) {
        return;
    }
    state_.pendingAbnormalExitBackupRestoreScheduled_ = true;
    QTimer::singleShot(0, &session_, [this]() {
        QTimer::singleShot(0, &session_, [this]() {
            runPendingAbnormalExitBackupRestore();
        });
    });
}

void miacode::runtime::DocumentSessionHost::runPendingAbnormalExitBackupRestore()
{
    state_.pendingAbnormalExitBackupRestoreScheduled_ = false;
    const QString path = state_.pendingAbnormalExitBackupRestorePath_;
    const QString chartPath = state_.pendingAbnormalExitBackupRestoreChartPath_;
    state_.pendingAbnormalExitBackupRestorePath_.clear();
    state_.pendingAbnormalExitBackupRestoreChartPath_.clear();
    if (path.isEmpty()
        || chartPath.isEmpty()
        || state_.currentFilePath_.isEmpty()
        || QDir::cleanPath(chartPath) != QDir::cleanPath(state_.currentFilePath_)) {
        return;
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("crash_recovery"),
        QStringLiteral("action=run_deferred_restore_backup path=%1 chart=%2")
            .arg(path, state_.currentFilePath_));
    restoreBackupFilePath(path, true);
}

QString miacode::runtime::DocumentSessionHost::currentDocumentTextForAutosave() const
{
    return session_.applicationServices_.workspace().snapshot().sourceText;
}

void miacode::runtime::DocumentSessionHost::pruneAutosaveFiles(const QString& autosaveDirectoryPath) const
{
    QDir historyDir(autosaveHistoryDirectoryPath(autosaveDirectoryPath));
    QFileInfoList autosaveFiles = historyDir.entryInfoList(
        QStringList{QStringLiteral("*.bak")},
        QDir::Files | QDir::NoDotAndDotDot,
        QDir::Name
    );
    if (autosaveFiles.size() <= kAutosaveHistoryMaxVersions) {
        return;
    }

    const int removeCount = autosaveFiles.size() - kAutosaveHistoryMaxVersions;
    for (int index = 0; index < removeCount; ++index) {
        historyDir.remove(autosaveFiles.at(index).fileName());
    }
}

void miacode::runtime::DocumentSessionHost::rebuildAutosaveMetadata(const QString& autosaveDirectoryPath) const
{
    if (autosaveDirectoryPath.isEmpty() || state_.currentFilePath_.isEmpty() || !ensureDirectoryExists(autosaveDirectoryPath)) {
        return;
    }

    QJsonObject root;
    root.insert(QStringLiteral("schema"), QString::fromLatin1(kAutosaveMetadataSchema));
    root.insert(QStringLiteral("source_path"), QDir::cleanPath(state_.currentFilePath_));
    root.insert(
        QStringLiteral("source_relative_path"),
        QFileInfo(state_.currentFilePath_).fileName()
    );
    root.insert(QStringLiteral("latest_file"), QFileInfo(autosaveLatestFilePath(autosaveDirectoryPath)).fileName());
    root.insert(QStringLiteral("history_dir"), QStringLiteral("history"));
    root.insert(QStringLiteral("history_limit"), kAutosaveHistoryMaxVersions);
    root.insert(QStringLiteral("history_interval_ms"), kAutosaveIntervalMs);
    root.insert(
        QStringLiteral("saved_reference_signature"),
        QString::fromLatin1(state_.autosaveReferenceContentSignature_.toHex())
    );

    const QString latestFilePath = autosaveLatestFilePath(autosaveDirectoryPath);
    const QFileInfo latestInfo(latestFilePath);
    if (latestInfo.exists() && latestInfo.isFile()) {
        QJsonObject latest;
        latest.insert(QStringLiteral("file"), latestInfo.fileName());
        latest.insert(QStringLiteral("size_bytes"), static_cast<qint64>(latestInfo.size()));
        latest.insert(QStringLiteral("modified_at"), latestInfo.lastModified().toUTC().toString(Qt::ISODateWithMs));
        root.insert(QStringLiteral("latest"), latest);
    }

    const QString historyDirectoryPath = autosaveHistoryDirectoryPath(autosaveDirectoryPath);
    QDir historyDir(historyDirectoryPath);
    QFileInfoList historyFiles = historyDir.entryInfoList(
        QStringList{QStringLiteral("*.bak")},
        QDir::Files | QDir::NoDotAndDotDot,
        QDir::Name
    );
    QJsonArray historyArray;
    for (const QFileInfo& historyInfo : historyFiles) {
        QJsonObject entry;
        entry.insert(QStringLiteral("file"), QStringLiteral("history/%1").arg(historyInfo.fileName()));
        entry.insert(QStringLiteral("size_bytes"), static_cast<qint64>(historyInfo.size()));
        entry.insert(QStringLiteral("modified_at"), historyInfo.lastModified().toUTC().toString(Qt::ISODateWithMs));
        historyArray.append(entry);
    }
    root.insert(QStringLiteral("history"), historyArray);
    root.insert(QStringLiteral("history_count"), historyArray.size());
    root.insert(QStringLiteral("updated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));

    QSaveFile metadataFile(autosaveMetadataFilePath(autosaveDirectoryPath));
    if (!metadataFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return;
    }

    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (metadataFile.write(payload) != payload.size()) {
        return;
    }
    metadataFile.commit();
}

void miacode::runtime::DocumentSessionHost::runAutosaveCheck(bool allowHistory)
{
    if (session_.applicationServices_.workspace().isNetPreview()) return;
    if (restorePromptGeneration_ != 0
        && session_.applicationServices_.workspace().state().documentOpenGeneration == restorePromptGeneration_)
        return;
    if (state_.currentFilePath_.isEmpty()) {
        return;
    }

    const QString autosaveDirectoryPath = resolveAutosaveDirectoryPath();
    if (autosaveDirectoryPath.isEmpty()) {
        return;
    }

    const QFileInfo autosaveDirectoryInfo(autosaveDirectoryPath);
    const QString metadataFilePath = autosaveMetadataFilePath(autosaveDirectoryPath);
    if (!QFileInfo::exists(metadataFilePath) && autosaveDirectoryInfo.exists() && autosaveDirectoryInfo.isDir()) {
        rebuildAutosaveMetadata(autosaveDirectoryPath);
    }

    const QString snapshotText = currentDocumentTextForAutosave();
    const QByteArray snapshotSignature = autosaveContentSignature(snapshotText);
    if (snapshotSignature == state_.autosaveReferenceContentSignature_) {
        state_.autosaveDirtySinceMs_ = kAutosaveUnsetTimestampMs;
        return;
    }

    if (!ensureDirectoryExists(autosaveDirectoryPath)) {
        return;
    }

    const qint64 nowMs = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
    if (state_.autosaveDirtySinceMs_ < 0) {
        state_.autosaveDirtySinceMs_ = nowMs;
    }

    const QString latestFilePath = autosaveLatestFilePath(autosaveDirectoryPath);
    const bool latestExists = QFileInfo::exists(latestFilePath);
    if (!latestExists || snapshotSignature != state_.autosaveLastLatestContentSignature_) {
        QSaveFile latestFile(latestFilePath);
        if (!latestFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return;
        }

        const QByteArray payload = miacode::ChartWorkspaceFileService::encodeForTextMode(snapshotText);
        if (latestFile.write(payload) != payload.size() || !latestFile.commit()) {
            return;
        }
        state_.autosaveLastLatestContentSignature_ = snapshotSignature;
        handledCrash_.autosaveCommitted(state_.currentFilePath_);
    }

    const qint64 historyReferenceMs = state_.autosaveLastHistorySnapshotMs_ >= 0
        ? state_.autosaveLastHistorySnapshotMs_
        : state_.autosaveDirtySinceMs_;
    const bool historyDue = historyReferenceMs >= 0 && nowMs - historyReferenceMs >= kAutosaveIntervalMs;
    if (allowHistory && historyDue && snapshotSignature != state_.autosaveLastHistoryContentSignature_) {
        const QString historyDirectoryPath = autosaveHistoryDirectoryPath(autosaveDirectoryPath);
        if (!ensureDirectoryExists(historyDirectoryPath)) {
            return;
        }

        const QString historyFileName = autosaveTimestampStringUtcNow() + QStringLiteral(".bak");
        QSaveFile historyFile(QDir(historyDirectoryPath).filePath(historyFileName));
        if (!historyFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return;
        }

        const QByteArray payload = miacode::ChartWorkspaceFileService::encodeForTextMode(snapshotText);
        if (historyFile.write(payload) != payload.size() || !historyFile.commit()) {
            return;
        }
        state_.autosaveLastHistoryContentSignature_ = snapshotSignature;
        state_.autosaveLastHistorySnapshotMs_ = nowMs;
        pruneAutosaveFiles(autosaveDirectoryPath);
    }

    rebuildAutosaveMetadata(autosaveDirectoryPath);
}

namespace {

// Saving is on the v2 path (Session::saveDocument / saveDocumentAs), so its
// failures have to reach the QML shell rather than a Widgets box.
void postSaveFailureThrough(miacode::UiRequestService* requests,
                            const miacode::LocalizedText& text,
                            const miacode::LocalizedText& details = QString())
{
    if (requests != nullptr) {
        requests->postNotice(miacode::NoticeSeverity::Error,
                             miacode::localizedText("document.save_failed"), text, details);
    }
}

}  // namespace

bool miacode::runtime::DocumentSessionHost::saveToPath(const QString& path)
{
    if (session_.qmlDocumentSaveHandler_) {
        return session_.qmlDocumentSaveHandler_(path);
    }
    MC_OP("miacode::runtime::DocumentSessionHost::saveToPath");
    _mc_op_.note(QStringLiteral("path=%1").arg(path));
    QElapsedTimer totalTimer;
    totalTimer.start();
    const QString normalizedPath = path.isEmpty() ? QString() : QDir::cleanPath(path);
    const QString targetName = QFileInfo(normalizedPath.isEmpty() ? path : normalizedPath).fileName();

    bool firstOk = false;
    (void)session_.parsedFirstSeconds(&firstOk);
    if (!firstOk) {
        _mc_op_.fail(QStringLiteral("invalid_first"));
        postSaveFailureThrough(session_.uiRequestService(), miacode::localizedText("document.invalid_first"));
        miacode::debug_log::appendTimingLine(
            miacode::debug_log::Channel::Runtime,
            QStringLiteral("close_timing/document"),
            QStringLiteral("save_to_path"),
            totalTimer.elapsed(),
            QStringLiteral("result=invalid_first target=%1").arg(targetName)
        );
        return false;
    }
    const auto saved = session_.applicationServices_.files().saveAs(normalizedPath, 0);
    if (!saved.accepted) {
        _mc_op_.fail(saved.error);
        if (saved.failedPath.isEmpty()) {
            postSaveFailureThrough(session_.uiRequestService(),
                                   miacode::localizedText("document.write_failed") + path);
        } else {
            postSaveFailureThrough(
                session_.uiRequestService(),
                miacode::fileWriteFailureText(
                    QFileInfo(saved.failedPath).fileName(), saved.fileError, saved.systemError),
                QDir::toNativeSeparators(saved.failedPath));
        }
        return false;
    }
    const QString serialized = session_.applicationServices_.workspace().snapshot().sourceText;
    if (normalizedPath != state_.currentFilePath_) {
        session_.setCurrentFilePath(normalizedPath);
    }
    session_.saveProjectValidationPreferences(normalizedPath);
    session_.addRecentFilePath(normalizedPath);
    session_.saveProjectRenderState();
    resetAutosaveState(serialized);
    const QString autosaveDirectoryPath = resolveAutosaveDirectoryPath();
    if (!autosaveDirectoryPath.isEmpty()) {
        rebuildAutosaveMetadata(autosaveDirectoryPath);
    }
    state_.documentDirty_ = false;
    updateDirtyState();
    session_.updateWindowTitle();
    miacode::debug_log::appendTimingLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("close_timing/document"),
        QStringLiteral("save_to_path"),
        totalTimer.elapsed(),
        QStringLiteral("result=saved target=%1").arg(targetName)
    );
    return true;
}
