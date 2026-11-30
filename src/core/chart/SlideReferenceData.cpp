#include "core/chart/SlideReferenceData.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>

namespace miacode::slide_reference {

const QJsonObject& root()
{
    static const QJsonObject root = []() {
        QFile file(QStringLiteral(":/data/slide_data.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            return QJsonObject();
        }
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) {
            return QJsonObject();
        }
        return doc.object();
    }();
    return root;
}

bool isStandardShape(int start, const QString& shape, int end)
{
    if (start < 1 || start > 8 || end < 1 || end > 8) return false;
    const bool turn = shape.size() == 2 && shape[0] == u'V' && shape[1] >= u'1' && shape[1] <= u'8';
    if (!turn && shape != "pp" && shape != "qq"
        && (shape.size() != 1 || !QStringView(u"-^<>pqszvw").contains(shape.front()))) return false;
    const QString key = QString::number(start) + shape + QString::number(end);
    return root().value(shape == "w" ? "wifi" : "slides").toObject().contains(key);
}

}  // namespace miacode::slide_reference
