#include "audio/AudioSettings.h"

#include <QtGlobal>

#include <array>

namespace {

constexpr double kDefaultGlobalVolume = 0.30;
constexpr double kDefaultTrackVolume = 1.0;
constexpr double kDefaultAnswerVolume = 0.80;
constexpr double kDefaultTapVolume = 0.30;
constexpr double kDefaultExVolume = 0.30;
constexpr double kDefaultBreakVolume = 0.30;
constexpr double kDefaultBreakSlideVolume = 0.30;
constexpr double kDefaultSlideVolume = 0.30;
constexpr double kDefaultTouchVolume = 0.30;
constexpr double kDefaultTouchHoldVolume = 0.30;
constexpr double kDefaultFireworkVolume = 0.30;
constexpr double kDefaultIntroVolume = 1.0;

constexpr double kMaxGlobalVolume = 1.0;
constexpr double kMuteThreshold = 0.0001;

struct ChannelVolumeSlot {
    double AudioSettings::*volume;
    double AudioSettings::*restoreVolume;
    double defaultVolume;
};

constexpr std::array<ChannelVolumeSlot, 9> kNoteSfxChannels{{
    {&AudioSettings::answerVolume, &AudioSettings::answerRestoreVolume, kDefaultAnswerVolume},
    {&AudioSettings::tapVolume, &AudioSettings::tapRestoreVolume, kDefaultTapVolume},
    {&AudioSettings::exVolume, &AudioSettings::exRestoreVolume, kDefaultExVolume},
    {&AudioSettings::breakVolume, &AudioSettings::breakRestoreVolume, kDefaultBreakVolume},
    {&AudioSettings::breakSlideVolume, &AudioSettings::breakSlideRestoreVolume, kDefaultBreakSlideVolume},
    {&AudioSettings::slideVolume, &AudioSettings::slideRestoreVolume, kDefaultSlideVolume},
    {&AudioSettings::touchVolume, &AudioSettings::touchRestoreVolume, kDefaultTouchVolume},
    {&AudioSettings::touchHoldVolume, &AudioSettings::touchHoldRestoreVolume, kDefaultTouchHoldVolume},
    {&AudioSettings::fireworkVolume, &AudioSettings::fireworkRestoreVolume, kDefaultFireworkVolume},
}};

bool isMutedVolume(double volume) {
    return AudioSettings::clamp(volume) <= kMuteThreshold;
}

int volumeToPercent(double volume) {
    return qRound(AudioSettings::clamp(volume) * 100.0);
}

double percentToVolume(int percent) {
    return static_cast<double>(qBound(0, percent, 100)) / 100.0;
}

double restoreFallback(double currentVolume, double defaultVolume) {
    return currentVolume > kMuteThreshold ? currentVolume : defaultVolume;
}

void normalizeVolumePair(double& volume, double& restoreVolume, double fallbackVolume) {
    volume = AudioSettings::clamp(volume);
    restoreVolume = AudioSettings::clamp(restoreVolume);

    if (volume > kMuteThreshold) {
        restoreVolume = volume;
    } else if (restoreVolume <= kMuteThreshold) {
        restoreVolume = AudioSettings::clamp(fallbackVolume);
    }
}

void restoreGlobalIfMuted(AudioSettings& settings) {
    if (settings.globalMuted()) {
        settings.toggleGlobalMuted();
    }
}

void setChannelPercent(AudioSettings& settings, double& volume, double& restoreVolume, int percent,
                       double fallbackVolume) {
    volume = AudioSettings::clamp(percentToVolume(percent));

    if (volume > kMuteThreshold) {
        restoreVolume = volume;
        restoreGlobalIfMuted(settings);
    } else if (AudioSettings::clamp(restoreVolume) <= kMuteThreshold) {
        restoreVolume = AudioSettings::clamp(fallbackVolume);
    }
}

void toggleChannelMuted(AudioSettings& settings, double& volume, double& restoreVolume,
                        double fallbackVolume) {
    if (isMutedVolume(volume)) {
        restoreGlobalIfMuted(settings);
    }

    volume = AudioSettings::clamp(volume);
    restoreVolume = AudioSettings::clamp(restoreVolume);

    if (volume > kMuteThreshold) {
        restoreVolume = volume;
        volume = 0.0;
        return;
    }

    if (restoreVolume <= kMuteThreshold) {
        restoreVolume = AudioSettings::clamp(fallbackVolume);
    }
    volume = restoreVolume;
}

double readJsonDouble(const QJsonObject& object, const char* key, double fallback) {
    return object.value(QLatin1String(key)).toDouble(fallback);
}

double readJsonDoubleWithLegacyKey(const QJsonObject& object, const char* primaryKey, const char* legacyKey,
                                   double fallback) {
    return readJsonDouble(object, primaryKey, readJsonDouble(object, legacyKey, fallback));
}

} // namespace

