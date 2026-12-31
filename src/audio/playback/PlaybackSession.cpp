#include "audio/playback/PlaybackSession.h"

#include "audio/MixFormat.h"
#include "audio/bass/BassOutputCutoff.h"
#include "audio/bass/BassRuntime.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/FileContentStamp.h"
#include "core/chart/ChartAssetPaths.h"
#include "core/scene/PreviewSfxAssets.h"

#include <QFileInfo>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "bass.h"
#include "bassmix.h"

namespace miacode::audio {
namespace {

constexpr double kMinPlaybackRate = 0.25;
constexpr double kMaxPlaybackRate = 2.0;
constexpr double kScheduleEpsilonSeconds = 1.0e-6;
constexpr double kResumePreserveToleranceSeconds = 0.002;
constexpr double kDriftRecoveryMarginSeconds = 0.1;
constexpr double kScheduleAheadSeconds = 2.0;
constexpr auto kOutputStallTimeout = std::chrono::seconds(1);
constexpr qint64 kNsPerMs = 1'000'000;

qint64 monotonicNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

double clampPlaybackRate(double rate) {
    return std::clamp(std::isfinite(rate) ? rate : 1.0, kMinPlaybackRate, kMaxPlaybackRate);
}

double sanitizeSecond(double second) {
    return std::isfinite(second) ? second : 0.0;
}

health::ChannelActivity toChannelActivity(DWORD bassState) {
    switch (bassState) {
    case BASS_ACTIVE_PLAYING:
        return health::ChannelActivity::Playing;
    case BASS_ACTIVE_STALLED:
        return health::ChannelActivity::Stalled;
    case BASS_ACTIVE_PAUSED:
        return health::ChannelActivity::Paused;
    case BASS_ACTIVE_PAUSED_DEVICE:
        return health::ChannelActivity::PausedDevice;
    default:
        return health::ChannelActivity::Stopped;
    }
}

} // namespace

// --- Lifecycle & output ---

PlaybackSession::PlaybackSession(OutputMode mode, std::shared_ptr<BassOutputCutoff> cutoff)
    : cutoff_(cutoff ? std::move(cutoff) : std::make_shared<BassOutputCutoff>()), outputMode_(mode) {
    BassRuntime::initialize(&lastErrorCode_);
}

PlaybackSession::~PlaybackSession() {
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

void PlaybackSession::reloadAssets(const AudioSettings& settings) {
    const Phase previousPhase = phase_;
    const double savedSecond = chartPosition();
    const double savedPauseAnchor = pauseAnchor_;

    stopAll();
    settings_ = settings;
    settings_.normalize();

    // Asset disk reads and peak normalization run outside the mixer lock.
    musicPath_ = chart_assets::resolveTrackPath(chartPath_);
    musicStamp_ = fs::fileContentStamp(musicPath_);
    loadAssets();

    // Start the silent mixer while a document loads. An empty editor and a cut
    // route stay idle until the next explicit playback request.
    if (outputMode_ != OutputMode::Realtime || !chartPath_.isEmpty() || mixer_.isOpen()
        || previousPhase == Phase::Playing || previousPhase == Phase::Prepared) {
        ensureOutput(true);
    }
    rebuildProgram();

    if (previousPhase == Phase::Playing || previousPhase == Phase::Prepared || previousPhase == Phase::Paused) {
        const BassMixer::Lock lock(mixer_);
        setPositionLocked(savedSecond, false);
        pauseAnchor_ = savedPauseAnchor;
        if (previousPhase == Phase::Playing) {
            startLocked(false);
        } else {
            phase_ = previousPhase;
        }
    }
    log(QStringLiteral("assets_loaded"));
}

void PlaybackSession::setOutputDeviceId(const QString& deviceId) {
    const QString trimmed = deviceId.trimmed();
    if (outputDeviceId_ == trimmed) {
        return;
    }
    outputDeviceId_ = trimmed;
    invalidateOutputDevice();
}

void PlaybackSession::invalidateOutputDevice(std::optional<double> cutoffSecond) {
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
        } else if (phase_ == Phase::Playing && mixer_.isOpen()) {
            position_ = clock_.chartSecondsAt(lastMixerPosition_);
        }
    }

