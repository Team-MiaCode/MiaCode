#include "audio/playback/PlaybackSession.h"

#include "audio/bass/BassRuntime.h"
#include "audio/bass/PreviewBassEmergencyPause.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/FileContentStamp.h"
#include "core/chart/ChartAssetPaths.h"
#include "core/scene/PreviewSfxAssets.h"

#include <QDateTime>
#include <QFileInfo>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

#include "bass.h"
#include "bassmix.h"

namespace miacode::audio {
namespace {
qint64 monotonicNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
double validRate(double rate)
{
    return std::clamp(std::isfinite(rate) ? rate : 1.0, 0.25, 2.0);
}
preview_audio::health::ChannelActivity activity(DWORD state)
{
    using A = preview_audio::health::ChannelActivity;
    switch (state) {
    case BASS_ACTIVE_PLAYING: return A::Playing;
    case BASS_ACTIVE_STALLED: return A::Stalled;
    case BASS_ACTIVE_PAUSED: return A::Paused;
    case BASS_ACTIVE_PAUSED_DEVICE: return A::PausedDevice;
    default: return A::Stopped;
    }
}
}

PlaybackSession::PlaybackSession(OutputMode mode) : outputMode_(mode)
{
    BassRuntime::initialize(&lastErrorCode_);
}
PlaybackSession::~PlaybackSession() { prepareForShutdown(); }
bool PlaybackSession::canBePrimary(QString* reason) const
{
    if (reason) *reason = QStringLiteral("BASS playback session");
    return true;
}
void PlaybackSession::log(const QString& action, const QString& detail) const
{
    if (!debug_options::audioDebugOutputEnabled()) return;
    debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("audio_session"),
        QStringLiteral("action=%1 txn=%2 phase=%3 output=%4 second=%5 rate=%6 native_error=%7 %8")
            .arg(action).arg(transactionId_).arg(static_cast<int>(phase_))
            .arg(mixer_.valid() ? QStringLiteral("ready") : QStringLiteral("silent"))
            .arg(positionSeconds_, 0, 'f', 6).arg(playbackRate_).arg(lastErrorCode_).arg(detail));
}
std::shared_ptr<const AudioAsset> PlaybackSession::asset(const QString& path, bool normalize)
{
    if (path.isEmpty()) return {};
    const QString stamp = fs::fileContentStamp(path);
    if (stamp.isEmpty()) return {};
    const auto found = assetCache_.constFind(path);
    if (found != assetCache_.cend() && found->stamp == stamp) return found->asset;
    const auto loaded = AudioAsset::load(path, normalize);
    assetCache_.insert(path, {stamp, loaded});
    return loaded;
}
void PlaybackSession::loadAssets()
{
    const QString directory = preview_sfx::resolveSfxDirectory();
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        soundAssets_[index] = asset(preview_sfx::assetFilePathForKind(directory,
            soundName(static_cast<SoundKind>(index))), false);
    }
    musicAsset_ = asset(trackPath_, true);
    assetsLoaded_ = true;
    // Keep only this session's current bank, including bytes retained across device changes.
    for (auto it = assetCache_.begin(); it != assetCache_.end();) {
        bool retained = it->asset == musicAsset_;
        for (const auto& sound : soundAssets_) retained = retained || it->asset == sound;
        if (retained) ++it; else it = assetCache_.erase(it);
    }
}
void PlaybackSession::clearVoices()
{
    for (auto& sound : voices_) sound.reset();
    music_.reset();
}
bool PlaybackSession::ensureOutput()
{
    if (mixer_.valid()) return true;
    const bool opened = outputMode_ == OutputMode::Decode ? mixer_.openDecode()
        : (outputMode_ == OutputMode::Realtime && mixer_.open(outputDeviceId_));
    if (!opened) {
        lastErrorCode_ = mixer_.errorCode();
        log(QStringLiteral("output_unavailable"));
        return false;
    }
    bool musicReady = true;
    {
        const BassMixer::Lock lock(mixer_);
        for (std::size_t index = 0; index < kSoundCount; ++index) {
            if (!soundAssets_[index]) continue;
            auto sound = std::make_unique<BassVoice>();
            if (sound->open(soundAssets_[index], mixer_.handle(), false)) voices_[index] = std::move(sound);
            else log(QStringLiteral("voice_unavailable"), soundName(static_cast<SoundKind>(index)));
        }
        if (musicAsset_) {
            music_ = std::make_unique<BassVoice>();
            musicReady = music_->open(musicAsset_, mixer_.handle(), true)
                && music_->setPlaybackRate(playbackRate_);
        }
        applyGainsLocked();
    }
    if (!musicReady) {
        lastErrorCode_ = static_cast<int>(BASS_ErrorGetCode());
        clearVoices();
        mixer_.close();
        log(QStringLiteral("music_unavailable"));
        return false;
    }
    if (outputMode_ == OutputMode::Realtime) {
        preview_audio::PreviewBassEmergencyPause::arm(mixer_.deviceIndex());
    }
    log(QStringLiteral("output_ready"), mixer_.deviceId());
    return true;
}
BassVoice* PlaybackSession::voice(SoundKind kind) const
{
    const auto index = static_cast<std::size_t>(kind);
    return index < voices_.size() ? voices_[index].get() : nullptr;
}
void PlaybackSession::applyGainsLocked()
{
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        if (voices_[index]) voices_[index]->setGain(previewSfxVolumeForKind(settings_, soundName(static_cast<SoundKind>(index))));
    }
    if (music_) music_->setGain(previewTrackVolume(settings_));
}
void PlaybackSession::rebuildProgram()
{
    program_ = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
}
void PlaybackSession::setChartPath(const QString& path)
{
    const QString track = chart_assets::resolveTrackPath(path);
    const QString stamp = fs::fileContentStamp(track);
    if (chartPath_ == path && trackPath_ == track && trackStamp_ == stamp) return;
    stopAll();
    chartPath_ = path;
    trackPath_ = track;
    trackStamp_ = stamp;
    assetsLoaded_ = false;
}
void PlaybackSession::reloadAssets(const PreviewAudioSettings& settings)
{
    stopAll();
    settings_ = settings;
    settings_.normalize();
    {
        const BassMixer::Lock lock(mixer_);
        clearVoices();
    }
    // Asset I/O and normalization never hold the output mixer lock.
    trackPath_ = chart_assets::resolveTrackPath(chartPath_);
    trackStamp_ = fs::fileContentStamp(trackPath_);
    loadAssets();
    if (mixer_.valid()) {
        if (outputMode_ == OutputMode::Realtime) preview_audio::PreviewBassEmergencyPause::disarm();
        mixer_.close();
    }
    ensureOutput();
    rebuildProgram();
    log(QStringLiteral("assets_loaded"));
}
void PlaybackSession::setBackgroundTrackOffsetSeconds(double seconds)
{
    const double offset = std::isfinite(seconds) ? seconds : 0.0;
    if (backgroundOffsetSeconds_ == offset) return;
    const bool running = phase_ == Phase::Playing;
    const double second = authoritativePlaybackSecond();
    backgroundOffsetSeconds_ = offset;
    seekRetainedPreviewPlaybackTransaction(second, running);
}
void PlaybackSession::setBackgroundTrackPlaybackRate(double rate)
{
    applyPlaybackRateAtChartSecond(rate, authoritativePlaybackSecond());
}
void PlaybackSession::applyPlaybackRateAtChartSecond(double rate, double chartSecond)
{
    const double normalized = validRate(rate);
    if (playbackRate_ == normalized) return;
    const bool running = phase_ == Phase::Playing;
    const double second = mixer_.valid() ? authoritativePlaybackSecond() : chartSecond;
    pausePreviewPlaybackTransaction();
    playbackRate_ = normalized;
    rebuildProgram();
    {
        const BassMixer::Lock lock(mixer_);
        if (music_ && !music_->setPlaybackRate(playbackRate_)) throw std::runtime_error("BASS tempo update failed");
        repositionLocked(second, false);
        if (running) startLocked(false);
    }
    log(QStringLiteral("rate_changed"));
}
void PlaybackSession::applyLevels(const PreviewAudioSettings& settings)
{
    const bool rebuild = settings.mineSfxEnabled != settings_.mineSfxEnabled
        || settings.breakSlideTailCheerMuted != settings_.breakSlideTailCheerMuted;
    settings_ = settings;
    settings_.normalize();
    AudioProgram next;
    if (rebuild) next = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
    {
        const BassMixer::Lock lock(mixer_);
        applyGainsLocked();
        if (rebuild) {
            scheduler_.cancelLocked();
            std::swap(program_, next);
            if (phase_ == Phase::Playing) scheduleLocked(false);
        }
    }
}
void PlaybackSession::configureTimeline(const QVector<TimelineNoteMarker>& notes, double rate,
                                       const PreviewTimingSettings& timing)
{
    notes_ = notes;
    timing_ = timing;
    timing_.normalize();
    AudioProgram next = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
    {
        const BassMixer::Lock lock(mixer_);
        scheduler_.cancelLocked();
        std::swap(program_, next);
        if (phase_ == Phase::Playing) scheduleLocked(false);
    }
    Q_UNUSED(rate);
}

