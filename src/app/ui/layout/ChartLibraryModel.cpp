#include "app/ui/layout/ChartLibraryModel.h"

#include "app/services/ChartWorkspaceFileService.h"
#include "app/services/PreferenceDocument.h"
#include "core/chart/ChartAssetPaths.h"
#include "core/chart/ChartLevel.h"

#include <QClipboard>
#include <QCollator>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QPainter>
#include <QPromise>
#include <QQmlEngine>
#include <QQuickImageProvider>
#include <QSet>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

namespace miacode::ui {
namespace {
constexpr auto directoryPreference = "chart_library_directory";

class ChartLibraryCoverProvider final : public QQuickImageProvider
{
public:
    ChartLibraryCoverProvider() : QQuickImageProvider(Image) {}

    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override
    {
        const qsizetype separator = id.indexOf(u'/');
        if (separator < 0) return {};

        bool radiusValid = false;
        const qreal radiusRatio = id.left(separator).toDouble(&radiusValid);
        const auto path = QByteArray::fromBase64(id.mid(separator + 1).toLatin1(), QByteArray::Base64UrlEncoding);
        if (!radiusValid || !(radiusRatio >= 0 && radiusRatio <= 0.5) || path.isEmpty()) return {};

        const QSize targetSize = !requestedSize.isEmpty() ? requestedSize : QSize(96, 96);
        QImageReader reader(QString::fromUtf8(path));
        const QSize originalSize = reader.size();
        if (!originalSize.isEmpty()) {
            const int side = std::min(originalSize.width(), originalSize.height());
            reader.setClipRect(QRect((originalSize.width() - side) / 2, (originalSize.height() - side) / 2, side, side));
            reader.setScaledSize(targetSize);
        }
        QImage cover = reader.read();
        if (cover.isNull()) return {};
        if (cover.size() != targetSize) {
            const int side = std::min(cover.width(), cover.height());
            cover = cover.copy((cover.width() - side) / 2, (cover.height() - side) / 2, side, side)
                .scaled(targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }

        QImage rounded(targetSize, QImage::Format_ARGB32_Premultiplied);
        rounded.fill(Qt::transparent);
        QPainter painter(&rounded);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QBrush(cover));
        const qreal radius = radiusRatio * targetSize.width();
        painter.drawRoundedRect(QRectF(rounded.rect()), radius, radius);
        painter.end();
        if (size) *size = rounded.size();
        return rounded;
    }
};

struct ScanResult {
    QList<QVariantMap> songs;
    QStringList levels;
    QStringList watchedPaths;
    bool directoryMissing = false;
};

void scanLibrary(QPromise<ScanResult>& promise, const QString& path, bool recursive)
{
    const QDir root(path);
    ScanResult result;
    if (!root.exists()) {
        result.directoryMissing = true;
        const QDir parent = QFileInfo(path).absoluteDir();
        if (parent.exists()) result.watchedPaths.append(parent.absolutePath());
        promise.addResult(std::move(result));
        return;
    }

    QHash<QString, double> levelValues;
    QStringList pending{path};
    while (!pending.isEmpty()) {
        if (promise.isCanceled()) return;
        const QString folderPath = pending.takeLast();
        const QDir folder(folderPath);
        result.watchedPaths.append(folderPath);
        if (recursive || folderPath == path) {
            const auto children = folder.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::NoSort);
            for (const auto& child : children) {
                // Never follow directory links into another tree or back to an ancestor.
                if (recursive && (child.isSymLink() || child.isJunction())) continue;
                pending.append(child.absoluteFilePath());
            }
        }
        if (!recursive && folderPath == path) continue;
        QFile chart(folder.filePath(QStringLiteral("maidata.txt")));
        if (!chart.exists()) continue;
        result.watchedPaths.append(chart.fileName());
        if (!chart.open(QIODevice::ReadOnly)) continue;
        const auto decoded = ChartWorkspaceFileService::decodeDocumentText(chart.readAll());
        if (!decoded || chart.error() != QFileDevice::NoError) continue;
        const SimaiDocument document = SimaiDocument::fromText(*decoded);
        const QString chartPath = chart.fileName();
        QStringList designers;
        if (!document.designer.trimmed().isEmpty()) designers.append(document.designer.trimmed());
        for (const auto& [id, name] : document.perDifficultyDesigners()) {
            const QString designer = name.trimmed();
            if (!designer.isEmpty() && !designers.contains(designer)) designers.append(designer);
        }
        QVariantList difficulties;
        for (int id : document.difficultyIds()) {
            const QString level = document.difficulty(id)->level.trimmed();
            if (!level.isEmpty() && !levelValues.contains(level))
                levelValues.insert(level, miacode::chart::levelSortValue(level));
            difficulties.append(QVariantMap{{QStringLiteral("id"), id},
                {QStringLiteral("shortName"), SimaiDocument::difficultyShortName(id)},
                {QStringLiteral("level"), level},
                {QStringLiteral("levelValue"), levelValues.value(level, -1.0)}});
        }
        QString songId;
        for (const auto& field : document.extraFields) {
            if (field.key.compare(QLatin1String("shortid"), Qt::CaseInsensitive) == 0)
                songId = field.value.trimmed();
        }
        if (songId.toUInt() > 0)
            songId = songId.rightJustified(6, u'0');
        const QString cover = chart_assets::resolveBackgroundMediaPath(chartPath, /*includeVideoCandidates=*/false);
        result.songs.append(QVariantMap{
            {QStringLiteral("title"), document.title.trimmed().isEmpty() ? folder.dirName() : document.title.trimmed()},
            {QStringLiteral("artist"), document.artist.trimmed()},
            {QStringLiteral("designer"), designers.join(QStringLiteral(" / "))},
            {QStringLiteral("folder"), folder.dirName()},
            {QStringLiteral("relativeFolder"), folderPath == path ? folder.dirName() : root.relativeFilePath(folderPath)},
            {QStringLiteral("modified"), chart.fileTime(QFileDevice::FileModificationTime).toMSecsSinceEpoch()},
            {QStringLiteral("songId"), songId},
            {QStringLiteral("chart"), QUrl::fromLocalFile(chartPath)},
            {QStringLiteral("filePath"), QDir::toNativeSeparators(chartPath)},
            {QStringLiteral("pathKey"), ChartLibraryModel::chartPathKey(chartPath)},
            {QStringLiteral("coverKey"), QString::fromLatin1(cover.toUtf8().toBase64(
                QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals))},
            {QStringLiteral("difficulties"), difficulties},
        });
    }
    result.levels = levelValues.keys();
    std::sort(result.levels.begin(), result.levels.end(), [&](const QString& a, const QString& b) {
        const double left = levelValues.value(a), right = levelValues.value(b);
        if ((left < 0) != (right < 0)) return left >= 0;
        return left == right ? a < b : left < right;
    });
    const auto songKey = [](const QVariantMap& song) {
        return song.value(QStringLiteral("title")).toString().toCaseFolded()
            + QChar(u'\0') + song.value(QStringLiteral("artist")).toString().toCaseFolded();
    };
    QHash<QString, int> matchingSongs;
    for (const auto& song : std::as_const(result.songs)) ++matchingSongs[songKey(song)];
    for (auto& song : result.songs) {
        if (matchingSongs.value(songKey(song)) > 1)
            song.insert(QStringLiteral("variant"), song.value(QStringLiteral("relativeFolder")));
    }
    promise.addResult(std::move(result));
}
} // namespace

