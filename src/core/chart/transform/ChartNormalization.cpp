#include "core/chart/transform/ChartNormalization.h"

#include <algorithm>
#include <limits>
#include <numeric>

#include <QBitArray>
#include <QtGlobal>
#include <QtNumeric>

#include "common/OperationLog.h"
#include "core/chart/parser/SimaiParser.h"
#include "core/chart/transform/ChartNormalizationSegmentPolicy.h"
#include "core/chart/transform/Non384SnapTable.h"

namespace miacode::chart_transform {

namespace {

bool selectionStartsAtLineStart(const QString& text, int selectionStart)
{
    return selectionStart <= 0 || text.at(selectionStart - 1) == QLatin1Char('\n');
}

bool selectionEndsAtLineBoundary(const QString& text, int selectionEnd)
{
    return selectionEnd >= text.size()
        || (selectionEnd < text.size() && text.at(selectionEnd) == QLatin1Char('\n'))
        || (selectionEnd > 0 && text.at(selectionEnd - 1) == QLatin1Char('\n'));
}

}  // namespace

QString composeNormalizedSelectionReplacement(
    const QString& original,
    int selectionStart,
    int selectionEnd,
    const QString& normalizedText)
{
    QString replacement = normalizedText;
    if (!selectionStartsAtLineStart(original, selectionStart)) {
        replacement.prepend(QStringLiteral("\n\n"));
    }
    if (!selectionEndsAtLineBoundary(original, selectionEnd)) {
        replacement.append(QLatin1Char('\n'));
    }
    return replacement;
}
namespace {

constexpr double kNormalizationEpsilon = 1e-6;
constexpr int kMinimumSnapSubdivisionBeats = 16;
constexpr int kMaximumSnapSubdivisionBeats = 384;
constexpr double kSnapToleranceWhole = (1.0 / (2.0 * static_cast<double>(kMaximumSnapSubdivisionBeats))) + 1e-9;
// Largest {N} an exact chunk may render. Common subdivisions of fine offsets
// (`{995}` beside `{12}`) reach millions of slots per measure, which would
// stall normalization; such charts are rejected instead.
constexpr qint64 kMaximumExactSubdivisionBeats = 4096;
// Set when a chunk needed more than kMaximumExactSubdivisionBeats during the
// current normalizeChartFragment call on this thread.
thread_local bool tExactSubdivisionExceeded = false;

// Unwind just this normalization attempt. Both public entry points return an
// empty, failed result, including when the error was in a selection's prefix.
struct NormalizationFailure {
    QString message;

    ChartNormalizationResult result() const
    {
        ChartNormalizationResult failure;
        failure.errorMessage = message;
        return failure;
    }
};

[[noreturn]] void rejectTimingRange()
{
    throw NormalizationFailure{QStringLiteral(
        "The combined subdivisions exceed the exact timing range. The chart was left unchanged.")};
}

[[noreturn]] void rejectMeterRange()
{
    throw NormalizationFailure{QStringLiteral(
        "The time signature or the number of generated measures exceeds the normalization limit. "
        "The chart was left unchanged.")};
}

qint64 checkedProduct(qint64 a, qint64 b)
{
    qint64 product;
    if (qMulOverflow(a, b, &product)) rejectTimingRange();
    return product;
}

struct Rational {
    qint64 numerator = 0;
    qint64 denominator = 1;

    Rational() = default;
    Rational(qint64 n, qint64 d)
        : numerator(n)
        , denominator(d)
    {
        normalize();
    }

    void normalize()
    {
        if (denominator == 0 || numerator == std::numeric_limits<qint64>::min()
            || denominator == std::numeric_limits<qint64>::min()) {
            rejectTimingRange();
        }
        if (denominator < 0) {
            numerator = -numerator;
            denominator = -denominator;
        }
        if (numerator == 0) {
            denominator = 1;
            return;
        }
        const qint64 gcd = std::gcd(qAbs(numerator), denominator);
        if (gcd > 1) {
            numerator /= gcd;
            denominator /= gcd;
        }
    }

