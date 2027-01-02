#include "app/services/ChartWorkspaceFileService.h"
#include "app/runtime/document/DocumentRecovery.h"
#include "core/chart/ChartAssetPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>

namespace {

bool expect(bool condition, const QString& message, QTextStream& out)
{
    if (!condition) out << "FAIL: " << message << Qt::endl;
    return condition;
}

bool writeBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool verifyOpenSaveAndSaveAs(QTextStream& out)
{
    QTemporaryDir directory;
    const QString openedPath = directory.filePath(QStringLiteral("opened.txt"));
    const QString savedPath = directory.filePath(QStringLiteral("saved.txt"));
    const QString maidataPath = directory.filePath(QStringLiteral("maidata.txt"));
    const QByteArray bomSource("\xEF\xBB\xBF&lv_5=12\n&inote_5=(120){4}1,\n");
    if (!expect(directory.isValid() && writeBytes(openedPath, bomSource)
                    && writeBytes(maidataPath, bomSource),
                QStringLiteral("temporary document is prepared"), out)) return false;

    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    const auto opened = files.open(openedPath);
    bool ok = expect(opened.accepted && !workspace.snapshot().dirty
                         && workspace.snapshot().filePath == openedPath,
                     QStringLiteral("open decodes a BOM document and commits one clean workspace"), out);

    workspace.replaceActiveDifficultyChart(QStringLiteral("(120){4}2,"));
    const auto saved = files.save(5);
    QFile savedOpened(openedPath);
    if (!savedOpened.open(QIODevice::ReadOnly)) return false;
    ok &= expect(saved.accepted && !workspace.snapshot().dirty
                     && savedOpened.readAll().contains("(120){4}2,"),
                 QStringLiteral("save atomically writes the workspace and establishes its save point"), out);

    const auto savedAs = files.saveAs(savedPath, 0);
    ok &= expect(savedAs.accepted && workspace.snapshot().filePath == savedPath,
                 QStringLiteral("save as changes file identity only after a successful write"), out);

    const auto reopenedFromDirectory = files.open(directory.path());
    ok &= expect(reopenedFromDirectory.accepted
                     && workspace.snapshot().filePath == maidataPath,
                 QStringLiteral("opening a chart directory resolves its maidata.txt child"), out);

    // Saving one difficulty leaves the others on disk as they were. A single
    // question about "the document" cannot express that, which is why the
    // unsaved-changes flow walks the changed difficulties one at a time.
    const QString twoDifficulties =
        QStringLiteral("&lv_5=12\n&inote_5=(120){4}1,\n&lv_6=13\n&inote_6=(120){4}3,\n");
    const QString multiPath = directory.filePath(QStringLiteral("multi.txt"));
    ok &= expect(writeBytes(multiPath, twoDifficulties.toUtf8()),
                 QStringLiteral("a two-difficulty document is prepared"), out);
    ok &= expect(files.open(multiPath).accepted,
                 QStringLiteral("the two-difficulty document opens clean"), out);

    workspace.selectDifficulty(5);
    workspace.replaceActiveDifficultyChart(QStringLiteral("(120){4}5,"));
    workspace.selectDifficulty(6);
    workspace.replaceActiveDifficultyChart(QStringLiteral("(120){4}6,"));
    ok &= expect(workspace.snapshot().dirtyDifficultyIds.size() == 2,
                 QStringLiteral("both difficulties are reported changed"), out);

    ok &= expect(files.save(5).accepted, QStringLiteral("saving one difficulty succeeds"), out);
    QFile multiFile(multiPath);
    if (!multiFile.open(QIODevice::ReadOnly)) return false;
    const QByteArray afterSectionSave = multiFile.readAll();
    ok &= expect(afterSectionSave.contains("(120){4}5,")
                     && afterSectionSave.contains("(120){4}3,")
                     && !afterSectionSave.contains("(120){4}6,"),
                 QStringLiteral("only the saved difficulty reaches the file"), out);
    ok &= expect(workspace.snapshot().dirty
                     && workspace.snapshot().dirtyDifficultyIds == QVector<int>{6},
                 QStringLiteral("the other difficulty stays unsaved and still says so"), out);

    multiFile.close();
    ok &= expect(files.save(0).accepted && !workspace.snapshot().dirty,
                 QStringLiteral("a whole-document save succeeds"), out);
    multiFile.close();
    if (!multiFile.open(QIODevice::ReadOnly)) return false;
    const QByteArray afterWholeSave = multiFile.readAll();
    ok &= expect(afterWholeSave.contains("(120){4}5,")
                     && afterWholeSave.contains("(120){4}6,"),
                 QStringLiteral("a whole-document save writes every live difficulty"), out);
    return ok;
}

bool verifyOpenAcceptsEmptyInoteFile(QTextStream& out)
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("maidata.txt"));
    const QByteArray source =
        "&title=empty-slots\n&lv_2=\n&inote_2=\n&lv_5=12\n&inote_5=(120){4}1,\n";
    if (!expect(directory.isValid() && writeBytes(path, source),
                QStringLiteral("temporary empty-slot document is prepared"), out)) {
        return false;
    }

    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    const auto opened = files.open(path);
    return expect(opened.accepted && opened.error.isEmpty()
                      && !opened.issues.isEmpty()
                      && workspace.snapshot().hasDocument
                      && workspace.snapshot().activeDifficultyId == 5
                      && workspace.document().difficulty(2) != nullptr,
                  QStringLiteral("opening a file with empty inote slots loads the document"), out);
}

bool verifyFailedOpenRetainsWorkspace(QTextStream& out)
{
    miacode::ChartWorkspace workspace;
    workspace.openSource(QStringLiteral("&lv_5=12\n&inote_5=(120){4}1,\n"));
    miacode::ChartWorkspaceFileService files(workspace);
    const auto before = workspace.snapshot();
    const auto result = files.open(QStringLiteral("Z:/does-not-exist/maidata.txt"));
    const auto after = workspace.snapshot();
    return expect(!result.accepted && result.error == QLatin1String("open_failed")
                      && before.revision == after.revision && before.sourceText == after.sourceText,
                  QStringLiteral("failed open leaves the current workspace untouched"), out);
}

