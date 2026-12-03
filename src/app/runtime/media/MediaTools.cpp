#include "common/LocalizedText.h"

#include "media_tools/media/AudioVolumeBalance.h"
#include "media_tools/media/PvCompressionPolicy.h"
#include "media_tools/media/MediaPrependPolicy.h"
#include "media_tools/media/VideoAudioAlignment.h"
#include "media_tools/media/VideoCompression.h"
#include "app/services/UiRequestService.h"
#include "app/services/JobProgressService.h"
#include "app/services/ChartWorkspace.h"
#include "app/runtime/media/MediaJobsHost.h"
#include "app/runtime/Shared.h"
#include "app/runtime/shell/ShellHost.h"

#include "AppVersion.h"
#include "audio/AudioService.h"
#include "core/chart/ChartAssetPaths.h"
#include "core/chart/document/ChartClockCount.h"
#include "app/services/Id3TagReader.h"
#include "common/OperationLog.h"
#include "core/scene/PreviewSfxAssets.h"
#include "core/video/PreviewGameplayConfig.h"
#include "audio/waveform/WaveformCache.h"
#include "preview/runtime/PreviewRuntime.h"
#include "app/runtime/latency/LatencyAnalysis.h"

#include <QDesktopServices>
#include <QFutureWatcher>
#include <QTemporaryDir>
#include <QtConcurrentRun>
#include <QUrl>
#include <QtCore>
#include <QtGui>
#include <cmath>

#include "common/DebugLog.h"
#include "common/DebugOptions.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <RestartManager.h>
#pragma comment(lib, "Rstrtmgr.lib")
#endif

using namespace miacode::runtime::shared;

namespace {

// --- "pv占用" diagnostics -------------------------------------------------
// Name the process(es) currently holding `path` open, via the Windows Restart
// Manager. Tells us whether the lock is MiaCode itself (internal handle leak)
// or an external program. See project_pv_file_lock_release.
#ifdef Q_OS_WIN
QString describeFileLockHolders(const QString& path)
{
    DWORD session = 0;
    WCHAR sessionKey[CCH_RM_SESSION_KEY + 1] = {0};
    if (RmStartSession(&session, 0, sessionKey) != ERROR_SUCCESS) {
        return qtTrId("media_tools.lock_session_failed");
    }
    QString result;
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    LPCWSTR resources[1] = { native.c_str() };
    if (RmRegisterResources(session, 1, resources, 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
        UINT needed = 0;
        UINT count = 16;
        RM_PROCESS_INFO infos[16];
        DWORD reasons = 0;
        const DWORD rc = RmGetList(session, &needed, &count, infos, &reasons);
        if (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA) {
            const DWORD self = GetCurrentProcessId();
            const UINT shown = count < 16 ? count : 16;
            QStringList holders;
            for (UINT i = 0; i < shown; ++i) {
                const DWORD pid = infos[i].Process.dwProcessId;
                QString name = QString::fromWCharArray(infos[i].strAppName);
                if (name.isEmpty()) {
                    name = QStringLiteral("?");
                }
                holders << QStringLiteral("%1(PID=%2%3)")
                               .arg(name)
                               .arg(pid)
                               .arg(pid == self ? qtTrId("media_tools.lock_holder_this_process") : QString());
            }
            if (needed > shown) {
                holders << QStringLiteral("…(+%1)").arg(needed - shown);
            }
            result = holders.isEmpty() ? qtTrId("media_tools.lock_holder_none") : holders.join(QStringLiteral("; "));
        } else {
            result = qtTrId("media_tools.lock_query_failed").arg(static_cast<uint>(rc));
        }
    } else {
        result = qtTrId("media_tools.lock_register_failed");
    }
    RmEndSession(session);
    return result;
}
// Try to open with NO sharing. Succeeds only if nothing holds the file; on
// failure the Win32 error distinguishes a sharing lock (32) from access-denied
// (5), not-found (2), etc. — so we can tell "locked" from "fails for another
// reason" even when the Restart Manager reports no holder.
QString probeWin32Access(const QString& path)
{
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    HANDLE h = CreateFileW(native.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return QStringLiteral("excl_open=ok");
    }
    return QStringLiteral("excl_open=err%1").arg(static_cast<uint>(GetLastError()));
}
#else
QString describeFileLockHolders(const QString&) { return QString(); }
QString probeWin32Access(const QString&) { return QString(); }
#endif

void logFileLockDiag(const QString& where, const QString& path, bool force = false)
{
    if (!force && !miacode::debug_options::runtimeDebugOutputEnabled()) {
        return;
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("diag/file_lock"),
        QStringLiteral("where=%1 path=%2 %3 holders=%4")
            .arg(where, path, probeWin32Access(path), describeFileLockHolders(path)),
        force, force ? miacode::debug_log::Level::Error : miacode::debug_log::Level::Debug);
}

bool mediaToolFileIsExecutable(const QString& path)
{
    const QFileInfo info(path);
    return info.exists() && info.isFile() && info.isExecutable();
}

QString resolveMediaToolFfmpegExecutable()
{
#ifdef Q_OS_WIN
    const QString ffmpegName = QStringLiteral("ffmpeg.exe");
#else
    const QString ffmpegName = QStringLiteral("ffmpeg");
#endif
    const QString envPath = qEnvironmentVariable("MIACODE_FFMPEG_PATH", qEnvironmentVariable("MIACODE_FFMPEG"));
    if (mediaToolFileIsExecutable(envPath)) {
        return QDir::cleanPath(QFileInfo(envPath).absoluteFilePath());
    }

    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates{
        appDir.filePath(ffmpegName),
        appDir.filePath(QStringLiteral("ffmpeg/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../Resources/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../../third_party/ffmpeg/windows/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../../third_party/ffmpeg/macos/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../../third_party/ffmpeg/linux/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../../../third_party/ffmpeg/windows/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../../../third_party/ffmpeg/macos/%1").arg(ffmpegName)),
        appDir.filePath(QStringLiteral("../../../third_party/ffmpeg/linux/%1").arg(ffmpegName)),
        QStringLiteral("/opt/homebrew/bin/%1").arg(ffmpegName),
        QStringLiteral("/usr/local/bin/%1").arg(ffmpegName),
    };
    for (const QString& candidate : candidates) {
        if (mediaToolFileIsExecutable(candidate)) {
            return QDir::cleanPath(QFileInfo(candidate).absoluteFilePath());
        }
    }

    const QString fromPath = QStandardPaths::findExecutable(ffmpegName);
    if (mediaToolFileIsExecutable(fromPath)) {
        return QDir::cleanPath(QFileInfo(fromPath).absoluteFilePath());
    }
    return QString();
}

// Windows can briefly refuse a rename/remove while the file is still held by a
// just-released decoder handle, an antivirus on-write scan, or Explorer's
// preview/thumbnail handler. Retry with a short backoff (~2s max) so these
// transient locks don't fail the whole operation. processEvents keeps the modal
// progress UI responsive between attempts. See project_pv_file_lock_release.
constexpr int kFileLockRetryAttempts = 40;
constexpr int kFileLockRetryDelayMs = 50;

void pumpFileLockRetryDelay()
{
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    QThread::msleep(kFileLockRetryDelayMs);
}

bool removeWithRetry(const QString& path)
{
    if (!QFileInfo::exists(path)) {
        return true;
    }
    for (int attempt = 0; attempt < kFileLockRetryAttempts; ++attempt) {
        if (QFile::remove(path)) {
            return true;
        }
        pumpFileLockRetryDelay();
    }
    return false;
}

bool renameWithRetry(const QString& from, const QString& to)
{
    for (int attempt = 0; attempt < kFileLockRetryAttempts; ++attempt) {
        if (QFile::rename(from, to)) {
            return true;
        }
        pumpFileLockRetryDelay();
    }
    return false;
}

bool copyFileReplacing(const QString& sourcePath, const QString& destinationPath, miacode::LocalizedText* error)
{
    // Diagnostic bracket #1: who holds the source right after the preview
    // release (and before any ffmpeg work). For pv ops sourcePath is pv.mp4.
    logFileLockDiag(QStringLiteral("copy_entry_src"), sourcePath);
    removeWithRetry(destinationPath);
    for (int attempt = 0; attempt < kFileLockRetryAttempts; ++attempt) {
        if (QFile::copy(sourcePath, destinationPath)) {
            return true;
        }
        // A failed copy can leave a partial/zero-byte destination; clear it
        // before the next attempt so QFile::copy doesn't bail on "already exists".
        QFile::remove(destinationPath);
        pumpFileLockRetryDelay();
    }
    if (error != nullptr) {
        *error = miacode::localizedText("media_tools.failed_to_write_file_1")
            .arg(destinationPath);
    }
    return false;
}

bool restoreFileFromBackup(const QString& backupPath, const QString& destinationPath, miacode::LocalizedText* error)
{
    if (!QFileInfo::exists(backupPath)) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.backup_not_found").arg(backupPath);
        }
        return false;
    }
    if (!copyFileReplacing(backupPath, destinationPath, error)) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.failed_to_restore_backup_to")
                .arg(destinationPath);
        }
        return false;
    }
    return true;
}