void ChartLibraryModel::registerCoverProvider(QQmlEngine& engine)
{
    engine.addImageProvider(QStringLiteral("chartlibrarycover"), new ChartLibraryCoverProvider);
}

ChartLibraryModel::ChartLibraryModel(QObject* parent) : QObject(parent)
{
    const auto app = PreferenceDocument::loadPreferencesObject().value(QStringLiteral("app")).toObject();
    const auto settings = app.value(QStringLiteral("chart_library")).toObject();
    const auto directories = settings.value(QStringLiteral("directories")).toArray();
    for (const auto& entry : directories) {
        const auto item = entry.toObject();
        const QString path = QDir::cleanPath(item.value(QStringLiteral("path")).toString());
        if (!QDir::isAbsolutePath(path) || libraryIndex(path) >= 0) continue;
        libraries_.append({path, item.value(QStringLiteral("alias")).toString().trimmed(),
                           item.value(QStringLiteral("recursive")).toBool()});
    }
    // The previous single-directory preference remains the active selection.
    const QString path = QDir::cleanPath(app.value(QLatin1String(directoryPreference)).toString());
    currentLibrary_ = libraryIndex(path);
    if (currentLibrary_ < 0 && QDir::isAbsolutePath(path)) {
        currentLibrary_ = libraries_.size();
        libraries_.append({path, {}});
    }
    if (currentLibrary_ < 0 && !libraries_.isEmpty()) currentLibrary_ = 0;
    const auto pins = settings.value(QStringLiteral("pinned")).toArray();
    for (const auto& pin : pins) pinned_.insert(pin.toString());
    const int field = settings.value(QStringLiteral("sort")).toInt();
    if (field >= Title && field <= Folder) sortField_ = static_cast<SortField>(field);
    descending_ = settings.value(QStringLiteral("descending")).toBool();

    refreshTimer_.setSingleShot(true);
    refreshTimer_.setInterval(150);
    connect(&fileWatcher_, &QFileSystemWatcher::directoryChanged, this, [this] { refreshTimer_.start(); });
    connect(&fileWatcher_, &QFileSystemWatcher::fileChanged, this, [this] { refreshTimer_.start(); });
    connect(&refreshTimer_, &QTimer::timeout, this, &ChartLibraryModel::refresh);
}

