#pragma once

#include <QString>
#include <QVector>

#include "core/chart/document/SimaiTimingMetadata.h"
#include "core/chart/model/TimelineData.h"

namespace miacode::simai { struct ChartEditMap; }

struct SimaiMessage {
    int line = 1;
    int col = 1;
    int endCol = 1;
    QString message;
};

struct SimaiParseResult {
    bool ok = true;
    QVector<SimaiMessage> errors;
    QVector<SimaiMessage> warnings;
    QVector<double> measureLineSeconds;
    QVector<TimelineBeatMarker> beatMarkers;
    QVector<TimelineNoteMarker> noteMarkers;
    double durationSeconds = 0.0;
};

enum class SimaiValidationLocale {
    English,
    Chinese,
    Japanese,
};

enum class SimaiValidationSeverity {
    Error,
    Warning,
};

struct SimaiValidationIssue {
    int line = 1;
    int col = 1;
    int endCol = 1;
    SimaiValidationSeverity severity = SimaiValidationSeverity::Error;
    QString rawMessage;
    QString displayMessage;
};

struct SimaiValidationReport {
    bool ok = true;
    int errorCount = 0;
    int warningCount = 0;
    int strictNoteCount = 0;
    int strictErrorCount = 0;
    QVector<SimaiValidationIssue> issues;
};

class SimaiParser
{
public:
    // A cached, untimed copy for editor artwork and hit testing. Invalid shapes are empty.
    static TimelineNoteMarker standardSlideGeometry(int start, const QString& shape, int end);
    static QVector<QVector<QPointF>> standardSlidePaths(int start, const QString& shape, int end);
    // Shares the hold parser's duration grammar without parsing a chart.
    static bool isValidHoldDurationSignature(const QString& signature);
    static SimaiParseResult parseForTimeline(
        const QString& text,
        const miacode::simai::SimaiTimingMetadata& timingMetadata = miacode::simai::SimaiTimingMetadata());
    // Source mapping is opt-in. Existing playback and export callers keep chart-relative times.
    static SimaiParseResult parseForTimeline(
        const QString& text, const miacode::simai::SimaiTimingMetadata& timingMetadata,
        miacode::simai::ChartEditMap& editMap, double firstSeconds);
    static SimaiParseResult validateSyntax(
        const QString& text,
        const miacode::simai::SimaiTimingMetadata& timingMetadata = miacode::simai::SimaiTimingMetadata());
    // Negative-HS compat switch (`<HS*-N>`). Default off → hs <= 0 rejected.
    static void setAllowNegativeHsEnabled(bool enabled);
    static bool allowNegativeHsEnabled();
    static void localizeValidationReport(SimaiValidationReport& report, SimaiValidationLocale locale);
    static SimaiValidationReport buildValidationReport(
        const QString& text,
        SimaiValidationLocale locale,
        const miacode::simai::SimaiTimingMetadata& timingMetadata = miacode::simai::SimaiTimingMetadata()
    );
};