// --- Normalization ---

double AudioSettings::clamp(double value) {
    return qBound(0.0, value, 1.0);
}

double AudioSettings::clampGlobal(double value) {
    return qBound(0.0, value, kMaxGlobalVolume);
}

void AudioSettings::normalize() {
    globalVolume = clampGlobal(globalVolume);
    globalRestoreVolume = clampGlobal(globalRestoreVolume);
    if (globalVolume > kMuteThreshold) {
        globalRestoreVolume = globalVolume;
    } else if (globalRestoreVolume <= kMuteThreshold) {
        globalRestoreVolume = kDefaultGlobalVolume;
    }

    normalizeVolumePair(trackVolume, trackRestoreVolume, kDefaultTrackVolume);
    for (const ChannelVolumeSlot& channel : kNoteSfxChannels) {
        normalizeVolumePair(this->*channel.volume, this->*channel.restoreVolume, channel.defaultVolume);
    }
    normalizeVolumePair(introVolume, introRestoreVolume, kDefaultIntroVolume);
}

// --- Percentage accessors ---

int AudioSettings::globalPercent() const { return qRound(clampGlobal(globalVolume) * 100.0); }
int AudioSettings::trackPercent() const { return volumeToPercent(trackVolume); }
int AudioSettings::answerPercent() const { return volumeToPercent(answerVolume); }
int AudioSettings::tapPercent() const { return volumeToPercent(tapVolume); }
int AudioSettings::exPercent() const { return volumeToPercent(exVolume); }
int AudioSettings::breakPercent() const { return volumeToPercent(breakVolume); }
int AudioSettings::breakSlidePercent() const { return volumeToPercent(breakSlideVolume); }
int AudioSettings::slidePercent() const { return volumeToPercent(slideVolume); }
int AudioSettings::touchPercent() const { return volumeToPercent(touchVolume); }
int AudioSettings::touchHoldPercent() const { return volumeToPercent(touchHoldVolume); }
int AudioSettings::fireworkPercent() const { return volumeToPercent(fireworkVolume); }
int AudioSettings::introPercent() const { return volumeToPercent(introVolume); }

void AudioSettings::setGlobalPercent(int value) {
    globalVolume = clampGlobal(percentToVolume(value));
    if (globalVolume > kMuteThreshold) {
        globalRestoreVolume = globalVolume;
    } else if (clampGlobal(globalRestoreVolume) <= kMuteThreshold) {
        globalRestoreVolume = kDefaultGlobalVolume;
    }
}

void AudioSettings::setTrackPercent(int value) {
    setChannelPercent(*this, trackVolume, trackRestoreVolume, value, kDefaultTrackVolume);
}

void AudioSettings::setAnswerPercent(int value) {
    setChannelPercent(*this, answerVolume, answerRestoreVolume, value, kDefaultAnswerVolume);
}

void AudioSettings::setTapPercent(int value) {
    setChannelPercent(*this, tapVolume, tapRestoreVolume, value, kDefaultTapVolume);
}

void AudioSettings::setExPercent(int value) {
    setChannelPercent(*this, exVolume, exRestoreVolume, value, kDefaultExVolume);
}

void AudioSettings::setBreakPercent(int value) {
    setChannelPercent(*this, breakVolume, breakRestoreVolume, value, kDefaultBreakVolume);
}

void AudioSettings::setBreakSlidePercent(int value) {
    setChannelPercent(*this, breakSlideVolume, breakSlideRestoreVolume, value, kDefaultBreakSlideVolume);
}

void AudioSettings::setSlidePercent(int value) {
    setChannelPercent(*this, slideVolume, slideRestoreVolume, value, kDefaultSlideVolume);
}

void AudioSettings::setTouchPercent(int value) {
    setChannelPercent(*this, touchVolume, touchRestoreVolume, value, kDefaultTouchVolume);
}

void AudioSettings::setTouchHoldPercent(int value) {
    setChannelPercent(*this, touchHoldVolume, touchHoldRestoreVolume, value, kDefaultTouchHoldVolume);
}

