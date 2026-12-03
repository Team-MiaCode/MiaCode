#include "audio/waveform/WaveformCache.h"

#include "audio/decode/AudioFileDecoder.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QSaveFile>
#include <QThreadPool>

#include <cmath>

namespace miacode::waveform {
namespace {

constexpr quint32 kWaveformCacheMagic = 0x4D435746; // "MCWF"
constexpr quint32 kMaximumWaveformCacheLevelCount = 64;
constexpr double kDiagThresholdLow = 0.02;
constexpr double kDiagThresholdMid = 0.05;
constexpr double kDiagThresholdHigh = 0.10;
constexpr double kNsPerMs = 1'000'000.0;

void appendWaveformDebugLog(const QString& payload) {
    if (!debug_options::audioDebugOutputEnabled()) {
        return;
    }
    debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("preview/waveform"), payload);
}

void appendWaveformAlignmentDebugLog(const QString& payload) {
    if (!debug_options::previewWaveformAlignmentDiagnosticsEnabled()) {
        return;
    }
    debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("preview/waveform_align"), payload);
}

QString trackHashHex(const QString& normalizedTrackPath) {
    const QByteArray hash =
        QCryptographicHash::hash(normalizedTrackPath.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QString::fromLatin1(hash);
}

QString waveformDebugIdFromNormalizedPath(const QString& normalizedTrackPath) {
    if (normalizedTrackPath.isEmpty()) {
        return QStringLiteral("none");
    }
    return trackHashHex(normalizedTrackPath).left(12);
}

double columnEnergy(const WaveformColumn& column) {
    return qMax(qAbs(static_cast<double>(column.min)), qAbs(static_cast<double>(column.max)));
}

double firstColumnSecondAtThreshold(const WaveformLevel& level, double threshold) {
    if (level.secondsPerColumn <= 0.0) {
        return -1.0;
    }
    for (int index = 0; index < level.columns.size(); ++index) {
        if (columnEnergy(level.columns.at(index)) >= threshold) {
            return static_cast<double>(index) * level.secondsPerColumn;
        }
    }
    return -1.0;
}

double peakColumnSecond(const WaveformLevel& level, double* outPeakEnergy) {
    if (outPeakEnergy != nullptr) {
        *outPeakEnergy = 0.0;
    }
    if (level.columns.isEmpty() || level.secondsPerColumn <= 0.0) {
        return -1.0;
    }

    int peakIndex = -1;
    double bestEnergy = 0.0;
    for (int index = 0; index < level.columns.size(); ++index) {
        const double energy = columnEnergy(level.columns.at(index));
        if (peakIndex < 0 || energy > bestEnergy) {
            peakIndex = index;
            bestEnergy = energy;
        }
    }

    if (outPeakEnergy != nullptr) {
        *outPeakEnergy = bestEnergy;
    }
    return peakIndex >= 0 ? static_cast<double>(peakIndex) * level.secondsPerColumn : -1.0;
}

int nextPowerOfTwoAtLeast(int value) {
    constexpr int kMaxPowerOfTwo = 1 << 30;
    if (value > kMaxPowerOfTwo) {
        return 0;
    }
    int result = 1;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

WaveformLevel buildTopLevel(const QVector<float>& samples, double durationSeconds, int columnCount) {
    WaveformLevel topLevel;
    topLevel.secondsPerColumn = durationSeconds / static_cast<double>(columnCount);
    topLevel.columns.fill(WaveformColumn{1.0f, -1.0f}, columnCount);
    QVector<bool> touched(columnCount, false);

    const int sampleCount = samples.size();
    for (int sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex) {
        const float sample = qBound(-1.0f, samples.at(sampleIndex), 1.0f);
        const qint64 scaledIndex = (static_cast<qint64>(sampleIndex) * columnCount) / qMax(1, sampleCount);
        const int columnIndex = qBound(0, static_cast<int>(scaledIndex), columnCount - 1);

        WaveformColumn& column = topLevel.columns[columnIndex];
        column.min = qMin(column.min, sample);
        column.max = qMax(column.max, sample);
        touched[columnIndex] = true;
    }

    for (int index = 0; index < topLevel.columns.size(); ++index) {
        if (!touched.at(index)) {
            topLevel.columns[index] = WaveformColumn{};
        }
    }
    return topLevel;
}

WaveformLevel downsampleLevel(const WaveformLevel& sourceLevel) {
    WaveformLevel nextLevel;
    nextLevel.secondsPerColumn = sourceLevel.secondsPerColumn * 2.0;
    nextLevel.columns.reserve((sourceLevel.columns.size() + 1) / 2);

    const int lastIndex = sourceLevel.columns.size() - 1;
    for (int index = 0; index < sourceLevel.columns.size(); index += 2) {
        const WaveformColumn& first = sourceLevel.columns.at(index);
        const WaveformColumn& second = sourceLevel.columns.at(qMin(index + 1, lastIndex));
        nextLevel.columns.append(WaveformColumn{
            qMin(first.min, second.min),
            qMax(first.max, second.max),
        });
    }
    return nextLevel;
}

WaveformDataPtr buildWaveformData(const QString& normalizedTrackPath, qint64 fileSize, qint64 lastModifiedMs,
                                  const QVector<float>& samples, double durationSeconds) {
    auto data = std::make_shared<WaveformData>();
    data->normalizedTrackPath = normalizedTrackPath;
    data->fileSize = fileSize;
    data->lastModifiedMs = lastModifiedMs;
    data->durationSeconds = qMax(0.0, durationSeconds);

    if (samples.isEmpty() || data->durationSeconds <= 0.0) {
        return data;
    }

    const int topLevelColumnCount = recommendedTopLevelColumnCount(data->durationSeconds);
    if (topLevelColumnCount <= 0) {
        return data;
    }

    data->levels.append(buildTopLevel(samples, data->durationSeconds, topLevelColumnCount));
    while (data->levels.constLast().columns.size() > 1) {
        data->levels.append(downsampleLevel(data->levels.constLast()));
    }
    return data;
}

bool readCacheLevel(QDataStream& stream, const QFile& file, WaveformLevel& outLevel) {
    qint32 columnCount = 0;
    double secondsPerColumn = 0.0;
    stream >> columnCount >> secondsPerColumn;

    const qint64 maxColumnsRemaining = file.bytesAvailable() / static_cast<qint64>(sizeof(float) * 2);
    if (stream.status() != QDataStream::Ok || columnCount <= 0
        || static_cast<qint64>(columnCount) > maxColumnsRemaining || !std::isfinite(secondsPerColumn)
        || secondsPerColumn <= 0.0) {
        return false;
    }

    outLevel.secondsPerColumn = secondsPerColumn;
    outLevel.columns.clear();
    outLevel.columns.reserve(columnCount);

    for (int columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
        float minValue = 0.0f;
        float maxValue = 0.0f;
        stream >> minValue >> maxValue;
        if (stream.status() != QDataStream::Ok) {
            return false;
        }
        outLevel.columns.append(WaveformColumn{
            qBound(-1.0f, minValue, 1.0f),
            qBound(-1.0f, maxValue, 1.0f),
        });
    }
    return true;
}

} // namespace

// --- WaveformLevel & WaveformData ---

double WaveformLevel::columnsPerSecond() const {
    return secondsPerColumn > 0.0 ? (1.0 / secondsPerColumn) : 0.0;
}

bool WaveformData::isEmpty() const {
    return levels.isEmpty() || levels.constFirst().columns.isEmpty();
}

// --- Path & diagnostic helpers ---

QString normalizeTrackPath(const QString& trackPath) {
    if (trackPath.isEmpty()) {
        return {};
    }

    const QFileInfo fileInfo(trackPath);
    const QString resolvedPath =
        fileInfo.exists() ? fileInfo.canonicalFilePath() : fileInfo.absoluteFilePath();
    return QDir::cleanPath(resolvedPath.isEmpty() ? trackPath : resolvedPath);
}

QString projectDataDirectoryPathForFile(const QString& filePath) {
    if (filePath.isEmpty()) {
        return {};
    }

    const QString projectDirectoryPath = QFileInfo(QDir::cleanPath(filePath)).absolutePath();
    if (projectDirectoryPath.isEmpty()) {
        return {};
    }
    return QDir(projectDirectoryPath).filePath(QStringLiteral(".miacode"));
}

QString waveformCacheDirectoryPath(const QString& projectDataDirectoryPath) {
    if (projectDataDirectoryPath.isEmpty()) {
        return {};
    }
    return QDir(projectDataDirectoryPath).filePath(QStringLiteral("waveform"));
}

QString waveformCacheFilePath(const QString& normalizedTrackPath, const QString& cacheDirectoryPath) {
    if (normalizedTrackPath.isEmpty() || cacheDirectoryPath.isEmpty()) {
        return {};
    }
    return QDir(cacheDirectoryPath)
        .filePath(QStringLiteral("%1.wvfm").arg(trackHashHex(normalizedTrackPath)));
}

QString waveformTrackDebugId(const QString& normalizedTrackPath) {
    return waveformDebugIdFromNormalizedPath(normalizedTrackPath);
}

QString waveformDataDebugSummary(const WaveformData& data) {
    const WaveformLevel* topLevel = data.levels.isEmpty() ? nullptr : &data.levels.constFirst();
    const int topColumns = topLevel != nullptr ? topLevel->columns.size() : 0;
    const double topSecondsPerColumn = topLevel != nullptr ? topLevel->secondsPerColumn : 0.0;

    double peakEnergy = 0.0;
    const double peakSecond = topLevel != nullptr ? peakColumnSecond(*topLevel, &peakEnergy) : -1.0;
    const double onsetLow =
        topLevel != nullptr ? firstColumnSecondAtThreshold(*topLevel, kDiagThresholdLow) : -1.0;
    const double onsetMid =
        topLevel != nullptr ? firstColumnSecondAtThreshold(*topLevel, kDiagThresholdMid) : -1.0;
    const double onsetHigh =
        topLevel != nullptr ? firstColumnSecondAtThreshold(*topLevel, kDiagThresholdHigh) : -1.0;

    return QStringLiteral(
               "track_id=%1 duration=%2 file_size=%3 mtime_ms=%4 levels=%5 top_cols=%6 top_spc_ms=%7 "
               "onset02=%8 onset05=%9 onset10=%10 peak_sec=%11 peak_amp=%12 empty=%13")
        .arg(waveformDebugIdFromNormalizedPath(data.normalizedTrackPath))
        .arg(data.durationSeconds, 0, 'f', 6)
        .arg(data.fileSize)
        .arg(data.lastModifiedMs)
        .arg(data.levels.size())
        .arg(topColumns)
        .arg(topSecondsPerColumn * 1000.0, 0, 'f', 3)
        .arg(onsetLow, 0, 'f', 6)
        .arg(onsetMid, 0, 'f', 6)
        .arg(onsetHigh, 0, 'f', 6)
        .arg(peakSecond, 0, 'f', 6)
        .arg(peakEnergy, 0, 'f', 6)
        .arg(data.isEmpty() ? 1 : 0);
}

// --- Pyramid construction & persistence ---

int recommendedTopLevelColumnCount(double durationSeconds) {
    constexpr double kMaxPowerOfTwo = static_cast<double>(1 << 30);
    const int minimumTarget = qMax(1, kWaveformMinTopLevelColumns);
    const double scaledTargetExact = std::ceil(qMax(0.0, durationSeconds) * kWaveformTopLevelColumnsPerSecond);
    if (!std::isfinite(scaledTargetExact) || scaledTargetExact > kMaxPowerOfTwo) {
        return 0;
    }

    const int scaledTarget = qMax(minimumTarget, static_cast<int>(scaledTargetExact));
    return nextPowerOfTwoAtLeast(scaledTarget);
}

WaveformDataPtr makeWaveformPlaceholder(double durationSeconds) {
    auto data = std::make_shared<WaveformData>();
    data->durationSeconds = qMax(0.0, durationSeconds);
    appendWaveformAlignmentDebugLog(QStringLiteral("event=placeholder %1").arg(waveformDataDebugSummary(*data)));
    return data;
}

WaveformDataPtr buildWaveformDataFromSamples(const QString& trackPath, qint64 fileSize, qint64 lastModifiedMs,
                                             const QVector<float>& samples, double durationSeconds) {
    return buildWaveformData(normalizeTrackPath(trackPath), fileSize, lastModifiedMs, samples, durationSeconds);
}

WaveformDataPtr buildWaveformDataFromFile(const QString& trackPath, qint64 fileSize, qint64 lastModifiedMs,
                                          const audio_decode::AudioFileDecoder* decoder) {
    QElapsedTimer timer;
    timer.start();

    const audio_decode::DecodedMonoAudio decoded =
        decoder != nullptr ? decoder->decodeFileToMono(trackPath, kWaveformDecodeSampleRate)
                           : audio_decode::DecodedMonoAudio{};
    WaveformDataPtr data = buildWaveformData(
        normalizeTrackPath(trackPath), fileSize, lastModifiedMs, decoded.samples, decoded.durationSeconds);

    appendWaveformDebugLog(QStringLiteral("event=build decoder=%1 samples=%2 elapsed_ms=%3 %4")
                               .arg(decoder != nullptr ? decoder->decoderName() : QStringLiteral("none"))
                               .arg(decoded.samples.size())
                               .arg(timer.nsecsElapsed() / kNsPerMs, 0, 'f', 3)
                               .arg(data ? waveformDataDebugSummary(*data) : QStringLiteral("data=0")));
    return data;
}

WaveformDataPtr readWaveformDataCache(const QString& cacheFilePath, const QString& normalizedTrackPath,
                                      qint64 expectedFileSize, qint64 expectedLastModifiedMs) {
    QFile file(cacheFilePath);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        return {};
    }

    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.setByteOrder(QDataStream::LittleEndian);

    quint32 magic = 0;
    quint32 version = 0;
    qint64 storedFileSize = -1;
    qint64 storedLastModifiedMs = -1;
    double durationSeconds = 0.0;
    quint32 levelCount = 0;
    stream >> magic >> version >> storedFileSize >> storedLastModifiedMs >> durationSeconds >> levelCount;

    const bool headerValid = stream.status() == QDataStream::Ok && magic == kWaveformCacheMagic
        && version == kWaveformCacheSchemaVersion && storedFileSize == expectedFileSize
        && storedLastModifiedMs == expectedLastModifiedMs && std::isfinite(durationSeconds) && levelCount > 0
        && levelCount <= kMaximumWaveformCacheLevelCount;
    if (!headerValid) {
        return {};
    }

    auto data = std::make_shared<WaveformData>();
    data->normalizedTrackPath = normalizedTrackPath;
    data->fileSize = storedFileSize;
    data->lastModifiedMs = storedLastModifiedMs;
    data->durationSeconds = qMax(0.0, durationSeconds);
    data->levels.reserve(static_cast<int>(levelCount));

    for (quint32 levelIndex = 0; levelIndex < levelCount; ++levelIndex) {
        WaveformLevel level;
        if (!readCacheLevel(stream, file, level)) {
            return {};
        }
        data->levels.append(std::move(level));
    }

    if (data->levels.isEmpty()) {
        return {};
    }

    const int recommendedColumns = recommendedTopLevelColumnCount(data->durationSeconds);
    if (recommendedColumns <= 0 || data->levels.constFirst().columns.size() < recommendedColumns) {
        return {};
    }
    return data;
}

