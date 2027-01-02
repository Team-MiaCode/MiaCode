#pragma once

#include "app/services/ChartWorkspace.h"
#include "app/services/ChartWorkspaceFileService.h"
#include "common/CrashRecovery.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <optional>

namespace miacode::runtime::document_detail {

inline constexpr auto kBeforeRestoreDisk = QLatin1StringView(".before-restore-disk.bak");
inline constexpr auto kBeforeRestoreDraft = QLatin1StringView(".before-restore-draft.bak");

enum class RestoreResult { Loaded, ChartReadFailed, SnapshotFailed };

inline bool restoreRequestIsCurrent(const ChartWorkspaceState& requested,
                                    const ChartWorkspaceState& current)
{
    return current.hasDocument && requested.hasDocument
        && requested.documentOpenGeneration == current.documentOpenGeneration
        && requested.revision == current.revision && requested.filePath == current.filePath;
}

inline std::optional<QByteArray> readSnapshotBytes(const QString& path)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) return std::nullopt;
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError || bytes.size() != file.size()) return std::nullopt;
    return bytes;
}

// App snapshots use UTF-8. Check the container, not the syntax of notes the
// user might still be typing. Older standalone backups have no field headers.
inline std::optional<QString> decodeDraft(const QByteArray& bytes)
{
    if (bytes.isEmpty() || bytes.contains('\0') || !bytes.isValidUtf8()) return std::nullopt;
    QString text = QString::fromUtf8(bytes);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    static const QRegularExpression incompleteField(QStringLiteral(R"((?m)^[^\S\r\n]*&[^=\r\n]*$)"));
    if (incompleteField.match(text).hasMatch()) return std::nullopt;
    const auto fields = SimaiDocument::parseRawFields(text);
    if (fields.isEmpty()) {
        if (!text.contains(QLatin1Char(','))
            || !ChartWorkspace::preflightSource(text, SimaiValidationLocale::English).accepted)
            return std::nullopt;
        return text;
    }
    QSet<QString> keys;
    for (const auto& field : fields) keys.insert(field.key);
    const auto ids = SimaiDocument::fromText(text).difficultyIds();
    if (ids.isEmpty()) {
        if (!keys.contains(QStringLiteral("title")) || !keys.contains(QStringLiteral("artist"))
            || !keys.contains(QStringLiteral("first")) || !keys.contains(QStringLiteral("clock_count")))
            return std::nullopt;
    }
    for (int id : ids) {
        if (!keys.contains(QStringLiteral("inote_%1").arg(id))) return std::nullopt;
    }
    return text;
}

struct HandledCrash {
    QString chart;
    QByteArray bytes;

    // Accepted and declined snapshots both expire when a newer draft is durable.
    // Never delete a different snapshot written in the meantime.
    void autosaveCommitted(const QString& path)
    {
        if (!crash_recovery::updateSessionMarker(path, true) || chart != path) return;
        if (readSnapshotBytes(crash_recovery::crashRecoveryFilePath(path)) == bytes
            && !crash_recovery::deleteRecoveryFile(path)) return;
        *this = {};
    }
};

inline std::optional<SimaiDocument> parseBackup(const QByteArray& bytes, bool originalDiskCopy)
{
    // Disk copies follow ordinary open rules, even for a title-only chart.
    auto text = originalDiskCopy ? ChartWorkspaceFileService::decodeDocumentText(bytes) : decodeDraft(bytes);
    if (!text) return std::nullopt;
    if (originalDiskCopy) text->replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    return SimaiDocument::fromText(*text);
}

inline bool writeRestoreCopy(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return false;
    return readSnapshotBytes(path) == bytes;
}

inline RestoreResult restoreBackup(ChartWorkspace& workspace, const SimaiDocument& backup,
                                   const QString& historyDirectory)
{
    const auto current = workspace.snapshot();
    if (!current.hasDocument || workspace.isNetPreview() || current.filePath.isEmpty())
        return RestoreResult::ChartReadFailed;
    const auto diskBytes = readSnapshotBytes(current.filePath);
    const auto disk = diskBytes ? parseBackup(*diskBytes, true) : std::nullopt;
    if (!disk) return RestoreResult::ChartReadFailed;

    // Keep the exact disk bytes (including BOM/CRLF) and any distinct live draft.
    const auto timestamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd-HH-mm-ss"));
    const auto prefix = QDir(historyDirectory).filePath(timestamp + QLatin1Char('-')
                                                      + QUuid::createUuid().toString(QUuid::Id128));
    if (historyDirectory.isEmpty() || !QDir().mkpath(historyDirectory)
        || !writeRestoreCopy(prefix + kBeforeRestoreDisk, *diskBytes)
        || ((current.dirty || current.sourceText != disk->toText())
            && !writeRestoreCopy(prefix + kBeforeRestoreDraft, current.sourceText.toUtf8()))) {
        return RestoreResult::SnapshotFailed;
    }
    return workspace.restoreBackup(backup, *disk, *diskBytes).accepted
        ? RestoreResult::Loaded : RestoreResult::ChartReadFailed;
}

// History is for manual restore. A crash snapshot includes keystrokes newer
// than the debounced backup. Only a pending draft may fall back to that backup.
inline QString takeInterruptedDraft(const QString& chartPath, const QString& latest,
                                    QString* unreadableCrash = nullptr)
{
    const bool pending = crash_recovery::consumeAbandonedSessionChartMatch(chartPath);
    const QString crash = crash_recovery::crashRecoveryFilePath(chartPath);
    const bool hasCrash = !crash.isEmpty() && QFileInfo(crash).isFile();
    const bool hasAutosave = pending && !latest.isEmpty() && QFileInfo(latest).isFile();
    const auto offerAutosave = [&] {
        // The previous process's marker has been consumed. Carry it forward
        // across a second interruption while the confirmation is pending.
        crash_recovery::updateSessionMarker(chartPath, true);
        return latest;
    };
    if (!hasCrash) return hasAutosave ? offerAutosave() : QString();
    if (hasAutosave) {
        const auto snapshot = readSnapshotBytes(crash);
        if (!snapshot || !decodeDraft(*snapshot)) {
            if (unreadableCrash) *unreadableCrash = crash;
            const auto rolling = readSnapshotBytes(latest);
            if (rolling && decodeDraft(*rolling)) return offerAutosave();
        }
    }
    // If neither file is usable, keep the original error and recovery file.
    return crash;
}

inline bool needsRecoverySnapshot(const ChartWorkspaceState& state)
{
    return state.hasDocument && state.sourceDirty && !state.filePath.isEmpty()
        && state.origin == ChartDocumentOrigin::Local;
}

inline bool needsAutosaveReset(const ChartWorkspaceState& state, bool wasDirty,
                               bool documentChanged, const QString& previousReference,
                               const QString& savedSource)
{
    // Keep a shared reference to the save point, not a per-edit digest of it.
    // A partial save can advance that point while other difficulties stay dirty.
    return documentChanged || (wasDirty && !state.sourceDirty)
        || previousReference.constData() != savedSource.constData()
        || previousReference.size() != savedSource.size();
}

}  // namespace miacode::runtime::document_detail
