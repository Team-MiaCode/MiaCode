#pragma once

#include <QString>
#include <QVector>

namespace miacode::audio {

enum class PastEndPolicy {
    Skip,
    Fail,
};

struct AudioClip {
    QString path;
    double mixStartSeconds = 0.0;
    double sourceStartSeconds = 0.0;
    double durationSeconds = 0.0;
    double gain = 1.0;
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    bool normalize = false;
    QString label;
    PastEndPolicy pastEndPolicy = PastEndPolicy::Skip;
};

struct OfflineMixPlan {
    double durationSeconds = 0.0;
    QVector<AudioClip> clips;
};

// Renders an OfflineMixPlan into a 16-bit PCM WAV using an isolated BASS decode device.
class OfflineAudioRenderer final {
public:
    bool renderToWav(const OfflineMixPlan& plan, const QString& outputPath, QString* error = nullptr) const;
};

} // namespace miacode::audio
