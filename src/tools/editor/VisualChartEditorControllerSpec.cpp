#include "app/services/AnalysisService.h"
#include "app/ui/editor/VisualChartEditorController.h"

#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <memory>

using namespace miacode;
using namespace miacode::ui;

class VisualChartEditorControllerSpec : public QObject
{
    Q_OBJECT
    const QString source = QStringLiteral("&first=1.25\n&inote_5=(120){4}12,,3-5-7[0.25##4:1],C,\n&inote_6=(90){8}7,");
    ChartWorkspace workspace;
    AnalysisService analysis{workspace};
    VisualChartEditorController controller{workspace, analysis};
    int commits = 0;
    QString chart() const { return workspace.document().difficulty(5)->chart; }

private slots:
    void initTestCase()
    {
        connect(&controller, &VisualChartEditorController::transactionRequested, this,
            [this](const simai::ChartEditVersion& version, const editor::SimaiTextEditTransaction& tx) {
                const auto live = workspace.snapshot();
                QCOMPARE(version.revision, live.revision);
                QCOMPARE(version.documentOpenGeneration, live.documentOpenGeneration);
                QCOMPARE(version.difficultyId, live.activeDifficultyId);
                QString text = workspace.document().difficulty(live.activeDifficultyId)->chart;
                text.replace(tx.replacementStart, tx.replacementEnd - tx.replacementStart, tx.replacementText);
                ++commits;
                QVERIFY(workspace.replaceActiveDifficultyChart(text).accepted);
            });
    }
    void init()
    {
        controller.setEnabled(false);
        QVERIFY(workspace.openSource(source, {}, 5).accepted);
        QTRY_VERIFY(analysis.parsedSnapshot().available);
        controller.setPlayhead(1.25);
        commits = 0;
    }

    void publishedEditMapTracksWorkspaceIdentity()
    {
        const auto edit = workspace.replaceActiveDifficultyChart("(120){4}3,");
        QVERIFY(edit.accepted);
        QTRY_COMPARE(analysis.parsedSnapshot().editMap.version.revision, edit.revision);
        const auto& map = analysis.parsedSnapshot().editMap;
        QCOMPARE(map.version.documentOpenGeneration, workspace.snapshot().documentOpenGeneration);
        QCOMPARE(map.version.difficultyId, 5);
        QCOMPARE(map.notes.size(), 1);
        QCOMPARE(map.notes.first().key, 3);
        QCOMPARE(map.beatSlots.size(), 1);
        QCOMPARE(map.beatSlots.first().second, 1.25);
        QVERIFY(workspace.updateDocumentField(ChartWorkspaceDocumentField::Title, "renamed"));
        QCOMPARE(analysis.parsedSnapshot().editMap.version.revision, workspace.snapshot().revision);
    }

    void showsReducedDurations()
    {
        const QString body = "(120){4}1h/2h[8:2]/C2hf[#0.625]/4h[#0.75],(240){4}B3h[#0.625]/8h[32:10],";
        QVERIFY(workspace.replaceActiveDifficultyChart(body).accepted);
        controller.setEnabled(true);
        QTRY_COMPARE(controller.notes().size(), 4);
        const auto label = [&](int i) { return controller.notes().at(i).toMap().value("durationLabel").toString(); };
        QCOMPARE(label(0), "1:0");
        QCOMPARE(label(1), "4:1");
        QCOMPARE(label(2), "16:5");
        QCOMPARE(label(3), "8:3");
        controller.seekSlot(1);
        QCOMPARE(label(0), "8:5");
        QCOMPARE(label(1), "16:5");
        QCOMPARE(chart(), body);
        QCOMPARE(commits, 0);
    }

