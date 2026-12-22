#include "app/ui/preview/PreviewModel.h"

#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "core/analysis/MuriRenderOptions.h"
#include "app/ui/preferences/LocaleService.h"

#include <array>
#include <cmath>
#include <QElapsedTimer>
#include <QVariantMap>
#include <QCoreApplication>


namespace miacode::ui {
namespace {

using Stats = miacode::preview::scene::PreviewObjectStatsSnapshot;

struct StatisticDescriptor {
    const char* kind;
    const char* labelKey;
    int Stats::*played;
    int Stats::*total;
};

constexpr std::array<StatisticDescriptor, 6> kStatisticDescriptors{{
    {"tap", "note_stats.tap", &Stats::tapPlayed, &Stats::tapTotal},
    {"hold", "note_stats.hold", &Stats::holdPlayed, &Stats::holdTotal},
    {"slide", "note_stats.slide", &Stats::slidePlayed, &Stats::slideTotal},
    {"touch", "note_stats.touch", &Stats::touchPlayed, &Stats::touchTotal},
    {"break", "note_stats.break", &Stats::breakPlayed, &Stats::breakTotal},
    {"total", "note_stats.total", &Stats::totalPlayed, &Stats::totalCount},
}};

} // namespace

PreviewModel::PreviewModel(miacode::ShellNotifications& notifications,
                                 miacode::PreviewSurface*& surfaceSlot,
                                 miacode::PlaybackControl*& controlSlot,
                                 QObject* parent)
    : QObject(parent)
    , notifications_(&notifications)
    , surfaceSlot_(&surfaceSlot)
    , controlSlot_(&controlSlot)
{
    v2UiProbeEnabled_ = miacode::debug_options::runtimeDebugOutputEnabled();
    connect(notifications_, &miacode::ShellNotifications::presentationChanged, this, [this]() {
        updateV2UiProbePlaybackState();
        refreshFromBackend();
    });
    connect(notifications_, &miacode::ShellNotifications::previewPlayheadChanged, this, [this]() {
        updateV2UiProbePlaybackState();
        refreshFromBackend();
    });
    connect(notifications_, &miacode::ShellNotifications::previewSkinDirectoryChanged, this, [this]() {
        refreshSkinDirectory();
        rebuildStatistics();
        emit statisticsChanged();
    });
    connect(&miacode::LocaleService::instance(), &miacode::LocaleService::languageChanged,
            this, [this](const QString&) { refreshFromBackend(true); });
    refreshSkinDirectory();
    refreshFromBackend(/*force=*/true);
}

void PreviewModel::resetV2UiProbe()
{
    v2UiProbeStatisticsRebuildCount_ = 0;
    v2UiProbeStatisticsBuildNs_ = 0;
    v2UiProbeStatisticsBuildMaxNs_ = 0;
    v2UiProbeSkinResolveNs_ = 0;
    v2UiProbeSkinResolveMaxNs_ = 0;
    v2UiProbeShellStateChangeCount_ = 0;
}

void PreviewModel::appendV2UiProbeSummary() const
{
    if (!v2UiProbeEnabled_) {
        return;
    }
    const double divisor = static_cast<double>(qMax<qint64>(1, v2UiProbeStatisticsRebuildCount_));
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("ui/v2_preview_probe"),
        QStringLiteral(
            "action=playback_summary shell_state_changes=%1 statistics_rebuilds=%2 "
            "statistics_build_avg_ms=%3 statistics_build_max_ms=%4 skin_resolve_avg_ms=%5 "
            "skin_resolve_max_ms=%6"
        )
            .arg(v2UiProbeShellStateChangeCount_)
            .arg(v2UiProbeStatisticsRebuildCount_)
            .arg(v2UiProbeStatisticsBuildNs_ / divisor / 1000000.0, 0, 'f', 3)
            .arg(v2UiProbeStatisticsBuildMaxNs_ / 1000000.0, 0, 'f', 3)
            .arg(v2UiProbeSkinResolveNs_ / divisor / 1000000.0, 0, 'f', 3)
            .arg(v2UiProbeSkinResolveMaxNs_ / 1000000.0, 0, 'f', 3)
    );
}

