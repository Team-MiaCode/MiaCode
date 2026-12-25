#include "core/chart/parser/SimaiParser.h"
#include "editor/VisualChartEdit.h"

#include <QtTest>

using namespace miacode;

class VisualChartSlideSpec : public QObject {
    Q_OBJECT
    QString source;
    simai::ChartEditMap map;
    void parse() { SimaiParser::parseForTimeline(source, {}, map, 1.25); }
    editor::VisualChartEdit edit() const { return {map, source, map.version}; }
    void apply(const editor::SimaiTextEditTransaction& tx)
    {
        QVERIFY(tx.hasEdit);
        source.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
        parse();
        QVERIFY(SimaiParser::validateSyntax(source).ok);
    }
private slots:
    void shapes_data()
    {
        QTest::addColumn<QString>("shape");
        QTest::addColumn<int>("end");
        for (const auto& shape : QString("- ^ < > p q pp qq s z v w").split(' '))
            QTest::newRow(qPrintable(shape)) << shape << (shape == "^" || shape == "v" ? 2 : 5);
    }
    void shapes()
    {
        QFETCH(QString, shape);
        QFETCH(int, end);
        source = QStringLiteral("|| 🎵\n(120){4}1,8,");
        parse();
        apply(edit().addSlide({1, 12}, 12, 1, shape, end, 16, 5, true, true, true, true));
        QCOMPARE(map.notes.size(), 3);
        const auto n = map.notes[1];
        QVERIFY(n.editable && n.headBreak && n.headEx && n.trackBreak);
        QCOMPARE(n.headless, u'?');
        QCOMPARE(n.slideShape, shape);
        QCOMPARE(n.endKey, end);
        QCOMPARE(n.slideDen, 16);
        QCOMPARE(n.slideNum, 5);
        QCOMPARE(source.mid(n.range.start, n.range.end - n.range.start), "1bx?" + shape + QString::number(end) + "b[16:5]");
        QCOMPARE(map.beatSlots[n.slotId].beat, simai::ChartBeat(1, 12));
        QCOMPARE(map.notes.last().second, 1.75);
        QVERIFY(std::abs(n.traceSecond - n.second - 0.5) < 1e-8);
        QVERIFY(std::abs(n.endSecond - n.traceSecond - 0.625) < 1e-8);
        QCOMPARE(SimaiParser::standardSlidePaths(1, shape, end).size(), shape == "w" ? 3 : 1);
    }
    void localEdits()
    {
        source = "(120){4}8/1!-5[4:1]/B2, || keep\n7,";
        parse();
        QVERIFY(map.notes[1].editable);
        QVERIFY(!edit().updateSlideEndpoints(1, 1, 2).hasEdit);
        apply(edit().updateSlideShape(1, "w"));
        QVERIFY(!edit().updateSlideEndpoints(1, 1, 4).hasEdit);
        apply(edit().updateSlideEndpoints(1, 2, 6));
        apply(edit().toggleSlideModifiers(1, "?"));
        apply(edit().toggleSlideModifiers(1, "trackBreak"));
        apply(edit().toggleSlideModifiers(1, "b"));
        apply(edit().toggleSlideModifiers(1, "x"));
        apply(edit().resizeSlideDuration(1, 8, 3));
        QCOMPARE(source, "(120){4}8/2?bxw6b[8:3]/B2, || keep\n7,");
        apply(edit().toggleSlideModifiers(1, "?"));
        apply(edit().toggleSlideModifiers(1, "x"));
        apply(edit().toggleSlideModifiers(1, "trackBreak"));
        apply(edit().toggleSlideModifiers(1, "b"));
        QCOMPARE(source, "(120){4}8/2w6[8:3]/B2, || keep\n7,");
        apply(edit().updateSlideShape(1, "<"));
        apply(edit().updateSlideEndpoints(1, 2, 3));
        QVERIFY(!edit().updateSlideShape(1, "-").hasEdit);
        QVERIFY(!edit().updateSlideShape(1, "w").hasEdit);
        const editor::VisualChartEdit stale{map, source, {1, 0, 0}};
        QVERIFY(!stale.removeSlide(1).hasEdit);
        apply(edit().removeSlide(1));
        QCOMPARE(source, "(120){4}8/B2, || keep\n7,");
    }
    void complexReadOnly_data()
    {
        QTest::addColumn<QString>("token");
        for (const auto& token : QString("1-5[4:1]*q3[180#4:1] 1-3-5[1##4:1] 1-3[4:1]-5[4:1] "
                                         "1-5[0.25##4:1] 1-5[180#4:1] 1-5[4:1]b 1@-5[4:1] 1-5[4:").split(' '))
            QTest::newRow(qPrintable(token)) << token;
    }
    void complexReadOnly()
    {
        QFETCH(QString, token);
        source = "(120){4}" + token + ",";
        parse();
        QVERIFY(!map.notes.isEmpty());
        for (int i = 0; i < map.notes.size(); ++i) {
            QVERIFY(!map.notes[i].editable);
            QVERIFY(!edit().removeSlide(i).hasEdit);
            QVERIFY(!edit().toggleSlideModifiers(i, "trackBreak").hasEdit);
            QVERIFY(!edit().resizeSlideDuration(i, 2, 1).hasEdit);
            QVERIFY(!edit().updateSlideEndpoints(i, 2, 6).hasEdit);
            QVERIFY(!edit().updateSlideShape(i, "p").hasEdit);
        }
    }
    void blankAndChord()
    {
        source.clear();
        parse();
        QVERIFY(!edit().addSlide({}, 16, 1, "-", 2, 4, 1).hasEdit);
        QVERIFY(!edit().addSlide({}, 16, 1, "V35", 7, 4, 1).hasEdit);
        apply(edit().addSlide({1,16}, 16, 1, "^", 8, 4, 1));
        QCOMPARE(source, "(120){16},1^8[4:1],");
        apply(edit().addSlide({1,16}, 16, 1, "<", 1, 2, 1));
        QCOMPARE(source, "(120){16},1^8[4:1]/1<1[2:1],");
    }
};

QTEST_APPLESS_MAIN(VisualChartSlideSpec)
#include "VisualChartSlideSpec.moc"
