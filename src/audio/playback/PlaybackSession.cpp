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

double clampRate(double rate)
{
    return std::clamp(std::isfinite(rate) ? rate : 1.0, 0.25, 2.0);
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
    : cutoff_(std::move(cutoff)), outputMode_(mode)
{
    BassRuntime::initialize(&lastErrorCode_);
}

PlaybackSession::~PlaybackSession()
{
    try {
        prepareForShutdown();
    } catch (...) {
        if (cutoff_) {
            cutoff_->disarm();
        }
        scheduler_.cancel();
        clearVoices();
        mixer_.close();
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
            .arg(static_cast<int>(phase_))
            .arg(mixer_.isOpen() ? QStringLiteral("ready") : QStringLiteral("silent"))
            .arg(position_, 0, 'f', 6)
            .arg(playbackRate_)
            .arg(lastErrorCode_)
            .arg(detail));
}

std::shared_ptr<const AudioAsset> PlaybackSession::loadAsset(const QString& path, bool normalize)
{
    if (path.isEmpty()) {
        return {};
    }
    const QString stamp = fs::fileContentStamp(path);
    if (stamp.isEmpty()) {
        return {};
    }
    const auto cached = assetCache_.constFind(path);
    if (cached != assetCache_.cend() && cached->stamp == stamp) {
        return cached->asset;
    }
    const auto asset = AudioAsset::load(path, normalize);
    if (asset) {
        assetCache_.insert(path, {stamp, asset});
    } else {
        assetCache_.remove(path);
    }
    return asset;
}

void PlaybackSession::loadAssets()
{
    const QString soundDirectory = preview_sfx::resolveSfxDirectory();
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        soundAssets_[index] = loadAsset(
            preview_sfx::assetFilePathForKind(soundDirectory, soundKindName(static_cast<SoundKind>(index))),
            false);
    }
    musicAsset_ = loadAsset(musicPath_, true);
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
    for (auto& sound : voices_) {
        sound.reset();
    }
    music_.reset();
}

