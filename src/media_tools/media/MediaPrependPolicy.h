#pragma once

#include "common/LocalizedText.h"
#include "media_tools/media/PvCompressionPolicy.h"

#include <QSize>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <optional>

namespace miacode::media {

inline constexpr double kPvPrependContainerAllowanceRatio = 1.02;
inline constexpr double kPvPrependOutputToleranceRatio = 1.02;

QStringList audioEncoderArguments(const QString& suffix, bool highPrecision = false);

QStringList makeAudioPrependArguments(
    const QString& inputPath,
    const QString& outputPath,
    const QString& outputSuffix,
    double silenceSeconds);

struct PvPrependVideoInfo {
    QSize dimensions;
    double durationSeconds;
};

std::optional<PvPrependVideoInfo> probePvPrependVideo(
    const QString& path, LocalizedText* error);

PvCompressionPlan makePvPrependCompressionPlan(
    qint64 originalBytes,
    double inputDurationSeconds,
    double blackSeconds);

QStringList makePvPrependPassArguments(
    const QString& inputPath,
    const QString& outputPath,
    const QString& passLogPath,
    const PvCompressionPlan& plan,
    double blackSeconds,
    int passNumber);

bool isAcceptablePvPrependOutput(
    const PvCompressionPlan& plan,
    qint64 outputBytes);

}  // namespace miacode::media
