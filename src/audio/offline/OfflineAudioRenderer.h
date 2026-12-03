#pragma once

#include <QString>
#include <QVector>

namespace miacode::audio {

struct AudioClip
{
    QString path;
    double mixStartSeconds = 0.0;
    double sourceStartSeconds = 0.0;
    double durationSeconds = 0.0;
    double gain = 1.0;
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    bool normalize = false;
    QString label;
};

struct OfflineMixPlan
{
    double durationSeconds = 0.0;
    QVector<AudioClip> clips;
};

// Offline BASS mixing owns a decode device and has no dependency on export or a live output.
class OfflineAudioRenderer final
{
public:
    bool renderToWav(const OfflineMixPlan& plan, const QString& path, QString* error = nullptr) const;
};

} // namespace miacode::audio
