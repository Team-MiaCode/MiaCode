#pragma once

#include <QDirListing>
#include <QFileInfo>
#include <QSet>
#include <QStringList>

namespace miacode::net {

inline bool rememberUploadDirectory(QSet<QString>& seen, const QString& path)
{
    // A vanished folder must not match another unresolved path. Upload
    // validation will report changed or missing files individually.
    if (path.isEmpty()) return true;
    const QString canonical = QFileInfo(path).canonicalFilePath();
    if (canonical.isEmpty()) return true;
    if (seen.contains(canonical)) return false;
    seen.insert(canonical);
    return true;
}

// The old download tree will be deleted after replacement. Never traverse
// a linked root or a Windows junction (which is not a Qt symbolic link).
inline bool canReplaceDownloadDirectory(const QString& path)
{
    if (path.isEmpty()) return false;
    QStringList pending{path};
    while (!pending.isEmpty()) {
        const QFileInfo dir(pending.takeLast());
        if (dir.isSymLink() || dir.isJunction() || !dir.isDir() || !dir.isReadable()) return false;
        const auto flags = QDirListing::IteratorFlag::IncludeHidden | QDirListing::IteratorFlag::IncludeBrokenSymlinks;
        for (const auto& entry : QDirListing(dir.filePath(), flags)) {
            const QFileInfo child = entry.fileInfo();
            if (child.isSymLink() || child.isJunction()) return false;
            if (child.isDir()) pending.append(child.filePath());
        }
    }
    return true;
}

} // namespace miacode::net
