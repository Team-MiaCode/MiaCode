#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include "core/analysis/MuriRenderOptions.h"

#include "app/services/PlaybackControl.h"
#include "app/services/PreviewSurface.h"

#include "app/services/ShellNotifications.h"


// Real-time preview state exposed to the pure-QML UI. Playback and rendering
// remain owned by MiaCode's preview runtime.
//
// This reads MainWindow directly. It used to read QuickShellController, which
// polled ~25 unrelated values off MainWindow on a timer that ran whether or not
// anything was playing. Everything is pushed now: shellPresentationChanged for
// discrete shell state, shellPreviewPlayheadChanged from the one function that
// moves the playhead. The playhead briefly went through a sampling timer
// instead, which is worse in both directions — it aliased the clock during
// playback, and it never started at all when playback began somewhere that did
// not announce itself.
namespace miacode::ui {

class PreviewModel final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(double positionSeconds READ positionSeconds WRITE setPositionSeconds NOTIFY positionChanged)
    Q_PROPERTY(double durationSeconds READ durationSeconds NOTIFY transportChanged)
    Q_PROPERTY(double lowerBoundSeconds READ lowerBoundSeconds NOTIFY transportChanged)
    Q_PROPERTY(double rate READ rate WRITE setRate NOTIFY transportChanged)
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(QString renderMode READ renderMode NOTIFY renderModeChanged)
    Q_PROPERTY(QString renderModeLabel READ renderModeLabel NOTIFY renderModeChanged)
    Q_PROPERTY(bool muriCheckEnabled READ muriCheckEnabled NOTIFY renderModeChanged)
    Q_PROPERTY(bool smoothStarErase READ smoothStarErase NOTIFY renderModeChanged)
    // 无理检测 parameters: 手部半径 (1080 px reference) and 撞尾阈值 (ms), plus the
    // slider ranges, so the menu states no limits of its own.
    Q_PROPERTY(int muriHandRadiusPx READ muriHandRadiusPx NOTIFY muriParametersChanged)
    Q_PROPERTY(int muriTapOnSlideThresholdMs READ muriTapOnSlideThresholdMs NOTIFY muriParametersChanged)
    Q_PROPERTY(QVariantMap muriParameterRanges READ muriParameterRanges CONSTANT)
    Q_PROPERTY(QString iconSkinRevision READ iconSkinRevision NOTIFY iconSkinChanged)
    Q_PROPERTY(QVariantList statistics READ statistics NOTIFY statisticsChanged)
    Q_PROPERTY(bool statisticsAvailable READ statisticsAvailable NOTIFY statisticsChanged)
    Q_PROPERTY(QObject* runtime READ runtime CONSTANT)
    Q_PROPERTY(QObject* mediaHost READ mediaHost CONSTANT)
    // Aspect of the preview canvas, used by the split view to size the pane.
    Q_PROPERTY(double canvasAspectRatio READ canvasAspectRatio NOTIFY presentationChanged)

public:
    explicit PreviewModel(miacode::ShellNotifications& notifications,
                             miacode::PreviewSurface*& surfaceSlot,
                             miacode::PlaybackControl*& controlSlot,
                             QObject* parent = nullptr);

    double positionSeconds() const;
    double durationSeconds() const;
    double lowerBoundSeconds() const;
    double rate() const;
    bool playing() const;
    QString renderMode() const;
    QString renderModeLabel() const;
    bool muriCheckEnabled() const;
    bool smoothStarErase() const;
    int muriHandRadiusPx() const;
    int muriTapOnSlideThresholdMs() const;
    QVariantMap muriParameterRanges() const;
    QVariantList statistics() const;
    bool statisticsAvailable() const;
    QString currentSkinDirectory() const;
    QString iconSkinRevision() const { return QString::number(qHash(skinDirectory_)); }
    QObject* runtime() const;
    QObject* mediaHost() const;
    double canvasAspectRatio() const;