int mediaBlankClockCountFromFields(const QVector<SimaiRawField>& fields)
{
    for (const SimaiRawField& field : fields) {
        if (field.key.compare(QStringLiteral("clock_count"), Qt::CaseInsensitive) != 0
            && field.key.compare(QStringLiteral("clockcount"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        bool ok = false;
        const int value = field.value.trimmed().toInt(&ok);
        if (ok && value > 0) {
            return value;
        }
        return 0;
    }
    return 0;
}

int mediaBlankBeatsFromMeterId(const QString& meterId)
{
    bool ok = false;
    const int slash = meterId.indexOf(QChar('/'));
    const int numerator = slash > 0 ? meterId.left(slash).toInt(&ok) : 0;
    return ok && numerator > 0 ? numerator : 4;
}

bool replaceFileWithTemp(const QString& tempPath, const QString& destinationPath, miacode::LocalizedText* error)
{
    const QString replacingPath = destinationPath + QStringLiteral(".replacing");
    removeWithRetry(replacingPath);
    // Diagnostic bracket #2: who holds the file right before we rename it
    // (after ffmpeg finished). Compare with bracket #1 to tell "never released"
    // from "re-acquired during the encode".
    logFileLockDiag(QStringLiteral("before_rename"), destinationPath);
    if (!renameWithRetry(destinationPath, replacingPath)) {
        const QString diag = QStringLiteral("%1 | %2")
                                 .arg(probeWin32Access(destinationPath),
                                      describeFileLockHolders(destinationPath));
        logFileLockDiag(QStringLiteral("rename_failed"), destinationPath, /*force=*/true);
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.failed_to_stage_original_file")
                .arg(destinationPath)
                + miacode::localizedText("media_tools.lock_diagnosis").arg(diag);
        }
        return false;
    }
    if (!renameWithRetry(tempPath, destinationPath)) {
        renameWithRetry(replacingPath, destinationPath);
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.replace_failed").arg(destinationPath);
        }
        return false;
    }
    removeWithRetry(replacingPath);
    return true;
}

// Runs ffmpeg on the shell's shared progress surface. When
// `totalDurationSeconds` is positive the bar tracks real percent-done by
// reading ffmpeg's machine-readable `-progress pipe:1` stream: each block
// carries an `out_time_us=` line (the output timestamp reached so far) which,
// divided by the expected total duration, gives the percentage. When the
// duration is unknown (<= 0) it falls back to an indeterminate busy bar.
bool runFfmpegBlocking(
    const QString& ffmpegPath,
    const QStringList& args,
    miacode::JobProgressService* jobProgress,
    const miacode::LocalizedText& title,
    const miacode::LocalizedText& label,
    double totalDurationSeconds,
    miacode::LocalizedText* error,
    bool* cancelled = nullptr,
    quint64 existingJobToken = 0)
{
    if (jobProgress == nullptr) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.progress_unavailable");
        }
        return false;
    }
    if (cancelled != nullptr) {
        *cancelled = false;
    }
    const bool determinate = totalDurationSeconds > 0.0;
    const bool ownsJob = existingJobToken == 0;
    if (ownsJob && jobProgress->active()) {
        if (error != nullptr) *error = miacode::localizedText("job_progress.busy");
        return false;
    }
    const quint64 jobToken = ownsJob
        ? jobProgress->begin(title, label, /*cancellable=*/true)
        : existingJobToken;
    const auto cancellationRequested = [jobProgress, jobToken, cancelled, error]() {
        if (jobProgress->active() && jobProgress->token() == jobToken
            && !jobProgress->cancelRequested()) {
            return false;
        }
        if (cancelled != nullptr) {
            *cancelled = true;
        }
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.canceled");
        }
        return true;
    };
    const auto endJob = [jobProgress, jobToken, ownsJob]() {
        if (ownsJob && jobProgress->token() == jobToken) {
            jobProgress->end();
        }
    };
    if (cancellationRequested()) {
        endJob();
        return false;
    }
    if (determinate) {
        jobProgress->report(0, label);
    } else {
        jobProgress->reportIndeterminate(label);
    }
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    if (cancellationRequested()) {
        endJob();
        return false;
    }

    QStringList progressArgs;
    progressArgs << QStringLiteral("-progress") << QStringLiteral("pipe:1")
                 << QStringLiteral("-nostats")
                 << args;

    QProcess process;
    // Keep the channels separate: `-progress` writes to stdout while ffmpeg's
    // human-readable diagnostics (which we surface on failure) go to stderr.
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(ffmpegPath, progressArgs, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000)) {
        endJob();
        if (error != nullptr) {
            *error = process.errorString();
        }
        return false;
    }

    QString progressBuffer;
    QString stderrTail;
    const auto pump = [&]() {
        const QByteArray out = process.readAllStandardOutput();
        if (jobProgress->token() == jobToken && determinate && !out.isEmpty()) {
            progressBuffer += QString::fromLatin1(out);
            const int lastNewline = progressBuffer.lastIndexOf(QLatin1Char('\n'));
            if (lastNewline >= 0) {
                const QString complete = progressBuffer.left(lastNewline);
                progressBuffer = progressBuffer.mid(lastNewline + 1);
                static const QRegularExpression outTimePattern(QStringLiteral(R"(out_time_us=(\d+))"));
                qint64 lastMicros = -1;
                QRegularExpressionMatchIterator it = outTimePattern.globalMatch(complete);
                while (it.hasNext()) {
                    lastMicros = it.next().captured(1).toLongLong();
                }
                if (lastMicros >= 0) {
                    const double seconds = static_cast<double>(lastMicros) / 1000000.0;
                    // Cap at 99% until the process actually exits so the
                    // bar doesn't read "done" while ffmpeg is still muxing.
                    jobProgress->report(
                        qBound(0, qRound(seconds / totalDurationSeconds * 100.0), 99), label);
                }
            }
        }
        const QByteArray err = process.readAllStandardError();
        if (!err.isEmpty()) {
            stderrTail += QString::fromLocal8Bit(err);
            if (stderrTail.size() > 8000) {
                stderrTail = stderrTail.right(8000);
            }
        }
    };

    while (process.state() != QProcess::NotRunning) {
        process.waitForReadyRead(100);
        pump();
        // AllEvents (not ExcludeUserInputEvents) so the overlay's Cancel button
        // receives clicks; the overlay swallows input to everything beneath it.
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (cancellationRequested()) {
            process.kill();
            process.waitForFinished(2000);
            endJob();
            return false;
        }
    }
    process.waitForFinished(200);
    pump();  // drain anything emitted between the last read and exit
    if (cancellationRequested()) {
        endJob();
        return false;
    }
    if (determinate) {
        jobProgress->report(100, label);
    }
    endJob();

    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (error != nullptr) {
            const QString trimmed = stderrTail.trimmed();
            *error = trimmed.isEmpty()
                ? miacode::localizedText("media_tools.ffmpeg_exit_error").arg(process.exitCode())
                : miacode::LocalizedText(trimmed.right(2000));
        }
        return false;
    }
    return true;
}

