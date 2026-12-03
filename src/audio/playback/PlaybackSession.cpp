#include "audio/playback/PlaybackSession.h"

#include "audio/bass/BassRuntime.h"
#include "audio/bass/BassOutputCutoff.h"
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
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

double normalizedPlaybackRate(double playbackRate)
{
    return std::clamp(std::isfinite(playbackRate) ? playbackRate : 1.0, 0.25, 2.0);
}

miacode::audio::health::ChannelActivity channelActivity(DWORD state)
{
    using Activity = miacode::audio::health::ChannelActivity;
    switch (state) {
    case BASS_ACTIVE_PLAYING:
        return Activity::Playing;
    case BASS_ACTIVE_STALLED:
        return Activity::Stalled;
    case BASS_ACTIVE_PAUSED:
        return Activity::Paused;
    case BASS_ACTIVE_PAUSED_DEVICE:
        return Activity::PausedDevice;
    default:
        return Activity::Stopped;
    }
}
}

PlaybackSession::PlaybackSession(OutputMode mode, std::shared_ptr<BassOutputCutoff> cutoff)
    : outputCutoff_(std::move(cutoff)), outputMode_(mode)
{
    BassRuntime::initialize(&lastErrorCode_);
}

PlaybackSession::~PlaybackSession()
{
    try {
        prepareForShutdown();
    } catch (...) {
        if (outputCutoff_) {
            outputCutoff_->disarm();
        }
        scheduler_.cancel();
        clearVoices();
        masterMixer_.close();
    }
}

void PlaybackSession::log(const QString& action, const QString& detail) const
{
    if (!debug_options::audioDebugOutputEnabled()) {
        return;
    }
    debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("audio_session"),
        QStringLiteral("action=%1 txn=%2 phase=%3 output=%4 anchor_second=%5 rate=%6 native_error=%7 %8")
            .arg(action)
            .arg(transactionId_)
            .arg(static_cast<int>(playbackPhase_))
            .arg(masterMixer_.isOpen() ? QStringLiteral("ready") : QStringLiteral("silent"))
            .arg(chartPositionSeconds_, 0, 'f', 6)
            .arg(playbackRate_)
            .arg(lastErrorCode_)
            .arg(detail));
}

std::shared_ptr<const AudioAsset> PlaybackSession::loadCachedAsset(const QString& path, bool normalize)
{
    if (path.isEmpty()) {
        return {};
    }
    const QString contentStamp = fs::fileContentStamp(path);
    if (contentStamp.isEmpty()) {
        return {};
    }
    const auto cachedAsset = assetCache_.constFind(path);
    if (cachedAsset != assetCache_.cend() && cachedAsset->contentStamp == contentStamp) {
        return cachedAsset->asset;
    }
    const auto loadedAsset = AudioAsset::load(path, normalize);
    if (loadedAsset) {
        assetCache_.insert(path, {contentStamp, loadedAsset});
    } else {
        assetCache_.remove(path);
    }
    return loadedAsset;
}

void PlaybackSession::loadAssets()
{
    const QString soundDirectory = preview_sfx::resolveSfxDirectory();
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        soundAssets_[index] = loadCachedAsset(
            preview_sfx::assetFilePathForKind(soundDirectory, soundKindName(static_cast<SoundKind>(index))),
            false);
    }
    musicAsset_ = loadCachedAsset(musicPath_, true);
    assetsLoaded_ = true;
    // Keep only this session's current bank, including bytes retained across device changes.
    for (auto cacheEntry = assetCache_.begin(); cacheEntry != assetCache_.end();) {
        bool retained = cacheEntry->asset == musicAsset_;
        for (const auto& sound : soundAssets_) {
            retained = retained || cacheEntry->asset == sound;
        }
        if (retained) {
            ++cacheEntry;
        } else {
            cacheEntry = assetCache_.erase(cacheEntry);
        }
    }
}

void PlaybackSession::clearVoices()
{
    for (auto& sound : soundVoices_) {
        sound.reset();
    }
    musicVoice_.reset();
}

