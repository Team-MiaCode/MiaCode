#include "export/video_export/RawVideoPipeTransport.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QUuid>

#include <chrono>
#include <exception>
#include <limits>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace miacode::video_export::raw_pipe {
namespace {
constexpr qint64 kRawPipeBaselineWidth = 1920;
constexpr qint64 kRawPipeBaselineHeight = 1080;
constexpr int kRawPipeBaselineBufferedFrames = 32;
constexpr int kRawPipeMinBufferedFrames = 8;
constexpr int kRawPipeMaxBufferedFrames = 128;
constexpr int kRawPipeBufferedFramesScale = 2;
constexpr qint64 kRawPipeMinBufferBytes = 1LL * 1024LL * 1024LL;
constexpr qint64 kRawPipeRequestedBufferScale = 2;

#ifdef Q_OS_WIN
HANDLE rawVideoPipeHandle(const RawVideoPipe& pipe)
{
    return reinterpret_cast<HANDLE>(pipe.nativeHandle);
}
#else
void ignoreBrokenPipeSignalOnce()
{
    static std::once_flag once;
    std::call_once(once, []() {
        // Ensure a broken FIFO write returns EPIPE instead of terminating the worker with SIGPIPE.
        std::signal(SIGPIPE, SIG_IGN);
    });
}
#endif

void closeRawVideoPipe(RawVideoPipe* pipe, bool discardUnreadData)
{
    if (pipe == nullptr) {
        return;
    }
#ifdef Q_OS_WIN
    HANDLE handle = rawVideoPipeHandle(*pipe);
    if (handle != INVALID_HANDLE_VALUE) {
        if (discardUnreadData) {
            DisconnectNamedPipe(handle);
        }
        // This pipe instance has one client. Closing just the server handle
        // leaves buffered bytes readable by that client before it receives EOF.
        CloseHandle(handle);
        pipe->nativeHandle = -1;
    }
#else
    Q_UNUSED(discardUnreadData);
    if (pipe->fd >= 0) {
        ::close(pipe->fd);
        pipe->fd = -1;
    }
    if (!pipe->fifoPath.isEmpty()) {
        QFile::remove(pipe->fifoPath);
        pipe->fifoPath.clear();
    }
#endif
}

bool connectRawVideoPipe(
    RawVideoPipe* pipe,
    const RawVideoPipePlan& plan,
    std::atomic<bool>* abortRequested,
    QString* failureDetail
)
{
    if (pipe == nullptr) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("invalid raw video pipe connection");
        }
        return false;
    }

    QElapsedTimer timer;
    timer.start();

#ifdef Q_OS_WIN
    DWORD connectMode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    HANDLE handle = rawVideoPipeHandle(*pipe);
    if (handle == INVALID_HANDLE_VALUE
        || !SetNamedPipeHandleState(handle, &connectMode, nullptr, nullptr)) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("SetNamedPipeHandleState(connect) failed error=%1")
                                 .arg(GetLastError());
        }
        return false;
    }

    while (true) {
        if (abortRequested != nullptr && abortRequested->load()) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("raw pipe connection aborted");
            }
            return false;
        }
        if (ConnectNamedPipe(handle, nullptr) != 0) {
            break;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            break;
        }
        if (error != ERROR_PIPE_LISTENING && error != ERROR_NO_DATA) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("ConnectNamedPipe failed error=%1").arg(error);
            }
            return false;
        }
        if (timer.elapsed() >= plan.connectTimeoutMs) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("ConnectNamedPipe timeout after %1ms")
                                     .arg(plan.connectTimeoutMs);
            }
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(plan.connectPollMs));
    }

    DWORD writeMode = PIPE_READMODE_BYTE | PIPE_WAIT;
    SetNamedPipeHandleState(handle, &writeMode, nullptr, nullptr);
    return true;