bool probeMediaDurationSeconds(const QString& ffmpegPath, const QString& mediaPath, double* durationSeconds, miacode::LocalizedText* error)
{
    QStringList args;
    args << QStringLiteral("-hide_banner")
         << QStringLiteral("-i") << mediaPath
         << QStringLiteral("-f") << QStringLiteral("null")
         << QStringLiteral("-");

    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(ffmpegPath, args, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000)) {
        if (error != nullptr) {
            *error = process.errorString();
        }
        return false;
    }
    if (!process.waitForFinished(30000)) {
        process.kill();
        process.waitForFinished(3000);
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.duration_probe_timeout");
        }
        return false;
    }

    const QString output = QString::fromLocal8Bit(process.readAll());
    static const QRegularExpression durationPattern(
        QStringLiteral(R"(Duration:\s*(\d+):(\d+):(\d+(?:\.\d+)?))")
    );
    const QRegularExpressionMatch match = durationPattern.match(output);
    if (!match.hasMatch()) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.duration_read_failed");
        }
        return false;
    }

    const double hours = match.captured(1).toDouble();
    const double minutes = match.captured(2).toDouble();
    const double seconds = match.captured(3).toDouble();
    const double totalSeconds = hours * 3600.0 + minutes * 60.0 + seconds;
    if (!(totalSeconds > 0.0)) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.duration_invalid");
        }
        return false;
    }
    if (durationSeconds != nullptr) {
        *durationSeconds = totalSeconds;
    }
    return true;
}

bool convertTrackTo44100Hz(
    const QString& ffmpegPath,
    const QString& trackPath,
    miacode::JobProgressService* jobProgress,
    miacode::LocalizedText* error,
    bool* cancelled = nullptr)
{
    const QFileInfo trackInfo(trackPath);
    const QString backupPath = trackInfo.dir().filePath(QStringLiteral("track_bak.mp3"));
    const QString tempPath = trackInfo.dir().filePath(QStringLiteral(".miacode_track_44100_tmp.mp3"));
    QFile::remove(tempPath);
    if (!copyFileReplacing(trackPath, backupPath, error)) {
        return false;
    }

    // Best-effort duration probe so the progress bar can read real percent;
    // a failed probe just degrades to the indeterminate busy bar.
    double trackDurationSeconds = 0.0;
    probeMediaDurationSeconds(ffmpegPath, backupPath, &trackDurationSeconds, nullptr);

    QStringList args;
    args << QStringLiteral("-hide_banner")
         << QStringLiteral("-y")
         << QStringLiteral("-i") << backupPath
         << QStringLiteral("-vn")
         << QStringLiteral("-ar") << QStringLiteral("44100")
         << QStringLiteral("-c:a") << QStringLiteral("libmp3lame")
         << QStringLiteral("-q:a") << QStringLiteral("2")
         << tempPath;
    if (!runFfmpegBlocking(
            ffmpegPath,
            args,
            jobProgress,
            miacode::localizedText("media_tools.processing_audio"),
            miacode::localizedText("media_tools.processing_audio"),
            trackDurationSeconds,
            error,
            cancelled)) {
        QFile::remove(tempPath);
        return false;
    }
    return replaceFileWithTemp(tempPath, trackPath, error);
}

bool prependTrackSilence(
    const QString& ffmpegPath,
    const QString& trackPath,
    double silenceSeconds,
    miacode::JobProgressService* jobProgress,
    miacode::LocalizedText* error,
    bool* cancelled = nullptr)
{
    const QFileInfo trackInfo(trackPath);
    const QString backupPath = trackInfo.dir().filePath(QStringLiteral("%1_bak.%2").arg(trackInfo.completeBaseName(), trackInfo.suffix()));
    const QString tempPath = trackInfo.dir().filePath(QStringLiteral(".miacode_track_prepend_tmp.%1").arg(trackInfo.suffix()));
    QFile::remove(tempPath);
    if (!copyFileReplacing(trackPath, backupPath, error)) {
        return false;
    }

    // Output runs for the original track plus the prepended silence; probe
    // the source so the progress bar can track real percent (best-effort).
    double inputDurationSeconds = 0.0;
    probeMediaDurationSeconds(ffmpegPath, backupPath, &inputDurationSeconds, nullptr);
    const double totalDurationSeconds =
        inputDurationSeconds > 0.0 ? inputDurationSeconds + silenceSeconds : 0.0;

    const QStringList args = miacode::media::makeAudioPrependArguments(
        backupPath, tempPath, trackInfo.suffix(), silenceSeconds);
    if (!runFfmpegBlocking(
            ffmpegPath,
            args,
            jobProgress,
            miacode::localizedText("media_tools.processing_audio"),
            miacode::localizedText("media_tools.processing_audio"),
            totalDurationSeconds,
            error,
            cancelled)) {
        QFile::remove(tempPath);
        return false;
    }
    return replaceFileWithTemp(tempPath, trackPath, error);
}

bool probeVideoDimensions(const QString& ffmpegPath, const QString& mediaPath, QSize* dimensions, miacode::LocalizedText* error)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(
        ffmpegPath,
        {QStringLiteral("-hide_banner"), QStringLiteral("-i"), mediaPath},
        QIODevice::ReadOnly);
    if (!process.waitForStarted(5000)) {
        if (error != nullptr) {
            *error = process.errorString();
        }
        return false;
    }
    if (!process.waitForFinished(30000)) {
        process.kill();
        process.waitForFinished(3000);
        if (error != nullptr) {
            *error = QStringLiteral("Timed out while probing video dimensions.");
        }
        return false;
    }

    const QString output = QString::fromLocal8Bit(process.readAll());
    static const QRegularExpression dimensionsPattern(
        QStringLiteral(R"(Video:.*?\s(\d{2,})x(\d{2,})(?:[\s,]))"));
    const QRegularExpressionMatch match = dimensionsPattern.match(output);
    if (!match.hasMatch()) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.pv_geometry_probe_failed");
        }
        return false;
    }
    const QSize size(match.captured(1).toInt(), match.captured(2).toInt());
    if (!size.isValid()) {
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.pv_geometry_probe_failed");
        }
        return false;
    }
    if (dimensions != nullptr) {
        *dimensions = size;
    }
    return true;
}


