#include "app/services/AnalysisService.h"
#include "app/ui/editor/VisualChartEditorController.h"
#include "core/chart/parser/SimaiParser.h"

#include <QSignalSpy>
#include <QTest>

using namespace miacode;
using namespace miacode::ui;

class VisualChartPrecisionSpec final : public QObject
{
    Q_OBJECT
private slots:
    void exactGridPlacement()
    {
        ChartWorkspace workspace;
        AnalysisService analysis{workspace};
        VisualChartEditorController controller{workspace, analysis};
        const QString source = "(120){4}1,2,";
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=" + source, {}, 5).accepted);
        controller.setEnabled(true);
        QTRY_VERIFY(controller.mapReady());
        editor::SimaiTextEditTransaction tx;
        connect(&controller, &VisualChartEditorController::transactionRequested, this,
                [&](const auto&, const auto& transaction) { tx = transaction; });

        for (int div = 1; div <= 384; ++div) {
            controller.setDivision(div);
            const double second = controller.stepSecond(1.25, div, 1);
            QCOMPARE(second, 1.25 + 2.0 / div);
            const auto guide = controller.guideAt(second, div);
            QCOMPARE(guide.value("tick").toInt(), 1);
            QCOMPARE(controller.stepSecond(second, div, -1), 1.25);
            tx = {};
            controller.pressGuide(guide, 7);
            controller.release(7);
            QVERIFY2(tx.hasEdit, qPrintable(QString::number(div)));
            QString edited = source;
            edited.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
            simai::ChartEditMap result;
            SimaiParser::parseForTimeline(edited, {}, result, 1.25);
            QCOMPARE(result.notes.size(), 3);
            for (const auto& note : result.notes) {
                const auto expected = note.key == 7 ? simai::ChartBeat(1, div)
                    : note.key == 2 ? simai::ChartBeat(1, 4) : simai::ChartBeat();
                QVERIFY(result.beatSlots.at(note.slotId).beat == expected);
            }
        }
        controller.setDivision(0);
        controller.setDivision(385);
        QCOMPARE(controller.division(), 384);
    }

    void legacyHeadlessGroupsAreReadOnly()
    {
        ChartWorkspace workspace;
        AnalysisService analysis{workspace};
        VisualChartEditorController controller{workspace, analysis};
        QVERIFY(workspace.openSource("&inote_5=(120){4}1?-3[4:1]*-5[8:1]/4!-8[4:1]/7,", {}, 5).accepted);
        controller.setEnabled(true);
        QTRY_COMPARE(controller.notes().size(), 4);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        for (int id = 0; id < 3; ++id) {
            QVERIFY(!controller.notes()[id].toMap()["editable"].toBool());
            controller.pressSlot(0, id, id < 2 ? 1 : 4);
            controller.release(0);
            controller.toggleModifier("?");
            controller.toggleModifier("x");
            controller.setSlideDuration(37, 11);
            controller.addBranch();
            controller.removeSelected();
        }
        controller.selectBox(controller.mapEpoch(), {0, 1, 2, 3});
        QCOMPARE(controller.boxNotes(), QList<int>{3});
        QCOMPARE(edits.count(), 0);
    }
};

QTEST_MAIN(VisualChartPrecisionSpec)
#include "VisualChartPrecisionSpec.moc"