void PreviewModel::refreshSkinDirectory()
{
    const bool probeThisResolve = v2UiProbeEnabled_ && v2UiProbePlaybackActive_;
    QElapsedTimer skinTimer;
    if (probeThisResolve) {
        skinTimer.start();
    }
    skinDirectory_ = surface() != nullptr ? surface()->resolveSkinDir() : QString();
    if (probeThisResolve) {
        const qint64 skinElapsedNs = skinTimer.nsecsElapsed();
        v2UiProbeSkinResolveNs_ += skinElapsedNs;
        v2UiProbeSkinResolveMaxNs_ = qMax(v2UiProbeSkinResolveMaxNs_, skinElapsedNs);
    }
}

void PreviewModel::rebuildStatistics()
{
    const bool probeThisBuild = v2UiProbeEnabled_ && v2UiProbePlaybackActive_;
    QElapsedTimer totalTimer;
    if (probeThisBuild) {
        totalTimer.start();
    }
    QVariantList nextStatistics;
    nextStatistics.reserve(kStatisticDescriptors.size());
    const Stats stats = objectStats_.value_or(Stats{});
    const QString skinRevision = QString::number(qHash(skinDirectory_));
    for (const auto& descriptor : kStatisticDescriptors) {
        const QString name = qtTrId(descriptor.labelKey);
        const int played = stats.*descriptor.played;
        const int total = stats.*descriptor.total;
        const QString value = objectStats_ ? QStringLiteral("%1/%2").arg(played).arg(total) : QString();
        const QString kind = QString::fromLatin1(descriptor.kind);
        nextStatistics.append(QVariantMap{
            {QStringLiteral("kind"), kind},
            {QStringLiteral("name"), name},
            {QStringLiteral("played"), played},
            {QStringLiteral("total"), total},
            {QStringLiteral("value"), value},
            {QStringLiteral("iconSource"), kind == QStringLiteral("total")
                ? QString()
                : QStringLiteral("image://noteicon/%1?skin=%2").arg(kind, skinRevision)},
        });
    }
    statistics_ = std::move(nextStatistics);
    if (probeThisBuild) {
        const qint64 totalElapsedNs = totalTimer.nsecsElapsed();
        ++v2UiProbeStatisticsRebuildCount_;
        v2UiProbeStatisticsBuildNs_ += totalElapsedNs;
        v2UiProbeStatisticsBuildMaxNs_ = qMax(v2UiProbeStatisticsBuildMaxNs_, totalElapsedNs);
    }
}

void PreviewModel::refreshFromBackend(bool force)
{
    if (surface() == nullptr || playbackControl() == nullptr) {
        return;
    }
    const auto transport = playbackControl()->playbackSnapshot();
    const double nextPosition = transport.canonicalChartTime;
    const double nextDuration = transport.durationSeconds;
    const double nextLowerBound = transport.lowerBoundSeconds;
    // Keep the transport display at two decimal places.
    const double nextRate = std::round(transport.playbackRate * 100.0) / 100.0;
    const bool nextPlaying = transport.transportState == PlaybackTransportState::Playing;
    const double nextAspectRatio = surface()->canvasAspectRatio();
    const RenderMode nextRenderModeValue = surface()->muriRenderMode();
    if (nextRenderModeValue == RenderMode::Native
        || nextRenderModeValue == RenderMode::EraseByArea) {
        lastRegularMode_ = nextRenderModeValue;
    }
    const bool nextMuriCheckEnabled = nextRenderModeValue == RenderMode::MaimuriDxStyle;
    const bool nextSmoothStarErase = lastRegularMode_ != RenderMode::EraseByArea;
    const auto nextStats = surface()->objectStats();
    const int nextMuriHandRadiusPx = surface()->muriHandRadiusPx();
    const int nextMuriTapOnSlideThresholdMs = surface()->muriTapOnSlideThresholdMs();

    const bool positionChangedValue = force || nextPosition != positionSeconds_;
    const bool transportChangedValue = force
        || nextDuration != durationSeconds_
        || nextLowerBound != lowerBoundSeconds_
        || nextRate != rate_;
    const bool playingChangedValue = force || nextPlaying != playing_;
    const bool renderModeChangedValue = force
        || renderMode_.isEmpty()
        || nextMuriCheckEnabled != muriCheckEnabled_
        || nextSmoothStarErase != smoothStarErase_;
    const bool statisticsChangedValue = force || nextStats != objectStats_;
    const bool aspectRatioChanged = force || nextAspectRatio != canvasAspectRatio_;
    const bool muriParametersChangedValue = force
        || nextMuriHandRadiusPx != muriHandRadiusPx_
        || nextMuriTapOnSlideThresholdMs != muriTapOnSlideThresholdMs_;

    canvasAspectRatio_ = nextAspectRatio;
    positionSeconds_ = nextPosition;
    durationSeconds_ = nextDuration;
    lowerBoundSeconds_ = nextLowerBound;
    rate_ = nextRate;
    playing_ = nextPlaying;
    if (renderModeChangedValue) {
        renderMode_ = muriRenderModeToken(nextRenderModeValue);
        renderModeLabel_ = nextMuriCheckEnabled
            ? qtTrId("qml.muri_analysis")
            : qtTrId("qml.normal_rendering");
        muriCheckEnabled_ = nextMuriCheckEnabled;
        smoothStarErase_ = nextSmoothStarErase;
    }
    muriHandRadiusPx_ = nextMuriHandRadiusPx;
    muriTapOnSlideThresholdMs_ = nextMuriTapOnSlideThresholdMs;
    if (statisticsChangedValue) {
        objectStats_ = nextStats;
        rebuildStatistics();
    }

    if (transportChangedValue) {
        emit transportChanged();
    }
    if (positionChangedValue) {
        emit positionChanged();
    }
    if (playingChangedValue) {
        emit playingChanged();
    }
    if (renderModeChangedValue) {
        emit renderModeChanged();
    }
    if (muriParametersChangedValue) {
        emit muriParametersChanged();
    }
    if (statisticsChangedValue) {
        emit statisticsChanged();
    }
    if (aspectRatioChanged) {
        emit presentationChanged();
    }
}

