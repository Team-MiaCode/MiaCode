#pragma once

#include <QLocale>
#include <QRegularExpression>

namespace miacode::chart {

// Keep the original label for display and filtering. Unknown levels sort last.
inline double levelSortValue(const QString& level)
{
    static const QRegularExpression pattern(QStringLiteral("^([0-9]+(?:\\.[0-9]+)?)(\\+)?$"));
    const auto match = pattern.match(level.trimmed());
    if (!match.hasMatch()) return -1.0;
    bool valid = false;
    const double value = QLocale::c().toDouble(match.captured(1), &valid);
    return valid ? value + (match.captured(2).isEmpty() ? 0.0 : 0.5) : -1.0;
}

} // namespace miacode::chart