#else
    ignoreBrokenPipeSignalOnce();
    const QByteArray fifoPathBytes = QFile::encodeName(pipe->inputPath);
    while (true) {
        if (abortRequested != nullptr && abortRequested->load()) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("raw pipe connection aborted");
            }
            return false;
        }
        const int fd = ::open(fifoPathBytes.constData(), O_WRONLY | O_NONBLOCK);
        if (fd >= 0) {
#ifdef F_SETPIPE_SZ
            const int requestedSize = static_cast<int>(qBound<qint64>(
                64LL * 1024LL,
                plan.requestedBufferBytes,
                static_cast<qint64>(std::numeric_limits<int>::max())));
            const int configuredSize = ::fcntl(fd, F_SETPIPE_SZ, requestedSize);
            if (configuredSize > 0) {
                pipe->configuredBufferBytes = configuredSize;
            }
#endif
            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
            }
            pipe->fd = fd;
            if (pipe->configuredBufferBytes <= 0) {
                pipe->configuredBufferBytes = plan.requestedBufferBytes;
            }
            return true;
        }
        if (errno != ENXIO && errno != ENOENT) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("open fifo failed path=%1 errno=%2")
                                     .arg(pipe->inputPath)
                                     .arg(errno);
            }
            return false;
        }
        if (timer.elapsed() >= plan.connectTimeoutMs) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("fifo connect timeout after %1ms path=%2")
                                     .arg(plan.connectTimeoutMs)
                                     .arg(pipe->inputPath);
            }
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(plan.connectPollMs));
    }
#endif
}

bool writeAllToRawVideoPipe(
    RawVideoPipe* pipe,
    const char* data,
    qint64 size,
    const RawVideoPipePlan& plan,
    qint64* elapsedNs,
    QString* failureDetail
)
{
    if (elapsedNs != nullptr) {
        *elapsedNs = 0;
    }
    if (pipe == nullptr || data == nullptr || size < 0) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("invalid raw pipe write input");
        }
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    qint64 writtenTotal = 0;
    while (writtenTotal < size) {
        const qint64 chunkBytes = qMin(plan.writeChunkBytes, size - writtenTotal);
#ifdef Q_OS_WIN
        DWORD written = 0;
        if (!WriteFile(
                rawVideoPipeHandle(*pipe),
                data + writtenTotal,
                static_cast<DWORD>(chunkBytes),
                &written,
                nullptr)) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("WriteFile failed after %1/%2 bytes error=%3")
                                     .arg(writtenTotal)
                                     .arg(size)
                                     .arg(GetLastError());
            }
            return false;
        }
        if (written == 0) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("WriteFile wrote zero bytes after %1/%2 bytes")
                                     .arg(writtenTotal)
                                     .arg(size);
            }
            return false;
        }
        writtenTotal += written;
#else
        const ssize_t written = ::write(pipe->fd, data + writtenTotal, static_cast<size_t>(chunkBytes));
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("write failed after %1/%2 bytes errno=%3")
                                     .arg(writtenTotal)
                                     .arg(size)
                                     .arg(errno);
            }
            return false;
        }
        if (written == 0) {
            if (failureDetail != nullptr) {
                *failureDetail = QStringLiteral("write wrote zero bytes after %1/%2 bytes")
                                     .arg(writtenTotal)
                                     .arg(size);
            }
            return false;
        }
        writtenTotal += written;
#endif
    }

    if (elapsedNs != nullptr) {
        *elapsedNs = timer.nsecsElapsed();
    }
    return true;
}