bool verifyOpenFileTypes(QTextStream& out)
{
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    const QByteArray source = "&title=synthetic\n&lv_5=12\n&inote_5=(120){4}1,E\n";
    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    workspace.openSource(QString::fromUtf8(source), directory.filePath(QStringLiteral("original.txt")), 5);
    workspace.replaceActiveDifficultyChart(QStringLiteral("(120){4}2,E"));
    const auto before = workspace.snapshot();
    bool ok = true;
    const QStringList unsupportedNames{QStringLiteral("视频 sample.mp4"), QStringLiteral("track.mp3"),
        QStringLiteral("cover.png"), QStringLiteral("archive.zip"), QStringLiteral("maidata.txt.exe"),
        QStringLiteral("no-extension")};
    for (const QString& name : unsupportedNames) {
        const QString path = directory.filePath(name);
        // Even valid chart content must not bypass the file-type boundary.
        if (!writeBytes(path, source)) return false;
        const auto result = files.open(path);
        const auto after = workspace.snapshot();
        ok &= expect(!result.accepted && result.error == QLatin1String("unsupported_file_type")
            && result.revision == before.revision && after.revision == before.revision
            && after.documentOpenGeneration == before.documentOpenGeneration
            && after.filePath == before.filePath && after.sourceText == before.sourceText
            && after.activeDifficultyId == before.activeDifficultyId && after.dirty == before.dirty,
            QStringLiteral("unsupported path %1 leaves the edited document untouched").arg(name), out);
    }
    ok &= expect(files.open(directory.filePath(QStringLiteral("missing.mp4"))).error
            == QLatin1String("unsupported_file_type"),
        QStringLiteral("unsupported file types are rejected before attempting a read"), out);
    for (const QString& name : {QStringLiteral("maidata.txt"), QStringLiteral("chart.simai"),
                               QStringLiteral("大写 文件.TXT"), QStringLiteral("chart.SiMaI")}) {
        const QString path = directory.filePath(name);
        if (!writeBytes(path, source)) return false;
        ok &= expect(files.open(path).accepted && workspace.document().title == QLatin1String("synthetic"),
                     QStringLiteral("supported path %1 still opens").arg(name), out);
    }
    ok &= expect(files.open(directory.path()).accepted
        && workspace.snapshot().filePath == directory.filePath(QStringLiteral("maidata.txt")),
        QStringLiteral("opening a chart directory still resolves maidata.txt"), out);
    return ok;
}

QByteArray readBytes(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool verifySavedLineEndings(QTextStream& out)
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("maidata.txt"));
    const QString copy = directory.filePath(QStringLiteral("copy.simai"));
    const QString created = directory.filePath(QStringLiteral("created.txt"));
    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    if (!directory.isValid() || !writeBytes(path, "&title=Mix\r\n&lv_5=14\r\n&inote_5=(150){4}1,E\r\n")
        || !files.open(path).accepted) return false;

    // Mix existing LF lines with Windows input, including an intentional blank line.
    const QString edited = QStringLiteral("(150){4}1,\r\n2,\n|| Intro\r\n\r\n3,\r\nE");
    const QString expected = QStringLiteral("(150){4}1,\n2,\n|| Intro\n\n3,\nE");
    if (!workspace.replaceActiveDifficultyChart(edited).accepted || !files.save(5).accepted) return false;
    const QByteArray saved = readBytes(path);
    QByteArray body = expected.toUtf8();
#ifdef Q_OS_WIN
    body.replace("\n", "\r\n");
#endif
    bool ok = expect(saved.endsWith("&inote_5=" + body) && !saved.contains("\r\r\n"),
                     QStringLiteral("each chart line break is encoded exactly once"), out);
    ok &= expect(files.saveAs(copy, 0).accepted && readBytes(copy) == saved && !workspace.snapshot().dirty,
                 QStringLiteral("save as keeps the same line endings and clean save point"), out);
    ok &= expect(files.createEmptyDocument(created, workspace.document()).accepted && readBytes(created) == saved,
                 QStringLiteral("creating a chart writes the same native line endings"), out);
    ok &= expect(files.open(copy).accepted && workspace.document().difficulty(5) != nullptr
                     && workspace.document().difficulty(5)->chart == expected
                     && files.save(0).accepted && readBytes(copy) == saved,
                 QStringLiteral("reopening and saving preserves intentional blank lines byte for byte"), out);
    return ok;
}

