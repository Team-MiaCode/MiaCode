#pragma once

#include "audio/decode/AudioFileDecoder.h"

#include <QString>
#include <QVector>

#include <memory>

namespace miacode::audio_decode {

DecodedMonoAudio decodeFileToMono(const QString& path, int targetRate);
double probeFileDurationSeconds(const QString& path);

// Returns the process-wide BASS implementation of AudioFileDecoder ("bass").
std::shared_ptr<const AudioFileDecoder> bassAudioFileDecoder();

} // namespace miacode::audio_decode
