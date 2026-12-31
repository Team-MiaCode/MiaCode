#pragma once

#include <QStringView>
#include <algorithm>
#include <cmath>

namespace miacode::simai {

inline bool isTouchSensor(QStringView id)
{
    if (id == u"C" || id == u"C1" || id == u"C2") return true;
    return id.size() == 2 && QStringView(u"ABDE").contains(id.front())
        && id.back() >= u'1' && id.back() <= u'8';
}

// The empty spelling is a zero-length hold without brackets.
inline bool isEditDuration(QStringView value)
{
    if (value.isEmpty()) return true;
    if (value.size() < 4 || value.front() != u'[' || value.back() != u']') return false;
    const auto body = value.sliced(1, value.size() - 2);
    if (body.front() == u'#') {
        bool ok = false;
        const auto seconds = body.sliced(1).toDouble(&ok);
        return ok && std::isfinite(seconds) && seconds >= 0
            && std::none_of(body.begin(), body.end(), [](QChar c) { return c.isSpace(); });
    }
    const auto colon = body.indexOf(u':');
    if (colon < 1) return false;
    for (qsizetype i = 0; i < body.size(); ++i)
        if (i != colon && (body[i] < u'0' || body[i] > u'9')) return false;
    bool denOk = false, numOk = false;
    const int den = body.first(colon).toInt(&denOk);
    const int num = body.sliced(colon + 1).toInt(&numOk);
    return denOk && den > 0 && numOk && num >= 0;
}

} // namespace miacode::simai
