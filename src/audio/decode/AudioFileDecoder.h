#pragma once

#include <QString>
#include <QVector>

namespace miacode::audio_decode {

struct DecodedMonoAudio {
    QVector<float> samples;
    int sampleRate = 0;
    double durationSeconds = 0.0;

    bool isEmpty() const { return samples.isEmpty() || sampleRate <= 0; }
};

// Abstract interface for decoding audio files to mono float samples.
// Host code injects the concrete backend (BASS on desktop) into consumers like WaveformCache.
class AudioFileDecoder {
public:
    virtual ~AudioFileDecoder() = default;

    // Short label written to diagnostics (for example "bass").
    virtual QString decoderName() const = 0;
    virtual DecodedMonoAudio decodeFileToMono(const QString& path, int targetSampleRate) const = 0;

protected:
    AudioFileDecoder() = default;
    AudioFileDecoder(const AudioFileDecoder&) = default;
    AudioFileDecoder& operator=(const AudioFileDecoder&) = default;
};

} // namespace miacode::audio_decode
