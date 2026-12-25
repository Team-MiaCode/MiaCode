#include "core/chart/parser/SimaiParser.h"
#include "editor/VisualChartEdit.h"
#include <QtTest>

using namespace miacode;

class VisualChartComplexSelectionSpec : public QObject {
    Q_OBJECT
    QString text;
    simai::ChartEditMap map;
    void parse(const QString& source) {
        text = source;
        SimaiParser::parseForTimeline(text, {}, map, 1.25);
    }
    editor::VisualChartEdit edit() const { return {map, text, map.version}; }
    void apply(const editor::SimaiTextEditTransaction& tx) {
        QVERIFY(tx.hasEdit);
        QString after = text;
        after.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
        parse(after);
        QVERIFY(SimaiParser::validateSyntax(text).ok);
    }
private slots:
    void sharedAndChained() {
        const QString prefix = QStringLiteral("|| 🎵\n(120){4}2/");
        parse(prefix + "1bx!-3[4:1]/C,");
        apply(edit().appendSlideBranch(1, "-", 5, 4, 1));
        QCOMPARE(map.notes[2].groupFirst, 1);
        QCOMPARE(map.notes[1].branchCount, 2);
        const auto& second = map.notes[2];
        QCOMPARE(text.mid(second.slideHead.start, second.slideHead.end - second.slideHead.start), "1bx!");
        QCOMPARE(text.mid(second.range.start, second.range.end - second.range.start), "-5[4:1]");
        apply(edit().appendSlideSegment(2, "-", 7));
        apply(edit().updateSlideShape(2, "q", 1));
        apply(edit().resizeSlideDuration(2, 8, 3));
        apply(edit().toggleSlideModifiers(2, "trackBreak"));
        QCOMPARE(text, prefix + "1bx!-3[4:1]*-5q7b[8:3]/C,");
        QCOMPARE(map.notes[2].segments[1].startKey, 5);
        QVERIFY(!edit().updateSegmentEndpoints(2, 1, 2, 4).hasEdit);
        apply(edit().updateSegmentEndpoints(2, 1, 4, 8));
        QCOMPARE(text, prefix + "1bx!-3[4:1]*-4q8b[8:3]/C,");
        apply(edit().updateSegmentEndpoints(2, 1, 5, 7));
        QVERIFY(!edit().updateSlideShape(2, "w", 0).hasEdit);
        QVERIFY(!edit().updateSlideEndpoints(2, 2, 7).hasEdit); // shared first branch would become 2-3
        apply(edit().toggleSlideModifiers(2, "x"));
        apply(edit().removeLastSegment(2));
        QVERIFY(!edit().removeLastSegment(2).hasEdit);
        apply(edit().removeSlide(1));
        QCOMPARE(text, prefix + "1b!-5b[8:3]/C,");
        apply(edit().appendSlideBranch(1, "w", 5, 4, 1));
        QVERIFY(!edit().appendSlideSegment(2, "-", 1).hasEdit);
        apply(edit().removeSlide(2));
        QCOMPARE(text, prefix + "1b!-5b[8:3]/C,");
    }

    void exactPrefixSurvivesFractionOverflow() {
        parse("(120){379}1,{373}2,{367}3,{359}4,{353}5,{349}6,{347}7,{337}8,{4}1,2,3,\nE");
        QVERIFY(!map.endBeat.d);
        QVERIFY(edit().copySelection({0, 10}).isEmpty());
        QVERIFY(!edit().addGridTap({1, 2}, 16, 7).hasEdit);
        QVERIFY(!edit().pasteSelection({1, 2}, 16, {{{}, "7"}}).hasEdit);
        const auto original = text;
        apply(edit().addGridTap({}, 16, 7));
        QCOMPARE(text, QString(original).replace("{379}1,", "{379}1/7,"));
        apply(edit().pasteSelection({}, 16, {{{}, "6"}}));
        QCOMPARE(text, QString(original).replace("{379}1,", "{379}1/7/6,"));
    }

    void densePaste() {
        parse("(120){12}12,3h[4:1]/B4,1^3-5[8:3]*p8b[4:1],");
        auto clip = edit().copySelection({0,2,3,4,5});
        QCOMPARE(clip.size(), 3);
        QCOMPARE(clip[1].beat, simai::ChartBeat(1,12));
        QCOMPARE(clip[2].notes, "1^3-5[8:3]*p8b[4:1]");
        parse("(120){4}7, || keep\n(180)8,");
        apply(edit().pasteSelection({1,24}, 24, clip));
        QCOMPARE(map.notes.size(), 7);
        QCOMPARE(map.beatSlots[map.notes[1].slotId].beat, simai::ChartBeat(1,24));
        QCOMPARE(map.beatSlots[map.notes[2].slotId].beat, simai::ChartBeat(1,8));
        QCOMPARE(map.beatSlots[map.notes[4].slotId].beat, simai::ChartBeat(5,24));
        QCOMPARE(map.beatSlots[map.notes.last().slotId].beat, simai::ChartBeat(1,4));
        QVERIFY(text.contains(" || keep\n(180)8,"));
        parse("(120){4}8,");
        apply(edit().pasteSelection({}, 12, clip));
        QVERIFY(text.startsWith("(120){12}8/1,"));
        apply(edit().pasteSelection({1,2}, 12, clip));
        QCOMPARE(map.beatSlots[map.notes.last().slotId].beat, simai::ChartBeat(2,3));
    }

