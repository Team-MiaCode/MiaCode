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

    bool open(std::shared_ptr<const AudioAsset> asset, quint32 mixer, bool tempo);
    void close();

    bool valid() const
    {
        return source_ != 0;
    }

    bool pause();
    bool play();
    bool seek(double sourceSeconds);
    bool trigger(double gain, double sourceSeconds = 0.0);
    bool setPlaybackRate(double rate);
    void setGain(double gain);
    bool running() const;
    double sourceSeconds() const;

    double durationSeconds() const
    {
        return durationSeconds_;
    }

    quint32 source() const
    {
        return source_;
    }

    int errorCode() const
    {
        return lastError_.load(std::memory_order_acquire);
    }

private:
    bool checked(bool success);
    mutable std::atomic_int lastError_{0};
    std::shared_ptr<const AudioAsset> asset_;
    quint32 source_ = 0;
    quint32 decoder_ = 0;
    quint32 resampler_ = 0;
    bool tempo_ = false;
    double playbackRate_ = 1.0;
    double durationSeconds_ = 0.0;
    double baseGain_ = 1.0;
    double eventGain_ = 1.0;
};

} // namespace miacode::audio
