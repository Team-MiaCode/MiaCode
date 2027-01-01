#pragma once

#include <QCryptographicHash>
#include <QFile>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>

#include <memory>

namespace miacode {
class JobProgressService;
class UiRequestService;

namespace update {
class UpdateFetcher;

class WindowsUpdate final : public QObject
{
    Q_OBJECT

public:
    WindowsUpdate(UpdateFetcher& fetcher, JobProgressService& progress, UiRequestService& requests);
    ~WindowsUpdate() override;
    bool available() const;
    void start(const QUrl& manifestUrl, const QString& version);
    void confirmStartup();
    void closeCancelled();
    void startInstaller();

signals:
    void restartRequested();

private:
    enum class Download { Full, FileList, Object };
    struct Object {
        qint64 size;
        QByteArray hash;
    };

    const char* downloadLabel() const;
    void download(Download kind);
    bool readPlan();
    void nextObject();
    void discardFiles();
    void retryFullOrFail(const QString& reason);
    void readDownload();
    void verify(const QString& mode);
    void reset();
    void fail(const QString& reason);

    UpdateFetcher& fetcher_;
    JobProgressService& progress_;
    UiRequestService& requests_;
    QNetworkAccessManager network_;
    QPointer<QNetworkReply> reply_;
    QPointer<QProcess> verifier_;
    std::unique_ptr<QTemporaryDir> task_;
    QFile archive_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    QString helper_;
    QString expectedVersion_;
    QList<QByteArray> fields_;
    Download kind_ = Download::Full;
    QList<Object> objects_;
    qint64 completedBytes_ = 0;
    qint64 totalBytes_ = 0;
    bool retrying_ = false;
    QByteArray expectedHash_;
    qint64 expectedBytes_ = 0;
    qint64 receivedBytes_ = 0;
    quint64 generation_ = 0;
    quint64 jobToken_ = 0;
    bool readyToInstall_ = false;
};

} // namespace update
} // namespace miacode