bool PlaybackSession::ensureOutput()
{
    if (!musicPath_.isEmpty() && !musicAsset_) {
        lastErrorCode_ = BASS_ERROR_FILEOPEN;
        log(QStringLiteral("music_asset_unavailable"), musicPath_);
        return false;
    }
    if (masterMixer_.isOpen()) {
        if (masterMixer_.ensureRunning()) {
            return true;
        }
        lastErrorCode_ = masterMixer_.errorCode();
        invalidateOutputDevice();
    }
    const bool outputOpened = outputMode_ == OutputMode::Decode
        ? masterMixer_.openDecode()
        : (outputMode_ == OutputMode::Realtime && masterMixer_.open(outputDeviceId_));
    if (!outputOpened) {
        lastErrorCode_ = masterMixer_.errorCode();
        log(QStringLiteral("output_unavailable"));
        return false;
    }
    bool musicReady = true;
    std::array<int, kSoundCount> voiceErrors{};
    {
        const BassMixer::Lock lock(masterMixer_);
        for (std::size_t index = 0; index < kSoundCount; ++index) {
            if (!soundAssets_[index]) {
                continue;
            }
            auto sound = std::make_unique<BassVoice>();
            if (sound->open(soundAssets_[index], masterMixer_.handle(), false)) {
                soundVoices_[index] = std::move(sound);
            } else {
                voiceErrors[index] = sound->errorCode();
            }
        }
        if (musicAsset_) {
            musicVoice_ = std::make_unique<BassVoice>();
            musicReady = musicVoice_->open(musicAsset_, masterMixer_.handle(), true)
                && musicVoice_->setPlaybackRate(playbackRate_);
        }
        applyGainsLocked();
    }
    for (std::size_t index = 0; index < voiceErrors.size(); ++index) {
        if (voiceErrors[index]) {
            log(QStringLiteral("voice_unavailable"),
                QStringLiteral("sound=%1 error=%2")
                    .arg(soundKindName(static_cast<SoundKind>(index)))
                    .arg(voiceErrors[index]));
        }
    }
    if (!musicReady) {
        lastErrorCode_ = musicVoice_ ? musicVoice_->errorCode() : static_cast<int>(BASS_ErrorGetCode());
        clearVoices();
        masterMixer_.close();
        log(QStringLiteral("music_unavailable"));
        return false;
    }
    if (outputCutoff_ && outputMode_ == OutputMode::Realtime) {
        outputCutoff_->arm(masterMixer_.handle(), masterMixer_.deviceIndex());
    }
    log(QStringLiteral("output_ready"), masterMixer_.deviceId());
    return true;
}

BassVoice* PlaybackSession::soundVoice(SoundKind kind) const
{
    const auto index = static_cast<std::size_t>(kind);
    return index < soundVoices_.size() ? soundVoices_[index].get() : nullptr;
}

void PlaybackSession::applyGainsLocked()
{
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        if (soundVoices_[index]) {
            soundVoices_[index]->setGain(
                previewSfxVolumeForKind(audioSettings_, soundKindName(static_cast<SoundKind>(index))));
        }
    }
    if (musicVoice_) {
        musicVoice_->setGain(previewTrackVolume(audioSettings_));
    }
}

void PlaybackSession::rebuildProgram()
{
    program_ = AudioProgram::compile(noteMarkers_, playbackRate_, timingSettings_, audioSettings_);
}

void PlaybackSession::setChartPath(const QString& path)
{
    const QString resolvedMusicPath = chart_assets::resolveTrackPath(path);
    const QString contentStamp = fs::fileContentStamp(resolvedMusicPath);
    if (chartPath_ == path && musicPath_ == resolvedMusicPath && musicContentStamp_ == contentStamp) {
        return;
    }
    stopAll();
    invalidateOutputDevice();
    chartPath_ = path;
    musicPath_ = resolvedMusicPath;
    musicContentStamp_ = contentStamp;
    assetsLoaded_ = false;
}

void PlaybackSession::reloadAssets(const AudioSettings& settings)
{
    const bool wasPlaying = playbackPhase_ == Phase::Playing;
    const double savedChartSeconds = chartPosition();
    stopAll();
    audioSettings_ = settings;
    audioSettings_.normalize();
    {
        const BassMixer::Lock lock(masterMixer_);
        clearVoices();
    }
    // Asset I/O and normalization never hold the output mixer lock.
    musicPath_ = chart_assets::resolveTrackPath(chartPath_);
    musicContentStamp_ = fs::fileContentStamp(musicPath_);
    loadAssets();
    if (masterMixer_.isOpen()) {
        if (outputCutoff_) {
            outputCutoff_->disarm();
        }
        masterMixer_.close();
    }
    ensureOutput();
    rebuildProgram();
    if (wasPlaying) {
        startPlayback(savedChartSeconds, true, playbackRate_);
    }
    log(QStringLiteral("assets_loaded"));
}

