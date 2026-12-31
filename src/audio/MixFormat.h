#pragma once

namespace miacode::audio {

inline constexpr int kMixSampleRate = 48000;
inline constexpr int kMixChannels = 2;
inline constexpr int kMixFrameBytes = kMixChannels * static_cast<int>(sizeof(float));

} // namespace miacode::audio