    void followsAndCommitsOnce()
    {
        QVERIFY(!controller.enabled());
        QCOMPARE(controller.slotId(), -1);
        controller.press(-1, 8);
        controller.release(8);
        QCOMPARE(commits, 0);
        controller.setEnabled(true);
        QCOMPARE(controller.notes().size(), 2);
        controller.press(1, 2);
        controller.move(4);
        controller.move(8);
        QCOMPARE(controller.dragKey(), 8);
        controller.setPlayhead(1.75);
        QCOMPARE(controller.slotId(), 0);
        QCOMPARE(commits, 0);
        controller.release(8);
        controller.release(8);
        QCOMPARE(commits, 1);
        QVERIFY(chart().contains("18,"));
        QTRY_COMPARE(controller.slotId(), 1);
        controller.press(-1, 6);
        controller.release(6);
        QTRY_COMPARE(controller.selectedNote(), 2);
        controller.toggleModifier("b");
        QTRY_COMPARE(controller.selectedNote(), 2);
        controller.toggleModifier("x");
        QTRY_COMPARE(controller.selectedNote(), 2);
        QVERIFY(chart().contains(",6bx,"));
        controller.removeSelected();
        QTRY_COMPARE(controller.slotId(), 1);
        QCOMPARE(controller.notes().size(), 0);
        QCOMPARE(commits, 5);
        controller.setPlayhead(2.25);
        controller.press(2, 3);
        controller.move(7);
        controller.release(7);
        controller.toggleModifier("x");
        controller.removeSelected();
        QCOMPARE(controller.selectedNote(), 2);
        QCOMPARE(commits, 5);
        QVERIFY(!controller.notes().first().toMap()["editable"].toBool());
    }

    void staleDrag_data()
    {
        QTest::addColumn<int>("change");
        QTest::newRow("source revision") << 0;
        QTest::newRow("difficulty") << 1;
        QTest::newRow("reopened same chart") << 2;
        QTest::newRow("mode disabled") << 3;
        QTest::newRow("reused parse after metadata edit") << 4;
    }
    void staleDrag()
    {
        QFETCH(int, change);
        controller.setEnabled(true);
        controller.press(0, 1);
        controller.move(6);
        switch (change) {
        case 0: QVERIFY(workspace.replaceActiveDifficultyChart("(120){4}67,").accepted); break;
        case 1: QVERIFY(workspace.selectDifficulty(6)); break;
        case 2: QVERIFY(workspace.openSource(source, {}, 5).accepted); break;
        case 3: controller.setEnabled(false); break;
        case 4: QVERIFY(workspace.updateDocumentField(ChartWorkspaceDocumentField::Title, "renamed")); break;
        }
        QTRY_VERIFY(analysis.parsedSnapshot().available);
        QCOMPARE(controller.dragKey(), 0);
        QCOMPARE(controller.selectedNote(), -1);
        controller.release(6);
        QCOMPARE(commits, 0);
        if (change == 0 || change == 1)
            QCOMPARE(controller.notes().first().toMap()["key"].toInt(), change == 0 ? 6 : 7);
    }

    void canvasInput()
    {
        controller.setEnabled(true);
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QStringLiteral(MIACODE_SOURCE_ROOT "/src/app/ui/editor/VisualChartOverlay.qml")));
        const QVariantMap properties{{"controller", QVariant::fromValue(&controller)}, {"layoutScale", 1.0},
                                    {"width", 640}, {"height", 480}};
        QQuickWindow window;
        window.resize(640, 480);
        std::unique_ptr<QObject> canvas(component.createWithInitialProperties(properties));
        QVERIFY2(canvas, qPrintable(component.errorString()));
        auto* item = qobject_cast<QQuickItem*>(canvas.get());
        QVERIFY(item);
        item->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const QRectF field = controller.playfield({640, 480}, 1);
        const auto key = [&](int lane) { return controller.targetCenter(field, lane, {}).toPoint(); };
        QCOMPARE(controller.ringKey(field, field.center()), 0);
        QTest::mousePress(&window, Qt::LeftButton, {}, key(2));
        QTest::mouseMove(&window, key(5));
        QTRY_COMPARE(controller.dragKey(), 5);
        QCOMPARE(commits, 0);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, key(5));
        QCOMPARE(commits, 1);
        QTRY_COMPARE(controller.selectedNote(), 1);
        QTest::keyClick(&window, Qt::Key_B);
        QTRY_COMPARE(controller.selectedNote(), 1);
        QVERIFY(chart().contains("1/5b,"));
        QTest::keyClick(&window, Qt::Key_X);
        QTRY_COMPARE(controller.selectedNote(), 1);
        QVERIFY(chart().contains("1/5bx,"));
        QTest::keyClick(&window, Qt::Key_Backspace);
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(controller.notes().size(), 1);
        QTest::mouseClick(&window, Qt::LeftButton, {}, key(3));
        QTRY_COMPARE(controller.selectedNote(), 1);
        QVERIFY(chart().contains("1/3,"));
        QSignalSpy history(&controller, &VisualChartEditorController::historyRequested);
        QTest::keySequence(&window, QKeySequence::Undo);
        QCOMPARE(history.size(), 1);
    }
};

QTEST_MAIN(VisualChartEditorControllerSpec)
#include "VisualChartEditorControllerSpec.moc"
