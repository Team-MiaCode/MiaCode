#include "core/chart/parser/SimaiParser.h"

#include <algorithm>

#include <QCoreApplication>
#include <QSet>
#include <QTextStream>
#include <QtMath>

#include <iterator>
#include <limits>

#include "core/analysis/MuriConfig.h"
#include "core/analysis/MuriRenderOptions.h"
#include "core/analysis/MuriTypes.h"
#include "core/chart/model/TimelineMarkerOffset.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriAnalyzerInternal.h"
#include "core/analysis/MuriRuntimeModelBuilder.h"
#include "core/analysis/MuriSlideWifiJudge.h"
#include "core/analysis/MuriPanelEntries.h"
#include "core/analysis/MuriStaticChecker.h"
#include "core/analysis/TimelineSlowRefresh.h"

namespace {

using miacode::timeline::offset::NonFiniteHandling;
using miacode::timeline::offset::shiftedNoteMarkers;

struct AnalyzedChart {
    SimaiParseResult parsed;
    MuriAnalysisReport report;
    QVector<MuriStaticReference> staticReferences;
    QVector<miacode::muri::MuriPanelEntry> visibleEntries;
};

bool nearlyEqual(double a, double b, double epsilon = 1e-6)
{
    return qAbs(a - b) <= epsilon;
}

bool finalAreasJudgedBy(const MarkerMuriState& state, AreaJudgeCause cause, const QString& sourceKey)
{
    const auto matches = [&](const QVector<QVector<MuriCheckpointState>>& areas) {
        if (areas.isEmpty() || areas.last().isEmpty()) return false;
        const auto& hit = areas.last().last();
        return hit.cause == cause && hit.causeMarkerKey == sourceKey;
    };
    if (state.markerType == QLatin1String("wifi")) {
        if (state.wifiLaneAreas.size() != 3) return false;
        for (const auto& lane : state.wifiLaneAreas) {
            if (!matches(lane)) return false;
        }
        return true;
    }
    return state.slideSegments.size() == 1 && matches(state.slideSegments.first().areaCheckpoints);
}

AnalyzedChart analyzeChart(const QString& chartText, double firstSeconds = 0.0)
{
    AnalyzedChart result;
    result.parsed = SimaiParser::parseForTimeline(chartText);
    const QVector<TimelineNoteMarker> shiftedMarkers =
        shiftedNoteMarkers(result.parsed.noteMarkers, firstSeconds, NonFiniteHandling::PassThrough);
    result.report = MuriAnalyzer::analyze(shiftedMarkers);
    result.staticReferences = miacode::muri::buildStaticMuriReferences(
        shiftedMarkers,
        static_cast<double>(miacode::muri::kStaticTapOnSlideThresholdDefaultMs) / 1000.0);
    result.visibleEntries = miacode::muri::buildVisibleMuriPanelEntries(result.report, result.staticReferences);
    return result;
}

int countDiagnostics(const QVector<MuriDiagnostic>& diagnostics, MuriKind kind)
{
    int count = 0;
    for (const MuriDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.kind == kind) {
            ++count;
        }
    }
    return count;
}

int countStaticReferences(const QVector<MuriStaticReference>& references, MuriKind kind)
{
    int count = 0;
    for (const MuriStaticReference& reference : references) {
        if (reference.kind == kind) {
            ++count;
        }
    }
    return count;
}

int countVisibleEntries(const QVector<miacode::muri::MuriPanelEntry>& entries, MuriKind kind)
{
    int count = 0;
    for (const miacode::muri::MuriPanelEntry& entry : entries) {
        if (entry.kind == kind) {
            ++count;
        }
    }
    return count;
}

int countDiagnosticsWithAlertLevel(
    const QVector<MuriDiagnostic>& diagnostics,
    MuriKind kind,
    MuriAlertLevel alertLevel)
{
    int count = 0;
    for (const MuriDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.kind == kind && diagnostic.alertLevel == alertLevel) {
            ++count;
        }
    }
    return count;
}

int countStaticReferencesWithAlertLevel(
    const QVector<MuriStaticReference>& references,
    MuriKind kind,
    MuriAlertLevel alertLevel)
{
    int count = 0;
    for (const MuriStaticReference& reference : references) {
        if (reference.kind == kind && reference.alertLevel == alertLevel) {
            ++count;
        }
    }
    return count;
}

int countVisibleEntriesWithAlertLevel(
    const QVector<miacode::muri::MuriPanelEntry>& entries,
    MuriKind kind,
    MuriAlertLevel alertLevel)
{
    int count = 0;
    for (const miacode::muri::MuriPanelEntry& entry : entries) {
        if (entry.kind == kind && entry.alertLevel == alertLevel) {
            ++count;
        }
    }
    return count;
}

const MuriDiagnostic* firstDiagnostic(const QVector<MuriDiagnostic>& diagnostics, MuriKind kind)
{
    for (const MuriDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.kind == kind) {
            return &diagnostic;
        }
    }
    return nullptr;
}

const MuriStaticReference* firstStaticReference(const QVector<MuriStaticReference>& references, MuriKind kind)
{
    for (const MuriStaticReference& reference : references) {
        if (reference.kind == kind) {
            return &reference;
        }
    }
    return nullptr;
}