ChartLibraryModel::~ChartLibraryModel()
{
    scanFuture_.cancel();
}

void ChartLibraryModel::savePreferences() const
{
    QJsonArray directories;
    for (const auto& library : libraries_) {
        directories.append(QJsonObject{{QStringLiteral("path"), library.path},
                                       {QStringLiteral("alias"), library.alias},
                                       {QStringLiteral("recursive"), library.recursive}});
    }
    QStringList pins = pinned_.values();
    pins.sort();
    auto root = PreferenceDocument::loadPreferencesObject();
    auto app = root.value(QStringLiteral("app")).toObject();
    app.insert(QLatin1String(directoryPreference), directory().toLocalFile());
    app.insert(QStringLiteral("chart_library"), QJsonObject{
        {QStringLiteral("directories"), directories},
        {QStringLiteral("pinned"), QJsonArray::fromStringList(pins)},
        {QStringLiteral("sort"), static_cast<int>(sortField_)},
        {QStringLiteral("descending"), descending_}});
    root.insert(QStringLiteral("app"), app);
    PreferenceDocument::savePreferencesObject(root);
}

QUrl ChartLibraryModel::directory() const
{
    return QUrl::fromLocalFile(libraries_.value(currentLibrary_).path);
}

QString ChartLibraryModel::directoryPath() const
{
    return QDir::toNativeSeparators(libraries_.value(currentLibrary_).path);
}

int ChartLibraryModel::libraryIndex(const QString& path) const
{
    for (int i = 0; i < libraries_.size(); ++i) {
#ifdef Q_OS_WIN
        if (libraries_[i].path.compare(path, Qt::CaseInsensitive) == 0) return i;
#else
        if (libraries_[i].path == path) return i;
#endif
    }
    return -1;
}

QStringList ChartLibraryModel::libraryNames() const
{
    QStringList names;
    QHash<QString, int> counts;
    for (const auto& library : libraries_) {
        const QString label = library.alias.isEmpty() ? QDir(library.path).dirName() : library.alias;
        names.append(label.isEmpty() ? library.path : label);
        ++counts[names.last()];
    }
    for (int i = 0; i < names.size(); ++i) {
        if (counts.value(names[i]) > 1)
            names[i] += QStringLiteral(" · ") + QDir::toNativeSeparators(libraries_[i].path);
    }
    return names;
}

QString ChartLibraryModel::chartPathKey(const QString& path)
{
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? info.absoluteFilePath() : canonical;
}

QUrl ChartLibraryModel::pickerDirectory(const QString& chartPath) const
{
    if (currentLibrary_ >= 0) return directory();
    const QFileInfo chart(chartPath);
    if (chartPath.isEmpty() || !chart.isAbsolute()) return {};
    QDir parent = chart.absoluteDir();
    parent.cdUp();
    return QUrl::fromLocalFile(parent.absolutePath());
}

bool ChartLibraryModel::isLocalDirectory(const QUrl& url)
{
    return url.isLocalFile() && QFileInfo(url.toLocalFile()).isDir();
}

void ChartLibraryModel::copyText(const QString& text)
{
    if (!text.isEmpty()) QGuiApplication::clipboard()->setText(text);
}

void ChartLibraryModel::setDirectory(const QUrl& directory)
{
    if (!directory.isLocalFile()) return;
    const QString path = QDir::cleanPath(directory.toLocalFile());
    if (!QDir::isAbsolutePath(path)) return;
    int index = libraryIndex(path);
    if (index < 0) {
        index = libraries_.size();
        libraries_.append({path, {}});
    }
    if (currentLibrary_ == index) refresh();
    else activateLibrary(index);
}

void ChartLibraryModel::selectLibrary(int index)
{
    if (index >= 0 && index < libraries_.size() && index != currentLibrary_)
        activateLibrary(index);
}