    void batchTransformsAndDeletes() {
        using Op = chart_transform::ChartTransformOp;
        parse("(120){4}12/3xh[4:1]/A1,1<5p2b[4:1]*q8[2:1]/E2, || keep\n8,");
        const auto original = text;
        const QVector<int> chosen{0,2,3,4,5,6};
        apply(edit().transformSelection(chosen, Op::MirrorLeftRight));
        QVERIFY(text.contains("82/6xh[4:1]/A8,8>4q7b[4:1]*p1[2:1]/E8,"));
        apply(edit().transformSelection(chosen, Op::MirrorLeftRight));
        QCOMPARE(text, original);
        apply(edit().transformSelection(chosen, Op::Rotate45Clockwise));
        apply(edit().transformSelection(chosen, Op::Rotate45CounterClockwise));
        QCOMPARE(text, original);
        apply(edit().removeSelection(chosen));
        QCOMPARE(text, "(120){4}2,, || keep\n8,");
    }
    void sparsePasteUsesLocalDivisions() {
        parse("(120){4}7,");
        const editor::ChartClip clip{{{}, "1"}, {{1,127}, "2"}, {{12701,127}, "3"}};
        editor::PasteError error;
        const auto tx = edit().pasteSelection({1,4}, 131, clip, &error);
        QCOMPARE(error, editor::PasteError::None);
        QVERIFY(tx.replacementText.size() < 600);
        apply(tx);
        QCOMPARE(map.notes.size(), 4);
        for (int i = 0; i < clip.size(); ++i)
            QCOMPARE(map.beatSlots[map.notes[i + 1].slotId].beat, simai::ChartBeat(1,4) + clip[i].beat);
    }

    void unrelatedTupletsWithinOneBar() {
        parse("(120){1}7,8,");
        const editor::ChartClip clip{{{}, "1"}, {{1,383}, "2"}, {{191,379}, "3"}};
        const auto tx = edit().pasteSelection({}, 16, clip);
        QVERIFY(tx.hasEdit && tx.replacementText.size() < 1200);
        apply(tx);
        for (int i = 0; i < clip.size(); ++i)
            QCOMPARE(map.beatSlots[map.notes[i + 1].slotId].beat, clip[i].beat);
        QCOMPARE(map.beatSlots[map.notes.last().slotId].beat, simai::ChartBeat(1,1));
    }

    void extremePasteIsRejectedBeforeAllocation() {
        parse("(120){4}7,");
        const auto original = text;
        const editor::ChartClip clip{{{}, "1"}, {{1,127}, "2"}, {{131000000001LL,131}, "3"}};
        editor::PasteError error = editor::PasteError::None;
        QVERIFY(!edit().pasteSelection({1,8}, 16, clip, &error).hasEdit);
        QCOMPARE(error, editor::PasteError::TooLarge);
        QCOMPARE(text, original);
    }

    void pasteRejectsWholeOperation() {
        parse("(120){4}7,1//2,");
        const auto original = text;
        QVERIFY(!edit().pasteSelection({1,8}, 8, {{{}, "1"}, {{1,8}, "2"}}).hasEdit);
        QVERIFY(!edit().pasteSelection({}, 4, {{{}, "1"}, {{1,8}, "(180)2"}}).hasEdit);
        QCOMPARE(text, original);
    }
    void protectedGroup() {
        parse("{4}1-3[4:1]*-5[0.2##4:1]/8,");
        QVERIFY(!map.notes[0].editable && !map.notes[1].editable && map.notes[2].editable);
        QVERIFY(edit().copySelection({0,2}).isEmpty());
        QVERIFY(!edit().removeSelection({0,2}).hasEdit);
        QVERIFY(!edit().appendSlideBranch(0, "-", 5, 4, 1).hasEdit);
        QVERIFY(!edit().transformSelection({1}, chart_transform::ChartTransformOp::MirrorLeftRight).hasEdit);
    }
};
QTEST_APPLESS_MAIN(VisualChartComplexSelectionSpec)
#include "VisualChartComplexSelectionSpec.moc"