void rawVideoPipeWriterMain(RawVideoPipePump* pump)
{
    if (pump == nullptr) {
        return;
    }

    QString failureDetail;
    QElapsedTimer connectTimer;
    connectTimer.start();
    if (!connectRawVideoPipe(&pump->pipe, pump->plan, &pump->abortRequested, &failureDetail)) {
        std::lock_guard<std::mutex> lock(pump->mutex);
        if (!pump->abortRequested.load()) {
            pump->failureDetail = failureDetail;
        }
        pump->writerFinished = true;
        pump->stats.connectElapsedMs = connectTimer.elapsed();
        pump->notFull.notify_all();
        pump->notEmpty.notify_all();
        shutdownRawVideoPipe(&pump->pipe);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(pump->mutex);
        pump->stats.connectElapsedMs = connectTimer.elapsed();
    }

    while (true) {
        RawVideoPipePacket packet;
        {
            std::unique_lock<std::mutex> lock(pump->mutex);
            while (pump->queue.empty() && !pump->enqueueClosed && !pump->abortRequested.load()) {
                pump->notEmpty.wait(lock);
            }
            if (pump->abortRequested.load()) {
                break;
            }
            if (pump->queue.empty()) {
                break;
            }
            packet = std::move(pump->queue.front());
            pump->queue.pop_front();
            pump->notFull.notify_all();
        }

        qint64 writeNs = 0;
        if (!writeAllToRawVideoPipe(
                &pump->pipe,
                packet.bytes.constData(),
                packet.bytes.size(),
                pump->plan,
                &writeNs,
                &failureDetail)) {
            std::lock_guard<std::mutex> lock(pump->mutex);
            if (!pump->abortRequested.load()) {
                pump->failureDetail = failureDetail;
            }
            break;
        }

        std::lock_guard<std::mutex> lock(pump->mutex);
        ++pump->writtenFrameCount;
        pump->stats.totalPipeWriteNs += writeNs;
        if (writeNs > pump->stats.maxPipeWriteNs) {
            pump->stats.maxPipeWriteNs = writeNs;
            pump->stats.maxPipeWriteFrame = packet.frameIndex;
        }
    }

    const bool discardUnreadData = pump->abortRequested.load() || !failureDetail.isEmpty();
    closeRawVideoPipe(&pump->pipe, discardUnreadData);
    {
        std::lock_guard<std::mutex> lock(pump->mutex);
        pump->writerFinished = true;
    }
    pump->notFull.notify_all();
    pump->notEmpty.notify_all();
}

}  // namespace

RawVideoPipePlan chooseRawVideoPipePlan(const QSize& frameSize)
{
    RawVideoPipePlan plan;
    const qint64 width = qMax(1, frameSize.width());
    const qint64 height = qMax(1, frameSize.height());
    const qint64 pixelCount = width * height;
    const qint64 baselinePixelCount = kRawPipeBaselineWidth * kRawPipeBaselineHeight;
    plan.frameBytes = width * height * 4LL;
    plan.requestedBufferBytes =
        qMax(plan.frameBytes, kRawPipeMinBufferBytes) * kRawPipeRequestedBufferScale;
    const double scaledBufferedFrames =
        static_cast<double>(kRawPipeBaselineBufferedFrames) * static_cast<double>(baselinePixelCount)
        / static_cast<double>(qMax<qint64>(1, pixelCount));
    const int bufferedFrames = qBound(
        kRawPipeMinBufferedFrames,
        qRound(scaledBufferedFrames),
        kRawPipeMaxBufferedFrames);
    plan.maxBufferedFrames = bufferedFrames * kRawPipeBufferedFramesScale;
    return plan;
}

QString rawVideoPipeTransportName(RawVideoPipeTransport transport)
{
    switch (transport) {
    case RawVideoPipeTransport::NamedPipe:
        return QStringLiteral("named_pipe");
    case RawVideoPipeTransport::Fifo:
        return QStringLiteral("fifo");
    }
    return QStringLiteral("unknown");
}

bool startRawVideoPipe(
    RawVideoPipe* pipe,
    const QString& tempDirPath,
    const RawVideoPipePlan& plan,
    QString* failureDetail)
{
    if (pipe == nullptr) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("invalid raw video pipe");
        }
        return false;
    }

    pipe->requestedBufferBytes = plan.requestedBufferBytes;
    pipe->configuredBufferBytes = 0;

#ifdef Q_OS_WIN
    const QString pipePath = QStringLiteral("\\\\.\\pipe\\miacode-export-%1")
                                 .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const DWORD bufferBytes = static_cast<DWORD>(qBound<qint64>(
        64LL * 1024LL,
        plan.requestedBufferBytes,
        static_cast<qint64>(MAXDWORD)));
    HANDLE handle = CreateNamedPipeW(
        reinterpret_cast<LPCWSTR>(pipePath.utf16()),
        PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1,
        bufferBytes,
        bufferBytes,
        0,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("CreateNamedPipe failed error=%1").arg(GetLastError());
        }
        return false;
    }
    pipe->inputPath = pipePath;
    pipe->configuredBufferBytes = bufferBytes;
    pipe->nativeHandle = reinterpret_cast<qintptr>(handle);
