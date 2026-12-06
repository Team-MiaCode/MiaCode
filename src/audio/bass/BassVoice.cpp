#include "audio/bass/BassVoice.h"

#include "audio/MixFormat.h"
#include "audio/bass/BassDevice.h"
#include "audio/bass/BassRuntime.h"

#include <QFile>

#include <algorithm>
#include <cmath>
#include <limits>

#include "bass.h"
#include "bassmix.h"

namespace miacode::audio {
namespace {

constexpr DWORD kBassAttribTempo = 0x10000;
constexpr double kPeakLevelScale = 32768.0;
constexpr double kMaxNormalizationGain = 4.0;
constexpr double kNormalizationPeakFloor = 1.0e-4;
constexpr double kMaxVoiceGain = 2.0;

double computeNormalizationGain(const QByteArray& audioBytes) {
    auto decodeDevice = BassDevice::acquire(0, kMixSampleRate, BASS_DEVICE_NOSPEAKER);
    const BassDeviceSelection selection(decodeDevice);
    if (!selection.isSelected()) {
        return 1.0;
    }

    BassRuntime::loadCodecs();

    const HSTREAM decoder = BASS_StreamCreateFile(
        TRUE, audioBytes.constData(), 0, static_cast<QWORD>(audioBytes.size()),
        BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (decoder == 0) {
        return 1.0;
    }

    double peak = 0.0;
    const QWORD totalLength = BASS_ChannelGetLength(decoder, BASS_POS_BYTE);
    QWORD previousPosition = static_cast<QWORD>(-1);

    for (;;) {
        const QWORD position = BASS_ChannelGetPosition(decoder, BASS_POS_BYTE);
        if (position == static_cast<QWORD>(-1) || position == previousPosition || position >= totalLength) {
            break;
        }
        previousPosition = position;

        const DWORD level = BASS_ChannelGetLevel(decoder);
        if (level == static_cast<DWORD>(-1)) {
            break;
        }

        const double blockPeak = std::max(LOWORD(level), HIWORD(level)) / kPeakLevelScale;
        peak = std::max(peak, blockPeak);
    }

    BASS_StreamFree(decoder);
    return std::min(kMaxNormalizationGain, 1.0 / std::max(peak, kNormalizationPeakFloor));
}

} // namespace

// --- AudioAsset ---

std::shared_ptr<const AudioAsset> AudioAsset::load(const QString& path, bool normalize) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }

    auto asset = std::make_shared<AudioAsset>();
    asset->path = path;
    asset->bytes = file.readAll();
    if (asset->bytes.isEmpty() || file.error() != QFileDevice::NoError) {
        return {};
    }

    if (normalize) {
        asset->normalizationGain = computeNormalizationGain(asset->bytes);
    }
    return asset;
}

// --- BassVoice ---

BassVoice::~BassVoice() {
    close();
}

bool BassVoice::recordResult(bool success) {
    if (!success) {
        const int error = static_cast<int>(BASS_ErrorGetCode());
        lastErrorCode_.store(error != 0 ? error : BASS_ERROR_UNKNOWN, std::memory_order_release);
    }
    return success;
}