    phase_ = Phase::Paused;
    if (cutoffSecond) {
        pauseAnchor_ = position_;
    }
    mixer_.close();
    log(QStringLiteral("output_invalidated"));
}

void PlaybackSession::prepareForShutdown() {
    if (phase_ == Phase::Closed) {
        return;
    }

    invalidateOutputDevice();
    assetCache_.clear();
    musicAsset_.reset();
    soundAssets_.fill({});
    phase_ = Phase::Closed;
}

int PlaybackSession::renderFrames(float* samples, int frames) {
    if (outputMode_ != OutputMode::Decode || !mixer_.isOpen() || frames <= 0) {
        return 0;
    }

    const DWORD requestedBytes = static_cast<DWORD>(frames * kMixFrameBytes);
    const DWORD decodedBytes = BASS_ChannelGetData(mixer_.handle(), samples, requestedBytes | BASS_DATA_FLOAT);
    return decodedBytes == static_cast<DWORD>(-1) ? 0 : static_cast<int>(decodedBytes / kMixFrameBytes);
}

// --- Configuration ---

void PlaybackSession::setChartPath(const QString& path) {
    const QString trackPath = chart_assets::resolveTrackPath(path);
    const QString stamp = fs::fileContentStamp(trackPath);
    if (chartPath_ == path && musicPath_ == trackPath && musicStamp_ == stamp) {
        return;
    }

    stopAll();
    if (path.isEmpty()) {
        invalidateOutputDevice();
    } else {
        const BassMixer::Lock lock(mixer_);
        clearVoices();
    }
    phase_ = Phase::Stopped;
    chartPath_ = path;
    musicPath_ = trackPath;
    musicStamp_ = stamp;
    assetsLoaded_ = false;
}

void PlaybackSession::setBackgroundOffset(double offsetSeconds) {
    const double sanitizedOffset = sanitizeSecond(offsetSeconds);
    if (backgroundOffsetSeconds_ == sanitizedOffset) {
        return;
    }

    const bool wasPlaying = phase_ == Phase::Playing;
    const double currentSecond = chartPosition();
    const double savedPauseAnchor = pauseAnchor_;

    backgroundOffsetSeconds_ = sanitizedOffset;
    seekPlayback(currentSecond, wasPlaying);

    if (!wasPlaying) {
        pauseAnchor_ = savedPauseAnchor;
    }
}

void PlaybackSession::setPlaybackRate(double rate) {
    changePlaybackRate(rate, chartPosition());
}

void PlaybackSession::changePlaybackRate(double rate, double chartSecond) {
    const double clampedRate = clampPlaybackRate(rate);
    if (playbackRate_ == clampedRate) {
        return;
    }

    const bool wasPlaying = phase_ == Phase::Playing;
    const double pivotSecond = mixer_.isOpen() ? chartPosition() : chartSecond;
    const double savedPauseAnchor = pauseAnchor_;

    pausePlayback();
    playbackRate_ = clampedRate;
    rebuildProgram();

    {
        const BassMixer::Lock lock(mixer_);
        if (music_ && !music_->setPlaybackRate(playbackRate_)) {
            lastErrorCode_ = music_->errorCode();
            throw std::runtime_error("BASS tempo update failed");
        }
        setPositionLocked(pivotSecond, false);
        if (wasPlaying) {
            startLocked(false);
        }
    }

    if (!wasPlaying) {
        pauseAnchor_ = savedPauseAnchor;
    }
    log(QStringLiteral("rate_changed"));
}

void PlaybackSession::applyLevels(const AudioSettings& settings) {
    const bool needsProgramRebuild = settings.mineSfxEnabled != settings_.mineSfxEnabled
        || settings.breakSlideTailCheerMuted != settings_.breakSlideTailCheerMuted;

    settings_ = settings;
    settings_.normalize();

    AudioProgram nextProgram;
    if (needsProgramRebuild) {
        nextProgram = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
    }

    const BassMixer::Lock lock(mixer_);
    applyGainsLocked();
    if (needsProgramRebuild) {
        swapProgramLocked(std::move(nextProgram));
    }
}

void PlaybackSession::configureTimeline(const QVector<TimelineNoteMarker>& notes, double rate,
                                        const PreviewTimingSettings& timing) {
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

    const BassMixer::Lock lock(mixer_);
    swapProgramLocked(std::move(nextProgram));
}

