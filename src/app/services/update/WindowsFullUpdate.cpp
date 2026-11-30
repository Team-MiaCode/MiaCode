#include "app/services/update/WindowsFullUpdate.h"

#include "app/services/JobProgressService.h"
#include "app/services/UiRequestService.h"
#include "app/services/update/UpdateFetcher.h"
#include "common/DebugLog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace miacode::update {
namespace {

constexpr auto kManifest = "manifest.txt";
constexpr auto kArchive = "package.zip";
constexpr auto kTitle = "dialog.update.install";
constexpr qint64 kMaxArchiveSize = 2LL * 1024 * 1024 * 1024;

bool validUrl(const QUrl& url)
{
    return url.isValid() && url.scheme() == QLatin1String("https")
        && !url.host().isEmpty() && url.userInfo().isEmpty() && !url.hasFragment();
}

} // namespace

WindowsFullUpdate::WindowsFullUpdate(
    UpdateFetcher& fetcher, JobProgressService& progress, UiRequestService& requests)
    : fetcher_(fetcher), progress_(progress), requests_(requests)
{
    const QDir app(QCoreApplication::applicationDirPath());
    if (app.dirName().compare(QStringLiteral("app"), Qt::CaseInsensitive) == 0) {
        helper_ = app.absoluteFilePath(QStringLiteral("../MiaCodeUpdater.exe"));
        helper_ = QDir::cleanPath(helper_);
    }
    connect(&progress_, &JobProgressService::cancellationRequested, this, [this](quint64 token) {
        if (token == jobToken_) {
            reset();
        }
    });
}

bool WindowsFullUpdate::available() const
{
    return MIACODE_WINDOWS_UPDATE_PUBLIC_KEY[0] != '\0' && QFileInfo(helper_).isFile()
        && QFileInfo(QDir(QCoreApplication::applicationDirPath())
                         .filePath(QStringLiteral(".miacode-release-files"))).isFile();
}

WindowsFullUpdate::~WindowsFullUpdate()
{
    reset();
}

void WindowsFullUpdate::start(const QUrl& manifestUrl, const QString& version)
{
    if (!available() || task_ || progress_.active() || !validUrl(manifestUrl)) {
        return;
    }
    task_ = std::make_unique<QTemporaryDir>(QDir::temp().filePath(QStringLiteral("MiaCode-update-XXXXXX")));
    if (!task_->isValid()) {
        fail(QStringLiteral("cannot create update task folder"));
        return;
    }
    expectedVersion_ = version;
    jobToken_ = progress_.begin(localizedText(kTitle), localizedText("dialog.update.preparing"), true);
    progress_.reportIndeterminate(localizedText("dialog.update.preparing"));
    const QPointer<WindowsFullUpdate> guard(this);
    const auto generation = ++generation_;
    fetcher_.fetch(manifestUrl, [guard, generation](bool ok, const QByteArray& body, const QString& reason) {
        if (!guard || generation != guard->generation_) {
            return;
        }
        if (!ok || body.size() > 8192) {
            guard->fail(QStringLiteral("cannot fetch signed Windows update manifest: %1").arg(reason));
            return;
        }
        const auto lines = body.split('\n');
        if (lines.size() != 8 || !lines.last().isEmpty()
            || lines.at(2) != guard->expectedVersion_.toLatin1()) {
            guard->fail(QStringLiteral("signed manifest version does not match the update feed"));
            return;
        }
        bool sizeOk = false;
        guard->expectedBytes_ = lines.at(3).toLongLong(&sizeOk);
        guard->expectedHash_ = lines.at(4);
        guard->packageUrl_ = QUrl::fromEncoded(lines.at(5), QUrl::StrictMode);
        if (!sizeOk || guard->expectedBytes_ <= 0 || guard->expectedBytes_ > kMaxArchiveSize
            || !validUrl(guard->packageUrl_)) {
            guard->fail(QStringLiteral("invalid Windows update package metadata"));
            return;
        }
        QFile manifest(guard->task_->filePath(QLatin1String(kManifest)));
        if (!manifest.open(QIODevice::WriteOnly | QIODevice::NewOnly)
            || manifest.write(body) != body.size() || !manifest.flush()) {
            guard->fail(QStringLiteral("cannot save signed update manifest"));
            return;
        }
        manifest.close();
        guard->verify(QStringLiteral("--verify-manifest"));
    });
}

