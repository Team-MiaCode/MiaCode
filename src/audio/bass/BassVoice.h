#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include <atomic>
#include <memory>

namespace miacode::audio {

struct AudioAsset {
    QString path;
    QByteArray bytes;
    double normalizationGain = 1.0;

    static std::shared_ptr<const AudioAsset> load(const QString& path, bool normalize);
};

// One audio source and its rate-preserving resampler attached to a concrete BassMixer.
class BassVoice final {
public:
    BassVoice() = default;
    ~BassVoice();

    BassVoice(const BassVoice&) = delete;
    BassVoice& operator=(const BassVoice&) = delete;

    // --- Lifecycle ---

    bool open(std::shared_ptr<const AudioAsset> asset, quint32 mixerHandle, bool enableTempo);
    void close();
    bool isOpen() const { return source_ != 0; }

    // --- Transport & parameters ---

    bool pause();
    bool play();
    bool seek(double sourceSeconds);
    bool trigger(double gain, double sourceSeconds = 0.0);
    bool setPlaybackRate(double rate);
    void setGain(double gain);

    // --- Queries ---

    bool isPlaying() const;
    double sourceSeconds() const;
    double decodeSourceSeconds() const;
    double durationSeconds() const { return durationSeconds_; }
    quint32 sourceHandle() const { return source_; }
    int errorCode() const { return lastErrorCode_.load(std::memory_order_acquire); }

private:
    bool recordResult(bool success);

    mutable std::atomic_int lastErrorCode_{0};
    std::shared_ptr<const AudioAsset> asset_;
    quint32 source_ = 0;
    quint32 decoder_ = 0;
    quint32 resampler_ = 0;
    bool tempoEnabled_ = false;
    double playbackRate_ = 1.0;
    double durationSeconds_ = 0.0;
    double baseGain_ = 1.0;
    double eventGain_ = 1.0;
};

} // namespace miacode::audio
