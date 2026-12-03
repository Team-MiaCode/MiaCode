#include "editor/VisualChartEdit.h"
#include "core/chart/parser/SimaiParser.h"

#include <QDebug>

namespace {
using namespace miacode;
using editor::VisualChartEdit;
using editor::SimaiTextEditTransaction;

struct Fixture {
    QString text;
    simai::ChartEditMap map;
    simai::ChartEditVersion version{8, 2, 5};

    explicit Fixture(const QString& source) : text(source) { parse(); }
    void parse() {
        SimaiParser::parseForTimeline(text, {}, map, 0.0);
        map.version = version;
    }
    VisualChartEdit editor() const { return {map, text, version}; }
    bool apply(const SimaiTextEditTransaction& tx, const QString& expected) {
        if (!tx.hasEdit || tx.replacementStart < 0 || tx.replacementEnd < tx.replacementStart
            || tx.replacementEnd > text.size()) return false;
        text.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
        if (text != expected) { qCritical() << "actual" << text << "expected" << expected; return false; }
        ++version.revision;
        parse();
        return SimaiParser::validateSyntax(text).ok;
    }
};

bool editRoundTrip()
{
    const QString prefix = QStringLiteral("|| \U0001F3B5 , /\r\n(120){4}");
    const QString tail = QStringLiteral(",|| / comment\r\n,E");
    Fixture f(prefix + tail);
    if (!f.apply(f.editor().addTap(0, 1), prefix + "1" + tail)
        || !f.apply(f.editor().addTap(0, 2), prefix + "1/2" + tail)
        || !f.apply(f.editor().toggleTapModifier(1, 'x'), prefix + "1/2x" + tail)
        || !f.apply(f.editor().toggleTapModifier(1, 'b'), prefix + "1/2xb" + tail)
        || !f.map.notes[1].isBreak || !f.map.notes[1].isEx
        || !f.apply(f.editor().toggleTapModifier(1, 'x'), prefix + "1/2b" + tail)
        || !f.apply(f.editor().moveTapKey(1, 8), prefix + "1/8b" + tail)
        || !f.apply(f.editor().removeTap(0), prefix + "8b" + tail)
        || !f.apply(f.editor().removeTap(0), prefix + tail)) return false;
    return f.map.notes.isEmpty() && f.map.beatSlots.size() == 2;
}

bool shorthandAndSeparators()
{
    const QString p = QStringLiteral("(120){4}");
    Fixture f(p + "12,");
    if (!f.apply(f.editor().moveTapKey(0, 5), p + "52,")
        || !f.apply(f.editor().removeTap(1), p + "5,")) return false;
    Fixture group(p + "1 / 234 / 5,");
    if (!group.apply(group.editor().toggleTapModifier(2, 'b'), p + "1 / 2/3b/4 / 5,")
        || group.map.notes.size() != 5 || group.map.notes[2].key != 3 || !group.map.notes[2].isBreak
        || !group.apply(group.editor().removeTap(4), p + "1 / 2/3b/4  ,")) return false;
    Fixture ticks(p + QStringLiteral("1/2\u00603,"));
    return ticks.apply(ticks.editor().removeTap(1), p + QStringLiteral("1\u00603,"));
}

bool commentsInsideSlot()
{
    const QString prefix = QStringLiteral("(120){4},");
    const QString suffix = QStringLiteral("  || \U0001F3B5 , / 2\r\n,E");
    Fixture f(prefix + "1" + suffix);
    return f.apply(f.editor().addTap(1, 3), prefix + "1/3" + suffix)
        && f.apply(f.editor().removeTap(0), prefix + "3" + suffix)
        && f.apply(f.editor().removeTap(0), prefix + suffix)
        && f.apply(f.editor().addTap(1, 4), prefix + QStringLiteral("  || \U0001F3B5 , / 2\r\n4,E"));
}

bool holdAndTouchEdits()
{
    const QString p = "(120){8},";
    const QString tail = " || 🎵 / next\r\n,2,";
    Fixture f(p + "3h/4" + tail);
    if (!f.apply(f.editor().resizeHold(0, "[#0.625]"), p + "3h[#0.625]/4" + tail)
        || !f.apply(f.editor().toggleHoldModifier(0, 'b'), p + "3bh[#0.625]/4" + tail)
        || !f.apply(f.editor().toggleHoldModifier(0, 'x'), p + "3xbh[#0.625]/4" + tail)
        || !f.apply(f.editor().moveHoldKey(0, 6), p + "6xbh[#0.625]/4" + tail)
        || !f.apply(f.editor().removeHold(0), p + "4" + tail)) return false;
    Fixture blank("");
    if (!blank.apply(blank.editor().addHold({1, 16}, 16, 5, "[8:1]", true, true), "(120){16},5bxh[8:1],")
        || !blank.apply(blank.editor().addTouch({1, 16}, 16, "B4", true), "(120){16},5bxh[8:1]/B4f,")
        || !blank.apply(blank.editor().addTouchHold({0, 1}, 16, "C2", "[4:1]", true),
            "(120){16}C2hf[4:1],5bxh[8:1]/B4f,")
        || !blank.apply(blank.editor().moveTouchSensor(0, "D8"), "(120){16}D8hf[4:1],5bxh[8:1]/B4f,")
        || !blank.apply(blank.editor().resizeTouchHold(0, "[#1.5]"), "(120){16}D8hf[#1.5],5bxh[8:1]/B4f,")
        || !blank.apply(blank.editor().toggleTouchFireworks(0), "(120){16}D8h[#1.5],5bxh[8:1]/B4f,")
        || !blank.apply(blank.editor().removeTouch(2), "(120){16}D8h[#1.5],5bxh[8:1],")) return false;
    Fixture subdivide("(120){4}1,2,");
    return subdivide.apply(subdivide.editor().addTouch({1,8}, 8, "A1"), "(120){8}1,A1,{4}2,")
        && subdivide.apply(subdivide.editor().addTouchHold({3,16}, 16, "C", "[4:1]"), "(120){8}1,{16}A1,Ch[4:1],{8}{4}2,")
        && !subdivide.editor().addTouch({0,1}, 4, "E9").hasEdit
        && !subdivide.editor().resizeTouchHold(2, "[0:1]").hasEdit;
}

bool rejectUnsafe()
{
    Fixture f(QStringLiteral("(120){4}5q2[4:1]*p8[4:1],1h,12,,"));
    for (int id : {0, 1, 2}) {
        if (f.editor().moveTapKey(id, 7).hasEdit || f.editor().removeTap(id).hasEdit
            || f.editor().toggleTapModifier(id, 'b').hasEdit) return false;
    }
    if (f.editor().addTap(0, 9).hasEdit || f.editor().moveTapKey(3, 0).hasEdit
        || f.editor().removeTap(-1).hasEdit || f.editor().toggleTapModifier(3, 'm').hasEdit) return false;
    for (simai::ChartEditVersion stale : {simai::ChartEditVersion{7,2,5}, {8,3,5}, {8,2,6}}) {
        const VisualChartEdit staleEdit{f.map, f.text, stale};
        if (staleEdit.addTap(3, 4).hasEdit || staleEdit.removeTap(3).hasEdit
            || staleEdit.moveTapKey(3, 5).hasEdit || staleEdit.toggleTapModifier(3, 'x').hasEdit) return false;
    }
    f.text.replace("12", "34");
    if (f.editor().removeTap(3).hasEdit) return false;
    Fixture broken(QStringLiteral("(120){4}1/,//,1h[,"));
    return !broken.editor().addTap(0, 1).hasEdit && !broken.editor().removeTap(0).hasEdit
        && !broken.editor().addTap(1, 2).hasEdit && !broken.editor().addTap(2, 2).hasEdit;
}
}

int main()
{
    if (!holdAndTouchEdits()) { qCritical() << "hold and touch edits"; return 1; }
    if (!editRoundTrip()) { qCritical() << "round trip"; return 1; }
    if (!shorthandAndSeparators()) { qCritical() << "shorthand or separator"; return 1; }
    if (!commentsInsideSlot()) { qCritical() << "comment within beat slot"; return 1; }
    if (!rejectUnsafe()) { qCritical() << "read-only and stale edits"; return 1; }
    return 0;
}