void PlaybackSession::clearTimeline() {
    const BassMixer::Lock lock(mixer_);
    scheduler_.cancelLocked();
    notes_.clear();
    program_ = {};

    if (auto* touchholdVoice = voice(SoundKind::Touchhold)) {
        touchholdVoice->pause();
    }
    if (phase_ == Phase::Playing) {
        scheduleLocked(false);
    }
}

// --- Transport ---

double PlaybackSession::preparePlayback(double second, bool resumeFromPause, double rate) {
    commitMonotonicNs_ = 0;

    const QString trackPath = chart_assets::resolveTrackPath(chartPath_);
    if (!trackPath.isEmpty() && (trackPath != musicPath_ || fs::fileContentStamp(trackPath) != musicStamp_)) {
        setChartPath(chartPath_);
    }

    const double clampedRate = clampPlaybackRate(rate);
    const auto previousEpoch = continuityEpoch_;
    const bool samePause = resumeFromPause && phase_ == Phase::Paused
        && std::abs(position_ - second) <= kResumePreserveToleranceSeconds;
    const bool preserveMusic = samePause && music_ && playbackRate_ == clampedRate;

    const bool refreshVoices = !assetsLoaded_ || (!musicPath_.isEmpty() && !musicAsset_);
    if (refreshVoices) {
        loadAssets();
    }
    ensureOutput(refreshVoices);

    if (playbackRate_ != clampedRate) {
        pausePlayback();
        playbackRate_ = clampedRate;
        rebuildProgram();
    }

    {
        const BassMixer::Lock lock(mixer_);
        if (music_ && !music_->setPlaybackRate(playbackRate_)) {
            lastErrorCode_ = music_->errorCode();
            throw std::runtime_error("BASS tempo prepare failed");
        }
        setPositionLocked(second, preserveMusic && previousEpoch == continuityEpoch_);
    }

    if (!samePause) {
        includeCurrentOnCommit_ = true;
    }
    pauseAnchor_ = position_;
    phase_ = Phase::Prepared;
    log(QStringLiteral("prepared"));
    return position_;
}

void PlaybackSession::commitPlayback() {
    if (phase_ != Phase::Prepared) {
        commitMonotonicNs_ = 0;
        return;
    }

    {
        const BassMixer::Lock lock(mixer_);
        startLocked(includeCurrentOnCommit_);
    }
    if (phase_ == Phase::Playing) {
        log(QStringLiteral("started"));
    }
}

void PlaybackSession::cancelPreparedPlayback() {
    if (phase_ == Phase::Prepared) {
        phase_ = Phase::Paused;
    }
}

double PlaybackSession::startPlayback(double second, bool resumeFromPause, double rate) {
    if (resumeFromPause && phase_ == Phase::Paused && mixer_.isOpen()
        && playbackRate_ == clampPlaybackRate(rate)) {
        return resumePlayback(second);
    }
    preparePlayback(second, resumeFromPause, rate);
    commitPlayback();
    return position_;
}

PlaybackSession::PausePreviewResult PlaybackSession::pausePlayback(std::optional<double> targetSecond) {
    {
        const BassMixer::Lock lock(mixer_);
        position_ = positionLocked();
        pauseAnchor_ = targetSecond && std::isfinite(*targetSecond) ? *targetSecond : position_;
        scheduler_.cancelLocked();

        if (music_) {
            music_->pause();
        }
        if (auto* touchholdVoice = voice(SoundKind::Touchhold)) {
            touchholdVoice->pause();
        }

        phase_ = Phase::Paused;
        ++continuityEpoch_;
    }

    log(QStringLiteral("paused"));
    return {music_ != nullptr, position_, retainedMode(), retainedMusicState()};
}

double PlaybackSession::resumePlayback(std::optional<double> targetSecond) {
    // Compare host coordinates with each other rather than against the native clock.
    // A resume carrying a moved playhead supersedes any older paused position.
    if (targetSecond && std::isfinite(*targetSecond)
        && std::abs(*targetSecond - pauseAnchor_) > kScheduleEpsilonSeconds) {
        return seekPlayback(*targetSecond, true);
    }

    const double savedPauseAnchor = pauseAnchor_;
    preparePlayback(position_, true, playbackRate_);
    commitPlayback();
    pauseAnchor_ = savedPauseAnchor;
    return position_;
}