void PlaybackSession::setBackgroundOffset(double offsetSeconds)
{
    const double offset = std::isfinite(offsetSeconds) ? offsetSeconds : 0.0;
    if (backgroundOffsetSeconds_ == offset) {
        return;
    }
    const bool wasPlaying = playbackPhase_ == Phase::Playing;
    const double chartSeconds = chartPosition();
    const double hostPausePosition = hostPausePositionSeconds_;
    backgroundOffsetSeconds_ = offset;
    seekPlayback(chartSeconds, wasPlaying);
    if (!wasPlaying) {
        hostPausePositionSeconds_ = hostPausePosition;
    }
}

void PlaybackSession::setPlaybackRate(double playbackRate)
{
    changePlaybackRate(playbackRate, chartPosition());
}

void PlaybackSession::changePlaybackRate(double playbackRate, double chartSecond)
{
    const double normalizedRate = normalizedPlaybackRate(playbackRate);
    if (playbackRate_ == normalizedRate) {
        return;
    }
    const bool wasPlaying = playbackPhase_ == Phase::Playing;
    const double chartSeconds = masterMixer_.isOpen() ? chartPosition() : chartSecond;
    const double hostPausePosition = hostPausePositionSeconds_;
    pausePlayback();
    playbackRate_ = normalizedRate;
    rebuildProgram();
    {
        const BassMixer::Lock lock(masterMixer_);
        if (musicVoice_ && !musicVoice_->setPlaybackRate(playbackRate_)) {
            lastErrorCode_ = musicVoice_->errorCode();
            throw std::runtime_error("BASS tempo update failed");
        }
        setPositionLocked(chartSeconds, false);
        if (wasPlaying) {
            startSourcesLocked(false);
        }
    }
    if (!wasPlaying) {
        hostPausePositionSeconds_ = hostPausePosition;
    }
    log(QStringLiteral("rate_changed"));
}

void PlaybackSession::applyLevels(const AudioSettings& settings)
{
    const bool rebuildSoundProgram = settings.mineSfxEnabled != audioSettings_.mineSfxEnabled
        || settings.breakSlideTailCheerMuted != audioSettings_.breakSlideTailCheerMuted;
    audioSettings_ = settings;
    audioSettings_.normalize();
    AudioProgram nextProgram;
    if (rebuildSoundProgram) {
        nextProgram = AudioProgram::compile(noteMarkers_, playbackRate_, timingSettings_, audioSettings_);
    }
    {
        const BassMixer::Lock lock(masterMixer_);
        applyGainsLocked();
        if (rebuildSoundProgram) {
            scheduler_.cancelLocked();
            std::swap(program_, nextProgram);
            if (playbackPhase_ == Phase::Playing) {
                restoreTouchholdAtLocked(currentChartSecondsLocked());
                scheduleEventsLocked(false);
            }
        }
    }
}

void PlaybackSession::configureTimeline(const QVector<TimelineNoteMarker>& noteMarkers, double playbackRate,
    const PreviewTimingSettings& timingSettings)
{
    setPlaybackRate(playbackRate);
    PreviewTimingSettings normalizedTimingSettings = timingSettings;
    normalizedTimingSettings.normalize();
    if (noteMarkers.constData() == noteMarkers_.constData() && noteMarkers.size() == noteMarkers_.size()
        && previewTimingSettingsEqual(timingSettings_, normalizedTimingSettings)) {
        return;
    }
    noteMarkers_ = noteMarkers;
    timingSettings_ = normalizedTimingSettings;
    AudioProgram nextProgram =
        AudioProgram::compile(noteMarkers_, playbackRate_, timingSettings_, audioSettings_);
    {
        const BassMixer::Lock lock(masterMixer_);
        scheduler_.cancelLocked();
        std::swap(program_, nextProgram);
        if (playbackPhase_ == Phase::Playing) {
            restoreTouchholdAtLocked(currentChartSecondsLocked());
            scheduleEventsLocked(false);
        }
    }
}