#else
    const QString fifoPath = QDir(tempDirPath).filePath(QStringLiteral("ffmpeg_rawvideo_fifo"));
    QFile::remove(fifoPath);
    const QByteArray fifoPathBytes = QFile::encodeName(fifoPath);
    if (::mkfifo(fifoPathBytes.constData(), 0600) != 0) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("mkfifo failed path=%1 errno=%2").arg(fifoPath).arg(errno);
        }
        return false;
    }
    pipe->inputPath = fifoPath;
    pipe->fifoPath = fifoPath;
#endif
    return true;
}

bool startRawVideoPipePumpThread(RawVideoPipePump* pump, QString* failureDetail)
{
    if (pump == nullptr) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("invalid raw pipe pump");
        }
        return false;
    }
    try {
        pump->writerThread = std::thread([pump]() { rawVideoPipeWriterMain(pump); });
        pump->writerThreadStarted = true;
    } catch (const std::exception& ex) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("failed to start raw pipe writer thread: %1")
                                 .arg(QString::fromUtf8(ex.what()));
        }
        return false;
    } catch (...) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("failed to start raw pipe writer thread");
        }
        return false;
    }
    return true;
}

namespace {

bool enqueuePreparedPacket(
    RawVideoPipePump* pump,
    RawVideoPipePacket&& packet,
    qint64* producerWaitNs,
    int* queuedFramesAfterEnqueue,
    QString* failureDetail)
{
    if (producerWaitNs != nullptr) {
        *producerWaitNs = 0;
    }
    if (queuedFramesAfterEnqueue != nullptr) {
        *queuedFramesAfterEnqueue = 0;
    }
    if (pump == nullptr) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("invalid raw pipe pump enqueue");
        }
        return false;
    }

    const int frameIndex = packet.frameIndex;
    QElapsedTimer waitTimer;
    bool waited = false;
    int queuedFrames = 0;
    {
        std::unique_lock<std::mutex> lock(pump->mutex);
        if (pump->failureDetail.isEmpty() && frameIndex != pump->expectedFrameIndex) {
            // Refuse rather than write: a gap or a repeat here is a producer
            // bug (a dropped in-flight readback, a double delivery), and the
            // resulting stream would look complete while being out of sync
            // from this frame onwards.
            pump->failureDetail =
                QStringLiteral("raw pipe frame sequence violation: expected=%1 frame=%2")
                    .arg(pump->expectedFrameIndex)
                    .arg(frameIndex);
        }
        while (true) {
            if (!pump->failureDetail.isEmpty()) {
                if (failureDetail != nullptr) {
                    *failureDetail = pump->failureDetail;
                }
                return false;
            }
            if (pump->writerFinished && pump->queue.empty()) {
                if (failureDetail != nullptr) {
                    *failureDetail = QStringLiteral("raw pipe writer finished before enqueue");
                }
                return false;
            }
            if (pump->queue.size() < static_cast<size_t>(pump->plan.maxBufferedFrames)) {
                break;
            }
            if (!waited) {
                waitTimer.start();
                waited = true;
            }
            pump->notFull.wait_for(lock, std::chrono::milliseconds(20));
        }

        pump->queue.emplace_back(std::move(packet));
        pump->expectedFrameIndex = frameIndex + 1;
        ++pump->enqueuedFrameCount;
        queuedFrames = static_cast<int>(pump->queue.size());
        pump->stats.maxQueuedFrames = qMax(pump->stats.maxQueuedFrames, queuedFrames);
        if (waited) {
            const qint64 waitedNs = waitTimer.nsecsElapsed();
            pump->stats.totalProducerWaitNs += waitedNs;
            if (waitedNs > pump->stats.maxProducerWaitNs) {
                pump->stats.maxProducerWaitNs = waitedNs;
                pump->stats.maxProducerWaitFrame = frameIndex;
            }
            if (producerWaitNs != nullptr) {
                *producerWaitNs = waitedNs;
            }
        }
    }

    if (queuedFramesAfterEnqueue != nullptr) {
        *queuedFramesAfterEnqueue = queuedFrames;
    }
    pump->notEmpty.notify_one();
    return true;
}

}  // namespace

