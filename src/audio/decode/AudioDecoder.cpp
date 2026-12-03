#include "audio/decode/AudioDecoder.h"

#include "audio/MixFormat.h"
#include "audio/bass/BassDevice.h"
#include "audio/bass/BassRuntime.h"

#include <QFile>
#include <QFileInfo>

#include <climits>
#include <cmath>
#include <utility>

#include "bass.h"

namespace miacode::audio_decode {
namespace {

class DecodeDeviceScope final {
public:
    DecodeDeviceScope()
        : device_(audio::BassDevice::acquire(0, audio::kMixSampleRate, BASS_DEVICE_NOSPEAKER)),
          selection_(device_) {}

    bool isAvailable() const { return device_.isAcquired() && selection_.isSelected(); }

private:
    audio::BassDevice device_;
    audio::BassDeviceSelection selection_;
};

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
    ScopedBassStream(ScopedBassStream&& other) noexcept : handle_(std::exchange(other.handle_, 0)) {}

    HSTREAM get() const { return handle_; }
    explicit operator bool() const { return handle_ != 0; }

private:
    HSTREAM handle_ = 0;
};

ScopedBassStream openMemoryDecodeStream(const QString& path, DWORD streamFlags, QByteArray& backingBytes) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }

    backingBytes = file.readAll();
    if (backingBytes.isEmpty()) {
        return {};
    }

    const HSTREAM stream = BASS_StreamCreateFile(
        BASS_FILE_MEM, backingBytes.constData(), 0, static_cast<QWORD>(backingBytes.size()), streamFlags);
    return ScopedBassStream(stream);
}

void appendDownmixedMono(const QVector<float>& interleaved, int channels, int frameCount,
                         QVector<float>& monoOut) {
    const int baseIndex = monoOut.size();
    monoOut.resize(baseIndex + frameCount);

    for (int frame = 0; frame < frameCount; ++frame) {
        double sum = 0.0;
        const int frameOffset = frame * channels;
        for (int channel = 0; channel < channels; ++channel) {
            sum += interleaved.at(frameOffset + channel);
        }
        monoOut[baseIndex + frame] = static_cast<float>(sum / channels);
    }
}

QVector<float> resampleLinear(const QVector<float>& source, int sourceRate, int targetRate) {
    if (source.isEmpty() || sourceRate <= 0 || targetRate <= 0) {
        return {};
    }
    if (sourceRate == targetRate) {
        return source;
    }

    const qint64 scaledCount = qRound64(static_cast<double>(source.size()) * targetRate / sourceRate);
    const int targetCount = static_cast<int>(qBound<qint64>(1, scaledCount, static_cast<qint64>(INT_MAX)));

    QVector<float> resampled(targetCount, 0.0f);
    const double sourceStep = static_cast<double>(sourceRate) / targetRate;
    const int lastSourceIndex = source.size() - 1;

    for (int targetIndex = 0; targetIndex < targetCount; ++targetIndex) {
        const double sourcePos = qMin(static_cast<double>(lastSourceIndex), targetIndex * sourceStep);
        const int leftIndex = static_cast<int>(sourcePos);
        const int rightIndex = qMin(leftIndex + 1, lastSourceIndex);
        const double fraction = sourcePos - leftIndex;

        resampled[targetIndex] = static_cast<float>(
            source.at(leftIndex) * (1.0 - fraction) + source.at(rightIndex) * fraction);
    }
    return resampled;
}

DecodedMonoAudio decodeWithBass(const QString& path, int targetRate) {
    DecodedMonoAudio decoded;

    DecodeDeviceScope deviceScope;
    if (!deviceScope.isAvailable()) {
        return decoded;
    }
    audio::BassRuntime::loadCodecs();

    QByteArray backingBytes;
    const ScopedBassStream stream = openMemoryDecodeStream(
        path, BASS_STREAM_DECODE | BASS_STREAM_PRESCAN | BASS_SAMPLE_FLOAT, backingBytes);
    if (!stream) {
        return decoded;
    }

    BASS_CHANNELINFO info{};
    if (!BASS_ChannelGetInfo(stream.get(), &info) || info.chans == 0 || info.freq == 0) {
        return decoded;
    }

    const int channels = qBound(1, static_cast<int>(info.chans), 8);
    const int sourceRate = static_cast<int>(info.freq);

    constexpr int kFramesPerChunk = 4096;
    QVector<float> interleaved(kFramesPerChunk * channels, 0.0f);
    QVector<float> mono;

    for (;;) {
        const DWORD requestedBytes = static_cast<DWORD>(interleaved.size() * sizeof(float));
        const DWORD bytesRead =
            BASS_ChannelGetData(stream.get(), interleaved.data(), requestedBytes | BASS_DATA_FLOAT);
        if (bytesRead == static_cast<DWORD>(-1) || bytesRead == 0) {
            break;
        }

        const int framesRead = static_cast<int>(bytesRead / sizeof(float)) / channels;
        if (framesRead <= 0) {
            break;
        }
        appendDownmixedMono(interleaved, channels, framesRead, mono);
    }

    if (mono.isEmpty()) {
        return decoded;
    }

    decoded.samples = resampleLinear(mono, sourceRate, targetRate);
    decoded.sampleRate = targetRate;
    decoded.durationSeconds = static_cast<double>(decoded.samples.size()) / targetRate;
    return decoded;
}

class BassAudioFileDecoder final : public AudioFileDecoder {
public:
    QString decoderName() const override { return QStringLiteral("bass"); }

    DecodedMonoAudio decodeFileToMono(const QString& path, int targetRate) const override {
        return audio_decode::decodeFileToMono(path, targetRate);
    }
};

} // namespace

DecodedMonoAudio decodeFileToMono(const QString& path, int targetRate) {
    if (path.isEmpty() || targetRate <= 0 || !QFileInfo::exists(path)) {
        return {};
    }
    return decodeWithBass(path, targetRate);
}

double probeFileDurationSeconds(const QString& path) {
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        return 0.0;
    }

    DecodeDeviceScope deviceScope;
    if (!deviceScope.isAvailable()) {
        return 0.0;
    }
    audio::BassRuntime::loadCodecs();

    QByteArray backingBytes;
    const ScopedBassStream stream =
        openMemoryDecodeStream(path, BASS_STREAM_DECODE | BASS_STREAM_PRESCAN, backingBytes);
    if (!stream) {
        return 0.0;
    }

    const QWORD byteLength = BASS_ChannelGetLength(stream.get(), BASS_POS_BYTE);
    if (byteLength == static_cast<QWORD>(-1)) {
        return 0.0;
    }

    const double seconds = BASS_ChannelBytes2Seconds(stream.get(), byteLength);
    return std::isfinite(seconds) && seconds > 0.0 ? seconds : 0.0;
}

std::shared_ptr<const AudioFileDecoder> bassAudioFileDecoder() {
    static const std::shared_ptr<const AudioFileDecoder> decoder = std::make_shared<BassAudioFileDecoder>();
    return decoder;
}

} // namespace miacode::audio_decode