    bool isZero() const
    {
        return numerator == 0;
    }
};

Rational operator+(const Rational& left, const Rational& right)
{
    const qint64 common = std::gcd(left.denominator, right.denominator);
    const qint64 leftScale = right.denominator / common;
    const qint64 rightScale = left.denominator / common;
    qint64 numerator;
    if (qAddOverflow(checkedProduct(left.numerator, leftScale),
                     checkedProduct(right.numerator, rightScale), &numerator)) {
        rejectTimingRange();
    }
    return Rational(numerator, checkedProduct(left.denominator, leftScale));
}

Rational operator-(const Rational& left, const Rational& right)
{
    Rational negated = right;
    negated.numerator = -negated.numerator;
    return left + negated;
}

bool operator<(const Rational& left, const Rational& right)
{
    if (left.denominator == right.denominator) return left.numerator < right.numerator;
    const qint64 common = std::gcd(left.denominator, right.denominator);
    return checkedProduct(left.numerator, right.denominator / common)
        < checkedProduct(right.numerator, left.denominator / common);
}

bool operator>(const Rational& left, const Rational& right)
{
    return right < left;
}

bool operator<=(const Rational& left, const Rational& right)
{
    return !(left > right);
}

bool operator>=(const Rational& left, const Rational& right)
{
    return !(left < right);
}

bool operator==(const Rational& left, const Rational& right)
{
    return left.numerator == right.numerator && left.denominator == right.denominator;
}

double toDouble(const Rational& value)
{
    return static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
}

segment_policy::RationalValue toPolicyRational(const Rational& value, int scale = kSnap384Modulus)
{
    // The policy multiplies the numerator by this scale to check alignment.
    checkedProduct(value.numerator, scale);
    return segment_policy::RationalValue{value.numerator, value.denominator};
}

qint64 safeLcm(qint64 left, qint64 right)
{
    if (left <= 0) {
        return qMax<qint64>(1, right);
    }
    if (right <= 0) {
        return qMax<qint64>(1, left);
    }
    const qint64 gcd = std::gcd(left, right);
    const qint64 scaled = left / gcd;
    if (scaled > (std::numeric_limits<qint64>::max() / right)) {
        return 0;
    }
    return scaled * right;
}

bool scaleRationalExact(const Rational& value, int scale, qint64* scaledValue = nullptr)
{
    if (scale <= 0) {
        return false;
    }
    // Every rational is reduced, so exact scaling cancels the denominator first.
    if (scale % value.denominator != 0) {
        return false;
    }
    if (scaledValue != nullptr) {
        *scaledValue = checkedProduct(value.numerator, scale / value.denominator);
    }
    return true;
}

qint64 scaleRationalRounded(const Rational& value, int scale)
{
    return qRound64(toDouble(value) * static_cast<double>(scale));
}

double scaledSnapError(const Rational& value, qint64 scaledValue, int scale)
{
    return qAbs(toDouble(value) - (static_cast<double>(scaledValue) / static_cast<double>(scale)));
}

QString normalizeTimeSignatureText(int numerator, int denominator)
{
    return QStringLiteral("%1/%2").arg(qMax(1, numerator)).arg(qMax(1, denominator));
}

QVector<int> preferredSnapSubdivisionBeats()
{
    QVector<int> beatsValues;
    for (int beats = kMinimumSnapSubdivisionBeats; beats <= kMaximumSnapSubdivisionBeats; ++beats) {
        if ((kMaximumSnapSubdivisionBeats % beats) == 0) {
            beatsValues.append(beats);
        }
    }
    return beatsValues;
}

enum class BoundaryItemKind {
    StandaloneText,
    Bpm,
    TimeSignature,
};

struct BoundaryItem {
    BoundaryItemKind kind = BoundaryItemKind::StandaloneText;
    QString text;
};

using MomentGroups = QVector<QStringList>;

struct MeasureMoment {
    Rational positionWhole;
    MomentGroups groups;
};

struct ExplicitSubdivisionSegment {
    int beats = 1;
    Rational startWhole;
    Rational endWhole;
    bool consumedComma = false;
    bool endedByControlBoundary = false;
};

struct ActiveSubdivisionSegment {
    int beats = 1;
    Rational startWhole;
    bool consumedComma = false;
    bool active = false;
};

struct MeasureBuilder {
    int meterNumerator = miacode::simai::kDefaultWholeTimeSignatureNumerator;
    int meterDenominator = miacode::simai::kDefaultWholeTimeSignatureDenominator;
    Rational startPhaseWhole;
    QVector<BoundaryItem> leadingItems;
    QVector<MeasureMoment> moments;
    QVector<ExplicitSubdivisionSegment> explicitSegments;
};

struct RenderMeasure {
    int meterNumerator = miacode::simai::kDefaultWholeTimeSignatureNumerator;
    int meterDenominator = miacode::simai::kDefaultWholeTimeSignatureDenominator;
    Rational startPhaseWhole;
    Rational lengthWhole;
    QVector<BoundaryItem> leadingItems;
    QVector<MeasureMoment> moments;
    QVector<ExplicitSubdivisionSegment> explicitSegments;
};

struct NormalizationSeed {
    int meterNumerator = miacode::simai::kDefaultWholeTimeSignatureNumerator;
    int meterDenominator = miacode::simai::kDefaultWholeTimeSignatureDenominator;
    Rational startPhaseWhole;
    int currentBeats = 4;
    double currentBpm = 120.0;
    int remainingExtraMeasures = miacode::simai::kMaxMeasureLinesPerStep;
};

bool isDigitLane(QChar ch)
{
    return ch >= QLatin1Char('1') && ch <= QLatin1Char('8');
}

bool isSimpleDigitCluster(const QString& token)
{
    if (token.size() <= 1) {
        return false;
    }
    for (QChar ch : token) {
        if (!isDigitLane(ch)) {
            return false;
        }
    }
    return true;
}

bool isSlideOperatorChar(QChar ch)
{
    static const QString kSlideOps = QStringLiteral("-^v<>Vpqszw");
    return kSlideOps.contains(ch);
}

bool hasSlideOperator(const QString& token)
{
    for (QChar ch : token) {
        if (isSlideOperatorChar(ch)) {
            return true;
        }
    }
    return false;
}

int touchPrefixLength(const QString& token)
{
    if (token.isEmpty()) {
        return 0;
    }
    const QChar head = token.at(0).toUpper();
    if (head == QLatin1Char('C')) {
        if (token.size() >= 2 && (token.at(1) == QLatin1Char('1') || token.at(1) == QLatin1Char('2'))) {
            return 2;
        }
        return 1;
    }
    if (token.size() >= 2
        && (head == QLatin1Char('A')
            || head == QLatin1Char('B')
            || head == QLatin1Char('D')
            || head == QLatin1Char('E'))
        && isDigitLane(token.at(1))) {
        return 2;
    }
    return 0;
}

struct TouchTokenParts {
    QString prefix;
    QString bracketSuffix;
    bool hasHold = false;
    bool hasBreak = false;
    bool hasEx = false;
    bool hasFirework = false;
    bool valid = false;
};

struct NoteTokenParts {
    QChar lane;
    QString bracketSuffix;
    QString extraModifiers;
    bool hasHold = false;
    bool hasBreak = false;
    bool hasEx = false;
    bool valid = false;
};

struct SlideSegmentParts {
    QString text;                // segment text without 'b' chars
    bool segmentBreak = false;   // there was a 'b' anywhere in this segment
};

struct SlideTokenParts {
    QChar lane;
    QString headExtraModifiers;  // ?!@ before the first shape char
    bool headBreak = false;      // 'b' in head position (between lane and first shape char)
    bool headEx = false;         // 'x' in head position
    QVector<SlideSegmentParts> segments;
    bool valid = false;
};

struct DurationNormalizationOptions {
    bool allowZeroDuration = false;
    bool omitZeroDurationBracket = false;
};

QString sortedModifierText(QString modifiers)
{
    std::sort(modifiers.begin(), modifiers.end(), [](QChar left, QChar right) {
        return left.unicode() < right.unicode();
    });
    return modifiers;
}

bool parsePlainDurationSignature(const QString& signature, Rational* durationWhole)
{
    if (durationWhole == nullptr || signature.contains(QLatin1Char('#'))) {
        return false;
    }
    const int colon = signature.indexOf(QLatin1Char(':'));
    if (colon < 0 || signature.indexOf(QLatin1Char(':'), colon + 1) >= 0) {
        return false;
    }
    bool beatsOk = false;
    bool numeratorOk = false;
    const int beats = signature.left(colon).trimmed().toInt(&beatsOk);
    const int numerator = signature.mid(colon + 1).trimmed().toInt(&numeratorOk);
    if (!beatsOk || !numeratorOk || beats <= 0 || numerator < 0) {
        return false;
    }
    *durationWhole = Rational(numerator, beats);
    return true;
}

QString normalizePlainDurationSignature(
    const QString& signature,
    int gridBeats,
    bool reduceTo384Grid,
    const DurationNormalizationOptions& options)
{
    Q_UNUSED(gridBeats);

    Rational durationWhole;
    if (!parsePlainDurationSignature(signature, &durationWhole)) {
        return signature;
    }

    // Gate: rewrite only when 384-reduce is on AND the user's beats is not
    // already a divisor of 384. Outside that gate the original text is
    // preserved verbatim so authoring intent survives.
    if (!reduceTo384Grid) {
        return signature;
    }
    const int colon = signature.indexOf(QLatin1Char(':'));
    bool beatsOk = false;
    bool numOk = false;
    const int originalBeats = signature.left(colon).trimmed().toInt(&beatsOk);
    const int originalNumerator = signature.mid(colon + 1).trimmed().toInt(&numOk);
    if (!beatsOk || !numOk || originalBeats <= 0 || originalNumerator < 0) {
        return signature;
    }
    if ((kSnap384Modulus % originalBeats) == 0) {
        return signature;
    }

    // q = largest divisor of 384 with q <= 4y; p = round(q*x / y).
    // Internally falls back to a 384-grid round when y > 384.
    if (originalNumerator > std::numeric_limits<int>::max() / kSnap384Modulus) {
        const qint64 q = snapXOverY(0, originalBeats).q;
        if ((q * originalNumerator + originalBeats / 2) / originalBeats > std::numeric_limits<int>::max())
            rejectTimingRange();
    }
    const SnapResult snap = snapXOverY(originalNumerator, originalBeats);
    if (!snap.ok) {
        return signature;
    }

    if (snap.p == 0) {
        if (!options.allowZeroDuration) {
            return QStringLiteral("%1:1").arg(snap.q);
        }
        if (options.omitZeroDurationBracket) {
            return QString();
        }
        return QStringLiteral("1:0");
    }
    return QStringLiteral("%1:%2").arg(snap.q).arg(snap.p);
}

QString normalizeSingleBracketSuffix(
    const QString& bracketSuffix,
    int gridBeats,
    bool reduceTo384Grid,
    const DurationNormalizationOptions& options)
{
    if (bracketSuffix.isEmpty()) {
        return QString();
    }
    const int openBracket = bracketSuffix.indexOf(QLatin1Char('['));
    const int closeBracket = bracketSuffix.lastIndexOf(QLatin1Char(']'));
    if (openBracket < 0 || closeBracket != bracketSuffix.size() - 1) {
        return bracketSuffix;
    }
    const QString normalizedSignature = normalizePlainDurationSignature(
        bracketSuffix.mid(openBracket + 1, closeBracket - openBracket - 1),
        gridBeats,
        reduceTo384Grid,
        options);
    if (normalizedSignature.isEmpty()) {
        return QString();
    }
    return QStringLiteral("[%1]").arg(normalizedSignature);
}

bool parseTouchTokenParts(const QString& token, TouchTokenParts* parts)
{
    if (parts == nullptr) {
        return false;
    }
    *parts = TouchTokenParts();

    const int prefixLength = touchPrefixLength(token);
    if (prefixLength <= 0 || prefixLength > token.size()) {
        return false;
    }

    const QString suffix = token.mid(prefixLength);
    const int openBracket = suffix.indexOf(QLatin1Char('['));
    const int closeBracket = suffix.lastIndexOf(QLatin1Char(']'));
    if ((openBracket < 0) != (closeBracket < 0)) {
        return false;
    }
    if (openBracket >= 0 && closeBracket != suffix.size() - 1) {
        return false;
    }

    parts->prefix = token.left(prefixLength);
    parts->bracketSuffix = openBracket >= 0 ? suffix.mid(openBracket) : QString();
    const QString modifierPart = openBracket >= 0 ? suffix.left(openBracket) : suffix;
    for (QChar ch : modifierPart) {
        const QChar lower = ch.toLower();
        if (lower == QLatin1Char('b')) {
            parts->hasBreak = true;
        } else if (lower == QLatin1Char('x')) {
            parts->hasEx = true;
        } else if (lower == QLatin1Char('f')) {
            parts->hasFirework = true;
        } else if (lower == QLatin1Char('h')) {
            parts->hasHold = true;
        } else if (!ch.isSpace()) {
            return false;
        }
    }
    if (!parts->bracketSuffix.isEmpty()) {
        if (!parts->hasHold) {
            return false;
        }
    } else if (parts->hasHold) {
        return false;
    }
    parts->valid = true;
    return true;
}

bool parseNoteTokenParts(const QString& token, NoteTokenParts* parts)
{
    if (parts == nullptr) {
        return false;
    }
    *parts = NoteTokenParts();
    if (token.isEmpty() || !isDigitLane(token.at(0)) || hasSlideOperator(token) || isSimpleDigitCluster(token)) {
        return false;
    }

    const int openBracket = token.indexOf(QLatin1Char('['));
    const int closeBracket = token.lastIndexOf(QLatin1Char(']'));
    if ((openBracket < 0) != (closeBracket < 0)) {
        return false;
    }
    if (openBracket >= 0 && closeBracket != token.size() - 1) {
        return false;
    }

    const QString core = openBracket >= 0 ? token.left(openBracket) : token;
    if (core.isEmpty() || !isDigitLane(core.at(0))) {
        return false;
    }

    parts->lane = core.at(0);
    parts->bracketSuffix = openBracket >= 0 ? token.mid(openBracket) : QString();
    for (int index = 1; index < core.size(); ++index) {
        const QChar ch = core.at(index);
        const QChar lower = ch.toLower();
        if (lower == QLatin1Char('b')) {
            parts->hasBreak = true;
        } else if (lower == QLatin1Char('x')) {
            parts->hasEx = true;
        } else if (lower == QLatin1Char('h')) {
            parts->hasHold = true;
        } else if (!ch.isSpace()) {
            parts->extraModifiers.append(ch);
        }
    }
    if (!parts->bracketSuffix.isEmpty() && !parts->hasHold) {
        return false;
    }
    if (parts->bracketSuffix.isEmpty() && parts->hasHold) {
        return false;
    }
    parts->valid = true;
    return true;
}

bool parseSlideTokenParts(const QString& token, SlideTokenParts* parts)
{
    if (parts == nullptr) {
        return false;
    }
    *parts = SlideTokenParts();
    if (token.isEmpty() || !isDigitLane(token.at(0)) || !hasSlideOperator(token)) {
        return false;
    }

    parts->lane = token.at(0);

    int prefixLength = 0;
    while ((1 + prefixLength) < token.size()) {
        const QChar ch = token.at(1 + prefixLength);
        const QChar lower = ch.toLower();
        if (lower == QLatin1Char('b')) {
            parts->headBreak = true;
            ++prefixLength;
            continue;
        }
        if (lower == QLatin1Char('x')) {
            parts->headEx = true;
            ++prefixLength;
            continue;
        }
        if (lower == QLatin1Char('h')) {
            return false;
        }
        if (ch == QLatin1Char('@') || ch == QLatin1Char('?') || ch == QLatin1Char('!')) {
            parts->headExtraModifiers.append(ch);
            ++prefixLength;
            continue;
        }
        break;
    }

    const QString remainder = token.mid(1 + prefixLength);
    if (remainder.isEmpty()) {
        return false;
    }

    // Split by `*` so each `*`-branch can keep its own break flag. Collapsing
    // every `b` in the body into a single flag (the previous behavior) loses
    // per-branch info — `1-5[8:1]*-4b[8:1]` then rebuilds as
    // `1-5b[8:1]*-4[8:1]`, moving the break to the wrong branch.
    const QStringList rawSegments = remainder.split(QLatin1Char('*'));
    parts->segments.reserve(rawSegments.size());
    for (const QString& raw : rawSegments) {
        SlideSegmentParts seg;
        seg.text.reserve(raw.size());
        for (QChar ch : raw) {
            if (ch.toLower() == QLatin1Char('b')) {
                seg.segmentBreak = true;
                continue;
            }
            seg.text.append(ch);
        }
        parts->segments.append(seg);
    }
    if (parts->segments.isEmpty()) {
        return false;
    }

    parts->valid = true;
    return true;
}

QString buildTouchToken(const TouchTokenParts& parts)
{
    QString token = parts.prefix;
    if (parts.hasBreak) {
        token.append(QLatin1Char('b'));
    }
    if (parts.hasEx) {
        token.append(QLatin1Char('x'));
    }
    if (parts.hasHold) {
        token.append(QLatin1Char('h'));
    }
    if (parts.hasFirework) {
        token.append(QLatin1Char('f'));
    }
    token.append(parts.bracketSuffix);
    return token;
}

QString buildNoteToken(const NoteTokenParts& parts)
{
    QString token;
    token.reserve(1 + parts.extraModifiers.size() + parts.bracketSuffix.size() + 3);
    token.append(parts.lane);
    token.append(sortedModifierText(parts.extraModifiers));
    if (parts.hasBreak) {
        token.append(QLatin1Char('b'));
    }
    if (parts.hasEx) {
        token.append(QLatin1Char('x'));
    }
    if (parts.hasHold) {
        token.append(QLatin1Char('h'));
    }
    token.append(parts.bracketSuffix);
    return token;
}

QString buildSlideToken(const SlideTokenParts& parts)
{
    QString token;
    token.append(parts.lane);
    token.append(sortedModifierText(parts.headExtraModifiers));
    if (parts.headBreak) {
        token.append(QLatin1Char('b'));
    }
    if (parts.headEx) {
        token.append(QLatin1Char('x'));
    }
    for (int i = 0; i < parts.segments.size(); ++i) {
        if (i > 0) {
            token.append(QLatin1Char('*'));
        }
        const SlideSegmentParts& seg = parts.segments.at(i);
        QString segText = seg.text;
        if (seg.segmentBreak) {
            const int firstBracket = segText.indexOf(QLatin1Char('['));
            if (firstBracket >= 0) {
                segText.insert(firstBracket, QLatin1Char('b'));
            } else {
                segText.append(QLatin1Char('b'));
            }
        }
        token.append(segText);
    }
    return token;
}

QString canonicalizeToken(const QString& token)
{
    const QString trimmed = token.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }

