#pragma once

#include <QFile>
#include <QStringConverter>

#include <optional>

namespace miacode::chart_text {

inline std::optional<QString> decode(const QByteArray& bytes, bool* usedSystemEncoding = nullptr)
{
    if (usedSystemEncoding) *usedSystemEncoding = false;
    // Each byte array is a complete file. Reject a truncated last code point.
    QStringDecoder utf8(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
    const QString text = utf8.decode(bytes);
    if (!utf8.hasError()) return text;
    if (bytes.startsWith("\xEF\xBB\xBF")) return std::nullopt;

    QStringDecoder system(QStringConverter::System, QStringConverter::Flag::Stateless);
    const QString fallback = system.decode(bytes);
    if (system.hasError()) return std::nullopt;
    if (usedSystemEncoding) *usedSystemEncoding = true;
    return fallback;
}

inline std::optional<QString> read(const QString& path, bool* usedSystemEncoding = nullptr)
{
    if (usedSystemEncoding) *usedSystemEncoding = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return std::nullopt;
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) return std::nullopt;
    return decode(bytes, usedSystemEncoding);
}

}  // namespace miacode::chart_text
