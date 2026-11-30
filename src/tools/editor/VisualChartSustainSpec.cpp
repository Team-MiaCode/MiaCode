#include "core/chart/parser/SimaiParser.h"
#include "editor/VisualChartEdit.h"

#include <QtTest>

using namespace miacode;

class VisualChartSustainSpec : public QObject {
    Q_OBJECT
private slots:
    void insertOnUnwrittenGrid_data()
    {
        QTest::addColumn<QString>("token");
        QTest::addColumn<QString>("sensor");
        QTest::addColumn<bool>("hold");
        QTest::newRow("outer hold") << "5bxh[8:3]" << "" << true;
        for (const auto ring : QString("ABDE")) {
            for (int key = 1; key <= 8; ++key) {
                const QString sensor = ring + QString::number(key);
                QTest::newRow(qPrintable(sensor)) << sensor + 'f' << sensor << false;
            }
        }
        for (const QString sensor : {QString("C"), QString("C1"), QString("C2"), QString("E8")})
            QTest::newRow(qPrintable(sensor + "-hold")) << sensor + "hf[#0.75]" << sensor << true;
    }

    void insertOnUnwrittenGrid()
    {
        QFETCH(QString, token);
        QFETCH(QString, sensor);
        QFETCH(bool, hold);
        QString source = "(120){4}1,2,";
        simai::ChartEditMap map;
        SimaiParser::parseForTimeline(source, {}, map, 1.25);
        map.version = {7, 2, 5};
        const editor::VisualChartEdit edit{map, source, map.version};
        const simai::ChartBeat beat{1, 12};
        const auto tx = sensor.isEmpty() ? edit.addHold(beat, 12, 5, "[8:3]", true, true)
            : hold ? edit.addTouchHold(beat, 12, sensor, "[#0.75]", true)
                   : edit.addTouch(beat, 12, sensor, true);
        QVERIFY(tx.hasEdit);
        source.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
        QCOMPARE(source, "(120){12}1," + token + ",,{4}2,");
        QVERIFY(SimaiParser::validateSyntax(source).ok);
        SimaiParser::parseForTimeline(source, {}, map, 1.25);
        QCOMPARE(map.notes.size(), 3);
        const auto& note = map.notes[1];
        QVERIFY(note.editable);
        QCOMPARE(map.beatSlots[note.slotId].beat, beat);
        QVERIFY(qAbs(note.endSecond - note.second - (hold ? 0.75 : 0.0)) < 1e-10);
        QCOMPARE(map.notes[0].second, 1.25);
        QCOMPARE(map.notes[2].second, 1.75);
    }
};

QTEST_APPLESS_MAIN(VisualChartSustainSpec)
#include "VisualChartSustainSpec.moc"