void PlaybackSession::clearTimeline()
{
    const BassMixer::Lock lock(masterMixer_);
    scheduler_.cancelLocked();
    noteMarkers_.clear();
    program_ = {};
    if (auto* hold = soundVoice(SoundKind::Touchhold)) {
        hold->pause();
    }
    if (playbackPhase_ == Phase::Playing) {
        scheduleEventsLocked(false);
    }
}

double PlaybackSession::currentChartSecondsLocked() const
{
    return playbackPhase_ == Phase::Playing && masterMixer_.isOpen()
        ? clockMapping_.chartSecondsAt(masterMixer_.decodePosition())
        : chartPositionSeconds_;
}

double PlaybackSession::chartPosition() const
{
    const BassMixer::Lock lock(masterMixer_);
    return currentChartSecondsLocked();
}

void PlaybackSession::setPositionLocked(double chartSeconds, bool preserveMusicPosition)
{
    chartSeconds = std::isfinite(chartSeconds) ? chartSeconds : 0.0;
    scheduler_.cancelLocked();
    for (auto& sound : soundVoices_) {
        if (sound) {
            sound->pause();
        }
    }
    if (musicVoice_) {
        musicVoice_->pause();
        if (!preserveMusicPosition
            && !musicVoice_->seek(std::max(0.0, chartSeconds + backgroundOffsetSeconds_))) {
            lastErrorCode_ = musicVoice_->errorCode();
            throw std::runtime_error("BASS music seek failed");
        }
    }
    chartPositionSeconds_ = std::isfinite(chartSeconds) ? chartSeconds : 0.0;
    ++continuityEpoch_;
    playbackPhase_ = Phase::Paused;
}

double PlaybackSession::preparePlayback(double chartSeconds, bool resumeFromPause, double playbackRate)
{
    commitMonotonicNs_ = 0;
    const QString resolvedMusicPath = chart_assets::resolveTrackPath(chartPath_);
    if (!resolvedMusicPath.isEmpty()
        && (resolvedMusicPath != musicPath_
            || fs::fileContentStamp(resolvedMusicPath) != musicContentStamp_)) {
        setChartPath(chartPath_);
    }
    const bool retainMusicPosition = resumeFromPause && playbackPhase_ == Phase::Paused
        && masterMixer_.isRunning() && std::abs(chartPositionSeconds_ - chartSeconds) <= 0.002
        && playbackRate_ == normalizedPlaybackRate(playbackRate);
    if (!assetsLoaded_ || (!musicPath_.isEmpty() && !musicAsset_)) {
        loadAssets();
    }
    ensureOutput();
    if (playbackRate_ != normalizedPlaybackRate(playbackRate)) {
        pausePlayback();
        playbackRate_ = normalizedPlaybackRate(playbackRate);
        rebuildProgram();
    }
    {
        const BassMixer::Lock lock(masterMixer_);
        if (musicVoice_ && !musicVoice_->setPlaybackRate(playbackRate_)) {
            lastErrorCode_ = musicVoice_->errorCode();
            throw std::runtime_error("BASS tempo prepare failed");
        }
        setPositionLocked(chartSeconds, retainMusicPosition);
    }
    includeCurrentEventsOnCommit_ = !resumeFromPause;
    hostPausePositionSeconds_ = chartPositionSeconds_;
    playbackPhase_ = Phase::Prepared;
    log(QStringLiteral("prepared"));
    return chartPositionSeconds_;
}

void PlaybackSession::restoreTouchholdAtLocked(double chartSeconds)
{
    auto* hold = soundVoice(SoundKind::Touchhold);
    if (!hold) {
        return;
    }
    hold->pause();
    for (const auto& segment : program_.touchholdSegments) {
        if (chartSeconds >= segment.startSecond && chartSeconds < segment.endSecond) {
            hold->trigger(1.0, segment.sourceOffsetSecond + chartSeconds - segment.startSecond);
            return;
        }
    }
}

