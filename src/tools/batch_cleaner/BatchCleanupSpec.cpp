#include "batch_cleaner/BatchCleanupCore.h"
#include "core/chart/document/ChartTextFile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <cstdio>
#include <random>

using namespace miacode::batch_cleaner;

namespace {

// Independent scalar LCS for cases with deliberately different first and last lines.
LineDiff reference(const QStringList& a, const QStringList& b)
{
    const auto n = a.size(), m = b.size();
    QVector<QVector<int>> lcs(n + 1, QVector<int>(m + 1));
    for (qsizetype i = n - 1; i >= 0; --i) {
        for (qsizetype j = m - 1; j >= 0; --j) {
            lcs[i][j] = a[i] == b[j] ? lcs[i + 1][j + 1] + 1
                                      : qMax(lcs[i + 1][j], lcs[i][j + 1]);
        }
    }
    LineDiff result{QVector<bool>(n, true), QVector<bool>(m, true)};
    for (qsizetype i = 0, j = 0; i < n && j < m;) {
        if (a[i] == b[j]) {
            result.removed[i++] = result.added[j++] = false;
        } else if (lcs[i + 1][j] >= lcs[i][j + 1]) {
            ++i;
        } else {
            ++j;
        }
    }
    return result;
}

bool verifyDiff()
{
    std::mt19937 rng(220);
    auto lines = [&](int count, const QString& marker) {
        QStringList text;
        for (int i = 0; i < count; ++i) text.append(QString::number(rng() % 7));
        if (count) text.first() = text.last() = marker;
        return text;
    };
    const int lengths[] = {0, 1, 2, 17, 63, 64, 65, 127, 128, 129};
    for (int n : lengths) {
        for (int m : lengths) {
            const auto left = lines(n, "L"), right = lines(m, "R");
            const auto expected = reference(left, right);
            const auto actual = diffLines(left, right);
            if (actual.removed != expected.removed || actual.added != expected.added) return false;
        }
    }
    const auto trimmed = diffLines({"a", "b", "c", "d"}, {"a", "c", "b", "d"});
    return trimmed.removed == QVector<bool>{false, true, false, false}
        && trimmed.added == QVector<bool>{false, false, true, false};
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.flush();
}

bool verifyAliasedOutputs()
{
    QTemporaryDir temp;
    const QDir source(temp.filePath("source")), output(temp.filePath("output"));
    if (!temp.isValid() || !source.mkpath("A") || !source.mkpath("B") || !output.mkpath("A"))
        return false;
#ifdef Q_OS_WIN
    // Directory junctions work without the Windows symlink privilege.
    QProcess junction;
    junction.setWorkingDirectory(output.path());
    junction.start("cmd.exe", {"/d", "/c", "mklink", "/J", "B", "A"});
    if (!junction.waitForFinished() || junction.exitCode() != 0) return false;
#else
    if (!QFile::link(output.filePath("A"), output.filePath("B"))) return false;
#endif
    if (!writeFile(output.filePath("A/check"), "same")
        || miacode::chart_text::read(output.filePath("B/check")) != QStringLiteral("same"))
        return false;
    for (const QString& name : {QStringLiteral("A"), QStringLiteral("B")}) {
        if (!writeFile(source.filePath(name + "/maidata.txt"),
                       "&title=" + name.toUtf8() + "\n&inote_5=(120){4}1,||note\nE")
            || !writeFile(source.filePath(name + "/track.wav"), name.toUtf8())) return false;
    }
    const auto plan = collectJobs({source.path()}, output.path());
    if (!plan.errors.isEmpty() || plan.jobs.size() != 2
        || plan.jobs.first().resolvedOutputDir == plan.jobs.last().resolvedOutputDir) return false;
    CleanupOptions options;
    options.normalize = false;
    for (const auto& job : plan.jobs) {
        if (!processJob(job, options, true).written) return false;
    }
    for (const auto& job : plan.jobs) {
        const QDir dest(job.outputDir);
        const auto name = QDir(job.sourceDir).dirName();
        const auto chart = miacode::chart_text::read(dest.filePath("maidata.txt"));
        if (!chart || !chart->contains("&title=" + name)
            || miacode::chart_text::read(dest.filePath("track.wav")) != name) return false;
    }
    return true;
}

bool verifyFiles()
{
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const QDir input(dir.filePath("source")), output(dir.filePath("output"));
    if (!input.mkpath(".") || !output.mkpath(".")) return false;
    const ChartJob job{input.filePath("maidata.txt"), input.path(), output.path()};
    const QString chart = output.filePath("maidata.txt");
    const QString track = output.filePath("track.wav");
    const QByteArray data = QStringLiteral("&title=测试\n&inote_5=(120){4}1,2,||hidden\nE").toUtf8();
    const QByteArray bom("\xEF\xBB\xBF");
    if (!writeFile(input.filePath("track.wav"), "new-track")
        || !writeFile(job.chartPath, bom + data + "\xc3")
        || !writeFile(chart, "old-chart") || !writeFile(track, "old-track")) return false;
    CleanupOptions options;
    options.normalize = false;
    using miacode::chart_text::read;
    const auto bad = processJob(job, options, true);
    if (bad.status != JobResult::Status::Failed || bad.written || read(chart) != QStringLiteral("old-chart")
        || read(track) != QStringLiteral("old-track")) return false;
    if (!writeFile(job.chartPath, bom + data)) return false;
    // A later resource with an invalid destination cannot replace the old track.
    if (!writeFile(input.filePath("bg.jpg"), "cover") || !output.mkdir("bg.jpg")) return false;
    const auto conflict = processJob(job, options, true);
    if (conflict.status != JobResult::Status::Failed || conflict.written || !conflict.copiedFiles.isEmpty()
        || read(chart) != QStringLiteral("old-chart") || read(track) != QStringLiteral("old-track")
        || !output.rmdir("bg.jpg")) return false;
    ChartJob redirected = job;
    redirected.resolvedOutputDir = dir.filePath("different-destination");
    if (processJob(redirected, options, true).status != JobResult::Status::Failed) return false;
    redirected.outputDir = input.path();
    redirected.resolvedOutputDir = input.canonicalPath();
    if (processJob(redirected, options, true).status != JobResult::Status::Failed
        || read(job.chartPath) != QString::fromUtf8(data)) return false;
#ifdef Q_OS_UNIX
    if (!QFile::setPermissions(input.filePath("track.wav"), QFile::ReadOwner | QFile::WriteOwner))
        return false;
#endif
    const auto preview = processJob(job, options, false);
    if (preview.written || preview.report.removedComments != 1 || read(chart) != QStringLiteral("old-chart")
        || read(track) != QStringLiteral("old-track")) return false;
    const auto saved = processJob(job, options, true);
#ifdef Q_OS_UNIX
    if (QFile::permissions(track) != QFile::permissions(input.filePath("track.wav"))) return false;
#endif
    return saved.written && saved.status == JobResult::Status::Changed
        && read(output.filePath("bg.jpg")) == QStringLiteral("cover")
        && saved.cleanedText == preview.cleanedText && read(chart) == saved.cleanedText
        && saved.title == QStringLiteral("测试") && saved.difficultyCount == 1
        && read(track) == QStringLiteral("new-track") && read(job.chartPath) == QString::fromUtf8(data);
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (!verifyDiff()) return 1;
    if (!verifyFiles()) return 2;
    if (!verifyAliasedOutputs()) {
        fprintf(stderr, "Output aliases must keep separate charts and media\n");
        return 3;
    }
    return 0;
}
