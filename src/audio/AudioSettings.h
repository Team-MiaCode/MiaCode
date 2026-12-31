#pragma once

#include "core/scene/PreviewSfxAssets.h"
#include "core/scene/PreviewSfxSemantics.h"

#include <QJsonObject>
#include <QString>
#include <QtGlobal>

struct AudioSettings {
    // Master and music levels.
    double globalVolume = 0.30;
    double globalRestoreVolume = 0.30;
    double trackVolume = 1.0;
    double trackRestoreVolume = 1.0;

    // Note SFX channel levels.
    double answerVolume = 0.80;
    double answerRestoreVolume = 0.80;
    double tapVolume = 0.30;
    double tapRestoreVolume = 0.30;
    double exVolume = 0.30;
    double exRestoreVolume = 0.30;
    double breakVolume = 0.30;
    double breakRestoreVolume = 0.30;
    double breakSlideVolume = 0.30;
    double breakSlideRestoreVolume = 0.30;
    double slideVolume = 0.30;
    double slideRestoreVolume = 0.30;
    double touchVolume = 0.30;
    double touchRestoreVolume = 0.30;
    double touchHoldVolume = 0.30;
    double touchHoldRestoreVolume = 0.30;
    double fireworkVolume = 0.30;
    double fireworkRestoreVolume = 0.30;

    // Opening jingle ("track_start"); excluded from allNonTrackMuted() but scaled by globalVolume.
    double introVolume = 1.0;
    double introRestoreVolume = 1.0;

    // Feature toggles.
    bool breakSlideTailCheerMuted = false;
    bool mineSfxEnabled = true;

    // --- Normalization ---

    static double clamp(double value);
    static double clampGlobal(double value);
    void normalize();

    // --- Percentage accessors ---

    int globalPercent() const;
    int trackPercent() const;
    int answerPercent() const;
    int tapPercent() const;
    int exPercent() const;
    int breakPercent() const;
    int breakSlidePercent() const;
    int slidePercent() const;
    int touchPercent() const;
    int touchHoldPercent() const;
    int fireworkPercent() const;
    int introPercent() const;

    void setGlobalPercent(int value);
    void setTrackPercent(int value);
    void setAnswerPercent(int value);
    void setTapPercent(int value);
    void setExPercent(int value);
    void setBreakPercent(int value);
    void setBreakSlidePercent(int value);
    void setSlidePercent(int value);
    void setTouchPercent(int value);
    void setTouchHoldPercent(int value);
    void setFireworkPercent(int value);
    void setIntroPercent(int value);

    // --- Mute state and toggles ---

    bool globalMuted() const;
    bool trackMuted() const;
    bool answerMuted() const;
    bool tapMuted() const;
    bool exMuted() const;
    bool breakMuted() const;
    bool breakSlideMuted() const;
    bool slideMuted() const;
    bool touchMuted() const;
    bool touchHoldMuted() const;
    bool fireworkMuted() const;
    bool introMuted() const;
    bool allNonTrackMuted() const;

    void toggleGlobalMuted();
    void toggleTrackMuted();
    void toggleAnswerMuted();
    void toggleTapMuted();
    void toggleExMuted();
    void toggleBreakMuted();
    void toggleBreakSlideMuted();
    void toggleSlideMuted();
    void toggleTouchMuted();
    void toggleTouchHoldMuted();
    void toggleFireworkMuted();
    void toggleIntroMuted();
    void toggleAllNonTrackMuted();

    // --- Serialization ---

    QJsonObject toJson() const;
    static AudioSettings fromJson(const QJsonObject& object);
};

inline double previewSfxVolumeForKind(const AudioSettings& settings, const QString& kind) {
    const double globalScale = AudioSettings::clampGlobal(settings.globalVolume);
    const QString normalizedKind = previewSfxNormalizedKind(kind);

    if (normalizedKind == "answer" || normalizedKind == "clock") {
        return settings.answerVolume * globalScale;
    }
    if (normalizedKind == "judge") {
        return settings.tapVolume * globalScale;
    }
    if (normalizedKind == "judge_break" || normalizedKind == "break_touch" || normalizedKind == "break") {
        return settings.breakVolume * globalScale;
    }
    if (normalizedKind == "break_slide" || normalizedKind == "break_slide_start"
        || normalizedKind == "break_slide_finish" || normalizedKind == "break_slide_tail_break"
        || normalizedKind == "judge_break_slide") {
        return settings.breakSlideVolume * globalScale;
    }
    if (normalizedKind == "slide") {
        return settings.slideVolume * globalScale;
    }
    if (normalizedKind == "ex") {
        return settings.exVolume * globalScale;
    }
    if (normalizedKind == "touch") {
        return settings.touchVolume * globalScale;
    }
    if (normalizedKind == "touchhold") {
        return settings.touchHoldVolume * globalScale;
    }
    if (normalizedKind == "firework") {
        return settings.fireworkVolume * globalScale;
    }
    if (normalizedKind == "track_start") {
        return AudioSettings::clamp(settings.introVolume) * globalScale;
    }
    return 0.0;
}

inline double previewTrackVolume(const AudioSettings& settings) {
    return AudioSettings::clamp(settings.trackVolume) * AudioSettings::clampGlobal(settings.globalVolume);
}

// Preserves the effective track volume while isolating the answer voice at sfxPercent.
AudioSettings makePreviewLatencyAuditionLevels(const AudioSettings& mix, int sfxPercent);

// Silences all SFX channels and scales trackVolume by trackGain for PV intro previews.
AudioSettings makePreviewIntroSegmentLevels(const AudioSettings& mix, double trackGain);

bool resolveBreakSlideTailCheerMutedPreference(const QJsonObject& preview);
AudioSettings previewAudioSettingsWithBreakSlideTailCheerPreference(AudioSettings settings, bool muted);