bool BassVoice::open(std::shared_ptr<const AudioAsset> asset, quint32 mixerHandle, bool enableTempo) {
    close();
    lastErrorCode_.store(0, std::memory_order_release);

    asset_ = std::move(asset);
    if (!asset_ || mixerHandle == 0) {
        return false;
    }

    const DWORD deviceIndex = BASS_ChannelGetDevice(mixerHandle);
    if (deviceIndex == static_cast<DWORD>(-1)) {
        return recordResult(false);
    }
    // Decode streams are freed with their device, so keep the whole voice on its master's device.
    const BassDeviceSelection selection(static_cast<int>(deviceIndex));
    if (!selection.isSelected()) {
        return recordResult(false);
    }

    const auto failOpen = [this]() {
        recordResult(false);
        close();
        return false;
    };

    // 1. Open in-memory decode stream.
    source_ = BASS_StreamCreateFile(
        TRUE, asset_->bytes.constData(), 0, static_cast<QWORD>(asset_->bytes.size()),
        BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (source_ == 0) {
        return recordResult(false);
    }
    durationSeconds_ = BASS_ChannelBytes2Seconds(source_, BASS_ChannelGetLength(source_, BASS_POS_BYTE));

    // 2. Optionally wrap in a BASS_FX tempo stream for pitch-preserving rate changes.
    tempoEnabled_ = enableTempo;
    if (tempoEnabled_) {
        const DWORD tempoStream = BassRuntime::createTempoStream(source_);
        if (tempoStream == 0) {
            return failOpen();
        }
        decoder_ = source_;
        source_ = tempoStream;
    }

    // 3. Create a per-voice resampler mixer at the source sample rate and attach to the master mixer.
    BASS_CHANNELINFO info{};
    if (!BASS_ChannelGetInfo(source_, &info)) {
        return failOpen();
    }

    resampler_ = BASS_Mixer_StreamCreate(
        info.freq, kMixChannels,
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_POSEX);
    const bool attached = resampler_ != 0
        && BASS_Mixer_StreamAddChannel(resampler_, source_, BASS_MIXER_CHAN_PAUSE)
        && BASS_Mixer_StreamAddChannel(mixerHandle, resampler_, 0);
    if (!attached) {
        return failOpen();
    }

    setGain(baseGain_);
    return true;
}

void BassVoice::close() {
    if (resampler_ != 0) {
        BASS_Mixer_ChannelRemove(resampler_);
        BASS_StreamFree(resampler_);
        resampler_ = 0;
    }
    if (source_ != 0) {
        BASS_StreamFree(source_);
        source_ = 0;
    }
    if (decoder_ != 0) {
        BASS_StreamFree(decoder_);
        decoder_ = 0;
    }

    asset_.reset();
    tempoEnabled_ = false;
    playbackRate_ = 1.0;
    durationSeconds_ = 0.0;
    eventGain_ = 1.0;
}

bool BassVoice::pause() {
    if (source_ == 0) {
        return true;
    }
    const DWORD flags = BASS_Mixer_ChannelFlags(source_, BASS_MIXER_CHAN_PAUSE, BASS_MIXER_CHAN_PAUSE);
    return recordResult(flags != static_cast<DWORD>(-1));
}

bool BassVoice::play() {
    if (source_ == 0) {
        return false;
    }
    const DWORD flags = BASS_Mixer_ChannelFlags(source_, 0, BASS_MIXER_CHAN_PAUSE);
    return recordResult(flags != static_cast<DWORD>(-1));
}

bool BassVoice::seek(double sourceSeconds) {
    if (source_ == 0) {
        return false;
    }

    const double clampedSeconds =
        std::clamp(std::isfinite(sourceSeconds) ? sourceSeconds : 0.0, 0.0, durationSeconds_);
    const QWORD bytePosition = BASS_ChannelSeconds2Bytes(source_, clampedSeconds);
    return recordResult(BASS_Mixer_ChannelSetPosition(source_, bytePosition, BASS_POS_BYTE) != FALSE);
}

bool BassVoice::trigger(double gain, double sourceSeconds) {
    if (source_ == 0) {
        return false;
    }

    eventGain_ = std::max(0.0, gain);
    setGain(baseGain_);
    return seek(sourceSeconds) && play();
}

bool BassVoice::setPlaybackRate(double rate) {
    if (source_ == 0 || !tempoEnabled_ || playbackRate_ == rate) {
        return true;
    }

    // SoundTouch tempo attributes may only be updated while the mixer source is paused.
    const DWORD sourceFlags = BASS_Mixer_ChannelFlags(source_, 0, 0);
    if (sourceFlags == static_cast<DWORD>(-1) || !(sourceFlags & BASS_MIXER_CHAN_PAUSE)) {
        return recordResult(false);
    }

    // BASS_ATTRIB_TEMPO expects percentage offset relative to 1.0x speed.
    const float tempoPercent = static_cast<float>((rate - 1.0) * 100.0);
    if (!recordResult(BASS_ChannelSetAttribute(source_, kBassAttribTempo, tempoPercent) != FALSE)) {
        return false;
    }

    playbackRate_ = rate;
    return true;
}

void BassVoice::setGain(double gain) {
    baseGain_ = std::max(0.0, gain);
    if (source_ == 0 || !asset_) {
        return;
    }

    const double effectiveGain = std::clamp(baseGain_ * eventGain_ * asset_->normalizationGain, 0.0, kMaxVoiceGain);
    BASS_ChannelSetAttribute(source_, BASS_ATTRIB_VOL, static_cast<float>(effectiveGain));
}

bool BassVoice::isPlaying() const {
    return source_ != 0 && BASS_Mixer_ChannelIsActive(source_) == BASS_ACTIVE_PLAYING;
}

double BassVoice::sourceSeconds() const {
    if (source_ == 0) {
        return 0.0;
    }

    const QWORD position = BASS_Mixer_ChannelGetPosition(source_, BASS_POS_BYTE);
    if (position == static_cast<QWORD>(-1)) {
        lastErrorCode_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
        return std::numeric_limits<double>::quiet_NaN();
    }
    return BASS_ChannelBytes2Seconds(source_, position);
}

double BassVoice::decodeSourceSeconds() const {
    if (source_ == 0) {
        return 0.0;
    }

    // delay=0 reads the unbuffered mixer decode cursor without subtracting output latency.
    const QWORD position = BASS_Mixer_ChannelGetPositionEx(source_, BASS_POS_BYTE, 0);
    if (position == static_cast<QWORD>(-1)) {
        lastErrorCode_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
        return std::numeric_limits<double>::quiet_NaN();
    }
    return BASS_ChannelBytes2Seconds(source_, position);
}

} // namespace miacode::audio
