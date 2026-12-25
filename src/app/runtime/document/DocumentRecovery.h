#pragma once

#include "app/services/ChartWorkspace.h"
#include "common/CrashRecovery.h"

#include <QFileInfo>

namespace miacode::runtime::document_detail {

// History is for manual restore. A crash snapshot includes keystrokes newer
// than the debounced backup. Only a pending draft may fall back to that backup.
inline QString takeInterruptedDraft(const QString& chartPath, const QString& latest)
{
    const bool pending = crash_recovery::consumeAbandonedSessionChartMatch(chartPath);
    const QString crash = crash_recovery::crashRecoveryFilePath(chartPath);
    if (!crash.isEmpty() && QFileInfo(crash).isFile()) return crash;
    if (pending && !latest.isEmpty() && QFileInfo(latest).isFile()) return latest;
    return {};
}

inline bool needsRecoverySnapshot(const ChartWorkspaceSnapshot& state)
{
    return state.hasDocument && state.dirty && !state.filePath.isEmpty()
        && state.origin == ChartDocumentOrigin::Local;
}

inline bool needsAutosaveReset(const ChartWorkspaceSnapshot& state, bool wasDirty,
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