void PlaybackSession::scheduleEventsLocked(bool includeCurrentEvents)
{
    if (!masterMixer_.isOpen()) {
        return;
    }
    const double chartSeconds = currentChartSecondsLocked();
    std::vector<ScheduledVoiceAction> scheduledActions;
    scheduledActions.reserve(static_cast<std::size_t>(program_.events.size()) + 1);
    for (const auto& event : program_.events) {
        if (event.chartSeconds < chartSeconds - 1.0e-6
            || (!includeCurrentEvents && event.chartSeconds <= chartSeconds + 1.0e-6)) {
            continue;
        }
        scheduledActions.push_back({event.chartSeconds, soundVoice(event.sound),
            event.action == SoundEvent::Action::Pause, true, event.gain, event.sourceSeconds});
    }
    if (musicVoice_ && chartSeconds + backgroundOffsetSeconds_ < 0.0) {
        scheduledActions.push_back({-backgroundOffsetSeconds_, musicVoice_.get(), false, false, 1.0, 0.0});
    }
    const ClockMapping scheduleClockMapping{
        chartSeconds, playbackRate_, masterMixer_.decodePosition(), masterMixer_.bytesPerSecond()};
    if (!scheduler_.installSyncsLocked(masterMixer_, scheduleClockMapping, scheduledActions)) {
        if (musicVoice_) {
            musicVoice_->pause();
        }
        playbackPhase_ = Phase::Paused;
        throw std::runtime_error("BASS audio program scheduling failed");
    }
}

void PlaybackSession::startSourcesLocked(bool includeCurrentEvents)
{
    clockMapping_ = {chartPositionSeconds_, playbackRate_, masterMixer_.decodePosition(),
        masterMixer_.isOpen() ? masterMixer_.bytesPerSecond() : 1.0};
    // All sources resume against this one decode position while the mixer is locked.
    if (musicVoice_ && chartPositionSeconds_ + backgroundOffsetSeconds_ >= 0.0
        && chartPositionSeconds_ + backgroundOffsetSeconds_ < musicVoice_->durationSeconds()
        && !musicVoice_->play()) {
        lastErrorCode_ = musicVoice_->errorCode();
        throw std::runtime_error("BASS music resume failed");
    }
    playbackPhase_ = Phase::Playing;
    restoreTouchholdAtLocked(chartPositionSeconds_);
    scheduleEventsLocked(includeCurrentEvents);
    commitMonotonicNs_ = monotonicNs();
}

void PlaybackSession::commitPlayback()
{
    if (playbackPhase_ != Phase::Prepared) {
        commitMonotonicNs_ = 0;
        return;
    }
    {
        const BassMixer::Lock lock(masterMixer_);
        startSourcesLocked(includeCurrentEventsOnCommit_);
    }
    log(QStringLiteral("started"));
}

void PlaybackSession::cancelPreparedPlayback()
{
    if (playbackPhase_ == Phase::Prepared) {
        playbackPhase_ = Phase::Paused;
    }
}

double PlaybackSession::startPlayback(double chartSeconds, bool resumeFromPause, double playbackRate)
{
    preparePlayback(chartSeconds, resumeFromPause, playbackRate);
    commitPlayback();
    return chartPositionSeconds_;
}

PlaybackSession::PausePreviewResult PlaybackSession::pausePlayback(
    std::optional<double> requestedChartSeconds)
{
    {
        const BassMixer::Lock lock(masterMixer_);
        chartPositionSeconds_ = currentChartSecondsLocked();
        hostPausePositionSeconds_ = requestedChartSeconds && std::isfinite(*requestedChartSeconds)
            ? *requestedChartSeconds
            : chartPositionSeconds_;
        scheduler_.cancelLocked();
        if (musicVoice_) {
            musicVoice_->pause();
        }
        if (auto* hold = soundVoice(SoundKind::Touchhold)) {
            hold->pause();
        }
        playbackPhase_ = Phase::Paused;
        ++continuityEpoch_;
    }
    log(QStringLiteral("paused"));
    return {musicVoice_ != nullptr, chartPositionSeconds_, retainedMode(), retainedMusicState()};
}

double PlaybackSession::resumePlayback(std::optional<double> requestedChartSeconds)
{
    // Compare host coordinates with each other, not with the independent native clock.
    // The resume request carries its target even if an earlier queued seek became stale.
    if (requestedChartSeconds && std::isfinite(*requestedChartSeconds)
        && std::abs(*requestedChartSeconds - hostPausePositionSeconds_) > 1.0e-6) {
        return seekPlayback(*requestedChartSeconds, true);
    }
    const double hostPausePosition = hostPausePositionSeconds_;
    preparePlayback(chartPositionSeconds_, true, playbackRate_);
    commitPlayback();
    hostPausePositionSeconds_ = hostPausePosition;
    return chartPositionSeconds_;
}

