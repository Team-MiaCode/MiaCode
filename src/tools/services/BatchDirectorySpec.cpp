#include "app/ui/export/BatchChartDirectories.h"
#include "media_tools/net/NetDirectoryChecks.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    QDir root(dir.path());
    if (!root.mkpath("a/nested") || !root.mkpath("b")) return 2;
    const QString a = root.filePath("a");
    const QString b = root.filePath("b");
    const QString alias = root.filePath("a/nested/..");
    const QString missing = root.filePath("missing");
    const QString sentinel = root.filePath("b/keep.txt");
    QFile file(sentinel);
    if (!file.open(QIODevice::WriteOnly) || file.write("keep") != 4) return 3;
    file.close();

    using namespace miacode;
    QStringList directories;
    const QStringList inputs{b, a, alias, b, missing, sentinel, QString()};
    if (!ui::appendBatchChartDirectories(directories, inputs)
        || directories != QStringList{QFileInfo(b).canonicalFilePath(), QFileInfo(a).canonicalFilePath()}
        || ui::appendBatchChartDirectories(directories, inputs)) return 4;

    QSet<QString> seen;
    if (!net::rememberUploadDirectory(seen, a) || net::rememberUploadDirectory(seen, alias)
        || !net::rememberUploadDirectory(seen, b) || !net::rememberUploadDirectory(seen, missing)
        || !net::rememberUploadDirectory(seen, missing) || seen.size() != 2) return 5;
    if (!net::canReplaceDownloadDirectory(a) || net::canReplaceDownloadDirectory(sentinel)
        || net::canReplaceDownloadDirectory(missing) || net::canReplaceDownloadDirectory({})) return 6;
#ifndef Q_OS_WIN
    const auto link = root.filePath("a/nested/.linked");
    if (!QFile::link(b, link) || net::canReplaceDownloadDirectory(link)
        || net::canReplaceDownloadDirectory(a)) return 7;
#endif
    if (!file.open(QIODevice::ReadOnly) || file.readAll() != "keep") return 8;
    return 0;
}