const miacode::muri::MuriPanelEntry* firstVisibleEntry(
    const QVector<miacode::muri::MuriPanelEntry>& entries,
    MuriKind kind)
{
    for (const miacode::muri::MuriPanelEntry& entry : entries) {
        if (entry.kind == kind) {
            return &entry;
        }
    }
    return nullptr;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    QTextStream err(stderr);

    int failed = 0;
    const auto expect = [&](bool condition, const QString& message) {
        if (condition) {
            out << "[PASS] " << message << '\n';
            return;
        }
        err << "[FAIL] " << message << '\n';
        ++failed;
    };

    {
        const auto chart = SimaiParser::parseForTimeline(
            QStringLiteral("(120){4}1h[#7200]/3h[#7200]/5h[#7200],\nE"));
        const auto expected = MuriAnalyzer::analyze(chart.noteMarkers);
        expect(chart.noteMarkers.size() == 3
                   && countDiagnostics(expected.diagnostics, MuriKind::MultiTouch) == 1,
               QStringLiteral("an unchanged two-hour chord retains one multi-touch finding"));
        if (!chart.noteMarkers.isEmpty()) {
            for (double invalid : {12000000.0, -12000000.0,
                                   std::numeric_limits<double>::quiet_NaN(),
                                   std::numeric_limits<double>::infinity()}) {
                auto mixed = chart.noteMarkers;
                auto extra = mixed.constFirst();
                extra.endSecond = invalid;
                mixed.append(extra);
                const auto result = MuriAnalyzer::analyze(mixed);
                expect(result.sourceSignature == expected.sourceSignature
                           && result.diagnostics.size() == expected.diagnostics.size(),
                       QStringLiteral("unrepresentable times leave playable note diagnostics intact"));
                auto mine = mixed.constFirst();
                mine.isMine = true;
                mixed.append(mine);
                const auto withMine = MuriAnalyzer::analyze(mixed);
                expect(withMine.sourceSignature == expected.sourceSignature
                           && withMine.diagnostics.size() == expected.diagnostics.size(),
                       QStringLiteral("ignoring mines still filters out-of-range times"));
            }
        }
    }

    {
        const auto signature = [](const QString& token, double first = 0.0) {
            return buildTimelinePreviewRefreshState(
                QStringLiteral("(120){4}") + token + QStringLiteral(",\nE"), first).noteMarkerSignature;
        };
        const auto tap = signature(QStringLiteral("1"));
        expect(!tap.isEmpty() && tap == signature(QStringLiteral("1"))
                   && buildTimelinePreviewRefreshState(QStringLiteral("E"), 0.0).noteMarkerSignature.isEmpty(),
               QStringLiteral("preview keys are deterministic and an empty scene keeps its empty key"));
        expect(signature(QStringLiteral("<HS*1>1")) != signature(QStringLiteral("<HS*2>1"))
                   && tap != signature(QStringLiteral("1m")) && tap != signature(QStringLiteral("1"), 0.4e-6),
               QStringLiteral("flow speed, mine status and exact offsets invalidate preview markers"));
        const auto slide = signature(QStringLiteral("8-4[4:1]"));
        const auto head = signature(QStringLiteral("8m-4[4:1]"));
        const auto track = signature(QStringLiteral("8-4m[4:1]"));
        expect(!slide.isEmpty() && !head.isEmpty() && !track.isEmpty()
                   && slide != head && slide != track && head != track,
               QStringLiteral("slide head and track mines have independent preview keys"));
        // Flip every stored marker flag in isolation. In particular, don't
        // let a parser-derived change to a second field mask a dropped bit.
        using Marker = TimelineNoteMarker;
        constexpr bool Marker::* fields[] = {
            &Marker::tapUsesStarMaterial, &Marker::tapStarDouble, &Marker::isEach, &Marker::isBreak,
            &Marker::isEx, &Marker::isFirework, &Marker::isMine, &Marker::onSlide, &Marker::slideHead,
            &Marker::tailOnSlideHead, &Marker::slideEach, &Marker::sameHeadSlide, &Marker::beforeSlide,
            &Marker::afterSlide, &Marker::headEach, &Marker::headBreak, &Marker::headEx,
            &Marker::slideHeadUsesTapMaterial, &Marker::trackBreak, &Marker::trackMine,
            &Marker::headMine, &Marker::hasHeadStar, &Marker::headlessImmediate
        };
        SimaiParseResult one;
        one.noteMarkers.append(Marker{});
        QSet<QByteArray> keysByFlag{buildTimelinePreviewRefreshState(one, 0.0).noteMarkerSignature};
        for (auto field : fields) {
            bool& flag = one.noteMarkers.first().*field;
            flag = !flag;
            keysByFlag.insert(buildTimelinePreviewRefreshState(one, 0.0).noteMarkerSignature);
            flag = !flag;
        }
        expect(keysByFlag.size() == qsizetype(std::size(fields) + 1),
               QStringLiteral("each packed marker flag changes a distinct bit in the preview key"));
        const auto originalOrder = buildTimelinePreviewRefreshState(one, 0.0).noteMarkerSignature;
        ++one.noteMarkers.first().parseOrder;
        expect(originalOrder != buildTimelinePreviewRefreshState(one, 0.0).noteMarkerSignature,
               QStringLiteral("parse order alone invalidates the cached judgment"));
        auto parsed = SimaiParser::parseForTimeline(QStringLiteral("(120){4}4^6-2[8:3],\nE"));
        if (!parsed.noteMarkers.isEmpty()) {
            auto& keys = parsed.noteMarkers.first().slideSegmentKeys;
            keys = QStringList{QStringLiteral("a,b"), QStringLiteral("c")};
            const auto first = buildTimelinePreviewRefreshState(parsed, 0.0).noteMarkerSignature;
            keys = QStringList{QStringLiteral("a"), QStringLiteral("b,c")};
            expect(first != buildTimelinePreviewRefreshState(parsed, 0.0).noteMarkerSignature,
                   QStringLiteral("variable-length slide keys cannot collide across field boundaries"));
        } else {
            expect(false, QStringLiteral("preview key fixture parses a chained slide"));
        }
    }

    {
        using namespace miacode::muri::detail;
        bool sameTick = true;
        for (int origin : {0, 53, 648000}) {
            for (int distance : {-1, 0, 1, 23, 999, 1000, 1001}) {
                for (double offset : {-1e-8, 0.0, 0.99e-6, 1e-6, 1.01e-6}) {
                    const double start = tickToSecond(origin + distance) + offset;
                    int expected = origin;
                    while (expected < origin + 1000 && tickToSecond(expected) + 1e-6 < start) ++expected;
                    sameTick = sameTick && nextRuntimeEventTick(origin, origin + 1000, start) == expected;
                }
            }
        }
        expect(sameTick, QStringLiteral("idle jumps match the exact per-tick start check around its tolerance"));
    }

    {
        constexpr double lead = 3600.0;
        const auto parsed = SimaiParser::parseForTimeline(
            QStringLiteral("(120){4}1/3/5,,,,1-5[4:1],,,,2w6[4:1],,,,E"));
        const auto shifted = shiftedNoteMarkers(parsed.noteMarkers, lead, NonFiniteHandling::PassThrough);
        const auto original = MuriAnalyzer::analyze(parsed.noteMarkers);
        const auto delayed = MuriAnalyzer::analyze(shifted);
        const auto* early = firstDiagnostic(original.diagnostics, MuriKind::MultiTouch);
        const auto* late = firstDiagnostic(delayed.diagnostics, MuriKind::MultiTouch);
        expect(parsed.ok && early && late && nearlyEqual(early->second + lead, late->second)
                   && original.diagnostics.size() == delayed.diagnostics.size(),
               QStringLiteral("a long empty lead preserves multi-touch diagnostics and timing"));
        bool sameJudges = original.markerStates.size() == 2 && delayed.markerStates.size() == 2;
        for (int i = 0; i < shifted.size(); ++i) {
            const auto before = original.markerStates.constFind(makeMarkerAnalysisKey(parsed.noteMarkers.at(i)));
            if (before == original.markerStates.cend()) continue;
            const auto after = delayed.markerStates.constFind(makeMarkerAnalysisKey(shifted.at(i)));
            if (after == delayed.markerStates.cend()) {
                sameJudges = false;
                break;
            }
            if (before->markerType == QLatin1String("wifi")) {
                sameJudges = sameJudges && before->wifiCompletedSecond > 0.0
                    && nearlyEqual(before->wifiCompletedSecond + lead, after->wifiCompletedSecond);
            } else {
                sameJudges = sameJudges && before->slideSegments.size() == 1 && after->slideSegments.size() == 1
                    && nearlyEqual(before->slideSegments.first().completedSecond + lead,
                                   after->slideSegments.first().completedSecond);
            }
        }
        expect(sameJudges, QStringLiteral("idle gaps preserve slide and wifi completion ticks"));

        // A long jump must still sample each overlapping hand independently.
        for (const auto& token : {QStringLiteral("1>5[1:1]*>5[8:1]"), QStringLiteral("1w5[1:1]*w5[8:1]")}) {
            const auto afterGap = analyzeChart(QStringLiteral("(120){4}%1,,,,,,,,E").arg(token), lead);
            const auto& diagnostics = afterGap.report.diagnostics;
            const auto* earlyHit = firstDiagnostic(diagnostics, MuriKind::SlideTooFast);
            const int hitTick = token.contains(QLatin1Char('w')) ? 122 : 132;
            expect(afterGap.parsed.ok && afterGap.report.markerStates.size() == 2 && earlyHit
                       && countDiagnostics(diagnostics, MuriKind::SlideTooFast) == 1
                       && nearlyEqual(earlyHit->second, lead + miacode::muri::detail::tickToSecond(hitTick)),
                   token + QStringLiteral(" keeps the exact shared contact after a long idle gap"));
        }
    }

    {
        // 手部半径 is set in the 1080 px reference playfield the pad geometry is written in.
        // The default keeps the established hand; a configured radius is the footprint both
        // the runtime judge and the overlay hand trails use.
        MuriRenderOptions options;
        expect(options.handRadiusPx == miacode::muri::kHandRadiusDefaultPx
                   && nearlyEqual(miacode::muri::handRadiusForOptions(options), miacode::muri::kHandRadiusNormal),
               QStringLiteral("the default hand radius is the established reference hand"));

        const SimaiParseResult parsed = SimaiParser::parseForTimeline(
            QStringLiteral("(120){4}1,1h[4:1],B1,1-5[4:1],\nE\n"));
        expect(parsed.ok, QStringLiteral("hand radius chart parses"));
        options.handRadiusPx = 60;
        const double configuredRadius = miacode::muri::handRadiusForOptions(options);
        expect(nearlyEqual(configuredRadius, miacode::muri::kLogicalCanvasSize * 60.0 / 1080.0),
               QStringLiteral("a configured hand radius converts from the 1080 px reference"));

        const miacode::muri::detail::MuriRuntimeModel model =
            miacode::muri::detail::MuriRuntimeModelBuilder::build(parsed.noteMarkers);
        const auto actions = miacode::muri::detail::buildRuntimeHandActions(
            parsed.noteMarkers, model.notes, model.touchGroups, model.touchGroupByChildNoteIndex,
            configuredRadius, true);
        bool actionsUseRadius = !actions.isEmpty();
        for (const auto& action : actions) {
            actionsUseRadius = actionsUseRadius && nearlyEqual(action.radius, configuredRadius);
        }
        expect(actionsUseRadius, QStringLiteral("the runtime judge's hands use the configured radius"));

        const MuriAnalysisReport report = MuriAnalyzer::analyze(parsed.noteMarkers, options);
        bool trailsUseRadius = !report.actionTrails.isEmpty();
        for (const MuriActionTrail& trail : report.actionTrails) {
            trailsUseRadius = trailsUseRadius && nearlyEqual(trail.radius, configuredRadius);
        }
        expect(trailsUseRadius, QStringLiteral("the overlay hand trails use the configured radius"));

        expect(miacode::muri::kHandRadiusMinPx == 0 && miacode::muri::kHandRadiusMaxPx == 60
                   && miacode::muri::kHandRadiusMaxPx == 2 * miacode::muri::kHandRadiusDefaultPx
                   && miacode::muri::normalizedHandRadiusPx(0) == 0,
               QStringLiteral("the hand radius spans 0%-200% of the default hand"));
        expect(miacode::muri::normalizedHandRadiusPx(100000) == miacode::muri::kHandRadiusMaxPx
                   && miacode::muri::normalizedHandRadiusPx(-3) == miacode::muri::kHandRadiusMinPx,
               QStringLiteral("an out-of-range hand radius is clamped"));
    }

    for (const QString& token : {QStringLiteral("1>5[8:1]*>5[1:1]"), QStringLiteral("1>5[1:1]*>5[8:1]"),
                                 QStringLiteral("1>5[8:1]/1>5[1:1]"), QStringLiteral("1>5[1:1]/1>5[8:1]"),
                                 QStringLiteral("1w5[8:1]*w5[1:1]"), QStringLiteral("1w5[1:1]*w5[8:1]")}) {
        const auto chart = analyzeChart(QStringLiteral("(120){4}%1,,,,,,,,E").arg(token));
        const auto& markers = chart.parsed.noteMarkers;
        expect(chart.parsed.ok && markers.size() == 2, token + QStringLiteral(" parses as two slides"));
        if (markers.size() != 2) continue;

        const int shortIndex = markers.at(0).endSecond < markers.at(1).endSecond ? 0 : 1;
        const QString shortKey = makeMarkerAnalysisKey(markers.at(shortIndex));
        const QString longKey = makeMarkerAnalysisKey(markers.at(1 - shortIndex));
        const auto& report = chart.report;
        expect(shortKey != longKey && report.markerStates.size() == 2,
            token + QStringLiteral(" preserves two independent slide states"));
        const auto fast = report.markerStates.value(shortKey);
        const auto slow = report.markerStates.value(longKey);
        const bool wifi = token.contains(QLatin1Char('w'));
        expect(!fast.earlyCleared && slow.earlyCleared,
            token + QStringLiteral(" only the long slide clears early"));
        expect(finalAreasJudgedBy(fast, AreaJudgeCause::Self, shortKey)
                   && finalAreasJudgedBy(slow, AreaJudgeCause::Other, shortKey),
            token + QStringLiteral(" the short slide reaches both tracks' final areas"));

        const auto* inner = firstDiagnostic(report.diagnostics, MuriKind::SlideTooFast);
        expect(inner && inner->markerKey == longKey && inner->detailKind == MuriDetailKind::EarlyJudgedBy
                   && countDiagnostics(report.diagnostics, MuriKind::SlideTooFast) == 1
                   && countVisibleEntries(chart.visibleEntries, MuriKind::SlideTooFast) == 1,
            token + QStringLiteral(" reports one runtime inner collision on the long slide"));
        expect(countVisibleEntries(chart.visibleEntries, MuriKind::Overlap) == (token.contains(QLatin1Char('/')) ? 1 : 0),
            token + QStringLiteral(" only separate heads overlap"));
        const auto& events = report.judgeSpriteEvents;
        const auto expectedSprite = wifi ? MuriJudgeSpriteKind::WifiDown : MuriJudgeSpriteKind::SlideCircleCw;
        expect(inner && events.size() == 1 && events.first().kind == expectedSprite
                   && events.first().markerKey == longKey && events.first().lane == 5
                   && nearlyEqual(events.first().second, inner->second)
                   && nearlyEqual(inner->second, (wifi ? 122.0 : 132.0) / miacode::muri::kJudgeTps),
            token + QStringLiteral(" shows one matching FAST GOOD at lane 5"));
    }

    for (const QString& token : {QStringLiteral("1>5[8:1]*>5[8:1]"), QStringLiteral("1>5[8:1]*>5[16:3]")}) {
        const auto chart = analyzeChart(QStringLiteral("(120){4}%1,,,,E").arg(token));
        expect(chart.parsed.ok && chart.report.markerStates.size() == 2
                   && chart.visibleEntries.isEmpty() && chart.report.judgeSpriteEvents.isEmpty(),
            token + QStringLiteral(" in-window finishes keep both states without inner or overlap"));
    }

    for (const QString& token : {QStringLiteral("1>5[8:1]m*>5[1:1]"), QStringLiteral("1>5[1:1]*>5[8:1]m"),
                                 QStringLiteral("1>5[8:1]m/1>5[1:1]"), QStringLiteral("1w5[1:1]*w5[8:1]m")}) {
        const auto chart = analyzeChart(QStringLiteral("(120){4}%1,,,,,,,,E").arg(token));
        const auto& markers = chart.parsed.noteMarkers;
        expect(chart.parsed.ok && markers.size() == 2 && markers.first().trackMine != markers.last().trackMine,
            token + QStringLiteral(" has one playable branch and one mine"));
        if (markers.size() != 2) continue;
        const auto& playable = markers.first().trackMine ? markers.last() : markers.first();
        const auto key = makeMarkerAnalysisKey(playable);
        const auto& report = chart.report;
        expect(report.markerStates.size() == 1 && finalAreasJudgedBy(report.markerStates.value(key), AreaJudgeCause::Self, key)
                   && report.diagnostics.isEmpty() && report.judgeSpriteEvents.isEmpty() && chart.visibleEntries.isEmpty(),
            token + QStringLiteral(" a dodged track cannot trigger a playable branch"));
    }

    // At 90 BPM a long Wifi can finish outside the critical window on its
    // own. A coincident second path must not turn that contact into a foreign hit.
    for (const QString& token : {QStringLiteral("1w5[1:1]*w5[1:1]"), QStringLiteral("1>2[1:2]*>2[1:2]")}) {
        const auto chart = analyzeChart(QStringLiteral("(90){4}%1,,,,,,,,,,,,E").arg(token));
        const auto& report = chart.report;
        expect(chart.parsed.ok && report.markerStates.size() == 2
                   && countDiagnostics(report.diagnostics, MuriKind::SlideTooFast) == 0
                   && chart.visibleEntries.isEmpty() && report.judgeSpriteEvents.isEmpty(),
            token + QStringLiteral(" simultaneous self contacts never cause an inner collision"));
        for (const auto& marker : chart.parsed.noteMarkers) {
            const auto key = makeMarkerAnalysisKey(marker);
            expect(finalAreasJudgedBy(report.markerStates.value(key), AreaJudgeCause::Self, key),
                token + QStringLiteral(" each track owns its final contact"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(QStringLiteral(
            "(146){16}6qq3[4:4]/4<2[4:4]*<2<4b[4:8],,,,,,,,,,,,,,,,,,,,,,,,E"));
        expect(analyzed.parsed.ok, QStringLiteral("Overchannel embedded slide repro parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("a slide ending inside a matching chain has no extra release-tail hand"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 0,
            QStringLiteral("Overchannel embedded slide leaves no multitouch panel entry"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(QStringLiteral(
            "(110){24}4^1[8:1]/3^6[8:1],,,,,,4h[384:1]/3h[384:1],,,,E"));
        expect(analyzed.parsed.ok, QStringLiteral("Itowokashi short-hold slide start repro parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("short holds at slide motion start do not add independent hands"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 0,
            QStringLiteral("short-hold slide starts leave no multitouch panel entry"));
        for (const TimelineNoteMarker& marker : analyzed.parsed.noteMarkers) {
            if (marker.type == QLatin1String("hold")) {
                expect(marker.endSecond > marker.second,
                    QStringLiteral("short-hold chart timing and type remain intact"));
                const QString key = makeMarkerAnalysisKey(marker);
                bool hasPressTrail = false;
                for (const MuriActionTrail& trail : analyzed.report.actionTrails) {
                    hasPressTrail |= trail.sourceMarkerKey == key;
                }
                expect(!hasPressTrail,
                    QStringLiteral("short-hold slide starts also reuse the slide overlay hand"));
            }
        }

        for (const QString& duration : {QStringLiteral("120:1"), QStringLiteral("#0.017")}) {
            const auto boundary = analyzeChart(QStringLiteral(
                "(120){4}1-5[4:2]/3-7[4:2],1h[%1]/3h[%1],,,,E").arg(duration));
            expect(boundary.parsed.ok, QStringLiteral("short-hold boundary repro parses"));
            expect(countDiagnostics(boundary.report.diagnostics, MuriKind::MultiTouch)
                       == (duration == QLatin1String("120:1") ? 0 : 1),
                QStringLiteral("only holds lasting at most one frame reuse the slide start"));
        }
        const auto independent = analyzeChart(QStringLiteral("(110){4}1h[384:1]/2/3,E"));
        expect(countDiagnostics(independent.report.diagnostics, MuriKind::MultiTouch) == 1,
            QStringLiteral("an independent short hold still counts toward real triple presses"));
    }

    {
        const auto parsed = SimaiParser::parseForTimeline(QStringLiteral(
            "(159){16}4,4,8,3,6,1,5-8[8:1],4,7,2,5V74[32:7],,,4,,,,,,,,E"));
        expect(parsed.ok, QStringLiteral("Kaijin B6/A6 judge-area repro parses"));
        for (int radius : {0, 15, 30, 60}) {
            MuriRenderOptions options;
            options.handRadiusPx = radius;
            const auto report = MuriAnalyzer::analyze(parsed.noteMarkers, options);
            expect(countDiagnostics(report.diagnostics, MuriKind::SlideTooFast) == 0,
                QStringLiteral("one B6 release cannot advance both repeated areas at hand radius %1").arg(radius));
        }

        const auto repeated = analyzeChart(QStringLiteral(
            "(150){16}5-8[8:1],,,,5V74[8:1],,4,,E"));
        expect(repeated.parsed.ok, QStringLiteral("repeated B6 release repro parses"));
        expect(countDiagnostics(repeated.report.diagnostics, MuriKind::SlideTooFast) == 0,
            QStringLiteral("repeated B6 release does not skip A7 and early-clear the slide"));
        const auto ordinary = analyzeChart(QStringLiteral(
            "(150){16}5-8[8:1],,,,7-4[8:1],,4,,E"));
        expect(countDiagnostics(ordinary.report.diagnostics, MuriKind::SlideTooFast) == 1,
            QStringLiteral("ordinary B5 activation still permits a legitimate skip"));
    }

    {
        using namespace miacode::muri::detail;
        const auto simulatePresses = [](const QString& shape, bool reenterB6, bool duplicate) {
            auto parsed = SimaiParser::parseForTimeline(QStringLiteral("(150){4}%1[8:1],,,E").arg(shape));
            auto markers = parsed.noteMarkers;
            if (duplicate) {
                auto second = markers.constFirst();
                second.sourceCol += 100;
                markers.append(second);
            }
            QVector<JudgeableSimpleNote> presses;
            const auto press = [&](const QString& pad, double start, double end) {
                JudgeableSimpleNote note;
                note.type = QStringLiteral("tap");
                note.pad = pad;
                note.markerKey = QStringLiteral("sensor_%1").arg(presses.size());
                note.momentSecond = start;
                note.pressEndSecond = end;
                presses.append(note);
            };
            if (shape == QLatin1String("5V74")) {
                press(QStringLiteral("A5"), 0.0, 0.02);
                press(QStringLiteral("B6"), 0.04, 0.08);
                if (reenterB6) {
                    press(QStringLiteral("B6"), 0.12, 0.14);
                }
            } else {
                press(QStringLiteral("A1"), 0.0, 0.02);
                press(QStringLiteral("A3"), 0.0, 0.02);
            }
            press(QStringLiteral("A4"), 0.18, 0.20);
            MuriRenderOptions options;
            options.handRadiusPx = 0;
            return simulateRuntimeSlideAndWifiJudgments(markers, presses, {}, {}, options);
        };
        const auto singleContact = simulatePresses(QStringLiteral("5V74"), false, false);
        expect(singleContact.size() == 1 && !singleContact.constBegin()->judgeBad,
            QStringLiteral("a single B6 contact cannot satisfy separated repeated areas"));
        const auto reentry = simulatePresses(QStringLiteral("5V74"), true, false);
        expect(reentry.size() == 1 && reentry.constBegin()->judgeBad,
            QStringLiteral("a later real B6 ON can advance the repeated area"));
        const auto sharedRelease = simulatePresses(QStringLiteral("1>4"), false, true);
        bool bothJudgedEarly = sharedRelease.size() == 2;
        for (const auto& result : sharedRelease) {
            bothJudgedEarly = bothJudgedEarly && result.judgeBad && result.judgeSecond < 0.3;
        }
        expect(bothJudgedEarly,
            QStringLiteral("different slide queues independently retain simultaneous-release tolerance"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n8>3[4:1],,,,,\n8,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("anchor repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("anchor repro emits one runtime slide-head-tap diagnostic"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("anchor repro emits one static slide-head-tap reference"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("anchor repro panel keeps one visible slide-head-tap entry"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::SlideHeadTap)) {
            expect(diagnostic->kind == MuriKind::SlideHeadTap,
                QStringLiteral("runtime anchor repro diagnostic kind is slide-head-tap"));
            expect(nearlyEqual(diagnostic->second, 0.25),
                QStringLiteral("runtime anchor repro keeps the actual early-judge second"));
            expect(nearlyEqual(diagnostic->anchorSecond, 0.3125),
                QStringLiteral("runtime anchor repro uses the affected tap as anchor second"));
            expect(diagnostic->line == 3 && diagnostic->col == 1,
                QStringLiteral("runtime anchor repro points at the affected tap"));
            expect(diagnostic->detail.contains(QStringLiteral("tap 8")),
                QStringLiteral("runtime anchor repro detail names the affected tap lane"));
            expect(diagnostic->detail.contains(QStringLiteral("will early-judge")),
                QStringLiteral("runtime anchor repro uses definite slide-head-tap wording for muri"));
            expect(diagnostic->detailKind == MuriDetailKind::SlideHeadJumpStartEarlyJudge,
                QStringLiteral("runtime anchor repro stores structured slide-head detail kind"));
            expect(diagnostic->detailArgs.right == QStringLiteral("tap 8"),
                QStringLiteral("runtime anchor repro stores affected tap as structured detail arg"));
        }

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::SlideHeadTap)) {
            expect(reference->cause->line == 2 && reference->cause->col == 1,
                QStringLiteral("static anchor repro keeps the earlier slide as cause"));
            expect(reference->affected->line == 3 && reference->affected->col == 1,
                QStringLiteral("static anchor repro keeps the later tap as affected"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::SlideHeadTap)) {
            expect(nearlyEqual(entry->second, 0.3125),
                QStringLiteral("anchor repro visible entry sorts by the affected tap"));
            expect(entry->line == 3 && entry->col == 1,
                QStringLiteral("anchor repro visible entry points at the affected tap"));
            expect(entry->isStatic,
                QStringLiteral("anchor repro static entry now suppresses the duplicate runtime entry"));
        }
    }

    {
        // Mine suppression: the anchor repro above emits one SlideHeadTap when
        // the slide head star is judgeable. Mine-ifying the slide (`8>3[4:1]m`)
        // makes the head star a mine, so no synthetic head-star judge note is
        // created and the slide never enters runtime judgment — zero diagnostics.
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n8>3[4:1]m,,,,,\n8,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("mine slide-head repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideHeadTap) == 0,
            QStringLiteral("mine slide head star emits NO slide-head-tap diagnostic"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideTooFast) == 0,
            QStringLiteral("mine slide emits NO slide-too-fast diagnostic"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideHeadTap) == 0,
            QStringLiteral("mine slide emits NO static slide-head-tap reference"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::TapOnSlide) == 0,
            QStringLiteral("mine slide emits NO static tap-on-slide reference"));
        expect(analyzed.visibleEntries.isEmpty(),
            QStringLiteral("mine slide emits NO visible Muri panel entry"));
    }

    {
        // The normal `8` in the anchor repro emits SlideHeadTap. Mine-ifying
        // only the affected note must suppress both runtime and static paths.
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n8>3[4:1],,,,,\n8m,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("mine affected-note repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideHeadTap) == 0,
            QStringLiteral("mine affected note emits NO runtime slide-head-tap diagnostic"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideHeadTap) == 0,
            QStringLiteral("mine affected note emits NO static slide-head-tap reference"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::SlideHeadTap) == 0,
            QStringLiteral("mine affected note emits NO visible slide-head-tap entry"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n8>3[4:1],,,,,\n8,\nE\n"),
            -0.125);
        expect(analyzed.parsed.ok, QStringLiteral("negative-time slide-head repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("negative-time slide-head repro keeps one runtime slide-head-tap diagnostic"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("negative-time slide-head repro keeps one static slide-head-tap reference"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("negative-time slide-head repro keeps one visible slide-head-tap entry"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::SlideHeadTap)) {
            expect(nearlyEqual(diagnostic->anchorSecond, 0.1875),
                QStringLiteral("negative-time slide-head repro reanchors to the affected tap"));
        }

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::SlideHeadTap)) {
            expect(reference->cause->second < -1e-6,
                QStringLiteral("negative-time slide-head repro keeps the static cause on the negative-time slide"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::SlideHeadTap)) {
            expect(nearlyEqual(entry->second, 0.1875),
                QStringLiteral("negative-time slide-head repro keeps the visible entry on the affected tap"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n8>4[4:1]/1>5[4:1],,,,,\n1-5[8:1],\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("synthetic head-star repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("synthetic head-star repro keeps one runtime slide-head-tap diagnostic"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 1,
            QStringLiteral("synthetic head-star repro now treats the helper star like a tap in multitouch"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("synthetic head-star repro keeps one static slide-head-tap reference"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::TapOnSlide) == 1,
            QStringLiteral("synthetic head-star repro now also catches the earlier slide tail on the head star"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::SlideHeadTap) == 1,
            QStringLiteral("synthetic head-star repro keeps one visible slide-head-tap entry"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 1,
            QStringLiteral("synthetic head-star repro keeps one visible multitouch entry"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::TapOnSlide) == 1,
            QStringLiteral("synthetic head-star repro keeps one visible tap-on-slide entry"));
        expect(analyzed.visibleEntries.size() == 3,
            QStringLiteral("synthetic head-star repro now shows the runtime multitouch alongside the head-star issues"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::SlideHeadTap)) {
            expect(diagnostic->detail.contains(QStringLiteral("star 1")),
                QStringLiteral("synthetic head-star repro runtime detail names the affected star lane"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::TapOnSlide)) {
            expect(entry->rawDetail.contains(QStringLiteral("star 1")),
                QStringLiteral("synthetic head-star repro visible tap-on-slide detail names the star lane"));
            expect(entry->line == 3 && entry->col == 2,
                QStringLiteral("synthetic head-star repro visible tap-on-slide anchors to the affected helper star"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(180){24}\n7/2-4[8:1],,,,,,1/2-6[8:1],\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("user star-alignment repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("user star-alignment repro merges synthetic head-star with slide head"));
        expect(analyzed.report.diagnostics.isEmpty(),
            QStringLiteral("user star-alignment repro keeps runtime diagnostics empty"));
        expect(analyzed.staticReferences.isEmpty(),
            QStringLiteral("user star-alignment repro keeps static references empty"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 0,
            QStringLiteral("user star-alignment repro keeps multitouch hidden"));
        expect(analyzed.visibleEntries.isEmpty(),
            QStringLiteral("user star-alignment repro keeps the panel empty"));
    }

    {
        const AnalyzedChart synthetic = analyzeChart(
            QStringLiteral("(240){16}\n8>4[4:1]/1>5[4:1],,,,,\n1-5[8:1],\nE\n"));
        const AnalyzedChart explicitTap = analyzeChart(
            QStringLiteral("(240){16}\n8>4[4:1]/1>5[4:1],,,,,\n1/1?-5[8:1],\nE\n"));
        expect(synthetic.parsed.ok && explicitTap.parsed.ok,
            QStringLiteral("head-star slide-head parity charts parse"));
        expect(countDiagnostics(synthetic.report.diagnostics, MuriKind::SlideHeadTap)
                   == countDiagnostics(explicitTap.report.diagnostics, MuriKind::SlideHeadTap),
            QStringLiteral("head-star slide-head parity matches runtime slide-head-tap counts"));
        expect(countDiagnostics(synthetic.report.diagnostics, MuriKind::MultiTouch)
                   == countDiagnostics(explicitTap.report.diagnostics, MuriKind::MultiTouch),
            QStringLiteral("head-star slide-head parity matches runtime multitouch counts"));
        expect(countStaticReferences(synthetic.staticReferences, MuriKind::SlideHeadTap)
                   == countStaticReferences(explicitTap.staticReferences, MuriKind::SlideHeadTap),
            QStringLiteral("head-star slide-head parity matches static slide-head-tap counts"));
        expect(countStaticReferences(synthetic.staticReferences, MuriKind::TapOnSlide)
                   == countStaticReferences(explicitTap.staticReferences, MuriKind::TapOnSlide),
            QStringLiteral("head-star slide-head parity matches static tap-on-slide counts"));
        expect(countVisibleEntries(synthetic.visibleEntries, MuriKind::SlideHeadTap)
                   == countVisibleEntries(explicitTap.visibleEntries, MuriKind::SlideHeadTap),
            QStringLiteral("head-star slide-head parity matches visible slide-head-tap counts"));
        expect(countVisibleEntries(synthetic.visibleEntries, MuriKind::MultiTouch)
                   == countVisibleEntries(explicitTap.visibleEntries, MuriKind::MultiTouch),
            QStringLiteral("head-star slide-head parity matches visible multitouch counts"));
        expect(countVisibleEntries(synthetic.visibleEntries, MuriKind::TapOnSlide)
                   == countVisibleEntries(explicitTap.visibleEntries, MuriKind::TapOnSlide),
            QStringLiteral("head-star slide-head parity matches visible tap-on-slide counts"));

        if (const MuriDiagnostic* syntheticSlideHead =
                firstDiagnostic(synthetic.report.diagnostics, MuriKind::SlideHeadTap)) {
            if (const MuriDiagnostic* explicitSlideHead =
                    firstDiagnostic(explicitTap.report.diagnostics, MuriKind::SlideHeadTap)) {
                expect(syntheticSlideHead->alertLevel == explicitSlideHead->alertLevel,
                    QStringLiteral("head-star slide-head parity keeps slide-head-tap alert levels aligned"));
                expect(nearlyEqual(syntheticSlideHead->second, explicitSlideHead->second),
                    QStringLiteral("head-star slide-head parity keeps slide-head-tap occurrence seconds aligned"));
            }
        }

        if (const MuriDiagnostic* syntheticMultiTouch =
                firstDiagnostic(synthetic.report.diagnostics, MuriKind::MultiTouch)) {
            if (const MuriDiagnostic* explicitMultiTouch =
                    firstDiagnostic(explicitTap.report.diagnostics, MuriKind::MultiTouch)) {
                expect(syntheticMultiTouch->alertLevel == explicitMultiTouch->alertLevel,
                    QStringLiteral("head-star slide-head parity keeps multitouch alert levels aligned"));
                expect(nearlyEqual(syntheticMultiTouch->second, explicitMultiTouch->second),
                    QStringLiteral("head-star slide-head parity keeps multitouch occurrence seconds aligned"));
            }
        }
    }

    {
        const AnalyzedChart synthetic = analyzeChart(
            QStringLiteral("(240){16}\n8>4[4:1],,,,,\n1-5[8:1],\nE\n"));
        const AnalyzedChart explicitTap = analyzeChart(
            QStringLiteral("(240){16}\n8>4[4:1],,,,,\n1/1?-5[8:1],\nE\n"));
        expect(synthetic.parsed.ok && explicitTap.parsed.ok,
            QStringLiteral("head-star tap-on-slide parity charts parse"));
        expect(countDiagnostics(synthetic.report.diagnostics, MuriKind::TapOnSlide)
                   == countDiagnostics(explicitTap.report.diagnostics, MuriKind::TapOnSlide),
            QStringLiteral("head-star tap-on-slide parity matches runtime tap-on-slide counts"));
        expect(countStaticReferences(synthetic.staticReferences, MuriKind::TapOnSlide)
                   == countStaticReferences(explicitTap.staticReferences, MuriKind::TapOnSlide),
            QStringLiteral("head-star tap-on-slide parity matches static tap-on-slide counts"));
        expect(countVisibleEntries(synthetic.visibleEntries, MuriKind::TapOnSlide)
                   == countVisibleEntries(explicitTap.visibleEntries, MuriKind::TapOnSlide),
            QStringLiteral("head-star tap-on-slide parity matches visible tap-on-slide counts"));

        if (const MuriDiagnostic* syntheticTapOnSlide =
                firstDiagnostic(synthetic.report.diagnostics, MuriKind::TapOnSlide)) {
            if (const MuriDiagnostic* explicitTapOnSlide =
                    firstDiagnostic(explicitTap.report.diagnostics, MuriKind::TapOnSlide)) {
                expect(syntheticTapOnSlide->alertLevel == explicitTapOnSlide->alertLevel,
                    QStringLiteral("head-star tap-on-slide parity keeps alert levels aligned"));
                expect(nearlyEqual(syntheticTapOnSlide->second, explicitTapOnSlide->second),
                    QStringLiteral("head-star tap-on-slide parity keeps occurrence seconds aligned"));
            }
        }
    }

    {
        const AnalyzedChart synthetic = analyzeChart(
            QStringLiteral("(240){16}\n1-5[4:1]/1,\nE\n"));
        const AnalyzedChart explicitTap = analyzeChart(
            QStringLiteral("(240){16}\n11/1?-5[4:1],\nE\n"));
        expect(synthetic.parsed.ok && explicitTap.parsed.ok,
            QStringLiteral("head-star overlap parity charts parse"));
        expect(countDiagnostics(synthetic.report.diagnostics, MuriKind::Overlap)
                   == countDiagnostics(explicitTap.report.diagnostics, MuriKind::Overlap),
            QStringLiteral("head-star overlap parity matches runtime overlap counts"));
        expect(countStaticReferences(synthetic.staticReferences, MuriKind::Overlap)
                   == countStaticReferences(explicitTap.staticReferences, MuriKind::Overlap),
            QStringLiteral("head-star overlap parity matches static overlap counts"));
        expect(countVisibleEntries(synthetic.visibleEntries, MuriKind::Overlap)
                   == countVisibleEntries(explicitTap.visibleEntries, MuriKind::Overlap),
            QStringLiteral("head-star overlap parity matches visible overlap counts"));

        if (const MuriDiagnostic* syntheticOverlap =
                firstDiagnostic(synthetic.report.diagnostics, MuriKind::Overlap)) {
            if (const MuriDiagnostic* explicitOverlap =
                    firstDiagnostic(explicitTap.report.diagnostics, MuriKind::Overlap)) {
                expect(syntheticOverlap->alertLevel == explicitOverlap->alertLevel,
                    QStringLiteral("head-star overlap parity keeps alert levels aligned"));
                expect(nearlyEqual(syntheticOverlap->second, explicitOverlap->second),
                    QStringLiteral("head-star overlap parity keeps occurrence seconds aligned"));
            }
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral(
                "(264){80},,,,,,,,8-4[8:1],,,,,,,,,,,,,,,,,,,,8,,,,,,,,,,,,,,,,,,,,3/5,,,,,,,,,,,,,,,,,,,,8>4[4:1],,,,,1>5[4:1],,,,,2>6[4:1],,\n"
                "{80},,,3<7[4:1],,,,,,,,,,,,,,,,,,,,,,,,,1-5[8:1],,,,,,,,,,,,,,,,,,,,1,,,,,,,,,,,,,,,,,,,,3/7,,,,,,,,,,,,\n"
                "{80},,,,,,,,1<5[4:1],,,,,8<4[4:1],,,,,7<3[4:1],,,,,6>2[4:1],,,,,1,,,,,,,,,,,,,,,,,,,,8-3[8:1]*-5[8:1],,,,,,,,,,,,,,,,,,,,8,,,,,,,,,,,,\n"
                "{80},,,,,,,,2/6,,,,,,,,,,,,,,,,,,,,8>4[4:1],,,,,1>5[4:1],,,,,2>6[4:1],,,,,3<7[4:1],,,,,8,,,,,,,,,,,,,,,,,,,,1-4[8:1]*-6[8:1],,,,,,,,,,,,\n"
                "E\n"));
        expect(analyzed.parsed.ok, QStringLiteral("prophesy late-warning repro chart parses"));
        expect(countDiagnosticsWithAlertLevel(
                   analyzed.report.diagnostics,
                   MuriKind::SlideHeadTap,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("prophesy late-warning repro emits runtime warning slide-head-tap"));
        expect(countStaticReferencesWithAlertLevel(
                   analyzed.staticReferences,
                   MuriKind::SlideHeadTap,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("prophesy late-warning repro emits static warning slide-head-tap"));
        expect(countVisibleEntriesWithAlertLevel(
                   analyzed.visibleEntries,
                   MuriKind::SlideHeadTap,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("prophesy late-warning repro keeps warning slide-head-tap visible"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral(
                "(193){8},1/5-8[8:1],,5/2-7[8:1],,2/6-3[8:1],,1/6,\n"
                "{8}2,3-6[8:1],,3/7-2[8:1],,7/4-1[8:1],,4/8-5[8:1],\n"
                "E\n"));
        expect(analyzed.parsed.ok, QStringLiteral("head-star tap-on-slide repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::TapOnSlide) == 0,
            QStringLiteral("head-star tap-on-slide repro stays static-only at runtime"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::TapOnSlide) == 1,
            QStringLiteral("head-star tap-on-slide repro restores one static tap-on-slide"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::TapOnSlide) == 1,
            QStringLiteral("head-star tap-on-slide repro keeps one visible tap-on-slide entry"));

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::TapOnSlide)) {
            expect(reference->kind == MuriKind::TapOnSlide,
                QStringLiteral("head-star tap-on-slide repro first static kind is tap-on-slide"));
            expect(reference->affected->markerType == QStringLiteral("tap"),
                QStringLiteral("head-star tap-on-slide repro models the affected head star as tap"));
            expect(reference->affected->headStarTapLike,
                QStringLiteral("head-star tap-on-slide repro flags the affected helper as star-like"));
            expect(reference->affected->line == 2 && reference->affected->col == 7,
                QStringLiteral("head-star tap-on-slide repro anchors the affected helper at the synthetic head column"));
            expect(reference->cause->line == 1 && reference->cause->col == 36,
                QStringLiteral("head-star tap-on-slide repro keeps the prior slide tail as cause"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::TapOnSlide)) {
            expect(entry->rawDetail.contains(QStringLiteral("star 3")),
                QStringLiteral("head-star tap-on-slide repro visible detail names the affected star lane"));
            expect(entry->rawDetail.contains(QStringLiteral("trajectory may collide with")),
                QStringLiteral("head-star tap-on-slide repro visible detail uses warning wording when severity is warning"));
            expect(entry->detailKind == MuriDetailKind::TapOnSlideCollide,
                QStringLiteral("head-star tap-on-slide repro visible entry stores structured collision kind"));
            expect(entry->detailArgs.alert == MuriAlertLevel::Warning,
                QStringLiteral("head-star tap-on-slide repro visible entry keeps warning in structured args"));
            expect(entry->line == 2 && entry->col == 7,
                QStringLiteral("head-star tap-on-slide repro visible entry anchors to the affected helper star"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n8>3[4:1],,,,,\n8x,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("protected slide-head repro chart parses"));
        expect(countDiagnosticsWithAlertLevel(
                   analyzed.report.diagnostics,
                   MuriKind::SlideHeadTap,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected slide-head repro downgrades runtime slide-head-tap to warning"));
        expect(countStaticReferencesWithAlertLevel(
                   analyzed.staticReferences,
                   MuriKind::SlideHeadTap,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected slide-head repro downgrades static slide-head-tap to warning"));
        expect(countVisibleEntriesWithAlertLevel(
                   analyzed.visibleEntries,
                   MuriKind::SlideHeadTap,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected slide-head repro keeps warning slide-head-tap visible"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::SlideHeadTap)) {
            expect(diagnostic->detail.contains(QStringLiteral("may early-judge")),
                QStringLiteral("protected slide-head repro runtime detail uses warning wording"));
            expect(diagnostic->detail.contains(QStringLiteral("protected tap 8x")),
                QStringLiteral("protected slide-head repro runtime detail names the protected tap target"));
        }

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::SlideHeadTap)) {
            expect(reference->affected->hasProtection,
                QStringLiteral("protected slide-head repro static reference keeps the protection flag"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::SlideHeadTap)) {
            expect(entry->rawDetail.contains(QStringLiteral("protected tap 8x")),
                QStringLiteral("protected slide-head repro visible detail names the protected tap target"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n3^5pp4[4:1],,,,,\n4x,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("protected tap-on-slide repro chart parses"));
        expect(countDiagnosticsWithAlertLevel(
                   analyzed.report.diagnostics,
                   MuriKind::TapOnSlide,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected tap-on-slide repro downgrades runtime tap-on-slide to warning"));
        expect(countStaticReferencesWithAlertLevel(
                   analyzed.staticReferences,
                   MuriKind::TapOnSlide,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected tap-on-slide repro downgrades static tap-on-slide to warning"));
        expect(countVisibleEntriesWithAlertLevel(
                   analyzed.visibleEntries,
                   MuriKind::TapOnSlide,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected tap-on-slide repro keeps warning tap-on-slide visible"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::TapOnSlide)) {
            expect(diagnostic->detail.contains(QStringLiteral("trajectory may collide with")),
                QStringLiteral("protected tap-on-slide repro runtime detail uses warning wording"));
            expect(diagnostic->detail.contains(QStringLiteral("protected tap 4x")),
                QStringLiteral("protected tap-on-slide repro runtime detail names the protected tap target"));
            expect(diagnostic->line == 3 && diagnostic->col == 1,
                QStringLiteral("protected tap-on-slide repro runtime anchor follows the affected tap"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::TapOnSlide)) {
            expect(entry->rawDetail.contains(QStringLiteral("protected tap 4x")),
                QStringLiteral("protected tap-on-slide repro visible detail names the protected tap target"));
            expect(entry->line == 3 && entry->col == 1,
                QStringLiteral("protected tap-on-slide repro visible entry anchors to the affected tap"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n3^5pp4[4:1],,,,,\n4xh[8:1],\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("protected hold tap-on-slide repro chart parses"));
        expect(countDiagnosticsWithAlertLevel(
                   analyzed.report.diagnostics,
                   MuriKind::TapOnSlide,
                   MuriAlertLevel::Warning)
                >= 1,
            QStringLiteral("protected hold tap-on-slide repro downgrades runtime tap-on-slide to warning"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::TapOnSlide)) {
            expect(diagnostic->detail.contains(QStringLiteral("protected hold 4xh")),
                QStringLiteral("protected hold tap-on-slide repro runtime detail keeps the protected hold token"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n3^5pp4[4:1],,,,,\n4,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("chain-slide label repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::TapOnSlide) >= 1,
            QStringLiteral("chain-slide label repro emits tap-on-slide diagnostics"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::TapOnSlide) >= 1,
            QStringLiteral("chain-slide label repro emits static tap-on-slide references"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::TapOnSlide) >= 1,
            QStringLiteral("chain-slide label repro keeps tap-on-slide visible"));

        if (const MuriDiagnostic* diagnostic =
                firstDiagnostic(analyzed.report.diagnostics, MuriKind::TapOnSlide)) {
            expect(diagnostic->detail.contains(QStringLiteral("3^5pp4")),
                QStringLiteral("chain-slide label repro runtime detail keeps the full chained slide token"));
            expect(diagnostic->detail.contains(QStringLiteral("trajectory will collide with")),
                QStringLiteral("chain-slide label repro runtime detail uses definite wording for muri"));
            expect(diagnostic->line == 3 && diagnostic->col == 1,
                QStringLiteral("chain-slide label repro runtime anchor follows the affected tap"));
        }

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::TapOnSlide)) {
            expect(reference->cause->slideDisplayKey == QStringLiteral("3^5pp4"),
                QStringLiteral("chain-slide label repro static cause keeps the full chained slide token"));
        }

        if (const miacode::muri::MuriPanelEntry* entry =
                firstVisibleEntry(analyzed.visibleEntries, MuriKind::TapOnSlide)) {
            expect(entry->rawDetail.contains(QStringLiteral("3^5pp4")),
                QStringLiteral("chain-slide label repro visible detail keeps the full chained slide token"));
            expect(entry->rawDetail.contains(QStringLiteral("trajectory will collide with")),
                QStringLiteral("chain-slide label repro visible detail uses definite wording for muri"));
            expect(entry->line == 3 && entry->col == 1,
                QStringLiteral("chain-slide label repro visible entry anchors to the affected tap"));
        }
    }

    {
        MuriAnalysisReport report;
        MuriDiagnostic diagnostic;
        diagnostic.kind = MuriKind::SlideTooFast;
        diagnostic.alertLevel = MuriAlertLevel::Muri;
        diagnostic.second = 0.12777777777777777;
        diagnostic.anchorSecond = 0.1875;
        diagnostic.line = 3;
        diagnostic.col = 1;
        diagnostic.markerKey = QStringLiteral("tap|0.187500|8|8|3|1|");
        diagnostic.detail = QStringLiteral("slide 8>3 was early-judged by tap 8, gap 62.5 ms.");
        report.diagnostics.append(diagnostic);

        const QVector<miacode::muri::MuriPanelEntry> entries =
            miacode::muri::buildVisibleMuriPanelEntries(report, {});
        expect(entries.size() == 1,
            QStringLiteral("runtime slide-too-fast repro keeps one visible entry"));

        if (!entries.isEmpty()) {
            const miacode::muri::MuriPanelEntry& entry = entries.constFirst();
            expect(nearlyEqual(entry.second, diagnostic.anchorSecond),
                QStringLiteral("runtime slide-too-fast repro visible entry uses the shifted anchor second"));
            expect(nearlyEqual(entry.occurrenceSecond, diagnostic.second),
                QStringLiteral("runtime slide-too-fast repro visible entry preserves the occurrence second"));
            expect(entry.line == diagnostic.line && entry.col == diagnostic.col,
                QStringLiteral("runtime slide-too-fast repro visible entry keeps the shifted anchor location"));
            expect(!entry.isStatic,
                QStringLiteral("runtime slide-too-fast repro visible entry stays runtime-backed"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(193){1}\n1pp3pp5pp7pp1[4:13],\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("chain-slide segment-head repro chart parses"));
        expect(analyzed.report.markerStates.size() == 1,
            QStringLiteral("chain-slide segment-head repro keeps one slide marker state"));

        if (!analyzed.report.markerStates.isEmpty()) {
            const MarkerMuriState state = analyzed.report.markerStates.constBegin().value();
            expect(state.slideSegments.size() >= 2,
                QStringLiteral("chain-slide segment-head repro exposes multiple runtime segments"));

            if (state.slideSegments.size() >= 2) {
                const QVector<QVector<MuriCheckpointState>>& firstAreas =
                    state.slideSegments.at(0).areaCheckpoints;
                const QVector<QVector<MuriCheckpointState>>& secondAreas =
                    state.slideSegments.at(1).areaCheckpoints;
                expect(!firstAreas.isEmpty() && !secondAreas.isEmpty(),
                    QStringLiteral("chain-slide segment-head repro keeps both segment checkpoints"));

                if (!firstAreas.isEmpty() && !secondAreas.isEmpty()) {
                    const QVector<MuriCheckpointState>& firstTail = firstAreas.constLast();
                    const QVector<MuriCheckpointState>& secondHead = secondAreas.constFirst();
                    expect(!firstTail.isEmpty() && !secondHead.isEmpty(),
                        QStringLiteral("chain-slide segment-head repro keeps concrete boundary checkpoints"));

                    if (!firstTail.isEmpty() && !secondHead.isEmpty()) {
                        expect(firstTail.constFirst().pads.contains(QStringLiteral("A3")),
                            QStringLiteral("chain-slide segment-head repro ends first segment on A3"));
                        expect(secondHead.constFirst().pads.contains(QStringLiteral("A3")),
                            QStringLiteral("chain-slide segment-head repro also starts second segment on A3"));
                        expect(nearlyEqual(secondHead.constFirst().second, firstTail.constFirst().second),
                            QStringLiteral("chain-slide segment-head repro judges the second head at the same A3 moment"));
                    }
                }
            }
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(180)\n"
                           "{16} 1^2^3^4[8:1],3,4,, ,,,, ,,,, ,,,, \n"
                           "{16} 1>4[8:1],3,4,, ,,,, ,,,, ,,,, \n"
                           "{16} 1^2^3[8:1],3,,, ,,,, ,,,, ,,,,  \n"
                           "{16} 1>3[8:1],3,,, ,,,, ,,,, ,,,,\n"));
        expect(analyzed.parsed.ok, QStringLiteral("chained-vs-direct slide-too-fast sample parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideTooFast) == 2,
            QStringLiteral("chained-vs-direct slide-too-fast sample matches MaiMuriDX dynamic count"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideTooFast) == 0,
            QStringLiteral("chained-vs-direct slide-too-fast sample has no static slide-too-fast references"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::SlideTooFast) == 2,
            QStringLiteral("chained-vs-direct slide-too-fast sample keeps two visible entries"));

        bool sawLine2 = false;
        bool sawLine3 = false;
        bool sawLine4Or5 = false;
        bool sawPerfectToleranceDetail = false;
        for (const MuriDiagnostic& diagnostic : analyzed.report.diagnostics) {
            if (diagnostic.kind != MuriKind::SlideTooFast) {
                continue;
            }
            sawLine2 = sawLine2 || diagnostic.line == 2;
            sawLine3 = sawLine3 || diagnostic.line == 3;
            sawLine4Or5 = sawLine4Or5 || diagnostic.line == 4 || diagnostic.line == 5;
            sawPerfectToleranceDetail = sawPerfectToleranceDetail
                || (diagnostic.detail.contains(QStringLiteral("before standard timing"))
                    && diagnostic.detail.contains(QStringLiteral("Perfect tolerance"))
                    && !diagnostic.detailArgs.perfectWindowText.isEmpty());
        }
        expect(sawLine2, QStringLiteral("chained-vs-direct slide-too-fast sample reports 1^2^3^4"));
        expect(sawLine3, QStringLiteral("chained-vs-direct slide-too-fast sample reports 1>4"));
        expect(!sawLine4Or5, QStringLiteral("chained-vs-direct slide-too-fast sample does not report 1^2^3 or 1>3"));
        expect(sawPerfectToleranceDetail,
            QStringLiteral("chained-vs-direct slide-too-fast sample explains early timing and Perfect tolerance"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(128.6){1}3v1[1:11]/7v5[1:11],\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("long-slide repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::SlideTooFast) == 0,
            QStringLiteral("long-slide repro no longer reports runtime slide-too-fast"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::SlideTooFast) == 0,
            QStringLiteral("long-slide repro stays dynamic-only"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::SlideTooFast) == 0,
            QStringLiteral("long-slide repro keeps no visible slide-too-fast entry"));
        expect(analyzed.report.judgeSpriteEvents.isEmpty(),
            QStringLiteral("long-slide repro emits no slide judge sprite"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n111,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("dense overlap repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::Overlap) == 1,
            QStringLiteral("dense overlap repro keeps one runtime overlap diagnostic"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::Overlap) == 1,
            QStringLiteral("dense overlap repro keeps one static overlap reference"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::Overlap) == 1,
            QStringLiteral("dense overlap repro keeps one visible overlap entry"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("dense overlap repro does not add multitouch"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(120){16}\n1,1,\nE\n"),
            -0.125);
        expect(analyzed.parsed.ok, QStringLiteral("negative-time adjacent tap repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::Overlap) == 0,
            QStringLiteral("negative-time adjacent tap repro does not create runtime overlap"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::Overlap) == 0,
            QStringLiteral("negative-time adjacent tap repro does not create static overlap"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::Overlap) == 0,
            QStringLiteral("negative-time adjacent tap repro keeps overlap hidden in the panel"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n1-5[4:1]/1,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("head-star overlap repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::Overlap) == 1,
            QStringLiteral("head-star overlap repro emits one runtime overlap diagnostic"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::Overlap) == 1,
            QStringLiteral("head-star overlap repro emits one static overlap reference"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::Overlap) == 1,
            QStringLiteral("head-star overlap repro keeps one visible overlap entry"));

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::Overlap)) {
            expect(reference->cause->headStarTapLike,
                QStringLiteral("head-star overlap repro static cause keeps the helper star identity"));
            expect(reference->cause->col == 2,
                QStringLiteral("head-star overlap repro anchors the helper star at the synthetic head column"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n118,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("overlap-plus-third-note repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::Overlap) == 1,
            QStringLiteral("overlap-plus-third-note repro keeps one overlap diagnostic"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("overlap-plus-third-note repro no longer reports multitouch"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::Overlap) == 1,
            QStringLiteral("overlap-plus-third-note repro keeps one visible overlap entry"));
        expect(analyzed.visibleEntries.size() == 1,
            QStringLiteral("overlap-plus-third-note repro shows only one visible issue"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(180){16}\n,,8>3[16:3],,2>5[16:3],,4h[8:1],,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("release-tail near-miss repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("release-tail near-miss repro does not create multitouch"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 0,
            QStringLiteral("release-tail near-miss repro keeps multitouch hidden"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(180){16}\n,,8>3[16:3],,2>5[16:3],,4h[8:2],,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("release-tail continuation repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("release-tail continuation repro suppresses temporary multitouch"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 0,
            QStringLiteral("release-tail continuation repro keeps multitouch hidden"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(120){16}\n1-6[8:1]/5-2[8:1],,,,1/5-1[8:1],,,,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("synthetic slide-head merge repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 0,
            QStringLiteral("synthetic slide-head merge repro suppresses multitouch"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 0,
            QStringLiteral("synthetic slide-head merge repro keeps multitouch hidden"));
    }

    {
        const auto expectSharedStartMultiTouch = [&](const QString& chart, const QString& label,
                                                    int warningCount, int errorCount) {
            const AnalyzedChart analyzed = analyzeChart(chart);
            expect(analyzed.parsed.ok, label + QStringLiteral(" parses"));
            expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch)
                       == warningCount + errorCount,
                label + QStringLiteral(" has no duplicate multitouch diagnostic"));
            expect(countDiagnosticsWithAlertLevel(
                       analyzed.report.diagnostics, MuriKind::MultiTouch, MuriAlertLevel::Warning)
                       == warningCount,
                label + QStringLiteral(" runtime warning count"));
            expect(countDiagnosticsWithAlertLevel(
                       analyzed.report.diagnostics, MuriKind::MultiTouch, MuriAlertLevel::Muri)
                       == errorCount,
                label + QStringLiteral(" runtime error count"));
            expect(countVisibleEntriesWithAlertLevel(
                       analyzed.visibleEntries, MuriKind::MultiTouch, MuriAlertLevel::Warning)
                       == warningCount,
                label + QStringLiteral(" visible warning count"));
            expect(countVisibleEntriesWithAlertLevel(
                       analyzed.visibleEntries, MuriKind::MultiTouch, MuriAlertLevel::Muri)
                       == errorCount,
                label + QStringLiteral(" visible error count"));
        };
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],1,,,,E"),
            QStringLiteral("shared-start tap before split"), 1, 0);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}123,E"),
            QStringLiteral("ordinary triple tap retains error severity"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],,1,,,E"),
            QStringLiteral("shared-start tap after split"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],1h[4:1],,,,E"),
            QStringLiteral("shared-start hold crosses split"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]/8v5[4:2],,1,,,E"),
            QStringLiteral("shared-start slash notation parity"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],,,,,E"),
            QStringLiteral("shared-start slides without extra press"), 0, 0);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8-3[4:2]*-5[4:2],1,,,,E"),
            QStringLiteral("same-head slides without shared path"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],,,,,,123,E"),
            QStringLiteral("unrelated triple press after shared slides"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],,1/2,,,E"),
            QStringLiteral("shared-start four-hand demand"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[1##1],8v5[4:2],,1,,,E"),
            QStringLiteral("different head times with simultaneous slide motion"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8-2[4:1]-4[4:1]v1[4:2]*-6[4:1]-4[4:1]v3[4:2],,,,,8,,,E"),
            QStringLiteral("later chain overlap without shared start"), 0, 1);
        expectSharedStartMultiTouch(
            QStringLiteral("(120){4}8v3[4:2]-7[4:2]*v5[4:2]-1[4:2],,,,8,,,E"),
            QStringLiteral("split shared-start later chain segments retain error severity"), 0, 1);
        const AnalyzedChart split = analyzeChart(
            QStringLiteral("(120){4}8v3[4:2]*v5[4:2],,1,,,E"));
        if (const MuriDiagnostic* diagnostic = firstDiagnostic(split.report.diagnostics, MuriKind::MultiTouch)) {
            expect(nearlyEqual(diagnostic->second, 1.0),
                QStringLiteral("shared-start error occurs at the actual triple-hand demand"));
            expect(diagnostic->detailArgs.alert == MuriAlertLevel::Muri,
                QStringLiteral("shared-start error detail uses the error severity"));
        }
    }

    {
        QStringList branches{QStringLiteral("w5[1:1]"), QStringLiteral("w5[2:1]"), QStringLiteral("w5[8:1]")};
        do {
            for (const QString& separator : {QStringLiteral("/1"), QStringLiteral("*")}) {
                const QString token = QLatin1Char('1') + branches.join(separator);
                const auto chart = analyzeChart(QStringLiteral("(120){4}\n%1,,,,,,,,E").arg(token));
                const auto* first = firstDiagnostic(chart.report.diagnostics, MuriKind::MultiTouch);
                const auto* entry = firstVisibleEntry(chart.visibleEntries, MuriKind::MultiTouch);
                expect(chart.parsed.ok && countDiagnostics(chart.report.diagnostics, MuriKind::MultiTouch) > 1,
                    token + QStringLiteral(" retains distinct runtime hand combinations"));
                expect(countVisibleEntries(chart.visibleEntries, MuriKind::MultiTouch) == 1
                           && first && entry && entry->alertLevel == MuriAlertLevel::Muri
                           && entry->line == 2 && entry->col == 1
                           && nearlyEqual(entry->second, 0.5)
                           && nearlyEqual(entry->occurrenceSecond, first->second),
                    token + QStringLiteral(" shows one multi-touch prompt at the first Wifi contact"));
                expect(countVisibleEntries(chart.visibleEntries, MuriKind::Overlap) == (separator == u"*" ? 0 : 1),
                    token + QStringLiteral(" keeps independent head overlap separate"));

                const auto mixed = analyzeChart(QStringLiteral("(120){16}%1,,,,,3,,4,,,,,,,,E").arg(token));
                QStringList actions;
                QVector<double> times;
                for (const auto& prompt : mixed.visibleEntries) {
                    if (prompt.kind != MuriKind::MultiTouch) continue;
                    actions.append(prompt.detailArgs.actions);
                    times.append(prompt.occurrenceSecond);
                }
                expect(mixed.parsed.ok && countDiagnostics(mixed.report.diagnostics, MuriKind::MultiTouch) == 4
                           && actions == QStringList{QStringLiteral("wifi 1w5, wifi 1w5, wifi 1w5"),
                                                     QStringLiteral("wifi 1w5, wifi 1w5, wifi 1w5, tap 3"),
                                                     QStringLiteral("wifi 1w5, wifi 1w5, tap 4")},
                    token + QStringLiteral(" keeps both independent presses at the same Wifi anchor"));
                expect(times.size() == 3 && nearlyEqual(times[0], 92.0 / 180.0)
                           && nearlyEqual(times[1], 113.0 / 180.0) && nearlyEqual(times[2], 158.0 / 180.0),
                    token + QStringLiteral(" keeps the actual occurrence time of each Wifi prompt"));

                const auto sustained = analyzeChart(QStringLiteral("(120){16}%1,,,,,3h[1:1],,,,,,,,,,,E").arg(token));
                expect(sustained.parsed.ok && countDiagnostics(sustained.report.diagnostics, MuriKind::MultiTouch) == 4
                           && countVisibleEntries(sustained.visibleEntries, MuriKind::MultiTouch) == 2,
                    token + QStringLiteral(" finishing Wifi branches do not repeat the same held press"));
            }
        } while (std::next_permutation(branches.begin(), branches.end()));

        const auto repeated = analyzeChart(QStringLiteral(
            "(120){4}1w5[8:1]/1w5[2:1]/1w5[1:1],,,,,,,,1w5[1:1]/1w5[2:1]/1w5[8:1],,,,,,,,E"));
        expect(repeated.parsed.ok && countVisibleEntries(repeated.visibleEntries, MuriKind::MultiTouch) == 2,
            QStringLiteral("same Wifi path on separate beats keeps both prompts"));
        const auto withTap = analyzeChart(QStringLiteral(
            "(120){16}3w7[8:1]/3w7[2:1]/3w7[1:1],,,,,3,,,,,,,,,,,,E"));
        expect(withTap.parsed.ok && countVisibleEntries(withTap.visibleEntries, MuriKind::MultiTouch) == 2,
            QStringLiteral("an independent tap during the same Wifi motion keeps its own prompt"));
        const auto sameKey = analyzeChart(QStringLiteral("(120){16}1w5[1:1],,,,,3,,3,,,,,,,,E"));
        expect(sameKey.parsed.ok && countVisibleEntries(sameKey.visibleEntries, MuriKind::MultiTouch) == 2,
            QStringLiteral("two presses on the same key during a Wifi keep separate prompts"));
    }

    // Only the shorter of the two 1w5 tracks ends between taps 3 and 4.
    for (const QString& other : {QStringLiteral("3-7[1:1]"), QStringLiteral("3w7[1:1]")}) {
        for (int first : {8, 1}) {
            const int second = first == 8 ? 1 : 8;
            for (const QString& pattern : {QStringLiteral("1w5[%1:1]/1w5[%2:1]/%3"),
                                           QStringLiteral("1w5[%1:1]*w5[%2:1]/%3"),
                                           QStringLiteral("1w5[%1:1]/%3/1w5[%2:1]"),
                                           QStringLiteral("%3/1w5[%1:1]/1w5[%2:1]")}) {
                const QString token = pattern.arg(first).arg(second).arg(other);
                auto chart = analyzeChart(QStringLiteral("(120){16}%1,,,,,3,,4,,,,,,,,E").arg(token));
                auto& prompts = chart.visibleEntries;
                prompts.removeIf([](const auto& entry) { return entry.kind != MuriKind::MultiTouch; });
                expect(chart.parsed.ok && countDiagnostics(chart.report.diagnostics, MuriKind::MultiTouch) == 4
                           && prompts.size() == 3 && nearlyEqual(prompts[0].occurrenceSecond, 0.5)
                           && prompts[0].line == 1 && prompts[0].col == 10
                           && prompts[1].detailArgs.actions.endsWith(QStringLiteral(", tap 3"))
                           && nearlyEqual(prompts[1].occurrenceSecond, 113.0 / 180.0)
                           && prompts[2].detailArgs.actions.endsWith(QStringLiteral(", tap 4"))
                           && nearlyEqual(prompts[2].occurrenceSecond, 158.0 / 180.0),
                    token + QStringLiteral(" keeps the first mixed motion and both independent taps"));
            }
        }
    }

    for (const QString& other : {QStringLiteral("3-7[8:1]"), QStringLiteral("3w7[8:1]")}) {
        const auto chart = analyzeChart(QStringLiteral("(120){16}1w5[1:1]/%1/3-8[1:1],,,,,,,,,,,,,,,,,,E").arg(other));
        expect(chart.parsed.ok && countDiagnostics(chart.report.diagnostics, MuriKind::MultiTouch) == 2
                   && countVisibleEntries(chart.visibleEntries, MuriKind::MultiTouch) == 2,
            other + QStringLiteral(" ending a different path changes the mixed hand combination"));
    }

    {
        const auto chart = analyzeChart(QStringLiteral(
            "(120){16}1w5[1:1]/1w5[2:1]/3-7-3[4:3],,,,,3,,,,,,,,3,,,,,,,,E"));
        QVector<double> times;
        for (const auto& entry : chart.visibleEntries) {
            if (entry.kind == MuriKind::MultiTouch) times.append(entry.occurrenceSecond);
        }
        expect(chart.parsed.ok && times.size() == 3 && nearlyEqual(times[0], 0.5)
                   && nearlyEqual(times[1], 113.0 / 180.0) && nearlyEqual(times[2], 293.0 / 180.0),
            QStringLiteral("a chained Slide stays one source across segments while repeated taps stay separate"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(240){16}\n123,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("plain multitouch repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::Overlap) == 0,
            QStringLiteral("plain multitouch repro has no overlap diagnostic"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::MultiTouch) == 1,
            QStringLiteral("plain multitouch repro still reports multitouch"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::MultiTouch) == 1,
            QStringLiteral("plain multitouch repro keeps one visible multitouch entry"));

        if (!analyzed.visibleEntries.isEmpty()) {
            const miacode::muri::MuriPanelEntry& entry = analyzed.visibleEntries.constFirst();
            expect(entry.kind == MuriKind::MultiTouch,
                QStringLiteral("plain multitouch repro visible entry kind is multitouch"));
            expect(entry.line == 2 && entry.col == 1,
                QStringLiteral("plain multitouch repro anchors to the earliest contributing action"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(180){16}\n,,3-7[16:6],3h[16:3],2h[16:6],,,,,,,,,,,,\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("staggered slide-hold non-issue repro chart parses"));
        expect(analyzed.report.diagnostics.isEmpty(),
            QStringLiteral("staggered slide-hold non-issue repro keeps runtime diagnostics empty"));
        expect(analyzed.staticReferences.isEmpty(),
            QStringLiteral("staggered slide-hold non-issue repro keeps static references empty"));
        expect(analyzed.visibleEntries.isEmpty(),
            QStringLiteral("staggered slide-hold non-issue repro keeps the Muri panel empty"));
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(160){4}4-8[4:7],,3h,,2h,,1h,,8h\nE\n"));
        expect(analyzed.parsed.ok, QStringLiteral("slow slide end occupancy repro chart parses"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::TapOnSlide) == 0,
            QStringLiteral("slow slide end occupancy repro has no runtime tap-on-slide"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::TapOnSlide) == 0,
            QStringLiteral("slow slide end occupancy repro has no static tap-on-slide"));
        expect(countDiagnostics(analyzed.report.diagnostics, MuriKind::Overlap) == 0,
            QStringLiteral("slow slide end occupancy repro keeps runtime overlap empty"));
        expect(countStaticReferences(analyzed.staticReferences, MuriKind::Overlap) == 1,
            QStringLiteral("slow slide end occupancy repro emits one static overlap"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::Overlap) == 1,
            QStringLiteral("slow slide end occupancy repro keeps one overlap visible"));
        expect(countVisibleEntries(analyzed.visibleEntries, MuriKind::TapOnSlide) == 0,
            QStringLiteral("slow slide end occupancy repro hides tap-on-slide from the panel"));

        if (const MuriStaticReference* reference =
                firstStaticReference(analyzed.staticReferences, MuriKind::Overlap)) {
            expect(reference->affected->markerType == QStringLiteral("hold"),
                QStringLiteral("slow slide end occupancy repro static affected is hold"));
            expect(reference->affected->lane == 8,
                QStringLiteral("slow slide end occupancy repro static affected lane is 8"));
            expect(reference->cause->markerType == QStringLiteral("slide"),
                QStringLiteral("slow slide end occupancy repro static cause is slide"));
            expect(reference->cause->endLane == 8,
                QStringLiteral("slow slide end occupancy repro static cause ends on lane 8"));
        }

        if (!analyzed.visibleEntries.isEmpty()) {
            const miacode::muri::MuriPanelEntry& entry = analyzed.visibleEntries.constFirst();
            expect(entry.kind == MuriKind::Overlap,
                QStringLiteral("slow slide end occupancy repro visible entry is overlap"));
            expect(entry.rawDetail.contains(QStringLiteral("hold 8h")),
                QStringLiteral("slow slide end occupancy repro detail names hold 8h"));
            expect(entry.rawDetail.contains(QStringLiteral("slide")),
                QStringLiteral("slow slide end occupancy repro detail names the slide"));
            expect(!entry.rawDetail.contains(QStringLiteral("hold 8 ")),
                QStringLiteral("slow slide end occupancy repro detail does not use bare hold 8"));
        }
    }

    {
        const AnalyzedChart analyzed = analyzeChart(
            QStringLiteral("(192)\n{8}2V46[4:1],1/8,,7h[4:1],,5w1b[8:1],2/8,{32}5bx,B5,Cf,B8/B1/B2,\n"));
        expect(analyzed.parsed.ok, QStringLiteral("wifi on-slide touch repro chart parses"));
        expect(analyzed.report.diagnostics.isEmpty(),
            QStringLiteral("wifi on-slide touch repro no longer misreports overlap"));
        expect(analyzed.visibleEntries.isEmpty(),
            QStringLiteral("wifi on-slide touch repro keeps the panel empty"));
    }

    if (failed != 0) {
        err << "\nMuri spec failed: " << failed << " case(s)\n";
        return 1;
    }

    out << "\nMuri spec passed.\n";
    return 0;
}