void AudioSettings::setFireworkPercent(int value) {
    setChannelPercent(*this, fireworkVolume, fireworkRestoreVolume, value, kDefaultFireworkVolume);
}

void AudioSettings::setIntroPercent(int value) {
    setChannelPercent(*this, introVolume, introRestoreVolume, value, kDefaultIntroVolume);
}

// --- Mute state and toggles ---

bool AudioSettings::globalMuted() const { return isMutedVolume(globalVolume); }
bool AudioSettings::trackMuted() const { return isMutedVolume(trackVolume); }
bool AudioSettings::answerMuted() const { return isMutedVolume(answerVolume); }
bool AudioSettings::tapMuted() const { return isMutedVolume(tapVolume); }
bool AudioSettings::exMuted() const { return isMutedVolume(exVolume); }
bool AudioSettings::breakMuted() const { return isMutedVolume(breakVolume); }
bool AudioSettings::breakSlideMuted() const { return isMutedVolume(breakSlideVolume); }
bool AudioSettings::slideMuted() const { return isMutedVolume(slideVolume); }
bool AudioSettings::touchMuted() const { return isMutedVolume(touchVolume); }
bool AudioSettings::touchHoldMuted() const { return isMutedVolume(touchHoldVolume); }
bool AudioSettings::fireworkMuted() const { return isMutedVolume(fireworkVolume); }
bool AudioSettings::introMuted() const { return isMutedVolume(introVolume); }

bool AudioSettings::allNonTrackMuted() const {
    for (const ChannelVolumeSlot& channel : kNoteSfxChannels) {
        if (!isMutedVolume(this->*channel.volume)) {
            return false;
        }
    }
    return true;
}

void AudioSettings::toggleGlobalMuted() {
    globalVolume = clampGlobal(globalVolume);
    globalRestoreVolume = clampGlobal(globalRestoreVolume);

    if (globalVolume > kMuteThreshold) {
        globalRestoreVolume = globalVolume;
        globalVolume = 0.0;
        return;
    }

    if (globalRestoreVolume <= kMuteThreshold) {
        globalRestoreVolume = kDefaultGlobalVolume;
    }
    globalVolume = globalRestoreVolume;
}

void AudioSettings::toggleTrackMuted() {
    toggleChannelMuted(*this, trackVolume, trackRestoreVolume, kDefaultTrackVolume);
}

void AudioSettings::toggleAnswerMuted() {
    toggleChannelMuted(*this, answerVolume, answerRestoreVolume, kDefaultAnswerVolume);
}

void AudioSettings::toggleTapMuted() {
    toggleChannelMuted(*this, tapVolume, tapRestoreVolume, kDefaultTapVolume);
}

void AudioSettings::toggleExMuted() {
    toggleChannelMuted(*this, exVolume, exRestoreVolume, kDefaultExVolume);
}

void AudioSettings::toggleBreakMuted() {
    toggleChannelMuted(*this, breakVolume, breakRestoreVolume, kDefaultBreakVolume);
}

void AudioSettings::toggleBreakSlideMuted() {
    toggleChannelMuted(*this, breakSlideVolume, breakSlideRestoreVolume, kDefaultBreakSlideVolume);
}

void AudioSettings::toggleSlideMuted() {
    toggleChannelMuted(*this, slideVolume, slideRestoreVolume, kDefaultSlideVolume);
}

void AudioSettings::toggleTouchMuted() {
    toggleChannelMuted(*this, touchVolume, touchRestoreVolume, kDefaultTouchVolume);
}

void AudioSettings::toggleTouchHoldMuted() {
    toggleChannelMuted(*this, touchHoldVolume, touchHoldRestoreVolume, kDefaultTouchHoldVolume);
}

void AudioSettings::toggleFireworkMuted() {
    toggleChannelMuted(*this, fireworkVolume, fireworkRestoreVolume, kDefaultFireworkVolume);
}

void AudioSettings::toggleIntroMuted() {
    toggleChannelMuted(*this, introVolume, introRestoreVolume, kDefaultIntroVolume);
}

void AudioSettings::toggleAllNonTrackMuted() {
    const bool unmuteAll = allNonTrackMuted();

    for (const ChannelVolumeSlot& channel : kNoteSfxChannels) {
        if (unmuteAll || !isMutedVolume(this->*channel.volume)) {
            toggleChannelMuted(*this, this->*channel.volume, this->*channel.restoreVolume,
                               channel.defaultVolume);
        }
    }
}