    TouchTokenParts touchParts;
    if (parseTouchTokenParts(trimmed, &touchParts) && touchParts.valid) {
        return buildTouchToken(touchParts);
    }

    NoteTokenParts noteParts;
    if (parseNoteTokenParts(trimmed, &noteParts) && noteParts.valid) {
        return buildNoteToken(noteParts);
    }

    SlideTokenParts slideParts;
    if (parseSlideTokenParts(trimmed, &slideParts) && slideParts.valid) {
        return buildSlideToken(slideParts);
    }

    return trimmed;
}

QString renderTokenForGrid(const QString& token, int gridBeats, bool reduceTo384Grid)
{
    const QString trimmed = token.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }

    TouchTokenParts touchParts;
    if (parseTouchTokenParts(trimmed, &touchParts) && touchParts.valid) {
        touchParts.bracketSuffix = normalizeSingleBracketSuffix(
            touchParts.bracketSuffix,
            gridBeats,
            reduceTo384Grid,
            DurationNormalizationOptions{true, false});
        return buildTouchToken(touchParts);
    }

    NoteTokenParts noteParts;
    if (parseNoteTokenParts(trimmed, &noteParts) && noteParts.valid) {
        noteParts.bracketSuffix = normalizeSingleBracketSuffix(
            noteParts.bracketSuffix,
            gridBeats,
            reduceTo384Grid,
            DurationNormalizationOptions{true, true});
        return buildNoteToken(noteParts);
    }

    SlideTokenParts slideParts;
    if (parseSlideTokenParts(trimmed, &slideParts) && slideParts.valid) {
        for (SlideSegmentParts& seg : slideParts.segments) {
            const int openBracket = seg.text.indexOf(QLatin1Char('['));
            if (openBracket >= 0) {
                const QString normalizedBracket = normalizeSingleBracketSuffix(
                    seg.text.mid(openBracket),
                    gridBeats,
                    reduceTo384Grid,
                    DurationNormalizationOptions{false, false});
                seg.text = seg.text.left(openBracket) + normalizedBracket;
            }
        }
        return buildSlideToken(slideParts);
    }

    return trimmed;
}

MomentGroups normalizedMomentGroups(const QVector<QStringList>& groups)
{
    MomentGroups normalized;
    normalized.reserve(groups.size());
    for (const QStringList& group : groups) {
        QStringList renderedTokens;
        renderedTokens.reserve(group.size());
        for (const QString& token : group) {
            if (!token.trimmed().isEmpty()) {
                renderedTokens.append(token.trimmed());
            }
        }
        if (!renderedTokens.isEmpty()) {
            normalized.append(renderedTokens);
        }
    }
    return normalized;
}

void appendMomentGroups(MomentGroups* target, const MomentGroups& extra)
{
    if (target == nullptr) {
        return;
    }
    for (const QStringList& group : extra) {
        if (!group.isEmpty()) {
            target->append(group);
        }
    }
}

QString buildMomentText(const MomentGroups& groups, int gridBeats, bool reduceTo384Grid)
{
    QStringList renderedGroups;
    renderedGroups.reserve(groups.size());
    for (const QStringList& group : groups) {
        QStringList renderedTokens;
        renderedTokens.reserve(group.size());
        for (const QString& token : group) {
            const QString renderedToken = renderTokenForGrid(token, gridBeats, reduceTo384Grid);
            if (!renderedToken.isEmpty()) {
                renderedTokens.append(renderedToken);
            }
        }
        if (!renderedTokens.isEmpty()) {
            renderedGroups.append(renderedTokens.join(QLatin1Char('/')));
        }
    }
    return renderedGroups.join(QLatin1Char('`'));
}
bool isTerminalMarkerText(QString text)
{
    text = text.trimmed();
    return text.compare(QStringLiteral("E"), Qt::CaseInsensitive) == 0;
}

bool lineTailIsTerminalMarker(const QString& line, int startIndex)
{
    if (startIndex < 0 || startIndex >= line.size()) {
        return false;
    }
    QString tail = line.mid(startIndex);
    const int commentIndex = tail.indexOf(QStringLiteral("||"));
    if (commentIndex >= 0) {
        tail = tail.left(commentIndex);
    }
    return isTerminalMarkerText(tail);
}

bool textHasTerminalMarker(const QString& text)
{
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) {
            line.chop(1);
        }
        for (int index = 0; index < line.size(); ++index) {
            const QChar ch = line.at(index);
            if ((ch == QLatin1Char('E') || ch == QLatin1Char('e'))
                && lineTailIsTerminalMarker(line, index)) {
                return true;
            }
        }
    }
    return false;
}

