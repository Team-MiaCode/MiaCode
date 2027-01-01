#include "app/services/update/WindowsUpdate.h"

#include "AppVersion.h"
#include "app/services/JobProgressService.h"
#include "app/services/UiRequestService.h"
#include "app/services/update/UpdateFetcher.h"
#include "common/DebugLog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStandardPaths>
#include <qt_windows.h>
#include <shlobj.h>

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

WindowsUpdate::WindowsUpdate(
    UpdateFetcher& fetcher, JobProgressService& progress, UiRequestService& requests)
    : fetcher_(fetcher), progress_(progress), requests_(requests)
{
    const QDir app(QCoreApplication::applicationDirPath());
    if (app.dirName().compare(QStringLiteral("app"), Qt::CaseInsensitive) == 0) {
        const QString origin = qEnvironmentVariable("MIACODE_UPDATE_ORIGIN", app.absoluteFilePath(".."));
        helper_ = QDir(origin).absoluteFilePath(QStringLiteral("MiaCodeUpdater.exe"));
        helper_ = QDir::cleanPath(helper_);
    }
    connect(&progress_, &JobProgressService::cancellationRequested, this, [this](quint64 token) {
        if (token == jobToken_) {
            reset();
        }
    });
}

bool WindowsUpdate::available() const
{
    return !IsUserAnAdmin() && MIACODE_WINDOWS_UPDATE_PUBLIC_KEY[0] != '\0' && QFileInfo(helper_).isFile()
        && QFileInfo(QDir(QCoreApplication::applicationDirPath())
                         .filePath(QStringLiteral(".miacode-release-files"))).isFile();
}

WindowsUpdate::~WindowsUpdate()
{
    reset();
}

void WindowsUpdate::start(const QUrl& manifestUrl, const QString& version)
{
    if (!available() || task_ || progress_.active() || !validUrl(manifestUrl)) {
        return;
    }
    const auto local = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    const QDir staging(QDir(local).filePath(QStringLiteral("MiaCode/updates/v2")));
    if (local.isEmpty() || !staging.mkpath(QStringLiteral("."))) {
        fail(QStringLiteral("cannot create local update directory"));
        return;
    }
    task_ = std::make_unique<QTemporaryDir>(staging.filePath(QStringLiteral("task-XXXXXX")));
    if (!task_->isValid()) {
        fail(QStringLiteral("cannot create update task folder"));
        return;
    }
    expectedVersion_ = version;
    jobToken_ = progress_.begin(localizedText(kTitle), localizedText("dialog.update.preparing"), true);
    progress_.reportIndeterminate(localizedText("dialog.update.preparing"));
    const QPointer<WindowsUpdate> guard(this);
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
        if (lines.size() != 13 || !lines.last().isEmpty()
            || lines.at(2) != guard->expectedVersion_.toLatin1()) {
            guard->fail(QStringLiteral("signed manifest version does not match the update feed"));
            return;
        }
        guard->fields_ = lines;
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

const char* WindowsUpdate::downloadLabel() const
{
    if (kind_ != Download::Full) {
        return "dialog.update.patch";
    }
    return retrying_ ? "dialog.update.fallback" : "dialog.update.downloading";
}

bool WindowsUpdate::readPlan()
{
    QFile plan(task_->filePath(QStringLiteral("plan.txt")));
    if (!plan.open(QIODevice::ReadOnly) || plan.size() > 2 * 1024 * 1024) {
        return false;
    }
    static const QRegularExpression digest(QStringLiteral("^[0-9a-f]{64}$"));
    const auto fullSize = fields_.at(3).toLongLong();
    totalBytes_ = 0;
    while (!plan.atEnd()) {
        const auto row = plan.readLine(96).trimmed().split(' ');
        const auto size = row.first().toLongLong();
        if (row.size() != 2 || size <= 0 || size > kMaxArchiveSize
            || totalBytes_ + size >= fullSize || !digest.match(QString::fromLatin1(row.last())).hasMatch()) {
            return false;
        }
        objects_.append({size, row.last()});
        totalBytes_ += size;
    }
    return plan.error() == QFile::NoError;
}

void WindowsUpdate::nextObject()
{
    if (objects_.isEmpty()) {
        verify(QStringLiteral("--prepare-files"));
    } else {
        download(Download::Object);
    }
}

void WindowsUpdate::download(Download kind)
{
    kind_ = kind;
    const int offset = kind == Download::Full ? 3 : 8;
    auto url = QUrl::fromEncoded(fields_.at(offset + 2), QUrl::StrictMode);
    QString name;
    if (kind == Download::Object) {
        const auto object = objects_.takeFirst();
        expectedBytes_ = object.size;
        expectedHash_ = object.hash;
        name = QString::fromLatin1(object.hash) + QStringLiteral(".zip");
        url = url.resolved(QUrl(QStringLiteral("files/") + name));
    } else {
        expectedBytes_ = fields_.at(offset).toLongLong();
        expectedHash_ = fields_.at(offset + 1);
        name = kind == Download::Full ? QLatin1String(kArchive) : QLatin1String("files.txt");
        totalBytes_ = expectedBytes_;
        completedBytes_ = 0;
    }
    receivedBytes_ = 0;
    hash_.reset();
    if (expectedBytes_ <= 0 || expectedBytes_ > kMaxArchiveSize || !validUrl(url)) {
        retryFullOrFail(QStringLiteral("invalid Windows update package metadata"));
        return;
    }
    archive_.setFileName(task_->filePath(name));
    if (!archive_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        fail(QStringLiteral("cannot save update archive"));
        return;
    }
    QNetworkRequest request(url);
    request.setTransferTimeout(30000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    reply_ = network_.get(request);
    reply_->setReadBufferSize(256 * 1024);
    connect(reply_, &QNetworkReply::readyRead, this, &WindowsUpdate::readDownload);
    connect(reply_, &QNetworkReply::finished, this, [this, source = reply_.data()]() {
        if (reply_ != source) {
            return;
        }
        readDownload();
        if (!reply_ || reply_ != source) {
            return;
        }
        const auto reply = reply_.data();
        reply_ = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError
            || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200
            || receivedBytes_ != expectedBytes_ || hash_.result().toHex() != expectedHash_
            || !archive_.flush()) {
            retryFullOrFail(QStringLiteral("update archive download or checksum failed"));
            return;
        }
        archive_.close();
        if (kind_ == Download::Object) {
            completedBytes_ += receivedBytes_;
            nextObject();
        } else {
            verify(kind_ == Download::FileList ? QStringLiteral("--plan-files") : QStringLiteral("--prepare"));
        }
    });
    if (progress_.token() == jobToken_) {
        progress_.report(static_cast<int>(100 * completedBytes_ / totalBytes_), localizedText(downloadLabel()));
    }
}

void WindowsUpdate::readDownload()
{
    if (!reply_) {
        return;
    }
    const auto block = reply_->readAll();
    if (block.size() > expectedBytes_ - receivedBytes_) {
        auto* failed = reply_.data();
        reply_ = nullptr;
        disconnect(failed, nullptr, this, nullptr);
        failed->abort();
        failed->deleteLater();
        retryFullOrFail(QStringLiteral("update exceeds signed size"));
        return;
    }
    if (archive_.write(block) != block.size()) {
        fail(QStringLiteral("cannot write update archive"));
        return;
    }
    receivedBytes_ += block.size();
    hash_.addData(block);
    if (progress_.token() == jobToken_) {
        const int percent = static_cast<int>(100 * (completedBytes_ + receivedBytes_) / totalBytes_);
        if (percent != progress_.percent()) {
            progress_.report(percent, localizedText(downloadLabel()));
        }
    }
}

void WindowsUpdate::verify(const QString& mode)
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
        const bool manifest = mode == QLatin1String("--verify-manifest");
        // The pinned helper authenticates the URLs. Legacy helpers can only use the full ZIP.
        if (status != QProcess::NormalExit || (code != 0 && !(manifest && (code == 10 || code == 11)))) {
            retryFullOrFail(QStringLiteral("Windows updater rejected the update"));
        } else if (manifest) {
            download(code == 11 ? Download::FileList : Download::Full);
        } else if (mode == QLatin1String("--plan-files")) {
            if (readPlan()) {
                nextObject();
            } else {
                retryFullOrFail(QStringLiteral("invalid file download plan"));
            }
        } else {
            discardFiles();
            if (progress_.token() == jobToken_) {
                progress_.end();
            }
            jobToken_ = 0;
            readyToInstall_ = true;
            emit restartRequested();
        }
    });
    process->setProgram(helper_);
    QStringList arguments{mode, task_->path()};
    if (mode == QLatin1String("--plan-files") || mode == QLatin1String("--prepare-files")) {
        // A confirmed revision can be newer than the portable copy that owns the helper.
        arguments.append(QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/..")));
    }
    process->setArguments(arguments);
    process->start();
}