bool prependPvBlack(
    const QString& ffmpegPath,
    const QString& pvPath,
    double silenceSeconds,
    miacode::JobProgressService* jobProgress,
    miacode::LocalizedText* error,
    bool* cancelled = nullptr)
{
    const QFileInfo pvInfo(pvPath);
    const QString backupPath = pvInfo.dir().filePath(
        QStringLiteral("%1_bak.%2").arg(pvInfo.completeBaseName(), pvInfo.suffix())
    );
    const QString tempPath = pvInfo.dir().filePath(QStringLiteral(".miacode_pv_prepend_tmp.mp4"));
    QFile::remove(tempPath);
    if (!copyFileReplacing(pvPath, backupPath, error)) {
        return false;
    }

    // Keep the source geometry/timing and size the encode against the original
    // average bitrate instead of upscaling every PV to a fixed 1080p CRF encode.
    double inputDurationSeconds = 0.0;
    if (!probeMediaDurationSeconds(ffmpegPath, backupPath, &inputDurationSeconds, error)) {
        return false;
    }
    QSize inputDimensions;
    if (!probeVideoDimensions(ffmpegPath, backupPath, &inputDimensions, error)) {
        return false;
    }
    const double totalDurationSeconds =
        inputDurationSeconds + silenceSeconds;

    QTemporaryDir passLogDirectory;
    if (!passLogDirectory.isValid()) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not create the two-pass log directory.");
        }
        return false;
    }

    miacode::media::PvCompressionPlan plan = miacode::media::makePvPrependCompressionPlan(
        pvInfo.size(),
        inputDurationSeconds,
        silenceSeconds);
    qint64 outputBytes = 0;
    bool encoded = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        QFile::remove(tempPath);
        const QString passLogPath = QDir(passLogDirectory.path()).filePath(
            QStringLiteral("x264-prepend-attempt-%1").arg(attempt));
        const QStringList firstPass = miacode::media::makePvPrependPassArguments(
            backupPath, tempPath, passLogPath, plan, silenceSeconds, 1);
        const QStringList secondPass = miacode::media::makePvPrependPassArguments(
            backupPath, tempPath, passLogPath, plan, silenceSeconds, 2);
        if (!runFfmpegBlocking(
                ffmpegPath,
                firstPass,
                jobProgress,
                miacode::localizedText("media_tools.processing_pv_mp4"),
                miacode::localizedText("media_tools.processing_pv_mp4"),
                totalDurationSeconds,
                error,
                cancelled)
            || !runFfmpegBlocking(
                ffmpegPath,
                secondPass,
                jobProgress,
                miacode::localizedText("media_tools.processing_pv_mp4"),
                miacode::localizedText("media_tools.processing_pv_mp4"),
                totalDurationSeconds,
                error,
                cancelled)) {
            QFile::remove(tempPath);
            return false;
        }

        double outputDurationSeconds = 0.0;
        QSize outputDimensions;
        if (!probeMediaDurationSeconds(ffmpegPath, tempPath, &outputDurationSeconds, error)
            || !probeVideoDimensions(ffmpegPath, tempPath, &outputDimensions, error)) {
            QFile::remove(tempPath);
            return false;
        }
        if (outputDimensions != inputDimensions
            || std::abs(outputDurationSeconds - totalDurationSeconds) > 0.25) {
            QFile::remove(tempPath);
            if (error != nullptr) {
                *error = miacode::localizedText("media_tools.prepend_pv_geometry_mismatch");
            }
            return false;
        }

        outputBytes = QFileInfo(tempPath).size();
        if (miacode::media::isAcceptablePvPrependOutput(plan, outputBytes)) {
            encoded = true;
            break;
        }
        if (attempt == 0) {
            plan = miacode::media::adjustedPvCompressionPlan(plan, outputBytes);
        }
    }

    if (!encoded) {
        QFile::remove(tempPath);
        if (error != nullptr) {
            *error = miacode::localizedText("media_tools.prepend_pv_size_limit_failed");
        }
        return false;
    }
    return replaceFileWithTemp(tempPath, pvPath, error);
}

QString resolveChartMp4Path(const QString& chartPath, const QString& videoFieldValue)
{
    if (chartPath.isEmpty()) {
        return QString();
    }
    const QString chartDirectory = QFileInfo(chartPath).absolutePath();
    const QString trimmedField = videoFieldValue.trimmed();
    if (!trimmedField.isEmpty()) {
        const QFileInfo fieldInfo(trimmedField);
        const QString candidate = fieldInfo.isAbsolute()
            ? QDir::cleanPath(trimmedField)
            : QDir::cleanPath(QDir(chartDirectory).filePath(trimmedField));
        if (QFileInfo(candidate).isFile() && miacode::chart_assets::isVideoBackgroundPath(candidate)) {
            return candidate;
        }
    }

    const QDir directory(chartDirectory);
    for (const QString& name : {QStringLiteral("bg.mp4"), QStringLiteral("pv.mp4")}) {
        const QString candidate = directory.filePath(name);
        if (QFileInfo(candidate).isFile()) {
            return QDir::cleanPath(candidate);
        }
    }
    return QString();
}

template<typename Result>
struct AsyncMediaJob {
    QObject callbackContext;
    QFutureWatcher<Result> watcher;
    std::shared_ptr<std::atomic_bool> cancellation;
    QMetaObject::Connection finishedConnection;
    QMetaObject::Connection cancellationConnection;
    QMetaObject::Connection ownershipConnection;
    QMetaObject::Connection workspaceConnection;
    QPointer<miacode::JobProgressService> progress;
    quint64 token = 0;
    quint64 sequence = 0;
    bool running = false;

    void disconnectCallbacks()
    {
        QObject::disconnect(finishedConnection);
        QObject::disconnect(cancellationConnection);
        QObject::disconnect(ownershipConnection);
        QObject::disconnect(workspaceConnection);
    }

    void shutdown()
    {
        disconnectCallbacks();
        if (cancellation != nullptr) {
            cancellation->store(true, std::memory_order_relaxed);
        }
        // Workers never wait for a GUI callback, so shutdown can join them safely.
        watcher.waitForFinished();
        running = false;
        if (progress != nullptr && progress->token() == token) {
            progress->end();
        }
    }
};

} // namespace

struct miacode::runtime::MediaJobsHost::AlignmentJob
    : AsyncMediaJob<miacode::media::VideoAudioAlignmentResult> {};

struct miacode::runtime::MediaJobsHost::CompressionJob
    : AsyncMediaJob<miacode::media::VideoCompressionResult> {};

struct miacode::runtime::MediaJobsHost::VolumeBalanceJob : QObject {
    using QObject::QObject;
    QFutureWatcher<miacode::media::AudioVolumeBalanceResult> watcher;
    std::atomic_bool cancelled = false;
    QPointer<miacode::JobProgressService> progress;
    quint64 token = 0;
};

miacode::runtime::MediaJobsHost::MediaJobsHost(
    Session& session, RuntimeContext::Ui& ui, RuntimeContext::State& state)
    : session_(session)
    , ui_(ui)
    , state_(state)
{}

miacode::runtime::MediaJobsHost::~MediaJobsHost()
{
    shutdown();
}

void miacode::runtime::MediaJobsHost::shutdown()
{
    shuttingDown_ = true;
    if (volumeBalanceJob_ != nullptr) {
        auto& job = *volumeBalanceJob_;
        job.cancelled.store(true);
        job.watcher.waitForFinished();
        const auto progress = job.progress;
        const auto token = job.token;
        volumeBalanceJob_.reset();
        if (progress != nullptr && progress->active() && progress->token() == token) {
            progress->end();
        }
    }
    if (alignmentJob_ != nullptr) {
        alignmentJob_->shutdown();
    }
    if (compressionJob_ != nullptr) {
        compressionJob_->shutdown();
    }
}

bool miacode::runtime::MediaJobsHost::rejectBusyJob() const
{
    const auto* progress = session_.jobProgressService();
    if (progress == nullptr || !progress->active()) return false;
    if (auto* requests = session_.uiRequestService()) {
        requests->postToast(miacode::NoticeSeverity::Information,
            miacode::localizedText("job_progress.busy"));
    }
    return true;
}

void miacode::runtime::MediaJobsHost::balanceAudioVolume()
{
    if (shuttingDown_ || rejectBusyJob()) {
        return;
    }
    auto* const requests = session_.uiRequestService();
    if (requests == nullptr) {
        return;
    }
    const auto title = miacode::localizedText("media_tools.volume_balance");
    const auto snapshot = session_.applicationServices_.workspace().snapshot();
    if (resolveCurrentChartDirectory().isEmpty()) {
        requests->postNotice(miacode::NoticeSeverity::Warning, title,
                             miacode::localizedText("media_tools.open_or_save_a_chart"));
        return;
    }
    const auto paths = resolveMediaBlankPaths(MediaBlankTarget::Track);
    const QString trackPath = paths.inputPath;
    if (!QFileInfo(trackPath).isFile()) {
        requests->postNotice(miacode::NoticeSeverity::Warning, title,
                             miacode::localizedText("media_tools.volume_balance_missing_track"));
        return;
    }
    const QString ffmpegPath = resolveMediaToolFfmpegExecutable();
    if (ffmpegPath.isEmpty()) {
        requests->postNotice(miacode::NoticeSeverity::Error, title,
                             miacode::localizedText("media_tools.ffmpeg_was_not_found_place"));
        return;
    }
    requests->requestConfirmation(
        title, miacode::localizedText("media_tools.volume_balance_confirm").arg(paths.inputName),
        miacode::localizedText("action.ok"),
        [this, snapshot, ffmpegPath, trackPath, backupPath = paths.backupPath](bool accepted) {
            if (!accepted || shuttingDown_ || rejectBusyJob()) {
                return;
            }
            const auto current = session_.applicationServices_.workspace().snapshot();
            if (current.documentOpenGeneration == snapshot.documentOpenGeneration
                && current.filePath == snapshot.filePath) {
                runAudioVolumeBalance(ffmpegPath, trackPath, backupPath);
            }
        });
}

