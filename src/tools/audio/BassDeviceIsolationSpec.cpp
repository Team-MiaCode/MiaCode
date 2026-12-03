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

int main(int argc, char** argv)
{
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
    const QString path = temporary.filePath(QStringLiteral("decode.wav"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return 1;
    }
    QDataStream wav(&file);
    wav.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 sampleCount = 4800;
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + sampleCount * 2);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(48000) << quint32(96000) << quint16(2)
        << quint16(16);
    wav.writeRawData("data", 4);
    wav << quint32(sampleCount * 2);
    for (quint32 i = 0; i < sampleCount; ++i) {
        wav << qint16((i % 64) * 64);
    }
    file.close();

    using miacode::audio::BassDevice;
    auto first = BassDevice::acquire(0, 48000, BASS_DEVICE_NOSPEAKER);
    auto second = BassDevice::acquire(0, 48000, BASS_DEVICE_NOSPEAKER);
    expect(first.isAcquired() && second.isAcquired(), "decode consumers share a concrete device");
    if (!second.select()) {
        return 1;
    }
    const QByteArray encodedPath = QFile::encodeName(path);
    const HSTREAM stream = BASS_StreamCreateFile(FALSE, encodedPath.constData(), 0, 0, BASS_STREAM_DECODE);
    expect(stream != 0, "independent decode stream opens");
    first.release();
    expect(BASS_ChannelGetLength(stream, BASS_POS_BYTE) != static_cast<QWORD>(-1),
        "releasing the first consumer preserves the remaining stream");

    std::vector<std::future<bool>> decoders;
    for (int index = 0; index < 4; ++index) {
        decoders.push_back(std::async(std::launch::async, [path] {
            for (int iteration = 0; iteration < 8; ++iteration) {
                const auto audio = miacode::audio_decode::decodeFileToMono(path, 24000);
                if (audio.sampleRate != 24000 || audio.samples.size() != 2400) {
                    return false;
                }
            }
            return true;
        }));
    }
    bool decoded = true;
    for (auto& decoder : decoders) {
        decoded = decoder.get() && decoded;
    }
    expect(decoded, "parallel waveform decoders retain independent streams");
    expect(BASS_ChannelGetLength(stream, BASS_POS_BYTE) != static_cast<QWORD>(-1),
        "parallel decoder teardown preserves the original consumer");
    BASS_StreamFree(stream);
    second.release();

    auto output = BassDevice::acquire(-1, 48000);
    if (output.isAcquired() && output.select()) {
        const DWORD outputIndex = BASS_GetDevice();
        const auto audio = miacode::audio_decode::decodeFileToMono(path, 24000);
        expect(!audio.isEmpty() && BASS_GetDevice() == outputIndex,
            "waveform decoding restores the calling thread's output selection");
        expect(output.select(), "output lease survives decoder teardown");
    } else {
        out << "[SKIP] no physical output device; decode isolation still exercised" << Qt::endl;
    }
    auto retried = BassDevice::acquire(0, 48000, BASS_DEVICE_NOSPEAKER);
    expect(retried.isAcquired(), "decode device can be reacquired after the last release");
    return failures == 0 ? 0 : 1;
}