bool verifyProjectSaveAs(QTextStream& out, miacode::ChartDocumentOrigin origin)
{
    QTemporaryDir directory;
    const QDir source(directory.filePath(QStringLiteral("source")));
    const QDir target(directory.filePath(QStringLiteral("target")));
    const QString original = source.filePath(QStringLiteral("maidata.txt"));
    const QString saved = target.filePath(QStringLiteral("copy.simai"));
    if (!QDir().mkpath(source.filePath(QStringLiteral(".miacode")))
        || !QDir().mkpath(source.filePath(QStringLiteral("videos")))
        || !QDir().mkpath(target.filePath(QStringLiteral(".miacode")))) return false;
    const QByteArray chart = "&title=Online\n&video=videos/custom.mp4\n&lv_5=12\n&inote_5=(120){4}1,E\n";
    const QStringList resources{QStringLiteral("track.flac"), QStringLiteral("bg.jpg"),
        QStringLiteral("pv.mp4"), QStringLiteral("videos/custom.mp4"),
        QStringLiteral(".miacode/preferences.json"), QStringLiteral(".miacode/miacode_settings.json")};
    if (!writeBytes(original, chart)) return false;
    for (const QString& resource : resources) {
        if (!writeBytes(source.filePath(resource), resource.toUtf8())) return false;
    }
    if (!writeBytes(target.filePath(QStringLiteral("track.mp3")), "old track")
        || !writeBytes(target.filePath(QStringLiteral(".miacode/preferences.json")), "old settings")) return false;
    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    if (!files.open(original, origin).accepted) return false;
    const auto generation = workspace.snapshot().documentOpenGeneration;
    workspace.replaceActiveDifficultyChart(QStringLiteral("(120){4}2,E"));
    if (origin == miacode::ChartDocumentOrigin::NetPreview
        && !expect(!files.save(0).accepted && !files.saveAs(original, 0).accepted,
                   QStringLiteral("preview saving establishes a separate local project"), out)) return false;
    bool ok = expect(files.saveAs(saved, 0).accepted && !workspace.isNetPreview()
        && workspace.snapshot().documentOpenGeneration == generation
        && readBytes(saved).contains("(120){4}2,E"),
        QStringLiteral("save as preserves the document and its generation"), out);
    for (const QString& resource : resources) {
        ok &= expect(readBytes(target.filePath(resource)) == readBytes(source.filePath(resource)),
                     QStringLiteral("save as carries %1").arg(resource), out);
    }
    ok &= expect(miacode::chart_assets::resolveTrackPath(saved) == target.filePath(QStringLiteral("track.flac"))
        && miacode::chart_assets::resolveChartVideoPath(saved, workspace.document().videoPath)
            == target.filePath(QStringLiteral("videos/custom.mp4")),
        QStringLiteral("saved media resolves in the target project"), out);
    QDir(source.path()).removeRecursively();
    ok &= expect(files.open(saved).accepted
        && miacode::chart_assets::resolveTrackPath(saved) == target.filePath(QStringLiteral("track.flac"))
        && miacode::chart_assets::resolveChartVideoPath(saved, workspace.document().videoPath)
            == target.filePath(QStringLiteral("videos/custom.mp4")),
        QStringLiteral("saved project reopens with media after its source is removed"), out);
    return ok;
}

bool verifyExternalVideoSaveAs(QTextStream& out)
{
    QTemporaryDir directory;
    const QDir source(directory.filePath(QStringLiteral("source")));
    const QString external = directory.filePath(QStringLiteral("external.mp4"));
    const QString original = source.filePath(QStringLiteral("maidata.txt"));
    const QString saved = directory.filePath(QStringLiteral("target/maidata.txt"));
    QDir().mkpath(source.path());
    if (!writeBytes(external, "external video") || !writeBytes(original,
        (QStringLiteral("&video=%1\n&lv_5=12\n&inote_5=(120){4}1,E\n").arg(external)).toUtf8())) return false;
    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    if (!files.open(original).accepted) return false;
    const auto revision = workspace.snapshot().revision;
    bool ok = expect(files.saveAs(saved, 5).accepted && !workspace.snapshot().dirty
        && workspace.snapshot().revision == revision + 1
        && workspace.document().videoPath == QLatin1String("media/external.mp4"),
        QStringLiteral("section save relocates external video in one workspace transaction"), out);
    QFile::remove(external);
    ok &= expect(files.open(saved).accepted
        && readBytes(miacode::chart_assets::resolveChartVideoPath(saved, workspace.document().videoPath)) == "external video",
        QStringLiteral("external video becomes an independent local resource"), out);
    return ok;
}

bool verifyFailedProjectSaveAs(QTextStream& out)
{
    QTemporaryDir directory;
    const QDir source(directory.filePath(QStringLiteral("source")));
    const QDir target(directory.filePath(QStringLiteral("target")));
    QDir().mkpath(source.filePath(QStringLiteral(".miacode")));
    // A directory at a resource's destination forces a failure after the track replacement.
    QDir().mkpath(target.filePath(QStringLiteral("bg.jpg")));
    const QString original = source.filePath(QStringLiteral("maidata.txt"));
    const QString saved = target.filePath(QStringLiteral("maidata.txt"));
    if (!writeBytes(original, "&lv_5=12\n&inote_5=(120){4}1,E\n")
        || !writeBytes(source.filePath(QStringLiteral("track.mp3")), "new track")
        || !writeBytes(source.filePath(QStringLiteral("bg.jpg")), "new background")
        || !writeBytes(target.filePath(QStringLiteral("track.mp3")), "old track")
        || !writeBytes(saved, "old chart")) return false;
    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    if (!files.open(original, miacode::ChartDocumentOrigin::NetPreview).accepted) return false;
    workspace.replaceActiveDifficultyChart(QStringLiteral("(120){4}2,E"));
    const auto before = workspace.snapshot();
    const auto result = files.saveAs(saved, 0);
    return expect(!result.accepted && workspace.isNetPreview()
        && workspace.snapshot().filePath == before.filePath
        && workspace.snapshot().revision == before.revision
        && workspace.snapshot().dirty == before.dirty
        && readBytes(target.filePath(QStringLiteral("track.mp3"))) == "old track"
        && readBytes(saved) == "old chart"
        && readBytes(source.filePath(QStringLiteral("track.mp3"))) == "new track",
        QStringLiteral("resource failure restores the target and preserves the source workspace"), out);
}

