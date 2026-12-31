#include "audio/offline/OfflineAudioRenderer.h"

#include "audio/MixFormat.h"
#include "audio/bass/BassDevice.h"
#include "audio/bass/BassRuntime.h"
#include "common/DebugLog.h"

#include <QByteArray>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "bass.h"
#include "bassmix.h"

namespace miacode::audio {
namespace {

constexpr quint32 kRiffHeaderOverheadBytes = 36u;
constexpr quint32 kMaxRiffSizeBytes = 4294967295u;
constexpr double kMaxWavSeconds =
    (static_cast<double>(kMaxRiffSizeBytes) - kRiffHeaderOverheadBytes)
    / (kMixSampleRate * kMixChannels * sizeof(qint16));
constexpr qint64 kMaxWavFrames =
    (static_cast<qint64>(kMaxRiffSizeBytes) - kRiffHeaderOverheadBytes)
    / static_cast<qint64>(kMixChannels * sizeof(qint16));

constexpr double kPeakLevelScale = 32768.0;
constexpr double kBgmNormalizeMaxBoost = 4.0;
constexpr double kBgmNormalizePeakFloor = 1.0e-4;
constexpr double kMaxClipGain = 2.0;
constexpr int kMaxPeakScanIterations = 200000;
constexpr int kFadeRampSteps = 16;
constexpr qint64 kRenderChunkFrames = 4096;

void appendAudioLog(const QString& stage, const QString& detail) {
    debug_log::appendLine(debug_log::Channel::Audio, stage, detail);
}

void setError(QString* outError, const QString& message) {
    if (outError != nullptr) {
        *outError = message;
    }
}

class ScopedBassStream final {
public:
    ScopedBassStream() = default;
    explicit ScopedBassStream(HSTREAM handle) : handle_(handle) {}

    ~ScopedBassStream() {
        if (handle_ != 0) {
            BASS_StreamFree(handle_);
        }
    }

    ScopedBassStream(const ScopedBassStream&) = delete;
    ScopedBassStream& operator=(const ScopedBassStream&) = delete;

    HSTREAM get() const { return handle_; }
    explicit operator bool() const { return handle_ != 0; }

private:
    HSTREAM handle_ = 0;
};

struct ScheduledSource {
    DWORD stream = 0;
    QByteArray backingData;

    ~ScheduledSource() {
        if (stream != 0) {
            BASS_StreamFree(stream);
        }
    }
};

class Pcm16WavWriter final {
public:
    bool open(const QString& path, int sampleRate, int channels, qint64 totalFrames) {
        if (path.isEmpty() || sampleRate <= 0 || channels <= 0 || totalFrames <= 0) {
            return false;
        }

        file_.setFileName(path);
        if (!file_.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }

        stream_.setDevice(&file_);
        stream_.setByteOrder(QDataStream::LittleEndian);

        constexpr quint32 kFmtChunkSize = 16;
        constexpr quint16 kPcmFormatTag = 1;
        constexpr quint16 kBitsPerSample = 16;

        const quint64 totalSamples = static_cast<quint64>(totalFrames) * static_cast<quint64>(channels);
        const quint32 dataBytes = static_cast<quint32>(totalSamples * sizeof(qint16));
        const quint32 riffChunkSize = kRiffHeaderOverheadBytes + dataBytes;
        const quint16 blockAlign = static_cast<quint16>(channels * (kBitsPerSample / 8));
        const quint32 byteRate = static_cast<quint32>(sampleRate * blockAlign);

        stream_.writeRawData("RIFF", 4);
        stream_ << riffChunkSize;
        stream_.writeRawData("WAVE", 4);
        stream_.writeRawData("fmt ", 4);
        stream_ << kFmtChunkSize << kPcmFormatTag << static_cast<quint16>(channels)
                << static_cast<quint32>(sampleRate) << byteRate << blockAlign << kBitsPerSample;
        stream_.writeRawData("data", 4);
        stream_ << dataBytes;
        return true;
    }