double PlaybackSession::seekPlayback(double chartSeconds, bool continuePlaying)
{
    preparePlayback(chartSeconds, false, playbackRate_);
    if (continuePlaying) {
        commitPlayback();
    } else {
        playbackPhase_ = Phase::Paused;
    }
    return chartPositionSeconds_;
}

void PlaybackSession::resetPlayback(double chartSeconds)
{
    const BassMixer::Lock lock(masterMixer_);
    setPositionLocked(chartSeconds, false);
    hostPausePositionSeconds_ = chartPositionSeconds_;
}

PlaybackSession::RetainedPlaybackMode PlaybackSession::retainedMode() const
{
    if (playbackPhase_ != Phase::Paused) {
        return RetainedPlaybackMode::None;
    }
    return masterMixer_.isOpen() ? RetainedPlaybackMode::PausedExact : RetainedPlaybackMode::PausedAnchored;
}

PlaybackSession::RetainedBgmState PlaybackSession::retainedMusicState() const
{
    if (!musicAsset_) {
        return RetainedBgmState::NoneLoaded;
    }
    return QFileInfo::exists(musicAsset_->path) ? RetainedBgmState::LoadedUsable
                                                : RetainedBgmState::MissingOnDiskIgnored;
}

void PlaybackSession::invalidateOutputDevice(std::optional<double> cutoffChartSeconds)
{
    if (outputCutoff_) {
        outputCutoff_->disarm();
    }
    try {
        const BassMixer::Lock lock(masterMixer_);
        chartPositionSeconds_ = cutoffChartSeconds.value_or(currentChartSecondsLocked());
        scheduler_.cancelLocked();
        clearVoices();
    } catch (...) {
        scheduler_.cancel();
        clearVoices();
        if (cutoffChartSeconds) {
            chartPositionSeconds_ = *cutoffChartSeconds;
        }
    }
    playbackPhase_ = Phase::Paused;
    if (cutoffChartSeconds) {
        hostPausePositionSeconds_ = chartPositionSeconds_;
    }
    masterMixer_.close();
    log(QStringLiteral("output_invalidated"));
}

void PlaybackSession::setOutputDeviceId(const QString& id)
{
    if (outputDeviceId_ == id.trimmed()) {
        return;
    }
    outputDeviceId_ = id.trimmed();
    invalidateOutputDevice();
}

void PlaybackSession::drainDiagnostics()
{
    const int error = scheduler_.takeCallbackError();
    if (error) {
        lastErrorCode_ = error;
        log(QStringLiteral("voice_action_failed"));
    }
}

double PlaybackSession::musicChartPosition() const
{
    return musicVoice_ ? musicVoice_->sourceSeconds() - backgroundOffsetSeconds_ : chartPositionSeconds_;
}

bool PlaybackSession::audition(const QString& kind, double gain)
{
    if (!assetsLoaded_) {
        loadAssets();
    }
    if (!ensureOutput()) {
        return false;
    }
    const BassMixer::Lock lock(masterMixer_);
    auto* sound = soundVoice(soundKindFromName(kind));
    return sound && sound->trigger(gain);
}

void PlaybackSession::stopAll()
{
    const BassMixer::Lock lock(masterMixer_);
    chartPositionSeconds_ = currentChartSecondsLocked();
    scheduler_.cancelLocked();
    if (musicVoice_) {
        musicVoice_->pause();
    }
    for (auto& sound : soundVoices_) {
        if (sound) {
            sound->pause();
        }
    }
    playbackPhase_ = Phase::Stopped;
}

void PlaybackSession::prepareForShutdown()
{
    if (playbackPhase_ == Phase::Closed) {
        return;
    }
    invalidateOutputDevice();
    assetCache_.clear();
    musicAsset_.reset();
    soundAssets_.fill({});
    playbackPhase_ = Phase::Closed;
}

int PlaybackSession::renderFrames(float* samples, int frames)
{
    if (outputMode_ != OutputMode::Decode || !masterMixer_.isOpen() || frames <= 0) {
        return 0;
    }
    const DWORD decodedBytes = BASS_ChannelGetData(
        masterMixer_.handle(), samples, static_cast<DWORD>(frames * 2 * sizeof(float)) | BASS_DATA_FLOAT);
    return decodedBytes == static_cast<DWORD>(-1) ? 0 : static_cast<int>(decodedBytes / (2 * sizeof(float)));
}