bool verifySavedFieldsAndDifficultyStructure(QTextStream& out)
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("maidata.txt"));
    if (!directory.isValid() || !writeBytes(path,
        "&title=old\n&artist=old\n&first=0\n&des_3=old name\n"
        "&lv_5=12\n&inote_5=(120){4}1,E\n&lv_6=13\n&inote_6=(120){4}2,E\n"
        "&lv_7=\n&des_7=\n&inote_7=\n")) return false;
    miacode::ChartWorkspace workspace;
    miacode::ChartWorkspaceFileService files(workspace);
    if (!files.open(path).accepted) return false;
    workspace.updateDocumentField(miacode::ChartWorkspaceDocumentField::Title, "new");
    workspace.updateDocumentField(miacode::ChartWorkspaceDocumentField::Artist, "new artist");
    workspace.updateDocumentField(miacode::ChartWorkspaceDocumentField::First, "0.125");
    workspace.updateDifficultyField(5, miacode::ChartWorkspaceDifficultyField::Level, "14");
    workspace.setDesignerForSlot(5, "new slot");
    workspace.setDesignerForSlot(7, "Alice");
    workspace.replaceExtraFields("&wholebpm=180\n&custom_3=kept\n&another=new", "6");
    workspace.replaceDifficultyChart(5, "(120){4}3,E\n");
    workspace.replaceDifficultyChart(6, "(120){4}4,E");
    bool ok = expect(files.save(miacode::ChartWorkspace::MetadataSection).accepted,
                     QStringLiteral("metadata save succeeds with multiple field groups"), out);
    const auto metadata = SimaiDocument::fromText(QString::fromUtf8(readBytes(path)));
    ok &= expect(metadata.title == "new" && metadata.artist == "new artist" && metadata.first == "0.125"
        && metadata.difficulty(5)->level == "14" && metadata.designerForSlot(5) == "new slot"
        && metadata.difficulty(7) != nullptr && metadata.designerForSlot(7) == "Alice"
        && metadata.difficulty(3) == nullptr && readBytes(path).contains("&custom_3=kept")
        && readBytes(path).contains("&another=new") && readBytes(path).contains("&clock_count=6")
        && readBytes(path).contains("&wholebpm=180") && !workspace.metadataDirty()
        && metadata.difficulty(5)->chart == "(120){4}1,E"
        && metadata.difficulty(6)->chart == "(120){4}2,E",
        QStringLiteral("metadata preserves named empty slots and unknown fields without saving chart drafts"), out);
    ok &= expect(files.save(5).accepted && workspace.snapshot().dirtyDifficultyIds == QVector<int>{6}
        && QString::fromUtf8(readBytes(path)).replace("\r\n", "\n").contains("&inote_5=(120){4}3,E\n\n")
        && files.save(0).accepted && !workspace.snapshot().dirty
        && QString::fromUtf8(readBytes(path)).replace("\r\n", "\n") == workspace.snapshot().sourceText,
        QStringLiteral("section and whole saves establish the exact written save point"), out);
    ok &= expect(files.open(path).accepted && workspace.document().difficulty(7) != nullptr
        && workspace.document().difficulty(3) == nullptr,
        QStringLiteral("reopening preserves saved difficulty structure"), out);
    workspace.addDifficulty(3);
    workspace.setDesignerForSlot(3, "new name");
    workspace.updateDifficultyField(3, miacode::ChartWorkspaceDifficultyField::Level, "10");
    ok &= expect(files.save(miacode::ChartWorkspace::MetadataSection).accepted
        && workspace.document().standaloneDesignerIds().isEmpty()
        && readBytes(path).contains("&des_3=new name"),
        QStringLiteral("an added difficulty exclusively owns its adopted designer"), out);
    workspace.removeDifficulty(3);
    ok &= expect(files.save(miacode::ChartWorkspace::MetadataSection).accepted
        && !readBytes(path).contains("&des_3=") && !readBytes(path).contains("&inote_3=")
        && workspace.document().designerForSlot(3).isEmpty(),
        QStringLiteral("deleting an adopted difficulty never writes its old designer"), out);
    return ok;
}

std::optional<QString> readSavedChart(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return std::nullopt;
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) return std::nullopt;
    return miacode::ChartWorkspaceFileService::decodeDocumentText(bytes);
}

