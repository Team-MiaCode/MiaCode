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

class WindowsFullUpdate final : public QObject
{
    Q_OBJECT

public:
    WindowsFullUpdate(UpdateFetcher& fetcher, JobProgressService& progress, UiRequestService& requests);
    ~WindowsFullUpdate() override;
    bool available() const;
    void start(const QUrl& manifestUrl, const QString& version);
    void closeCancelled();
    void startInstaller();

signals:
    void restartRequested();

private:
    void download(const QUrl& url);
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
    QUrl packageUrl_;
    QByteArray expectedHash_;
    qint64 expectedBytes_ = 0;
    qint64 receivedBytes_ = 0;
    quint64 generation_ = 0;
    quint64 jobToken_ = 0;
    bool readyToInstall_ = false;
};

} // namespace update
} // namespace miacode
