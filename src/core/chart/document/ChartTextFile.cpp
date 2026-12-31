#include "core/chart/document/ChartTextFile.h"

#include <QFile>
#include <QStringConverter>

namespace miacode::simai {

std::optional<QString> decodeChartText(const QByteArray& bytes, bool* usedSystemEncoding)
{
    if (usedSystemEncoding) *usedSystemEncoding = false;
    QStringDecoder utf8Decoder(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
    const QString text = utf8Decoder.decode(bytes);
    if (!utf8Decoder.hasError()) return text;
    if (bytes.startsWith("\xEF\xBB\xBF")) return std::nullopt;

    QStringDecoder systemDecoder(QStringConverter::System, QStringConverter::Flag::Stateless);
    const QString systemText = systemDecoder.decode(bytes);
    if (systemDecoder.hasError()) return std::nullopt;
    if (usedSystemEncoding != nullptr) *usedSystemEncoding = true;
    return systemText;
}

ChartTextFile readChartTextFile(const QString& path)
{
    QFile file(path);
    ChartTextFile result;
    result.opened = file.open(QIODevice::ReadOnly | QIODevice::Text);
    if (result.opened) {
        const QByteArray bytes = file.readAll();
        if (file.error() == QFileDevice::NoError)
            result.text = decodeChartText(bytes, &result.usedSystemEncoding);
    }
    return result;
}

} // namespace miacode::simai
