#pragma once

#include <QHash>
#include <QStringList>
#include <QStringView>
#include <QVector>

namespace miacode::batch_cleaner {

struct LineDiff {
    QVector<bool> removed;
    QVector<bool> added;
};

// Mark unmatched lines using the suffix LCS. As before, ties skip a left line
// first, and exceptionally large changes use positional comparison.
inline LineDiff diffLines(const QStringList& left, const QStringList& right)
{
    LineDiff diff;
    const qsizetype n = left.size();
    const qsizetype m = right.size();
    diff.removed.fill(true, n);
    diff.added.fill(true, m);

    // Trim the common head and tail so the table only covers the edited span.
    qsizetype head = 0;
    while (head < n && head < m && left.at(head) == right.at(head)) {
        diff.removed[head] = diff.added[head] = false;
        ++head;
    }
    qsizetype tail = 0;
    while (tail < n - head && tail < m - head && left.at(n - 1 - tail) == right.at(m - 1 - tail)) {
        diff.removed[n - 1 - tail] = diff.added[m - 1 - tail] = false;
        ++tail;
    }
    const qsizetype rows = n - head - tail;
    const qsizetype cols = m - head - tail;
    if (rows == 0 || cols == 0) {
        return diff;
    }
    constexpr qsizetype kMaxCells = 16 * 1024 * 1024;
    if (rows > kMaxCells / cols) {
        for (qsizetype i = 0; i < qMin(rows, cols); ++i) {
            const bool same = left.at(head + i) == right.at(head + i);
            diff.removed[head + i] = diff.added[head + i] = !same;
        }
        return diff;
    }

    // Work in reverse, with one bit per line on the longer axis. Only the
    // shorter axis needs a dictionary, so there are at most 4096 keys.
    const bool axisIsLeft = rows >= cols;
    const QStringList& axis = axisIsLeft ? left : right;
    const QStringList& steps = axisIsLeft ? right : left;
    const qsizetype length = qMax(rows, cols);
    const qsizetype count = qMin(rows, cols);
    constexpr qsizetype wordBits = 64;
    const qsizetype words = (length + wordBits - 1) / wordBits;
    QHash<QStringView, qsizetype> offsets;
    offsets.reserve(count);
    for (qsizetype step = 0; step < count; ++step) {
        const QStringView line(steps.at(head + step));
        if (!offsets.contains(line)) offsets.insert(line, offsets.size() * words);
    }
    QVector<quint64> masks(offsets.size() * words, 0);
    bool overlap = false;
    for (qsizetype bit = 0; bit < length; ++bit) {
        const auto it = offsets.constFind(QStringView(axis.at(head + length - 1 - bit)));
        if (it != offsets.cend()) {
            masks[it.value() + bit / wordBits] |= quint64(1) << (bit % wordBits);
            overlap = true;
        }
    }
    if (!overlap) return diff;

    // Each LCS cell increases by at most one along either axis. Given the
    // two incoming increments h, v and a match bit m, the cell is above its
    // diagonal by (h | v | m). The outgoing increments are therefore
    // h' = (h | m) & ~v, v' = (v | m) & ~h. Compute 64 cells at once:
    // adding ~h and (~h & m) propagates exactly v' as the carry to the next
    // bit. XOR of the sum and both operands recovers every incoming v.
    QVector<quint64> horizontal(words, 0);
    QVector<quint64> skipRight(count * words, 0);
    for (qsizetype step = count - 1; step >= 0; --step) {
        const auto* matches = masks.constData() + offsets.value(QStringView(steps.at(head + step)));
        auto* decisions = skipRight.data() + step * words;
        quint64 carry = 0;
        for (qsizetype word = 0; word < words; ++word) {
            const quint64 h = horizontal.at(word);
            const quint64 m = matches[word];
            const quint64 add = ~h & m;
            const quint64 v = ~h ^ add ^ (~h + add + carry);
            const quint64 nextH = (h | m) & ~v;
            const quint64 nextV = (v | m) & ~h;
            horizontal[word] = nextH;
            carry = nextV >> (wordBits - 1);
            // A mismatch skips right only if dropping left would lower the LCS.
            decisions[word] = axisIsLeft ? nextH : nextV;
        }
    }

    qsizetype i = 0;
    qsizetype j = 0;
    while (i < rows && j < cols) {
        if (left.at(head + i) == right.at(head + j)) {
            diff.removed[head + i] = diff.added[head + j] = false;
            ++i;
            ++j;
            continue;
        }
        const qsizetype bit = length - 1 - (axisIsLeft ? i : j);
        const qsizetype step = axisIsLeft ? j : i;
        const quint64 decisions = skipRight.at(step * words + bit / wordBits);
        if (decisions & (quint64(1) << (bit % wordBits))) {
            ++j;
        } else {
            ++i;
        }
    }
    return diff;
}

} // namespace miacode::batch_cleaner