bool writeWaveformDataCache(const QString& cacheFilePath, const WaveformData& data) {
    if (cacheFilePath.isEmpty() || data.levels.isEmpty()) {
        return false;
    }

    if (!QDir().mkpath(QFileInfo(cacheFilePath).absolutePath())) {
        return false;
    }

    QSaveFile file(cacheFilePath);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << kWaveformCacheMagic << kWaveformCacheSchemaVersion << data.fileSize << data.lastModifiedMs
           << data.durationSeconds << static_cast<quint32>(data.levels.size());

    for (const WaveformLevel& level : data.levels) {
        stream << static_cast<qint32>(level.columns.size()) << level.secondsPerColumn;
        for (const WaveformColumn& column : level.columns) {
            stream << column.min << column.max;
        }
    }

    return stream.status() == QDataStream::Ok && file.commit();
}

// --- Level & visible range queries ---

const WaveformLevel* selectWaveformLevelForVisibleRange(const WaveformData& data,
                                                        double visibleDurationSeconds, int targetPixelWidth) {
    if (data.levels.isEmpty() || visibleDurationSeconds <= 0.0 || targetPixelWidth <= 0) {
        return nullptr;
    }

    const double targetColumnsPerSecond = static_cast<double>(targetPixelWidth) / visibleDurationSeconds;
    const WaveformLevel* selectedLevel = &data.levels.constFirst();

    for (const WaveformLevel& level : data.levels) {
        if (level.columnsPerSecond() + 1.0e-6 >= targetColumnsPerSecond) {
            selectedLevel = &level;
            continue;
        }
        break;
    }
    return selectedLevel;
}

