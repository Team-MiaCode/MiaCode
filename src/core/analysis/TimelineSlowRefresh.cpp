#include "core/analysis/TimelineSlowRefresh.h"

#include <iterator>
#include <limits>
#include <type_traits>

#include "common/TaskCancellation.h"

#include "core/analysis/MuriTypes.h"
#include "core/chart/model/TimelineMarkerOffset.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriStaticChecker.h"

namespace {

using miacode::timeline::offset::NonFiniteHandling;
using miacode::timeline::offset::shiftedBeatMarkers;
using miacode::timeline::offset::shiftedNoteMarkers;

// This is an in-process equality key. It is never persisted or decoded; use
// native scalar bytes and length-prefixed variable fields, with no padding,
// locale conversions or time rounding. An empty chart keeps its empty key.
QByteArray noteMarkerSignature(const QVector<TimelineNoteMarker>& notes)
{
    QByteArray signature;
    signature.reserve(notes.size() * 112);
    const auto appendFixed = [&signature]<typename T>(const T& value) {
        static_assert(std::is_arithmetic_v<std::remove_all_extents_t<T>>);
        signature.append(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    const auto appendText = [&](const QString& text) {
        appendFixed(text.size());
        signature.append(reinterpret_cast<const char*>(text.constData()), text.size() * sizeof(QChar));
    };
    const auto appendTimes = [&](const QVector<double>& times) {
        appendFixed(times.size());
        if (!times.isEmpty()) {
            signature.append(reinterpret_cast<const char*>(times.constData()), times.size() * sizeof(double));
        }
    };

    for (const TimelineNoteMarker& marker : notes) {
        miacode::task::CancellationScope::checkpoint();
        const int position[] = {marker.sourceLine, marker.sourceCol, marker.lane,
                                marker.endLane, marker.eachGroupId, marker.parseOrder};
        const double timing[] = {marker.second, marker.endSecond, marker.slideTraceSecond,
                                 marker.availableSecond, marker.hsMultiplier};
        const bool hasTouch = !marker.touchPad.isEmpty() || !marker.touchPoint.isNull();
        const bool hasSlide = !marker.slideTrackKey.isEmpty() || !marker.slideDisplayKey.isEmpty()
            || !marker.slideSegmentKeys.isEmpty() || !marker.slideSegmentShootSeconds.isEmpty()
            || !marker.slideSegmentDurations.isEmpty();
        const bool flags[] = {
            marker.tapUsesStarMaterial, marker.tapStarDouble, marker.isEach, marker.isBreak,
            marker.isEx, marker.isFirework, marker.isMine, marker.headMine, marker.trackMine,
            marker.headBreak, marker.trackBreak, marker.headEx, marker.headEach,
            marker.slideHeadUsesTapMaterial, marker.slideEach, marker.sameHeadSlide,
            marker.slideHead, marker.tailOnSlideHead, marker.onSlide, marker.beforeSlide,
            marker.afterSlide, marker.hasHeadStar, marker.headlessImmediate, hasTouch, hasSlide
        };
        static_assert(std::size(flags) <= std::numeric_limits<quint32>::digits,
                      "Widen the preview flag word before adding more fields");
        quint32 flagWord = 0;
        for (bool flag : flags) flagWord = (flagWord << 1) | quint32(flag);
        appendFixed(position);
        appendFixed(timing);
        appendFixed(flagWord);
        appendText(marker.type);
        if (hasTouch) {
            appendText(marker.touchPad);
            appendFixed(marker.touchPoint.x());
            appendFixed(marker.touchPoint.y());
        }
        if (hasSlide) {
            // Geometry and pad tables are derived from these ordered shape keys.
            appendText(marker.slideDisplayKey);
            appendText(marker.slideTrackKey);
            appendFixed(marker.slideSegmentKeys.size());
            for (const auto& key : marker.slideSegmentKeys) {
                miacode::task::CancellationScope::checkpoint();
                appendText(key);
            }
            appendTimes(marker.slideSegmentShootSeconds);
            appendTimes(marker.slideSegmentDurations);
        }
    }
    return signature;
}

double computeDurationSeconds(
    const SimaiParseResult& parseResult,
    const QVector<TimelineBeatMarker>& beatMarkers,
    const QVector<TimelineNoteMarker>& noteMarkers,
    double firstSeconds)
{
    double durationSeconds = qMax(0.0, parseResult.durationSeconds + firstSeconds);
    for (const TimelineNoteMarker& marker : noteMarkers) {
        miacode::task::CancellationScope::checkpoint();
        durationSeconds = qMax(durationSeconds, marker.second);
        if (marker.endSecond > marker.second) {
            durationSeconds = qMax(durationSeconds, marker.endSecond);
        }
    }
    for (const TimelineBeatMarker& marker : beatMarkers) {
        miacode::task::CancellationScope::checkpoint();
        durationSeconds = qMax(durationSeconds, marker.second);
    }
    return durationSeconds;
}

}  // namespace

TimelinePreviewRefreshState buildTimelinePreviewRefreshState(
    const SimaiParseResult& parseResult,
    double firstSeconds)
{
    TimelinePreviewRefreshState state;
    state.shiftedNoteMarkers =
        shiftedNoteMarkers(parseResult.noteMarkers, firstSeconds, NonFiniteHandling::PassThrough);
    state.noteMarkerSignature = noteMarkerSignature(state.shiftedNoteMarkers);
    return state;
}

TimelinePreviewRefreshResult buildTimelinePreviewRefreshResult(
    const TimelineSlowRefreshRequest& request,
    const SimaiParseResult& parseResult,
    const TimelinePreviewRefreshState& previewState)
{
    TimelinePreviewRefreshResult result;
    result.revision = request.revision;
    result.difficultyId = request.difficultyId;
    result.chartText = request.chartText;
    result.firstSeconds = request.firstSeconds;
    result.parseResult = parseResult;
    result.shiftedBeatMarkers = shiftedBeatMarkers(
        result.parseResult.beatMarkers, request.firstSeconds, NonFiniteHandling::PassThrough);
    result.shiftedNoteMarkers = previewState.shiftedNoteMarkers;
    result.noteMarkerSignature = previewState.noteMarkerSignature;
    result.durationSeconds = computeDurationSeconds(
        result.parseResult,
        result.shiftedBeatMarkers,
        result.shiftedNoteMarkers,
        request.firstSeconds);
    return result;
}

TimelinePreviewRefreshResult buildTimelinePreviewRefreshResult(const TimelineSlowRefreshRequest& request)
{
    const SimaiParseResult parseResult = SimaiParser::parseForTimeline(
        request.chartText,
        request.timingMetadata);
    const TimelinePreviewRefreshState previewState = buildTimelinePreviewRefreshState(
        parseResult,
        request.firstSeconds);
    return buildTimelinePreviewRefreshResult(request, parseResult, previewState);
}

TimelinePreviewRefreshState buildTimelinePreviewRefreshState(const QString& chartText, double firstSeconds)
{
    return buildTimelinePreviewRefreshState(SimaiParser::parseForTimeline(chartText), firstSeconds);
}

TimelineAnalysisRefreshResult buildTimelineAnalysisRefreshResult(
    const TimelineAnalysisRefreshRequest& request,
    const std::function<void(const SimaiValidationReport&)>& validationReady)
{
    miacode::task::CancellationScope::check();
    TimelineAnalysisRefreshResult result;
    result.revision = request.revision;
    result.difficultyId = request.difficultyId;
    result.chartText = request.chartText;
    result.validationLocale = request.validationLocale;
    result.timingMetadata = request.timingMetadata;
    result.validationReport = SimaiParser::buildValidationReport(
        request.chartText,
        request.validationLocale,
        request.timingMetadata);
    miacode::task::CancellationScope::check();
    if (validationReady) validationReady(result.validationReport);
    result.noteMarkerSignature = request.noteMarkerSignature;
    result.analysisReport = MuriAnalyzer::analyze(
        request.noteMarkers,
        request.renderOptions,
        request.staticTapOnSlideThresholdSeconds,
        &result.staticReferences);
    return result;
}
