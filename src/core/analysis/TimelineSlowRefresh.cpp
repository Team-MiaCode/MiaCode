#include "core/analysis/TimelineSlowRefresh.h"

#include "common/TaskCancellation.h"

#include "core/analysis/MuriTypes.h"
#include "core/chart/model/TimelineMarkerOffset.h"
#include "core/analysis/MuriAnalyzer.h"
#include "core/analysis/MuriStaticChecker.h"

namespace {

using miacode::timeline::offset::NonFiniteHandling;
using miacode::timeline::offset::shiftedBeatMarkers;
using miacode::timeline::offset::shiftedNoteMarkers;

QByteArray noteMarkerSignature(const QVector<TimelineNoteMarker>& notes)
{
    QByteArray signature;
    signature.reserve(notes.size() * 128);
    for (const TimelineNoteMarker& marker : notes) {
        miacode::task::CancellationScope::checkpoint();
        signature.append(QByteArray::number(marker.parseOrder));
        signature.append('|');
        signature.append(marker.isMine ? '1' : '0');
        signature.append(marker.trackMine ? '1' : '0');
        signature.append(marker.headMine ? '1' : '0');
        signature.append('|');
        signature.append(QByteArray::number(marker.sourceLine));
        signature.append('|');
        signature.append(QByteArray::number(marker.sourceCol));
        signature.append('|');
        signature.append(QByteArray::number(marker.lane));
        signature.append('|');
        signature.append(QByteArray::number(marker.endLane));
        signature.append('|');
        signature.append(QByteArray::number(marker.second, 'f', 6));
        signature.append('|');
        signature.append(QByteArray::number(marker.endSecond, 'f', 6));
        signature.append('|');
        signature.append(QByteArray::number(marker.slideTraceSecond, 'f', 6));
        signature.append('|');
        signature.append(marker.type.toUtf8());
        signature.append('|');
        signature.append(marker.slideTrackKey.toUtf8());
        signature.append('|');
        signature.append(QByteArray::number(marker.slideSegmentKeys.size()));
        signature.append('|');
        for (int index = 0; index < marker.slideSegmentKeys.size(); ++index) {
            miacode::task::CancellationScope::checkpoint();
            signature.append(marker.slideSegmentKeys.at(index).toUtf8());
            signature.append(',');
        }
        signature.append('|');
        signature.append(QByteArray::number(marker.slideSegmentShootSeconds.size()));
        signature.append('|');
        for (double second : marker.slideSegmentShootSeconds) {
            miacode::task::CancellationScope::checkpoint();
            signature.append(QByteArray::number(second, 'f', 6));
            signature.append(',');
        }
        signature.append('|');
        signature.append(QByteArray::number(marker.slideSegmentDurations.size()));
        signature.append('|');
        for (double duration : marker.slideSegmentDurations) {
            miacode::task::CancellationScope::checkpoint();
            signature.append(QByteArray::number(duration, 'f', 6));
            signature.append(',');
        }
        signature.append('|');
        signature.append(QByteArray::number(marker.eachGroupId));
        signature.append('|');
        signature.append(marker.tapUsesStarMaterial ? '1' : '0');
        signature.append('|');
        signature.append(marker.tapStarDouble ? '1' : '0');
        signature.append('|');
        signature.append(marker.isEach ? '1' : '0');
        signature.append('|');
        signature.append(marker.isBreak ? '1' : '0');
        signature.append('|');
        signature.append(marker.isEx ? '1' : '0');
        signature.append('|');
        signature.append(marker.isFirework ? '1' : '0');
        signature.append('|');
        signature.append(marker.headBreak ? '1' : '0');
        signature.append('|');
        signature.append(marker.trackBreak ? '1' : '0');
        signature.append('|');
        signature.append(marker.headEx ? '1' : '0');
        signature.append('|');
        signature.append(marker.headEach ? '1' : '0');
        signature.append('|');
        signature.append(marker.slideHeadUsesTapMaterial ? '1' : '0');
        signature.append('|');
        signature.append(marker.slideEach ? '1' : '0');
        signature.append('|');
        signature.append(marker.sameHeadSlide ? '1' : '0');
        signature.append('|');
        signature.append(marker.slideHead ? '1' : '0');
        signature.append('|');
        signature.append(marker.tailOnSlideHead ? '1' : '0');
        signature.append('|');
        signature.append(marker.onSlide ? '1' : '0');
        signature.append('|');
        signature.append(marker.beforeSlide ? '1' : '0');
        signature.append('|');
        signature.append(marker.afterSlide ? '1' : '0');
        signature.append('|');
        signature.append(marker.hasHeadStar ? '1' : '0');
        signature.append('|');
        signature.append(marker.headlessImmediate ? '1' : '0');
        signature.append('|');
        signature.append(marker.touchPad.toUtf8());
        signature.append('\n');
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
