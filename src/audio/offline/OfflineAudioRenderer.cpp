#include "audio/offline/OfflineAudioRenderer.h"

#include "audio/bass/BassDevice.h"
#include "audio/bass/BassRuntime.h"
#include "audio/MixFormat.h"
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
#include <vector>

#include "bass.h"
#include "bassmix.h"

namespace {
using miacode::audio::kMixChannels;
using miacode::audio::kMixSampleRate;

void appendAudioLog(const QString& stage, const QString& detail)
{
    miacode::debug_log::appendLine(miacode::debug_log::Channel::Audio, stage, detail);
}

class Pcm16WavWriter
{
public:
    bool open(const QString& path, int sampleRate, int channels, qint64 totalFrames)
    {
        if (path.isEmpty() || sampleRate <= 0 || channels <= 0 || totalFrames <= 0) {
            return false;
        }

        file_.setFileName(path);
        if (!file_.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }

        stream_.setDevice(&file_);
        stream_.setByteOrder(QDataStream::LittleEndian);

        const quint64 totalSamples = static_cast<quint64>(totalFrames) * static_cast<quint64>(channels);
        const quint32 dataBytes = static_cast<quint32>(totalSamples * sizeof(qint16));
        const quint32 riffChunkSize = 36u + dataBytes;
        const quint16 bitsPerSample = 16;
        const quint16 blockAlign = static_cast<quint16>(channels * (bitsPerSample / 8));
        const quint32 byteRate = static_cast<quint32>(sampleRate * blockAlign);

        stream_.writeRawData("RIFF", 4);
        stream_ << riffChunkSize;
        stream_.writeRawData("WAVE", 4);
        stream_.writeRawData("fmt ", 4);
        stream_ << quint32(16);
        stream_ << quint16(1);
        stream_ << quint16(channels);
        stream_ << quint32(sampleRate);
        stream_ << byteRate;
        stream_ << blockAlign;
        stream_ << bitsPerSample;
        stream_.writeRawData("data", 4);
        stream_ << dataBytes;
        return true;
    }

    bool append(const float* samples, int sampleCount)
    {
        if (samples == nullptr || sampleCount <= 0 || !file_.isOpen()) {
            return false;
        }

        constexpr int kPcmChunkSamples = 16384;
        int offset = 0;
        QByteArray pcmBytes;
        pcmBytes.resize(kPcmChunkSamples * static_cast<int>(sizeof(qint16)));
        while (offset < sampleCount) {
            const int chunkSamples = qMin(kPcmChunkSamples, sampleCount - offset);
            const int chunkBytes = chunkSamples * static_cast<int>(sizeof(qint16));
            qint16* pcmSamples = reinterpret_cast<qint16*>(pcmBytes.data());
            for (int sampleIndex = 0; sampleIndex < chunkSamples; ++sampleIndex) {
                const float clamped = qBound(-1.0f, samples[offset + sampleIndex], 1.0f);
                pcmSamples[sampleIndex] = static_cast<qint16>(qRound(clamped * 32767.0f));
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

struct ScheduledSource
{
    DWORD stream = 0;
    QByteArray backingData;

    ~ScheduledSource()
    {
        if (stream != 0) {
            BASS_StreamFree(stream);
        }
    }
};

} // namespace

namespace miacode::audio {

bool OfflineAudioRenderer::renderToWav(
    const OfflineMixPlan& plan, const QString& outputPath, QString* errorMessage) const
{
    constexpr double kMaximumWavSeconds =
        (4294967295.0 - 36.0) / (kMixSampleRate * kMixChannels * sizeof(qint16));
    if (!std::isfinite(plan.durationSeconds) || plan.durationSeconds <= 0.0
        || plan.durationSeconds > kMaximumWavSeconds) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("invalid PCM WAV duration");
        }
        return false;
    }
    int nativeError = 0;
    auto device = BassDevice::acquire(0, kMixSampleRate, BASS_DEVICE_NOSPEAKER, &nativeError);
    const BassDeviceSelection selection(device);
    if (!selection.isSelected()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("BASS decode device unavailable err=%1").arg(nativeError);
        }
        return false;
    }
    const qint64 totalFrames = qMax<qint64>(1, qCeil(plan.durationSeconds * kMixSampleRate));
    if (totalFrames > (4294967295LL - 36) / (kMixChannels * sizeof(qint16))) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("PCM WAV exceeds the RIFF size limit");
        }
        return false;
    }
    BassRuntime::loadCodecs();
    const DWORD mixerFlags =
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_NOSPEAKER;
    const HSTREAM masterMixer = BASS_Mixer_StreamCreate(kMixSampleRate, kMixChannels, mixerFlags);
    if (masterMixer == 0) {
        const int mixerError = static_cast<int>(BASS_ErrorGetCode());
        if (errorMessage != nullptr) {
            *errorMessage = QStringLiteral("BASS_Mixer_StreamCreate failed err=%1").arg(mixerError);
        }
        return false;
    }