void miacode::runtime::MediaJobsHost::runAudioVolumeBalance(
    const QString& ffmpegPath, const QString& trackPath, const QString& backupPath)
{
    auto* const progress = session_.jobProgressService();
    if (progress == nullptr || volumeBalanceJob_ != nullptr) {
        return;
    }
    const auto snapshot = session_.applicationServices_.workspace().snapshot();
    const auto title = miacode::localizedText("media_tools.volume_balance");
    volumeBalanceJob_ = std::make_unique<VolumeBalanceJob>(&session_);
    auto* const job = volumeBalanceJob_.get();
    job->progress = progress;
    job->token = progress->begin(title, miacode::localizedText("media_tools.processing_audio"), true);
    progress->reportIndeterminate(miacode::localizedText("media_tools.processing_audio"));

    QObject::connect(progress, &miacode::JobProgressService::changed, &job->watcher, [job] {
        if (!job->progress->active() || job->progress->token() != job->token
            || job->progress->cancelRequested()) {
            job->cancelled.store(true);
        }
    });
    QObject::connect(&job->watcher, &QFutureWatcherBase::finished, &session_, [this, job, snapshot, title] {
        const auto result = job->watcher.result();
        const bool ownsProgress = job->progress != nullptr && job->progress->active()
            && job->progress->token() == job->token;
        const auto current = session_.applicationServices_.workspace().snapshot();
        if (current.documentOpenGeneration == snapshot.documentOpenGeneration
            && current.filePath == snapshot.filePath) {
            reloadPreviewMediaAfterFileOperation(true);
        }
        if (ownsProgress) {
            job->progress->end();
        }
        volumeBalanceJob_.release()->deleteLater();
        auto* const requests = session_.uiRequestService();
        if (shuttingDown_ || !ownsProgress || requests == nullptr) {
            return;
        }
        using miacode::media::AudioVolumeBalanceStatus;
        switch (result.status) {
        case AudioVolumeBalanceStatus::Saved:
            requests->postToast(miacode::NoticeSeverity::Information,
                                miacode::localizedText("media_tools.volume_balance_saved"));
            break;
        case AudioVolumeBalanceStatus::Unchanged:
            requests->postToast(miacode::NoticeSeverity::Information,
                                miacode::localizedText("media_tools.volume_balance_unchanged"));
            break;
        case AudioVolumeBalanceStatus::Cancelled:
            requests->postToast(miacode::NoticeSeverity::Information,
                                miacode::localizedText("media_tools.canceled"));
            break;
        case AudioVolumeBalanceStatus::Failed:
            requests->postNotice(miacode::NoticeSeverity::Error, title, result.message, result.details);
            break;
        }
    });
    releasePreviewMediaForFileOperation();
    job->watcher.setFuture(QtConcurrent::run([job, ffmpegPath, trackPath, backupPath] {
        return miacode::media::runAudioVolumeBalance(ffmpegPath, trackPath, backupPath, job->cancelled);
    }));
}

void miacode::runtime::MediaJobsHost::onCompressBackgroundVideo()
{
    MC_OP("miacode::runtime::MediaJobsHost::onCompressBackgroundVideo");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    miacode::JobProgressService* const jobProgress = session_.jobProgressService();
    if (shuttingDown_ || requests == nullptr || jobProgress == nullptr || jobProgress->active()
        || (alignmentJob_ != nullptr && alignmentJob_->running)
        || (compressionJob_ != nullptr && compressionJob_->running)) {
        return;
    }
    const miacode::LocalizedText title = miacode::localizedText("media_tools.compress_video");
    const QString chartDirPath = resolveCurrentChartDirectory();
    if (chartDirPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.open_or_save_a_chart"));
        return;
    }

    const QString videoPath = miacode::chart_assets::resolveChartVideoPath(
        session_.currentFilePath_, session_.applicationServices_.workspace().document().videoPath);
    if (!QFileInfo::exists(videoPath)) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.no_background_mp4_video_was"));
        return;
    }

    const QFileInfo videoInfo(videoPath);
    // Size gate up-front: if the video is already under 20 MB there is nothing
    // to compress, so say so immediately instead of making the user confirm
    // first and only then discovering there's no work to do.
    const qint64 videoSizeBytes = videoInfo.size();
    if (videoSizeBytes > 0
        && videoSizeBytes < miacode::media::kPvCompressionHardLimitBytes) {
        requests->postNotice(
            miacode::NoticeSeverity::Information, title,
            miacode::localizedText("media_tools.the_current_video_is_already_2")
                .arg(QLocale().formattedDataSize(videoSizeBytes)));
        return;
    }
    const QString backupName =
        QStringLiteral("%1_bak.%2").arg(videoInfo.completeBaseName(), videoInfo.suffix());
    const miacode::ChartWorkspaceSnapshot snapshot =
        session_.applicationServices_.workspace().snapshot();
    requests->requestConfirmation(
        title,
        miacode::localizedText("media_tools.compress_1_under_20_mib")
            .arg(videoInfo.fileName(), backupName),
        miacode::localizedText("media_tools.compress_video"),
        [this, title, videoPath, backupName, snapshot](bool accepted) {
            const miacode::ChartWorkspaceSnapshot current =
                session_.applicationServices_.workspace().snapshot();
            if (accepted && current.revision == snapshot.revision
                && current.documentOpenGeneration == snapshot.documentOpenGeneration
                && current.filePath == snapshot.filePath) {
                runCompressBackgroundVideo(title, videoPath, backupName);
            }
        });
}