bool enqueueRawVideoFrame(
    RawVideoPipePump* pump,
    QByteArray frameBytes,
    int frameIndex,
    qint64* producerWaitNs,
    int* queuedFramesAfterEnqueue,
    QString* failureDetail)
{
    RawVideoPipePacket packet;
    packet.bytes = std::move(frameBytes);
    packet.frameIndex = frameIndex;
    return enqueuePreparedPacket(
        pump, std::move(packet), producerWaitNs, queuedFramesAfterEnqueue, failureDetail);
}

bool enqueueRawVideoFrame(
    RawVideoPipePump* pump,
    QImage frame,
    int frameIndex,
    qint64* producerWaitNs,
    int* queuedFramesAfterEnqueue,
    QString* failureDetail)
{
    if (frame.isNull()) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("zero-copy enqueue received a null frame");
        }
        return false;
    }
    const qsizetype expectedRowBytes = static_cast<qsizetype>(frame.width()) * 4;
    if (frame.bytesPerLine() != expectedRowBytes) {
        // The caller is responsible for verifying packed-stride before invoking
        // this overload — fail loud rather than silently fall back to a copy.
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral(
                "zero-copy enqueue received non-packed stride (bytesPerLine=%1 expected=%2)")
                .arg(frame.bytesPerLine())
                .arg(expectedRowBytes);
        }
        return false;
    }

    const qsizetype frameByteCount = expectedRowBytes * static_cast<qsizetype>(frame.height());
    RawVideoPipePacket packet;
    // QImage's constBits() points at scanline 0; with packed stride the full
    // frame is `expectedRowBytes * height` contiguous bytes starting there.
    // fromRawData wraps the pointer without copying; the QImage in `frameOwner`
    // keeps the data alive for the writer thread.
    packet.bytes = QByteArray::fromRawData(
        reinterpret_cast<const char*>(frame.constBits()),
        frameByteCount);
    packet.frameOwner = std::move(frame);
    packet.frameIndex = frameIndex;
    return enqueuePreparedPacket(
        pump, std::move(packet), producerWaitNs, queuedFramesAfterEnqueue, failureDetail);
}

void shutdownRawVideoPipe(RawVideoPipe* pipe)
{
    closeRawVideoPipe(pipe, true);
}

void shutdownRawVideoPipePump(RawVideoPipePump* pump)
{
    if (pump == nullptr) {
        return;
    }
    pump->abortRequested.store(true);
    {
        std::lock_guard<std::mutex> lock(pump->mutex);
        pump->enqueueClosed = true;
    }
    pump->notEmpty.notify_all();
    pump->notFull.notify_all();
    if (pump->writerThreadStarted && pump->writerThread.joinable()) {
        pump->writerThread.join();
        pump->writerThreadStarted = false;
    }
    shutdownRawVideoPipe(&pump->pipe);
}

bool finishRawVideoPipePump(RawVideoPipePump* pump, int plannedFrameCount, QString* failureDetail)
{
    if (pump == nullptr) {
        if (failureDetail != nullptr) {
            *failureDetail = QStringLiteral("invalid raw pipe pump finalize");
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(pump->mutex);
        pump->enqueueClosed = true;
    }
    pump->notEmpty.notify_all();
    pump->notFull.notify_all();
    if (pump->writerThreadStarted && pump->writerThread.joinable()) {
        pump->writerThread.join();
        pump->writerThreadStarted = false;
    }
    shutdownRawVideoPipe(&pump->pipe);

    std::lock_guard<std::mutex> lock(pump->mutex);
    if (!pump->failureDetail.isEmpty()) {
        if (failureDetail != nullptr) {
            *failureDetail = pump->failureDetail;
        }
        return false;
    }
    if (pump->enqueuedFrameCount != plannedFrameCount
        || pump->writtenFrameCount != plannedFrameCount) {
        if (failureDetail != nullptr) {
            *failureDetail =
                QStringLiteral("raw pipe frame conservation failed: planned=%1 enqueued=%2 written=%3")
                    .arg(plannedFrameCount)
                    .arg(pump->enqueuedFrameCount)
                    .arg(pump->writtenFrameCount);
        }
        return false;
    }
    return true;
}

}  // namespace miacode::video_export::raw_pipe