    void setPositionSeconds(double value);
    void setRate(double value);
    void setPlaying(bool value);
    Q_INVOKABLE void toggleRenderMode();
    Q_INVOKABLE void setMuriCheckEnabled(bool enabled);
    Q_INVOKABLE void setSmoothStarErase(bool enabled);
    Q_INVOKABLE void setMuriHandRadiusPx(int radiusPx);
    Q_INVOKABLE void setMuriTapOnSlideThresholdMs(int thresholdMs);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void togglePlayback();
    Q_INVOKABLE void pauseForNavigation();
    Q_INVOKABLE void stopOrPlay();
    Q_INVOKABLE void setPlaybackRangeEnabled(bool enabled, double startSecond, double endSecond);
    // Step the rate one stop (-1 slower / +1 faster) along the menu's ladder.
    Q_INVOKABLE void adjustRate(int direction);
    // Debug hook the preview surface calls on pointer interaction.
    Q_INVOKABLE void logPreviewInteraction(const QString& action, const QString& payload = QString());
    Q_INVOKABLE void beginScrub();
    Q_INVOKABLE void updateScrub(double second);
    Q_INVOKABLE void endScrub(double second);

signals:
    void positionChanged();
    void iconSkinChanged();
    void transportChanged();
    void playingChanged();
    void renderModeChanged();
    void muriParametersChanged();
    void statisticsChanged();
    void presentationChanged();

private:
    void refreshFromBackend(bool force = false);
    // Pull the rate back out of the backend after a rate command and record
    // what landed; see the note at the definition.
    void applyRateCommandResult(const QString& action, const QString& request);
    void rebuildStatistics();
    void refreshSkinDirectory();
    void updateV2UiProbePlaybackState();
    void resetV2UiProbe();
    void appendV2UiProbeSummary() const;

    miacode::ShellNotifications* notifications_ = nullptr;
    // Bound to the assembly's slot, not a snapshot.
    miacode::PreviewSurface** surfaceSlot_ = nullptr;
    miacode::PreviewSurface* surface() const
    {
        return surfaceSlot_ != nullptr ? *surfaceSlot_ : nullptr;
    }
    // Bound to the assembly's slot, not a snapshot. Same shape as surface():
    // transport commands go through this directly, with no null check, same
    // as they already did through surface().
    miacode::PlaybackControl** controlSlot_ = nullptr;
    miacode::PlaybackControl* playbackControl() const
    {
        return controlSlot_ != nullptr ? *controlSlot_ : nullptr;
    }
    double positionSeconds_ = 0.0;
    double durationSeconds_ = 0.0;
    double lowerBoundSeconds_ = 0.0;
    double rate_ = 1.0;
    bool playing_ = false;
    QString renderMode_;
    QString renderModeLabel_;
    RenderMode lastRegularMode_ = RenderMode::Native;
    bool muriCheckEnabled_ = false;
    bool smoothStarErase_ = true;
    int muriHandRadiusPx_ = miacode::muri::kHandRadiusDefaultPx;
    int muriTapOnSlideThresholdMs_ = miacode::muri::kStaticTapOnSlideThresholdDefaultMs;
    QStringList statisticsTexts_;
    bool statisticsAvailable_ = false;
    QString skinDirectory_;
    QVariantList statistics_;
    bool v2UiProbeEnabled_ = false;
    bool v2UiProbePlaybackActive_ = false;
    mutable qint64 v2UiProbeStatisticsRebuildCount_ = 0;
    mutable qint64 v2UiProbeStatisticsBuildNs_ = 0;
    mutable qint64 v2UiProbeStatisticsBuildMaxNs_ = 0;
    mutable qint64 v2UiProbeSkinResolveNs_ = 0;
    mutable qint64 v2UiProbeSkinResolveMaxNs_ = 0;
    qint64 v2UiProbeShellStateChangeCount_ = 0;
};
} // namespace miacode::ui