void PreviewModel::updateV2UiProbePlaybackState()
{
    if (!v2UiProbeEnabled_ || surface() == nullptr) {
        return;
    }
    const bool playingNow = surface()->playing();
    if (playingNow && !v2UiProbePlaybackActive_) {
        resetV2UiProbe();
    } else if (!playingNow && v2UiProbePlaybackActive_) {
        appendV2UiProbeSummary();
    }
    v2UiProbePlaybackActive_ = playingNow;
    if (playingNow) {
        ++v2UiProbeShellStateChangeCount_;
    }
}

double PreviewModel::positionSeconds() const { return positionSeconds_; }
double PreviewModel::durationSeconds() const { return durationSeconds_; }
double PreviewModel::lowerBoundSeconds() const { return lowerBoundSeconds_; }
double PreviewModel::rate() const { return rate_; }
bool PreviewModel::playing() const { return playing_; }
QString PreviewModel::renderMode() const { return renderMode_; }
QString PreviewModel::renderModeLabel() const { return renderModeLabel_; }
bool PreviewModel::muriCheckEnabled() const { return muriCheckEnabled_; }
bool PreviewModel::smoothStarErase() const { return smoothStarErase_; }
int PreviewModel::muriHandRadiusPx() const { return muriHandRadiusPx_; }
int PreviewModel::muriTapOnSlideThresholdMs() const { return muriTapOnSlideThresholdMs_; }

QVariantMap PreviewModel::muriParameterRanges() const
{
    using namespace miacode::muri;
    return QVariantMap{
        {QStringLiteral("handRadiusMin"), kHandRadiusMinPx},
        {QStringLiteral("handRadiusMax"), kHandRadiusMaxPx},
        {QStringLiteral("handRadiusStep"), kHandRadiusStepPx},
        {QStringLiteral("handRadiusDefault"), kHandRadiusDefaultPx},
        {QStringLiteral("tapOnSlideThresholdMin"), kStaticTapOnSlideThresholdMinMs},
        {QStringLiteral("tapOnSlideThresholdMax"), kStaticTapOnSlideThresholdMaxMs},
        {QStringLiteral("tapOnSlideThresholdStep"), kStaticTapOnSlideThresholdStepMs},
    };
}

QVariantList PreviewModel::statistics() const { return statistics_; }

bool PreviewModel::statisticsAvailable() const { return objectStats_.has_value(); }

QString PreviewModel::currentSkinDirectory() const
{
    return skinDirectory_;
}