Rational measureLengthWhole(int meterNumerator, int meterDenominator)
{
    return Rational(qMax(1, meterNumerator), qMax(1, meterDenominator));
}

Rational normalizeMeasurePhaseWhole(const Rational& phaseWhole, int meterNumerator, int meterDenominator,
                                    int* remainingExtraMeasures = nullptr)
{
    const Rational measureLength = measureLengthWhole(meterNumerator, meterDenominator);
    if (phaseWhole.numerator >= 0 && phaseWhole < measureLength) return phaseWhole;
    // A selection prefix only needs its phase, even when a comma crosses
    // thousands of tiny measures. Compute the remainder on a common grid.
    const qint64 common = std::gcd(phaseWhole.denominator, measureLength.denominator);
    const qint64 phase = checkedProduct(phaseWhole.numerator, measureLength.denominator / common);
    const qint64 length = checkedProduct(measureLength.numerator, phaseWhole.denominator / common);
    if (remainingExtraMeasures && phase >= length) {
        const qint64 count = phase / length;
        if (count > miacode::simai::kMaxMeasureLinesPerStep || count - 1 > *remainingExtraMeasures)
            rejectMeterRange();
        *remainingExtraMeasures -= static_cast<int>(count - 1);
    }
    const qint64 remainder = phase % length;
    return Rational(remainder < 0 ? remainder + length : remainder,
                    checkedProduct(phaseWhole.denominator, measureLength.denominator / common));
}

void appendBoundaryItems(QStringList* lines, const QVector<BoundaryItem>& items)
{
    if (lines == nullptr) {
        return;
    }
    for (int index = 0; index < items.size();) {
        const BoundaryItem& item = items.at(index);
        if (item.kind == BoundaryItemKind::Bpm || item.kind == BoundaryItemKind::TimeSignature) {
            QString bpmText;
            QString timeSignatureText;
            int consumed = 1;
            if (item.kind == BoundaryItemKind::Bpm) {
                bpmText = item.text;
            } else {
                timeSignatureText = item.text;
            }
            if (index + 1 < items.size()) {
                const BoundaryItem& next = items.at(index + 1);
                if ((item.kind == BoundaryItemKind::Bpm && next.kind == BoundaryItemKind::TimeSignature)
                    || (item.kind == BoundaryItemKind::TimeSignature && next.kind == BoundaryItemKind::Bpm)) {
                    if (next.kind == BoundaryItemKind::Bpm) {
                        bpmText = next.text;
                    } else {
                        timeSignatureText = next.text;
                    }
                    consumed = 2;
                }
            }
            if (!bpmText.isEmpty() && !timeSignatureText.isEmpty()) {
                lines->append(QStringLiteral("%1 %2").arg(bpmText, timeSignatureText));
            } else if (!bpmText.isEmpty()) {
                lines->append(bpmText);
            } else if (!timeSignatureText.isEmpty()) {
                lines->append(timeSignatureText);
            }
            index += consumed;
            continue;
        }
        lines->append(item.text);
        ++index;
    }
}

bool snapRangeFitsBeats(const QVector<Rational>& momentPositions, int beats)
{
    for (const Rational& position : momentPositions) {
        const qint64 units = scaleRationalRounded(position, beats);
        if (scaledSnapError(position, units, beats) > kSnapToleranceWhole) {
            return false;
        }
    }
    return true;
}

// Note positions always snap to the 384 grid here; `reduceDurations` decides
// whether hold/slide durations are approximated as well (only with 1/384
// alignment, see normalizePlainDurationSignature).
QString renderMeasureLineApproximate(const RenderMeasure& measure, bool reduceDurations)
{
    const int measureGridLength = qMax(1, qRound(toDouble(measure.lengthWhole) * 384.0));
    const int startPhaseGrid = qMax(0, qRound(toDouble(measure.startPhaseWhole) * 384.0));
    const int endPhaseGrid = startPhaseGrid + measureGridLength;
    const int beatGrid = measure.meterDenominator > 0
        ? qMax(1, qRound(384.0 / static_cast<double>(measure.meterDenominator)))
        : 0;

    QVector<int> momentAbsoluteGrids;
    momentAbsoluteGrids.reserve(measure.moments.size());
    for (const MeasureMoment& moment : measure.moments) {
        const int grid = startPhaseGrid + qRound(toDouble(moment.positionWhole) * 384.0);
        if (grid < startPhaseGrid || grid >= endPhaseGrid) {
            throw NormalizationFailure{QStringLiteral(
                "A note would fall outside its measure on the 1/384 grid. Try exact timing instead.")};
        }
        momentAbsoluteGrids.append(grid);
    }

    QString line;
    int lastSegmentBeats = 0;
    int nextMoment = 0;
    int segmentStartGrid = startPhaseGrid;
    while (segmentStartGrid < endPhaseGrid) {
        int segmentEndGrid = endPhaseGrid;
        if (beatGrid > 0) {
            const int nextBeatIndex = (segmentStartGrid / beatGrid) + 1;
            segmentEndGrid = qMin(endPhaseGrid, nextBeatIndex * beatGrid);
        }
        const int segmentLengthGrid = qMax(1, segmentEndGrid - segmentStartGrid);

        // Moments are emitted in time order. Walk each once instead of
        // rescanning and reserving the entire measure at every beat.
        const int firstMoment = nextMoment;
        while (nextMoment < momentAbsoluteGrids.size() && momentAbsoluteGrids.at(nextMoment) < segmentEndGrid)
            ++nextMoment;

        // Pick segment subdivision as LCM of each moment's snap q (q = largest
        // divisor of 384 with q <= 4y, applied per-moment using snapXOverY).
        // Empty segments bump to 16 (default visual grid). After LCM we align
        // with the meter denominator so beats split evenly into integer slot
        // counts.
        int beats;
        {
            qint64 segmentQ = 0;
            for (int momentIndex = firstMoment; momentIndex < nextMoment; ++momentIndex) {
                const MeasureMoment& m = measure.moments.at(momentIndex);
                // Only q is used here. For a denominator above 384 it is
                // always 384, including when the fraction no longer fits int.
                const int q = m.positionWhole.denominator > kSnap384Modulus
                    ? kSnap384Modulus
                    : snapXOverY(0, static_cast<int>(m.positionWhole.denominator)).q;
                segmentQ = (segmentQ == 0) ? q : safeLcm(segmentQ, q);
                if (segmentQ <= 0 || segmentQ > kSnap384Modulus) {
                    segmentQ = kSnap384Modulus;
                    break;
                }
            }
            if (segmentQ == 0) {
                segmentQ = 1;
            }
            // Bump pure power-of-two subdivisions <= 16 up to 16 so an empty
            // beat in a 4/4 chart still emits {16}, not {1}. The policy layer
            // raises this per segment when the segment length needs a finer
            // exact 384-grid expression.
            if (segmentQ <= 16 && (16 % segmentQ) == 0) {
                segmentQ = 16;
            }
            // Align with the meter denominator so segmentLengthGrid * segmentQ
            // is a multiple of 384 (i.e., integer slot count per segment).
            if (measure.meterDenominator > 0) {
                const qint64 aligned = safeLcm(segmentQ, measure.meterDenominator);
                if (aligned > 0 && aligned <= kSnap384Modulus
                    && (kSnap384Modulus % aligned) == 0) {
                    segmentQ = aligned;
                } else {
                    segmentQ = kSnap384Modulus;
                }
            }
            segmentQ = segment_policy::approximateSegmentSubdivision(
                static_cast<int>(segmentQ),
                toPolicyRational(Rational(segmentLengthGrid, 384)),
                kMaximumSnapSubdivisionBeats);
            beats = static_cast<int>(segmentQ);
        }

        qint64 slotCount64 = 0;
        if (!scaleRationalExact(Rational(segmentLengthGrid, 384), beats, &slotCount64) || slotCount64 <= 0) {
            beats = kMaximumSnapSubdivisionBeats;
            scaleRationalExact(Rational(segmentLengthGrid, 384), beats, &slotCount64);
        }
        const int slotCount = qMax(1, static_cast<int>(qMin<qint64>(slotCount64, std::numeric_limits<int>::max())));
        QVector<MomentGroups> slotGroups(slotCount);
        for (int momentIndex = firstMoment; momentIndex < nextMoment; ++momentIndex) {
            const Rational localPosition(momentAbsoluteGrids.at(momentIndex) - segmentStartGrid, 384);
            const qint64 scaled = scaleRationalRounded(localPosition, beats);
            const int slotIndex = qBound(0, slotCount - 1, static_cast<int>(scaled));
            appendMomentGroups(&slotGroups[slotIndex], measure.moments.at(momentIndex).groups);
        }

        if (line.isEmpty() || beats != lastSegmentBeats) {
            line.append(QStringLiteral("{%1}").arg(beats));
            lastSegmentBeats = beats;
        }
        for (const MomentGroups& slotGroup : slotGroups) {
            line.append(buildMomentText(slotGroup, beats, reduceDurations));
            line.append(QLatin1Char(','));
        }
        if (segmentEndGrid < endPhaseGrid && beatGrid > 0 && (segmentEndGrid % beatGrid) == 0) {
            line.append(QLatin1Char(' '));
        }
        segmentStartGrid = segmentEndGrid;
    }

    return line.trimmed();
}