void ChartLibraryModel::removeLibrary()
{
    if (currentLibrary_ < 0) return;
    libraries_.removeAt(currentLibrary_);
    activateLibrary(qMin(currentLibrary_, int(libraries_.size()) - 1));
}

void ChartLibraryModel::activateLibrary(int index)
{
    currentLibrary_ = index;
    refreshTimer_.stop();
    updateWatchedPaths({});
    allSongs_.clear();
    sortedSongs_.clear();
    songs_.clear();
    searchTerms_.clear();
    levels_.clear();
    selectedDifficulties_.clear();
    selectedLevels_.clear();
    directoryMissing_ = false;
    savePreferences();
    emit librariesChanged();
    emit directoryChanged();
    emit filtersChanged();
    emit levelsChanged();
    emit songsChanged();
    refresh();
}

void ChartLibraryModel::renameLibrary(const QString& alias)
{
    if (currentLibrary_ < 0) return;
    libraries_[currentLibrary_].alias = alias.trimmed();
    savePreferences();
    emit librariesChanged();
}

void ChartLibraryModel::setRecursive(bool enabled)
{
    if (currentLibrary_ < 0 || recursive() == enabled) return;
    libraries_[currentLibrary_].recursive = enabled;
    savePreferences();
    emit librariesChanged();
    refresh();
}

void ChartLibraryModel::setSort(SortField field, bool descending)
{
    if (sortField_ == field && descending_ == descending) return;
    sortField_ = field;
    descending_ = descending;
    savePreferences();
    emit sortChanged();
    rebuildSongs();
}

void ChartLibraryModel::setFilters(const QList<int>& difficulties, const QStringList& levels)
{
    if (selectedDifficulties_ == difficulties && selectedLevels_ == levels) return;
    selectedDifficulties_ = difficulties;
    selectedLevels_ = levels;
    emit filtersChanged();
    rebuildSongs();
}

void ChartLibraryModel::togglePinned(const QString& pathKey)
{
    if (pathKey.isEmpty()) return;
    if (!pinned_.remove(pathKey)) pinned_.insert(pathKey);
    savePreferences();
    rebuildSongs();
}

void ChartLibraryModel::rebuildSongs()
{
    struct Row {
        const QVariantMap* song;
        bool pinned;
        int preferredId = 0;
        double level = -1.0;
    };
    const bool filtering = !selectedDifficulties_.isEmpty() || !selectedLevels_.isEmpty();
    QList<Row> rows;
    rows.reserve(allSongs_.size());
    for (const auto& song : std::as_const(allSongs_)) {
        Row row{&song, pinned_.contains(song.value(QStringLiteral("pathKey")).toString())};
        if (filtering || sortField_ == Level) {
            const auto difficulties = song.value(QStringLiteral("difficulties")).toList();
            for (const auto& entry : difficulties) {
                const auto difficulty = entry.toMap();
                const int id = difficulty.value(QStringLiteral("id")).toInt();
                if (!selectedDifficulties_.isEmpty() && !selectedDifficulties_.contains(id)) continue;
                const QString label = difficulty.value(QStringLiteral("level")).toString();
                if (!selectedLevels_.isEmpty() && !selectedLevels_.contains(label)) continue;
                const double level = difficulty.value(QStringLiteral("levelValue")).toDouble();
                if (filtering && (!row.preferredId || (sortField_ == Level && level > row.level)))
                    row.preferredId = id;
                row.level = qMax(row.level, level);
            }
            if (filtering && !row.preferredId) continue;
        }
        rows.append(row);
    }

    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    std::sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
        if (a.pinned != b.pinned) return a.pinned;
        const auto compareText = [&](const QString& key) {
            return collator.compare(a.song->value(key).toString(), b.song->value(key).toString());
        };
        int order = 0;
        switch (sortField_) {
        case Title:
            order = compareText(QStringLiteral("title"));
            break;
        case SongId: {
            const auto left = a.song->value(QStringLiteral("songId")).toString();
            const auto right = b.song->value(QStringLiteral("songId")).toString();
            if (left.isEmpty() != right.isEmpty()) return !left.isEmpty();
            order = collator.compare(left, right);
            break;
        }
        case Modified: {
            const auto left = a.song->value(QStringLiteral("modified")).toLongLong();
            const auto right = b.song->value(QStringLiteral("modified")).toLongLong();
            order = left < right ? -1 : left > right ? 1 : 0;
            break;
        }
        case Level:
            if ((a.level < 0) != (b.level < 0)) return a.level >= 0;
            order = a.level < b.level ? -1 : a.level > b.level ? 1 : 0;
            break;
        case Folder:
            order = compareText(QStringLiteral("folder"));
            break;
        }
        if (order != 0) return descending_ ? order > 0 : order < 0;
        if (sortField_ != Title) order = compareText(QStringLiteral("title"));
        if (order != 0) return order < 0;
        return a.song->value(QStringLiteral("pathKey")).toString() < b.song->value(QStringLiteral("pathKey")).toString();
    });

    sortedSongs_.clear();
    sortedSongs_.reserve(rows.size());
    for (const auto& row : std::as_const(rows)) {
        auto song = *row.song;
        song.insert(QStringLiteral("pinned"), row.pinned);
        song.insert(QStringLiteral("preferredId"), row.preferredId);
        sortedSongs_.append(std::move(song));
    }
    applySearch();
}

