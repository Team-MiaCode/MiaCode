#pragma once

#include <memory>

#include <QString>
#include <QVector>

#include "audio/decode/AudioFileDecoder.h"

namespace miacode::audio_decode {

DecodedMonoAudio decodeFileToMono(const QString& filePath, int targetSampleRate);
double probeFileDurationSeconds(const QString& filePath);

// decodeFileToMono() behind the AudioFileDecoder interface ("bass").
std::shared_ptr<const AudioFileDecoder> bassAudioFileDecoder();

} // namespace miacode::audio_decode
