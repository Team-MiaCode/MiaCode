#pragma once

#include <QString>
#include <QVector>

#include "core/chart/document/SimaiDocument.h"

namespace miacode::simai {

constexpr int kDefaultWholeTimeSignatureNumerator = 4;
constexpr int kDefaultWholeTimeSignatureDenominator = 4;
// Untrusted meter comments must not expand a comma into billions of grid lines.
constexpr int kMaxTimeSignatureComponent = 65536;
constexpr int kMaxMeasureLinesPerStep = 65536;

struct SimaiTimingMetadata {
    QString wholeTimeSignatureText;
    int wholeTimeSignatureNumerator = kDefaultWholeTimeSignatureNumerator;
    int wholeTimeSignatureDenominator = kDefaultWholeTimeSignatureDenominator;
    bool wholeTimeSignatureValid = false;

    bool exceedsTimeSignatureLimit() const;
};

bool operator==(const SimaiTimingMetadata& lhs, const SimaiTimingMetadata& rhs);
bool operator!=(const SimaiTimingMetadata& lhs, const SimaiTimingMetadata& rhs);

bool parseTimeSignatureText(
    const QString& text,
    int* numerator,
    int* denominator,
    QString* normalizedText = nullptr,
    bool* exceedsLimit = nullptr);

bool parseInlineTimeSignatureComment(
    const QString& line,
    int commentStartIndex,
    int* numerator,
    int* denominator,
    QString* normalizedText = nullptr,
    bool* exceedsLimit = nullptr);

SimaiTimingMetadata buildTimingMetadata(const QVector<SimaiRawField>& fields);
SimaiTimingMetadata buildTimingMetadata(const SimaiDocument& document);
SimaiTimingMetadata buildTimingMetadataFromRawText(const QString& text, bool prefixDummyIfNeeded = true);
QString latencyMeterIdForTimingMetadata(const SimaiTimingMetadata& metadata);

}  // namespace miacode::simai