void ChartLibraryModel::setSearchText(const QString& text)
{
    const auto terms = QDir::fromNativeSeparators(text).simplified().split(u' ', Qt::SkipEmptyParts);
    if (searchTerms_ == terms) return;
    searchTerms_ = terms;
    applySearch();
}

void ChartLibraryModel::applySearch()
{
    if (searchTerms_.isEmpty()) {
        songs_ = sortedSongs_;
        emit songsChanged();
        return;
    }

    // Preserve the current ordering within exact ID matches and other hits.
    QVariantList exact, partial;
    for (const auto& entry : std::as_const(sortedSongs_)) {
        const auto song = entry.toMap();
        const auto id = song.value(QStringLiteral("songId")).toString();
        bool validId = false;
        const auto number = id.toULongLong(&validId);
        bool exactId = false;
        bool matches = true;
        for (const QString& term : std::as_const(searchTerms_)) {
            bool numeric = false;
            if (validId && term.toULongLong(&numeric) == number && numeric) {
                exactId = true;
                continue;
            }
            if (!id.contains(term, Qt::CaseInsensitive)
                && !song.value(QStringLiteral("title")).toString().contains(term, Qt::CaseInsensitive)
                && !song.value(QStringLiteral("artist")).toString().contains(term, Qt::CaseInsensitive)
                && !song.value(QStringLiteral("designer")).toString().contains(term, Qt::CaseInsensitive)
                && !song.value(QStringLiteral("relativeFolder")).toString().contains(term, Qt::CaseInsensitive)) {
                matches = false;
                break;
            }
        }
        if (matches) (exactId ? exact : partial).append(entry);
    }
    songs_ = std::move(exact);
    songs_.append(std::move(partial));
    emit songsChanged();
}

void ChartLibraryModel::refresh()
{
    refreshTimer_.stop();
    scanFuture_.cancel();
    const quint64 revision = ++scanRevision_;
    if (currentLibrary_ < 0) {
        if (scanning_) {
            scanning_ = false;
            emit scanningChanged();
        }
        return;
    }
    if (!scanning_) {
        scanning_ = true;
        emit scanningChanged();
    }
    auto* watcher = new QFutureWatcher<ScanResult>(this);
    connect(watcher, &QFutureWatcher<ScanResult>::finished, this, [this, revision, watcher] {
        watcher->deleteLater();
        if (revision != scanRevision_) return;
        auto result = watcher->result();
        updateWatchedPaths(result.watchedPaths);
        const bool changed = allSongs_ != result.songs || directoryMissing_ != result.directoryMissing;
        scanning_ = false;
        if (changed) {
            emit scanResultsAboutToChange();
            allSongs_ = std::move(result.songs);
            if (levels_ != result.levels) {
                levels_ = std::move(result.levels);
                emit levelsChanged();
            }
            directoryMissing_ = result.directoryMissing;
            if (selectedLevels_.removeIf([this](const QString& level) { return !levels_.contains(level); }))
                emit filtersChanged();
            rebuildSongs();
        }
        emit scanningChanged();
    });
    const auto future = QtConcurrent::run(scanLibrary, directory().toLocalFile(), recursive());
    scanFuture_ = future;
    watcher->setFuture(future);
}

void ChartLibraryModel::updateWatchedPaths(const QStringList& paths)
{
    const QStringList currentPaths = fileWatcher_.directories() + fileWatcher_.files();
    const QSet<QString> current(currentPaths.begin(), currentPaths.end());
    const QSet<QString> next(paths.begin(), paths.end());
    const auto removed = (current - next).values();
    const auto added = (next - current).values();
    if (!removed.isEmpty()) fileWatcher_.removePaths(removed);
    if (!added.isEmpty()) fileWatcher_.addPaths(added);
}

} // namespace miacode::ui