QObject* PreviewModel::runtime() const { return surface()->previewRuntimeObject(); }
QObject* PreviewModel::mediaHost() const { return surface()->stageMediaHostObject(); }

double PreviewModel::canvasAspectRatio() const
{
    return canvasAspectRatio_;
}

void PreviewModel::setPositionSeconds(double value) { playbackControl()->seek(value); }

// The rate commands announce nothing. PlaybackCoordinator::applyPreviewPlaybackRate
// writes the new rate and drives the audio and media route, but emits no shell
// notification, and while the preview is paused no playhead tick arrives either
// — so the shell keeps reporting the OLD rate indefinitely, and the menu tick,
// the transport label and the rate HUD all read from that. Pulling the value
// back here is what the render-mode commands below already do for the same
// reason. Without it the rate menu and Ctrl+O / Ctrl+P look completely dead
// from the outside even though the backend took the command.
void PreviewModel::applyRateCommandResult(const QString& action, const QString& request)
{
    refreshFromBackend();
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("ui/preview_rate"),
        QStringLiteral("action=%1 %2 rate=%3").arg(action, request).arg(rate_),
        true);
}

void PreviewModel::setRate(double value)
{
    playbackControl()->setPlaybackRate(value);
    applyRateCommandResult(QStringLiteral("set"), QStringLiteral("requested=%1").arg(value));
}
void PreviewModel::setPlaying(bool value)
{
    if (value != playing()) playbackControl()->togglePlayback();
}

void PreviewModel::toggleRenderMode()
{
    surface()->toggleMuriRenderMode();
    refreshFromBackend();
}

void PreviewModel::setMuriCheckEnabled(bool enabled)
{
    if (surface() == nullptr) {
        return;
    }
    const RenderMode current = surface()->muriRenderMode();
    if (enabled) {
        if (current == RenderMode::MaimuriDxStyle) {
            return;
        }
        surface()->setMuriRenderMode(RenderMode::MaimuriDxStyle);
    } else {
        if (current != RenderMode::MaimuriDxStyle) {
            return;
        }
        surface()->setMuriRenderMode(lastRegularMode_);
    }
    refreshFromBackend();
}

void PreviewModel::setMuriHandRadiusPx(int radiusPx)
{
    if (surface() == nullptr) {
        return;
    }
    surface()->setMuriHandRadiusPx(radiusPx);
    // Like the render mode, nothing announces this back; pull the stored value.
    refreshFromBackend();
}

void PreviewModel::setMuriTapOnSlideThresholdMs(int thresholdMs)
{
    if (surface() == nullptr) {
        return;
    }
    surface()->setMuriTapOnSlideThresholdMs(thresholdMs);
    refreshFromBackend();
}

void PreviewModel::setSmoothStarErase(bool enabled)
{
    if (surface() == nullptr) {
        return;
    }
    lastRegularMode_ = enabled ? RenderMode::Native : RenderMode::EraseByArea;
    if (surface()->muriRenderMode() != RenderMode::MaimuriDxStyle) {
        surface()->setMuriRenderMode(lastRegularMode_);
    }
    refreshFromBackend();
}

void PreviewModel::stop() { playbackControl()->stop(); }

void PreviewModel::togglePlayback() { playbackControl()->togglePlayback(); }

void PreviewModel::stopOrPlay() { playbackControl()->stopOrPlay(); }

void PreviewModel::setPlaybackRangeEnabled(bool enabled, double startSecond, double endSecond)
{
    playbackControl()->setPlaybackRangeEnabled(enabled, startSecond, endSecond);
}

void PreviewModel::adjustRate(int direction)
{
    playbackControl()->nudgePlaybackRate(direction);
    applyRateCommandResult(QStringLiteral("nudge"), QStringLiteral("direction=%1").arg(direction));
}

void PreviewModel::logPreviewInteraction(const QString& action, const QString& payload)
{
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("ui/preview_interaction"),
        action.trimmed().isEmpty()
            ? payload
            : (payload.isEmpty() ? action : QStringLiteral("%1 %2").arg(action, payload)),
        true);
}

void PreviewModel::beginScrub() { playbackControl()->beginScrub(); }

void PreviewModel::updateScrub(double second) { playbackControl()->updateScrub(second); }

void PreviewModel::endScrub(double second) { playbackControl()->endScrub(second); }

} // namespace miacode::ui