void PlaybackSession::clearTimeline()
{
    const BassMixer::Lock lock(mixer_);
    scheduler_.cancelLocked();
    notes_.clear();
    program_ = {};
    if (auto* hold = voice(SoundKind::Touchhold)) hold->pause();
}
double PlaybackSession::currentSecondLocked() const
{
    return phase_ == Phase::Playing && mixer_.valid() ? clock_.chartAt(mixer_.decodePosition()) : positionSeconds_;
}
double PlaybackSession::authoritativePlaybackSecond() const
{
    const BassMixer::Lock lock(mixer_);
    return currentSecondLocked();
}
void PlaybackSession::repositionLocked(double second, bool preserveMusic)
{
    scheduler_.cancelLocked();
    for (auto& sound : voices_) if (sound) sound->pause();
    if (music_) {
        music_->pause();
        if (!preserveMusic && !music_->seek(std::max(0.0, second + backgroundOffsetSeconds_))) {
            throw std::runtime_error("BASS music seek failed");
        }
    }
    positionSeconds_ = std::isfinite(second) ? second : 0.0;
    ++continuityEpoch_;
    phase_ = Phase::Paused;
}
double PlaybackSession::preparePreviewPlaybackTransaction(double second, bool resume, double rate)
{
    commitMonotonicNs_ = 0;
    const bool preserve = resume && phase_ == Phase::Paused && mixer_.valid()
        && std::abs(positionSeconds_ - second) <= 0.002 && playbackRate_ == validRate(rate);
    if (!assetsLoaded_) loadAssets();
    ensureOutput();
    if (playbackRate_ != validRate(rate)) {
        pausePreviewPlaybackTransaction();
        playbackRate_ = validRate(rate);
        rebuildProgram();
    }
    {
        const BassMixer::Lock lock(mixer_);
        if (music_ && !music_->setPlaybackRate(playbackRate_)) throw std::runtime_error("BASS tempo prepare failed");
        repositionLocked(second, preserve);
    }
    includeCurrentOnCommit_ = !resume;
    phase_ = Phase::Prepared;
    log(QStringLiteral("prepared"));
    return positionSeconds_;
}
void PlaybackSession::restoreTouchholdLocked(double second)
{
    auto* hold = voice(SoundKind::Touchhold);
    if (!hold) return;
    hold->pause();
    for (const auto& segment : program_.touchholdSegments) {
        if (second >= segment.startSecond && second < segment.endSecond) {
            hold->trigger(1.0, segment.sourceOffsetSecond + second - segment.startSecond);
            return;
        }
    }
}
void PlaybackSession::scheduleLocked(bool includeCurrent)
{
    if (!mixer_.valid()) return;
    const double second = currentSecondLocked();
    std::vector<ScheduledVoiceAction> actions;
    actions.reserve(static_cast<std::size_t>(program_.events.size()) + 1);
    for (const auto& event : program_.events) {
        if (event.chartSeconds < second - 1.0e-6
            || (!includeCurrent && event.chartSeconds <= second + 1.0e-6)) continue;
        actions.push_back({event.chartSeconds, voice(event.sound), event.action == SoundEvent::Action::Pause,
                           true, event.gain, event.sourceSeconds});
    }
    if (music_ && second + backgroundOffsetSeconds_ < 0.0) {
        actions.push_back({-backgroundOffsetSeconds_, music_.get(), false, false, 1.0, 0.0});
    }
    const ClockMapping scheduleClock{second, playbackRate_, mixer_.decodePosition(), mixer_.bytesPerSecond()};
    if (!scheduler_.armLocked(mixer_, scheduleClock, actions)) {
        if (music_) music_->pause();
        phase_ = Phase::Paused;
        throw std::runtime_error("BASS audio program scheduling failed");
    }
}
void PlaybackSession::startLocked(bool includeCurrent)
{
    clock_ = {positionSeconds_, playbackRate_, mixer_.decodePosition(),
              mixer_.valid() ? mixer_.bytesPerSecond() : 1.0};
    // All sources resume against this one decode position while the mixer is locked.
    if (music_ && positionSeconds_ + backgroundOffsetSeconds_ >= 0.0
        && positionSeconds_ + backgroundOffsetSeconds_ < music_->durationSeconds() && !music_->play()) {
        throw std::runtime_error("BASS music resume failed");
    }
    phase_ = Phase::Playing;
    restoreTouchholdLocked(positionSeconds_);
    scheduleLocked(includeCurrent);
    commitMonotonicNs_ = monotonicNs();
}
void PlaybackSession::commitPreparedPreviewPlayback()
{
    if (phase_ != Phase::Prepared) { commitMonotonicNs_ = 0; return; }
    {
        const BassMixer::Lock lock(mixer_);
        startLocked(includeCurrentOnCommit_);
    }
    log(QStringLiteral("started"));
}
void PlaybackSession::cancelPreparedPreviewPlayback()
{
    if (phase_ == Phase::Prepared) phase_ = Phase::Paused;
}
double PlaybackSession::startPreviewPlaybackTransaction(double second, bool resume, double rate)
{
    preparePreviewPlaybackTransaction(second, resume, rate);
    commitPreparedPreviewPlayback();
    return positionSeconds_;
}
PlaybackSession::PausePreviewResult PlaybackSession::capturePausedPreviewTransaction()
{
    return pausePreviewPlaybackTransaction();
}
PlaybackSession::PausePreviewResult PlaybackSession::pausePreviewPlaybackTransaction()
{
    {
        const BassMixer::Lock lock(mixer_);
        positionSeconds_ = currentSecondLocked();
        scheduler_.cancelLocked();
        if (music_) music_->pause();
        if (auto* hold = voice(SoundKind::Touchhold)) hold->pause();
        phase_ = Phase::Paused;
        ++continuityEpoch_;
    }
    log(QStringLiteral("paused"));
    return {music_ != nullptr, positionSeconds_, retainedPlaybackMode(), retainedBgmState()};
}