    QHash<QString, QByteArray> sourceDataByPath;
    QHash<QString, double> bgmNormalizationGainByPath;
    std::vector<std::unique_ptr<ScheduledSource>> sources;
    auto cleanupSources = [&]() { sources.clear(); };

    auto addScheduledFile = [&](const QString& path, double mixStartSecond, double sourceStartSecond,
                                double durationSeconds, double gain, const QString& tag,
                                double fadeInSeconds = 0.0, double fadeOutSeconds = 0.0,
                                bool normalizedMusic = false) -> bool {
        if (path.isEmpty() || !QFileInfo::exists(path) || gain <= 0.0 || durationSeconds <= 0.0) {
            return true;
        }

        const DWORD sourceFlags = BASS_STREAM_DECODE | BASS_STREAM_PRESCAN;
        auto source = std::make_unique<ScheduledSource>();
        HSTREAM stream = 0;
        auto cached = sourceDataByPath.constFind(path);
        if (cached == sourceDataByPath.cend()) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) {
                if (errorMessage != nullptr) {
                    *errorMessage = QStringLiteral("failed to read audio source tag=%1 path=%2 error=%3")
                                        .arg(tag)
                                        .arg(path)
                                        .arg(file.errorString());
                }
                return false;
            }
            QByteArray data = file.readAll();
            if (file.error() != QFileDevice::NoError) {
                if (errorMessage != nullptr) {
                    *errorMessage = QStringLiteral("failed to read audio source tag=%1 path=%2 error=%3")
                                        .arg(tag)
                                        .arg(path)
                                        .arg(file.errorString());
                }
                return false;
            }
            cached = sourceDataByPath.insert(path, std::move(data));
        }
        source->backingData = cached.value();
        stream = BASS_StreamCreateFile(BASS_FILE_MEM, source->backingData.constData(), 0,
            static_cast<QWORD>(source->backingData.size()), sourceFlags);
        if (stream == 0) {
            const int bassError = static_cast<int>(BASS_ErrorGetCode());
            appendAudioLog(QStringLiteral("offline_source_failed"),
                QStringLiteral("backend=%1 tag=%2 path=%3 err=%4")
                    .arg(QStringLiteral("bass"))
                    .arg(tag)
                    .arg(path)
                    .arg(bassError));
            if (errorMessage != nullptr) {
                *errorMessage = QStringLiteral("BASS_StreamCreateFile failed tag=%1 path=%2 err=%3")
                                    .arg(tag)
                                    .arg(path)
                                    .arg(bassError);
            }
            return false;
        }
        source->stream = stream;

        double effectiveGain = gain;
        // Repeated clips of one music asset share the same normalization gain.
        if (normalizedMusic && bgmNormalizationGainByPath.contains(path)) {
            effectiveGain = gain * bgmNormalizationGainByPath.value(path);
        } else if (normalizedMusic) {
            const QWORD scanLength = BASS_ChannelGetLength(stream, BASS_POS_BYTE);
            double peak = 0.0;
            if (scanLength != static_cast<QWORD>(-1) && scanLength > 0) {
                QWORD previousSourcePosition = 0;
                for (int iteration = 0; iteration < 200000; ++iteration) {
                    const QWORD sourcePositionBytes = BASS_ChannelGetPosition(stream, BASS_POS_BYTE);
                    if (sourcePositionBytes == static_cast<QWORD>(-1) || sourcePositionBytes >= scanLength) {
                        break;
                    }
                    if (iteration > 0 && sourcePositionBytes == previousSourcePosition) {
                        break;
                    }
                    previousSourcePosition = sourcePositionBytes;
                    const DWORD level = BASS_ChannelGetLevel(stream);
                    if (level == static_cast<DWORD>(-1)) {
                        break;
                    }
                    const double leftChannelPeak = static_cast<double>(LOWORD(level)) / 32768.0;
                    const double rightChannelPeak = static_cast<double>(HIWORD(level)) / 32768.0;
                    const double maximumChannelPeak = qMax(leftChannelPeak, rightChannelPeak);
                    if (maximumChannelPeak > peak) {
                        peak = maximumChannelPeak;
                    }
                }
            }
            constexpr double kBgmNormalizeMaxBoost = 4.0;
            constexpr double kBgmNormalizePeakFloor = 1.0e-4;
            const double normalizationGain =
                qMin(kBgmNormalizeMaxBoost, 1.0 / qMax(peak, kBgmNormalizePeakFloor));
            bgmNormalizationGainByPath.insert(path, normalizationGain);
            effectiveGain = gain * normalizationGain;
            appendAudioLog(QStringLiteral("bgm_normalize_peak"),
                QStringLiteral("peak=%1 norm_gain=%2 plan_gain=%3 effective=%4 path=%5")
                    .arg(peak, 0, 'f', 6)
                    .arg(normalizationGain, 0, 'f', 4)
                    .arg(gain, 0, 'f', 4)
                    .arg(effectiveGain, 0, 'f', 4)
                    .arg(path));
        }

        if (sourceStartSecond > 0.0) {
            const QWORD sourcePosition = BASS_ChannelSeconds2Bytes(stream, sourceStartSecond);
            const QWORD sourceLengthBytes = BASS_ChannelGetLength(stream, BASS_POS_BYTE);
            if (!normalizedMusic && sourceLengthBytes != static_cast<QWORD>(-1)
                && sourcePosition >= sourceLengthBytes) {
                // A one-shot sample asked to start past its own end has nothing to
                // contribute — this is how a touch-hold that outlives the riser
                // behaves in preview too: the voice ends once the offset passes the
                // sample length. Skip it instead of failing the export.
                appendAudioLog(QStringLiteral("offline_source_skip"),
                    QStringLiteral("backend=%1 tag=%2 path=%3 reason=source_start_past_end source_start=%4")
                        .arg(QStringLiteral("bass"))
                        .arg(tag)
                        .arg(path)
                        .arg(sourceStartSecond, 0, 'f', 6));
                return true;
            }
            if (!BASS_ChannelSetPosition(stream, sourcePosition, BASS_POS_BYTE)) {
                if (errorMessage != nullptr) {
                    *errorMessage = QStringLiteral("BASS_ChannelSetPosition failed tag=%1 err=%2")
                                        .arg(tag)
                                        .arg(static_cast<int>(BASS_ErrorGetCode()));
                }
                return false;
            }
        } else if (normalizedMusic) {
            BASS_ChannelSetPosition(stream, 0, BASS_POS_BYTE);
        }

        BASS_ChannelSetAttribute(
            stream, BASS_ATTRIB_VOL, static_cast<float>(qBound(0.0, effectiveGain, 2.0)));
        const QWORD mixStartBytes = BASS_ChannelSeconds2Bytes(masterMixer, mixStartSecond);
        const QWORD mixLengthBytes = BASS_ChannelSeconds2Bytes(masterMixer, durationSeconds);
        if (!BASS_Mixer_StreamAddChannelEx(
                masterMixer, stream, BASS_MIXER_CHAN_ABSOLUTE, mixStartBytes, mixLengthBytes)) {
            const int bassError = static_cast<int>(BASS_ErrorGetCode());
            if (errorMessage != nullptr) {
                *errorMessage = QStringLiteral("BASS_Mixer_StreamAddChannelEx failed tag=%1 err=%2")
                                    .arg(tag)
                                    .arg(bassError);
            }
            return false;
        }

        // Head/tail ramps as a mixer volume envelope. Node positions follow the
        // source's own mixed position, so 0 is its first mixed sample. BASS
        // interpolates linearly between nodes, so each ramp is sampled from a
        // smoothstep curve: no audible kink where a ramp starts or lands.
        const double fadeIn = qBound(0.0, fadeInSeconds, durationSeconds);
        const double fadeOut = qBound(0.0, fadeOutSeconds, durationSeconds - fadeIn);
        if (fadeIn > 0.0 || fadeOut > 0.0) {
            constexpr int kRampSteps = 16;
            const auto smoothstep = [](double t) { return t * t * (3.0 - 2.0 * t); };
            std::vector<BASS_MIXER_NODE> nodes;
            nodes.reserve(2 * (kRampSteps + 1));
            for (int step = 0; step <= kRampSteps; ++step) {
                const double t = static_cast<double>(step) / kRampSteps;
                nodes.push_back({BASS_ChannelSeconds2Bytes(masterMixer, fadeIn * t),
                    static_cast<float>(fadeIn > 0.0 ? smoothstep(t) : 1.0)});
            }
            const double fadeOutStart = durationSeconds - fadeOut;
            for (int step = 0; step <= kRampSteps; ++step) {
                const double t = static_cast<double>(step) / kRampSteps;
                nodes.push_back({BASS_ChannelSeconds2Bytes(masterMixer, fadeOutStart + fadeOut * t),
                    static_cast<float>(fadeOut > 0.0 ? 1.0 - smoothstep(t) : 1.0)});
            }
            if (!BASS_Mixer_ChannelSetEnvelope(
                    stream, BASS_MIXER_ENV_VOL, nodes.data(), static_cast<DWORD>(nodes.size()))) {
                appendAudioLog(QStringLiteral("offline_envelope_failed"),
                    QStringLiteral("backend=%1 tag=%2 err=%3")
                        .arg(QStringLiteral("bass"))
                        .arg(tag)
                        .arg(static_cast<int>(BASS_ErrorGetCode())));
            }
        }

        sources.push_back(std::move(source));
        return true;
    };

    for (const AudioClip& clip : plan.clips) {
        if (!addScheduledFile(clip.path, clip.mixStartSeconds, clip.sourceStartSeconds, clip.durationSeconds,
                clip.gain, clip.label, clip.fadeInSeconds, clip.fadeOutSeconds, clip.normalize)) {
            BASS_StreamFree(masterMixer);
            cleanupSources();
            return false;
        }
    }

    Pcm16WavWriter writer;
    if (!writer.open(outputPath, kMixSampleRate, kMixChannels, totalFrames)) {
        BASS_StreamFree(masterMixer);
        cleanupSources();
        if (errorMessage != nullptr) {
            *errorMessage = QStringLiteral("failed to open export wav for writing");
        }
        return false;
    }

    constexpr qint64 kRenderChunkFrames = 4096;
    QVector<float> buffer;
    buffer.resize(static_cast<int>(kRenderChunkFrames * kMixChannels));
    qint64 framesRendered = 0;
    while (framesRendered < totalFrames) {
        const qint64 framesToRead = qMin(kRenderChunkFrames, totalFrames - framesRendered);
        const DWORD bytesToRead = static_cast<DWORD>(framesToRead * kMixChannels * sizeof(float));
        const DWORD bytesRead =
            BASS_ChannelGetData(masterMixer, buffer.data(), bytesToRead | BASS_DATA_FLOAT);
        if (bytesRead == static_cast<DWORD>(-1)) {
            const int nativeError = static_cast<int>(BASS_ErrorGetCode());
            BASS_StreamFree(masterMixer);
            cleanupSources();
            if (errorMessage != nullptr) {
                *errorMessage = QStringLiteral("BASS_ChannelGetData failed err=%1").arg(nativeError);
            }
            return false;
        }

        const int samplesRead = static_cast<int>(bytesRead / sizeof(float));
        const int expectedSamples = static_cast<int>(framesToRead * kMixChannels);
        if (samplesRead < expectedSamples) {
            std::fill(buffer.begin() + samplesRead, buffer.begin() + expectedSamples, 0.0f);
        }
        if (!writer.append(buffer.constData(), expectedSamples)) {
            BASS_StreamFree(masterMixer);
            cleanupSources();
            if (errorMessage != nullptr) {
                *errorMessage = QStringLiteral("failed to write rendered audio block");
            }
            return false;
        }
        framesRendered += framesToRead;
    }

    BASS_StreamFree(masterMixer);
    cleanupSources();
    appendAudioLog(QStringLiteral("offline_render_complete"),
        QStringLiteral("output=%1 clips=%2 frames=%3 seconds=%4")
            .arg(outputPath)
            .arg(plan.clips.size())
            .arg(totalFrames)
            .arg(plan.durationSeconds, 0, 'f', 6));
    return true;
}

} // namespace miacode::audio
