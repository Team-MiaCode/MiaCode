#pragma once

#include <QFileInfo>
#include <QSet>
#include <QStringList>

namespace miacode::ui {

inline bool appendBatchChartDirectories(QStringList& directories, const QStringList& paths)
{
    const auto originalSize = directories.size();
    QSet<QString> seen(directories.cbegin(), directories.cend());
    // Keep picker order and the original case-sensitive canonical path comparison.
    for (const QString& path : paths) {
        if (path.isEmpty()) continue;
        const QFileInfo info(path);
        if (!info.isDir()) continue;
        const QString normalized = info.canonicalFilePath();
        if (normalized.isEmpty() || seen.contains(normalized)) continue;
        seen.insert(normalized);
        directories.append(normalized);
    }
    return directories.size() != originalSize;
}

} // namespace miacode::ui