// --- Serialization ---

QJsonObject AudioSettings::toJson() const {
    AudioSettings normalized = *this;
    normalized.normalize();

    QJsonObject object;
    object.insert("global_volume", normalized.globalVolume);
    object.insert("global_restore_volume", normalized.globalRestoreVolume);
    object.insert("track_volume", normalized.trackVolume);
    object.insert("track_restore_volume", normalized.trackRestoreVolume);

    object.insert("answer_volume", normalized.answerVolume);
    object.insert("answer_restore_volume", normalized.answerRestoreVolume);
    object.insert("tap_volume", normalized.tapVolume);
    object.insert("tap_restore_volume", normalized.tapRestoreVolume);
    object.insert("ex_volume", normalized.exVolume);
    object.insert("ex_restore_volume", normalized.exRestoreVolume);
    object.insert("break_volume", normalized.breakVolume);
    object.insert("break_restore_volume", normalized.breakRestoreVolume);
    object.insert("break_slide_volume", normalized.breakSlideVolume);
    object.insert("break_slide_restore_volume", normalized.breakSlideRestoreVolume);
    object.insert("slide_volume", normalized.slideVolume);
    object.insert("slide_restore_volume", normalized.slideRestoreVolume);
    object.insert("touch_volume", normalized.touchVolume);
    object.insert("touch_restore_volume", normalized.touchRestoreVolume);
    object.insert("touchhold_volume", normalized.touchHoldVolume);
    object.insert("touchhold_restore_volume", normalized.touchHoldRestoreVolume);
    object.insert("firework_volume", normalized.fireworkVolume);
    object.insert("firework_restore_volume", normalized.fireworkRestoreVolume);
    object.insert("intro_volume", normalized.introVolume);
    object.insert("intro_restore_volume", normalized.introRestoreVolume);

    object.insert("break_slide_tail_cheer_muted", normalized.breakSlideTailCheerMuted);
    object.insert("mine_sfx_enabled", normalized.mineSfxEnabled);
    return object;
}

AudioSettings AudioSettings::fromJson(const QJsonObject& object) {
    AudioSettings settings;
    const bool hasCurrentSchema = object.contains("global_volume") || object.contains("track_volume")
        || object.contains("tap_volume");

    settings.globalVolume =
        readJsonDoubleWithLegacyKey(object, "global_volume", "master_volume", settings.globalVolume);
    settings.globalRestoreVolume = readJsonDoubleWithLegacyKey(
        object, "global_restore_volume", "master_restore_volume",
        restoreFallback(settings.globalVolume, kDefaultGlobalVolume));

    settings.trackVolume =
        readJsonDoubleWithLegacyKey(object, "track_volume", "bgm_volume", settings.trackVolume);
    settings.trackRestoreVolume = readJsonDoubleWithLegacyKey(
        object, "track_restore_volume", "bgm_restore_volume",
        restoreFallback(settings.trackVolume, kDefaultTrackVolume));

    const double legacySfx = readJsonDouble(object, "sfx_volume", kDefaultTapVolume);

    settings.answerVolume = readJsonDouble(object, "answer_volume", legacySfx);
    settings.answerRestoreVolume = readJsonDouble(
        object, "answer_restore_volume", restoreFallback(settings.answerVolume, kDefaultAnswerVolume));

    settings.tapVolume = readJsonDoubleWithLegacyKey(object, "tap_volume", "judge_volume", legacySfx);
    settings.tapRestoreVolume = readJsonDoubleWithLegacyKey(
        object, "tap_restore_volume", "judge_restore_volume",
        restoreFallback(settings.tapVolume, kDefaultTapVolume));

    settings.exVolume = readJsonDouble(object, "ex_volume", legacySfx);
    settings.exRestoreVolume =
        readJsonDouble(object, "ex_restore_volume", restoreFallback(settings.exVolume, kDefaultExVolume));

    settings.breakVolume = readJsonDouble(object, "break_volume", legacySfx);
    settings.breakRestoreVolume = readJsonDouble(
        object, "break_restore_volume", restoreFallback(settings.breakVolume, kDefaultBreakVolume));

    settings.breakSlideVolume = readJsonDouble(object, "break_slide_volume", settings.breakVolume);
    settings.breakSlideRestoreVolume = readJsonDouble(
        object, "break_slide_restore_volume",
        restoreFallback(settings.breakSlideVolume, kDefaultBreakSlideVolume));

    settings.slideVolume = readJsonDouble(object, "slide_volume", legacySfx);
    settings.slideRestoreVolume = readJsonDouble(
        object, "slide_restore_volume", restoreFallback(settings.slideVolume, kDefaultSlideVolume));

    const double legacyTouch = qMax(readJsonDouble(object, "touch_volume", legacySfx),
                                    readJsonDouble(object, "touchhold_volume", legacySfx));
    settings.touchVolume =
        hasCurrentSchema ? readJsonDouble(object, "touch_volume", legacyTouch) : legacyTouch;
    const double touchRestoreFallback = restoreFallback(settings.touchVolume, kDefaultTouchVolume);
    settings.touchRestoreVolume = readJsonDouble(
        object, "touch_restore_volume",
        hasCurrentSchema ? touchRestoreFallback
                         : readJsonDouble(object, "touchhold_restore_volume", touchRestoreFallback));

    // Existing combined mixes keep their Touch level until edited independently.
    settings.touchHoldVolume = readJsonDouble(object, "touchhold_volume", settings.touchVolume);
    settings.touchHoldRestoreVolume = readJsonDouble(
        object, "touchhold_restore_volume", settings.touchRestoreVolume);

    settings.fireworkVolume =
        readJsonDoubleWithLegacyKey(object, "firework_volume", "hanabi_volume", legacySfx);
    settings.fireworkRestoreVolume = readJsonDoubleWithLegacyKey(
        object, "firework_restore_volume", "hanabi_restore_volume",
        restoreFallback(settings.fireworkVolume, kDefaultFireworkVolume));

    settings.introVolume = readJsonDouble(object, "intro_volume", kDefaultIntroVolume);
    settings.introRestoreVolume = readJsonDouble(
        object, "intro_restore_volume", restoreFallback(settings.introVolume, kDefaultIntroVolume));

    settings.breakSlideTailCheerMuted =
        object.value(QLatin1String("break_slide_tail_cheer_muted")).toBool(false);
    settings.mineSfxEnabled = object.value(QLatin1String("mine_sfx_enabled")).toBool(true);

    settings.normalize();
    return settings;
}