bool PlaybackSession::ensureOutput()
{
    if (!musicPath_.isEmpty() && !musicAsset_) {
        lastErrorCode_ = BASS_ERROR_FILEOPEN;
        log(QStringLiteral("music_asset_unavailable"), musicPath_);
        return false;
    }
    if (mixer_.isOpen()) {
        if (mixer_.ensureRunning()) {
            return true;
        }
        lastErrorCode_ = mixer_.errorCode();
        invalidateOutputDevice();
    }
    const bool opened = outputMode_ == OutputMode::Decode
        ? mixer_.openDecode()
        : (outputMode_ == OutputMode::Realtime && mixer_.open(outputDeviceId_));
    if (!opened) {
        lastErrorCode_ = mixer_.errorCode();
        log(QStringLiteral("output_unavailable"));
        return false;
    }
    bool musicReady = true;
    std::array<int, kSoundCount> voiceErrors{};
    {
        const BassMixer::Lock lock(mixer_);
        for (std::size_t index = 0; index < kSoundCount; ++index) {
            if (!soundAssets_[index]) {
                continue;
            }
            auto sound = std::make_unique<BassVoice>();
            if (sound->open(soundAssets_[index], mixer_.handle(), false)) {
                voices_[index] = std::move(sound);
            } else {
                voiceErrors[index] = sound->errorCode();
            }
        }
        if (musicAsset_) {
            music_ = std::make_unique<BassVoice>();
            musicReady =
                music_->open(musicAsset_, mixer_.handle(), true) && music_->setPlaybackRate(playbackRate_);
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
        lastErrorCode_ = music_ ? music_->errorCode() : static_cast<int>(BASS_ErrorGetCode());
        clearVoices();
        mixer_.close();
        log(QStringLiteral("music_unavailable"));
        return false;
    }
    if (cutoff_ && outputMode_ == OutputMode::Realtime) {
        cutoff_->arm(mixer_.handle(), mixer_.deviceIndex());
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
        if (voices_[index]) {
            voices_[index]->setGain(
                previewSfxVolumeForKind(settings_, soundKindName(static_cast<SoundKind>(index))));
        }
    }
    if (music_) {
        music_->setGain(previewTrackVolume(settings_));
    }
}

void PlaybackSession::rebuildProgram()
{
    program_ = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
}

void PlaybackSession::setChartPath(const QString& path)
{
    const QString trackPath = chart_assets::resolveTrackPath(path);
    const QString stamp = fs::fileContentStamp(trackPath);
    if (chartPath_ == path && musicPath_ == trackPath && musicStamp_ == stamp) {
        return;
    }
    stopAll();
    invalidateOutputDevice();
    chartPath_ = path;
    musicPath_ = trackPath;
    musicStamp_ = stamp;
    assetsLoaded_ = false;
}

void PlaybackSession::reloadAssets(const AudioSettings& settings)
{
    const bool wasPlaying = phase_ == Phase::Playing;
    const double savedSecond = chartPosition();
    stopAll();
    settings_ = settings;
    settings_.normalize();
    {
        const BassMixer::Lock lock(mixer_);
        clearVoices();
    }
    // Asset I/O and normalization never hold the output mixer lock.
    musicPath_ = chart_assets::resolveTrackPath(chartPath_);
    musicStamp_ = fs::fileContentStamp(musicPath_);
    loadAssets();
    if (mixer_.isOpen()) {
        if (cutoff_) {
            cutoff_->disarm();
        }
        mixer_.close();
    }
    ensureOutput();
    rebuildProgram();
    if (wasPlaying) {
        startPlayback(savedSecond, true, playbackRate_);
    }
    log(QStringLiteral("assets_loaded"));
}

void PlaybackSession::setBackgroundOffset(double offsetSeconds)
{
    const double offset = std::isfinite(offsetSeconds) ? offsetSeconds : 0.0;
    if (backgroundOffsetSeconds_ == offset) {
        return;
    }
    const bool wasPlaying = phase_ == Phase::Playing;
    const double second = chartPosition();
    const double pauseAnchor = pauseAnchor_;
    backgroundOffsetSeconds_ = offset;
    seekPlayback(second, wasPlaying);
    if (!wasPlaying) {
        pauseAnchor_ = pauseAnchor;
    }
}

void PlaybackSession::setPlaybackRate(double rate)
{
    changePlaybackRate(rate, chartPosition());
}

void PlaybackSession::changePlaybackRate(double rate, double chartSecond)
{
    const double clampedRate = clampRate(rate);
    if (playbackRate_ == clampedRate) {
        return;
    }
    const bool wasPlaying = phase_ == Phase::Playing;
    const double second = mixer_.isOpen() ? chartPosition() : chartSecond;
    const double pauseAnchor = pauseAnchor_;
    pausePlayback();
    playbackRate_ = clampedRate;
    rebuildProgram();
    {
        const BassMixer::Lock lock(mixer_);
        if (music_ && !music_->setPlaybackRate(playbackRate_)) {
            lastErrorCode_ = music_->errorCode();
            throw std::runtime_error("BASS tempo update failed");
        }
        setPositionLocked(second, false);
        if (wasPlaying) {
            startLocked(false);
        }
    }
    if (!wasPlaying) {
        pauseAnchor_ = pauseAnchor;
    }
    log(QStringLiteral("rate_changed"));
}

void PlaybackSession::applyLevels(const AudioSettings& settings)
{
    const bool rebuild = settings.mineSfxEnabled != settings_.mineSfxEnabled
        || settings.breakSlideTailCheerMuted != settings_.breakSlideTailCheerMuted;
    settings_ = settings;
    settings_.normalize();
    AudioProgram nextProgram;
    if (rebuild) {
        nextProgram = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
    }
    {
        const BassMixer::Lock lock(mixer_);
        applyGainsLocked();
        if (rebuild) {
            scheduler_.cancelLocked();
            std::swap(program_, nextProgram);
            if (phase_ == Phase::Playing) {
                restoreTouchholdLocked(positionLocked());
                scheduleLocked(false);
            }
        }
    }
}

void PlaybackSession::configureTimeline(
    const QVector<TimelineNoteMarker>& notes, double rate, const PreviewTimingSettings& timing)
{
    setPlaybackRate(rate);
    PreviewTimingSettings normalizedTiming = timing;
    normalizedTiming.normalize();
    if (notes.constData() == notes_.constData() && notes.size() == notes_.size()
        && previewTimingSettingsEqual(timing_, normalizedTiming)) {
        return;
    }
    notes_ = notes;
    timing_ = normalizedTiming;
    AudioProgram nextProgram = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
    {
        const BassMixer::Lock lock(mixer_);
        scheduler_.cancelLocked();
        std::swap(program_, nextProgram);
        if (phase_ == Phase::Playing) {
            restoreTouchholdLocked(positionLocked());
            scheduleLocked(false);
        }
    }
}

void PlaybackSession::clearTimeline()
{
    const BassMixer::Lock lock(mixer_);
    scheduler_.cancelLocked();
    notes_.clear();
    program_ = {};
    if (auto* hold = voice(SoundKind::Touchhold)) {
        hold->pause();
    }
    if (phase_ == Phase::Playing) {
        scheduleLocked(false);
    }
}

double PlaybackSession::positionLocked() const
{
    return phase_ == Phase::Playing && mixer_.isOpen() ? clock_.chartSecondsAt(mixer_.decodePosition())
                                                       : position_;
}

double PlaybackSession::chartPosition() const
{
    const BassMixer::Lock lock(mixer_);
    return positionLocked();
}

void PlaybackSession::setPositionLocked(double second, bool preserveMusic)
{
    second = std::isfinite(second) ? second : 0.0;
    scheduler_.cancelLocked();
    for (auto& sound : voices_) {
        if (sound) {
            sound->pause();
        }
    }
    if (music_) {
        music_->pause();
        if (!preserveMusic && !music_->seek(std::max(0.0, second + backgroundOffsetSeconds_))) {
            lastErrorCode_ = music_->errorCode();
            throw std::runtime_error("BASS music seek failed");
        }
    }
    position_ = std::isfinite(second) ? second : 0.0;
    ++continuityEpoch_;
    phase_ = Phase::Paused;
}

double PlaybackSession::preparePlayback(double second, bool resumeFromPause, double rate)
{
    commitMonotonicNs_ = 0;
    const QString trackPath = chart_assets::resolveTrackPath(chartPath_);
    if (!trackPath.isEmpty() && (trackPath != musicPath_ || fs::fileContentStamp(trackPath) != musicStamp_)) {
        setChartPath(chartPath_);
    }
    const bool preserveMusic = resumeFromPause && phase_ == Phase::Paused && mixer_.isRunning()
        && std::abs(position_ - second) <= 0.002 && playbackRate_ == clampRate(rate);
    if (!assetsLoaded_ || (!musicPath_.isEmpty() && !musicAsset_)) {
        loadAssets();
    }
    ensureOutput();
    if (playbackRate_ != clampRate(rate)) {
        pausePlayback();
        playbackRate_ = clampRate(rate);
        rebuildProgram();
    }
    {
        const BassMixer::Lock lock(mixer_);
        if (music_ && !music_->setPlaybackRate(playbackRate_)) {
            lastErrorCode_ = music_->errorCode();
            throw std::runtime_error("BASS tempo prepare failed");
        }
        setPositionLocked(second, preserveMusic);
    }
    includeCurrentOnCommit_ = !resumeFromPause;
    pauseAnchor_ = position_;
    phase_ = Phase::Prepared;
    log(QStringLiteral("prepared"));
    return position_;
}

void PlaybackSession::restoreTouchholdLocked(double second)
{
    auto* hold = voice(SoundKind::Touchhold);
    if (!hold) {
        return;
    }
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
    if (!mixer_.isOpen()) {
        return;
    }
    const double second = positionLocked();
    std::vector<ScheduledVoiceAction> actions;
    actions.reserve(static_cast<std::size_t>(program_.events.size()) + 1);
    for (const auto& event : program_.events) {
        if (event.chartSeconds < second - 1.0e-6
            || (!includeCurrent && event.chartSeconds <= second + 1.0e-6)) {
            continue;
        }
        actions.push_back({event.chartSeconds, voice(event.sound), event.action == SoundEvent::Action::Pause,
            true, event.gain, event.sourceSeconds});
    }
    if (music_ && second + backgroundOffsetSeconds_ < 0.0) {
        actions.push_back({-backgroundOffsetSeconds_, music_.get(), false, false, 1.0, 0.0});
    }
    const ClockMapping scheduleClock{second, playbackRate_, mixer_.decodePosition(), mixer_.bytesPerSecond()};
    if (!scheduler_.installSyncsLocked(mixer_, scheduleClock, actions)) {
        if (music_) {
            music_->pause();
        }
        phase_ = Phase::Paused;
        throw std::runtime_error("BASS audio program scheduling failed");
    }
}

void PlaybackSession::startLocked(bool includeCurrent)
{
    clock_ = {
        position_, playbackRate_, mixer_.decodePosition(), mixer_.isOpen() ? mixer_.bytesPerSecond() : 1.0};
    // All sources resume against this one decode position while the mixer is locked.
    if (music_ && position_ + backgroundOffsetSeconds_ >= 0.0
        && position_ + backgroundOffsetSeconds_ < music_->durationSeconds() && !music_->play()) {
        lastErrorCode_ = music_->errorCode();
        throw std::runtime_error("BASS music resume failed");
    }
    phase_ = Phase::Playing;
    restoreTouchholdLocked(position_);
    scheduleLocked(includeCurrent);
    commitMonotonicNs_ = monotonicNs();
}

void PlaybackSession::commitPlayback()
{
    if (phase_ != Phase::Prepared) {
        commitMonotonicNs_ = 0;
        return;
    }
    {
        const BassMixer::Lock lock(mixer_);
        startLocked(includeCurrentOnCommit_);
    }
    log(QStringLiteral("started"));
}

void PlaybackSession::cancelPreparedPlayback()
{
    if (phase_ == Phase::Prepared) {
        phase_ = Phase::Paused;
    }
}

double PlaybackSession::startPlayback(double second, bool resumeFromPause, double rate)
{
    preparePlayback(second, resumeFromPause, rate);
    commitPlayback();
    return position_;
}

PlaybackSession::PausePreviewResult PlaybackSession::pausePlayback(std::optional<double> targetSecond)
{
    {
        const BassMixer::Lock lock(mixer_);
        position_ = positionLocked();
        pauseAnchor_ = targetSecond && std::isfinite(*targetSecond) ? *targetSecond : position_;
        scheduler_.cancelLocked();
        if (music_) {
            music_->pause();
        }
        if (auto* hold = voice(SoundKind::Touchhold)) {
            hold->pause();
        }
        phase_ = Phase::Paused;
        ++continuityEpoch_;
    }
    log(QStringLiteral("paused"));
    return {music_ != nullptr, position_, retainedMode(), retainedMusicState()};
}

double PlaybackSession::resumePlayback(std::optional<double> targetSecond)
{
    // Compare host coordinates with each other, not with the independent native clock.
    // The resume request carries its target even if an earlier queued seek became stale.
    if (targetSecond && std::isfinite(*targetSecond) && std::abs(*targetSecond - pauseAnchor_) > 1.0e-6) {
        return seekPlayback(*targetSecond, true);
    }
    const double pauseAnchor = pauseAnchor_;
    preparePlayback(position_, true, playbackRate_);
    commitPlayback();
    pauseAnchor_ = pauseAnchor;
    return position_;
}

double PlaybackSession::seekPlayback(double second, bool continuePlaying)
{
    preparePlayback(second, false, playbackRate_);
    if (continuePlaying) {
        commitPlayback();
    } else {
        phase_ = Phase::Paused;
    }
    return position_;
}

void PlaybackSession::resetPlayback(double second)
{
    const BassMixer::Lock lock(mixer_);
    setPositionLocked(second, false);
    pauseAnchor_ = position_;
}

PlaybackSession::RetainedPlaybackMode PlaybackSession::retainedMode() const
{
    if (phase_ != Phase::Paused) {
        return RetainedPlaybackMode::None;
    }
    return mixer_.isOpen() ? RetainedPlaybackMode::PausedExact : RetainedPlaybackMode::PausedAnchored;
}

PlaybackSession::RetainedBgmState PlaybackSession::retainedMusicState() const
{
    if (!musicAsset_) {
        return RetainedBgmState::NoneLoaded;
    }
    return QFileInfo::exists(musicAsset_->path) ? RetainedBgmState::LoadedUsable
                                                : RetainedBgmState::MissingOnDiskIgnored;
}

void PlaybackSession::invalidateOutputDevice(std::optional<double> cutoffSecond)
{
    if (cutoff_) {
        cutoff_->disarm();
    }
    try {
        const BassMixer::Lock lock(mixer_);
        position_ = cutoffSecond.value_or(positionLocked());
        scheduler_.cancelLocked();
        clearVoices();
    } catch (...) {
        scheduler_.cancel();
        clearVoices();
        if (cutoffSecond) {
            position_ = *cutoffSecond;
        }
    }
    phase_ = Phase::Paused;
    if (cutoffSecond) {
        pauseAnchor_ = position_;
    }
    mixer_.close();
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
    return music_ ? music_->sourceSeconds() - backgroundOffsetSeconds_ : position_;
}

bool PlaybackSession::audition(const QString& kind, double gain)
{
    if (!assetsLoaded_) {
        loadAssets();
    }
    if (!ensureOutput()) {
        return false;
    }
    const BassMixer::Lock lock(mixer_);
    auto* sound = voice(soundKindFromName(kind));
    return sound && sound->trigger(gain);
}

void PlaybackSession::stopAll()
{
    const BassMixer::Lock lock(mixer_);
    position_ = positionLocked();
    scheduler_.cancelLocked();
    if (music_) {
        music_->pause();
    }
    for (auto& sound : voices_) {
        if (sound) {
            sound->pause();
        }
    }
    phase_ = Phase::Stopped;
}

void PlaybackSession::prepareForShutdown()
{
    if (phase_ == Phase::Closed) {
        return;
    }
    invalidateOutputDevice();
    assetCache_.clear();
    musicAsset_.reset();
    soundAssets_.fill({});
    phase_ = Phase::Closed;
}

int PlaybackSession::renderFrames(float* samples, int frames)
{
    if (outputMode_ != OutputMode::Decode || !mixer_.isOpen() || frames <= 0) {
        return 0;
    }
    const DWORD decodedBytes = BASS_ChannelGetData(
        mixer_.handle(), samples, static_cast<DWORD>(frames * 2 * sizeof(float)) | BASS_DATA_FLOAT);
    return decodedBytes == static_cast<DWORD>(-1) ? 0 : static_cast<int>(decodedBytes / (2 * sizeof(float)));
}

miacode::audio::AudioHealthSample PlaybackSession::sampleHealth()
{
    drainDiagnostics();
    mixer_.drainDiagnostics(transactionId_);
    if (phase_ == Phase::Playing && mixer_.isOpen() && music_
        && BASS_ChannelIsActive(mixer_.handle()) == BASS_ACTIVE_PLAYING) {
        double expected = 0.0;
        double observed = 0.0;
        {
            const BassMixer::Lock lock(mixer_);
            expected = positionLocked() + backgroundOffsetSeconds_;
            observed = music_->sourceSeconds();
        }
        // Native source failure is recovered through the same complete transport transition as seek.
        if (expected >= 0.1 && expected < music_->durationSeconds() - 0.1
            && (!std::isfinite(observed) || std::abs(expected - observed) > 0.1 * playbackRate_)) {
            const double recoveredSecond = std::isfinite(observed) ? observed - backgroundOffsetSeconds_
                                                                   : expected - backgroundOffsetSeconds_;
            try {
                seekPlayback(recoveredSecond, true);
                log(QStringLiteral("sync_recovered"),
                    QStringLiteral("expected_source=%1 observed_source=%2").arg(expected).arg(observed));
            } catch (...) {
                lastErrorCode_ = music_ ? music_->errorCode() : BASS_ERROR_UNKNOWN;
                invalidateOutputDevice(recoveredSecond);
                log(QStringLiteral("recovery_failed"));
            }
        }
    }
    miacode::audio::AudioHealthSample sample;
    sample.sampledAtMs = monotonicNs() / 1000000;
    sample.continuityEpoch = continuityEpoch_;
    sample.bgmPlaybackRate = playbackRate_;
    if (!mixer_.isOpen()) {
        return sample;
    }
    sample.mixerActivity = channelActivity(BASS_ChannelIsActive(mixer_.handle()));
    sample.backgroundActivity = music_ ? channelActivity(BASS_Mixer_ChannelIsActive(music_->sourceHandle()))
                                       : miacode::audio::health::ChannelActivity::Stopped;
    sample.bgmRawSecond = music_ ? music_->sourceSeconds() : -1.0;
    BASS_INFO info{};
    const auto deviceIndex = mixer_.deviceIndex();
    const DWORD previousDevice = BASS_GetDevice();
    if (deviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(deviceIndex)) && BASS_GetInfo(&info)) {
        sample.buffer.minBufferMs = info.minbuf;
        sample.buffer.initLatencyMs = info.latency;
        sample.buffer.deviceFreq = info.freq;
    }
    if (previousDevice != static_cast<DWORD>(-1)) {
        BASS_SetDevice(previousDevice);
    }
    sample.buffer.configBufferMs = BASS_GetConfig(BASS_CONFIG_BUFFER);
    sample.buffer.updatePeriodMs = BASS_GetConfig(BASS_CONFIG_UPDATEPERIOD);
    sample.buffer.updateThreads = BASS_GetConfig(BASS_CONFIG_UPDATETHREADS);
    const DWORD bufferedBytes = BASS_ChannelGetData(mixer_.handle(), nullptr, BASS_DATA_AVAILABLE);
    if (bufferedBytes != static_cast<DWORD>(-1)) {
        sample.buffer.bufferedBytes = bufferedBytes;
        sample.buffer.bufferedMs = static_cast<qint64>(bufferedBytes / mixer_.bytesPerSecond() * 1000.0);
    }
    log(QStringLiteral("health"),
        QStringLiteral("chart=%1 source=%2 triggered=%3")
            .arg(chartPosition())
            .arg(sample.bgmRawSecond)
            .arg(scheduler_.triggeredActionCount()));
    return sample;
}

} // namespace miacode::audio
