#include "audio/decode/AudioDecoder.h"

#include <algorithm>
#include <climits>
#include <cmath>

#include <QFile>
#include <QFileInfo>
#include <QtMath>

#include "audio/bass/BassDevice.h"
#include "audio/bass/BassRuntime.h"

#include "bass.h"

namespace miacode::audio_decode {

namespace {

class DecodeDeviceScope
{
public:
    DecodeDeviceScope()
        : device_(miacode::audio::BassDevice::acquire(0, 48000, BASS_DEVICE_NOSPEAKER)), selection_(device_)
    {
    }

    bool isAvailable() const
    {
        return device_.isAcquired() && selection_.isSelected();
    }

private:
    miacode::audio::BassDevice device_;
    miacode::audio::BassDeviceSelection selection_;
};

QVector<float> resampleLinear(const QVector<float>& sourceSamples, int sourceSampleRate, int targetSampleRate)
{
    if (sourceSamples.isEmpty() || sourceSampleRate <= 0 || targetSampleRate <= 0) {
        return {};
    }
    if (sourceSampleRate == targetSampleRate) {
        return sourceSamples;
    }

    const qint64 targetSampleCount64 =
        qRound64(static_cast<double>(sourceSamples.size()) * targetSampleRate / sourceSampleRate);
    const int targetSampleCount = static_cast<int>(
        qBound<qint64>(static_cast<qint64>(1), targetSampleCount64, static_cast<qint64>(INT_MAX)));
    QVector<float> result(targetSampleCount, 0.0f);
    const double sourceFramesPerTargetFrame = static_cast<double>(sourceSampleRate) / targetSampleRate;
    for (int targetIndex = 0; targetIndex < targetSampleCount; ++targetIndex) {
        const double sourcePosition = qMin(static_cast<double>(sourceSamples.size() - 1),
            static_cast<double>(targetIndex) * sourceFramesPerTargetFrame);
        const int leftSampleIndex = static_cast<int>(sourcePosition);
        const int rightSampleIndex = qMin(leftSampleIndex + 1, sourceSamples.size() - 1);
        const double interpolationFraction = sourcePosition - leftSampleIndex;
        result[targetIndex] =
            static_cast<float>(sourceSamples.at(leftSampleIndex) * (1.0 - interpolationFraction)
                + sourceSamples.at(rightSampleIndex) * interpolationFraction);
    }
    return result;
}

DecodedMonoAudio decodeWithBass(const QString& filePath, int targetSampleRate)
{
    DecodedMonoAudio decoded;
    DecodeDeviceScope decodeDevice;
    if (!decodeDevice.isAvailable()) {
        return decoded;
    }
    miacode::audio::BassRuntime::loadCodecs();
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return decoded;
    }
    const QByteArray bytes = file.readAll();
    if (bytes.isEmpty()) {
        return decoded;
    }

    const HSTREAM decodeStreamHandle = BASS_StreamCreateFile(BASS_FILE_MEM, bytes.constData(), 0,
        static_cast<QWORD>(bytes.size()), BASS_STREAM_DECODE | BASS_STREAM_PRESCAN | BASS_SAMPLE_FLOAT);
    if (decodeStreamHandle == 0) {
        return decoded;
    }

    BASS_CHANNELINFO streamInfo{};
    if (!BASS_ChannelGetInfo(decodeStreamHandle, &streamInfo) || streamInfo.chans == 0
        || streamInfo.freq == 0) {
        BASS_StreamFree(decodeStreamHandle);
        return decoded;
    }
    const int channelCount = qBound(1, static_cast<int>(streamInfo.chans), 8);
    const int sourceSampleRate = static_cast<int>(streamInfo.freq);

    constexpr int kFramesPerChunk = 4096;
    QVector<float> interleavedSamples(kFramesPerChunk * channelCount, 0.0f);
    QVector<float> monoSamples;
    while (true) {
        const DWORD requestedBytes = static_cast<DWORD>(interleavedSamples.size() * sizeof(float));
        const DWORD bytesRead = BASS_ChannelGetData(
            decodeStreamHandle, interleavedSamples.data(), requestedBytes | BASS_DATA_FLOAT);
        if (bytesRead == static_cast<DWORD>(-1) || bytesRead == 0) {
            break;
        }
        const int framesRead = static_cast<int>(bytesRead / sizeof(float)) / channelCount;
        if (framesRead <= 0) {
            break;
        }
        const int previousSampleCount = monoSamples.size();
        monoSamples.resize(previousSampleCount + framesRead);
        for (int frame = 0; frame < framesRead; ++frame) {
            double sum = 0.0;
            for (int channel = 0; channel < channelCount; ++channel) {
                sum += interleavedSamples.at(frame * channelCount + channel);
            }
            monoSamples[previousSampleCount + frame] = static_cast<float>(sum / channelCount);
        }
    }
    BASS_StreamFree(decodeStreamHandle);
    if (monoSamples.isEmpty()) {
        return decoded;
    }

    decoded.samples = resampleLinear(monoSamples, sourceSampleRate, targetSampleRate);
    decoded.sampleRate = targetSampleRate;
    decoded.durationSeconds = static_cast<double>(decoded.samples.size()) / targetSampleRate;
    return decoded;
}

} // namespace

DecodedMonoAudio decodeFileToMono(const QString& filePath, int targetSampleRate)
{
    if (filePath.isEmpty() || targetSampleRate <= 0 || !QFileInfo::exists(filePath)) {
        return {};
    }
    return decodeWithBass(filePath, targetSampleRate);
}

double probeFileDurationSeconds(const QString& filePath)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return 0.0;
    }
    DecodeDeviceScope decodeDevice;
    if (!decodeDevice.isAvailable()) {
        return 0.0;
    }
    miacode::audio::BassRuntime::loadCodecs();
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return 0.0;
    }
    const QByteArray bytes = file.readAll();
    if (bytes.isEmpty()) {
        return 0.0;
    }
    const HSTREAM decodeStreamHandle = BASS_StreamCreateFile(BASS_FILE_MEM, bytes.constData(), 0,
        static_cast<QWORD>(bytes.size()), BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (decodeStreamHandle == 0) {
        return 0.0;
    }
    const QWORD length = BASS_ChannelGetLength(decodeStreamHandle, BASS_POS_BYTE);
    const double seconds =
        length == static_cast<QWORD>(-1) ? 0.0 : BASS_ChannelBytes2Seconds(decodeStreamHandle, length);
    BASS_StreamFree(decodeStreamHandle);
    return qIsFinite(seconds) && seconds > 0.0 ? seconds : 0.0;
}

namespace {

class BassAudioFileDecoder final : public AudioFileDecoder
{
public:
    QString decoderName() const override
    {
        return QStringLiteral("bass");
    }

    DecodedMonoAudio decodeFileToMono(const QString& filePath, int targetSampleRate) const override
    {
        return miacode::audio_decode::decodeFileToMono(filePath, targetSampleRate);
    }
};

} // namespace

std::shared_ptr<const AudioFileDecoder> bassAudioFileDecoder()
{
    static const std::shared_ptr<const AudioFileDecoder> decoder = std::make_shared<BassAudioFileDecoder>();
    return decoder;
}

} // namespace miacode::audio_decode