void miacode::runtime::MediaJobsHost::onAlignBackgroundVideoToTrack()
{
    MC_OP("miacode::runtime::MediaJobsHost::onAlignBackgroundVideoToTrack");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    miacode::JobProgressService* const jobProgress = session_.jobProgressService();
    if (shuttingDown_ || requests == nullptr || jobProgress == nullptr || jobProgress->active()
        || (alignmentJob_ != nullptr && alignmentJob_->running)
        || (compressionJob_ != nullptr && compressionJob_->running)) {
        return;
    }
    const miacode::LocalizedText title = miacode::localizedText("media_tools.align_pv_to_audio");
    const QString chartDirPath = resolveCurrentChartDirectory();
    if (chartDirPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.open_or_save_a_chart"));
        return;
    }

    const QString trackPath = resolveLatencyDetectorTrackPath();
    if (trackPath.isEmpty() || !QFileInfo::exists(trackPath)) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.track_mp3_was_not_found"));
        return;
    }
    const QString videoPath = resolveChartMp4Path(
        session_.currentFilePath_, session_.applicationServices_.workspace().document().videoPath);
    if (videoPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.no_background_mp4_video_was"));
        return;
    }

    const QString ffmpegPath = resolveMediaToolFfmpegExecutable();
    if (ffmpegPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Error, title,
            miacode::localizedText("media_tools.ffmpeg_was_not_found_place"));
        return;
    }

    auto& workspace = session_.applicationServices_.workspace();
    const miacode::ChartWorkspaceSnapshot snapshot = workspace.snapshot();
    const auto workspaceStillCurrent = [&workspace, snapshot]() {
        const miacode::ChartWorkspaceSnapshot current = workspace.snapshot();
        return current.revision == snapshot.revision
            && current.documentOpenGeneration == snapshot.documentOpenGeneration
            && current.filePath == snapshot.filePath;
    };
    if (alignmentJob_ == nullptr) {
        alignmentJob_ = std::make_unique<AlignmentJob>();
    }
    AlignmentJob& job = *alignmentJob_;
    const quint64 sequence = ++job.sequence;
    const quint64 jobToken = jobProgress->begin(
        title, miacode::localizedText("media_tools.analyzing_audio_alignment"), /*cancellable=*/true);
    job.running = true;
    job.token = jobToken;
    job.progress = jobProgress;
    job.cancellation = std::make_shared<std::atomic_bool>(false);
    const auto cancellation = job.cancellation;
    job.workspaceConnection = QObject::connect(
        &workspace, &miacode::ChartWorkspace::changed, &job.callbackContext,
        [jobProgress, jobToken, cancellation, workspaceStillCurrent](quint64) {
            if (!workspaceStillCurrent()) {
                cancellation->store(true, std::memory_order_relaxed);
                if (jobProgress->token() == jobToken) {
                    jobProgress->requestCancel();
                }
            }
        });
    job.cancellationConnection = QObject::connect(
        jobProgress, &miacode::JobProgressService::cancellationRequested, &job.callbackContext,
        [jobToken, cancellation](quint64 token) {
            if (token == jobToken) {
                cancellation->store(true, std::memory_order_relaxed);
            }
        });
    job.ownershipConnection = QObject::connect(
        jobProgress, &miacode::JobProgressService::changed, &job.callbackContext,
        [jobProgress, jobToken, cancellation]() {
            if (!jobProgress->active() || jobProgress->token() != jobToken
                || jobProgress->cancelRequested()) {
                cancellation->store(true, std::memory_order_relaxed);
            }
        });
    job.finishedConnection = QObject::connect(
        &job.watcher, &QFutureWatcher<miacode::media::VideoAudioAlignmentResult>::finished,
        &job.callbackContext,
        [this, sequence, jobToken, title, videoPath, snapshot, workspaceStillCurrent]() {
            if (shuttingDown_ || alignmentJob_->sequence != sequence) {
                return;
            }
            AlignmentJob& completedJob = *alignmentJob_;
            const miacode::media::VideoAudioAlignmentResult result = completedJob.watcher.result();
            completedJob.disconnectCallbacks();
            if (result.status == miacode::media::VideoAudioAlignmentStatus::Failed
                && result.stage == miacode::media::VideoAudioAlignmentStage::Finalize) {
                // Diagnose before reloading the preview, which would reopen the video.
                logFileLockDiag(QStringLiteral("audio_alignment_finalize_failed"), videoPath, /*force=*/true);
                const QFileInfo videoInfo(videoPath);
                const QString backupPath = videoInfo.dir().filePath(
                    QStringLiteral("%1_bak.%2").arg(videoInfo.completeBaseName(), videoInfo.suffix()));
                logFileLockDiag(QStringLiteral("audio_alignment_backup_failed"), backupPath, /*force=*/true);
            }
            const bool ownsProgress = completedJob.progress != nullptr
                && completedJob.progress->active() && completedJob.progress->token() == jobToken;
            const miacode::ChartWorkspaceSnapshot current =
                session_.applicationServices_.workspace().snapshot();
            if (current.documentOpenGeneration == snapshot.documentOpenGeneration
                && current.filePath == snapshot.filePath) {
                reloadPreviewMediaAfterFileOperation(false);
            }
            if (ownsProgress && completedJob.progress->token() == jobToken) {
                if (result.status == miacode::media::VideoAudioAlignmentStatus::Aligned) {
                    completedJob.progress->report(
                        100, miacode::localizedText("media_tools.processing_pv_mp4"));
                }
                completedJob.progress->end();
            }
            completedJob.running = false;
            if (!ownsProgress || !workspaceStillCurrent()) {
                return;
            }
            miacode::UiRequestService* const requests = session_.uiRequestService();
            if (requests == nullptr) {
                return;
            }
            switch (result.status) {
            case miacode::media::VideoAudioAlignmentStatus::AlreadyAligned:
                requests->postNotice(
                    miacode::NoticeSeverity::Information, title,
                    miacode::localizedText("media_tools.video_alignment_already_aligned")
                        .arg(result.offsetSeconds, 0, 'f', 3));
                break;
            case miacode::media::VideoAudioAlignmentStatus::Cancelled:
                requests->postNotice(
                    miacode::NoticeSeverity::Information, title,
                    miacode::localizedText("media_tools.video_alignment_cancelled"));
                break;
            case miacode::media::VideoAudioAlignmentStatus::Failed:
                requests->postNotice(
                    result.stage == miacode::media::VideoAudioAlignmentStage::Encode
                            || result.stage == miacode::media::VideoAudioAlignmentStage::Finalize
                        ? miacode::NoticeSeverity::Error : miacode::NoticeSeverity::Warning,
                    title, result.error);
                break;
            case miacode::media::VideoAudioAlignmentStatus::Aligned: {
                const QFileInfo videoInfo(videoPath);
                const QString backupName = QStringLiteral("%1_bak.%2")
                    .arg(videoInfo.completeBaseName(), videoInfo.suffix());
                showMediaOperationCompleteDialog(
                    title,
                    miacode::localizedText("media_tools.video_aligned_to_track_1_2")
                        .arg(videoInfo.fileName())
                        .arg(result.offsetSeconds, 0, 'f', 3)
                        .arg(backupName),
                    videoPath);
                break;
            }
            }
        });

    releasePreviewMediaForFileOperation();
    if (!workspaceStillCurrent()) {
        cancellation->store(true, std::memory_order_relaxed);
        jobProgress->requestCancel();
    }
    const miacode::media::VideoAudioAlignmentRequest request{ffmpegPath, videoPath, trackPath};
    QObject* const callbackContext = &job.callbackContext;
    const miacode::media::VideoAudioAlignmentProgress progress =
        [this, callbackContext, sequence, jobToken, cancellation, workspaceStillCurrent](
            miacode::media::VideoAudioAlignmentStage stage, int percent) {
            QMetaObject::invokeMethod(
                callbackContext,
                [this, sequence, jobToken, cancellation, workspaceStillCurrent, stage, percent]() {
                    if (shuttingDown_ || alignmentJob_->sequence != sequence
                        || !alignmentJob_->running
                        || cancellation->load(std::memory_order_relaxed)) {
                        return;
                    }
                    miacode::JobProgressService* const progressService = session_.jobProgressService();
                    if (progressService == nullptr || !progressService->active()
                        || progressService->token() != jobToken || !workspaceStillCurrent()) {
                        cancellation->store(true, std::memory_order_relaxed);
                        return;
                    }
                    const miacode::LocalizedText label =
                        stage == miacode::media::VideoAudioAlignmentStage::Encode
                                || stage == miacode::media::VideoAudioAlignmentStage::Finalize
                            ? miacode::localizedText("media_tools.processing_pv_mp4")
                            : miacode::localizedText("media_tools.analyzing_audio_alignment");
                    if (percent < 0) {
                        progressService->reportIndeterminate(label);
                    } else {
                        progressService->report(
                            stage == miacode::media::VideoAudioAlignmentStage::Analyze
                                ? percent : qMin(percent, 99), label);
                    }
                },
                Qt::QueuedConnection);
        };
    job.watcher.setFuture(QtConcurrent::run([request, cancellation, progress]() {
        return miacode::media::runVideoAudioAlignment(request, cancellation, progress);
    }));
}