QVector<Rational> beatBoundaryPositions(const RenderMeasure& measure)
{
    QVector<Rational> boundaries;
    const Rational beatLength(1, qMax(1, measure.meterDenominator));
    const Rational absoluteStart = measure.startPhaseWhole;
    const Rational absoluteEnd = measure.startPhaseWhole + measure.lengthWhole;

    const qint64 beatIndex = checkedProduct(absoluteStart.numerator, beatLength.denominator)
        / absoluteStart.denominator;
    Rational candidate(beatIndex + 1, beatLength.denominator);
    while (candidate < absoluteEnd) {
        boundaries.append(candidate - absoluteStart);
        candidate = candidate + beatLength;
    }
    return boundaries;
}

auto firstMomentAtOrAfter(const RenderMeasure& measure, const Rational& start)
{
    return std::lower_bound(measure.moments.cbegin(), measure.moments.cend(), start,
        [](const MeasureMoment& moment, const Rational& position) {
            return moment.positionWhole < position;
        });
}

// Candidates share a start and have increasing ends. Only the positions of
// newly covered notes contribute to the running LCM. Each candidate's length
// is independent, so never carry its denominator over to the next candidate.
struct ExactRangeScan {
    const RenderMeasure& measure;
    Rational start;
    QVector<MeasureMoment>::const_iterator next = firstMomentAtOrAfter(measure, start);
    qint64 momentGrid = 1;
    bool hasMoment = false;

    int extendTo(const Rational& end)
    {
        while (next != measure.moments.cend() && next->positionWhole < end) {
            momentGrid = safeLcm(momentGrid, (next->positionWhole - start).denominator);
            if (momentGrid <= 0 || momentGrid > kMaximumExactSubdivisionBeats) {
                tExactSubdivisionExceeded = true;
                return 0;
            }
            ++next;
            hasMoment = true;
        }
        const qint64 beats = safeLcm(momentGrid, (end - start).denominator);
        if (beats <= 0 || (hasMoment && beats > kMaximumExactSubdivisionBeats)) {
            tExactSubdivisionExceeded = true;
            return 0;
        }
        if (beats > std::numeric_limits<int>::max()) rejectTimingRange();
        return static_cast<int>(beats);
    }
};

bool allExactCandidatesFit(const RenderMeasure& measure)
{
    qint64 grid = safeLcm(measure.meterDenominator, measure.startPhaseWhole.denominator);
    if (grid <= 0 || grid > kMaximumExactSubdivisionBeats) return false;
    grid = safeLcm(grid, measure.lengthWhole.denominator);
    if (grid <= 0 || grid > kMaximumExactSubdivisionBeats) return false;
    for (const auto& moment : measure.moments) {
        grid = safeLcm(grid, moment.positionWhole.denominator);
        if (grid <= 0 || grid > kMaximumExactSubdivisionBeats) return false;
    }
    return true;
}

QString renderExactChunk(
    const RenderMeasure& measure,
    const Rational& start,
    const Rational& end,
    int beats)
{
    if (beats > kMaximumExactSubdivisionBeats) {
        tExactSubdivisionExceeded = true;
        return QString();
    }
    qint64 slotCount64 = 0;
    const Rational chunkLength = end - start;
    if (!scaleRationalExact(chunkLength, beats, &slotCount64) || slotCount64 <= 0) {
        return QString();
    }

    // A legal subdivision can still expand a very long measure into
    // hundreds of millions of temporary slot vectors.
    if (slotCount64 > miacode::simai::kMaxMeasureLinesPerStep + measure.moments.size())
        rejectMeterRange();
    const int slotCount = static_cast<int>(slotCount64);
    QVector<MomentGroups> slotGroups(slotCount);
    for (auto it = firstMomentAtOrAfter(measure, start);
         it != measure.moments.cend() && it->positionWhole < end; ++it) {
        const MeasureMoment& moment = *it;
        qint64 scaled = 0;
        if (!scaleRationalExact(moment.positionWhole - start, beats, &scaled)) {
            continue;
        }
        const int slotIndex = qBound(0, slotCount - 1, static_cast<int>(scaled));
        appendMomentGroups(&slotGroups[slotIndex], moment.groups);
    }

    QString text = QStringLiteral("{%1}").arg(beats);
    for (const MomentGroups& slotGroup : slotGroups) {
        text.append(buildMomentText(slotGroup, beats, false));
        text.append(QLatin1Char(','));
    }
    return text;
}

segment_policy::SpecialSegmentInput policyInputForSegment(
    const RenderMeasure& measure,
    const ExplicitSubdivisionSegment& segment)
{
    return segment_policy::SpecialSegmentInput{
        segment.beats,
        toPolicyRational(measure.startPhaseWhole + segment.startWhole, 2 * measure.meterDenominator),
        toPolicyRational(measure.startPhaseWhole + segment.endWhole, 2 * measure.meterDenominator),
        segment.consumedComma};
}

bool specialSegmentForcesReset(
    const RenderMeasure& measure,
    const ExplicitSubdivisionSegment& segment)
{
    return segment_policy::specialSegmentForcesReset(
        policyInputForSegment(measure, segment),
        measure.meterDenominator);
}

QString renderExactRangeAsSingleChunk(
    const RenderMeasure& measure,
    const Rational& start,
    const Rational& end)
{
    if (end <= start) {
        return QString();
    }
    const int beats = ExactRangeScan{measure, start}.extendTo(end);
    if (beats <= 0) {
        return QString();
    }
    return renderExactChunk(measure, start, end, beats);
}

QString renderMeasureLineExactWithForcedSegments(const RenderMeasure& measure)
{
    QVector<ExplicitSubdivisionSegment> forcedSegments;
    for (const ExplicitSubdivisionSegment& segment : measure.explicitSegments) {
        if (segment.consumedComma && specialSegmentForcesReset(measure, segment)) {
            forcedSegments.append(segment);
        }
    }
    std::sort(
        forcedSegments.begin(),
        forcedSegments.end(),
        [](const ExplicitSubdivisionSegment& left, const ExplicitSubdivisionSegment& right) {
            return left.startWhole < right.startWhole;
        });

    QStringList lines;
    Rational cursor(0, 1);
    const auto appendLine = [&](const QString& text) {
        if (!text.trimmed().isEmpty()) {
            lines.append(text.trimmed());
        }
    };

    for (const ExplicitSubdivisionSegment& segment : forcedSegments) {
        if (segment.endWhole <= cursor || segment.startWhole >= measure.lengthWhole) {
            continue;
        }
        const Rational segmentStart = qMax(cursor, segment.startWhole);
        const Rational segmentEnd = qMin(measure.lengthWhole, segment.endWhole);
        appendLine(renderExactRangeAsSingleChunk(measure, cursor, segmentStart));

        QString segmentText = renderExactChunk(measure, segmentStart, segmentEnd, qMax(1, segment.beats));
        if (segmentText.isEmpty()) {
            segmentText = renderExactRangeAsSingleChunk(measure, segmentStart, segmentEnd);
        }
        appendLine(segmentText);
        cursor = segmentEnd;
    }
    appendLine(renderExactRangeAsSingleChunk(measure, cursor, measure.lengthWhole));

    return lines.join(QLatin1Char('\n')).trimmed();
}

QString renderMeasureLineExact(const RenderMeasure& measure)
{
    for (const ExplicitSubdivisionSegment& segment : measure.explicitSegments) {
        if (segment.consumedComma && specialSegmentForcesReset(measure, segment)) {
            return renderMeasureLineExactWithForcedSegments(measure);
        }
    }

    QString line;
    int lastBeats = 0;
    Rational cursor(0, 1);
    const QVector<Rational> boundaries = beatBoundaryPositions(measure);
    int boundaryIndex = 0;
    const bool allFit = allExactCandidatesFit(measure);
    QBitArray validatedPhases(allFit ? 0 : measure.meterDenominator);

    while (cursor < measure.lengthWhole) {
        Rational chosenEnd = measure.lengthWhole;
        bool chosenEndsAtBeatBoundary = false;
        int chosenBeats = 0;

        // Preserve rejection of oversized later candidates. A start advanced
        // by a whole unit has identical relative denominators for the remaining
        // notes and endpoints, so a previously checked beat phase is also safe.
        bool canStopEarly = allFit;
        if (!allFit && boundaryIndex > 0) {
            const int phase = boundaryIndex % measure.meterDenominator;
            canStopEarly = validatedPhases.testBit(phase);
            validatedPhases.setBit(phase);
        }
        ExactRangeScan scan{measure, cursor};
        int minimalBeats = std::numeric_limits<int>::max();
        for (int index = boundaryIndex; index <= boundaries.size(); ++index) {
            const bool atBeat = index < boundaries.size();
            const Rational& end = atBeat ? boundaries.at(index) : measure.lengthWhole;
            const int candidateBeats = scan.extendTo(end);
            if (candidateBeats <= 0) return QString();
            if (candidateBeats < minimalBeats) {
                minimalBeats = candidateBeats;
                chosenEnd = end;
                chosenEndsAtBeatBoundary = atBeat;
                chosenBeats = candidateBeats;
            }
            // All later candidates include at least this same note grid.
            // A tie keeps the first endpoint, exactly as in the full search.
            if (canStopEarly && scan.momentGrid >= minimalBeats) break;
        }

        if (chosenBeats <= 0) {
            break;
        }

        const QString chunkText = renderExactChunk(measure, cursor, chosenEnd, chosenBeats);
        if (chunkText.isEmpty()) {
            break;
        }
        if (line.isEmpty() || chosenBeats != lastBeats) {
            line.append(chunkText);
        } else {
            line.append(chunkText.mid(chunkText.indexOf(QLatin1Char('}')) + 1));
        }
        lastBeats = chosenBeats;

        if (chosenEndsAtBeatBoundary && chosenEnd < measure.lengthWhole) {
            line.append(QLatin1Char(' '));
        }

        cursor = chosenEnd;
        while (boundaryIndex < boundaries.size() && boundaries.at(boundaryIndex) <= cursor) {
            ++boundaryIndex;
        }
    }

    return line.trimmed();
}