miacode::audio::AudioHealthSample PlaybackSession::sampleHealth()
{
    drainDiagnostics();
    masterMixer_.drainDiagnostics(transactionId_);
    if (playbackPhase_ == Phase::Playing && masterMixer_.isOpen() && musicVoice_
        && BASS_ChannelIsActive(masterMixer_.handle()) == BASS_ACTIVE_PLAYING) {
        double expectedSourceSeconds = 0.0;
        double observedSourceSeconds = 0.0;
        {
            const BassMixer::Lock lock(masterMixer_);
            expectedSourceSeconds = currentChartSecondsLocked() + backgroundOffsetSeconds_;
            observedSourceSeconds = musicVoice_->sourceSeconds();
        }
        // Native source failure is recovered through the same complete transport transition as seek.
        if (expectedSourceSeconds >= 0.1 && expectedSourceSeconds < musicVoice_->durationSeconds() - 0.1
            && (!std::isfinite(observedSourceSeconds)
                || std::abs(expectedSourceSeconds - observedSourceSeconds) > 0.1 * playbackRate_)) {
            const double recoveredChartSeconds = std::isfinite(observedSourceSeconds)
                ? observedSourceSeconds - backgroundOffsetSeconds_
                : expectedSourceSeconds - backgroundOffsetSeconds_;
            try {
                seekPlayback(recoveredChartSeconds, true);
                log(QStringLiteral("sync_recovered"),
                    QStringLiteral("expected_source=%1 observed_source=%2")
                        .arg(expectedSourceSeconds)
                        .arg(observedSourceSeconds));
            } catch (...) {
                lastErrorCode_ = musicVoice_ ? musicVoice_->errorCode() : BASS_ERROR_UNKNOWN;
                invalidateOutputDevice(recoveredChartSeconds);
                log(QStringLiteral("recovery_failed"));
            }
        }
    }
    miacode::audio::AudioHealthSample sample;
    sample.sampledAtMs = monotonicNs() / 1000000;
    sample.continuityEpoch = continuityEpoch_;
    sample.bgmPlaybackRate = playbackRate_;
    if (!masterMixer_.isOpen()) {
        return sample;
    }
    sample.mixerActivity = channelActivity(BASS_ChannelIsActive(masterMixer_.handle()));
    sample.backgroundActivity = musicVoice_
        ? channelActivity(BASS_Mixer_ChannelIsActive(musicVoice_->sourceHandle()))
        : miacode::audio::health::ChannelActivity::Stopped;
    sample.bgmRawSecond = musicVoice_ ? musicVoice_->sourceSeconds() : -1.0;
    BASS_INFO deviceInfo{};
    const auto outputDeviceIndex = masterMixer_.deviceIndex();
    const DWORD previousDeviceIndex = BASS_GetDevice();
    if (outputDeviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(outputDeviceIndex))
        && BASS_GetInfo(&deviceInfo)) {
        sample.buffer.minBufferMs = deviceInfo.minbuf;
        sample.buffer.initLatencyMs = deviceInfo.latency;
        sample.buffer.deviceFreq = deviceInfo.freq;
    }
    if (previousDeviceIndex != static_cast<DWORD>(-1)) {
        BASS_SetDevice(previousDeviceIndex);
    }
    sample.buffer.configBufferMs = BASS_GetConfig(BASS_CONFIG_BUFFER);
    sample.buffer.updatePeriodMs = BASS_GetConfig(BASS_CONFIG_UPDATEPERIOD);
    sample.buffer.updateThreads = BASS_GetConfig(BASS_CONFIG_UPDATETHREADS);
    const DWORD bufferedBytes = BASS_ChannelGetData(masterMixer_.handle(), nullptr, BASS_DATA_AVAILABLE);
    if (bufferedBytes != static_cast<DWORD>(-1)) {
        sample.buffer.bufferedBytes = bufferedBytes;
        sample.buffer.bufferedMs =
            static_cast<qint64>(bufferedBytes / masterMixer_.bytesPerSecond() * 1000.0);
    }
    log(QStringLiteral("health"),
        QStringLiteral("chart=%1 source=%2 triggered=%3")
            .arg(chartPosition())
            .arg(sample.bgmRawSecond)
            .arg(scheduler_.triggeredActionCount()));
    return sample;
}

} // namespace miacode::audio
