#include "core/chart/parser/SimaiParser.h"
#include "core/chart/parser/ChartEditMapBuilder.h"
#include "core/chart/parser/HsCompatibility.h"

#include "common/TaskCancellation.h"

#include "common/OperationLog.h"
#include "core/chart/SlideReferenceData.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineF>
#include <QMutex>
#include <QMutexLocker>
#include <QtMath>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>

namespace {

constexpr double kDefaultBpm = 120.0;
constexpr int kDefaultBeats = 4;
constexpr int kDefaultMeterNumerator = 4;
constexpr int kDefaultMeterDenominator = 4;
constexpr double kTouchCanvasCenter = 270.0;
constexpr double kLaneAngleBaseDegrees = -67.5;
constexpr double kLaneAngleStepDegrees = 45.0;
// Match MajdataPlay's NoteHelper.GetTouchAreaDistance (world units A 4.0, B 2.2, D 4.1,
// E 3.1) at the canvas's 50x world->logical scale (cf. tap ring 4.8->240, 1.225->61.25 in
// PreviewGameplayConfig). A = 4.0 * 50 = 200 == 540 * 400 / 1080; B/D/E follow by ratio.
// (Was 410 -> 205, i.e. ~2.5% too far from center; corrected to 400 to match the reference.)
constexpr double kTouchDistanceA = 540.0 * 400.0 / 1080.0;
constexpr double kTouchDistanceB = kTouchDistanceA * 2.2 / 4.0;
constexpr double kTouchDistanceD = kTouchDistanceA * 4.1 / 4.0;
constexpr double kTouchDistanceE = kTouchDistanceA * 3.1 / 4.0;
constexpr double kJudgeTps = 180.0;
constexpr double kTapOnSlideThresholdSeconds = 1.0 / kJudgeTps;
constexpr double kTouchOnSlideThresholdSeconds = 24.0 / kJudgeTps;
constexpr double kTimelineEpsilon = 1e-6;

struct ParseState {
    miacode::simai::ChartEditMapBuilder* editMap = nullptr;
    double bpm = kDefaultBpm;
    int beats = kDefaultBeats;
    double second = 0.0;
    int nextEachGroupId = 0;
    int meterNumerator = kDefaultMeterNumerator;
    int meterDenominator = kDefaultMeterDenominator;
    double currentMeasureStartSecond = 0.0;
    // Strict-mode tracking for the explicit subdivision required after each
    // valid BPM directive. The source range stays attached to the BPM so the
    // resulting warning points at the directive that opened the state.
    bool awaitingExplicitSubdivision = false;
    int awaitingSubdivisionLine = 1;
    int awaitingSubdivisionStartCol = 1;
    int awaitingSubdivisionEndCol = 1;
    // Current HS (hi-speed) multiplier set by <HS*N>. Mutated only by that
    // directive; reset to 1.0 at chart-end (E marker) per Q2. Notes emitted
    // while this is N have their hsMultiplier frozen at N.
    double hs = 1.0;
    bool strictMode = false;
    SimaiParseResult result;
};

double measureDurationSeconds(double bpm, int meterNumerator, int meterDenominator)
{
    const int clampedNumerator = std::max(1, meterNumerator);
    const double clampedBpm = bpm > 0.0 ? bpm : kDefaultBpm;
    const int clampedDenominator = std::max(1, meterDenominator);
    return 240.0 * static_cast<double>(clampedNumerator)
        / (clampedBpm * static_cast<double>(clampedDenominator));
}

void appendDistinctSecond(QVector<double>* seconds, double second)
{
    if (seconds == nullptr) {
        return;
    }
    if (!seconds->isEmpty() && qAbs(seconds->constLast() - second) <= kTimelineEpsilon) {
        return;
    }
    seconds->append(second);
}

enum class SlideHeadlessMode {
    None,
    Gradual,
    Immediate,
};

struct TapModifierState {
    bool hasBreak = false;
    bool hasEx = false;
    bool hasHold = false;
    bool hasMine = false;
    bool tapUsesStarMaterial = false;
    bool tapStarDouble = false;
};

struct SlideHeadModifierState {
    QString rawModifiers;
    bool headBreak = false;
    bool headEx = false;
    bool headMine = false;
    bool slideHeadUsesTapMaterial = false;
    SlideHeadlessMode headlessMode = SlideHeadlessMode::None;
};

bool isSlideShapeChar(QChar ch)
{
    static const QString kSlideShapeChars = QStringLiteral("-^v<>VpqszwW");
    return kSlideShapeChars.contains(ch);
}

bool tokenContainsSlideShape(const QString& token)
{
    // Position 0 is the lane digit for note tokens; shape characters after it
    // make the token slide-bound even when the duration block is malformed or
    // missing, so slide diagnostics own those errors.
    for (int i = 1; i < token.size(); ++i) {
        miacode::task::CancellationScope::checkpoint();
        if (isSlideShapeChar(token.at(i))) {
            return true;
        }
    }
    return false;
}


// Negative HS (`<HS*-N>`, a Majdata reverse-flow gimmick). DEFAULT ON: the
// parser accepts negative hs and freezes it onto the marker; the preview/export
// renderer interprets the sign as reverse flow (tap/star/line fly inward from
// outside the ring; hold/touch/slide take the magnitude). Zero is ALWAYS
// rejected. An opt-out escape hatch (MIACODE_PREVIEW_REJECT_NEGATIVE_HS) can
// restore the strict "reject hs<=0" stance at app boot; CTest sets it directly.
std::atomic_bool g_allowNegativeHs{true};

bool containsUppercaseTapBreakOrExModifier(const QString& modifiers)
{
    return modifiers.contains(QChar('B')) || modifiers.contains(QChar('X'));
}

bool parseTapModifierSequence(
    const QString& prefixModifiers,
    const QString& suffixModifiers,
    TapModifierState* state)
{
    if (state == nullptr) {
        return false;
    }
    *state = TapModifierState();

    if (containsUppercaseTapBreakOrExModifier(prefixModifiers)
        || containsUppercaseTapBreakOrExModifier(suffixModifiers)) {
        return false;
    }

    const auto parsePart = [state](const QString& part) -> bool {
        for (int i = 0; i < part.size();) {
            miacode::task::CancellationScope::checkpoint();
            const QChar ch = part.at(i);
            const QChar lower = ch.toLower();
            if (lower == QChar('b')) {
                if (state->hasBreak) {
                    return false;
                }
                state->hasBreak = true;
                ++i;
                continue;
            }
            if (lower == QChar('x')) {
                if (state->hasEx) {
                    return false;
                }
                state->hasEx = true;
                ++i;
                continue;
            }
            if (lower == QChar('h')) {
                if (state->hasHold) {
                    return false;
                }
                state->hasHold = true;
                ++i;
                continue;
            }
            if (ch == QChar('m')) {
                if (state->hasMine) {
                    return false;
                }
                state->hasMine = true;
                ++i;
                continue;
            }
            if (ch == QChar('$')) {
                if (state->tapUsesStarMaterial) {
                    return false;
                }
                state->tapUsesStarMaterial = true;
                if (i + 1 < part.size() && part.at(i + 1) == QChar('$')) {
                    state->tapStarDouble = true;
                    i += 2;
                } else {
                    i += 1;
                }
                continue;
            }
            return false;
        }
        return true;
    };

    if (!parsePart(prefixModifiers) || !parsePart(suffixModifiers)) {
        return false;
    }
    if (state->hasHold && state->tapUsesStarMaterial) {
        return false;
    }
    return true;
}

bool parseSlideHeadModifierPrefix(const QString& token, int* modifierCount, SlideHeadModifierState* state)
{
    if (modifierCount == nullptr || state == nullptr) {
        return false;
    }
    *modifierCount = 0;
    *state = SlideHeadModifierState();

    while ((1 + *modifierCount) < token.size()) {
        miacode::task::CancellationScope::checkpoint();
        const QChar ch = token.at(1 + *modifierCount);
        if (ch == QChar('B') || ch == QChar('X') || ch == QChar('M')) {
            return false;
        }
        const QChar lower = ch.toLower();
        if (lower == QChar('b')) {
            if (state->headBreak) {
                return false;
            }
            state->headBreak = true;
        } else if (lower == QChar('x')) {
            if (state->headEx) {
                return false;
            }
            state->headEx = true;
        } else if (ch == QChar('m')) {
            if (state->headMine) {
                return false;
            }
            state->headMine = true;
        } else if (ch == QChar('@')) {
            if (state->slideHeadUsesTapMaterial) {
                return false;
            }
            state->slideHeadUsesTapMaterial = true;
        } else if (ch == QChar('?')) {
            if (state->headlessMode != SlideHeadlessMode::None) {
                return false;
            }
            state->headlessMode = SlideHeadlessMode::Gradual;
        } else if (ch == QChar('!')) {
            if (state->headlessMode != SlideHeadlessMode::None) {
                return false;
            }
            state->headlessMode = SlideHeadlessMode::Immediate;
        } else if (lower == QChar('h')) {
            return false;
        } else {
            break;
        }
        state->rawModifiers.append(ch);
        ++(*modifierCount);
    }

    if (state->slideHeadUsesTapMaterial && state->headlessMode != SlideHeadlessMode::None) {
        return false;
    }
    return true;
}

bool slideCoreHasDisallowedModifiers(const QString& core)
{
    for (int i = 1; i < core.size(); ++i) {
        miacode::task::CancellationScope::checkpoint();
        const QChar ch = core.at(i);
        const QChar lower = ch.toLower();
        if (lower == QChar('x')
            || lower == QChar('h')
            || ch == QChar('@')
            || ch == QChar('?')
            || ch == QChar('!')
            || ch == QChar('$')) {
            return true;
        }
    }
    return false;
}

QString detectFullwidthSyntaxIssueMessage(const QString& token)
{
    if (token.isEmpty()) {
        return QString();
    }

    static const QString kFullwidthDigits = QStringLiteral("０１２３４５６７８９");
    static const QString kFullwidthTouchRegionLetters = QStringLiteral("ＡＢＣＤＥａｂｃｄｅ");
    static const QString kFullwidthModifiers = QStringLiteral("ｂｘｈｆｍＢＸＨＦＭ");
    static const QString kFullwidthBrackets = QStringLiteral("（）［］｛｝【】");
    static const QString kFullwidthSeparators = QStringLiteral("，：／；＃");
    static const QString kFullwidthSlideSymbols = QStringLiteral("－＜＞＾ｖＶｐｑｓｚｗ＊？！");

    for (QChar ch : token) {
        miacode::task::CancellationScope::checkpoint();
        if (kFullwidthDigits.contains(ch)) {
            return QStringLiteral("Fullwidth digit detected, use halfwidth digits: %1").arg(token);
        }
        if (kFullwidthTouchRegionLetters.contains(ch)) {
            return QStringLiteral("Fullwidth touch region letter detected, use halfwidth region letters: %1").arg(token);
        }
        if (kFullwidthModifiers.contains(ch)) {
            return QStringLiteral("Fullwidth modifier detected, use halfwidth modifiers: %1").arg(token);
        }
        if (kFullwidthBrackets.contains(ch)) {
            return QStringLiteral("Fullwidth bracket detected, use halfwidth brackets: %1").arg(token);
        }
        if (kFullwidthSeparators.contains(ch)) {
            return QStringLiteral("Fullwidth separator detected, use halfwidth separators: %1").arg(token);
        }
        if (kFullwidthSlideSymbols.contains(ch)) {
            return QStringLiteral("Fullwidth slide symbol detected, use halfwidth slide symbols: %1").arg(token);
        }
        const ushort code = ch.unicode();
        if ((code >= 0xFF21 && code <= 0xFF3A) || (code >= 0xFF41 && code <= 0xFF5A)) {
            return QStringLiteral("Fullwidth latin letter detected, use halfwidth letters: %1").arg(token);
        }
    }

    return QString();
}

QString classifyInvalidNoteMessage(const QString& token)
{
    if (token.compare(QStringLiteral("E"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("Invalid terminal marker placement: %1").arg(token);
    }
    const QString fullwidthIssue = detectFullwidthSyntaxIssueMessage(token);
    if (!fullwidthIssue.isEmpty()) {
        return fullwidthIssue;
    }
    return QStringLiteral("Invalid note: %1").arg(token);
}

void loadSamplePath(const QJsonArray& samples, QVector<QPointF>* points, QVector<double>* angles);
QVector<MuriPadTimeEntry> loadPadEnterTimes(const QJsonArray& padEnterTimes);

bool isDigitLane(QChar ch)
{
    return ch >= QChar('1') && ch <= QChar('8');
}

bool isTouchPrefix(const QString& token)
{
    if (!token.isEmpty() && token.at(0) == QChar('C')) {
        return true;
    }
    if (token.size() < 2) {
        return false;
    }
    const QChar head = token.at(0);
    return (head == QChar('A') || head == QChar('B') || head == QChar('D') || head == QChar('E')) && isDigitLane(token.at(1));
}

QString touchPadForToken(const QString& token)
{
    if (token.isEmpty()) {
        return QString();
    }
    const QChar head = token.at(0);
    if (head == QChar('C')) {
        return QStringLiteral("C");
    }
    if (token.size() < 2 || !isDigitLane(token.at(1))) {
        return QString();
    }
    return QString(head) + token.at(1);
}

int touchPrefixLength(const QString& token)
{
    if (token.isEmpty()) {
        return 0;
    }
    const QChar head = token.at(0);
    if (head == QChar('C')) {
        return 1;
    }
    if (token.size() >= 2
        && (head == QChar('A') || head == QChar('B') || head == QChar('D') || head == QChar('E'))
        && isDigitLane(token.at(1))) {
        return 2;
    }
    return 0;
}

bool parseTouchSuffix(
    const QString& token,
    QString* durationSignature,
    bool* hasHold,
    bool* hasFirework,
    bool* hasBreak,
    bool* hasMine,
    bool* hasNonCanonicalHoldModifierPlacement,
    QString* errorMessage)
{
    if (durationSignature == nullptr
        || hasHold == nullptr
        || hasFirework == nullptr
        || hasBreak == nullptr
        || hasMine == nullptr
        || hasNonCanonicalHoldModifierPlacement == nullptr
        || errorMessage == nullptr) {
        return false;
    }
    durationSignature->clear();
    *hasHold = false;
    *hasFirework = false;
    *hasBreak = false;
    *hasMine = false;
    *hasNonCanonicalHoldModifierPlacement = false;
    errorMessage->clear();

    const int prefixLength = touchPrefixLength(token);
    if (prefixLength <= 0 || prefixLength > token.size()) {
        *errorMessage = QString("Invalid note: %1").arg(token);
        return false;
    }

    const QString suffix = token.mid(prefixLength);
    const int openBracket = suffix.indexOf('[');
    const int closeBracket = suffix.indexOf(']');
    if (openBracket < 0 && closeBracket >= 0) {
        *errorMessage = QString("Invalid touch token: %1").arg(token);
        return false;
    }

    QString prefixModifierPart = suffix;
    QString suffixModifierPart;
    if (openBracket >= 0) {
        if (closeBracket <= openBracket) {
            *errorMessage = QString("Invalid touch-hold duration: %1").arg(token);
            return false;
        }
        if (suffix.indexOf('[', openBracket + 1) >= 0 || suffix.indexOf(']', closeBracket + 1) >= 0) {
            *errorMessage = QString("Invalid touch token: %1").arg(token);
            return false;
        }
        prefixModifierPart = suffix.left(openBracket);
        suffixModifierPart = suffix.mid(closeBracket + 1);
        *durationSignature = suffix.mid(openBracket + 1, closeBracket - openBracket - 1);
    }

    auto parseModifierPart = [token, hasHold, hasFirework, hasBreak, hasMine, errorMessage](const QString& modifierPart) {
        for (QChar ch : modifierPart) {
            miacode::task::CancellationScope::checkpoint();
            if (ch == QChar('h')) {
                *hasHold = true;
            } else if (ch == QChar('f')) {
                *hasFirework = true;
            } else if (ch == QChar('b')) {
                *hasBreak = true;
            } else if (ch == QChar('m')) {
                *hasMine = true;
            } else if (!ch.isSpace()) {
                *errorMessage = QString("Invalid touch modifier: %1").arg(token);
                return false;
            }
        }
        return true;
    };

    if (!parseModifierPart(prefixModifierPart)) {
        return false;
    }
    if (!suffixModifierPart.isEmpty()) {
        *hasNonCanonicalHoldModifierPlacement = true;
        if (suffixModifierPart.contains(QChar('h'), Qt::CaseInsensitive)) {
            *errorMessage = QString("Invalid touch token: %1").arg(token);
            return false;
        }
    }
    if (!parseModifierPart(suffixModifierPart)) {
        return false;
    }

    if (openBracket >= 0 && !*hasHold) {
        *errorMessage = QString("Touch duration requires 'h': %1").arg(token);
        return false;
    }
    // beta51+ — touch-hold without a duration signature (e.g. `Ch`, `A1h`,
    // `Ch[]`) is accepted and treated as duration 0. Mirrors the existing
    // tap-hold path in parseTapOrHoldToken, which already lets `1h` through
    // as a zero-length hold. The caller (parseTouchToken) is responsible
    // for skipping parseHoldDurationSignature when durationSignature is
    // empty so we don't choke on the empty-string case there.

    return true;
}

double noteStepSeconds(double bpm, int beats)
{
    const double clampedBpm = bpm > 0.0 ? bpm : kDefaultBpm;
    const int clampedBeats = qMax(1, beats);
    return 240.0 / (clampedBpm * clampedBeats);
}

double polylineLength(const QVector<QPointF>& points)
{
    if (points.size() < 2) {
        return 0.0;
    }
    double length = 0.0;
    for (int i = 1; i < points.size(); ++i) {
        miacode::task::CancellationScope::checkpoint();
        length += QLineF(points.at(i - 1), points.at(i)).length();
    }
    return length;
}

double touchAngleDegrees(QChar ring, int lane)
{
    if (ring == QChar('D') || ring == QChar('E')) {
        return -90.0 + (lane - 1) * kLaneAngleStepDegrees;
    }
    return kLaneAngleBaseDegrees + (lane - 1) * kLaneAngleStepDegrees;
}

QPointF touchPointForToken(const QString& token)
{
    if (token.isEmpty()) {
        return QPointF();
    }
    const QChar head = token.at(0);
    if (head == QChar('C')) {
        return QPointF(kTouchCanvasCenter, kTouchCanvasCenter);
    }
    if (token.size() < 2 || !isDigitLane(token.at(1))) {
        return QPointF();
    }
    const int lane = token.at(1).digitValue();
    if (lane < 1 || lane > 8) {
        return QPointF();
    }
    double distance = 0.0;
    switch (head.toLatin1()) {
    case 'A':
        distance = kTouchDistanceA;
        break;
    case 'B':
        distance = kTouchDistanceB;
        break;
    case 'D':
        distance = kTouchDistanceD;
        break;
    case 'E':
        distance = kTouchDistanceE;
        break;
    default:
        return QPointF();
    }

    const double angleRad = qDegreesToRadians(touchAngleDegrees(head, lane));
    return QPointF(
        kTouchCanvasCenter + std::cos(angleRad) * distance,
        kTouchCanvasCenter + std::sin(angleRad) * distance
    );
}

double parseHoldDurationSignature(const QString& signature, double bpm, bool* ok)
{
    *ok = false;
    if (signature.isEmpty()) {
        return 0.0;
    }

    const QStringList hashParts = signature.split('#');
    if (hashParts.size() > 2) {
        return 0.0;
    }

    const auto parseBeatFraction = [](const QString& text, double useBpm, bool* localOk) -> double {
        *localOk = false;
        const int colon = text.indexOf(':');
        if (colon < 0) {
            return 0.0;
        }
        bool beatsOk = false;
        bool numOk = false;
        const int beats = text.left(colon).toInt(&beatsOk);
        const int num = text.mid(colon + 1).toInt(&numOk);
        if (!beatsOk || !numOk || beats <= 0 || useBpm <= 0.0) {
            return 0.0;
        }
        *localOk = true;
        return 240.0 * static_cast<double>(num) / (useBpm * static_cast<double>(beats));
    };

    if (hashParts.size() == 2) {
        if (hashParts.at(0).isEmpty()) {
            bool secondsOk = false;
            const double seconds = hashParts.at(1).toDouble(&secondsOk);
            if (!secondsOk) {
                return 0.0;
            }
            *ok = true;
            return qMax(0.0, seconds);
        }

        bool tempBpmOk = false;
        const double tempBpm = hashParts.at(0).toDouble(&tempBpmOk);
        if (!tempBpmOk) {
            return 0.0;
        }

        bool localOk = false;
        const double beatsDuration = parseBeatFraction(hashParts.at(1), tempBpm, &localOk);
        if (localOk) {
            *ok = true;
            return beatsDuration;
        }

        bool secondsOk = false;
        const double seconds = hashParts.at(1).toDouble(&secondsOk);
        if (!secondsOk) {
            return 0.0;
        }
        *ok = true;
        return qMax(0.0, seconds);
    }

    bool localOk = false;
    const double beatsDuration = parseBeatFraction(signature, bpm, &localOk);
    if (localOk) {
        *ok = true;
        return beatsDuration;
    }
    return 0.0;
}

bool parseSlideWaitAndDuration(const QString& signature, double bpm, double* waitSecond, double* durationSecond)
{
    if (waitSecond == nullptr || durationSecond == nullptr || signature.isEmpty()) {
        return false;
    }

    *waitSecond = 0.0;
    *durationSecond = 0.0;

    const auto parseFraction = [](const QString& text, double useBpm, double* outSeconds) -> bool {
        if (outSeconds == nullptr || useBpm <= 0.0) {
            return false;
        }
        const int colon = text.indexOf(':');
        if (colon < 0) {
            return false;
        }
        bool beatsOk = false;
        bool numOk = false;
        const int beats = text.left(colon).toInt(&beatsOk);
        const int num = text.mid(colon + 1).toInt(&numOk);
        if (!beatsOk || !numOk || beats <= 0) {
            return false;
        }
        *outSeconds = 240.0 * static_cast<double>(num) / (useBpm * static_cast<double>(beats));
        return true;
    };
    const auto storePositiveDuration = [durationSecond](double seconds) -> bool {
        if (durationSecond == nullptr || seconds <= 0.0) {
            return false;
        }
        *durationSecond = seconds;
        return true;
    };
    const auto parsePositiveFraction = [&parseFraction, &storePositiveDuration](const QString& text, double useBpm) -> bool {
        double seconds = 0.0;
        return parseFraction(text, useBpm, &seconds) && storePositiveDuration(seconds);
    };

    if (signature.contains("###") || signature.count('#') > 3) {
        return false;
    }

    const int doubleHashIndex = signature.indexOf("##");
    if (doubleHashIndex >= 0) {
        bool waitOk = false;
        const double explicitWait = signature.left(doubleHashIndex).toDouble(&waitOk);
        if (!waitOk) {
            return false;
        }
        *waitSecond = qMax(0.0, explicitWait);
        const QString tail = signature.mid(doubleHashIndex + 2);
        const int hashIndex = tail.indexOf('#');
        if (hashIndex >= 0) {
            bool tempBpmOk = false;
            const double tempBpm = tail.left(hashIndex).toDouble(&tempBpmOk);
            if (!tempBpmOk) {
                return false;
            }
            if (parsePositiveFraction(tail.mid(hashIndex + 1), tempBpm)) {
                return true;
            }
            return false;
        }
        if (parsePositiveFraction(tail, bpm)) {
            return true;
        }
        bool durationOk = false;
        const double seconds = tail.toDouble(&durationOk);
        if (!durationOk) {
            return false;
        }
        return storePositiveDuration(seconds);
    }

    const int hashIndex = signature.indexOf('#');
    if (hashIndex >= 0) {
        bool tempBpmOk = false;
        const double tempBpm = signature.left(hashIndex).toDouble(&tempBpmOk);
        if (!tempBpmOk || tempBpm <= 0.0) {
            return false;
        }
        *waitSecond = 60.0 / tempBpm;
        const QString tail = signature.mid(hashIndex + 1);
        if (parsePositiveFraction(tail, tempBpm)) {
            return true;
        }
        bool durationOk = false;
        const double seconds = tail.toDouble(&durationOk);
        if (!durationOk) {
            return false;
        }
        return storePositiveDuration(seconds);
    }

    *waitSecond = 60.0 / qMax(1.0, bpm);
    return parsePositiveFraction(signature, bpm);
}

void finalizeEachGroup(ParseState* state, const QVector<int>& groupIndices)
{
    if (state == nullptr || groupIndices.isEmpty()) {
        return;
    }
    QVector<TimelineNoteMarker>* noteMarkers = &state->result.noteMarkers;
    const int eachGroupId = state->nextEachGroupId++;
    QVector<int> touchIndices;
    QVector<int> tapIndices;
    QVector<int> holdIndices;
    QVector<int> touchHoldIndices;
    QVector<int> slideIndices;
    QSet<int> headStarLanes;

    for (int index : groupIndices) {
        miacode::task::CancellationScope::checkpoint();
        if (index < 0 || index >= noteMarkers->size()) {
            continue;
        }
        const TimelineNoteMarker& marker = noteMarkers->at(index);
        // Mines never participate in each-grouping in ANY form: no eachGroupId,
        // no isEach/headEach/slideEach, not counted toward "is this an each?",
        // and no each-line connector is drawn to them. Matches MajdataPlay,
        // whose each calc is gated `!isMine`.
        if (marker.isMine || marker.trackMine) {
            continue;
        }
        (*noteMarkers)[index].eachGroupId = eachGroupId;
        if (marker.type == "touch") {
            touchIndices.append(index);
            continue;
        }
        if (marker.type == "tap") {
            tapIndices.append(index);
            continue;
        }
        if (marker.type == "hold") {
            holdIndices.append(index);
            continue;
        }
        if (marker.type == "touch_hold") {
            touchHoldIndices.append(index);
            continue;
        }
        if (marker.type == "slide" || marker.type == "wifi") {
            slideIndices.append(index);
            if (marker.hasHeadStar) {
                headStarLanes.insert(marker.lane);
            }
        }
    }

    const int logicalUnitCount =
        tapIndices.size()
        + holdIndices.size()
        + touchHoldIndices.size()
        + headStarLanes.size();
    const int noteEachGroupCount = touchIndices.size() + logicalUnitCount;

    if (noteEachGroupCount >= 2) {
        for (int index : tapIndices) {
            miacode::task::CancellationScope::checkpoint();
            (*noteMarkers)[index].isEach = true;
        }
        for (int index : holdIndices) {
            miacode::task::CancellationScope::checkpoint();
            (*noteMarkers)[index].isEach = true;
        }
        for (int index : touchHoldIndices) {
            miacode::task::CancellationScope::checkpoint();
            (*noteMarkers)[index].isEach = true;
        }
    }

    if (noteEachGroupCount >= 2) {
        // Slide/wifi keep head-star each state and trace each state separate.
        // The head-star each grouping follows the same synchronous grouping
        // rule as tap/hold/touch, while `sameHeadSlide` remains the separate
        // double-star indicator.
        for (int index : slideIndices) {
            miacode::task::CancellationScope::checkpoint();
            if ((*noteMarkers)[index].hasHeadStar) {
                (*noteMarkers)[index].headEach = true;
            }
        }
    }

    if (slideIndices.size() >= 2) {
        for (int index : slideIndices) {
            miacode::task::CancellationScope::checkpoint();
            (*noteMarkers)[index].slideEach = true;
        }
    }

    if (noteEachGroupCount >= 2) {
        for (int index : touchIndices) {
            miacode::task::CancellationScope::checkpoint();
            (*noteMarkers)[index].isEach = true;
        }
    }

    for (int i = 0; i < groupIndices.size(); ++i) {
        miacode::task::CancellationScope::checkpoint();
        const int aIndex = groupIndices[i];
        if (aIndex < 0 || aIndex >= noteMarkers->size()) {
            continue;
        }
        TimelineNoteMarker& a = (*noteMarkers)[aIndex];
        if (a.type != "slide" && a.type != "wifi") {
            continue;
        }
        if (a.trackMine) {
            continue;  // mines never form a same-head (double-star) each pair
        }
        for (int j = 0; j < groupIndices.size(); ++j) {
            miacode::task::CancellationScope::checkpoint();
            if (i == j) {
                continue;
            }
            const int bIndex = groupIndices[j];
            if (bIndex < 0 || bIndex >= noteMarkers->size()) {
                continue;
            }
            const TimelineNoteMarker& b = noteMarkers->at(bIndex);
            if ((b.type == "slide" || b.type == "wifi") && !b.trackMine && b.lane == a.lane) {
                a.sameHeadSlide = true;
                break;
            }
        }
    }

}

QString tokenInsideBrackets(const QString& token)
{
    const int open = token.indexOf('[');
    const int close = token.indexOf(']', open + 1);
    if (open < 0 || close <= open) {
        return QString();
    }
    return token.mid(open + 1, close - open - 1);
}

double nativeSlideTrackLengthForAreas(const QVector<QVector<QPointF>>& areas)
{
    double length = 1.0;
    for (const QVector<QPointF>& areaPoints : areas) {
        miacode::task::CancellationScope::checkpoint();
        length += static_cast<double>(areaPoints.size());
    }
    return length;
}

double runtimeSlideTrackLengthForJudgeSequence(const QJsonArray& judgeSequence)
{
    double length = 1.0;
    for (const QJsonValue& areaValue : judgeSequence) {
        miacode::task::CancellationScope::checkpoint();
        if (!areaValue.isArray()) {
            continue;
        }
        length += static_cast<double>(areaValue.toArray().size());
    }
    return length;
}

void populateSlideTrackLengths(TimelineNoteMarker* marker)
{
    if (marker == nullptr) {
        return;
    }

    marker->slideNativeTrackLength = 0.0;
    marker->slideRuntimeTrackLength = 0.0;
    if (marker->type == QLatin1String("wifi")) {
        marker->slideNativeTrackLength = 20.0;
        marker->slideRuntimeTrackLength = 20.0;
        return;
    }
    if (marker->type != QLatin1String("slide")) {
        return;
    }

    for (const QVector<QVector<QPointF>>& segmentAreas : marker->slideTrackAreaPoints) {
        miacode::task::CancellationScope::checkpoint();
        marker->slideNativeTrackLength += nativeSlideTrackLengthForAreas(segmentAreas);
    }

    const QJsonObject slides = miacode::slide_reference::root().value("slides").toObject();
    bool foundRuntimeLength = false;
    for (const QString& key : marker->slideSegmentKeys) {
        miacode::task::CancellationScope::checkpoint();
        const QJsonObject entry = slides.value(key).toObject();
        if (entry.isEmpty()) {
            continue;
        }
        marker->slideRuntimeTrackLength += runtimeSlideTrackLengthForJudgeSequence(
            entry.value("judge_sequence").toArray());
        foundRuntimeLength = true;
    }

    if (!foundRuntimeLength) {
        marker->slideRuntimeTrackLength = marker->slideNativeTrackLength;
    }
}

QJsonObject slideLookupEntry(const TimelineNoteMarker& marker)
{
    const QJsonObject root = miacode::slide_reference::root();
    if (root.isEmpty() || marker.slideTrackKey.isEmpty()) {
        return QJsonObject();
    }
    if (marker.type == "slide") {
        return root.value("slides").toObject().value(marker.slideTrackKey).toObject();
    }
    if (marker.type == "wifi") {
        return root.value("wifi").toObject().value(marker.slideTrackKey).toObject();
    }
    return QJsonObject();
}

QString canonicalSlideKey(const QString& key)
{
    if (key.size() != 3 || !key.contains(QChar('^'))) {
        return key;
    }

    const QString start = key.left(1);
    const QString end = key.right(1);
    const QJsonObject slides = miacode::slide_reference::root().value("slides").toObject();
    const QJsonObject base = slides.value(key).toObject();
    if (base.isEmpty()) {
        return key;
    }

    const QString leftKey = start + QChar('<') + end;
    const QString rightKey = start + QChar('>') + end;
    if (slides.value(leftKey).toObject() == base) {
        return leftKey;
    }
    if (slides.value(rightKey).toObject() == base) {
        return rightKey;
    }
    return key;
}

QString slideHeadPad(int lane)
{
    if (lane < 1 || lane > 8) {
        return QString();
    }
    return QStringLiteral("A%1").arg(lane);
}

bool markerIsSlideLike(const TimelineNoteMarker& marker)
{
    return marker.type == "slide" || marker.type == "wifi";
}

bool touchHitsSlide(const TimelineNoteMarker& touch, const TimelineNoteMarker& slide)
{
    if (touch.type != "touch" || !markerIsSlideLike(slide) || slide.slideTraceSecond < 0.0 || touch.touchPad.isEmpty()) {
        return false;
    }

    if (touch.touchPad == slideHeadPad(slide.lane)) {
        if (slide.type == "slide") {
            if (touch.second > slide.slideTraceSecond - kTapOnSlideThresholdSeconds
                && touch.second < slide.slideTraceSecond + kTouchOnSlideThresholdSeconds) {
                return true;
            }
        } else if (qAbs(touch.second - slide.slideTraceSecond) < kTouchOnSlideThresholdSeconds) {
            return true;
        }
    }

    auto touchHitsEntry = [&touch](const QJsonObject& entry, double shootSecond, double durationSecond) {
        if (entry.isEmpty() || durationSecond <= 0.0) {
            return false;
        }
        const QJsonArray padEnterTimes = entry.value("pad_enter_times").toArray();
        for (const QJsonValue& itemValue : padEnterTimes) {
            miacode::task::CancellationScope::checkpoint();
            if (!itemValue.isObject()) {
                continue;
            }
            const QJsonObject item = itemValue.toObject();
            if (item.value("pad").toString() != touch.touchPad) {
                continue;
            }
            const double enterSecond = shootSecond + item.value("t").toDouble() * durationSecond;
            if (qAbs(touch.second - enterSecond) < kTouchOnSlideThresholdSeconds) {
                return true;
            }
        }
        return false;
    };

    if (slide.type == "slide"
        && !slide.slideSegmentKeys.isEmpty()
        && slide.slideSegmentKeys.size() == slide.slideSegmentShootSeconds.size()
        && slide.slideSegmentKeys.size() == slide.slideSegmentDurations.size()) {
        const QJsonObject slides = miacode::slide_reference::root().value("slides").toObject();
        for (int i = 0; i < slide.slideSegmentKeys.size(); ++i) {
            miacode::task::CancellationScope::checkpoint();
            const QJsonObject entry = slides.value(slide.slideSegmentKeys.at(i)).toObject();
            if (touchHitsEntry(entry, slide.slideSegmentShootSeconds.at(i), slide.slideSegmentDurations.at(i))) {
                return true;
            }
        }
        return false;
    }

    if (slide.type == "wifi" && slide.endSecond >= slide.slideTraceSecond) {
        const double durationSecond = slide.endSecond - slide.slideTraceSecond;
        for (const MuriPadTimeEntry& entry : slide.wifiPadEnterTimes) {
            miacode::task::CancellationScope::checkpoint();
            if (entry.pad != touch.touchPad) {
                continue;
            }
            const double enterSecond = slide.slideTraceSecond + entry.proportion * durationSecond;
            if (qAbs(touch.second - enterSecond) < kTouchOnSlideThresholdSeconds) {
                return true;
            }
        }
    }

    const QJsonObject entry = slideLookupEntry(slide);
    const double durationSecond = qMax(0.0, slide.endSecond - slide.slideTraceSecond);
    if (touchHitsEntry(entry, slide.slideTraceSecond, durationSecond)) {
        return true;
    }

    return false;
}

bool parseStandardSlideChain(
    const QString& slideCore,
    double bpm,
    QStringList* shapes,
    double* waitSecond,
    QVector<double>* segmentDurations
)
{
    if (shapes == nullptr || waitSecond == nullptr || segmentDurations == nullptr || slideCore.isEmpty()) {
        return false;
    }

    QStringList parsedShapes;
    QVector<QPair<double, double>> waitAndDurations;
    bool shapeFound = false;
    int signatureState = 0;  // 0 begin, 1 total pending, 2 individual, 3 total confirmed
    QChar lastTarget = slideCore.at(0);

    for (int i = 1; i < slideCore.size(); ++i) {
        miacode::task::CancellationScope::checkpoint();
        const QChar ch = slideCore.at(i);
        if (ch == QChar('[')) {
            if (!shapeFound) {
                return false;
            }

            shapeFound = false;
            if (signatureState == 0) {
                signatureState = 2;
            } else if (signatureState == 1) {
                signatureState = 3;
            } else if (signatureState == 3) {
                return false;
            }

            QString signature;
            ++i;
            while (i < slideCore.size() && slideCore.at(i) != QChar(']')) {
                miacode::task::CancellationScope::checkpoint();
                signature.append(slideCore.at(i));
                ++i;
            }
            if (i >= slideCore.size() || slideCore.at(i) != QChar(']')) {
                return false;
            }

            double wait = 0.0;
            double duration = 0.0;
            if (!parseSlideWaitAndDuration(signature, bpm, &wait, &duration)) {
                return false;
            }
            waitAndDurations.append(qMakePair(wait, duration));
            continue;
        }

        if (!QStringLiteral("-^v<>Vpqsz").contains(ch)) {
            continue;
        }

        if (signatureState == 3) {
            return false;
        }
        if (shapeFound) {
            if (signatureState == 0) {
                signatureState = 1;
            } else if (signatureState == 2) {
                return false;
            }
        }

        shapeFound = true;
        QString shape;
        shape.append(lastTarget);
        shape.append(ch);
        if (ch == QChar('V')) {
            if (i + 2 >= slideCore.size()) {
                return false;
            }
            const QChar mid = slideCore.at(++i);
            const QChar end = slideCore.at(++i);
            shape.append(mid);
            shape.append(end);
            lastTarget = end;
        } else if (ch == QChar('p') || ch == QChar('q')) {
            if (i + 1 >= slideCore.size()) {
                return false;
            }
            const QChar next = slideCore.at(++i);
            shape.append(next);
            if (next == ch) {
                if (i + 1 >= slideCore.size()) {
                    return false;
                }
                const QChar end = slideCore.at(++i);
                shape.append(end);
                lastTarget = end;
            } else {
                lastTarget = next;
            }
        } else {
            if (i + 1 >= slideCore.size()) {
                return false;
            }
            const QChar end = slideCore.at(++i);
            shape.append(end);
            lastTarget = end;
        }
        parsedShapes.append(shape);
    }

    if (parsedShapes.isEmpty() || waitAndDurations.isEmpty()) {
        return false;
    }

    *waitSecond = waitAndDurations.constFirst().first;
    shapes->clear();
    segmentDurations->clear();
    *shapes = parsedShapes;

    auto distributeTotalDurationByShapeLength = [&parsedShapes, &segmentDurations](double totalDuration) -> bool {
        QVector<double> lengths;
        lengths.reserve(parsedShapes.size());
        double totalLength = 0.0;
        // Approximate chain duration splitting by sampled polyline length.
        for (const QString& key : parsedShapes) {
            miacode::task::CancellationScope::checkpoint();
            const QJsonObject entry = miacode::slide_reference::root().value("slides").toObject().value(key).toObject();
            QVector<QPointF> points;
            QVector<double> angles;
            loadSamplePath(entry.value("samples").toArray(), &points, &angles);
            const double length = qMax(1.0, polylineLength(points));
            lengths.append(length);
            totalLength += length;
        }
        if (totalLength <= 0.0) {
            return false;
        }
        segmentDurations->reserve(lengths.size());
        for (double length : lengths) {
            miacode::task::CancellationScope::checkpoint();
            segmentDurations->append(totalDuration * length / totalLength);
        }
        return true;
    };

    if (signatureState == 2) {
        if (waitAndDurations.size() != parsedShapes.size()) {
            return false;
        }
        if (parsedShapes.size() > 1) {
            // Per-segment ("分段") timing on a multi-shape chain. Fold the
            // per-segment durations into one total and redistribute it by
            // shape length, so the chain resolves to the equivalent
            // total-duration slide. Strict mode flags this as a syntax error
            // at the call site but still wants the note to parse.
            double totalDuration = 0.0;
            for (const auto& item : waitAndDurations) {
                miacode::task::CancellationScope::checkpoint();
                totalDuration += qMax(0.0, item.second);
            }
            return distributeTotalDurationByShapeLength(totalDuration);
        }
        segmentDurations->reserve(waitAndDurations.size());
        for (const auto& item : waitAndDurations) {
            miacode::task::CancellationScope::checkpoint();
            segmentDurations->append(item.second);
        }
        return true;
    }

    if (signatureState == 3) {
        const double totalDuration = waitAndDurations.constFirst().second;
        return distributeTotalDurationByShapeLength(totalDuration);
    }

    return false;
}

enum class SlideDurationPlacementStrict {
    Valid,
    EverySegmentTimed,
    Invalid,
};

bool consumeStrictSlideShape(const QString& slideCore, int* index)
{
    if (index == nullptr || *index < 0 || *index >= slideCore.size()) {
        return false;
    }
    const int i = *index;
    const QChar ch = slideCore.at(i);
    if (ch == QChar('V')) {
        if (i + 2 >= slideCore.size()
            || !isDigitLane(slideCore.at(i + 1))
            || !isDigitLane(slideCore.at(i + 2))) {
            return false;
        }
        *index = i + 3;
        return true;
    }
    if (ch == QChar('p') || ch == QChar('q')) {
        if (i + 1 >= slideCore.size()) {
            return false;
        }
        const QChar next = slideCore.at(i + 1);
        if (next == ch) {
            if (i + 2 >= slideCore.size() || !isDigitLane(slideCore.at(i + 2))) {
                return false;
            }
            *index = i + 3;
            return true;
        }
        if (!isDigitLane(next)) {
            return false;
        }
        *index = i + 2;
        return true;
    }
    if (QStringLiteral("-^v<>szw").contains(ch)) {
        if (i + 1 >= slideCore.size() || !isDigitLane(slideCore.at(i + 1))) {
            return false;
        }
        *index = i + 2;
        return true;
    }
    return false;
}

SlideDurationPlacementStrict classifySlideDurationPlacementStrict(const QString& slideCore)
{
    if (slideCore.isEmpty() || !isDigitLane(slideCore.at(0))) {
        return SlideDurationPlacementStrict::Valid;
    }

    QVector<bool> segmentHasDuration;
    int i = 1;
    while (i < slideCore.size()) {
        miacode::task::CancellationScope::checkpoint();
        if (slideCore.at(i) == QChar('[')) {
            if (segmentHasDuration.isEmpty() || segmentHasDuration.last()) {
                return SlideDurationPlacementStrict::Invalid;
            }
            const int close = slideCore.indexOf(QChar(']'), i + 1);
            if (close < 0) {
                return SlideDurationPlacementStrict::Valid;
            }
            segmentHasDuration.last() = true;
            i = close + 1;
            continue;
        }

        const int beforeShape = i;
        if (!consumeStrictSlideShape(slideCore, &i)) {
            return SlideDurationPlacementStrict::Valid;
        }
        if (i <= beforeShape) {
            return SlideDurationPlacementStrict::Valid;
        }
        segmentHasDuration.append(false);
    }

    if (segmentHasDuration.size() <= 1) {
        return SlideDurationPlacementStrict::Valid;
    }

    int timedCount = 0;
    for (bool hasDuration : segmentHasDuration) {
        miacode::task::CancellationScope::checkpoint();
        if (hasDuration) {
            ++timedCount;
        }
    }
    if (timedCount == 0) {
        return SlideDurationPlacementStrict::Valid;
    }
    if (timedCount == 1 && segmentHasDuration.constLast()) {
        return SlideDurationPlacementStrict::Valid;
    }
    if (timedCount == segmentHasDuration.size()) {
        return SlideDurationPlacementStrict::EverySegmentTimed;
    }
    return SlideDurationPlacementStrict::Invalid;
}

// Strict-only syntactic validator for slide chains. Walks the slide core
// (head digit + shape segments + optional [duration] block) and verifies
// every character is consumed by a valid construct. The lenient parser
// (parseStandardSlideChain) silently `continue`s past orphan digits like
// the stray `5` in `1v35-7[8:1]` (which it then parses as `[1v3, 3-7]`);
// this validator catches that.
//
// Strict syntax rules:
//   - First char is a 1..8 lane digit (`isDigitLane`).
//   - Then a sequence of shape segments, each one of:
//     - `V` followed by exactly two 1..8 digits (via, end). Geometric
//       validity of the (start, V, via, end) combination is enforced
//       by the existing slide-data lookup downstream — this validator
//       only checks digit positions and counts.
//     - `p` or `q` followed by either a single 1..8 digit (single-loop)
//       or another `p`/`q` then a 1..8 digit (double-loop pp/qq).
//     - One of `-^v<>szw` followed by exactly one 1..8 digit.
//   - Optionally, a `[…]` duration / wait+duration block. May appear
//     between shape segments (per-segment timing) or at the end (total).
//   - Nothing else. Any other character — orphan digit, unknown shape
//     letter, dangling `[` — is rejected.
//   - Must contain at least one shape segment (so a bare `1[8:1]` does
//     not slip through, though that token doesn't reach this validator
//     anyway because the upstream dispatch routes it to the hold path).
//
// Returns true if the chain is strictly valid; false otherwise.
bool isValidSlideChainStrict(const QString& slideCore)
{
    if (slideCore.isEmpty() || !isDigitLane(slideCore.at(0))) {
        return false;
    }
    int i = 1;
    bool sawShape = false;
    const int n = slideCore.size();
    while (i < n) {
        miacode::task::CancellationScope::checkpoint();
        const QChar ch = slideCore.at(i);
        if (ch == QChar('[')) {
            const int close = slideCore.indexOf(QChar(']'), i + 1);
            if (close < 0) {
                return false;
            }
            i = close + 1;
            continue;
        }
        if (ch == QChar('V')) {
            if (i + 2 >= n
                || !isDigitLane(slideCore.at(i + 1))
                || !isDigitLane(slideCore.at(i + 2))) {
                return false;
            }
            i += 3;
            sawShape = true;
            continue;
        }
        if (ch == QChar('p') || ch == QChar('q')) {
            if (i + 1 >= n) {
                return false;
            }
            const QChar next = slideCore.at(i + 1);
            if (next == ch) {
                if (i + 2 >= n || !isDigitLane(slideCore.at(i + 2))) {
                    return false;
                }
                i += 3;
            } else {
                if (!isDigitLane(next)) {
                    return false;
                }
                i += 2;
            }
            sawShape = true;
            continue;
        }
        if (QStringLiteral("-^v<>szw").contains(ch)) {
            if (i + 1 >= n || !isDigitLane(slideCore.at(i + 1))) {
                return false;
            }
            i += 2;
            sawShape = true;
            continue;
        }
        return false;
    }
    return sawShape;
}

QString normalizedSlideLookupKey(const QString& token)
{
    if (token.isEmpty() || !isDigitLane(token.at(0))) {
        return QString();
    }
    QString core = token;
    const int open = core.indexOf('[');
    if (open >= 0) {
        core = core.left(open);
    }
    if (core.isEmpty()) {
        return QString();
    }

    QString key;
    key.reserve(core.size());
    key.append(core.at(0));
    for (int i = 1; i < core.size(); ++i) {
        miacode::task::CancellationScope::checkpoint();
        const QChar ch = core.at(i);
        if (ch == QChar('b')
            || ch == QChar('x')
            || ch == QChar('h')
            || ch == QChar('@')
            || ch == QChar('?')
            || ch == QChar('!')) {
            continue;
        }
        if (isDigitLane(ch)
            || ch == QChar('-')
            || ch == QChar('<')
            || ch == QChar('>')
            || ch == QChar('^')
            || ch == QChar('v')
            || ch == QChar('V')
            || ch == QChar('p')
            || ch == QChar('q')
            || ch == QChar('s')
            || ch == QChar('z')
            || ch == QChar('w')) {
            key.append(ch);
        }
    }
    return key;
}

void loadSamplePath(const QJsonArray& samples, QVector<QPointF>* points, QVector<double>* angles)
{
    if (points == nullptr || angles == nullptr) {
        return;
    }
    points->clear();
    angles->clear();
    points->reserve(samples.size());
    angles->reserve(samples.size());
    for (const QJsonValue& sampleValue : samples) {
        miacode::task::CancellationScope::checkpoint();
        if (!sampleValue.isObject()) {
            continue;
        }
        const QJsonObject sampleObject = sampleValue.toObject();
        points->append(QPointF(sampleObject.value("x").toDouble(), sampleObject.value("y").toDouble()));
        angles->append(sampleObject.value("angle").toDouble());
    }
}

bool loadSlideGeometry(const QString& key, TimelineNoteMarker* marker)
{
    if (marker == nullptr || key.isEmpty()) {
        return false;
    }
    const QJsonObject root = miacode::slide_reference::root();
    if (root.isEmpty()) {
        return false;
    }

    if (marker->type == "slide") {
        const QJsonObject entry = root.value("slides").toObject().value(key).toObject();
        if (entry.isEmpty()) {
            return false;
        }
        marker->slideTrackKey = key;
        marker->slideSegmentKeys = QStringList{key};
        marker->endLane = qBound(1, entry.value("end").toInt(marker->endLane), 8);
        marker->slideSegmentPadEnterTimes = QVector<QVector<MuriPadTimeEntry>>{
            loadPadEnterTimes(entry.value("pad_enter_times").toArray())
        };
        marker->slideSegmentCriticalProportions = QVector<double>{
            entry.value("critical_proportion").toDouble(1.0)
        };

        QVector<QPointF> points;
        QVector<double> angles;
        loadSamplePath(entry.value("samples").toArray(), &points, &angles);
        if (!points.isEmpty()) {
            marker->slideSegmentPoints = QVector<QVector<QPointF>>{points};
            marker->slideSegmentAngles = QVector<QVector<double>>{angles};
        }

        QVector<QVector<QPointF>> segmentAreas;
        QVector<QVector<double>> segmentRotations;
        const QJsonArray areaArray = entry.value("track_arrows").toArray();
        segmentAreas.reserve(areaArray.size());
        segmentRotations.reserve(areaArray.size());
        for (const QJsonValue& areaValue : areaArray) {
            miacode::task::CancellationScope::checkpoint();
            if (!areaValue.isArray()) {
                continue;
            }
            QVector<QPointF> areaPoints;
            QVector<double> areaRotations;
            const QJsonArray arrowArray = areaValue.toArray();
            areaPoints.reserve(arrowArray.size());
            areaRotations.reserve(arrowArray.size());
            for (const QJsonValue& arrowValue : arrowArray) {
                miacode::task::CancellationScope::checkpoint();
                if (!arrowValue.isObject()) {
                    continue;
                }
                const QJsonObject arrowObject = arrowValue.toObject();
                areaPoints.append(QPointF(arrowObject.value("x").toDouble(), arrowObject.value("y").toDouble()));
                areaRotations.append(arrowObject.value("rotation").toDouble());
            }
            segmentAreas.append(areaPoints);
            segmentRotations.append(areaRotations);
        }
        marker->slideTrackAreaPoints = QVector<QVector<QVector<QPointF>>>{segmentAreas};
        marker->slideTrackAreaRotations = QVector<QVector<QVector<double>>>{segmentRotations};

        QVector<double> thresholds;
        const QJsonArray thresholdArray = entry.value("track_thresholds").toArray();
        thresholds.reserve(thresholdArray.size());
        for (const QJsonValue& thresholdValue : thresholdArray) {
            miacode::task::CancellationScope::checkpoint();
            thresholds.append(thresholdValue.toDouble());
        }
        marker->slideTrackAreaThresholds = QVector<QVector<double>>{thresholds};

        QVector<QVector<double>> checkpointGroups;
        const QJsonArray checkpointArray = entry.value("track_checkpoints").toArray();
        checkpointGroups.reserve(checkpointArray.size());
        for (const QJsonValue& areaValue : checkpointArray) {
            miacode::task::CancellationScope::checkpoint();
            QVector<double> areaCheckpoints;
            const QJsonArray values = areaValue.toArray();
            areaCheckpoints.reserve(values.size());
            for (const QJsonValue& value : values) {
                miacode::task::CancellationScope::checkpoint();
                areaCheckpoints.append(value.toDouble());
            }
            checkpointGroups.append(areaCheckpoints);
        }
        marker->slideTrackAreaCheckpoints = QVector<QVector<QVector<double>>>{checkpointGroups};

        QVector<QVector<int>> cutGroups;
        const QJsonArray cutArray = entry.value("track_cut_indices").toArray();
        cutGroups.reserve(cutArray.size());
        for (const QJsonValue& areaValue : cutArray) {
            miacode::task::CancellationScope::checkpoint();
            QVector<int> areaCuts;
            const QJsonArray values = areaValue.toArray();
            areaCuts.reserve(values.size());
            for (const QJsonValue& value : values) {
                miacode::task::CancellationScope::checkpoint();
                areaCuts.append(value.toInt());
            }
            cutGroups.append(areaCuts);
        }
        marker->slideTrackAreaCutIndices = QVector<QVector<QVector<int>>>{cutGroups};
        return true;
    }

    if (marker->type == "wifi") {
        const QJsonObject entry = root.value("wifi").toObject().value(key).toObject();
        if (entry.isEmpty()) {
            return false;
        }
        marker->slideTrackKey = key;
        marker->slideSegmentKeys = QStringList{key};
        marker->endLane = qBound(1, entry.value("end").toInt(marker->endLane), 8);
        marker->wifiPadEnterTimes = loadPadEnterTimes(entry.value("pad_enter_times").toArray());
        marker->wifiCriticalProportion = entry.value("critical_proportion").toDouble(1.0);

        marker->wifiLanePoints.clear();
        marker->wifiLaneAngles.clear();
        const QJsonArray laneArray = entry.value("lane_samples").toArray();
        marker->wifiLanePoints.reserve(laneArray.size());
        marker->wifiLaneAngles.reserve(laneArray.size());
        for (const QJsonValue& laneValue : laneArray) {
            miacode::task::CancellationScope::checkpoint();
            QVector<QPointF> points;
            QVector<double> angles;
            loadSamplePath(laneValue.toArray(), &points, &angles);
            marker->wifiLanePoints.append(points);
            marker->wifiLaneAngles.append(angles);
        }

        marker->wifiTrackAreaPoints.clear();
        marker->wifiTrackAreaRotations.clear();
        marker->wifiTrackAreaImageIndices.clear();
        const QJsonArray areaArray = entry.value("track_arrows").toArray();
        marker->wifiTrackAreaPoints.reserve(areaArray.size());
        marker->wifiTrackAreaRotations.reserve(areaArray.size());
        marker->wifiTrackAreaImageIndices.reserve(areaArray.size());
        for (const QJsonValue& areaValue : areaArray) {
            miacode::task::CancellationScope::checkpoint();
            if (!areaValue.isArray()) {
                continue;
            }
            QVector<QPointF> areaPoints;
            QVector<double> areaRotations;
            QVector<int> imageIndices;
            const QJsonArray arrowArray = areaValue.toArray();
            areaPoints.reserve(arrowArray.size());
            areaRotations.reserve(arrowArray.size());
            imageIndices.reserve(arrowArray.size());
            for (const QJsonValue& arrowValue : arrowArray) {
                miacode::task::CancellationScope::checkpoint();
                if (!arrowValue.isObject()) {
                    continue;
                }
                const QJsonObject arrowObject = arrowValue.toObject();
                areaPoints.append(QPointF(arrowObject.value("x").toDouble(), arrowObject.value("y").toDouble()));
                areaRotations.append(arrowObject.value("rotation").toDouble());
                imageIndices.append(arrowObject.value("image_index").toInt());
            }
            marker->wifiTrackAreaPoints.append(areaPoints);
            marker->wifiTrackAreaRotations.append(areaRotations);
            marker->wifiTrackAreaImageIndices.append(imageIndices);
        }

        marker->wifiTrackAreaThresholds.clear();
        const QJsonArray thresholdArray = entry.value("track_thresholds").toArray();
        marker->wifiTrackAreaThresholds.reserve(thresholdArray.size());
        for (const QJsonValue& thresholdValue : thresholdArray) {
            miacode::task::CancellationScope::checkpoint();
            marker->wifiTrackAreaThresholds.append(thresholdValue.toDouble());
        }

        marker->wifiTrackAreaCheckpoints.clear();
        const QJsonArray checkpointArray = entry.value("track_checkpoints").toArray();
        marker->wifiTrackAreaCheckpoints.reserve(checkpointArray.size());
        for (const QJsonValue& areaValue : checkpointArray) {
            miacode::task::CancellationScope::checkpoint();
            QVector<double> areaCheckpoints;
            const QJsonArray values = areaValue.toArray();
            areaCheckpoints.reserve(values.size());
            for (const QJsonValue& value : values) {
                miacode::task::CancellationScope::checkpoint();
                areaCheckpoints.append(value.toDouble());
            }
            marker->wifiTrackAreaCheckpoints.append(areaCheckpoints);
        }
        return true;
    }

    return false;
}

// Fixed geometry is shared by shape; timing and note modifiers stay on each marker.
std::optional<TimelineNoteMarker> lookupSlideGeometry(const QString& key, const QString& type)
{
    static QMutex mutex;
    static QHash<QPair<QString, QString>, TimelineNoteMarker> cache;
    const auto cacheKey = qMakePair(type, key);
    {
        QMutexLocker lock(&mutex);
        const auto it = cache.constFind(cacheKey);
        if (it != cache.constEnd()) return it.value();
    }
    TimelineNoteMarker geometry;
    geometry.type = type;
    if (!loadSlideGeometry(key, &geometry)) return std::nullopt;
    QMutexLocker lock(&mutex);
    cache.insert(cacheKey, geometry);
    return geometry;
}

bool populateSlideFromLookup(const QString& key, TimelineNoteMarker* marker)
{
    if (marker == nullptr) return false;
    const auto geometry = lookupSlideGeometry(key, marker->type);
    if (!geometry) return false;
    marker->slideTrackKey = geometry->slideTrackKey;
    marker->slideSegmentKeys = geometry->slideSegmentKeys;
    marker->endLane = geometry->endLane;
    marker->slideSegmentPadEnterTimes = geometry->slideSegmentPadEnterTimes;
    marker->slideSegmentCriticalProportions = geometry->slideSegmentCriticalProportions;
    marker->slideSegmentPoints = geometry->slideSegmentPoints;
    marker->slideSegmentAngles = geometry->slideSegmentAngles;
    marker->slideTrackAreaPoints = geometry->slideTrackAreaPoints;
    marker->slideTrackAreaRotations = geometry->slideTrackAreaRotations;
    marker->slideTrackAreaThresholds = geometry->slideTrackAreaThresholds;
    marker->slideTrackAreaCheckpoints = geometry->slideTrackAreaCheckpoints;
    marker->slideTrackAreaCutIndices = geometry->slideTrackAreaCutIndices;
    marker->wifiPadEnterTimes = geometry->wifiPadEnterTimes;
    marker->wifiCriticalProportion = geometry->wifiCriticalProportion;
    marker->wifiLanePoints = geometry->wifiLanePoints;
    marker->wifiLaneAngles = geometry->wifiLaneAngles;
    marker->wifiTrackAreaPoints = geometry->wifiTrackAreaPoints;
    marker->wifiTrackAreaRotations = geometry->wifiTrackAreaRotations;
    marker->wifiTrackAreaImageIndices = geometry->wifiTrackAreaImageIndices;
    marker->wifiTrackAreaThresholds = geometry->wifiTrackAreaThresholds;
    marker->wifiTrackAreaCheckpoints = geometry->wifiTrackAreaCheckpoints;
    return true;
}

int inferSlideEndLane(const QString& token, int fallbackLane)
{
    const int open = token.indexOf('[');
    const QString head = open >= 0 ? token.left(open) : token;
    for (int i = head.size() - 1; i >= 0; --i) {
        miacode::task::CancellationScope::checkpoint();
        if (isDigitLane(head.at(i))) {
            return head.at(i).digitValue();
        }
    }
    return fallbackLane;
}


#include "core/chart/parser/SimaiParser.StrictChecks.cpp"
#include "core/chart/parser/SimaiParser.Slide.cpp"
#include "core/chart/parser/SimaiParser.TouchTap.cpp"
#include "core/chart/parser/SimaiParser.Driver.cpp"

TimelineNoteMarker SimaiParser::standardSlideGeometry(int start, const QString& shape, int end)
{
    if (!miacode::slide_reference::isStandardShape(start, shape, end)) return {};
    const auto key = QString::number(start) + shape + QString::number(end);
    const auto geometry = lookupSlideGeometry(key, shape == "w" ? "wifi" : "slide");
    return geometry ? *geometry : TimelineNoteMarker{};
}

QVector<QVector<QPointF>> SimaiParser::standardSlidePaths(int start, const QString& shape, int end)
{
    const auto geometry = standardSlideGeometry(start, shape, end);
    return shape == "w" ? geometry.wifiLanePoints : geometry.slideSegmentPoints;
}
