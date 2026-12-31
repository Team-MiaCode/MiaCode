#pragma once

#include <QHash>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

struct TimelineNoteMarker;
enum class SimaiValidationLocale;

enum class MuriKind {
    SlideTooFast,
    SlideHeadTap,
    TapOnSlide,
    Overlap,
    MultiTouch,
};

enum class MuriAlertLevel {
    Muri,
    Warning,
};

enum class MuriDetailKind {
    None,
    SlideHeadStartEarlyJudgeTap,
    SlideHeadJumpStartEarlyJudgeTap,
    SlideHeadStartEarlyJudge,
    SlideHeadJumpStartEarlyJudge,
    TapOnSlideCollide,
    EarlyJudgedBy,
    ResolvedOutsideWindow,
    MultiTouchFormedBy,
    FormedOverlapSamePosition,
    FormedOverlapAtSamePosition,
    SlideHeadTriggerEarlyJudged,
    PadTriggerEarlyJudged,
    SimpleNoteMissedWindowOverlap,
    SlideRuntimeOutsideWindow,
    WifiRuntimeOutsideWindow,
    SlideClearedEarly,
    WifiClearedEarly,
    StaticReference,
    RuntimeHandMultiTouch,
};

enum class AreaJudgeCause {
    Self,
    Other,
    ExistingHold,
    Unknown,
};

enum class MuriJudgeSpriteKind {
    Simple,
    SlideStraight,
    SlideCircleCcw,
    SlideCircleCw,
    WifiUp,
    WifiDown,
};

enum class MuriSimpleJudgeEffect {
    Good,
    Perfect,
};

struct MuriPadWindow {
    QString pad;
    double startSecond = 0.0;
    double endSecond = 0.0;
    QString sourceMarkerKey;
    QString sourceType;
};

struct MuriActionTrail {
    QString sourceMarkerKey;
    QString sourceType;
    double startSecond = 0.0;
    double endSecond = 0.0;
    double radius = 0.0;
    QVector<QPointF> points;
};

struct MuriDetailArgs {
    QString left;
    QString right;
    QString gapText;
    QString perfectWindowText;
    QString deltaText;
    QString handCount;
    QString actions;
    MuriAlertLevel alert = MuriAlertLevel::Muri;
};

struct MuriCheckpointState {
    double proportion = 0.0;
    double second = -1.0;
    QStringList pads;
    QString causeMarkerKey;
    QString causeType;
    AreaJudgeCause cause = AreaJudgeCause::Unknown;
    bool skipped = false;
};

struct MuriSegmentState {
    QVector<QVector<MuriCheckpointState>> areaCheckpoints;
    double completedSecond = -1.0;
    double expectedCompletedSecond = -1.0;
    double criticalSecond = -1.0;
};

struct MarkerMuriState {
    QString markerKey;
    QString markerType;
    int line = 1;
    int col = 1;
    double second = 0.0;
    double endSecond = 0.0;
    bool earlyCleared = false;
    double flashSecond = -1.0;
    QVector<MuriSegmentState> slideSegments;
    QVector<QVector<QVector<MuriCheckpointState>>> wifiLaneAreas;
    QVector<QVector<double>> wifiLaneProgressSeconds;
    double wifiCompletedSecond = -1.0;
    double wifiExpectedCompletedSecond = -1.0;
    double wifiPadCSecond = -1.0;
    double wifiCriticalSecond = -1.0;
};

struct MuriDiagnostic {
    MuriKind kind = MuriKind::SlideTooFast;
    MuriAlertLevel alertLevel = MuriAlertLevel::Muri;
    double second = 0.0;
    double anchorSecond = -1.0;
    int line = 1;
    int col = 1;
    // Report-local group for the active Wifi paths, other Slides and presses.
    int wifiPanelGroup = -1;
    QString markerKey;
    QString title;
    QString detail;
    MuriDetailKind detailKind = MuriDetailKind::None;
    MuriDetailArgs detailArgs;
};

struct MuriJudgeSpriteEvent {
    MuriJudgeSpriteKind kind = MuriJudgeSpriteKind::Simple;
    MuriSimpleJudgeEffect simpleEffect = MuriSimpleJudgeEffect::Good;
    double second = 0.0;
    double spawnSecond = 0.0;
    QString markerKey;
    QString pad;
    int lane = 1;
};

struct MuriStaticReferenceNote {
    QString markerKey;
    QString markerType;
    QString pad;
    QString slideDisplayKey;
    QString slideTrackKey;
    int line = 1;
    int col = 1;
    int lane = 1;
    int endLane = 1;
    double second = 0.0;
    double endSecond = -1.0;
    double slideTraceSecond = -1.0;
    bool hasProtection = false;
    bool headStarTapLike = false;
};

// References share immutable source notes across every detected relationship.
using MuriStaticReferenceNotePtr = std::shared_ptr<const MuriStaticReferenceNote>;

struct MuriStaticReference {
    MuriKind kind = MuriKind::Overlap;
    MuriAlertLevel alertLevel = MuriAlertLevel::Muri;
    MuriStaticReferenceNotePtr affected;
    MuriStaticReferenceNotePtr cause;
    double deltaSecond = 0.0;
    bool hasDelta = false;
    bool slideHeadHasTapOnSlide = false;
};

struct MuriAnalysisReport {
    QHash<QString, MarkerMuriState> markerStates;
    QVector<MuriDiagnostic> diagnostics;
    QVector<MuriJudgeSpriteEvent> judgeSpriteEvents;
    QVector<MuriPadWindow> padWindows;
    QVector<MuriActionTrail> actionTrails;
    QString sourceSignature;
    // Monotonic identity of this report's CONTENT, stamped every time a fresh analysis
    // result is stored (MainWindow state muriAnalysisReportRevisionCounter_). Lets consumers
    // cheaply skip a redundant re-apply: PreviewRuntime::setMuriAnalysisReport compares this to
    // avoid a per-play sceneContentRevision bump + full QSG rebuild when the report is
    // unchanged (the ~4MB/play RHI-churn leak). 0 = empty / never-analysed.
    quint64 revision = 0;

    bool isEmpty() const
    {
        return markerStates.isEmpty()
            && diagnostics.isEmpty()
            && judgeSpriteEvents.isEmpty()
            && padWindows.isEmpty()
            && actionTrails.isEmpty();
    }
};

QString makeMarkerAnalysisKey(const TimelineNoteMarker& marker);
QString muriKindDisplayName(MuriKind kind, bool chineseUi);
QString muriKindText(MuriKind kind);
QString muriAlertLevelDisplayName(MuriAlertLevel level, bool chineseUi);
QString muriDetailKindKey(MuriDetailKind kind);
QString renderMuriDetail(
    MuriDetailKind kind,
    const MuriDetailArgs& args,
    SimaiValidationLocale locale);
QString renderMuriDiagnosticDetail(
    const MuriDiagnostic& diagnostic,
    SimaiValidationLocale locale);
