#include "core/chart/parser/SimaiParser.h"
#include "editor/VisualChartEdit.h"

#include <QtTest>

using namespace miacode;
using simai::ChartBeat;

namespace {
struct Chart {
    QString text;
    simai::ChartEditMap map;
    simai::ChartEditVersion version{1, 1, 5};

    explicit Chart(QString body = {}) : text(std::move(body)) { parse(); }
    void parse()
    {
        SimaiParser::parseForTimeline(text, {}, map, 1.25);
        map.version = version;
    }
    editor::VisualChartEdit edit() const { return {map, text, version}; }
    bool apply(const editor::SimaiTextEditTransaction& tx)
    {
        if (!tx.hasEdit || tx.replacementStart < 0 || tx.replacementEnd < tx.replacementStart
            || tx.replacementEnd > text.size()) return false;
        text.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
        ++version.revision;
        parse();
        const auto validation = SimaiParser::validateSyntax(text);
        for (const auto& error : validation.errors) qWarning() << error.line << error.col << error.message << text;
        return validation.ok;
    }
    const simai::BeatSlot* find(int key) const
    {
        for (const auto& note : map.notes)
            if (note.key == key && note.slotId >= 0) return &map.beatSlots.at(note.slotId);
        return nullptr;
    }
};
}

class VisualChartRhythmSpec : public QObject {
    Q_OBJECT
private slots:
    void blankAndAppend()
    {
        Chart chart;
        QVERIFY(chart.apply(chart.edit().addGridTap({1, 8}, 16, 3, true, true)));
        QCOMPARE(chart.text, "(120){16},,3bx,");
        QVERIFY(chart.find(3) && chart.find(3)->beat == ChartBeat(1, 8));
        QCOMPARE(chart.find(3)->second, 1.50);
        chart.text += " || preserved\r\nE";
        chart.parse();
        QVERIFY(chart.apply(chart.edit().addGridTap({7, 12}, 12, 4)));
        QVERIFY(chart.text.contains(" || preserved\r\n"));
        QVERIFY(chart.text.endsWith("4,\r\nE"));
        QVERIFY(chart.find(4) && chart.find(4)->beat == ChartBeat(7, 12));
        QVERIFY(chart.find(3) && chart.find(3)->beat == ChartBeat(1, 8));

        Chart inlineEnd("(120){4}1,E");
        QVERIFY(inlineEnd.apply(inlineEnd.edit().addGridTap({1, 4}, 4, 2)));
        QCOMPARE(inlineEnd.text, "(120){4}1,2,E");

        Chart comment("(120){4}1, || tail comment");
        QVERIFY(comment.apply(comment.edit().addGridTap({1, 4}, 4, 2)));
        QCOMPARE(comment.text, "(120){4}1, || tail comment\n2,");
    }

    void split_data()
    {
        QTest::addColumn<int>("division");
        for (int div : {8, 12, 16, 24, 32})
            QTest::newRow(qPrintable(QString::number(div))) << div;
    }

    void split()
    {
        QFETCH(int, division);
        const QString comment = QStringLiteral(" || \U0001F3B5 keep , {3} (200)\r\n");
        Chart chart("(120){4}" + comment + "1,2,(150){4}3,");
        QVERIFY(SimaiParser::validateSyntax(chart.text).ok);
        const auto before = chart.map;
        const auto tx = chart.edit().addGridTap({1, division}, division, 5);
        QVERIFY(tx.hasEdit);
        QVERIFY(chart.apply(tx));
        QVERIFY(chart.text.contains(comment));
        QVERIFY(chart.find(5) && chart.find(5)->beat == ChartBeat(1, division));
        for (const auto& note : before.notes) {
            const auto* after = chart.find(note.key);
            QVERIFY(after);
            const auto& original = before.beatSlots.at(note.slotId);
            QVERIFY(after->beat == original.beat);
            QVERIFY(qAbs(after->second - original.second) < 1e-12);
        }
        QVERIFY(chart.map.endBeat == before.endBeat);
    }

    void tempoRoundTrip()
    {
        Chart chart("(120){4}1,2,3,");
        QVERIFY(chart.apply(chart.edit().setTempo({}, 4, 150)));
        QCOMPARE(chart.text, "(150){4}1,2,3,");
        const auto baseline = chart.map;
        const ChartBeat eighth(1, 8);
        QVERIFY(chart.apply(chart.edit().setTempo(eighth, 16, 180)));
        QCOMPARE(chart.map.tempos.size(), 2);
        QVERIFY(chart.map.tempos.last().beat == eighth);
        QVERIFY(qAbs(chart.map.tempos.last().second - 1.45) < 1e-12);
        QVERIFY(chart.find(2) && chart.find(2)->beat == ChartBeat(1, 4));
        QVERIFY(qAbs(chart.find(2)->second - (1.45 + 1.0 / 6)) < 1e-12);
        QVERIFY(chart.apply(chart.edit().setTempo(eighth, 16, 240)));
        QCOMPARE(chart.map.tempos.last().bpm, 240.0);
        QVERIFY(chart.apply(chart.edit().removeTempo(eighth)));
        QCOMPARE(chart.map.tempos.size(), 1);
        for (const auto& note : baseline.notes) {
            const auto* after = chart.find(note.key);
            QVERIFY(after && after->beat == baseline.beatSlots.at(note.slotId).beat);
            QVERIFY(qAbs(after->second - baseline.beatSlots.at(note.slotId).second) < 1e-12);
        }
        QVERIFY(!chart.edit().removeTempo({}).hasEdit);
        Chart empty;
        QVERIFY(empty.apply(empty.edit().setTempo({}, 12, 90)));
        QVERIFY(empty.apply(empty.edit().addGridTap({}, 12, 6)));
        QCOMPARE(empty.text, "(90){12}6,");
        QVERIFY(empty.apply(empty.edit().setTempo({1, 2}, 8, 110)));
        QVERIFY(empty.apply(empty.edit().addGridTap({1, 2}, 8, 8)));
        QCOMPARE(empty.map.tempos.last().bpm, 110.0);
        QVERIFY(empty.find(8) && empty.find(8)->beat == ChartBeat(1, 2));
    }

    void mixedMeterAndTempo()
    {
        Chart chart("(120){4}1,|| 3/4\n(180){4}2,3,");
        QCOMPARE(chart.map.sections.size(), 2);
        const auto section = chart.map.sections.last();
        QCOMPARE(section.firstMeasure, 2);
        QVERIFY(section.beat == ChartBeat(1, 4));
        const auto step = section.gridStep(12);
        QVERIFY(step == ChartBeat(1, 16));
        const auto target = section.beat + step;
        QVERIFY(chart.apply(chart.edit().addGridTap(target, 12, 8)));
        QVERIFY(chart.find(8) && chart.find(8)->beat == ChartBeat(5, 16));
        QVERIFY(qAbs(chart.find(8)->second - (section.second + 1.0 / 12)) < 1e-12);
        QVERIFY(chart.find(3) && chart.find(3)->beat == ChartBeat(1, 2));
    }

    void rejectStaleOrIncomplete()
    {
        Chart chart("(120){4}1,2h[");
        QVERIFY(!chart.edit().addGridTap({1, 2}, 4, 5).hasEdit);
        ++chart.version.revision;
        QVERIFY(!chart.edit().addGridTap({1, 8}, 8, 5).hasEdit);
        QVERIFY(!chart.edit().setTempo({}, 8, 160).hasEdit);
    }
};

QTEST_APPLESS_MAIN(VisualChartRhythmSpec)
#include "VisualChartRhythmSpec.moc"