void WindowsFullUpdate::download(const QUrl& url)
{
    archive_.setFileName(task_->filePath(QLatin1String(kArchive)));
    if (!archive_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        fail(QStringLiteral("cannot save update archive"));
        return;
    }
    QNetworkRequest request(url);
    request.setTransferTimeout(30000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    reply_ = network_.get(request);
    reply_->setReadBufferSize(256 * 1024);
    connect(reply_, &QNetworkReply::readyRead, this, &WindowsFullUpdate::readDownload);
    connect(reply_, &QNetworkReply::finished, this, [this]() {
        readDownload();
        if (!reply_) {
            return;
        }
        const auto reply = reply_.data();
        reply_ = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError
            || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200
            || receivedBytes_ != expectedBytes_ || hash_.result().toHex() != expectedHash_
            || !archive_.flush()) {
            fail(QStringLiteral("update archive download or checksum failed"));
            return;
        }
        archive_.close();
        verify(QStringLiteral("--verify-package"));
    });
    if (progress_.token() == jobToken_) {
        progress_.report(0, localizedText("dialog.update.downloading"));
    }
}

void WindowsFullUpdate::readDownload()
{
    if (!reply_) {
        return;
    }
    const auto block = reply_->readAll();
    if (block.size() > expectedBytes_ - receivedBytes_ || archive_.write(block) != block.size()) {
        fail(QStringLiteral("cannot write update archive or download exceeds signed size"));
        return;
    }
    receivedBytes_ += block.size();
    hash_.addData(block);
    if (progress_.token() == jobToken_) {
        const int percent = static_cast<int>(100 * receivedBytes_ / expectedBytes_);
        if (percent != progress_.percent()) {
            progress_.report(percent, localizedText("dialog.update.downloading"));
        }
    }
}

void WindowsFullUpdate::verify(const QString& mode)
{
    if (progress_.token() == jobToken_) {
        progress_.reportIndeterminate(localizedText("dialog.update.preparing"));
    }
    const auto process = new QProcess(this);
    verifier_ = process;
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            fail(QStringLiteral("cannot start Windows updater"));
        }
    });
    connect(process, &QProcess::finished, this, [this, process, mode](int code, QProcess::ExitStatus status) {
        verifier_ = nullptr;
        process->deleteLater();
        if (status != QProcess::NormalExit || code != 0) {
            fail(QStringLiteral("Windows updater rejected the update"));
        } else if (mode == QLatin1String("--verify-manifest")) {
            download(packageUrl_);
        } else {
            if (progress_.token() == jobToken_) {
                progress_.end();
            }
            jobToken_ = 0;
            readyToInstall_ = true;
            emit restartRequested();
        }
    });
    process->setProgram(helper_);
    process->setArguments({mode, task_->path()});
    process->start();
}

void WindowsFullUpdate::closeCancelled()
{
    if (readyToInstall_) {
        reset();
    }
}

void WindowsFullUpdate::startInstaller()
{
    if (!readyToInstall_) {
        return;
    }
    if (QProcess::startDetached(helper_, {QStringLiteral("--install"), task_->path(),
                                        QString::number(QCoreApplication::applicationPid())})) {
        task_->setAutoRemove(false);
        reset();
    } else {
        fail(QStringLiteral("cannot start detached Windows updater"));
    }
}

void WindowsFullUpdate::reset()
{
    ++generation_;
    readyToInstall_ = false;
    if (reply_) {
        disconnect(reply_, nullptr, this, nullptr);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (verifier_) {
        auto* process = verifier_.data();
        disconnect(process, nullptr, this, nullptr);
        // Keep the task folder alive until the verifier releases the archive.
        auto abandonedTask = std::shared_ptr<QTemporaryDir>(std::move(task_));
        connect(process, &QProcess::finished, process, [process, abandonedTask]() { process->deleteLater(); });
        if (process->state() == QProcess::NotRunning) {
            process->deleteLater();
        } else {
            process->kill();
        }
        verifier_ = nullptr;
    }
    archive_.close();
    task_.reset();
    hash_.reset();
    receivedBytes_ = 0;
    if (jobToken_ != 0 && progress_.token() == jobToken_) {
        progress_.end();
    }
    jobToken_ = 0;
}

void WindowsFullUpdate::fail(const QString& reason)
{
    debug_log::appendLine(debug_log::Channel::Runtime, QStringLiteral("update/windows"), reason, true);
    reset();
    requests_.postNotice(NoticeSeverity::Error, localizedText(kTitle),
                         localizedText("dialog.update.install_failed"));
}

} // namespace miacode::update
