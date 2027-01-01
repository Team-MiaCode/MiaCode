#pragma once

#include <QFileSystemWatcher>
#include <QFuture>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;

namespace miacode::ui {

class ChartLibraryModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QUrl directory READ directory NOTIFY directoryChanged)
    Q_PROPERTY(QString directoryPath READ directoryPath NOTIFY directoryChanged)
    Q_PROPERTY(QStringList libraryNames READ libraryNames NOTIFY librariesChanged)
    Q_PROPERTY(int currentLibrary READ currentLibrary NOTIFY directoryChanged)
    Q_PROPERTY(QString libraryAlias READ libraryAlias NOTIFY librariesChanged)
    Q_PROPERTY(bool recursive READ recursive WRITE setRecursive NOTIFY librariesChanged)
    Q_PROPERTY(SortField sortField READ sortField NOTIFY sortChanged)
    Q_PROPERTY(bool descending READ descending NOTIFY sortChanged)
    Q_PROPERTY(QStringList levels READ levels NOTIFY levelsChanged)
    Q_PROPERTY(QList<int> selectedDifficulties READ selectedDifficulties NOTIFY filtersChanged)
    Q_PROPERTY(QStringList selectedLevels READ selectedLevels NOTIFY filtersChanged)
    Q_PROPERTY(int totalCount READ totalCount NOTIFY songsChanged)
    Q_PROPERTY(QVariantList songs READ songs NOTIFY songsChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged)
    Q_PROPERTY(bool directoryMissing READ directoryMissing NOTIFY songsChanged)

public:
    enum SortField { Title, SongId, Modified, Level, Folder };
    Q_ENUM(SortField)

    explicit ChartLibraryModel(QObject* parent = nullptr);
    ~ChartLibraryModel() override;
    static void registerCoverProvider(QQmlEngine& engine);
    QUrl directory() const;
    QString directoryPath() const;
    QStringList libraryNames() const;
    int currentLibrary() const { return currentLibrary_; }
    QString libraryAlias() const { return libraries_.value(currentLibrary_).alias; }
    bool recursive() const { return libraries_.value(currentLibrary_).recursive; }
    SortField sortField() const { return sortField_; }
    bool descending() const { return descending_; }
    QStringList levels() const { return levels_; }
    QList<int> selectedDifficulties() const { return selectedDifficulties_; }
    QStringList selectedLevels() const { return selectedLevels_; }
    int totalCount() const { return allSongs_.size(); }
    QVariantList songs() const { return songs_; }
    bool scanning() const { return scanning_; }
    bool directoryMissing() const { return directoryMissing_; }

    Q_INVOKABLE void setDirectory(const QUrl& directory);
    Q_INVOKABLE void selectLibrary(int index);
    Q_INVOKABLE void renameLibrary(const QString& alias);
    Q_INVOKABLE void removeLibrary();
    void setRecursive(bool recursive);
    Q_INVOKABLE void setSort(SortField field, bool descending);
    Q_INVOKABLE void setFilters(const QList<int>& difficulties, const QStringList& levels);
    Q_INVOKABLE void setSearchText(const QString& text);
    Q_INVOKABLE static bool isLocalDirectory(const QUrl& url);
    Q_INVOKABLE static void copyText(const QString& text);
    Q_INVOKABLE void togglePinned(const QString& pathKey);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE static QString chartPathKey(const QString& path);
    Q_INVOKABLE QUrl pickerDirectory(const QString& chartPath) const;

signals:
    void directoryChanged();
    void librariesChanged();
    void sortChanged();
    void filtersChanged();
    void levelsChanged();
    void scanResultsAboutToChange();
    void songsChanged();
    void scanningChanged();

private:
    struct Library {
        QString path;
        QString alias;
        bool recursive = false;
    };

    int libraryIndex(const QString& path) const;
    void activateLibrary(int index);
    void savePreferences() const;
    void rebuildSongs();
    void applySearch();
    void updateWatchedPaths(const QStringList& paths);

    QList<Library> libraries_;
    int currentLibrary_ = -1;
    SortField sortField_ = Title;
    bool descending_ = false;
    QSet<QString> pinned_;
    QStringList levels_;
    QList<int> selectedDifficulties_;
    QStringList selectedLevels_;
    QStringList searchTerms_;
    QList<QVariantMap> allSongs_;
    QVariantList sortedSongs_;
    QVariantList songs_;
    QFileSystemWatcher fileWatcher_;
    QTimer refreshTimer_;
    QFuture<void> scanFuture_;
    quint64 scanRevision_ = 0;
    bool scanning_ = false;
    bool directoryMissing_ = false;
};

} // namespace miacode::ui
