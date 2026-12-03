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
    double peakAmplitude = 0.0;
    const QWORD totalSourceBytes = BASS_ChannelGetLength(decoder, BASS_POS_BYTE);
    QWORD previousSourceBytePosition = static_cast<QWORD>(-1);
    for (;;) {
        const QWORD sourceBytePosition = BASS_ChannelGetPosition(decoder, BASS_POS_BYTE);
        if (sourceBytePosition == static_cast<QWORD>(-1) || sourceBytePosition == previousSourceBytePosition
            || sourceBytePosition >= totalSourceBytes) {
            break;
        }
        previousSourceBytePosition = sourceBytePosition;
        const DWORD packedLevel = BASS_ChannelGetLevel(decoder);
        if (packedLevel == static_cast<DWORD>(-1)) {
            break;
        }
        peakAmplitude = std::max(peakAmplitude, std::max(LOWORD(packedLevel), HIWORD(packedLevel)) / 32768.0);
    }
    BASS_StreamFree(decoder);
    asset->normalizationGain = std::min(4.0, 1.0 / std::max(peakAmplitude, 1.0e-4));
    return asset;
}

bool BassVoice::recordOperationResult(bool success)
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

bool BassVoice::open(std::shared_ptr<const AudioAsset> asset, quint32 masterMixerHandle, bool enableTempo)
{
    close();
    lastErrorCode_.store(0, std::memory_order_release);
    asset_ = std::move(asset);
    if (!asset_ || masterMixerHandle == 0) {
        return false;
    }
    sourceStream_ = BASS_StreamCreateFile(TRUE, asset_->bytes.constData(), 0,
        static_cast<QWORD>(asset_->bytes.size()), BASS_STREAM_DECODE | BASS_STREAM_PRESCAN);
    if (!sourceStream_) {
        return recordOperationResult(false);
    }
    durationSeconds_ =
        BASS_ChannelBytes2Seconds(sourceStream_, BASS_ChannelGetLength(sourceStream_, BASS_POS_BYTE));
    tempoEnabled_ = enableTempo;
    if (tempoEnabled_) {
        const DWORD tempoStream = BassRuntime::createTempoStream(sourceStream_);
        if (!tempoStream) {
            recordOperationResult(false);
            close();
            return false;
        }
        decoderStream_ = sourceStream_;
        sourceStream_ = tempoStream;
    }
    BASS_CHANNELINFO sourceInfo{};
    if (!BASS_ChannelGetInfo(sourceStream_, &sourceInfo)) {
        recordOperationResult(false);
        close();
        return false;
    }
    resamplerMixer_ = BASS_Mixer_StreamCreate(sourceInfo.freq, miacode::audio::kMixChannels,
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP | BASS_MIXER_POSEX);
    if (!resamplerMixer_
        || !BASS_Mixer_StreamAddChannel(resamplerMixer_, sourceStream_, BASS_MIXER_CHAN_PAUSE)
        || !BASS_Mixer_StreamAddChannel(masterMixerHandle, resamplerMixer_, 0)) {
        recordOperationResult(false);
        close();
        return false;
    }
    setGain(baseGain_);
    return true;
}

void BassVoice::close()
{
    if (resamplerMixer_) {
        BASS_Mixer_ChannelRemove(resamplerMixer_);
        BASS_StreamFree(resamplerMixer_);
        resamplerMixer_ = 0;
    }
    if (sourceStream_) {
        BASS_StreamFree(sourceStream_);
        sourceStream_ = 0;
    }
    if (decoderStream_) {
        BASS_StreamFree(decoderStream_);
        decoderStream_ = 0;
    }
    asset_.reset();
    tempoEnabled_ = false;
    playbackRate_ = 1.0;
    durationSeconds_ = 0.0;
    eventGain_ = 1.0;
}

bool BassVoice::pause()
{
    return !sourceStream_
        || recordOperationResult(
            BASS_Mixer_ChannelFlags(sourceStream_, BASS_MIXER_CHAN_PAUSE, BASS_MIXER_CHAN_PAUSE)
            != static_cast<DWORD>(-1));
}

bool BassVoice::play()
{
    return sourceStream_
        && recordOperationResult(
            BASS_Mixer_ChannelFlags(sourceStream_, 0, BASS_MIXER_CHAN_PAUSE) != static_cast<DWORD>(-1));
}

bool BassVoice::seek(double sourceSeconds)
{
    if (!sourceStream_) {
        return false;
    }
    const double clampedSourceSeconds =
        std::clamp(std::isfinite(sourceSeconds) ? sourceSeconds : 0.0, 0.0, durationSeconds_);
    return recordOperationResult(
        BASS_Mixer_ChannelSetPosition(
            sourceStream_, BASS_ChannelSeconds2Bytes(sourceStream_, clampedSourceSeconds), BASS_POS_BYTE)
        != FALSE);
}

bool BassVoice::trigger(double gain, double sourceSeconds)
{
    if (!sourceStream_) {
        return false;
    }
    eventGain_ = std::max(0.0, gain);
    setGain(baseGain_);
    return seek(sourceSeconds) && play();
}

bool BassVoice::setPlaybackRate(double playbackRate)
{
    if (!sourceStream_ || !tempoEnabled_ || playbackRate_ == playbackRate) {
        return true;
    }
    // SoundTouch attributes are changed only while the mixer source is paused.
    const DWORD sourceFlags = BASS_Mixer_ChannelFlags(sourceStream_, 0, 0);
    if (sourceFlags == static_cast<DWORD>(-1) || !(sourceFlags & BASS_MIXER_CHAN_PAUSE)) {
        return recordOperationResult(false);
    }
    // BASS_ATTRIB_TEMPO uses a percentage relative to normal speed.
    if (!recordOperationResult(
            BASS_ChannelSetAttribute(sourceStream_, 0x10000, static_cast<float>((playbackRate - 1.0) * 100.0))
            != FALSE)) {
        return false;
    }
    playbackRate_ = playbackRate;
    return true;
}

void BassVoice::setGain(double gain)
{
    baseGain_ = std::max(0.0, gain);
    if (sourceStream_ && asset_) {
        BASS_ChannelSetAttribute(sourceStream_, BASS_ATTRIB_VOL,
            static_cast<float>(std::clamp(baseGain_ * eventGain_ * asset_->normalizationGain, 0.0, 2.0)));
    }
}

bool BassVoice::isPlaying() const
{
    return sourceStream_ && BASS_Mixer_ChannelIsActive(sourceStream_) == BASS_ACTIVE_PLAYING;
}

double BassVoice::sourceSeconds() const
{
    if (!sourceStream_) {
        return 0.0;
    }
    const QWORD sourceBytePosition = BASS_Mixer_ChannelGetPosition(sourceStream_, BASS_POS_BYTE);
    if (sourceBytePosition == static_cast<QWORD>(-1)) {
        lastErrorCode_.store(static_cast<int>(BASS_ErrorGetCode()), std::memory_order_release);
        return std::numeric_limits<double>::quiet_NaN();
    }
    return BASS_ChannelBytes2Seconds(sourceStream_, sourceBytePosition);
}

} // namespace miacode::audio