bool measureRequiresExactRendering(const RenderMeasure& measure)
{
    if (!segment_policy::rationalFits384Grid(toPolicyRational(measure.startPhaseWhole))
        || !segment_policy::rationalFits384Grid(toPolicyRational(measure.lengthWhole))) {
        return true;
    }

    for (const ExplicitSubdivisionSegment& segment : measure.explicitSegments) {
        if (segment.consumedComma && !segment_policy::subdivisionFits384Grid(segment.beats)) {
            return true;
        }
    }

    for (const Rational& boundary : beatBoundaryPositions(measure)) {
        if (!segment_policy::rationalFits384Grid(toPolicyRational(boundary))) {
            return true;
        }
    }

    for (const MeasureMoment& moment : measure.moments) {
        if (!segment_policy::rationalFits384Grid(toPolicyRational(moment.positionWhole))) {
            return true;
        }
    }

    return false;
}

QString renderMeasureLine(const RenderMeasure& measure, const ChartNormalizationOptions& options)
{
    // All renderers emit half-open intervals. A fragment ending at a note
    // instead of its comma otherwise reports success but loses that note.
    if (!measure.moments.isEmpty() && measure.moments.constLast().positionWhole >= measure.lengthWhole) {
        throw NormalizationFailure{QStringLiteral(
            "The last note has no slot. Include the comma after it before normalizing.")};
    }
    if (options.syntax == ChartNormalizationSyntax::CompactSingleLine) {
        // Compact-single-line syntax keeps one subdivision header per line whenever the
        // complete measure can be represented by one exact grid.  This is
        // the compact form of the same timing model; it does not change any
        // note positions.
        const int beats = ExactRangeScan{measure, Rational()}.extendTo(measure.lengthWhole);
        if (beats > 0) {
            const int compactBeats = beats == 2 ? 4 : beats;
            const QString compact = renderExactChunk(measure, Rational(), measure.lengthWhole, compactBeats);
            if (!compact.isEmpty()) {
                return compact;
            }
        }

        // Mixed explicit subdivisions still use the existing safe renderer,
        // but compact-single-line output removes visual beat separators and spaces.
        QString compact = options.reduceTo384Grid
            ? renderMeasureLineApproximate(measure, true)
            : renderMeasureLine(measure, ChartNormalizationOptions{
                options.startAtNewMeasure,
                options.reduceTo384Grid,
                options.splitEveryFourMeasures,
                ChartNormalizationSyntax::SegmentPreserving,
                options.sectionMeasureCount});
        compact.remove(QLatin1Char(' '));
        return compact;
    }
    // reduce=false uses exact rendering only when a measure carries timing
    // information that cannot be represented by the normal 384-grid path.
    if (!options.reduceTo384Grid && measureRequiresExactRendering(measure)) {
        return renderMeasureLineExact(measure);
    }
    return renderMeasureLineApproximate(measure, options.reduceTo384Grid);
}

QString summarizeValidationError(const SimaiValidationReport& report)
{
    if (!report.issues.isEmpty()) {
        const SimaiValidationIssue& issue = report.issues.constFirst();
        return issue.displayMessage.isEmpty() ? issue.rawMessage : issue.displayMessage;
    }
    return QStringLiteral("Fix syntax errors before normalizing this chart.");
}

NormalizationSeed seedFromTimingMetadata(const miacode::simai::SimaiTimingMetadata& timingMetadata)
{
    if (!timingMetadata.wholeTimeSignatureValid && !timingMetadata.wholeTimeSignatureText.isEmpty()) {
        bool exceedsLimit = false;
        miacode::simai::parseTimeSignatureText(
            timingMetadata.wholeTimeSignatureText, nullptr, nullptr, nullptr, &exceedsLimit);
        if (exceedsLimit) rejectMeterRange();
    }
    NormalizationSeed seed;
    seed.meterNumerator = timingMetadata.wholeTimeSignatureValid
        ? timingMetadata.wholeTimeSignatureNumerator
        : miacode::simai::kDefaultWholeTimeSignatureNumerator;
    seed.meterDenominator = timingMetadata.wholeTimeSignatureValid
        ? timingMetadata.wholeTimeSignatureDenominator
        : miacode::simai::kDefaultWholeTimeSignatureDenominator;
    if (seed.meterNumerator <= 0 || seed.meterNumerator > miacode::simai::kMaxTimeSignatureComponent
        || seed.meterDenominator <= 0 || seed.meterDenominator > miacode::simai::kMaxTimeSignatureComponent) {
        rejectMeterRange();
    }
    return seed;
}

bool parseNormalizationMeter(const QString& line, int index, int* numerator, int* denominator, QString* text)
{
    bool exceedsLimit = false;
    const bool parsed = miacode::simai::parseInlineTimeSignatureComment(
        line, index, numerator, denominator, text, &exceedsLimit);
    if (exceedsLimit) rejectMeterRange();
    return parsed;
}

NormalizationSeed scanNormalizationSeed(
    const QString& prefix,
    const miacode::simai::SimaiTimingMetadata& timingMetadata)
{
    NormalizationSeed seed = seedFromTimingMetadata(timingMetadata);
    Rational currentPhase;

    const auto advanceByComma = [&]() {
        currentPhase = normalizeMeasurePhaseWhole(
            currentPhase + Rational(1, qMax(1, seed.currentBeats)),
            seed.meterNumerator, seed.meterDenominator, &seed.remainingExtraMeasures);
    };

    const QStringList lines = prefix.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) {
            line.chop(1);
        }
        if (isTerminalMarkerText(line)) {
            break;
        }

        for (int index = 0; index < line.size(); ++index) {
            const QChar ch = line.at(index);
            if (ch == QLatin1Char('|') && index + 1 < line.size() && line.at(index + 1) == QLatin1Char('|')) {
                int numerator = 0;
                int denominator = 0;
                if (parseNormalizationMeter(
                        line,
                        index,
                        &numerator,
                        &denominator,
                        nullptr)) {
                    seed.meterNumerator = qMax(1, numerator);
                    seed.meterDenominator = qMax(1, denominator);
                    currentPhase = Rational();
                }
                break;
            }
            if (ch.isSpace() || ch == QLatin1Char('/')) {
                continue;
            }
            if (ch == QLatin1Char('(')) {
                const int close = line.indexOf(QLatin1Char(')'), index + 1);
                if (close < 0) {
                    break;
                }
                bool bpmOk = false;
                const double parsedBpm = line.mid(index + 1, close - index - 1).trimmed().toDouble(&bpmOk);
                if (bpmOk) {
                    seed.currentBpm = parsedBpm;
                    // A (bpm) directive restarts the measure phase, matching the
                    // parser + fragment renderer, so selection-mode seeds the right
                    // start phase (变BPM 一律重启小节相位).
                    currentPhase = Rational();
                }
                index = close;
                continue;
            }
            if (ch == QLatin1Char('{')) {
                const int close = line.indexOf(QLatin1Char('}'), index + 1);
                if (close < 0) {
                    break;
                }
                bool beatsOk = false;
                const int parsedBeats = line.mid(index + 1, close - index - 1).trimmed().toInt(&beatsOk);
                if (beatsOk && parsedBeats > 0) {
                    seed.currentBeats = parsedBeats;
                }
                index = close;
                continue;
            }
            if (ch == QLatin1Char('<') && line.mid(index, 4) == QStringLiteral("<HS*")) {
                const int close = line.indexOf(QLatin1Char('>'), index + 4);
                if (close < 0) {
                    break;
                }
                index = close;
                continue;
            }
            if (ch == QLatin1Char('`')) {
                continue;
            }
            if (ch == QLatin1Char(',')) {
                advanceByComma();
                continue;
            }
            if ((ch == QLatin1Char('E') || ch == QLatin1Char('e'))
                && lineTailIsTerminalMarker(line, index)) {
                break;
            }
        }
    }

    seed.startPhaseWhole = normalizeMeasurePhaseWhole(
        currentPhase,
        seed.meterNumerator,
        seed.meterDenominator);
    return seed;
}

}  // namespace

