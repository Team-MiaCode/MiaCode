#pragma once

#include <QtNumeric>
#include <numeric>

namespace miacode::simai {

// Absolute musical distance in whole notes. A zero denominator denotes a position
// that cannot be represented exactly; such a position is never written to source.
struct ChartBeat {
    qint64 n = 0, d = 1;
    ChartBeat() = default;
    ChartBeat(qint64 numerator, qint64 denominator)
    {
        if (numerator < 0 || denominator <= 0) { d = 0; return; }
        const auto factor = std::gcd(numerator, denominator);
        n = numerator / factor;
        d = denominator / factor;
    }
    bool operator==(const ChartBeat&) const = default;
    ChartBeat scaled(qint64 count) const
    {
        if (!d || count < 0) return {0, 0};
        const auto g = std::gcd(count, d);
        qint64 result;
        if (qMulOverflow(n, count / g, &result)) return {0, 0};
        return {result, d / g};
    }
    ChartBeat combine(ChartBeat other, bool subtract) const
    {
        if (!d || !other.d) return {0, 0};
        const auto g = std::gcd(d, other.d);
        qint64 left, right, den, num;
        if (qMulOverflow(n, other.d / g, &left) || qMulOverflow(other.n, d / g, &right)
            || qMulOverflow(d, other.d / g, &den) || qAddOverflow(left, subtract ? -right : right, &num))
            return {0, 0};
        return {num, den};
    }
    ChartBeat operator+(ChartBeat other) const { return combine(other, false); }
    ChartBeat operator-(ChartBeat other) const { return combine(other, true); }
    // Compare continued fractions without overflowing a cross product.
    bool operator<(ChartBeat other) const
    {
        if (!d || !other.d) return false;
        auto a = *this;
        bool reverse = false;
        for (;;) {
            const auto x = a.n / a.d, y = other.n / other.d;
            if (x != y) return reverse ? x > y : x < y;
            const auto r = a.n % a.d, s = other.n % other.d;
            if (!r || !s) return reverse ? r > s : r < s;
            a = {a.d, r};
            other = {other.d, s};
            reverse = !reverse;
        }
    }
    double wholeNotes() const { return double(n) / double(d); }
};
} // namespace miacode::simai