void miacode::runtime::MediaJobsHost::runCompressBackgroundVideo(
    const miacode::LocalizedText& title, const QString& videoPath, const QString& backupName)
{
    MC_OP("miacode::runtime::MediaJobsHost::runCompressBackgroundVideo");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    miacode::JobProgressService* const jobProgress = session_.jobProgressService();
    if (shuttingDown_ || requests == nullptr || jobProgress == nullptr || jobProgress->active()
        || (alignmentJob_ != nullptr && alignmentJob_->running)
        || (compressionJob_ != nullptr && compressionJob_->running)) {
        return;
    }
    const QString ffmpegPath = resolveMediaToolFfmpegExecutable();
    if (ffmpegPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Error, title,
            miacode::localizedText("media_tools.ffmpeg_was_not_found_place"));
        return;
    }

    auto& workspace = session_.applicationServices_.workspace();
    const miacode::ChartWorkspaceSnapshot snapshot = workspace.snapshot();
    const auto workspaceStillCurrent = [&workspace, snapshot]() {
        const miacode::ChartWorkspaceSnapshot current = workspace.snapshot();
        return current.revision == snapshot.revision
            && current.documentOpenGeneration == snapshot.documentOpenGeneration
            && current.filePath == snapshot.filePath;
    };
    if (compressionJob_ == nullptr) {
        compressionJob_ = std::make_unique<CompressionJob>();
    }
    CompressionJob& job = *compressionJob_;
    const quint64 sequence = ++job.sequence;
    const miacode::LocalizedText label = miacode::localizedText("media_tools.compressing_video");
    const quint64 jobToken = jobProgress->begin(title, label, /*cancellable=*/true);
    job.running = true;
    job.token = jobToken;
    job.progress = jobProgress;
    job.cancellation = std::make_shared<std::atomic_bool>(false);
    const auto cancellation = job.cancellation;
    job.workspaceConnection = QObject::connect(
        &workspace, &miacode::ChartWorkspace::changed, &job.callbackContext,
        [jobProgress, jobToken, cancellation, workspaceStillCurrent](quint64) {
            if (!workspaceStillCurrent()) {
                cancellation->store(true, std::memory_order_relaxed);
                if (jobProgress->token() == jobToken) {
                    jobProgress->requestCancel();
                }
            }
        });
    job.cancellationConnection = QObject::connect(
        jobProgress, &miacode::JobProgressService::cancellationRequested, &job.callbackContext,
        [jobToken, cancellation](quint64 token) {
            if (token == jobToken) {
                cancellation->store(true, std::memory_order_relaxed);
            }
        });
    job.ownershipConnection = QObject::connect(
        jobProgress, &miacode::JobProgressService::changed, &job.callbackContext,
        [jobProgress, jobToken, cancellation]() {
            if (!jobProgress->active() || jobProgress->token() != jobToken
                || jobProgress->cancelRequested()) {
                cancellation->store(true, std::memory_order_relaxed);
            }
        });
    job.finishedConnection = QObject::connect(
        &job.watcher, &QFutureWatcher<miacode::media::VideoCompressionResult>::finished,
        &job.callbackContext,
        [this, sequence, jobToken, title, videoPath, backupName, snapshot, workspaceStillCurrent]() {
            if (shuttingDown_ || compressionJob_->sequence != sequence) {
                return;
            }
            CompressionJob& completedJob = *compressionJob_;
            const miacode::media::VideoCompressionResult result = completedJob.watcher.result();
            completedJob.disconnectCallbacks();
            if (result.status == miacode::media::VideoCompressionStatus::Failed
                || result.status == miacode::media::VideoCompressionStatus::PreservedCompressed) {
                logFileLockDiag(QStringLiteral("video_compression_failed"), videoPath, /*force=*/true);
            }
            const bool ownsProgress = completedJob.progress != nullptr
                && completedJob.progress->active() && completedJob.progress->token() == jobToken;
            const miacode::ChartWorkspaceSnapshot current =
                session_.applicationServices_.workspace().snapshot();
            if (current.documentOpenGeneration == snapshot.documentOpenGeneration
                && current.filePath == snapshot.filePath) {
                reloadPreviewMediaAfterFileOperation(false);
            }
            if (ownsProgress && completedJob.progress->token() == jobToken) {
                if (result.status == miacode::media::VideoCompressionStatus::Compressed) {
                    completedJob.progress->report(100, miacode::localizedText("media_tools.compressing_video"));
                }
                completedJob.progress->end();
            }
            completedJob.running = false;
            if (!ownsProgress || !workspaceStillCurrent()) {
                return;
            }
            miacode::UiRequestService* const requests = session_.uiRequestService();
            if (requests == nullptr) {
                return;
            }
            switch (result.status) {
            case miacode::media::VideoCompressionStatus::Cancelled:
                requests->postNotice(
                    miacode::NoticeSeverity::Information, title,
                    miacode::localizedText("media_tools.video_compression_canceled"));
                break;
            case miacode::media::VideoCompressionStatus::Failed:
            case miacode::media::VideoCompressionStatus::PreservedCompressed:
                requests->postNotice(
                    result.status == miacode::media::VideoCompressionStatus::PreservedCompressed
                        ? miacode::NoticeSeverity::Information : miacode::NoticeSeverity::Error,
                    title, result.error);
                break;
            case miacode::media::VideoCompressionStatus::Compressed:
                showMediaOperationCompleteDialog(
                    title,
                    miacode::localizedText("media_tools.compressed_1_under_20_mib_2")
                        .arg(QFileInfo(videoPath).fileName(), backupName),
                    videoPath);
                break;
            }
        });

    jobProgress->reportIndeterminate(label);
    releasePreviewMediaForFileOperation();
    if (!workspaceStillCurrent()) {
        cancellation->store(true, std::memory_order_relaxed);
        jobProgress->requestCancel();
    }
    const miacode::media::VideoCompressionRequest request{ffmpegPath, videoPath};
    QObject* const callbackContext = &job.callbackContext;
    const miacode::media::VideoCompressionProgress progress =
        [this, callbackContext, sequence, jobToken, cancellation, workspaceStillCurrent](
            miacode::media::VideoCompressionStage, int percent) {
            QMetaObject::invokeMethod(
                callbackContext,
                [this, sequence, jobToken, cancellation, workspaceStillCurrent, percent]() {
                    if (shuttingDown_ || compressionJob_->sequence != sequence
                        || !compressionJob_->running || cancellation->load(std::memory_order_relaxed)) {
                        return;
                    }
                    miacode::JobProgressService* const progressService = session_.jobProgressService();
                    if (progressService == nullptr || !progressService->active()
                        || progressService->token() != jobToken || !workspaceStillCurrent()) {
                        cancellation->store(true, std::memory_order_relaxed);
                        return;
                    }
                    const miacode::LocalizedText label = miacode::localizedText("media_tools.compressing_video");
                    if (percent < 0) {
                        progressService->reportIndeterminate(label);
                    } else {
                        progressService->report(qMin(percent, 99), label);
                    }
                },
                Qt::QueuedConnection);
        };
    job.watcher.setFuture(QtConcurrent::run([request, cancellation, progress]() {
        return miacode::media::runVideoCompression(request, cancellation, progress);
    }));
}

void miacode::runtime::MediaJobsHost::onConvertTrackTo44100Hz()
{
    MC_OP("miacode::runtime::MediaJobsHost::onConvertTrackTo44100Hz");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    if (requests == nullptr) {
        return;
    }
    const miacode::LocalizedText title = miacode::localizedText("media_tools.sample_rate");
    const QString chartDirPath = resolveCurrentChartDirectory();
    if (chartDirPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.open_or_save_a_chart"));
        return;
    }

    const QString trackPath = QDir(chartDirPath).filePath(QStringLiteral("track.mp3"));
    if (!QFileInfo::exists(trackPath)) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, title,
            miacode::localizedText("media_tools.track_mp3_was_not_found"));
        return;
    }

    requests->requestConfirmation(
        title,
        miacode::localizedText("media_tools.convert_track_mp3_to_44100"),
        miacode::localizedText("media_tools.sample_rate"),
        [this, title, trackPath](bool accepted) {
            if (accepted) {
                runConvertTrackTo44100Hz(title, trackPath);
            }
        });
}

void miacode::runtime::MediaJobsHost::runConvertTrackTo44100Hz(
    const miacode::LocalizedText& title, const QString& trackPath)
{
    MC_OP("miacode::runtime::MediaJobsHost::runConvertTrackTo44100Hz");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    if (requests == nullptr) {
        return;
    }
    const QString ffmpegPath = resolveMediaToolFfmpegExecutable();
    if (ffmpegPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Error, title,
            miacode::localizedText("media_tools.ffmpeg_was_not_found_place"));
        return;
    }

    releasePreviewMediaForFileOperation();

    miacode::LocalizedText error;
    bool cancelled = false;
    // Qualified: Session now also has a convertTrackTo44100Hz() — the
    // MediaToolsEngine entry point — which would otherwise shadow this
    // file-local ffmpeg helper from inside the nested section class.
    if (!::convertTrackTo44100Hz(ffmpegPath, trackPath, session_.jobProgressService(), &error, &cancelled)) {
        requests->postNotice(
            cancelled ? miacode::NoticeSeverity::Information
                      : miacode::NoticeSeverity::Error,
            title,
            cancelled
                ? miacode::localizedText("media_tools.sample_rate_conversion_canceled")
                : error);
        reloadPreviewMediaAfterFileOperation(true);
        return;
    }
    reloadPreviewMediaAfterFileOperation(true);
    showMediaOperationCompleteDialog(
        title,
        miacode::localizedText("media_tools.converted_track_mp3_to_44100_2"),
        trackPath);
}

