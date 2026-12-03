#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include <memory>
#include <atomic>

namespace miacode::audio {

struct AudioAsset
{
    QString path;
    QByteArray bytes;
    double normalizationGain = 1.0;
    static std::shared_ptr<const AudioAsset> load(const QString& path, bool normalize);
};

// One source and its rate-preserving resampler, attached to a concrete mixer.
class BassVoice final
{
public:
    BassVoice() = default;
    ~BassVoice();
    BassVoice(const BassVoice&) = delete;
    BassVoice& operator=(const BassVoice&) = delete;

    bool open(std::shared_ptr<const AudioAsset> asset, quint32 masterMixerHandle, bool enableTempo);
    void close();

    bool isOpen() const
    {
        return sourceStream_ != 0;
    }

    bool pause();
    bool play();
    bool seek(double sourceSeconds);
    bool trigger(double gain, double sourceSeconds = 0.0);
    bool setPlaybackRate(double playbackRate);
    void setGain(double gain);
    bool isPlaying() const;
    double sourceSeconds() const;

    double durationSeconds() const
    {
        return durationSeconds_;
    }

    quint32 sourceHandle() const
    {
        return sourceStream_;
    }

    int errorCode() const
    {
        return lastErrorCode_.load(std::memory_order_acquire);
    }

private:
    bool recordOperationResult(bool success);
    mutable std::atomic_int lastErrorCode_{0};
    std::shared_ptr<const AudioAsset> asset_;
    quint32 sourceStream_ = 0;
    quint32 decoderStream_ = 0;
    quint32 resamplerMixer_ = 0;
    bool tempoEnabled_ = false;
    double playbackRate_ = 1.0;
    double durationSeconds_ = 0.0;
    double baseGain_ = 1.0;
    double eventGain_ = 1.0;
};

} // namespace miacode::audio
