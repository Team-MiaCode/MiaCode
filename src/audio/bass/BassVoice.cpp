#include "audio/bass/BassVoice.h"

#include "audio/bass/BassDevice.h"
#include "audio/bass/BassRuntime.h"
#include "audio/MixFormat.h"

#include <QFile>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>

#include "bass.h"
#include "bassmix.h"

namespace miacode::audio {

std::shared_ptr<const AudioAsset> AudioAsset::load(const QString& path, bool normalize)
{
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
    if (!normalize) {
        return asset;
    }
    auto device = BassDevice::acquire(0, miacode::audio::kMixSampleRate, BASS_DEVICE_NOSPEAKER);
    const BassDeviceSelection selection(device);
    if (!selection.isSelected()) {
        return asset;
    }
    BassRuntime::loadCodecs();
    const HSTREAM decoder = BASS_StreamCreateFile(TRUE, asset->bytes.constData(), 0,
        static_cast<QWORD>(asset->bytes.size()), BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (!decoder) {
        return asset;
    }
    double peak = 0.0;
    const QWORD length = BASS_ChannelGetLength(decoder, BASS_POS_BYTE);
    QWORD previousPosition = static_cast<QWORD>(-1);
    for (;;) {
        const QWORD position = BASS_ChannelGetPosition(decoder, BASS_POS_BYTE);
        if (position == static_cast<QWORD>(-1) || position == previousPosition || position >= length) {
            break;
        }
        previousPosition = position;
        const DWORD level = BASS_ChannelGetLevel(decoder);
        if (level == static_cast<DWORD>(-1)) {
            break;
        }
        peak = std::max(peak, std::max(LOWORD(level), HIWORD(level)) / 32768.0);
    }
    BASS_StreamFree(decoder);
    asset->normalizationGain = std::min(4.0, 1.0 / std::max(peak, 1.0e-4));
    return asset;
}

bool BassVoice::checkResult(bool success)
{
    if (!success) {
        const int error = static_cast<int>(BASS_ErrorGetCode());
        lastErrorCode_.store(error != 0 ? error : BASS_ERROR_UNKNOWN, std::memory_order_release);
    }
    return success;
}

BassVoice::~BassVoice()
{
    close();
}

bool BassVoice::open(std::shared_ptr<const AudioAsset> asset, quint32 mixer, bool enableTempo)
{
    close();
    lastErrorCode_.store(0, std::memory_order_release);
    asset_ = std::move(asset);
    if (!asset_ || mixer == 0) {
        return false;
    }
    source_ = BASS_StreamCreateFile(TRUE, asset_->bytes.constData(), 0,
        static_cast<QWORD>(asset_->bytes.size()), BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (!source_) {
        return checkResult(false);
    }
    durationSeconds_ = BASS_ChannelBytes2Seconds(source_, BASS_ChannelGetLength(source_, BASS_POS_BYTE));
    tempoEnabled_ = enableTempo;
    if (tempoEnabled_) {
        const DWORD tempoStream = BassRuntime::createTempoStream(source_);
        if (!tempoStream) {
            checkResult(false);
            close();
            return false;
        }
        decoder_ = source_;
        source_ = tempoStream;
    }
    BASS_CHANNELINFO info{};
    if (!BASS_ChannelGetInfo(source_, &info)) {
        checkResult(false);
        close();
        return false;
    }
    resampler_ = BASS_Mixer_StreamCreate(info.freq, miacode::audio::kMixChannels,
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_POSEX);
    if (!resampler_ || !BASS_Mixer_StreamAddChannel(resampler_, source_, BASS_MIXER_CHAN_PAUSE)
        || !BASS_Mixer_StreamAddChannel(mixer, resampler_, 0)) {
        checkResult(false);
        close();
        return false;
    }
    setGain(baseGain_);
    return true;
}

void BassVoice::close()
{
    if (resampler_) {
        BASS_Mixer_ChannelRemove(resampler_);
        BASS_StreamFree(resampler_);
        resampler_ = 0;
    }
    if (source_) {
        BASS_StreamFree(source_);
        source_ = 0;
    }
    if (decoder_) {
        BASS_StreamFree(decoder_);
        decoder_ = 0;
    }
    asset_.reset();
    tempoEnabled_ = false;
    playbackRate_ = 1.0;
    durationSeconds_ = 0.0;
    eventGain_ = 1.0;
}

bool BassVoice::pause()
{
    return !source_
        || checkResult(BASS_Mixer_ChannelFlags(source_, BASS_MIXER_CHAN_PAUSE, BASS_MIXER_CHAN_PAUSE)
            != static_cast<DWORD>(-1));
}

bool BassVoice::play()
{
    return source_
        && checkResult(BASS_Mixer_ChannelFlags(source_, 0, BASS_MIXER_CHAN_PAUSE) != static_cast<DWORD>(-1));
}

bool BassVoice::seek(double sourceSeconds)
{
    if (!source_) {
        return false;
    }
    const double clamped =
        std::clamp(std::isfinite(sourceSeconds) ? sourceSeconds : 0.0, 0.0, durationSeconds_);
    return checkResult(
        BASS_Mixer_ChannelSetPosition(source_, BASS_ChannelSeconds2Bytes(source_, clamped), BASS_POS_BYTE)
        != FALSE);
}

bool BassVoice::trigger(double gain, double sourceSeconds)
{
    if (!source_) {
        return false;
    }
    eventGain_ = std::max(0.0, gain);
    setGain(baseGain_);
    return seek(sourceSeconds) && play();
}

bool BassVoice::setPlaybackRate(double rate)
{
    if (!source_ || !tempoEnabled_ || playbackRate_ == rate) {
        return true;
    }
    // SoundTouch attributes are changed only while the mixer source is paused.
    const DWORD sourceFlags = BASS_Mixer_ChannelFlags(source_, 0, 0);
    if (sourceFlags == static_cast<DWORD>(-1) || !(sourceFlags & BASS_MIXER_CHAN_PAUSE)) {
        return checkResult(false);
    }
    // BASS_ATTRIB_TEMPO uses a percentage relative to normal speed.
    if (!checkResult(
            BASS_ChannelSetAttribute(source_, 0x10000, static_cast<float>((rate - 1.0) * 100.0)) != FALSE)) {
        return false;
    }
    playbackRate_ = rate;
    return true;
}

void BassVoice::setGain(double gain)
{
    baseGain_ = std::max(0.0, gain);
    if (source_ && asset_) {
        BASS_ChannelSetAttribute(source_, BASS_ATTRIB_VOL,
            static_cast<float>(std::clamp(baseGain_ * eventGain_ * asset_->normalizationGain, 0.0, 2.0)));
    }
}

bool BassVoice::isPlaying() const
{
    return source_ && BASS_Mixer_ChannelIsActive(source_) == BASS_ACTIVE_PLAYING;
}

double BassVoice::sourceSeconds() const
{
    if (!source_) {
        return 0.0;
    }
    const QWORD position = BASS_Mixer_ChannelGetPosition(source_, BASS_POS_BYTE);
    if (position == static_cast<QWORD>(-1)) {
        lastErrorCode_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
        return std::numeric_limits<double>::quiet_NaN();
    }
    return BASS_ChannelBytes2Seconds(source_, position);
}

} // namespace miacode::audio