bool verifyRecoveryTransitions(QTextStream& out)
{
    using namespace miacode;
    using namespace miacode::runtime::document_detail;
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const QString chart = dir.filePath("maidata.txt");
    const QString backup = dir.filePath("chart.bak");
    const QString history = dir.filePath("history");
    const QByteArray damaged = QByteArray::fromHex("efbbbf26696e6f74655f353dc3");
    ChartWorkspace workspace;
    ChartWorkspaceFileService files(workspace);
    workspace.openSource("&inote_5=(120){4}1,\n&inote_6=(120){4}2,", chart, 5);
    const QString baseline = workspace.savedSourceText();
    const QString original = workspace.document().difficulty(5)->chart;
    const auto restore = [&]() -> std::optional<RestoreResult> {
        const auto bytes = readSnapshotBytes(backup);
        const auto candidate = bytes ? parseBackup(*bytes, false) : std::nullopt;
        if (!candidate) return std::nullopt;
        return restoreBackup(workspace, *candidate, history);
    };
    const auto requested = workspace.state();
    auto other = requested;
    other.filePath = dir.filePath("another.txt");
    if (!expect(restoreRequestIsCurrent(requested, workspace.state())
                    && !restoreRequestIsCurrent(requested, other),
                QStringLiteral("backup confirmation belongs to its original chart path"), out))
        return false;
    other = requested;
    ++other.documentOpenGeneration;
    if (!expect(!restoreRequestIsCurrent(requested, other),
                QStringLiteral("reopening the same path invalidates an outstanding restore"), out))
        return false;
    workspace.replaceActiveDifficultyChart("(120){4}3,");
    const auto draft = workspace.snapshot();
    if (!expect(!restoreRequestIsCurrent(requested, draft),
                QStringLiteral("typing while the restore prompt is open invalidates it"), out))
        return false;
    if (!writeBytes(backup, draft.sourceText.toUtf8())) return false;
    if (!expect(needsRecoverySnapshot(draft)
                    && !needsAutosaveReset(draft, false, false, baseline, workspace.savedSourceText())
                    && restore() == RestoreResult::ChartReadFailed
                    && workspace.state().revision == draft.revision && !QFile::exists(chart),
                QStringLiteral("a missing chart cannot turn a matching draft into a save point"), out))
        return false;
    if (!expect(writeBytes(chart, damaged)
                    && restore() == RestoreResult::ChartReadFailed
                    && workspace.state().revision == draft.revision && workspace.state().dirty
                    && workspace.savedSourceText() == baseline
                    && workspace.snapshot().sourceText == draft.sourceText
                    && readBytes(chart) == damaged && readBytes(backup) == draft.sourceText.toUtf8(),
                QStringLiteral("a damaged chart keeps the draft, original bytes and backup intact"), out))
        return false;
    if (!expect(writeBytes(chart, baseline.toUtf8()) && writeBytes(backup, damaged)
                    && !restore().has_value()
                    && workspace.state().revision == draft.revision && readBytes(backup) == damaged,
                QStringLiteral("invalid backup bytes do not replace the workspace"), out)) return false;

    workspace.replaceActiveDifficultyChart(original);
    if (!expect(!workspace.state().dirty && !needsRecoverySnapshot(workspace.state())
                    && needsAutosaveReset(workspace.state(), true, false, baseline, workspace.savedSourceText()),
                QStringLiteral("undo back to the save point clears the last crash snapshot"), out))
        return false;
    workspace.replaceDifficultyChart(5, "(120){4}4,");
    workspace.replaceDifficultyChart(6, "(120){4}5,");
    if (!files.save(5).accepted) return false;
    const auto partial = workspace.snapshot();
    const QString partialReference = workspace.savedSourceText();
    if (!expect(needsAutosaveReset(partial, true, false, baseline, partialReference)
                    && needsRecoverySnapshot(partial) && partial.dirtyDifficultyIds == QVector<int>{6}
                    && readSavedChart(chart) == partialReference && partialReference != partial.sourceText,
                QStringLiteral("partial save advances the disk baseline but keeps the other draft"), out))
        return false;
    if (!files.save(0).accepted) return false;
    const QString saved = workspace.savedSourceText();
    if (!expect(needsAutosaveReset(workspace.state(), true, false, partialReference, saved)
                    && !needsRecoverySnapshot(workspace.state()) && saved == partial.sourceText,
                QStringLiteral("a full save clears crash recovery and advances the reference"), out))
        return false;
    if (!expect(writeBytes(backup, draft.sourceText.toUtf8())
                    && restore() == RestoreResult::Loaded
                    && needsRecoverySnapshot(workspace.state()) && workspace.savedSourceText() == saved
                    && workspace.snapshot().sourceText == draft.sourceText && readSavedChart(chart) == saved,
                QStringLiteral("restoring republishes the draft against the actual on-disk baseline"), out))
        return false;
    const auto prior = workspace.state();
    int restoredSignals = 0;
    bool sawCleanDraft = false;
    const auto connection = QObject::connect(&workspace, &ChartWorkspace::changed, &workspace,
        [&](quint64) {
            ++restoredSignals;
            sawCleanDraft |= !workspace.state().dirty || workspace.savedSourceText() != saved;
        });
    const bool opened = writeBytes(backup, "&inote_5=(120){4}1h[")
        && restore() == RestoreResult::Loaded;
    QObject::disconnect(connection);
    if (!expect(opened && restoredSignals == 1 && !sawCleanDraft
                    && workspace.state().documentOpenGeneration == prior.documentOpenGeneration
                    && workspace.document().difficulty(5) != nullptr
                    && workspace.document().difficulty(5)->chart.endsWith("1h["),
                QStringLiteral("unfinished draft and disk baseline are published atomically"), out))
        return false;
    workspace.openSource(baseline, chart, 5, ChartDocumentOrigin::NetPreview);
    workspace.replaceActiveDifficultyChart("(120){4}6,");
    if (!expect(!needsRecoverySnapshot(workspace.state()),
                QStringLiteral("network previews never publish a local recovery snapshot"), out))
        return false;
    workspace.closeDocument();
    return expect(!restoreRequestIsCurrent(requested, workspace.state()),
                  QStringLiteral("a closed workspace rejects a pending restore"), out);
}

bool verifyRestoreOriginal(QTextStream& out)
{
    using namespace miacode;
    using namespace miacode::runtime::document_detail;
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const auto chart = dir.filePath("maidata.txt");
    const auto other = dir.filePath("other.txt");
    const QDir history(dir.filePath("history"));
    const auto backup = parseBackup("&inote_5=(120){4}3,", false);
    ChartWorkspace workspace;
    ChartWorkspaceFileService files(workspace);
    if (!backup || !writeBytes(chart, "&title=Demo") || !files.open(chart).accepted) return false;
    const auto opened = workspace.snapshot().sourceText;
    if (restoreBackup(workspace, *backup, history.path()) != RestoreResult::Loaded) return false;
    const auto copies = history.entryList({"*.before-restore-disk.bak"}, QDir::Files);
    if (copies.size() != 1) return false;
    const auto bytes = readBytes(history.filePath(copies.first()));
    const auto original = parseBackup(bytes, true);
    bool ok = expect(bytes == "&title=Demo" && original && !parseBackup(bytes, false)
                         && restoreBackup(workspace, *original, history.path()) == RestoreResult::Loaded
                         && workspace.snapshot().sourceText == opened && readBytes(chart) == bytes,
                     QStringLiteral("a title-only disk copy reopens from history, but a truncated draft fails"), out);
    if (!writeBytes(chart, "&title=Original\n&inote_5=(120){4}1,") || !files.open(chart).accepted
        || !workspace.replaceDifficultyChart(5, "(120){4}6,1,")) return false;
    const auto draft = workspace.snapshot().sourceText;
    const QByteArray external = "&title=Other editor\n&inote_5=(120){4}8,";
    if (restoreBackup(workspace, *backup, history.path()) != RestoreResult::Loaded
        || !writeBytes(chart, external) || !workspace.revertDifficultyChart(0).accepted) return false;
    const auto revision = workspace.state().revision;
    ok &= expect(!workspace.restorePending() && workspace.state().dirty
                     && files.save(0).error == "restore_source_changed"
                     && files.save(5).error == "restore_source_changed"
                     && files.save(ChartWorkspace::MetadataSection).error == "restore_source_changed"
                     && files.saveAs(chart, 0).error == "restore_source_changed"
                     && workspace.state().revision == revision && workspace.snapshot().sourceText == draft
                     && readBytes(chart) == external,
                 QStringLiteral("discarding a restore still protects external edits from every save path"), out);
    if (!ok) return false;
    const auto reference = workspace.savedSourceText();
    if (!expect(restoreBackup(workspace, *backup, history.path()) == RestoreResult::Loaded
                    && workspace.savedSourceText() == reference
                    && workspace.revertDifficultyChart(0).accepted
                    && files.save(0).error == "restore_source_changed" && readBytes(chart) == external,
                QStringLiteral("trying another backup cannot accept an external change as the saved original"), out))
        return false;
    return expect(files.saveAs(other, 0).accepted && !workspace.hasRestoreSource()
                      && readSavedChart(other) == draft
                      && workspace.replaceDifficultyChart(5, "(120){4}7,") && files.save(5).accepted
                      && readBytes(chart) == external
                      && restoreBackup(workspace, *backup, history.path()) == RestoreResult::Loaded
                      && files.open(chart).accepted && !workspace.hasRestoreSource()
                      && workspace.replaceDifficultyChart(5, "(120){4}2,") && files.save(0).accepted,
                  QStringLiteral("Save As and reload end the original file guard"), out);
}