ChartNormalizationResult normalizeChartFragment(
    const QString& input,
    const miacode::simai::SimaiTimingMetadata& timingMetadata,
    const NormalizationSeed& seed,
    const ChartNormalizationOptions& options,
    bool appendTerminalMarker,
    bool injectLeadingTimeSignature,
    bool appendTrailingBeatsMarker = true)
{
    ChartNormalizationResult result;
    tExactSubdivisionExceeded = false;

    const SimaiValidationReport report = SimaiParser::buildValidationReport(
        input,
        SimaiValidationLocale::English,
        timingMetadata);
    if (report.errorCount > 0) {
        result.errorMessage = summarizeValidationError(report);
        return result;
    }

    QVector<RenderMeasure> renderedMeasures;
    MeasureBuilder currentMeasure;
    currentMeasure.meterNumerator = seed.meterNumerator;
    currentMeasure.meterDenominator = seed.meterDenominator;
    currentMeasure.startPhaseWhole = options.startAtNewMeasure
        ? Rational()
        : seed.startPhaseWhole;
    if (injectLeadingTimeSignature) {
        currentMeasure.leadingItems.append(BoundaryItem{
            BoundaryItemKind::TimeSignature,
            QStringLiteral("|| %1").arg(normalizeTimeSignatureText(seed.meterNumerator, seed.meterDenominator))});
    }

    Rational currentPositionWhole;
    int currentBeats = qMax(1, seed.currentBeats);
    int remainingExtraMeasures = seed.remainingExtraMeasures;
    ActiveSubdivisionSegment activeSegment;
    double currentBpm = seed.currentBpm;
    QString token;
    QStringList currentGroupTokens;
    QVector<QStringList> currentGroups;

    const auto flushToken = [&]() {
        if (token.isEmpty()) {
            return;
        }
        const QString canonicalToken = canonicalizeToken(token);
        if (!canonicalToken.isEmpty()) {
            currentGroupTokens.append(canonicalToken);
        }
        token.clear();
    };
    const auto finalizeGroup = [&]() {
        if (!currentGroupTokens.isEmpty()) {
            currentGroups.append(currentGroupTokens);
            currentGroupTokens.clear();
        }
    };
    const auto flushMoment = [&]() {
        flushToken();
        finalizeGroup();
        const MomentGroups groups = normalizedMomentGroups(currentGroups);
        if (!groups.isEmpty()) {
            MeasureMoment moment;
            moment.positionWhole = currentPositionWhole;
            moment.groups = groups;
            currentMeasure.moments.append(moment);
        }
        currentGroups.clear();
    };
    const auto recordActiveSegmentFragment = [&](const Rational& endWhole, bool endedByControlBoundary) {
        if (!activeSegment.active || endWhole <= activeSegment.startWhole) {
            return;
        }
        ExplicitSubdivisionSegment segment;
        segment.beats = qMax(1, activeSegment.beats);
        segment.startWhole = activeSegment.startWhole;
        segment.endWhole = endWhole;
        segment.consumedComma = activeSegment.consumedComma;
        segment.endedByControlBoundary = endedByControlBoundary;
        currentMeasure.explicitSegments.append(segment);
    };
    const auto closeActiveSegmentAt = [&](const Rational& endWhole, bool endedByControlBoundary) {
        recordActiveSegmentFragment(endWhole, endedByControlBoundary);
        activeSegment = ActiveSubdivisionSegment();
    };
    const auto startExplicitSegment = [&](int beats) {
        closeActiveSegmentAt(currentPositionWhole, true);
        activeSegment.beats = qMax(1, beats);
        activeSegment.startWhole = currentPositionWhole;
        activeSegment.consumedComma = false;
        activeSegment.active = true;
    };
    const auto appendRenderedMeasure = [&](const Rational& lengthWhole) {
        if (lengthWhole.isZero()
            && currentMeasure.leadingItems.isEmpty()
            && currentMeasure.moments.isEmpty()) {
            return;
        }
        RenderMeasure stored;
        stored.meterNumerator = currentMeasure.meterNumerator;
        stored.meterDenominator = currentMeasure.meterDenominator;
        stored.startPhaseWhole = currentMeasure.startPhaseWhole;
        stored.lengthWhole = lengthWhole;
        stored.leadingItems = currentMeasure.leadingItems;
        stored.moments = currentMeasure.moments;
        stored.explicitSegments = currentMeasure.explicitSegments;
        renderedMeasures.append(stored);
    };
    const auto beginFreshMeasure = [&](int meterNumerator, int meterDenominator, const Rational& startPhaseWhole = Rational()) {
        currentMeasure = MeasureBuilder();
        currentMeasure.meterNumerator = qMax(1, meterNumerator);
        currentMeasure.meterDenominator = qMax(1, meterDenominator);
        currentMeasure.startPhaseWhole = normalizeMeasurePhaseWhole(
            startPhaseWhole,
            currentMeasure.meterNumerator,
            currentMeasure.meterDenominator);
        currentPositionWhole = Rational();
    };
    const auto currentRemainingMeasureLength = [&]() {
        return measureLengthWhole(currentMeasure.meterNumerator, currentMeasure.meterDenominator)
            - currentMeasure.startPhaseWhole;
    };
    const auto restartMeasureAtCurrentPosition = [&](const BoundaryItem& item, int nextMeterNumerator, int nextMeterDenominator) {
        flushMoment();
        closeActiveSegmentAt(currentPositionWhole, true);
        if (!currentMeasure.moments.isEmpty() || !currentPositionWhole.isZero()) {
            appendRenderedMeasure(currentPositionWhole);
            beginFreshMeasure(nextMeterNumerator, nextMeterDenominator);
        } else {
            currentMeasure.meterNumerator = qMax(1, nextMeterNumerator);
            currentMeasure.meterDenominator = qMax(1, nextMeterDenominator);
            currentMeasure.startPhaseWhole = Rational();
        }
        currentMeasure.leadingItems.append(item);
    };
    const auto splitMeasureAtCurrentPosition = [&](const BoundaryItem& item) {
        flushMoment();
        closeActiveSegmentAt(currentPositionWhole, true);
        if (!currentMeasure.moments.isEmpty() || !currentPositionWhole.isZero()) {
            const int carryMeterNumerator = currentMeasure.meterNumerator;
            const int carryMeterDenominator = currentMeasure.meterDenominator;
            const Rational nextStartPhase = currentMeasure.startPhaseWhole + currentPositionWhole;
            appendRenderedMeasure(currentPositionWhole);
            beginFreshMeasure(carryMeterNumerator, carryMeterDenominator, nextStartPhase);
        }
        currentMeasure.leadingItems.append(item);
    };
    const auto advanceByComma = [&]() {
        flushMoment();
        if (activeSegment.active) {
            activeSegment.consumedComma = true;
        }
        currentPositionWhole = currentPositionWhole + Rational(1, qMax(1, currentBeats));
        int crossed = 0;
        while (currentPositionWhole >= currentRemainingMeasureLength()) {
            if (++crossed > miacode::simai::kMaxMeasureLinesPerStep
                || (crossed > 1 && --remainingExtraMeasures < 0)) {
                rejectMeterRange();
            }
            const int carryMeterNumerator = currentMeasure.meterNumerator;
            const int carryMeterDenominator = currentMeasure.meterDenominator;
            const Rational completedLength = currentRemainingMeasureLength();
            const Rational overflow = currentPositionWhole - completedLength;
            recordActiveSegmentFragment(completedLength, false);
            appendRenderedMeasure(completedLength);
            beginFreshMeasure(carryMeterNumerator, carryMeterDenominator);
            currentPositionWhole = overflow;
            if (activeSegment.active) {
                activeSegment.startWhole = Rational();
                activeSegment.consumedComma = !overflow.isZero();
            }
        }
    };

    const QStringList lines = input.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) {
            line.chop(1);
        }
        if (isTerminalMarkerText(line)) {
            finalizeGroup();
            closeActiveSegmentAt(currentPositionWhole, true);
            continue;
        }

        bool terminatedByComment = false;
        for (int index = 0; index < line.size(); ++index) {
            const QChar ch = line.at(index);

            if (ch == QLatin1Char('|') && index + 1 < line.size() && line.at(index + 1) == QLatin1Char('|')) {
                flushToken();
                finalizeGroup();
                int numerator = 0;
                int denominator = 0;
                QString normalizedText;
                if (parseNormalizationMeter(
                        line,
                        index,
                        &numerator,
                        &denominator,
                        &normalizedText)) {
                    restartMeasureAtCurrentPosition(
                        BoundaryItem{BoundaryItemKind::TimeSignature, QStringLiteral("|| %1").arg(normalizedText)},
                        numerator,
                        denominator);
                } else {
                    splitMeasureAtCurrentPosition(
                        BoundaryItem{BoundaryItemKind::StandaloneText, line.mid(index).trimmed()});
                }
                terminatedByComment = true;
                break;
            }

            if (ch.isSpace()) {
                flushToken();
                continue;
            }

            if (ch == QLatin1Char('(')) {
                flushToken();
                finalizeGroup();
                const int close = line.indexOf(QLatin1Char(')'), index + 1);
                if (close < 0) {
                    break;
                }
                const QString bpmText = line.mid(index + 1, close - index - 1).trimmed();
                bool bpmOk = false;
                const double parsedBpm = bpmText.toDouble(&bpmOk);
                if (bpmOk) {
                    // Any (bpm) directive restarts the measure, even when the value
                    // is unchanged (变BPM 一律重启小节相位). Kept in lockstep with the
                    // parser + miacode::timeline::model::Model.
                    restartMeasureAtCurrentPosition(
                        BoundaryItem{BoundaryItemKind::Bpm, QStringLiteral("(%1)").arg(bpmText)},
                        currentMeasure.meterNumerator,
                        currentMeasure.meterDenominator);
                    currentBpm = parsedBpm;
                }
                index = close;
                continue;
            }

            if (ch == QLatin1Char('{')) {
                flushToken();
                finalizeGroup();
                const int close = line.indexOf(QLatin1Char('}'), index + 1);
                if (close < 0) {
                    break;
                }
                bool beatsOk = false;
                const int parsedBeats = line.mid(index + 1, close - index - 1).trimmed().toInt(&beatsOk);
                if (beatsOk && parsedBeats > 0) {
                    currentBeats = parsedBeats;
                    startExplicitSegment(parsedBeats);
                }
                index = close;
                continue;
            }

            if (ch == QLatin1Char('<') && line.mid(index, 4) == QStringLiteral("<HS*")) {
                flushToken();
                finalizeGroup();
                const int close = line.indexOf(QLatin1Char('>'), index + 4);
                if (close < 0) {
                    break;
                }
                // An HS change applies from the next note on, so a directive in
                // the middle of a measure splits it there. Emitting it after
                // the measure line would hand the following notes the old HS.
                splitMeasureAtCurrentPosition(BoundaryItem{
                    BoundaryItemKind::StandaloneText,
                    line.mid(index, close - index + 1).trimmed()});
                index = close;
                continue;
            }

            if (ch == QLatin1Char('/')) {
                flushToken();
                continue;
            }

            if (ch == QLatin1Char('`')) {
                flushToken();
                finalizeGroup();
                continue;
            }

            if (ch == QLatin1Char(',')) {
                advanceByComma();
                continue;
            }

            if (token.isEmpty()
                && (ch == QLatin1Char('E') || ch == QLatin1Char('e'))
                && lineTailIsTerminalMarker(line, index)) {
                flushToken();
                finalizeGroup();
                closeActiveSegmentAt(currentPositionWhole, true);
                break;
            }

            token.append(ch);
        }

        flushToken();
        if (!terminatedByComment) {
            finalizeGroup();
        }
    }

    flushMoment();
    closeActiveSegmentAt(currentPositionWhole, true);
    if (!currentMeasure.moments.isEmpty()
        || !currentPositionWhole.isZero()
        || !currentMeasure.leadingItems.isEmpty()) {
        appendRenderedMeasure(currentPositionWhole);
    }

    QStringList outputLines;
    int emittedMeasureLines = 0;
    int sectionMeasureIndex = 0;
    for (const RenderMeasure& measure : renderedMeasures) {
        // 变拍/变BPM 另起一段：段相位（4 小节一组的计数）在该边界归零，让分块的
        // 空行从新拍子/新速度重新计起，而不是沿用全局计数。边界处的 (bpm)/|| x/y
        // 指令行本身就是视觉分隔，所以这里只重置计数、不额外插空行。leadingItems 的
        // TimeSignature/Bpm 项正是真实重启点：任何 (bpm)/|| x/y 都会
        // restartMeasureAtCurrentPosition，同值也不例外（变BPM 一律重启小节相位），
        // 所以同值 BPM 同样归零段计数。
        const bool startsNewSection = std::any_of(
            measure.leadingItems.cbegin(),
            measure.leadingItems.cend(),
            [](const BoundaryItem& item) {
                return item.kind == BoundaryItemKind::TimeSignature
                    || item.kind == BoundaryItemKind::Bpm;
            });
        if (startsNewSection) {
            sectionMeasureIndex = 0;
        }
        appendBoundaryItems(&outputLines, measure.leadingItems);
        bool renderedCompactUnitMeasure = false;
        if (!measure.lengthWhole.isZero() || !measure.moments.isEmpty()) {
            const QString renderedLine = renderMeasureLine(measure, options);
            if (tExactSubdivisionExceeded) {
                result.errorMessage = QStringLiteral(
                    "A measure needs a subdivision finer than {%1}; normalization skipped.")
                                          .arg(kMaximumExactSubdivisionBeats);
                return result;
            }
            renderedCompactUnitMeasure = options.syntax == ChartNormalizationSyntax::CompactSingleLine
                && renderedLine.trimmed() == QStringLiteral("{1},");
            outputLines.append(renderedLine);
            ++emittedMeasureLines;
            ++sectionMeasureIndex;
        }
        const int sectionLength = !options.splitEveryFourMeasures && options.sectionMeasureCount == 4
            ? 0
            : (options.sectionMeasureCount > 0
            ? options.sectionMeasureCount
            : (options.splitEveryFourMeasures ? 4 : 0));
        if (sectionLength > 0
            && sectionMeasureIndex > 0
            && (sectionMeasureIndex % sectionLength) == 0) {
            outputLines.append(QString());
        }
        if (renderedCompactUnitMeasure && sectionMeasureIndex == 1) {
            outputLines.append(QString());
            // A leading {1}, is only a compact-single-line syntax anchor. It must not
            // consume the first measure of the following section.
            sectionMeasureIndex = 0;
        }
    }
    while (!outputLines.isEmpty() && outputLines.constLast().isEmpty()) {
        outputLines.removeLast();
    }
    if (!appendTerminalMarker && appendTrailingBeatsMarker) {
        // Selection mode: when following text will consume the current
        // subdivision, restore the final active {N}.
        const int targetBeats = qMax(1, currentBeats);
        int lastEmittedBeats = -1;
        for (int i = outputLines.size() - 1; i >= 0; --i) {
            const QString& line = outputLines.at(i);
            const int closeBrace = line.lastIndexOf(QLatin1Char('}'));
            if (closeBrace < 0) continue;
            const int openBrace = line.lastIndexOf(QLatin1Char('{'), closeBrace);
            if (openBrace < 0) continue;
            bool ok = false;
            const int beats = line.mid(openBrace + 1, closeBrace - openBrace - 1).trimmed().toInt(&ok);
            if (ok && beats > 0) {
                lastEmittedBeats = beats;
                break;
            }
        }
        if (lastEmittedBeats != targetBeats) {
            outputLines.append(QStringLiteral("{%1}").arg(targetBeats));
        }
    }
    if (appendTerminalMarker) {
        outputLines.append(QStringLiteral("E"));
    }

    result.ok = true;
    result.text = outputLines.join(QLatin1Char('\n'));
    result.measureLineCount = emittedMeasureLines;
    result.changedCount = result.text == input ? 0 : qMax(1, emittedMeasureLines);
    return result;
}

