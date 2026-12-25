#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

namespace miacode::simai {

struct ChartTextFile {
    std::optional<QString> text;
    bool opened = false;
    bool usedSystemEncoding = false;
};

std::optional<QString> decodeChartText(const QByteArray& bytes, bool* usedSystemEncoding);
ChartTextFile readChartTextFile(const QString& path);

} // namespace miacode::simai