bool verifyProtectedRestore(QTextStream& out)
{
    using namespace miacode;
    using namespace miacode::runtime::document_detail;
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const auto chart = dir.filePath("maidata.txt");
    const auto alternate = dir.filePath("recovered.txt");
    const QDir history(dir.filePath("history"));
    const QByteArray original = "\xEF\xBB\xBF&title=Original\r\n&inote_5=(120){4}1,\r\n&inote_6=(120){4}2,";
    const auto backup = parseBackup("&title=Older\n&inote_5=(120){4}3,", false);
    ChartWorkspace workspace;
    ChartWorkspaceFileService files(workspace);
    if (!expect(backup && writeBytes(chart, original)
                    && files.open(chart, ChartDocumentOrigin::Local, 6).accepted
                    && workspace.replaceDifficultyChart(6, "(120){4}7h["),
                QStringLiteral("prepare a live unfinished chart and a backup missing that difficulty"), out))
        return false;
    const auto draft = workspace.snapshot();
    if (!expect(!parseBackup("&title=truncated\n&inote_5", false)
                    && !parseBackup("&lv_5=12", false)
                    && parseBackup("&lv_5=12", true)
                    && restoreBackup(workspace, *backup, chart) == RestoreResult::SnapshotFailed
                    && workspace.state().revision == draft.revision && !workspace.restorePending()
                    && readBytes(chart) == original && workspace.snapshot().sourceText == draft.sourceText,
                QStringLiteral("invalid snapshots and unwritable history never replace the draft"), out))
        return false;
    if (!expect(restoreBackup(workspace, *backup, history.path()) == RestoreResult::Loaded
                    && workspace.restorePending() && needsRecoverySnapshot(workspace.state())
                    && workspace.document().difficulty(6) == nullptr && workspace.state().activeDifficultyId == 5,
                QStringLiteral("restore holds back changes to difficulty structure"), out)) return false;
    const auto disks = history.entryList({"*.before-restore-disk.bak"}, QDir::Files);
    const auto drafts = history.entryList({"*.before-restore-draft.bak"}, QDir::Files);
    if (!expect(disks.size() == 1 && drafts.size() == 1
                    && readBytes(history.filePath(disks.first())) == original
                    && readBytes(history.filePath(drafts.first())) == draft.sourceText.toUtf8(),
                QStringLiteral("both original bytes and unsaved draft survive a restore"), out)) return false;
    const auto restored = workspace.snapshot();
    if (!expect(files.save(5).error == "restore_requires_full_save"
                    && files.save(ChartWorkspace::MetadataSection).error == "restore_requires_full_save"
                    && !workspace.markSectionSaved(5) && !workspace.rebindSavePoint(restored.sourceText)
                    && workspace.state().revision == restored.revision && readBytes(chart) == original,
                QStringLiteral("partial saves and rebinding cannot bypass confirmation"), out)) return false;
    const auto disk = parseBackup(original, true);
    if (!expect(disk && disk->difficulty(5) && restoreBackup(workspace, *disk, history.path()) == RestoreResult::Loaded
                    && workspace.replaceDifficultyChart(5, "(120){4}8,")
                    && needsRecoverySnapshot(workspace.state())
                    && workspace.replaceDifficultyChart(5, disk->difficulty(5)->chart)
                    && workspace.state().dirty && workspace.restorePending() && !needsRecoverySnapshot(workspace.state())
                    && needsAutosaveReset(workspace.state(), true, false, workspace.savedSourceText(),
                                          workspace.savedSourceText())
                    && workspace.snapshot().sourceText == workspace.savedSourceText(),
                QStringLiteral("undo after restore expires stale autosaves without bypassing confirmation"), out))
        return false;
    if (!expect(workspace.revertDifficultyChart(0).accepted && !workspace.restorePending()
                    && needsRecoverySnapshot(workspace.state())
                    && workspace.snapshot().sourceText == draft.sourceText && workspace.state().activeDifficultyId == 6
                    && workspace.state().dirty && readBytes(chart) == original,
                QStringLiteral("discarding repeated restores returns to the original unsaved draft"), out))
        return false;
    const QByteArray external = "&title=External\n&inote_5=8,";
    if (!expect(restoreBackup(workspace, *backup, history.path()) == RestoreResult::Loaded
                    && writeBytes(chart, external) && files.save(0).error == "restore_source_changed"
                    && files.saveAs(chart, 0).error == "restore_source_changed" && readBytes(chart) == external,
                QStringLiteral("saving to a changed original never overwrites external edits"), out)) return false;
    if (!expect(QFile::rename(chart, dir.filePath("moved.txt"))
                    && files.targetsCurrentFile(chart) && !files.targetsCurrentFile(alternate)
                    && files.save(0).error == "restore_source_changed" && !QFileInfo::exists(chart)
                    && workspace.restorePending() && workspace.snapshot().sourceText == restored.sourceText,
                QStringLiteral("a missing original must not be silently recreated"), out)) return false;
    const auto copy = files.saveAs(alternate, 0);
    if (!expect(copy.accepted && !workspace.restorePending() && !workspace.state().dirty
                    && readSavedChart(alternate) == restored.sourceText,
                QStringLiteral("Save As retains the restored chart after the original disappears (%1)").arg(copy.error),
                out)) return false;
    return expect(restoreBackup(workspace, *disk, history.path()) == RestoreResult::Loaded
                   && files.save(0).accepted && !workspace.restorePending() && !workspace.state().dirty
                   && readSavedChart(alternate) == disk->toText()
                   && files.open(alternate).accepted && workspace.document().difficulty(6) != nullptr,
                  QStringLiteral("a confirmed whole save writes every difficulty and clears restore protection"), out);
}