miacode::runtime::MediaJobsHost::MediaBlankPaths miacode::runtime::MediaJobsHost::resolveMediaBlankPaths(MediaBlankTarget target) const
{
    MediaBlankPaths paths;
    paths.isTrack = target == MediaBlankTarget::Track;
    paths.title = paths.isTrack
        ? miacode::localizedText("media_tools.prepend_track_silence")
        : miacode::localizedText("media_tools.prepend_pv_black_screen");
    const QString chartDirPath = resolveCurrentChartDirectory();
    if (chartDirPath.isEmpty()) {
        return paths;
    }
    paths.inputPath = paths.isTrack
        ? miacode::chart_assets::resolveTrackPathForDirectory(chartDirPath)
        : miacode::chart_assets::resolveChartVideoPath(
              session_.currentFilePath_, session_.applicationServices_.workspace().document().videoPath);
    const QFileInfo inputInfo(paths.inputPath);
    paths.inputName = inputInfo.fileName();
    paths.backupName = QStringLiteral("%1_bak.%2").arg(inputInfo.completeBaseName(), inputInfo.suffix());
    paths.backupPath = paths.inputPath.isEmpty()
        ? QString()
        : inputInfo.dir().filePath(paths.backupName);
    return paths;
}

QVariantMap miacode::runtime::MediaJobsHost::prependMediaBlankContext(MediaBlankTarget target)
{
    MC_OP("miacode::runtime::MediaJobsHost::prependMediaBlankContext");
    QVariantMap context;
    context.insert(QStringLiteral("available"), false);
    miacode::UiRequestService* const requests = session_.uiRequestService();
    if (requests == nullptr) {
        return context;
    }
    const MediaBlankPaths paths = resolveMediaBlankPaths(target);
    context.insert(QStringLiteral("title"), paths.title.text());
    context.insert(QStringLiteral("isTrack"), paths.isTrack);
    if (paths.inputPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, paths.title,
            miacode::localizedText("media_tools.open_or_save_a_chart"));
        return context;
    }
    if (!QFileInfo::exists(paths.inputPath)) {
        requests->postNotice(
            miacode::NoticeSeverity::Warning, paths.title,
            miacode::localizedText("media_tools.1_was_not_found_next")
                .arg(paths.isTrack
                         ? miacode::LocalizedText(paths.inputName)
                         : miacode::localizedText("media_tools.background_mp4_video")));
        return context;
    }

    const QVector<SimaiRawField>& extraFields = session_.applicationServices_.workspace().document().extraFields;
    const int clockCount = mediaBlankClockCountFromFields(extraFields);
    const double wholeBpm = miacode::chart_clock::wholeBpmFromFields(extraFields);
    const double chartBpm = miacode::chart_clock::firstBpmFromChart(session_.activeChartText());

    context.insert(QStringLiteral("available"), true);
    context.insert(QStringLiteral("inputName"), paths.inputName);
    context.insert(QStringLiteral("backupName"), paths.backupName);
    context.insert(QStringLiteral("hasBackup"), QFileInfo::exists(paths.backupPath));
    context.insert(QStringLiteral("beats"), clockCount > 0 ? clockCount : 4);
    context.insert(
        QStringLiteral("bpm"),
        wholeBpm > 0.0 ? wholeBpm
                       : (chartBpm > 0.0 ? chartBpm : miacode::chart_clock::kFallbackClockBpm));
    return context;
}

QVariantMap miacode::runtime::MediaJobsHost::detectMediaBlankTiming(MediaBlankTarget target)
{
    // Analysis reads the chart's own track regardless of which media the blank
    // is going in front of: the beat grid comes from the audio either way.
    Q_UNUSED(target);
    QVariantMap detected;
    const QString trackPath = miacode::chart_assets::resolveTrackPath(session_.currentFilePath_);
    const auto decoded = miacode::latency_analysis::decodeMonoTrack(trackPath);
    if (decoded.samples.isEmpty()) {
        return detected;
    }
    const auto envelope =
        miacode::latency_analysis::buildOnsetEnvelope(decoded.samples, decoded.sampleRate);
    const auto result = miacode::latency_analysis::detectBpm(envelope);
    if (!(result.bpm > 0.0)) {
        return detected;
    }
    detected.insert(QStringLiteral("bpm"), result.bpm);
    if (!result.meterId.isEmpty()) {
        detected.insert(QStringLiteral("beats"), mediaBlankBeatsFromMeterId(result.meterId));
    }
    return detected;
}

void miacode::runtime::MediaJobsHost::restoreMediaBlankBackup(MediaBlankTarget target)
{
    MC_OP("miacode::runtime::MediaJobsHost::restoreMediaBlankBackup");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    if (requests == nullptr) {
        return;
    }
    const MediaBlankPaths paths = resolveMediaBlankPaths(target);
    releasePreviewMediaForFileOperation();
    miacode::LocalizedText error;
    if (!restoreFileFromBackup(paths.backupPath, paths.inputPath, &error)) {
        requests->postNotice(miacode::NoticeSeverity::Error, paths.title, error);
    } else {
        requests->postNotice(
            miacode::NoticeSeverity::Information, paths.title,
            miacode::localizedText("media_tools.backup_restored"));
    }
    reloadPreviewMediaAfterFileOperation(paths.isTrack);
}

void miacode::runtime::MediaJobsHost::applyMediaBlank(MediaBlankTarget target, double beats, double bpm)
{
    MC_OP("miacode::runtime::MediaJobsHost::applyMediaBlank");
    if (rejectBusyJob()) return;
    miacode::UiRequestService* const requests = session_.uiRequestService();
    if (requests == nullptr || !(bpm > 0.0) || !(beats > 0.0)) {
        return;
    }
    const MediaBlankPaths paths = resolveMediaBlankPaths(target);
    const QString ffmpegPath = resolveMediaToolFfmpegExecutable();
    if (ffmpegPath.isEmpty()) {
        requests->postNotice(
            miacode::NoticeSeverity::Error, paths.title,
            miacode::localizedText("media_tools.ffmpeg_was_not_found_place"));
        return;
    }

    const double silenceSeconds = beats * 60.0 / bpm;
    releasePreviewMediaForFileOperation();

    miacode::LocalizedText error;
    bool cancelled = false;
    const bool ok = paths.isTrack
        ? prependTrackSilence(
              ffmpegPath, paths.inputPath, silenceSeconds, session_.jobProgressService(), &error,
              &cancelled)
        : prependPvBlack(
              ffmpegPath, paths.inputPath, silenceSeconds, session_.jobProgressService(), &error,
              &cancelled);
    if (!ok) {
        requests->postNotice(
            cancelled ? miacode::NoticeSeverity::Information
                      : miacode::NoticeSeverity::Error,
            paths.title,
            cancelled
                ? miacode::localizedText(paths.isTrack ? "media_tools.track_mp3_processing_canceled" : "media_tools.video_processing_canceled")
                : error);
        reloadPreviewMediaAfterFileOperation(paths.isTrack);
        return;
    }

    reloadPreviewMediaAfterFileOperation(paths.isTrack);
    showMediaOperationCompleteDialog(
        paths.title,
        miacode::localizedText("media_tools.prepended_2_s_of_3")
            .arg(paths.inputName)
            .arg(silenceSeconds, 0, 'f', 3)
            .arg(paths.isTrack ? miacode::localizedText("media_tools.silence")
                               : miacode::localizedText("media_tools.black_screen"))
            .arg(paths.backupName),
        paths.inputPath);
}
