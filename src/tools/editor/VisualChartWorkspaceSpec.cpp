#include "app/ui/editor/ScintillaEditorBridge.h"
#include "timeline/TimelineQuickModel.h"
#include "timeline/quick/TimelineQuickStateBridge.h"
#include "tools/ui/TestDocumentBridge.h"

#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <memory>

using namespace miacode;
using namespace miacode::ui;

class VisualChartWorkspaceSpec final : public QObject
{
    Q_OBJECT
    ChartWorkspace workspace;
    ChartWorkspaceFileService files{workspace};
    AnalysisService analysis{workspace};
    ShellNotifications notifications;
    UiRequestService requests;
    test::TestDocumentBridge backend;
    DocumentBridge* port = &backend;
    PreviewSurface* preview = nullptr;
    DocumentModel document{notifications, workspace, files, analysis, requests, port, preview};
    VisualChartEditorController controller{workspace, analysis};
    QQmlEngine engine;
    std::unique_ptr<ScintillaEditorBridge> source;

    std::unique_ptr<QQuickItem> surface(const QString& name, QVariantMap properties)
    {
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QStringLiteral(MIACODE_SOURCE_ROOT "/src/app/ui/editor/") + name + ".qml"));
        properties.insert("controller", QVariant::fromValue(&controller));
        auto* item = qobject_cast<QQuickItem*>(component.createWithInitialProperties(properties));
        if (!item) qWarning().noquote() << component.errorString();
        return std::unique_ptr<QQuickItem>(item);
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        engine.addImportPath(QStringLiteral(MIACODE_QML_SPEC_IMPORT_ROOT));
        qmlRegisterType<ScintillaEditorBridge>("WorkspaceSpec", 1, 0, "SourceEditor");
        QQmlComponent component(&engine);
        component.setData("import WorkspaceSpec 1.0\nSourceEditor { visible: false; navigationVisible: false }", {});
        source.reset(qobject_cast<ScintillaEditorBridge*>(component.create()));
        QVERIFY2(source, qPrintable(component.errorString()));
        source->setDocumentSession(&document);
        source->setVisualChartController(&controller);
    }

    void init()
    {
        controller.setEnabled(false);
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=(120){4}12/3h[4:1]/7x,,8,", {}, 5).accepted);
        controller.setPlayhead(1.25);
        controller.setEnabled(true);
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(source->editorText(), document.chartText());
    }

    void slotTransform_data()
    {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("spelling");
        QTest::newRow("horizontal") << "mirror_lr" << "87/3h[4:1]/2x";
        QTest::newRow("vertical") << "mirror_ud" << "43/3h[4:1]/6x";
        QTest::newRow("clockwise") << "rotate_cw_45" << "23/3h[4:1]/8x";
        QTest::newRow("counterclockwise") << "rotate_ccw_45" << "81/3h[4:1]/6x";
    }
    void slotTransform()
    {
        QFETCH(QString, action);
        QFETCH(QString, spelling);
        const QString original = document.chartText();
        const QString expected = QString(original).replace("12/3h[4:1]/7x", spelling);
        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        controller.transformSlot(action);
        QCOMPARE(document.chartText(), expected);
        QCOMPARE(source->editorText(), expected);
        QCOMPARE(edits.size(), 1);
        QCOMPARE(document.documentRevision(), revision + 1);
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), original);
        QVERIFY(!source->canUndo());
        controller.requestHistory(true);
        QCOMPARE(document.chartText(), expected);
    }

    void linkedMouseSurfaces()
    {
        TimelineQuickStateBridge bridge;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&bridge)}, {"rowGap", 40},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"panelColor", "black"},
            {"lineColor", "gray"}, {"accent", "cyan"}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        QVERIFY(tracks && disc);
        QQuickWindow window;
        window.resize(760, 400);
        tracks->setParentItem(window.contentItem());
        disc->setParentItem(window.contentItem());
        disc->setX(360);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const int y = qRound(tracks->property("lockY").toDouble());
        const auto key = [&](int lane) {
            const auto field = controller.playfield({400,400}, 1);
            return disc->mapToScene(controller.targetCenter(field, lane, {})).toPoint();
        };
        QTest::mouseClick(&window, Qt::LeftButton, {}, {60, y});
        QCOMPARE(controller.selectedNote(), 0);
        const QString original = document.chartText();
        QTest::mouseClick(&window, Qt::RightButton, {}, key(1));
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(document.chartText(), QString(original).replace("12/", "2/"));
        controller.requestHistory(false);
        QTRY_COMPARE(controller.notes().size(), 4);
        QTest::mouseClick(&window, Qt::RightButton, {}, {100, y});
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(document.chartText(), QString(original).replace("12/", "1/"));
        QTest::mouseClick(&window, Qt::RightButton, {}, key(3));
        QCOMPARE(document.chartText(), QString(original).replace("12/", "1/"));
        const auto revision = document.documentRevision();
        QTest::mousePress(&window, Qt::LeftButton, {}, {60, y});
        QTest::mouseMove(&window, {260, y});
        QTRY_COMPARE(controller.dragKey(), 6);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, {260, y});
        QTRY_COMPARE(controller.selectedNote(), 0);
        QVERIFY(document.chartText().contains("6/3h"));
        QCOMPARE(document.documentRevision(), revision + 1);
        controller.requestHistory(false);
        QTRY_COMPARE(controller.slotId(), 0);
        controller.seekSlot(1);
        controller.toggleModifier("b");
        controller.toggleModifier("x");
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mouseClick(&window, Qt::LeftButton, {}, {180, y});
        QTRY_COMPARE(controller.selectedNote(), 3);
        QVERIFY(document.chartText().contains(",4bx,"));
        QCOMPARE(edits.size(), 1);
        controller.requestHistory(false);
        QVERIFY(document.chartText().contains(",,8,"));
        QTRY_COMPARE(controller.slotId(), 1);
        controller.seekSlot(0);
        QTest::mousePress(&window, Qt::RightButton, {}, key(1));
        document.setChartText("(150){4}67,");
        QTRY_COMPARE(controller.notes().size(), 2);
        QTest::mouseRelease(&window, Qt::RightButton, {}, key(1));
        QCOMPARE(document.chartText(), QString("(150){4}67,"));
        QCOMPARE(edits.size(), 1);
    }

    void workspaceControls()
    {
        TimelineQuickStateBridge timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1040}, {"height", 800}});
        QVERIFY(area);
        QQuickWindow window;
        window.resize(1040, 800);
        area->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* code = area->findChild<QQuickItem*>("visualCodeHost");
        auto* toggle = area->findChild<QQuickItem*>("visualCodeToggle");
        QVERIFY(code && toggle);
        QVERIFY(!code->isVisible());
        const auto center = [](QQuickItem* item) { return item->mapToScene(item->boundingRect().center()).toPoint(); };
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(toggle));
        QTRY_VERIFY(code->isVisible());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(toggle));
        QTRY_VERIFY(!code->isVisible());
        // Closing the code pane schedules a layout pass. Hit-test the controls
        // at their final positions, as a user would after the next frame.
        QSignalSpy frame(&window, &QQuickWindow::frameSwapped);
        window.update();
        QTRY_VERIFY(!frame.isEmpty());
        // Repeater delegates are visual children of the layout.
        auto findItem = [](auto&& self, QQuickItem* parent, const QString& name) -> QQuickItem* {
            if (parent->objectName() == name) return parent;
            for (auto* child : parent->childItems())
                if (auto* match = self(self, child, name)) return match;
            return nullptr;
        };
        auto* rotate = findItem(findItem, area.get(), "visualTransform_rotate_cw_45");
        QVERIFY(rotate);
        const QString original = document.chartText();
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(rotate));
        QTRY_COMPARE(document.chartText(), QString(original).replace("12/3h[4:1]/7x", "23/3h[4:1]/8x"));
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        QTRY_COMPARE(controller.slotId(), 0);
        auto* check = findItem(findItem, area.get(), "visualModifier_b");
        QVERIFY(check);
        const bool previous = controller.defaultBreak();
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(check));
        QCOMPARE(controller.defaultBreak(), !previous);
        auto* exit = area->findChild<QQuickItem*>("visualExit");
        QVERIFY(exit);
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(exit));
        QVERIFY(!controller.enabled());
    }

    void timelineTimingAndWaveform()
    {
        TimelineQuickModel parser;
        QVERIFY(parser.rebuildFromText("(120){4}1,2,3,4,(240){8}5,6,", 1.25));
        TimelineQuickStateBridge bridge;
        bridge.setTimelineData(parser.snapshot());
        QCOMPARE(bridge.musicalPosition(1.75).value("beat").toDouble(), 2.0);
        const auto next = bridge.musicalPosition(3.25);
        QCOMPARE(next.value("measure").toInt(), 2);
        QCOMPARE(next.value("bpm").toDouble(), 240.0);
        auto audio = std::make_shared<waveform::WaveformData>();
        audio->durationSeconds = 1;
        audio->levels.append({0.25, {{0,0.2f}, {0,0.2f}, {-0.8f,0}, {-0.8f,0}}});
        bridge.setWaveformData(audio);
        const auto peaks = bridge.waveformPeaks(0, 1, 4);
        QCOMPARE(peaks.size(), 4);
        QVERIFY(peaks.first().toDouble() < peaks.last().toDouble());
    }
};

QTEST_MAIN(VisualChartWorkspaceSpec)
#include "VisualChartWorkspaceSpec.moc"