    bool append(const float* samples, int sampleCount) {
        if (samples == nullptr || sampleCount <= 0 || !file_.isOpen()) {
            return false;
        }

        constexpr int kPcmChunkSamples = 16384;
        QByteArray pcmBytes(kPcmChunkSamples * static_cast<int>(sizeof(qint16)), Qt::Uninitialized);
        int offset = 0;

        while (offset < sampleCount) {
            const int chunkSamples = qMin(kPcmChunkSamples, sampleCount - offset);
            const int chunkBytes = chunkSamples * static_cast<int>(sizeof(qint16));
            auto* pcmOut = reinterpret_cast<qint16*>(pcmBytes.data());

            for (int index = 0; index < chunkSamples; ++index) {
                const float clamped = qBound(-1.0f, samples[offset + index], 1.0f);
                pcmOut[index] = static_cast<qint16>(qRound(clamped * 32767.0f));
            }
            if (file_.write(pcmBytes.constData(), chunkBytes) != chunkBytes) {
                return false;
            }
            offset += chunkSamples;
        }
        return true;
    }

private:
    QFile file_;
    QDataStream stream_;
};

struct OfflineClipCache {
    QHash<QString, QByteArray> sourceDataByPath;
    QHash<QString, double> normalizationGainByPath;
};

bool validatePlanDuration(double durationSeconds, qint64& outTotalFrames, QString* errorMessage) {
    if (!std::isfinite(durationSeconds) || durationSeconds <= 0.0 || durationSeconds > kMaxWavSeconds) {
        setError(errorMessage, QStringLiteral("invalid PCM WAV duration"));
        return false;
    }

    const qint64 totalFrames = qMax<qint64>(1, qCeil(durationSeconds * kMixSampleRate));
    if (totalFrames > kMaxWavFrames) {
        setError(errorMessage, QStringLiteral("PCM WAV exceeds the RIFF size limit"));
        return false;
    }

    outTotalFrames = totalFrames;
    return true;
}

bool loadCachedSourceBytes(const QString& path, const QString& tag, QHash<QString, QByteArray>& cache,
                           QByteArray& outBytes, QString* errorMessage) {
    if (const auto cached = cache.constFind(path); cached != cache.cend()) {
        outBytes = cached.value();
        return true;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(errorMessage, QStringLiteral("failed to read audio source tag=%1 path=%2 error=%3")
                                   .arg(tag, path, file.errorString()));
        return false;
    }

    QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        setError(errorMessage, QStringLiteral("failed to read audio source tag=%1 path=%2 error=%3")
                                   .arg(tag, path, file.errorString()));
        return false;
    }