void WindowsUpdate::discardFiles()
{
    objects_.clear();
    QDir task(task_->path());
    const auto downloads = task.entryList({QStringLiteral("*.zip"), QStringLiteral("files.txt"),
                                           QStringLiteral("plan.txt")}, QDir::Files);
    for (const auto& name : downloads) {
        task.remove(name);
    }
}

void WindowsUpdate::retryFullOrFail(const QString& reason)
{
    if (kind_ == Download::Full) {
        fail(reason);
        return;
    }
    debug_log::appendLine(debug_log::Channel::Runtime, QStringLiteral("update/patch"), reason, true);
    archive_.close();
    discardFiles();
    retrying_ = true;
    download(Download::Full);
}

void WindowsUpdate::confirmStartup()
{
    const QString event = qEnvironmentVariable("MIACODE_UPDATE_READY");
    const QString expected = qEnvironmentVariable("MIACODE_UPDATE_VERSION");
    const bool recovered = qEnvironmentVariableIsSet("MIACODE_UPDATE_RECOVERED");
    qunsetenv("MIACODE_UPDATE_READY");
    qunsetenv("MIACODE_UPDATE_VERSION");
    qunsetenv("MIACODE_UPDATE_RECOVERED");
    if (recovered) {
        requests_.postToast(NoticeSeverity::Warning, localizedText("dialog.update.recovered")
            .arg(QStringLiteral(MIACODE_VERSION_STRING)));
    }
    if (event.startsWith(QStringLiteral("Local\\MiaCodeReady-"))
        && expected == QStringLiteral(MIACODE_VERSION_STRING)) {
        const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, event.toStdWString().c_str());
        if (ready) {
            if (SetEvent(ready)) {
                requests_.postToast(NoticeSeverity::Information, localizedText("dialog.update.updated").arg(expected));
            }
            CloseHandle(ready);
        }
    }
}

void WindowsUpdate::closeCancelled()
{
    if (readyToInstall_) {
        reset();
    }
}

void WindowsUpdate::startInstaller()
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

void WindowsUpdate::reset()
{
    ++generation_;
    readyToInstall_ = false;
    fields_.clear();
    objects_.clear();
    kind_ = Download::Full;
    retrying_ = false;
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

void WindowsUpdate::fail(const QString& reason)
{
    debug_log::appendLine(debug_log::Channel::Runtime, QStringLiteral("update/windows"), reason, true);
    reset();
    requests_.postNotice(NoticeSeverity::Error, localizedText(kTitle),
                         localizedText("dialog.update.install_failed"));
}

} // namespace miacode::update