QPair<int, int> visibleWaveformColumnRange(const WaveformLevel& level, double visibleStartSecond,
                                           double visibleEndSecond) {
    if (level.columns.isEmpty() || level.secondsPerColumn <= 0.0) {
        return {0, 0};
    }

    const double boundedStart = qMax(0.0, qMin(visibleStartSecond, visibleEndSecond));
    const double boundedEnd = qMax(0.0, qMax(visibleStartSecond, visibleEndSecond));

    const int begin = qBound(0, static_cast<int>(std::floor(boundedStart / level.secondsPerColumn)),
                             level.columns.size());
    const int end = qBound(begin, static_cast<int>(std::ceil(boundedEnd / level.secondsPerColumn)) + 1,
                           level.columns.size());
    return {begin, end};
}

// --- WaveformCacheService ---

WaveformCacheService::WaveformCacheService(QObject* parent) : QObject(parent) {}

void WaveformCacheService::setThreadPool(QThreadPool* threadPool) {
    threadPool_ = threadPool;
}

void WaveformCacheService::setDecoder(std::shared_ptr<const audio_decode::AudioFileDecoder> decoder) {
    decoder_ = std::move(decoder);
}

void WaveformCacheService::requestWaveform(const QString& trackPath, const QString& cacheDirectoryPath,
                                           RequestCallback callback) {
    const QString normalizedTrackPath = normalizeTrackPath(trackPath);
    const QFileInfo trackInfo(trackPath);

    if (normalizedTrackPath.isEmpty() || !trackInfo.exists() || !trackInfo.isFile()) {
        appendWaveformDebugLog(
            QStringLiteral("event=request source=placeholder reason=missing_or_invalid track_id=%1 "
                           "path_empty=%2")
                .arg(waveformDebugIdFromNormalizedPath(normalizedTrackPath))
                .arg(trackPath.isEmpty() ? 1 : 0));
        if (callback) {
            callback(makeWaveformPlaceholder(0.0));
        }
        return;
    }

    const qint64 fileSize = trackInfo.size();
    const qint64 lastModifiedMs = trackInfo.lastModified().toMSecsSinceEpoch();
    const QString cacheKey = cacheKeyForTrack(normalizedTrackPath, fileSize, lastModifiedMs);

    if (const auto cachedIt = memoryCache_.constFind(cacheKey); cachedIt != memoryCache_.cend()) {
        const WaveformDataPtr cached = cachedIt.value();
        appendWaveformDebugLog(
            QStringLiteral("event=request source=memory cache_key_hit=1 cache_file=%1 %2")
                .arg(waveformCacheFilePath(normalizedTrackPath, cacheDirectoryPath).isEmpty() ? 0 : 1)
                .arg(cached ? waveformDataDebugSummary(*cached) : QStringLiteral("data=0")));
        if (callback) {
            callback(cached);
        }
        return;
    }

    if (const auto pendingIt = pendingRequests_.constFind(cacheKey); pendingIt != pendingRequests_.cend()) {
        appendWaveformDebugLog(
            QStringLiteral("event=request source=pending track_id=%1 file_size=%2 mtime_ms=%3")
                .arg(waveformDebugIdFromNormalizedPath(normalizedTrackPath))
                .arg(fileSize)
                .arg(lastModifiedMs));
        if (callback) {
            pendingIt.value()->callbacks.append(std::move(callback));
        }
        return;
    }

    auto request = std::make_shared<PendingRequest>();
    request->cacheKey = cacheKey;
    request->trackPath = trackPath;
    request->normalizedTrackPath = normalizedTrackPath;
    request->cacheFilePath = waveformCacheFilePath(normalizedTrackPath, cacheDirectoryPath);
    request->fileSize = fileSize;
    request->lastModifiedMs = lastModifiedMs;
    if (callback) {
        request->callbacks.append(std::move(callback));
    }
    pendingRequests_.insert(cacheKey, request);

    appendWaveformDebugLog(
        QStringLiteral("event=request source=worker track_id=%1 file_size=%2 mtime_ms=%3 "
                       "cache_file=%4 cache_dir=%5")
            .arg(waveformDebugIdFromNormalizedPath(normalizedTrackPath))
            .arg(fileSize)
            .arg(lastModifiedMs)
            .arg(request->cacheFilePath.isEmpty() ? 0 : 1)
            .arg(cacheDirectoryPath.isEmpty() ? 0 : 1));

    QPointer<WaveformCacheService> guard(this);
    QThreadPool* const pool = threadPool_ != nullptr ? threadPool_ : QThreadPool::globalInstance();

    pool->start([guard, request, decoder = decoder_]() {
        QElapsedTimer timer;
        timer.start();

        WaveformDataPtr data;
        QString source = QStringLiteral("disk_miss");

        if (!request->cacheFilePath.isEmpty()) {
            data = readWaveformDataCache(request->cacheFilePath, request->normalizedTrackPath,
                                         request->fileSize, request->lastModifiedMs);
            if (data) {
                source = QStringLiteral("disk");
            }
        }

        if (!data) {
            source = QStringLiteral("build");
            data = buildWaveformDataFromFile(request->trackPath, request->fileSize, request->lastModifiedMs,
                                             decoder.get());
            if (data && !data->levels.isEmpty() && !request->cacheFilePath.isEmpty()) {
                const bool wrote = writeWaveformDataCache(request->cacheFilePath, *data);
                appendWaveformDebugLog(QStringLiteral("event=cache_write ok=%1 cache_file=1 %2")
                                           .arg(wrote ? 1 : 0)
                                           .arg(waveformDataDebugSummary(*data)));
            }
        }

        if (!data) {
            source = QStringLiteral("placeholder");
            data = makeWaveformPlaceholder(0.0);
        }

        appendWaveformDebugLog(QStringLiteral("event=worker_done source=%1 elapsed_ms=%2 cache_file=%3 %4")
                                   .arg(source)
                                   .arg(timer.nsecsElapsed() / kNsPerMs, 0, 'f', 3)
                                   .arg(request->cacheFilePath.isEmpty() ? 0 : 1)
                                   .arg(data ? waveformDataDebugSummary(*data) : QStringLiteral("data=0")));

        if (guard.isNull()) {
            return;
        }
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, request, data]() {
                if (!guard.isNull()) {
                    guard->finishPendingRequest(request, data);
                }
            },
            Qt::QueuedConnection);
    });
}

void WaveformCacheService::clear() {
    memoryCache_.clear();
    pendingRequests_.clear();
}

QString WaveformCacheService::cacheKeyForTrack(const QString& trackPath, qint64 fileSize,
                                               qint64 lastModifiedMs) const {
    return QStringLiteral("%1|%2|%3|%4")
        .arg(trackPath)
        .arg(fileSize)
        .arg(lastModifiedMs)
        .arg(kWaveformCacheSchemaVersion);
}

void WaveformCacheService::finishPendingRequest(const std::shared_ptr<PendingRequest>& request,
                                                WaveformDataPtr data) {
    const auto it = pendingRequests_.find(request->cacheKey);
    if (it == pendingRequests_.end() || it.value() != request) {
        return;
    }

    pendingRequests_.erase(it);
    if (data) {
        memoryCache_.insert(request->cacheKey, data);
    }
    for (const RequestCallback& callback : request->callbacks) {
        if (callback) {
            callback(data);
        }
    }
}

} // namespace miacode::waveform