    outBytes = cache.insert(path, std::move(data)).value();
    return true;
}

double resolveNormalizationGain(HSTREAM stream, const QString& path, double planGain,
                                QHash<QString, double>& normalizationGainByPath) {
    if (const auto cached = normalizationGainByPath.constFind(path);
        cached != normalizationGainByPath.cend()) {
        return cached.value();
    }

    double peak = 0.0;
    const QWORD scanLength = BASS_ChannelGetLength(stream, BASS_POS_BYTE);
    if (scanLength != static_cast<QWORD>(-1) && scanLength > 0) {
        QWORD previousPosition = 0;
        for (int iteration = 0; iteration < kMaxPeakScanIterations; ++iteration) {
            const QWORD position = BASS_ChannelGetPosition(stream, BASS_POS_BYTE);
            if (position == static_cast<QWORD>(-1) || position >= scanLength) {
                break;
            }
            if (iteration > 0 && position == previousPosition) {
                break;
            }
            previousPosition = position;

            const DWORD level = BASS_ChannelGetLevel(stream);
            if (level == static_cast<DWORD>(-1)) {
                break;
            }

            const double blockPeak = std::max(LOWORD(level), HIWORD(level)) / kPeakLevelScale;
            peak = std::max(peak, blockPeak);
        }
    }

    const double normalizationGain =
        qMin(kBgmNormalizeMaxBoost, 1.0 / qMax(peak, kBgmNormalizePeakFloor));
    normalizationGainByPath.insert(path, normalizationGain);

    appendAudioLog(QStringLiteral("bgm_normalize_peak"),
                   QStringLiteral("peak=%1 norm_gain=%2 plan_gain=%3 effective=%4 path=%5")
                       .arg(peak, 0, 'f', 6)
                       .arg(normalizationGain, 0, 'f', 4)
                       .arg(planGain, 0, 'f', 4)
                       .arg(planGain * normalizationGain, 0, 'f', 4)
                       .arg(path));
    return normalizationGain;
}

void applyFadeEnvelope(HSTREAM masterMixer, HSTREAM stream, const AudioClip& clip) {
    const double fadeIn = qBound(0.0, clip.fadeInSeconds, clip.durationSeconds);
    const double fadeOut = qBound(0.0, clip.fadeOutSeconds, clip.durationSeconds - fadeIn);
    if (fadeIn <= 0.0 && fadeOut <= 0.0) {
        return;
    }

    // Sample smoothstep curves into linear BASS mixer envelope nodes to avoid audible kinks.
    const auto smoothstep = [](double t) { return t * t * (3.0 - 2.0 * t); };
    std::vector<BASS_MIXER_NODE> nodes;
    nodes.reserve(2 * (kFadeRampSteps + 1));

    for (int step = 0; step <= kFadeRampSteps; ++step) {
        const double t = static_cast<double>(step) / kFadeRampSteps;
        nodes.push_back({
            BASS_ChannelSeconds2Bytes(masterMixer, fadeIn * t),
            static_cast<float>(fadeIn > 0.0 ? smoothstep(t) : 1.0),
        });
    }

    const double fadeOutStart = clip.durationSeconds - fadeOut;
    for (int step = 0; step <= kFadeRampSteps; ++step) {
        const double t = static_cast<double>(step) / kFadeRampSteps;
        nodes.push_back({
            BASS_ChannelSeconds2Bytes(masterMixer, fadeOutStart + fadeOut * t),
            static_cast<float>(fadeOut > 0.0 ? 1.0 - smoothstep(t) : 1.0),
        });
    }

    if (!BASS_Mixer_ChannelSetEnvelope(stream, BASS_MIXER_ENV_VOL, nodes.data(),
                                       static_cast<DWORD>(nodes.size()))) {
        appendAudioLog(QStringLiteral("offline_envelope_failed"),
                       QStringLiteral("backend=%1 tag=%2 err=%3")
                           .arg(QStringLiteral("bass"), clip.label)
                           .arg(static_cast<int>(BASS_ErrorGetCode())));
    }
}

bool scheduleClipOnMixer(HSTREAM masterMixer, const AudioClip& clip, OfflineClipCache& cache,
                         std::vector<std::unique_ptr<ScheduledSource>>& sources, QString* errorMessage) {
    if (clip.path.isEmpty() || !QFileInfo::exists(clip.path) || clip.gain <= 0.0
        || clip.durationSeconds <= 0.0) {
        return true;
    }

    auto source = std::make_unique<ScheduledSource>();
    if (!loadCachedSourceBytes(clip.path, clip.label, cache.sourceDataByPath, source->backingData,
                               errorMessage)) {
        return false;
    }

    const HSTREAM stream = BASS_StreamCreateFile(
        BASS_FILE_MEM, source->backingData.constData(), 0, static_cast<QWORD>(source->backingData.size()),
        BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (stream == 0) {
        const int bassError = static_cast<int>(BASS_ErrorGetCode());
        appendAudioLog(QStringLiteral("offline_source_failed"),
                       QStringLiteral("backend=%1 tag=%2 path=%3 err=%4")
                           .arg(QStringLiteral("bass"), clip.label, clip.path)
                           .arg(bassError));
        setError(errorMessage, QStringLiteral("BASS_StreamCreateFile failed tag=%1 path=%2 err=%3")
                                   .arg(clip.label, clip.path)
                                   .arg(bassError));
        return false;
    }
    source->stream = stream;

    double effectiveGain = clip.gain;
    if (clip.normalize) {
        effectiveGain *= resolveNormalizationGain(stream, clip.path, clip.gain, cache.normalizationGainByPath);
    }

    if (clip.sourceStartSeconds > 0.0) {
        const QWORD sourcePosition = BASS_ChannelSeconds2Bytes(stream, clip.sourceStartSeconds);
        const QWORD sourceLengthBytes = BASS_ChannelGetLength(stream, BASS_POS_BYTE);

        if (sourceLengthBytes != static_cast<QWORD>(-1) && sourcePosition >= sourceLengthBytes) {
            if (clip.pastEndPolicy == PastEndPolicy::Fail) {
                setError(errorMessage, QStringLiteral("audio source starts at or beyond its end tag=%1 path=%2")
                                           .arg(clip.label, clip.path));
                return false;
            }
            appendAudioLog(
                QStringLiteral("offline_source_skip"),
                QStringLiteral("backend=%1 tag=%2 path=%3 reason=source_start_past_end source_start=%4")
                    .arg(QStringLiteral("bass"), clip.label, clip.path)
                    .arg(clip.sourceStartSeconds, 0, 'f', 6));
            return true;
        }

        if (!BASS_ChannelSetPosition(stream, sourcePosition, BASS_POS_BYTE)) {
            setError(errorMessage, QStringLiteral("BASS_ChannelSetPosition failed tag=%1 err=%2")
                                       .arg(clip.label)
                                       .arg(static_cast<int>(BASS_ErrorGetCode())));
            return false;
        }
    } else if (clip.normalize) {
        // Rewind after peak scanning when starting from 0.
        BASS_ChannelSetPosition(stream, 0, BASS_POS_BYTE);
    }

    BASS_ChannelSetAttribute(stream, BASS_ATTRIB_VOL,
                             static_cast<float>(qBound(0.0, effectiveGain, kMaxClipGain)));

    const QWORD mixStartBytes = BASS_ChannelSeconds2Bytes(masterMixer, clip.mixStartSeconds);
    const QWORD mixLengthBytes = BASS_ChannelSeconds2Bytes(masterMixer, clip.durationSeconds);
    if (!BASS_Mixer_StreamAddChannelEx(masterMixer, stream, BASS_MIXER_CHAN_ABSOLUTE, mixStartBytes,
                                       mixLengthBytes)) {
        setError(errorMessage, QStringLiteral("BASS_Mixer_StreamAddChannelEx failed tag=%1 err=%2")
                                   .arg(clip.label)
                                   .arg(static_cast<int>(BASS_ErrorGetCode())));
        return false;
    }

    applyFadeEnvelope(masterMixer, stream, clip);
    sources.push_back(std::move(source));
    return true;
}

bool renderMixerToWav(HSTREAM masterMixer, Pcm16WavWriter& writer, qint64 totalFrames,
                      QString* errorMessage) {
    QVector<float> buffer(static_cast<int>(kRenderChunkFrames * kMixChannels));
    qint64 framesRendered = 0;

    while (framesRendered < totalFrames) {
        const qint64 framesToRead = qMin(kRenderChunkFrames, totalFrames - framesRendered);
        const DWORD bytesToRead = static_cast<DWORD>(framesToRead * kMixFrameBytes);
        const DWORD bytesRead =
            BASS_ChannelGetData(masterMixer, buffer.data(), bytesToRead | BASS_DATA_FLOAT);
        if (bytesRead == static_cast<DWORD>(-1)) {
            setError(errorMessage,
                     QStringLiteral("BASS_ChannelGetData failed err=%1")
                         .arg(static_cast<int>(BASS_ErrorGetCode())));
            return false;
        }

        const int samplesRead = static_cast<int>(bytesRead / sizeof(float));
        const int expectedSamples = static_cast<int>(framesToRead * kMixChannels);
        if (samplesRead < expectedSamples) {
            std::fill(buffer.begin() + samplesRead, buffer.begin() + expectedSamples, 0.0f);
        }

        if (!writer.append(buffer.constData(), expectedSamples)) {
            setError(errorMessage, QStringLiteral("failed to write rendered audio block"));
            return false;
        }
        framesRendered += framesToRead;
    }
    return true;
}

} // namespace

bool OfflineAudioRenderer::renderToWav(const OfflineMixPlan& plan, const QString& outputPath,
                                       QString* errorMessage) const {
    qint64 totalFrames = 0;
    if (!validatePlanDuration(plan.durationSeconds, totalFrames, errorMessage)) {
        return false;
    }

    int nativeError = 0;
    auto device = BassDevice::acquire(0, kMixSampleRate, BASS_DEVICE_NOSPEAKER, &nativeError);
    const BassDeviceSelection selection(device);
    if (!selection.isSelected()) {
        setError(errorMessage, QStringLiteral("BASS decode device unavailable err=%1").arg(nativeError));
        return false;
    }

    BassRuntime::loadCodecs();

    // Declare sources before masterMixer so RAII frees masterMixer first, then sources.
    std::vector<std::unique_ptr<ScheduledSource>> sources;
    const ScopedBassStream masterMixer(BASS_Mixer_StreamCreate(
        kMixSampleRate, kMixChannels,
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_NOSPEAKER));
    if (!masterMixer) {
        setError(errorMessage,
                 QStringLiteral("BASS_Mixer_StreamCreate failed err=%1")
                     .arg(static_cast<int>(BASS_ErrorGetCode())));
        return false;
    }

    OfflineClipCache cache;
    for (const AudioClip& clip : plan.clips) {
        if (!scheduleClipOnMixer(masterMixer.get(), clip, cache, sources, errorMessage)) {
            return false;
        }
    }

    Pcm16WavWriter writer;
    if (!writer.open(outputPath, kMixSampleRate, kMixChannels, totalFrames)) {
        setError(errorMessage, QStringLiteral("failed to open export wav for writing"));
        return false;
    }

    if (!renderMixerToWav(masterMixer.get(), writer, totalFrames, errorMessage)) {
        return false;
    }

    appendAudioLog(QStringLiteral("offline_render_complete"),
                   QStringLiteral("output=%1 clips=%2 frames=%3 seconds=%4")
                       .arg(outputPath)
                       .arg(plan.clips.size())
                       .arg(totalFrames)
                       .arg(plan.durationSeconds, 0, 'f', 6));
    return true;
}

} // namespace miacode::audio