ChartNormalizationResult normalizeChartText(
    const QString& input,
    const miacode::simai::SimaiTimingMetadata& timingMetadata,
    const ChartNormalizationOptions& options)
try {
    MC_OP("miacode::chart_transform::normalizeChartText");
    _mc_op_.note(QStringLiteral("input_len=%1").arg(input.size()));
    return normalizeChartFragment(
        input,
        timingMetadata,
        seedFromTimingMetadata(timingMetadata),
        options,
        textHasTerminalMarker(input),
        false,
        false);
} catch (const NormalizationFailure& failure) {
    return failure.result();
}

ChartNormalizationResult normalizeChartSelectionText(
    const QString& fullText,
    int selectionStart,
    int selectionEnd,
    const miacode::simai::SimaiTimingMetadata& timingMetadata,
    const ChartNormalizationOptions& options)
try {
    MC_OP("miacode::chart_transform::normalizeChartSelectionText");
    _mc_op_.note(QStringLiteral("range=%1..%2 input_len=%3")
                     .arg(selectionStart).arg(selectionEnd).arg(fullText.size()));
    if (selectionStart < 0 || selectionEnd < selectionStart || selectionEnd > fullText.size()) {
        ChartNormalizationResult result;
        result.errorMessage = QStringLiteral("Invalid selection range.");
        _mc_op_.fail(QStringLiteral("invalid selection range"));
        return result;
    }

    NormalizationSeed seed = scanNormalizationSeed(fullText.left(selectionStart), timingMetadata);
    const bool shouldInjectLeadingTimeSignature =
        options.startAtNewMeasure && !seed.startPhaseWhole.isZero();
    if (options.startAtNewMeasure) {
        seed.startPhaseWhole = Rational();
    }

    // Append carry only when following text will consume the current
    // subdivision before reaching E, another {N}, or an ordinary || boundary.
    const bool selectedTextHasTerminalMarker = textHasTerminalMarker(
        fullText.mid(selectionStart, selectionEnd - selectionStart));
    const bool appendTrailingBeatsMarker =
        !selectedTextHasTerminalMarker
        && segment_policy::followingTextNeedsBeatsCarry(fullText.mid(selectionEnd));

    return normalizeChartFragment(
        fullText.mid(selectionStart, selectionEnd - selectionStart),
        timingMetadata,
        seed,
        options,
        selectedTextHasTerminalMarker,
        shouldInjectLeadingTimeSignature,
        appendTrailingBeatsMarker);
} catch (const NormalizationFailure& failure) {
    return failure.result();
}

}  // namespace miacode::chart_transform
