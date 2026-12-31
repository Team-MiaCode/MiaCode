#include "audio/bass/BassDevice.h"
#include "audio/decode/AudioDecoder.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include <future>
#include <vector>

#include "bass.h"

namespace {

constexpr int kSourceSampleRate = 48000;
constexpr int kTargetSampleRate = 24000;
constexpr quint32 kSampleCount = 4800;

bool writeSawtoothMonoWav(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    QDataStream wav(&file);
    wav.setByteOrder(QDataStream::LittleEndian);

    const quint32 dataBytes = kSampleCount * sizeof(qint16);
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + dataBytes);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(kSourceSampleRate)
        << quint32(kSourceSampleRate * 2) << quint16(2) << quint16(16);
    wav.writeRawData("data", 4);
    wav << dataBytes;

    for (quint32 i = 0; i < kSampleCount; ++i) {
        wav << qint16((i % 64) * 64);
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);

    int failures = 0;
    const auto expect = [&](bool condition, const char* label) {
        out << (condition ? "[PASS] " : "[FAIL] ") << label << Qt::endl;
        if (!condition) {
            ++failures;
        }
    };

    QTemporaryDir temporary;
    const QString wavPath = temporary.filePath(QStringLiteral("decode.wav"));
    if (!writeSawtoothMonoWav(wavPath)) {
        return 1;
    }

    using miacode::audio::BassDevice;

    auto firstLease = BassDevice::acquire(0, kSourceSampleRate, BASS_DEVICE_NOSPEAKER);
    auto secondLease = BassDevice::acquire(0, kSourceSampleRate, BASS_DEVICE_NOSPEAKER);
    expect(firstLease.isAcquired() && secondLease.isAcquired(), "decode consumers share a concrete device");
    if (!secondLease.select()) {
        return 1;
    }

    const QByteArray encodedPath = QFile::encodeName(wavPath);
    const HSTREAM stream = BASS_StreamCreateFile(FALSE, encodedPath.constData(), 0, 0, BASS_STREAM_DECODE);
    expect(stream != 0, "independent decode stream opens");

    firstLease.release();
    expect(BASS_ChannelGetLength(stream, BASS_POS_BYTE) != static_cast<QWORD>(-1),
           "releasing the first consumer preserves the remaining stream");

    std::vector<std::future<bool>> workers;
    workers.reserve(4);
    for (int workerIndex = 0; workerIndex < 4; ++workerIndex) {
        workers.push_back(std::async(std::launch::async, [wavPath] {
            for (int iteration = 0; iteration < 8; ++iteration) {
                const auto audio = miacode::audio_decode::decodeFileToMono(wavPath, kTargetSampleRate);
                if (audio.sampleRate != kTargetSampleRate || audio.samples.size() != 2400) {
                    return false;
                }
            }
            return true;
        }));
    }

    bool allDecoded = true;
    for (auto& worker : workers) {
        allDecoded = worker.get() && allDecoded;
    }
    expect(allDecoded, "parallel waveform decoders retain independent streams");
    expect(BASS_ChannelGetLength(stream, BASS_POS_BYTE) != static_cast<QWORD>(-1),
           "parallel decoder teardown preserves the original consumer");

    BASS_StreamFree(stream);
    secondLease.release();

    auto outputLease = BassDevice::acquire(-1, kSourceSampleRate);
    if (outputLease.isAcquired() && outputLease.select()) {
        const DWORD outputIndex = BASS_GetDevice();
        const auto audio = miacode::audio_decode::decodeFileToMono(wavPath, kTargetSampleRate);
        expect(!audio.isEmpty() && BASS_GetDevice() == outputIndex,
               "waveform decoding restores the calling thread's output selection");
        expect(outputLease.select(), "output lease survives decoder teardown");
    } else {
        out << "[SKIP] no physical output device; decode isolation still exercised" << Qt::endl;
    }

    auto reacquiredLease = BassDevice::acquire(0, kSourceSampleRate, BASS_DEVICE_NOSPEAKER);
    expect(reacquiredLease.isAcquired(), "decode device can be reacquired after the last release");

    return failures == 0 ? 0 : 1;
}