double PlaybackSession::seekPlayback(double second, bool continuePlaying) {
    if (!continuePlaying && outputMode_ == OutputMode::Realtime && !mixer_.isOpen()) {
        commitMonotonicNs_ = 0;
        resetPlayback(second);
        return position_;
    }
    preparePlayback(second, false, playbackRate_);
    if (continuePlaying) {
        commitPlayback();
    } else {
        phase_ = Phase::Paused;
    }
    return position_;
}

void PlaybackSession::resetPlayback(double second) {
    const BassMixer::Lock lock(mixer_);
    setPositionLocked(second, false);
    pauseAnchor_ = position_;
    includeCurrentOnCommit_ = true;
}

void PlaybackSession::stopAll() {
    const BassMixer::Lock lock(mixer_);
    position_ = positionLocked();
    scheduler_.cancelLocked();

    if (music_) {
        music_->pause();
    }
    pauseAllSfxVoicesLocked();
    phase_ = Phase::Stopped;
}

bool PlaybackSession::audition(const QString& kind, double gain) {
    const bool refreshVoices = !assetsLoaded_;
    if (refreshVoices) {
        loadAssets();
    }
    if (!ensureOutput(refreshVoices)) {
        return false;
    }

    const SoundKind sound = soundKindFromName(kind);
    if (sound == SoundKind::Intro && !refreshVoices) {
        refreshIntroVoice();
    }

    const BassMixer::Lock lock(mixer_);
    if (!cutoff_->allowsPlayback(playbackGeneration_)) {
        return false;
    }
    auto* targetVoice = voice(sound);
    return targetVoice != nullptr && targetVoice->trigger(gain);
}

// --- State queries & diagnostics ---

double PlaybackSession::chartPosition() const {
    const BassMixer::Lock lock(mixer_);
    return positionLocked();
}

double PlaybackSession::musicChartPosition() const {
    return music_ ? music_->sourceSeconds() - backgroundOffsetSeconds_ : position_;
}

PlaybackSession::RetainedPlaybackMode PlaybackSession::retainedMode() const {
    if (phase_ != Phase::Paused) {
        return RetainedPlaybackMode::None;
    }
    return mixer_.isOpen() ? RetainedPlaybackMode::PausedExact : RetainedPlaybackMode::PausedAnchored;
}

PlaybackSession::RetainedBgmState PlaybackSession::retainedMusicState() const {
    if (!music_) {
        return RetainedBgmState::NoneLoaded;
    }
    return QFileInfo::exists(musicAsset_->path) ? RetainedBgmState::LoadedUsable
                                                : RetainedBgmState::MissingOnDiskIgnored;
}

bool PlaybackSession::hasRealtimePlayback() const {
    return phase_ == Phase::Playing && outputMode_ == OutputMode::Realtime && mixer_.isOpen();
}

PlaybackClockSample PlaybackSession::playbackClock() const {
    if (hasRealtimePlayback()) {
        if (const auto position = mixer_.playbackPosition()) {
            return {playbackGeneration_, transactionId_, monotonicNowNs(),
                    clock_.chartAnchor, clock_.chartSecondsAt(*position), playbackRate_};
        }
    }
    return {};
}