// --- Derived audition mixes ---

AudioSettings makePreviewLatencyAuditionLevels(const AudioSettings& mix, int sfxPercent) {
    AudioSettings levels = mix;

    // Collapse (global * track) into trackVolume so globalVolume stays 1.0 and
    // answerVolume can be driven independently by the sandbox SFX slider.
    levels.globalVolume = 1.0;
    levels.globalRestoreVolume = 1.0;
    levels.trackVolume = AudioSettings::clamp(previewTrackVolume(mix));
    levels.trackRestoreVolume = levels.trackVolume;

    for (const ChannelVolumeSlot& channel : kNoteSfxChannels) {
        levels.*channel.volume = 0.0;
        levels.*channel.restoreVolume = 0.0;
    }
    levels.introVolume = 0.0;
    levels.introRestoreVolume = 0.0;

    const double answerLevel = percentToVolume(sfxPercent);
    levels.answerVolume = answerLevel;
    levels.answerRestoreVolume = answerLevel;

    levels.normalize();
    return levels;
}

AudioSettings makePreviewIntroSegmentLevels(const AudioSettings& mix, double trackGain) {
    AudioSettings levels = mix;
    levels.trackVolume = AudioSettings::clamp(mix.trackVolume * qBound(0.0, trackGain, 1.0));

    for (const ChannelVolumeSlot& channel : kNoteSfxChannels) {
        levels.*channel.volume = 0.0;
    }
    levels.introVolume = 0.0;
    levels.mineSfxEnabled = false;

    levels.normalize();
    return levels;
}

bool resolveBreakSlideTailCheerMutedPreference(const QJsonObject& preview) {
    const QJsonValue canonical = preview.value(QStringLiteral("break_slide_tail_cheer_muted"));
    if (canonical.isBool()) {
        return canonical.toBool();
    }

    const QJsonObject audio = preview.value(QStringLiteral("audio")).toObject();
    return audio.value(QStringLiteral("break_slide_tail_cheer_muted")).toBool(false);
}

AudioSettings previewAudioSettingsWithBreakSlideTailCheerPreference(AudioSettings settings, bool muted) {
    settings.breakSlideTailCheerMuted = muted;
    settings.normalize();
    return settings;
}