double PlaybackSession::resumeRetainedPreviewPlaybackTransaction()
{
    preparePreviewPlaybackTransaction(positionSeconds_, true, playbackRate_);
    commitPreparedPreviewPlayback();
    return positionSeconds_;
}
double PlaybackSession::seekRetainedPreviewPlaybackTransaction(double second, bool continuePlaying)
{
    preparePreviewPlaybackTransaction(second, false, playbackRate_);
    if (continuePlaying) commitPreparedPreviewPlayback(); else phase_ = Phase::Paused;
    return positionSeconds_;
}
void PlaybackSession::resetRetainedPreviewPlaybackTransaction(double second)
{
    const BassMixer::Lock lock(mixer_);
    repositionLocked(second, false);
}
PlaybackSession::RetainedPlaybackMode PlaybackSession::retainedPlaybackMode() const
{
    if (phase_ != Phase::Paused) return RetainedPlaybackMode::None;
    return mixer_.valid() ? RetainedPlaybackMode::PausedExact : RetainedPlaybackMode::PausedAnchored;
}
PlaybackSession::RetainedBgmState PlaybackSession::retainedBgmState() const
{
    if (!musicAsset_) return RetainedBgmState::NoneLoaded;
    return QFileInfo::exists(musicAsset_->path) ? RetainedBgmState::LoadedUsable : RetainedBgmState::MissingOnDiskIgnored;
}
void PlaybackSession::applyPausedPreviewState(const QVector<TimelineNoteMarker>& notes, bool changed,
                                             double second, double rate, const PreviewTimingSettings& timing)
{
    if (changed) configureTimeline(notes, rate, timing);
    setBackgroundTrackPlaybackRate(rate);
    if (phase_ != Phase::Playing && std::abs(positionSeconds_ - second) > 0.002) {
        const BassMixer::Lock lock(mixer_);
        repositionLocked(second, false);
    }
}
void PlaybackSession::stopSfxVoices()
{
    const BassMixer::Lock lock(mixer_);
    for (auto& sound : voices_) if (sound) sound->pause();
}
void PlaybackSession::invalidateOutputDevice()
{
    if (outputMode_ == OutputMode::Realtime) preview_audio::PreviewBassEmergencyPause::disarm();
    {
        const BassMixer::Lock lock(mixer_);
        positionSeconds_ = currentSecondLocked();
        scheduler_.cancelLocked();
        clearVoices();
        phase_ = Phase::Paused;
    }
    mixer_.close();
    log(QStringLiteral("output_invalidated"));
}
void PlaybackSession::setOutputDeviceId(const QString& id)
{
    if (outputDeviceId_ == id.trimmed()) return;
    outputDeviceId_ = id.trimmed();
    invalidateOutputDevice();
}
void PlaybackSession::resetCursor(double second, bool)
{
    if (phase_ != Phase::Playing) positionSeconds_ = second;
}
void PlaybackSession::drainEvents(double)
{
    const int error = scheduler_.takeError();
    if (error) { lastErrorCode_ = error; log(QStringLiteral("voice_action_failed")); }
}
void PlaybackSession::pauseTouchholdVoices()
{
    const BassMixer::Lock lock(mixer_);
    if (auto* hold = voice(SoundKind::Touchhold)) hold->pause();
}
void PlaybackSession::restoreTouchholdVoices(double second)
{
    const BassMixer::Lock lock(mixer_);
    restoreTouchholdLocked(second);
}
void PlaybackSession::startBackgroundTrack(double second)
{
    startPreviewPlaybackTransaction(second, false, playbackRate_);
}
void PlaybackSession::seekBackgroundTrack(double second)
{
    seekRetainedPreviewPlaybackTransaction(second, phase_ == Phase::Playing);
}
void PlaybackSession::pauseBackgroundTrack() { pausePreviewPlaybackTransaction(); }
double PlaybackSession::backgroundPlaybackSecond() const
{
    return music_ ? music_->sourceSeconds() - backgroundOffsetSeconds_ : positionSeconds_;
}
bool PlaybackSession::audition(const QString& kind, double gain)
{
    if (!assetsLoaded_) loadAssets();
    if (!ensureOutput()) return false;
    const BassMixer::Lock lock(mixer_);
    auto* sound = voice(soundKind(kind));
    return sound && sound->trigger(gain);
}
void PlaybackSession::stopAll()
{
    const BassMixer::Lock lock(mixer_);
    positionSeconds_ = currentSecondLocked();
    scheduler_.cancelLocked();
    if (music_) music_->pause();
    for (auto& sound : voices_) if (sound) sound->pause();
    phase_ = Phase::Stopped;
}
void PlaybackSession::prepareForShutdown()
{
    if (phase_ == Phase::Closed) return;
    invalidateOutputDevice();
    assetCache_.clear();
    musicAsset_.reset();
    soundAssets_.fill({});
    phase_ = Phase::Closed;
}
int PlaybackSession::renderFrames(float* samples, int frames)
{
    if (outputMode_ != OutputMode::Decode || !mixer_.valid() || frames <= 0) return 0;
    const DWORD read = BASS_ChannelGetData(mixer_.handle(), samples,
        static_cast<DWORD>(frames * 2 * sizeof(float)) | BASS_DATA_FLOAT);
    return read == static_cast<DWORD>(-1) ? 0 : static_cast<int>(read / (2 * sizeof(float)));
}
preview_audio::PreviewAudioHealthSample PlaybackSession::sampleHealth()
{
    drainEvents(0.0);
    preview_audio::PreviewAudioHealthSample sample;
    sample.sampledAtMs = monotonicNs() / 1000000;
    sample.continuityEpoch = continuityEpoch_;
    sample.bgmPlaybackRate = playbackRate_;
    if (!mixer_.valid()) return sample;
    sample.mixerActivity = activity(BASS_ChannelIsActive(mixer_.handle()));
    sample.backgroundActivity = music_ ? activity(BASS_Mixer_ChannelIsActive(music_->source()))
                                      : preview_audio::health::ChannelActivity::Stopped;
    sample.bgmRawSecond = music_ ? music_->sourceSeconds() : -1.0;
    return sample;
}

}  // namespace miacode::audio