void PlaybackSession::maintainPlayback() {
    if (!hasRealtimePlayback() || !cutoff_->allowsPlayback(playbackGeneration_)) {
        return;
    }
    // A device can report PLAYING after waking while its mixer has stopped
    // producing blocks. Resolve the failure at the last valid chart position.
    const quint64 decoded = mixer_.decodePosition();
    const qint64 now = monotonicNowNs();
    const DWORD activity = BASS_ChannelIsActive(mixer_.handle());
    if (decoded > lastMixerPosition_) {
        lastMixerPosition_ = decoded;
        lastMixerProgressNs_ = now;
    }
    if (activity == BASS_ACTIVE_STOPPED || activity == BASS_ACTIVE_PAUSED
        || activity == BASS_ACTIVE_PAUSED_DEVICE
        || std::chrono::nanoseconds(now - lastMixerProgressNs_) >= kOutputStallTimeout) {
        if (!cutoff_->allowsPlayback(playbackGeneration_)) {
            return;
        }
        const auto position = mixer_.playbackPosition().value_or(lastMixerPosition_);
        position_ = clock_.chartSecondsAt(std::max(clock_.mixerAnchor, position));
        phase_ = Phase::Paused;
        throw std::runtime_error("BASS output stopped advancing");
    }

    const auto lookahead = static_cast<quint64>(mixer_.bytesPerSecond() * kScheduleAheadSeconds);
    if (!scheduler_.needsExtension(decoded + lookahead / 2)) {
        return;
    }
    const BassMixer::Lock lock(mixer_);
    const quint64 current = mixer_.decodePosition();
    if (scheduler_.needsExtension(current)) {
        // Rebuild at the live cursor after a long worker interruption. Replaying
        // every expired note together would produce a burst of sound.
        restoreTouchholdLocked(positionLocked());
        scheduleLocked(false);
    } else if (!scheduler_.extendLocked(current, current + lookahead)) {
        lastErrorCode_ = scheduler_.takeCallbackError();
        throw std::runtime_error("BASS audio program extension failed");
    }
}

AudioHealthSample PlaybackSession::sampleHealth() {
    drainDiagnostics();
    mixer_.drainDiagnostics(transactionId_);
    recoverMusicSyncIfDrifted();

    AudioHealthSample sample;
    sample.sampledAtMs = monotonicNowNs() / kNsPerMs;
    sample.continuityEpoch = continuityEpoch_;
    sample.bgmPlaybackRate = playbackRate_;
    if (!mixer_.isOpen()) {
        return sample;
    }

    sample.mixerActivity = toChannelActivity(BASS_ChannelIsActive(mixer_.handle()));
    sample.backgroundActivity = music_ ? toChannelActivity(BASS_Mixer_ChannelIsActive(music_->sourceHandle()))
                                       : health::ChannelActivity::Stopped;
    sample.bgmRawSecond = music_ ? music_->sourceSeconds() : -1.0;

    queryDeviceBufferSnapshot(sample);

    log(QStringLiteral("health"),
        QStringLiteral("chart=%1 source=%2 triggered=%3")
            .arg(chartPosition())
            .arg(sample.bgmRawSecond)
            .arg(scheduler_.triggeredActionCount()));
    return sample;
}

// --- Private asset & output helpers ---

