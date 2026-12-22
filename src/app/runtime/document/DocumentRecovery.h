#pragma once

#include "app/services/ChartWorkspace.h"
#include "core/chart/document/ChartTextFile.h"

#include <optional>

namespace miacode::runtime::document_detail {

enum class RestoreResult { Loaded, ChartReadFailed, BackupReadFailed };

inline bool restoreRequestIsCurrent(const ChartWorkspaceState& requested,
                                    const ChartWorkspaceState& current)
{
    return current.hasDocument && requested.hasDocument
        && requested.documentOpenGeneration == current.documentOpenGeneration
        && requested.revision == current.revision && requested.filePath == current.filePath;
}

inline RestoreResult restoreBackup(ChartWorkspace& workspace, const QString& chartPath,
                                   const QString& backupPath)
{
    // Only an untitled document has no on-disk save point. Never substitute a
    // live draft for a named file that could not be read or decoded.
    const auto reference = chartPath.isEmpty()
        ? std::optional<QString>(workspace.snapshot().sourceText) : chart_text::read(chartPath);
    if (!reference) return RestoreResult::ChartReadFailed;
    const auto backup = chart_text::read(backupPath);
    if (!backup) return RestoreResult::BackupReadFailed;

    return workspace.restoreDraft(*backup, *reference)
        ? RestoreResult::Loaded : RestoreResult::ChartReadFailed;
}

inline bool needsRecoverySnapshot(const ChartWorkspaceState& state)
{
    return state.hasDocument && state.dirty && !state.filePath.isEmpty()
        && state.origin == ChartDocumentOrigin::Local;
}

inline bool needsAutosaveReset(const ChartWorkspaceState& state, bool wasDirty,
                               bool documentChanged, const QString& previousReference,
                               const QString& savedSource)
{
    // Keep a shared reference to the save point, not a per-edit digest of it.
    // A partial save can advance that point while other difficulties stay dirty.
    return documentChanged || (wasDirty && !state.dirty)
        || previousReference.constData() != savedSource.constData()
        || previousReference.size() != savedSource.size();
}

}  // namespace miacode::runtime::document_detail
