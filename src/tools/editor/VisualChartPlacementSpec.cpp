#include "app/services/AnalysisService.h"
#include "app/ui/editor/VisualChartEditorController.h"

#include <QSignalSpy>
#include <QTest>

using namespace miacode;
using namespace miacode::ui;

class VisualChartPlacementSpec final : public QObject
{
    Q_OBJECT
    ChartWorkspace workspace;
    AnalysisService analysis{workspace};
    VisualChartEditorController controller{workspace, analysis};

private slots:
    void init()
    {
        controller.setEnabled(false);
        workspace.setPlaybackReadOnly(false);
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=(120){4},(240){4}8,\n&inote_6=1,", {}, 5).accepted);
        controller.setEnabled(true);
        controller.setDivision(12);
        controller.setPlayhead(1.25);
        QTRY_COMPARE(controller.slotId(), 0);
    }

    void holdSpansScrollAndTempo()
    {
        controller.setTool("hold");
        const auto guide = [&](double t) { return controller.guideAt(t, 12); };
        editor::SimaiTextEditTransaction tx;
        connect(&controller, &VisualChartEditorController::transactionRequested, this,
                [&](const auto&, const auto& transaction) { tx = transaction; }, Qt::SingleShotConnection);
        controller.pressGuide(guide(1.25 + 1.0 / 6), 3);
        controller.parkHoldStart();
        QCOMPARE(controller.placementStartKey(), 3);
        QCOMPARE(controller.placementStartSecond(), 1.25 + 1.0 / 6);
        controller.finishHoldPlacement(guide(1.25));
        QCOMPARE(controller.placementStartKey(), 3);
        controller.seekGrid(2.0);
        QVERIFY(!tx.hasEdit);
        controller.finishHoldPlacement(guide(2.0));
        QCOMPARE(controller.placementStartKey(), 0);
        QVERIFY(tx.hasEdit);
        // Two 12ths at 120 BPM plus three 12ths at 240 BPM = 7/24 at the head BPM.
        QVERIFY2(tx.replacementText.contains("3h[24:7]"), qPrintable(tx.replacementText));
    }

    void fractionalTempoKeepsExactEndpoints()
    {
        QVERIFY(workspace.replaceActiveDifficultyChart("(120){4},(120.0000005){4},").accepted);
        QTRY_COMPARE(controller.tempos().size(), 2);
        QTRY_COMPARE(controller.tempos().last().toMap()["bpm"].toDouble(), 120.0000005);
        controller.setTool("hold");
        controller.pressSlot(0, -1, 2);
        controller.parkHoldStart();
        editor::SimaiTextEditTransaction tx;
        connect(&controller, &VisualChartEditorController::transactionRequested, this,
            [&](const auto&, const auto& transaction) { tx = transaction; }, Qt::SingleShotConnection);
        const auto end = controller.stepSecond(controller.slotSecond(), 4, 2);
        controller.finishHoldPlacement(controller.guideAt(end, controller.division()));
        QVERIFY2(tx.replacementText.contains("2h[960000004:480000001]"), qPrintable(tx.replacementText));
    }

    void slideTravelUsesExactSubdivision()
    {
        controller.setTool("slide");
        controller.setDivision(37);
        controller.beginTimelineSlide(controller.guideAt(1.25, 37), 1);
        QVERIFY(controller.timelineSlidePending());
        editor::SimaiTextEditTransaction tx;
        QObject receiver;
        connect(&controller, &VisualChartEditorController::transactionRequested, &receiver,
            [&](const auto&, const auto& transaction) { tx = transaction; });
        // A quarter at 120 BPM for startup, then one 37th at 240 BPM for travel.
        controller.finishTimelineSlide(controller.guideAt(1.75 + 1.0 / 37, 37), 5);
        QVERIFY2(tx.replacementText.contains("1-5[74:1]"), qPrintable(tx.replacementText));
        QVERIFY(!controller.timelineSlidePending());
    }

    void staleSecondClick_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("change");
        for (const QString tool : {"hold", "slide", "timeline slide"})
            for (const QString change : {"revision", "difficulty", "playback", "tool", "escape"})
                QTest::newRow(qPrintable(tool + "_" + change)) << tool << change;
    }
    void staleSecondClick()
    {
        QFETCH(QString, tool);
        QFETCH(QString, change);
        controller.setTool(tool == "timeline slide" ? QStringLiteral("slide") : tool);
        const auto tail = controller.guideAt(1.75, 12);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        if (tool == "timeline slide") {
            controller.beginTimelineSlide(controller.guideAt(1.25, 12), 1);
        } else if (tool == "slide") {
            controller.beginSlideStroke(1, -1);
            controller.finishSlideStroke(1, false);
        } else {
            controller.press(-1, 1);
            controller.parkHoldStart();
        }
        QCOMPARE(controller.placementStartKey(), 1);
        if (change == "revision") QVERIFY(workspace.replaceActiveDifficultyChart("(120){4},7,").accepted);
        if (change == "difficulty") workspace.selectDifficulty(6);
        if (change == "playback") workspace.setPlaybackReadOnly(true);
        if (change == "tool") controller.setTool("tap");
        if (change == "escape") controller.cancelPlacement();
        QCOMPARE(controller.placementStartKey(), 0);
        controller.finishHoldPlacement(tail);
        controller.finishTimelineSlide(tail, 5);
        controller.finishSlideStroke(5, false);
        QCOMPARE(edits.size(), 0);
    }
};

QTEST_MAIN(VisualChartPlacementSpec)
#include "VisualChartPlacementSpec.moc"