std::shared_ptr<const AudioAsset> PlaybackSession::loadAsset(const QString& path, bool normalize) {
    if (path.isEmpty()) {
        return {};
    }

    const QString stamp = fs::fileContentStamp(path);
    if (stamp.isEmpty()) {
        return {};
    }

    if (const auto cached = assetCache_.constFind(path);
        cached != assetCache_.cend() && cached->stamp == stamp) {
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

void PlaybackSession::loadAssets() {
    const QString sfxDirectory = preview_sfx::resolveSfxDirectory();
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        const QString kindName = soundKindName(static_cast<SoundKind>(index));
        soundAssets_[index] = loadAsset(preview_sfx::assetFilePathForKind(sfxDirectory, kindName), false);
    }

    musicAsset_ = loadAsset(musicPath_, true);
    assetsLoaded_ = true;
    pruneUnusedCachedAssets();
}

void PlaybackSession::pruneUnusedCachedAssets() {
    for (auto entry = assetCache_.begin(); entry != assetCache_.end();) {
        bool referenced = entry->asset == musicAsset_;
        for (const auto& soundAsset : soundAssets_) {
            if (entry->asset == soundAsset) {
                referenced = true;
                break;
            }
        }
        entry = referenced ? std::next(entry) : assetCache_.erase(entry);
    }
}

bool PlaybackSession::ensureOutput(bool refreshVoices) {
    if (!cutoff_->allowsPlayback(playbackGeneration_)) {
        if (mixer_.isOpen()) {
            invalidateOutputDevice();
        }
        return false;
    }
    if (mixer_.isOpen()) {
        bool running = false;
        {
            // Take the cutoff guard before any mixer lock, matching native pause's lock order.
            const BassOutputCutoff::ResumeGuard guard(*cutoff_, playbackGeneration_);
            if (!guard.isAllowed()) {
                return false;
            }
            running = mixer_.ensureRunning();
        }
        if (running) {
            if (refreshVoices) {
                attachVoices();
            } else if (!music_ && !musicPath_.isEmpty()) {
                const BassMixer::Lock lock(mixer_);
                ensureMusicLocked();
            }
            return true;
        }
        lastErrorCode_ = mixer_.errorCode();
        invalidateOutputDevice();
    }

    const bool mixerOpened = outputMode_ == OutputMode::Decode
        ? mixer_.openDecode()
        : (outputMode_ == OutputMode::Realtime && mixer_.open(outputDeviceId_, false));
    if (!mixerOpened) {
        lastErrorCode_ = mixer_.errorCode();
        log(QStringLiteral("output_unavailable"));
        return false;
    }

    attachVoices();

    if (outputMode_ == OutputMode::Realtime) {
        const bool started = [&] {
            const BassOutputCutoff::ResumeGuard guard(*cutoff_, playbackGeneration_);
            return guard.isAllowed() && mixer_.ensureRunning();
        }();
        if (!started || !cutoff_->arm(mixer_.handle(), mixer_.deviceIndex(), playbackGeneration_)) {
            lastErrorCode_ = mixer_.errorCode();
            invalidateOutputDevice(position_);
            return false;
        }
    }
    log(QStringLiteral("output_ready"), mixer_.deviceId());
    return true;
}

void PlaybackSession::attachVoices() {
    std::array<int, kSoundCount> voiceErrors{};
    {
        const BassMixer::Lock lock(mixer_);
        scheduler_.cancelLocked();
        clearVoices();
        for (std::size_t index = 0; index < kSoundCount; ++index) {
            voiceErrors[index] = openVoiceLocked(index);
        }
        ensureMusicLocked();
    }

    for (std::size_t index = 0; index < voiceErrors.size(); ++index) {
        if (voiceErrors[index] != 0) {
            log(QStringLiteral("voice_unavailable"),
                QStringLiteral("sound=%1 error=%2")
                    .arg(soundKindName(static_cast<SoundKind>(index)))
                    .arg(voiceErrors[index]));
        }
    }
}

int PlaybackSession::openVoiceLocked(std::size_t index) {
    voices_[index].reset();
    if (!soundAssets_[index]) {
        return 0;
    }
    auto sfxVoice = std::make_unique<BassVoice>();
    if (!sfxVoice->open(soundAssets_[index], mixer_.handle(), false)) {
        return sfxVoice->errorCode();
    }
    const QString kindName = soundKindName(static_cast<SoundKind>(index));
    sfxVoice->setGain(previewSfxVolumeForKind(settings_, kindName));
    voices_[index] = std::move(sfxVoice);
    return 0;
}

void PlaybackSession::refreshIntroVoice() {
    // Both audition and preview can reuse a voice after its file was moved or restored.
    constexpr auto index = static_cast<std::size_t>(SoundKind::Intro);
    const QString path = preview_sfx::assetFilePathForKind(
        preview_sfx::resolveSfxDirectory(), soundKindName(SoundKind::Intro));
    auto asset = loadAsset(path, false);
    if (asset == soundAssets_[index] && voices_[index]) {
        return;
    }

    soundAssets_[index] = std::move(asset);
    pruneUnusedCachedAssets();
    const BassMixer::Lock lock(mixer_);
    openVoiceLocked(index);
}

void PlaybackSession::ensureMusicLocked() {
    if (music_ || !mixer_.isOpen() || musicPath_.isEmpty()) {
        return;
    }
    if (!musicAsset_) {
        lastErrorCode_ = BASS_ERROR_FILEOPEN;
        return;
    }
    auto voice = std::make_unique<BassVoice>();
    if (!voice->open(musicAsset_, mixer_.handle(), true) || !voice->setPlaybackRate(playbackRate_)) {
        lastErrorCode_ = voice->errorCode();
        return;
    }

    voice->setGain(previewTrackVolume(settings_));
    music_ = std::move(voice);
}

void PlaybackSession::clearVoices() {
    ++continuityEpoch_;
    for (auto& sfxVoice : voices_) {
        sfxVoice.reset();
    }
    music_.reset();
}

void PlaybackSession::pauseAllSfxVoicesLocked() {
    for (auto& sfxVoice : voices_) {
        if (sfxVoice) {
            sfxVoice->pause();
        }
    }
}

void PlaybackSession::applyGainsLocked() {
    for (std::size_t index = 0; index < kSoundCount; ++index) {
        if (voices_[index]) {
            const QString kindName = soundKindName(static_cast<SoundKind>(index));
            voices_[index]->setGain(previewSfxVolumeForKind(settings_, kindName));
        }
    }
    if (music_) {
        music_->setGain(previewTrackVolume(settings_));
    }
}

// --- Private schedule & transport helpers ---

void PlaybackSession::rebuildProgram() {
    program_ = AudioProgram::compile(notes_, playbackRate_, timing_, settings_);
}

void PlaybackSession::swapProgramLocked(AudioProgram&& nextProgram) {
    scheduler_.cancelLocked();
    std::swap(program_, nextProgram);

    if (phase_ == Phase::Playing) {
        restoreTouchholdLocked(positionLocked());
        scheduleLocked(false);
    }
}

void PlaybackSession::setPositionLocked(double second, bool preserveMusic) {
    const double targetSecond = sanitizeSecond(second);
    scheduler_.cancelLocked();
    pauseAllSfxVoicesLocked();

    if (music_) {
        music_->pause();
        const double musicTarget = std::max(0.0, targetSecond + backgroundOffsetSeconds_);
        if (!preserveMusic && musicTarget < music_->durationSeconds() && !music_->seek(musicTarget)) {
            lastErrorCode_ = music_->errorCode();
            throw std::runtime_error("BASS music seek failed");
        }
    }

    position_ = targetSecond;
    ++continuityEpoch_;
    phase_ = Phase::Paused;
}

void PlaybackSession::startLocked(bool includeCurrent) {
    if (!cutoff_->allowsPlayback(playbackGeneration_)) {
        commitMonotonicNs_ = 0;
        phase_ = Phase::Paused;
        return;
    }
    clock_ = {
        position_,
        playbackRate_,
        mixer_.decodePosition(),
        mixer_.isOpen() ? mixer_.bytesPerSecond() : 1.0,
    };
    lastMixerPosition_ = clock_.mixerAnchor;

    // Resume music and arm SFX callbacks against this single locked mixer decode position.
    const double musicStartSecond = position_ + backgroundOffsetSeconds_;
    if (music_ && musicStartSecond >= 0.0 && musicStartSecond < music_->durationSeconds() && !music_->play()) {
        lastErrorCode_ = music_->errorCode();
        throw std::runtime_error("BASS music resume failed");
    }

    phase_ = Phase::Playing;
    restoreTouchholdLocked(position_);
    scheduleLocked(includeCurrent);
    // A paused navigation target has not sounded yet. Consume it only after a successful start.
    includeCurrentOnCommit_ = false;
    commitMonotonicNs_ = monotonicNowNs();
    lastMixerProgressNs_ = commitMonotonicNs_;
}

void PlaybackSession::scheduleLocked(bool includeCurrent) {
    if (!mixer_.isOpen()) {
        return;
    }

    const double currentSecond = positionLocked();
    std::vector<ScheduledVoiceAction> actions;
    actions.reserve(static_cast<std::size_t>(program_.events.size()) + 1);

    for (const auto& event : program_.events) {
        const bool isPastEvent = event.chartSeconds < currentSecond - kScheduleEpsilonSeconds;
        const bool skipBoundaryEvent =
            !includeCurrent && event.chartSeconds <= currentSecond + kScheduleEpsilonSeconds;
        if (isPastEvent || skipBoundaryEvent) {
            continue;
        }

        actions.push_back({
            event.chartSeconds,
            voice(event.sound),
            event.action == SoundEvent::Action::Pause,
            true,
            event.gain,
            event.sourceSeconds,
        });
    }

    // If playback starts before BGM enters (negative offset window), schedule music start.
    if (music_ && currentSecond + backgroundOffsetSeconds_ < 0.0) {
        actions.push_back({-backgroundOffsetSeconds_, music_.get(), false, false, 1.0, 0.0});
    }

    const ClockMapping scheduleClock{
        currentSecond,
        playbackRate_,
        mixer_.decodePosition(),
        mixer_.bytesPerSecond(),
    };
    const quint64 throughPosition = outputMode_ == OutputMode::Realtime
        ? scheduleClock.mixerAnchor + static_cast<quint64>(mixer_.bytesPerSecond() * kScheduleAheadSeconds)
        : std::numeric_limits<quint64>::max();
    if (!scheduler_.installSyncsLocked(mixer_, scheduleClock, actions, throughPosition)) {
        lastErrorCode_ = scheduler_.takeCallbackError();
        if (music_) {
            music_->pause();
        }
        phase_ = Phase::Paused;
        throw std::runtime_error("BASS audio program scheduling failed");
    }
}

void PlaybackSession::restoreTouchholdLocked(double second) {
    auto* touchholdVoice = voice(SoundKind::Touchhold);
    if (touchholdVoice == nullptr) {
        return;
    }

    touchholdVoice->pause();
    for (const auto& segment : program_.touchholdSegments) {
        if (second >= segment.startSecond && second < segment.endSecond) {
            touchholdVoice->trigger(1.0, segment.sourceOffsetSecond + (second - segment.startSecond));
            return;
        }
    }
}

double PlaybackSession::positionLocked() const {
    if (phase_ == Phase::Playing && mixer_.isOpen()) {
        return clock_.chartSecondsAt(std::max(lastMixerPosition_, mixer_.decodePosition()));
    }
    return position_;
}

BassVoice* PlaybackSession::voice(SoundKind kind) const {
    const auto index = static_cast<std::size_t>(kind);
    return index < voices_.size() ? voices_[index].get() : nullptr;
}

// --- Private diagnostics & recovery helpers ---

void PlaybackSession::drainDiagnostics() {
    const int callbackError = scheduler_.takeCallbackError();
    if (callbackError != 0) {
        lastErrorCode_ = callbackError;
        log(QStringLiteral("voice_action_failed"));
    }
}

void PlaybackSession::recoverMusicSyncIfDrifted() {
    if (phase_ != Phase::Playing || !mixer_.isOpen() || !music_
        || BASS_ChannelIsActive(mixer_.handle()) != BASS_ACTIVE_PLAYING) {
        return;
    }

    double expectedSource = 0.0;
    double observedSource = 0.0;
    bool recovered = false;
    {
        const BassMixer::Lock lock(mixer_);
        expectedSource = positionLocked() + backgroundOffsetSeconds_;
        if (expectedSource < kDriftRecoveryMarginSeconds
            || expectedSource >= music_->durationSeconds() - kDriftRecoveryMarginSeconds) {
            return;
        }
        observedSource = music_->decodeSourceSeconds();
        if (std::isfinite(observedSource)
            && std::abs(expectedSource - observedSource) <= kDriftRecoveryMarginSeconds * playbackRate_) {
            return;
        }

        // Repair just the drifting source at the master cursor. Moving the
        // master backwards would also replay notes and rewind the preview.
        if (!cutoff_->allowsPlayback(playbackGeneration_)) {
            return;
        }
        recovered = music_->pause() && music_->seek(expectedSource) && music_->play();
        ++continuityEpoch_;
    }
    if (recovered) {
        log(QStringLiteral("sync_recovered"),
            QStringLiteral("expected_source=%1 observed_source=%2").arg(expectedSource).arg(observedSource));
    } else {
        lastErrorCode_ = music_->errorCode();
        invalidateOutputDevice(expectedSource - backgroundOffsetSeconds_);
        log(QStringLiteral("recovery_failed"));
    }
}

void PlaybackSession::queryDeviceBufferSnapshot(AudioHealthSample& sample) const {
    BASS_INFO deviceInfo{};
    const int deviceIndex = mixer_.deviceIndex();
    const DWORD previousDevice = BASS_GetDevice();

    if (deviceIndex >= 0 && BASS_SetDevice(static_cast<DWORD>(deviceIndex)) && BASS_GetInfo(&deviceInfo)) {
        sample.buffer.minBufferMs = deviceInfo.minbuf;
        sample.buffer.initLatencyMs = deviceInfo.latency;
        sample.buffer.deviceFreq = deviceInfo.freq;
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
}

void PlaybackSession::log(const QString& action, const QString& detail) const {
    if (!debug_options::audioDebugOutputEnabled()) {
        return;
    }

    debug_log::appendLine(
        debug_log::Channel::Audio, QStringLiteral("audio_session"),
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

} // namespace miacode::audio