// Leave two real per-process markers for the parent to claim after this process exits.
int writeInterruptedSession(const QString& config, const QString& saved, const QString& draft)
{
    using namespace miacode::crash_recovery;
    QCoreApplication::setApplicationName(config);
    setSessionMarkerEnabled(true);
    const QDir sessions(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                        + QStringLiteral("/sessions"));
    const auto marker = sessions.filePath(QStringLiteral("session-%1.marker")
                                         .arg(QCoreApplication::applicationPid()));
    using namespace miacode;
    using namespace miacode::runtime::document_detail;
    ChartWorkspace workspace;
    ChartWorkspaceFileService files(workspace);
    const QString raw = "&inote_5=(120){4}1,2,\nE\n&inote_6=(120){4}4,5,\nE";
    if (!workspace.openSource(raw, saved, 5).accepted || !files.save(0).accepted) return 1;
    const QString baseline = workspace.savedSourceText();
    workspace.replaceDifficultyChart(5, "(120){4}6,1,");
    updateSessionMarker(saved, true);
    // Save a newer edit before the debounced backup runs again.
    workspace.replaceDifficultyChart(5, "(120){4}6,2,");
    if (!files.save(0).accepted || needsRecoverySnapshot(workspace.snapshot())
        || !needsAutosaveReset(workspace.snapshot(), true, false, baseline, workspace.savedSourceText())) return 2;
    updateSessionMarker(saved);
    if (!QFile::copy(marker, sessions.filePath(QStringLiteral("session-saved.marker")))) return 3;

    // Save only difficulty 6. Keep 5 in the fallback, then undo it back to disk.
    if (!workspace.openSource(raw, draft, 5).accepted || !files.save(0).accepted) return 4;
    const QString original = workspace.document().difficulty(5)->chart;
    const QString prior = workspace.savedSourceText();
    workspace.replaceDifficultyChart(5, "(120){4}6,1,");
    workspace.replaceDifficultyChart(6, "(120){4}7,7,");
    if (!files.save(6).accepted) return 5;
    const auto partial = workspace.snapshot();
    const QString reference = workspace.savedSourceText();
    if (!needsAutosaveReset(partial, true, false, prior, reference) || !needsRecoverySnapshot(partial)
        || partial.dirtyDifficultyIds != QVector<int>{5} || !reference.contains("7,7,")
        || !partial.sourceText.contains("6,1,") || !partial.sourceText.contains("7,7,")) return 6;
    workspace.replaceDifficultyChart(5, original);
    if (needsRecoverySnapshot(workspace.snapshot())
        || !needsAutosaveReset(workspace.snapshot(), true, false, reference, workspace.savedSourceText())) return 7;
    // Redo leaves the pending draft recoverable again.
    workspace.replaceDifficultyChart(5, "(120){4}6,1,");
    if (!needsRecoverySnapshot(workspace.snapshot())) return 8;
    for (int i = 0; i < 4; ++i) {
        updateSessionMarker(draft + QString::number(i), true);
        if (!QFile::copy(marker, sessions.filePath(QStringLiteral("session-crash%1.marker").arg(i))))
            return 10;
    }
    // Recovered A must survive a second interruption until B and its marker
    // are both durable. Never remove a different snapshot written meanwhile.
    const QString recovered = draft + ".recovered";
    const auto crash = crashRecoveryFilePath(recovered);
    const QByteArray a = "&inote_5=(120){4}6,1,";
    const QByteArray b = "&inote_5=(120){4}8,3,";
    if (!prepareForChart(recovered) || !writeBytes(crash, a)) return 11;
    HandledCrash snapshot{recovered, a};
    setSessionMarkerEnabled(false);
    snapshot.autosaveCommitted(recovered);
    if (readBytes(crash) != a) return 12;
    setSessionMarkerEnabled(true);
    if (!writeBytes(recovered + ".bak", b)) return 13;
    snapshot.autosaveCommitted(recovered);
    if (QFile::exists(crash)
        || !QFile::copy(marker, sessions.filePath(QStringLiteral("session-recovered.marker"))))
        return 14;
    snapshot = {draft, a};
    if (!prepareForChart(draft) || !writeBytes(crashRecoveryFilePath(draft), b)) return 15;
    snapshot.autosaveCommitted(draft);
    if (readBytes(crashRecoveryFilePath(draft)) != b || !deleteRecoveryFile(draft)) return 16;
    updateSessionMarker(draft, true);
    return QFileInfo::exists(marker) ? 0 : 9;
}

