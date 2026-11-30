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

    void trackAppearance()
    {
        const QString chart = "(120){4}1x/3h[4:1],2b/5,3,,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 2);
        TimelineQuickModel parser;
        QVERIFY(parser.rebuildFromText(chart, 1.25));
        TimelineQuickStateBridge bridge;
        bridge.setTimelineData(parser.snapshot());
        auto audio = std::make_shared<waveform::WaveformData>();
        audio->durationSeconds = 4;
        waveform::WaveformLevel level{0.0625, QVector<waveform::WaveformColumn>(64, {0, 0.04f})};
        level.columns[26].max = 0.25f; // Strong transient near the end of the first slot.
        audio->levels.append(level);
        bridge.setWaveformData(audio);
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&bridge)}, {"rowGap", 40},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"panelColor", "black"},
            {"lineColor", "gray"}, {"accent", "cyan"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(360, 400);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const int y = qRound(tracks->property("lockY").toDouble());
        QVERIFY(y >= window.height() * 0.80 && y <= window.height() * 0.85);
        const auto pixel = [](const QImage& image, int x, int y) {
            return image.pixelColor(qRound(x * image.devicePixelRatio()), qRound(y * image.devicePixelRatio()));
        };
        QImage image;
        QTRY_VERIFY(!(image = window.grabWindow()).isNull() && pixel(image, 53, y - 3) == QColor("#ffd640"));
        // The subpixel-aligned white outline blends slightly with the underlying canvas.
        const QColor exStroke = pixel(image, 53, y - 8);
        QVERIFY(exStroke.lightness() > 210 && exStroke.saturation() < 20);
        QCOMPARE(pixel(image, 93, y - 43), QColor("#ff7043"));
        QCOMPARE(pixel(image, 133, y - 83), QColor("#ff82af"));
        QCOMPARE(pixel(image, 195, y + 1), QColor("#ef5364"));
        QCOMPARE(pixel(image, 45, y - 13), QColor(Qt::black));
        const QColor pulse = pixel(image, 45, y - 29);
        QCOMPARE(pulse, pixel(image, 355, y - 29));
        QVERIFY(pulse.green() > pulse.red() && pulse.green() > 35 && pulse.green() < 110);
        const auto revision = document.documentRevision();
        tracks->setProperty("subdivision", 8);
        const QColor oldGrid = pixel(image, 195, y - 20);
        QTRY_VERIFY(pixel(window.grabWindow(), 195, y - 20) != oldGrid);
        QCOMPARE(document.documentRevision(), revision);
    }

    void workspaceControls()
    {
        TimelineQuickStateBridge timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1040}, {"height", 800}});
        QVERIFY(area);
        QQmlComponent windowComponent(&engine);
        windowComponent.setData("import QtQuick\nWindow {}", {});
        std::unique_ptr<QQuickWindow> qmlWindow(qobject_cast<QQuickWindow*>(windowComponent.create()));
        QVERIFY2(qmlWindow, qPrintable(windowComponent.errorString()));
        auto& window = *qmlWindow;
        QQmlComponent toolbarComponent(&engine);
        toolbarComponent.setData("import MiaCode.UI\nMainToolBar {}", {});
        std::unique_ptr<QQuickItem> toolbar(qobject_cast<QQuickItem*>(toolbarComponent.createWithInitialProperties({
            {"hostWindow", QVariant::fromValue(&window)}, {"windowChrome", QVariant::fromValue<QObject*>(nullptr)},
            {"width", 1040}})));
        QVERIFY2(toolbar, qPrintable(toolbarComponent.errorString()));
        toolbar->setParentItem(window.contentItem());
        auto* toggle = toolbar->findChild<QQuickItem*>("visualCodeToggle");
        auto* exit = toolbar->findChild<QQuickItem*>("visualExit");
        QVERIFY(toggle && exit && !toggle->isVisible() && !exit->isVisible());
        toolbar->setProperty("visualWorkspace", QVariant::fromValue(area.get()));
        QVERIFY(toggle->isVisible() && exit->isVisible());
        window.resize(1040, 800 + qCeil(toolbar->height()));
        area->setY(toolbar->height());
        area->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* code = area->findChild<QQuickItem*>("visualCodeHost");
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
        auto* left = findItem(findItem, area.get(), "visualTransform_mirror_lr");
        auto* up = findItem(findItem, area.get(), "visualTransform_mirror_ud");
        auto* counter = findItem(findItem, area.get(), "visualTransform_rotate_ccw_45");
        QVERIFY(rotate && left && up && counter);
        QCOMPARE(center(left).y(), center(up).y());
        QCOMPARE(center(rotate).y(), center(counter).y());
        QCOMPARE(center(left).x(), center(rotate).x());
        QVERIFY(center(up).x() > center(left).x() && center(rotate).y() > center(left).y());
        auto* tracks = area->findChild<QQuickItem*>("visualChartTracks");
        QVERIFY(tracks);
        const int slotCount = controller.slotCount();
        const auto revision = document.documentRevision();
        for (int division : {4, 8, 12, 16, 24, 32}) {
            auto* button = findItem(findItem, area.get(), "visualSubdivision_" + QString::number(division));
            QVERIFY(button);
            QTest::mouseClick(&window, Qt::LeftButton, {}, center(button));
            QCOMPARE(tracks->property("subdivision").toInt(), division);
            QVERIFY(button->property("selected").toBool());
        }
        QCOMPARE(controller.slotCount(), slotCount);
        QCOMPARE(document.documentRevision(), revision);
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
        QCOMPARE(bridge.subdivisionGuides(1.25, 1.75, 4), QVariantList{1.25});
        QCOMPARE(bridge.subdivisionGuides(1.25, 1.75, 8), (QVariantList{1.25, 1.50}));
        QCOMPARE(bridge.subdivisionGuides(1.75, 2.25, 16), (QVariantList{1.75, 1.875, 2.0, 2.125}));
        QCOMPARE(bridge.subdivisionGuides(3.0, 3.5, 8), (QVariantList{3.0, 3.25, 3.375}));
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