bool verifyCliRecovery(const QString& executable, QTextStream& out)
{
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const auto chart = dir.filePath("maidata.txt");
    const auto output = dir.filePath("output.mp4");
    const auto recovery = miacode::crash_recovery::crashRecoveryFilePath(chart);
    const QByteArray disk = "&title=Original\n&inote_5=(120){4}1,";
    const QByteArray draft = "&title=Unsaved\n&inote_5=(120){4}7h[";
    if (!writeBytes(chart, disk) || !QDir().mkpath(QFileInfo(recovery).absolutePath())
        || !writeBytes(recovery, draft)) return false;

    // A missing difficulty exits before FFmpeg starts, including on headless CI.
    QProcess cli;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("MIACODE_LOG_DIR", dir.filePath("logs"));
    cli.setProcessEnvironment(env);
    cli.setWorkingDirectory(dir.path());
    cli.start(executable, {"--export-video", "--chart", chart, "--difficulty", "REM", "--output", output});
    if (!expect(cli.waitForFinished(15000) && cli.exitStatus() == QProcess::NormalExit
                    && cli.exitCode() == 1 && cli.readAllStandardError().contains("requested=REM available=MAS"),
                QStringLiteral("CLI reports a missing difficulty and shuts down cleanly"), out)) return false;
    return expect(readBytes(recovery) == draft && readBytes(chart) == disk && !QFile::exists(output),
                  QStringLiteral("CLI failure leaves the chart and the editor's recovery file intact"), out);
}

bool verifyInterruptedSession(QTextStream& out)
{
    using namespace miacode::crash_recovery;
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const QString saved = dir.filePath(QStringLiteral("saved.txt"));
    const QString draft = dir.filePath(QStringLiteral("draft.txt"));
    const QString config = QStringLiteral("MiaCode-recovery-") + QDir(dir.path()).dirName();
    QCoreApplication::setApplicationName(config);
    if (!expect(QProcess::execute(QCoreApplication::applicationFilePath(),
                                 {QStringLiteral("--write-session"), config, saved, draft}) == 0,
                QStringLiteral("write interrupted session"), out)) return false;
    using miacode::runtime::document_detail::takeInterruptedDraft;
    const QString latest = dir.filePath(QStringLiteral("latest.bak"));
    if (!writeBytes(latest, "(120){4}1,")) return false;
    setSessionMarkerEnabled(true);
    const QByteArray samples[] = {{}, QByteArray::fromHex("efbbbf26696e6f74655f353dc3"),
                                  "corrupt", "&inote_5=(120){4}1h["};
    bool recoveryOk = true;
    for (int i = 0; i < 4; ++i) {
        const auto path = draft + QString::number(i);
        const auto crash = crashRecoveryFilePath(path);
        if (!prepareForChart(path) || !writeBytes(crash, samples[i])) return false;
        recoveryOk &= expect(takeInterruptedDraft(path, latest) == (i == 3 ? crash : latest)
                                && readBytes(crash) == samples[i],
                            QStringLiteral("recover the newest usable interrupted draft, case %1").arg(i), out);
    }
    const auto recovered = draft + ".recovered";
    const auto next = takeInterruptedDraft(recovered, recovered + ".bak");
    recoveryOk &= expect(next == recovered + ".bak" && readBytes(next) == "&inote_5=(120){4}8,3,",
                         QStringLiteral("a new interrupted session offers B after restoring A"), out);
    const QDir profile(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
    const auto marker = profile.filePath(QStringLiteral("sessions/session-%1.marker")
                                         .arg(QCoreApplication::applicationPid()));
    updateSessionMarker(draft);
    const bool ok = takeInterruptedDraft(saved, latest).isEmpty()
        && takeInterruptedDraft(draft, latest) == latest
        && expect(readBytes(marker).contains("autosave=1"),
                  QStringLiteral("another interruption during confirmation still offers the rolling backup"), out)
        && takeInterruptedDraft(draft, latest).isEmpty()
        && prepareForChart(saved) && writeBytes(crashRecoveryFilePath(saved), "(120){4}2,")
        && takeInterruptedDraft(saved, latest) == crashRecoveryFilePath(saved)
        && QFileInfo::exists(latest);
    clearSessionMarker();
    setSessionMarkerEnabled(false);
    const bool cliPreserved = !deleteRecoveryFile(saved)
        && readBytes(crashRecoveryFilePath(saved)) == "(120){4}2,";
    setSessionMarkerEnabled(true);
    const bool guiRemoved = deleteRecoveryFile(saved) && !QFileInfo::exists(crashRecoveryFilePath(saved));
    setSessionMarkerEnabled(false);
    if (!expect(cliPreserved && guiRemoved, QStringLiteral("only the interactive editor may discard recovery"), out))
        return false;
    profile.rmdir(QStringLiteral("sessions"));
    QDir().rmdir(profile.path());
    return recoveryOk && expect(ok, QStringLiteral("only the pending autosave can be recovered, once"), out);
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const auto args = app.arguments();
    if (args.size() == 5 && args[1] == QStringLiteral("--write-session"))
        return writeInterruptedSession(args[2], args[3], args[4]);
    QTextStream out(stderr);
    if (args.size() == 3 && args[1] == QStringLiteral("--check-cli"))
        return verifyCliRecovery(args[2], out) ? 0 : 1;
    if (!verifyInterruptedSession(out)
        || !verifyOpenSaveAndSaveAs(out)
        || !verifyRecoveryTransitions(out)
        || !verifyProtectedRestore(out)
        || !verifyRestoreOriginal(out)
        || !verifySavedLineEndings(out)
        || !verifySavedFieldsAndDifficultyStructure(out)
        || !verifyOpenAcceptsEmptyInoteFile(out)
        || !verifyOpenFileTypes(out)
        || !verifyProjectSaveAs(out, miacode::ChartDocumentOrigin::Local)
        || !verifyProjectSaveAs(out, miacode::ChartDocumentOrigin::NetPreview)
        || !verifyExternalVideoSaveAs(out)
        || !verifyFailedProjectSaveAs(out)
        || !verifyFailedOpenRetainsWorkspace(out)) return 1;
    QTextStream result(stdout);
    result << "Chart workspace file-service checks passed." << Qt::endl;
    return 0;
}
