#include "app/ui/editor/ScintillaEditorBridge.h"
#include "app/ui/preview/NoteImageProvider.h"
#include "timeline/model/Model.h"
#include "timeline/view/State.h"
#include "tools/ui/TestDocumentBridge.h"

#include "app/ui/drop/ChartDropBridge.h"

#include <QClipboard>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFontDatabase>
#include <QMimeData>
#include <QPointer>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTranslator>
#include <QInputMethodEvent>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QQuickItemGrabResult>
#include <QSignalSpy>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTest>
#include <QWheelEvent>
#include <QQuickImageProvider>
#include <algorithm>
#include <cmath>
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
    QString skinDirectory = QStringLiteral(MIACODE_SOURCE_ROOT "/assets/skin/skinSD");
    QQmlEngine engine;
    std::unique_ptr<ScintillaEditorBridge> source;

    std::unique_ptr<QQuickWindow> createWindow()
    {
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nWindow {}", {});
        return std::unique_ptr<QQuickWindow>(qobject_cast<QQuickWindow*>(component.create()));
    }

    static QQuickItem* findItem(QQuickItem* parent, const QString& name)
    {
        if (parent->objectName() == name) return parent;
        for (auto* child : parent->childItems())
            if (auto* item = findItem(child, name)) return item;
        return nullptr;
    }

    static int laneX(const QQuickItem* tracks, int lane)
    {
        return qRound(tracks->property("gutter").toReal() + (lane - 0.5) * tracks->property("laneWidth").toReal());
    }

    // Qt's offscreen backend may report DPR 1 on a physical-size grab. Sample
    // the center of the logical pixel using the actual buffer dimensions.
    static QColor framePixel(const QImage& image, const QQuickWindow& window, int x, int y)
    {
        if (image.isNull()) return {};
        return image.pixelColor(qFloor((x + 0.5) * image.width() / window.width()),
                                qFloor((y + 0.5) * image.height() / window.height()));
    }

    // The offscreen QtTest wheel helper sends the local point through the
    // native-pixel path, unlike mouseMove. Deliver logical coordinates to
    // the window so clicks and wheel steps exercise the very same target.
    static void wheelAt(QWindow* window, QPointF point, QPoint angle, QPoint pixels = {},
                        Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QWheelEvent event(point, window->mapToGlobal(point), pixels, angle,
                          QGuiApplication::mouseButtons(), modifiers, Qt::NoScrollPhase, false);
        // Flickable discards wheel samples with a zero or repeated timestamp.
        static quint64 timestamp = 0;
        event.setTimestamp(timestamp += 16);
        QCoreApplication::sendEvent(window, &event);
        QCoreApplication::processEvents();
    }

    static QRect visiblePixels(const QImage& image)
    {
        QRect bounds;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (image.pixelColor(x, y).alpha() > 8) bounds |= QRect(x, y, 1, 1);
        return bounds;
    }

    std::unique_ptr<QQuickItem> surface(const QString& name, QVariantMap properties)
    {
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QStringLiteral(MIACODE_SOURCE_ROOT "/src/app/ui/editor/") + name + ".qml"));
        properties.insert("controller", QVariant::fromValue(&controller));
        auto* item = qobject_cast<QQuickItem*>(component.createWithInitialProperties(properties));
        if (!item) qWarning().noquote() << component.errorString();
        return std::unique_ptr<QQuickItem>(item);
    }

public:
    static void initMain() { qputenv("QT_QUICK_CONTROLS_STYLE", "Basic"); }

public slots:
    void pauseTestTransport() { workspace.setPlaybackReadOnly(false); }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        registerNoteImageProvider(&engine, [this] { return skinDirectory; });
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
        workspace.setPlaybackReadOnly(false);
        controller.setEnabled(false);
        controller.setBoxSelectionMode(false);
        controller.setTool("tap");
        controller.setDurationPreset({});
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=(120){4}12/3h[4:1]/7x,,8,", {}, 5).accepted);
        controller.setPlayhead(1.25);
        controller.setEnabled(true);
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(source->editorText(), document.chartText());
    }

    void normalizationPreservesIncompleteSelectionAndUndoStack()
    {
        controller.setEnabled(false);
        const QString fragment = QStringLiteral("(120){4}1,2");
        const QString chart = fragment + QStringLiteral(",\nE");
        QVERIFY(workspace.openSource(QStringLiteral("&first=0\n&inote_5=") + chart, {}, 5).accepted);
        QTRY_COMPARE(source->editorText(), chart);
        const auto revision = document.documentRevision();
        source->select(0, fragment.size());
        QVERIFY(!source->applyNormalization({}));
        QCOMPARE(source->selectedText(), fragment);
        QCOMPARE(source->editorText(), chart);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(!source->canUndo());
        source->select(0, fragment.size() + 1);
        QVERIFY(source->applyNormalization({}));
        QVERIFY(source->canUndo());
        source->undo();
        QCOMPARE(document.chartText(), chart);
        QVERIFY(!source->canUndo());
    }

    void deferredChartDrop_data()
    {
        QTest::addColumn<bool>("dirty");
        QTest::addColumn<bool>("destroyBridge");
        QTest::newRow("open") << false << false;
        QTest::newRow("cancel-leave") << true << false;
        QTest::newRow("destroy-before-answer") << true << true;
    }

    void deferredChartDrop()
    {
        QFETCH(bool, dirty);
        QFETCH(bool, destroyBridge);
        QTemporaryDir dir;
        QFile file(dir.filePath("maidata.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("&title=second\n&inote_5=(120){4}7,\n") > 0);
        file.close();
        if (dirty) document.setChartText("(120){4}8,");
        const auto original = document.chartText();
        QObject target;
        int answered = 0, completed = 0;
        auto bridge = std::make_unique<ChartDropBridge>(target, [] {},
            [&](const QStringList& paths, quint64 id, quint64 generation, ChartDropBridge::Completion done) {
                document.handleDroppedFile(paths.first(), [&, done, id, generation] {
                    ++answered;
                    done({id, generation, true, true});
                });
            }, [&](const ChartDropResult&) { ++completed; });
        QSignalSpy choice(&requests, &UiRequestService::choiceRequested);
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(file.fileName())});
        QDropEvent drop({}, Qt::CopyAction, &mime, Qt::LeftButton, {});
        QCoreApplication::sendEvent(&target, &drop);
        QVERIFY(drop.isAccepted());
        if (dirty) {
            QVERIFY(bridge->busy());
            QCOMPARE(choice.size(), 1);
            if (destroyBridge) bridge.reset();
            requests.submitChoiceResult(choice.first().first().toString(), "cancel");
            QCOMPARE(document.chartText(), original);
        } else {
            QCOMPARE(workspace.snapshot().filePath, file.fileName());
            QCOMPARE(workspace.document().title, "second");
        }
        QCOMPARE(answered, 1);
        QCOMPARE(completed, destroyBridge ? 0 : 1);
        QVERIFY(!bridge || !bridge->busy());
    }

    void unusableSelectionKeepsSourceAndClipboard_data()
    {
        QTest::addColumn<QString>("chart");
        QTest::addColumn<int>("count");
        QTest::newRow("unrepresentable relative beat")
            << QStringLiteral("(120){379}1,{373}2,{367}3,{359}4,{353}5,{349}6,{347}7,{337}8,{4}1,2,3,\nE") << 11;
        QTest::newRow("paste budget")
            << QStringLiteral("(120){16}") + QStringLiteral("1h[16:1],2h[16:1],3h[16:1],4h[16:1],").repeated(1821)
                + QStringLiteral("\nE") << 7284;
    }

    void unusableSelectionKeepsSourceAndClipboard()
    {
        QFETCH(QString, chart);
        QFETCH(int, count);
        QVERIFY(workspace.openSource("&first=0\n&inote_5=" + chart, {}, 5).accepted);
        QTRY_COMPARE(controller.slotCount(), count);
        controller.selectAllNotes();
        const auto ids = controller.boxNotes();
        QCOMPARE(ids.size(), count);
        const auto revision = document.documentRevision();
        auto* clipboard = QGuiApplication::clipboard();
        clipboard->setText("keep");
        QSignalSpy warning(&controller, &VisualChartEditorController::pasteTooLarge);
        for (bool cut : {false, true}) {
            controller.copyBox(cut);
            QCOMPARE(warning.size(), 1);
            warning.clear();
            QCOMPARE(clipboard->text(), "keep");
            QCOMPARE(controller.boxNotes(), ids);
            QCOMPARE(document.chartText(), chart);
            QCOMPARE(document.documentRevision(), revision);
            QVERIFY(!source->canUndo());
        }
    }

    void invalidTailTempoDoesNotAffectTheEditablePrefix()
    {
        const QString chart = "(120){379}1,{373}2,{367}3,{359}4,{353}5,{349}6,{347}7,{337}8,(180){4}1,2,3,\nE";
        QVERIFY(workspace.openSource("&first=0\n&inote_5=" + chart, {}, 5).accepted);
        QTRY_COMPARE(controller.slotCount(), 11);
        controller.seekSlot(0);
        controller.selectBox(controller.mapEpoch(), {0});
        controller.copyBox(false);
        controller.pasteBox();
        QVERIFY(controller.pastePending());
        QCOMPARE(controller.pasteRows().size(), 1);
        QCOMPARE(controller.pasteRows().first().toMap()["second"].toDouble(), 0.0);
        controller.cancelPlacement();
        controller.pressSlot(10, 10, 3);
        controller.release(3);
        QSignalSpy blocked(&controller, &VisualChartEditorController::placementBlocked);
        controller.copyBox(true);
        QCOMPARE(blocked.size(), 1);
        QCOMPARE(document.chartText(), chart);
        QVERIFY(!source->canUndo());
    }

    void sparsePasteIsOneUndoOrNoEdit_data()
    {
        QTest::addColumn<bool>("extreme");
        QTest::newRow("segmented") << false;
        QTest::newRow("over-budget") << true;
    }

    void sparsePasteIsOneUndoOrNoEdit()
    {
        QFETCH(bool, extreme);
        const auto original = document.chartText();
        const auto revision = document.documentRevision();
        auto* mime = new QMimeData;
        const QByteArray last = extreme ? "131000000001" : "13101";
        mime->setData("application/x-miacode-chart-selection",
                      R"([["0","1","5"],["1","127","6"],[")" + last + R"(","131","7"]])");
        QGuiApplication::clipboard()->setMimeData(mime);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QSignalSpy rejected(&controller, &VisualChartEditorController::pasteTooLarge);
        controller.pasteBox();
        QVERIFY(controller.pastePending());
        controller.confirmPaste();
        QCOMPARE(rejected.size(), extreme ? 1 : 0);
        QCOMPARE(edits.size(), extreme ? 0 : 1);
        if (extreme) {
            QCOMPARE(document.chartText(), original);
            QCOMPARE(document.documentRevision(), revision);
            QVERIFY(!source->canUndo());
            controller.cancelPlacement();
        } else {
            const auto after = document.chartText();
            QVERIFY(after != original);
            QCOMPARE(document.documentRevision(), revision + 1);
            source->undo();
            QCOMPARE(document.chartText(), original);
            source->redo();
            QCOMPARE(document.chartText(), after);
        }
    }

    void discardDuringPlayback_data()
    {
        QTest::addColumn<bool>("wholeDocument");
        QTest::addColumn<QString>("choice");
        QTest::addColumn<QString>("pauseResult");
        QTest::newRow("discard-document") << true << QString("discard") << QString("paused");
        QTest::newRow("discard-tab") << false << QString("discard") << QString("paused");
        QTest::newRow("keep-playing") << true << QString("cancel") << QString("playing");
        QTest::newRow("still-locked") << true << QString("discard") << QString("playing");
        QTest::newRow("edited-during-pause") << false << QString("discard") << QString("changed");
    }

    void discardDuringPlayback()
    {
        QFETCH(bool, wholeDocument);
        QFETCH(QString, choice);
        QFETCH(QString, pauseResult);
        const auto saved = document.chartText();
        document.setChartText("(120){4}8,");
        QVERIFY(workspace.isDirty());
        workspace.setPlaybackReadOnly(true);
        QObject transport;
        connect(&document, &DocumentModel::pauseForDiscardRequested, &transport, [&] {
            if (pauseResult == "playing") return;
            workspace.setPlaybackReadOnly(false);
            if (pauseResult == "changed") document.setChartText("(120){4}6,");
        });
        QSignalSpy pauses(&document, &DocumentModel::pauseForDiscardRequested);
        QSignalSpy ask(&requests, &UiRequestService::choiceRequested);
        QSignalSpy closed(&document, &DocumentModel::difficultyCloseAccepted);
        int leave = -1;
        if (wholeDocument) document.requestLeaveDocument([&](bool ok) { leave = int(ok); });
        else document.requestCloseDifficulty(5);
        QCOMPARE(ask.size(), 1);
        requests.submitChoiceResult(ask.first().first().toString(), choice);
        if (!wholeDocument) leave = closed.count();
        const bool discarded = pauseResult == "paused";
        QCOMPARE(leave, int(discarded));
        QCOMPARE(pauses.count(), int(choice == "discard"));
        QCOMPARE(document.playbackReadOnly(), pauseResult == "playing");
        QCOMPARE(workspace.isDirty(), !discarded);
        QCOMPARE(document.chartText(), discarded ? saved : pauseResult == "changed"
            ? QStringLiteral("(120){4}6,") : QStringLiteral("(120){4}8,"));
    }

    void playbackDiscardsQueuedTouchPadClick()
    {
        EditorSyncController sync;
        sync.setEditorReadiness(5, 1, true);
        sync.setEditorContext(5, 1, 9, 4, false, false, 1, 5, false);
        QSignalSpy clicks(&sync, &EditorSyncController::touchPadAuthoringRequested);
        QVERIFY(sync.requestTouchPadAuthoring("A1", ','));
        sync.setTouchPadReadOnly(true);
        QVERIFY(!sync.requestTouchPadAuthoring("A2", ','));
        sync.setTouchPadReadOnly(false);
        QVERIFY(sync.requestTouchPadAuthoring("B7", ','));
        QTRY_COMPARE(clicks.size(), 1);
        QCOMPARE(clicks.first().first().toString(), "B7");
    }

    void playbackDiscardsDragAndProtectsHistory()
    {
        const auto original = document.chartText();
        controller.selectBox(controller.mapEpoch(), {0, 1, 3});
        controller.transformSelected("rotate_cw_45");
        QTRY_COMPARE(controller.slotId(), 0);
        const auto edited = document.chartText();
        QVERIFY(edited != original && source->canUndo());
        controller.press(0, 2);
        controller.move(5);
        QCOMPARE(controller.dragKey(), 5);

        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QSignalSpy history(&controller, &VisualChartEditorController::historyRequested);
        workspace.setPlaybackReadOnly(true);
        QVERIFY(controller.playbackReadOnly() && source->property("readonly").toBool());
        QCOMPARE(controller.dragKey(), 0);
        controller.removeSelected();
        controller.toggleModifier("b");
        controller.transformSelected("mirror_lr");
        controller.setStartBpm(155);
        controller.setPointBpm(145);
        controller.setOffset(3);
        controller.press(0, 2);
        controller.releaseDelete();
        controller.setPlayhead(1.75);
        QCOMPARE(controller.slotId(), 1);
        controller.press(-1, 6);
        controller.release(6);
        controller.requestHistory(false);
        source->undo();
        document.setMetadataFirst("4");
        document.setChartText("8,");
        QVERIFY(!workspace.replaceSource("&inote_5=7,").accepted);
        QKeyEvent typed(QEvent::KeyPress, Qt::Key_5, Qt::NoModifier, "5");
        QCoreApplication::sendEvent(source.get(), &typed);
        QInputMethodEvent ime;
        ime.setCommitString("8");
        QCoreApplication::sendEvent(source.get(), &ime);
        QCOMPARE(history.size(), 0);
        QCOMPARE(edits.size(), 0);
        QCOMPARE(document.chartText(), edited);
        QCOMPARE(source->editorText(), edited);
        QCOMPARE(document.documentRevision(), revision);

        workspace.setPlaybackReadOnly(false);
        controller.release(5);
        QCOMPARE(edits.size(), 0);
        QVERIFY(!source->property("readonly").toBool());
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), original);
        controller.requestHistory(true);
        QCOMPARE(document.chartText(), edited);
    }

    void playbackLockFollowsDifficultyAndCancelsComposition()
    {
        QVERIFY(workspace.addDifficulty(6));
        QVERIFY(workspace.replaceDifficultyChart(6, "7,"));
        document.selectDifficulty(5);
        const auto original = document.chartText();
        QInputMethodEvent preedit("8", {});
        QCoreApplication::sendEvent(source.get(), &preedit);
        QVERIFY(source->imeComposing());
        QCOMPARE(document.chartText(), original);
        workspace.setPlaybackReadOnly(true);
        QVERIFY(!source->imeComposing());
        QCOMPARE(source->send(SCI_GETLENGTH), original.toUtf8().size());
        QCOMPARE(source->editorText(), original);
        QCOMPARE(document.chartText(), original);
        document.selectDifficulty(6);
        QCOMPARE(source->editorText(), "7,");
        QVERIFY(source->property("readonly").toBool());
        document.selectDifficulty(5);
        QCOMPARE(source->editorText(), original);
        QVERIFY(source->property("readonly").toBool());
        workspace.setPlaybackReadOnly(false);
        document.selectDifficulty(6);
        QVERIFY(!source->property("readonly").toBool());
        document.setChartText("8,");
        QCOMPARE(source->editorText(), "8,");
    }

    void selectedTransform_data()
    {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("spelling");
        QTest::newRow("horizontal") << "mirror_lr" << "87/3h[4:1]/2x";
        QTest::newRow("vertical") << "mirror_ud" << "43/3h[4:1]/6x";
        QTest::newRow("half turn") << "rotate_180" << "56/3h[4:1]/3x";
        QTest::newRow("clockwise") << "rotate_cw_45" << "23/3h[4:1]/8x";
        QTest::newRow("counterclockwise") << "rotate_ccw_45" << "81/3h[4:1]/6x";
    }
    void selectedTransform()
    {
        QFETCH(QString, action);
        QFETCH(QString, spelling);
        const QString original = document.chartText();
        const QString expected = QString(original).replace("12/3h[4:1]/7x", spelling);
        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QVERIFY(!controller.transformSelected(action));
        QCOMPARE(edits.size(), 0);
        QCOMPARE(document.chartText(), original);
        controller.selectBox(controller.mapEpoch(), {0, 1, 3});
        QVERIFY(!controller.transformSelected("clear_complete_elements"));
        QVERIFY(controller.transformSelected(action));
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

    void rotateSharedArcKeepsTravelDirection()
    {
        const QString original = "(136){8}1b-5-3[8:2]*>7[8:2]/Cf/B2,2h[8:2]/6x,";
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 4
                    && controller.notes()[1].toMap()["slideShape"].toString() == ">");
        controller.pressSlot(0, 1, 1);
        controller.release(0);
        const QRectF field(0, 0, 500, 500);
        const auto before = controller.slidePaths(field, 1, ">", 7).first().toList();
        const auto revision = document.documentRevision();
        QVERIFY(controller.transformSelected("rotate_180"));
        QTRY_VERIFY(controller.mapReady() && controller.selectedNote() == 1);
        QCOMPARE(document.chartText(), QString("(136){8}5b-1-7[8:2]*<3[8:2]/Cf/B2,2h[8:2]/6x,"));
        QCOMPARE(document.documentRevision(), revision + 1);
        const auto arc = controller.notes()[1].toMap();
        const auto after = controller.slidePaths(field, arc["key"].toInt(), arc["slideShape"].toString(),
                                                 arc["endKey"].toInt()).first().toList();
        QVERIFY(before.size() > 2);
        QCOMPARE(before.size(), after.size());
        for (int i = 0; i < before.size(); ++i)
            QVERIFY(QLineF(2 * field.center() - before[i].toPointF(), after[i].toPointF()).length() < 0.01);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), original);
    }

    void linkedMouseSurfaces()
    {
        timeline::view::State bridge;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&bridge)}, {"pixelsPerSecond", 80},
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
        QTest::mouseClick(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 1), y});
        QCOMPARE(controller.selectedNote(), 0);
        const QString original = document.chartText();
        QTest::mouseClick(&window, Qt::RightButton, {}, key(1));
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(document.chartText(), QString(original).replace("12/", "2/"));
        controller.requestHistory(false);
        QTRY_COMPARE(controller.notes().size(), 4);
        QTest::mouseClick(&window, Qt::RightButton, {}, {laneX(tracks.get(), 2), y});
        QTRY_COMPARE(controller.slotId(), 0);
        QCOMPARE(document.chartText(), QString(original).replace("12/", "1/"));
        QTest::mouseClick(&window, Qt::RightButton, {}, key(3));
        QTRY_COMPARE(document.chartText(), QString(original).replace("12/3h[4:1]/", "1/"));
        controller.requestHistory(false);
        QTRY_COMPARE(controller.notes().size(), 3);
        QCOMPARE(document.chartText(), QString(original).replace("12/", "1/"));
        const auto revision = document.documentRevision();
        QTest::mousePress(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 1), y});
        QTest::mouseMove(&window, {laneX(tracks.get(), 6), y});
        QTRY_COMPARE(controller.dragKey(), 6);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 6), y});
        QTRY_COMPARE(controller.selectedNote(), 0);
        QVERIFY(document.chartText().contains("6/3h"));
        QCOMPARE(document.documentRevision(), revision + 1);
        controller.requestHistory(false);
        QTRY_COMPARE(controller.slotId(), 0);
        controller.seekSlot(1);
        controller.toggleModifier("b");
        controller.toggleModifier("x");
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mouseClick(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 4), y});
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
        const QString chart = "(120){4}1x/3h[4:1],2bx/5,3,4-6-8[0.25##4:1],{32}1b,2x,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 2);
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText(chart, 1.25));
        timeline::view::State bridge;
        bridge.setTimelineData(parser.snapshot());
        auto audio = std::make_shared<waveform::WaveformData>();
        audio->durationSeconds = 4;
        waveform::WaveformLevel level{0.0625, QVector<waveform::WaveformColumn>(64, {0, 0.04f})};
        level.columns[26].max = 0.25f; // Strong transient near the end of the first slot.
        audio->levels.append(level);
        bridge.setWaveformData(audio);
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&bridge)}, {"pixelsPerSecond", 80},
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
        const auto pixel = [&window](const QImage& image, int x, int y) {
            return framePixel(image, window, x, y);
        };
        QImage image;
        // Verify the actual QML image provider and its composed EX sprites.
        const QStringList expected{"tap_each_ex", "hold_each", "tap_break_ex", "tap_each", "tap", "slide", "tap_break", "tap_ex"};
        auto* provider = static_cast<QQuickImageProvider*>(engine.imageProvider("noteicon"));
        const auto verifyHeads = [&] {
            const double laneWidth = tracks->property("laneWidth").toDouble();
            for (int i = 0; i < expected.size(); ++i) {
                if (expected.at(i).startsWith("hold")) {
                    auto* glyph = findItem(tracks.get(), "visualHoldSkin_" + QString::number(i));
                    QVERIFY(glyph);
                    QTRY_COMPARE(glyph->property("status").toInt(), 1);
                    QCOMPARE(glyph->property("source").toUrl().path(), "/strip/" + expected.at(i));
                    QVERIFY(!findItem(tracks.get(), "visualNote_" + QString::number(i))->isVisible());
                    continue;
                }
                auto* icon = findItem(tracks.get(), "visualNote_" + QString::number(i));
                QVERIFY(icon);
                QCOMPARE(icon->property("source").toUrl().path(), "/" + expected.at(i));
                QTRY_COMPARE(icon->property("status").toInt(), 1);
                QCOMPARE(icon->opacity() < 1, i == 5);
                QVERIFY(icon->width() >= 0.50 * laneWidth && icon->width() <= 0.55 * laneWidth);
                auto capture = icon->grabToImage(QSize(100, 100));
                QVERIFY(capture);
                QTRY_VERIFY(!capture->image().isNull());
                const auto image = capture->image();
                const auto box = visiblePixels(image);
                QVERIFY2(qMax(qreal(box.width()) / image.width(), qreal(box.height()) / image.height()) >= 0.94,
                         qPrintable(expected.at(i)));
                const QPointF offset = QRectF(box).center() - QRectF(image.rect()).center();
                QVERIFY(qAbs(offset.x()) * icon->width() / image.width() <= 1);
                QVERIFY(qAbs(offset.y()) * icon->height() / image.height() <= 1);
                const auto& map = analysis.parsedSnapshot().editMap;
                const auto& note = map.notes.at(i);
                const auto center = icon->mapToItem(tracks.get(), icon->boundingRect().center());
                QVERIFY(qAbs(center.x() - laneX(tracks.get(), note.key)) < 1);
                QVERIFY(qAbs(center.y() - (y - (map.beatSlots.at(note.slotId).second - 1.25) * 80)) < 1);
            }
        };
        verifyHeads();
        QVERIFY(provider->requestImage("tap_each_ex", nullptr, {}) != provider->requestImage("tap_each", nullptr, {}));
        QVERIFY(provider->requestImage("tap_break_ex", nullptr, {}) != provider->requestImage("tap_break", nullptr, {}));
        QTRY_VERIFY(!(image = window.grabWindow()).isNull() && pixel(image, 195, y + 1) == QColor("#ef5364"));
        const int gutter = tracks->property("gutter").toInt();
        const int span = qRound(tracks->property("touchLeft").toReal()) - gutter;
        const int centerX = gutter + span / 2;
        const int inside = qRound(span * 0.35);
        const int outside = qRound(span * 0.39);
        const QColor pulse = pixel(image, centerX - inside, y - 32);
        QCOMPARE(pulse, pixel(image, centerX + inside, y - 32));
        QVERIFY(pulse.green() > pulse.red() && pulse.green() > 35 && pulse.green() < 110);
        for (const int dx : {-outside, outside}) QCOMPARE(pixel(image, centerX + dx, y - 32), QColor(Qt::black));
        for (const int dy : {-26, -37}) QCOMPARE(pixel(image, centerX - inside, y + dy), QColor(Qt::black));
        const auto revision = document.documentRevision();
        tracks->setProperty("subdivision", 8);
        const QColor oldGrid = pixel(image, 195, y - 20);
        QTRY_VERIFY(pixel(window.grabWindow(), 195, y - 20) != oldGrid);
        const auto sd = provider->requestImage("tap", nullptr, {});
        QScopedValueRollback<QString> skin(skinDirectory, QStringLiteral(MIACODE_SOURCE_ROOT "/assets/skin/skinDX"));
        tracks->setProperty("iconSkinRevision", "dx");
        auto* tap = findItem(tracks.get(), "visualNote_4");
        QTRY_COMPARE(tap->property("source").toUrl().query(), "skin=dx");
        QTRY_COMPARE(tap->property("status").toInt(), 1);
        QVERIFY(sd != provider->requestImage("tap", nullptr, {}));
        verifyHeads();
        QCOMPARE(document.documentRevision(), revision);
    }

    void scrollingReusesItemsWithoutStaleHitTargets()
    {
        QTest::failOnWarning(QRegularExpression(".*VisualChartTracks.qml.*"));
        const auto chart = QStringLiteral("(120){4}")
            + QStringLiteral("1,2,3,4,5,6,7,8,").repeated(5)
            + QStringLiteral("4^6-2[4:1],2h[4:1],B4,Ch[4:1],5w1[4:1],6,7,8,")
            + QStringLiteral("1,2,3,4,5,6,7,8,").repeated(5);
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        const auto revision = document.documentRevision();
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)},
            {"pixelsPerSecond", 100}, {"width", 480}, {"height", 500}, {"ink", "white"},
            {"muted", "gray"}, {"lineColor", "gray"}, {"panelColor", "black"}, {"accent", "cyan"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(480, 500);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        QPointer<QQuickItem> firstImage = findItem(tracks.get(), "visualNote_0");
        QVERIFY(firstImage);
        const auto pan = [&](int slot) {
            tracks->setProperty("pannedSecond", 1.25 + 0.5 * slot);
            QCoreApplication::processEvents();
        };
        pan(40);
        QVERIFY(firstImage && firstImage->objectName() != "visualNote_0");
        QVERIFY(!findItem(tracks.get(), "visualNote_0"));
        QVERIFY(findItem(tracks.get(), "visualSlideLeg_40_1"));
        QVERIFY(findItem(tracks.get(), "visualHoldBody_41"));
        auto* pad = findItem(tracks.get(), "visualNote_42");
        QVERIFY(pad);
        const auto center = pad->mapToScene(pad->boundingRect().center());
        QVERIFY(qAbs(center.y() - tracks->property("lockY").toReal() + 100) < 0.5);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, center.toPoint());
        QTRY_COMPARE(controller.selectedNote(), 42);
        pan(63);
        QVERIFY(!findItem(tracks.get(), "visualSlideLeg_40_1"));
        QVERIFY(!findItem(tracks.get(), "visualHoldBody_41"));
        auto* tap = findItem(tracks.get(), "visualNote_63");
        QVERIFY(tap);
        const auto key = tap->mapToScene(tap->boundingRect().center());
        QVERIFY(qAbs(key.x() - laneX(tracks.get(), 8)) <= 1);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, key.toPoint());
        QTRY_COMPARE(controller.selectedNote(), 63);
        pan(0);
        QVERIFY(firstImage && firstImage == findItem(tracks.get(), "visualNote_0"));
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void gridAndHover()
    {
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"subdivision", 16},
            {"pixelsPerSecond", 120}, {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"},
            {"lineColor", "gray"}, {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(420, 400);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const qreal lockY = tracks->property("lockY").toReal();
        const int y = qRound(lockY);
        const int x = laneX(tracks.get(), 6);
        const auto colorAt = [&](int offset) {
            const auto frame = window->grabWindow();
            if (frame.isNull()) return QColor{};
            // Snap the original coordinate once. Rounding in logical pixels
            // first can miss a one-pixel guide on a fractional-scale screen.
            return frame.pixelColor(qRound(qreal(x) * frame.width() / window->width()),
                                    qRound((lockY - offset) * frame.height() / window->height()));
        };
        QTest::mouseMove(window.get(), QPoint(405, 45));
        QTRY_COMPARE(colorAt(240), QColor("#e9eef5"));
        QCOMPARE(colorAt(239), QColor("#e9eef5"));
        QCOMPARE(colorAt(60), QColor("#a3afbf"));
        QCOMPARE(colorAt(30), QColor("#537f90"));
        QCOMPARE(colorAt(15), QColor("#454e60"));
        tracks->setProperty("subdivision", 12);
        QTRY_COMPARE(colorAt(20), QColor("#716483"));
        const auto revision = document.documentRevision();
        auto* ghost = findItem(tracks.get(), "visualHoverGhost");
        QVERIFY(ghost && !ghost->isVisible());
        QTest::mouseMove(window.get(), QPoint(x + 4, y - 22));
        QTRY_VERIFY(ghost->isVisible());
        QCOMPARE(ghost->opacity(), 0.4);
        const auto center = ghost->mapToItem(tracks.get(), ghost->boundingRect().center());
        QVERIFY(qAbs(center.x() - x) <= 1 && qAbs(center.y() - (y - 20)) <= 1);
        if (!controller.defaultBreak()) controller.toggleModifier("b");
        if (!controller.defaultEx()) controller.toggleModifier("x");
        QTRY_COMPARE(ghost->property("source").toUrl().path(), "/tap_break_ex");
        QTest::mouseMove(window.get(), QPoint(405, 45));
        QTRY_VERIFY(!ghost->isVisible());
        QCOMPARE(document.documentRevision(), revision);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, QPoint(x + 4, y - 22));
        QVERIFY(!ghost->isVisible());
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, QPoint(x + 4, y - 22));
        QTRY_VERIFY(controller.mapReady() && document.chartText().contains("6bx"));
        const auto& map = analysis.parsedSnapshot().editMap;
        const auto tap = std::find_if(map.notes.cbegin(), map.notes.cend(), [](const auto& n) { return n.key == 6; });
        QVERIFY(tap != map.notes.cend());
        QVERIFY(map.beatSlots.at(tap->slotId).beat == simai::ChartBeat(1, 12));
    }

    void coincidentHeadTargets()
    {
        document.setChartText("(120){4}2h[4:1]/2,");
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 100},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(360, 400);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const int x = laneX(tracks.get(), 2);
        const int y = qRound(tracks->property("lockY").toDouble());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, QPoint(x - 4, y));
        QCOMPARE(controller.selectedNote(), 0);
        QTest::mouseClick(window.get(), Qt::RightButton, {}, QPoint(x - 4, y));
        QTRY_COMPARE(document.chartText(), "(120){4}2,");
        controller.requestHistory(false);
        QTRY_COMPARE(controller.notes().size(), 2);
        QTest::mouseClick(window.get(), Qt::RightButton, {}, QPoint(x + 4, y));
        QCOMPARE(document.chartText(), "(120){4}2h[4:1],");
    }

    void sustainDragAndTouchDisc()
    {
        document.setChartText("(120){4},(240){4}2,");
        QTRY_VERIFY(controller.mapReady() && controller.tempos().size() == 2);
        controller.setTool("hold");
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        QVERIFY(tracks && disc);
        QQuickWindow window;
        window.resize(760, 400);
        tracks->setParentItem(window.contentItem());
        disc->setParentItem(window.contentItem());
        disc->setX(360);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const int y = qRound(tracks->property("lockY").toReal());
        const int x = laneX(tracks.get(), 4);
        const auto original = document.chartText();
        QSignalSpy commits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mousePress(&window, Qt::LeftButton, {}, {x,y});
        QTest::mouseMove(&window, {x,y-120});
        QCOMPARE(document.chartText(), original);
        QCOMPARE(commits.count(), 0);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, {x,y-120});
        const QString held = "(120){4}4h[#0.75],(240){4}2,";
        QTRY_COMPARE(document.chartText(), held);
        QCOMPARE(commits.count(), 1);
        QTRY_VERIFY(controller.mapReady() && findItem(tracks.get(), "visualHoldTail_0"));
        auto* body = findItem(tracks.get(), "visualHoldBody_0");
        QVERIFY(body && qAbs(body->height()-120) < 1);
        QTest::mousePress(&window, Qt::LeftButton, {}, {x,y-120});
        QTest::mouseMove(&window, {x,y-80});
        QCOMPARE(document.chartText(), held);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, {x,y-80});
        QTRY_COMPARE(document.chartText(), "(120){4}4h[4:1],(240){4}2,");
        QCOMPARE(commits.count(), 2);
        disc->forceActiveFocus();
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), held);
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        QTRY_VERIFY(controller.mapReady());
        controller.setTool("touch");
        if (!controller.defaultFirework()) controller.toggleModifier("f");
        const auto field = controller.playfield({400,400}, 1);
        const auto pad = [&](const QString& id) { return disc->mapToScene(controller.targetCenter(field, 9, id)).toPoint(); };
        QTest::mouseMove(&window, pad("B4"));
        QTRY_COMPARE(disc->property("hoverPad").toString(), "B4");
        QTest::mouseClick(&window, Qt::LeftButton, {}, pad("B4"));
        QTRY_COMPARE(document.chartText(), "(120){4}B4f,(240){4}2,");
        QTRY_VERIFY(controller.mapReady());
        controller.setTool("touch_hold");
        controller.setDurationPreset("[8:1]");
        QTest::mouseClick(&window, Qt::LeftButton, {}, pad("C"));
        const QString chord = "(120){4}B4f/Chf[8:1],(240){4}2,";
        QTRY_COMPARE(document.chartText(), chord);
        QTRY_VERIFY(controller.mapReady());
        auto* firework = findItem(disc.get(), "visualFirework_0");
        QVERIFY(firework && firework->isVisible());
        auto* tail = findItem(tracks.get(), "visualHoldTail_1");
        QVERIFY(tail);
        const auto handle = tail->mapToScene(tail->boundingRect().center()).toPoint();
        QVERIFY(handle.x() >= tracks->property("touchLeft").toReal());
        QTest::mousePress(&window, Qt::LeftButton, {}, handle);
        QTest::mouseMove(&window, {handle.x(),y-80});
        QTest::mouseRelease(&window, Qt::LeftButton, {}, {handle.x(),y-80});
        QTRY_COMPARE(document.chartText(), "(120){4}B4f/Chf[4:1],(240){4}2,");
        disc->forceActiveFocus();
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chord);
        QTRY_VERIFY(controller.mapReady());
        QTest::mouseClick(&window, Qt::RightButton, {}, pad("B4"));
        QTRY_COMPARE(document.chartText(), "(120){4}Chf[8:1],(240){4}2,");
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chord);
        QTRY_VERIFY(controller.mapReady());
        tail = findItem(tracks.get(), "visualHoldTail_1");
        QVERIFY(tail);
        const auto stale = tail->mapToScene(tail->boundingRect().center()).toPoint();
        const int beforeStaleDrag = commits.count();
        QTest::mousePress(&window, Qt::LeftButton, {}, stale);
        QTest::mouseMove(&window, stale - QPoint(0,40));
        document.setChartText("(100){8}E3f,");
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, stale - QPoint(0,40));
        QCOMPARE(commits.count(), beforeStaleDrag);
        QCOMPARE(document.chartText(), "(100){8}E3f,");
    }

    void discSlideAndTimelineUndo()
    {
        const QString chart = "(120){4}7,(240){4}8,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.tempos().size(), 2);
        controller.setDivision(8);
        controller.seekGrid(1.5);
        QCOMPARE(controller.slotId(), -1);
        controller.setTool("slide");
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", 360}, {"height", 400}, {"subdivision", 8}, {"ink", "white"}, {"muted", "gray"},
            {"lineColor", "gray"}, {"accent", "cyan"}, {"panelColor", "black"}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        QVERIFY(tracks && disc);
        QQuickWindow window;
        window.resize(760, 400);
        tracks->setParentItem(window.contentItem());
        disc->setParentItem(window.contentItem());
        disc->setX(360);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto field = controller.playfield({400,400}, 1);
        const auto key = [&](int lane) { return disc->mapToScene(controller.targetCenter(field, lane, {})).toPoint(); };
        auto* preview = findItem(disc.get(), "visualSlidePreview");
        QVERIFY(preview);
        QSignalSpy commits(&controller, &VisualChartEditorController::transactionRequested);
        const auto stroke = [&](int end) {
            QTest::mousePress(&window, Qt::LeftButton, {}, key(1));
            QTest::mouseMove(&window, key(end));
        };
        stroke(5);
        QCOMPARE(preview->property("shape").toString(), "-");
        QVERIFY(!preview->property("paths").toList().isEmpty());
        QCOMPARE(commits.count(), 0);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, key(5));
        QTRY_COMPARE(controller.selectedNote(), 1);
        QCOMPARE(commits.count(), 1);
        const auto drawn = document.chartText();
        QVERIFY(drawn.contains("1-5[4:1]"));
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chart);
        QTRY_VERIFY(controller.mapReady());
        stroke(2);
        QCOMPARE(preview->property("shape").toString(), "^");
        QTest::mouseMove(&window, key(1));
        QCOMPARE(preview->property("shape").toString(), "<");
        QTest::mouseRelease(&window, Qt::LeftButton, {}, key(1));
        QTRY_COMPARE(controller.selectedNote(), 1);
        controller.setSlideEndpoints(1, 5);
        QTRY_VERIFY(controller.selectedNote() == 1 && document.chartText().contains("1<5"));
        controller.setSlideShape("w");
        QTRY_VERIFY(controller.selectedNote() == 1 && preview->property("paths").toList().size() == 3);
        const auto wifi = document.chartText();
        const auto beforeTail = controller.notes().last().toMap();
        auto* handle = findItem(tracks.get(), "visualHoldTail_1");
        QVERIFY(handle);
        const auto tail = handle->mapToScene(handle->boundingRect().center()).toPoint();
        const auto next = tail - QPoint(0, 40); // 0.25 s later, across the tempo change at 1.75.
        const int before = commits.count();
        QTest::mousePress(&window, Qt::LeftButton, {}, tail);
        QTest::mouseMove(&window, next);
        QCOMPARE(commits.count(), before);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, next);
        QTRY_VERIFY(document.chartText().contains("1w5[8:3]"));
        QTRY_COMPARE(controller.selectedNote(), 1);
        const auto afterTail = controller.notes().last().toMap();
        QCOMPARE(afterTail["second"], beforeTail["second"]);
        QCOMPARE(afterTail["traceSecond"], beforeTail["traceSecond"]);
        QCOMPARE(afterTail["endSecond"].toDouble(), beforeTail["endSecond"].toDouble() + 0.25);
        QCOMPARE(commits.count(), before + 1);
        disc->forceActiveFocus();
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), wifi);
        QTRY_VERIFY(controller.mapReady());
        const int y = qRound(tracks->property("lockY").toReal());
        QTest::mouseClick(&window, Qt::RightButton, {}, {laneX(tracks.get(), 1), y});
        QTRY_VERIFY(!document.chartText().contains("1w5"));
        disc->forceActiveFocus();
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), wifi);
        QTRY_VERIFY(controller.mapReady());
        stroke(5);
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.slotId() == -1);
        const int afterChange = commits.count();
        QTest::mouseRelease(&window, Qt::LeftButton, {}, key(5));
        QCOMPARE(commits.count(), afterChange);
        QCOMPARE(document.chartText(), chart);
        controller.setDivision(4);
    }

    void discSegmentsAndSlideDeletion()
    {
        const QString chart = "(120){4}8/1-5-3[4:1]*-7[8:1]/2,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 4);
        controller.pressSlot(0, 1, 1);
        controller.release(0);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 410}, {"height", 410}});
        timeline::view::State timeline;
        auto panel = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)}, {"width", 1100}, {"height", 900}});
        QVERIFY(disc && panel);
        QQuickWindow window;
        window.resize(410, 410);
        disc->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const auto field = controller.playfield({410, 410}, 1.0);
        const auto pick = [&](int start, int end) {
            const auto paths = controller.slidePaths(field, start, "-", end);
            QVERIFY(!paths.isEmpty());
            const auto line = paths.first().toList();
            QVERIFY(!line.isEmpty());
            QTest::mouseClick(&window, Qt::LeftButton, {}, line[line.size() / 2].toPointF().toPoint());
        };
        pick(5, 3);
        QCOMPARE(controller.selectedNote(), 1);
        QCOMPARE(controller.segmentIndex(), 1);
        QVERIFY(findItem(panel.get(), "visualSegment_1")->property("selected").toBool());
        pick(1, 7);
        QCOMPARE(controller.selectedNote(), 2);
        QCOMPARE(controller.segmentIndex(), 0);
        QCOMPARE(edits.count(), 0);

        for (const QString name : {"visualDiscHeadAnchor", "visualDiscTailAnchor"}) {
            auto* anchor = findItem(disc.get(), name);
            QVERIFY(anchor && anchor->isVisible() && anchor->property("draggable").toBool());
        }
        auto* dropBranch = findItem(panel.get(), "visualRemoveBranch");
        QVERIFY(dropBranch && dropBranch->isVisible() && QMetaObject::invokeMethod(dropBranch, "click"));
        QTRY_COMPARE(document.chartText(), "(120){4}8/1-5-3[4:1]/2,");
        QCOMPARE(edits.count(), 1);
        controller.requestHistory(false);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == chart);
        controller.pressSlot(0, 2, 1);
        controller.release(0);
        auto* dropGroup = findItem(panel.get(), "visualDeleteSlide");
        QVERIFY(dropGroup && dropGroup->isVisible() && QMetaObject::invokeMethod(dropGroup, "click"));
        QTRY_COMPARE(document.chartText(), "(120){4}8/2,");
        QCOMPARE(edits.count(), 2);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void complexDiscGestures()
    {
        const QString original = "(120){4}1-3[4:1]/8,";
        document.setChartText(original);
        controller.setTool("slide");
        QTRY_COMPARE(controller.notes().size(), 2);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        QVERIFY(disc);
        QQuickWindow window;
        window.resize(400, 400);
        disc->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto field = controller.playfield({400,400}, 1);
        const auto key = [&](int k) { return controller.targetCenter(field, k, {}).toPoint(); };
        const auto stroke = [&](int from, int to) {
            const auto before = document.documentRevision();
            QTest::mousePress(&window, Qt::LeftButton, {}, key(from));
            QTest::mouseMove(&window, key(to));
            QCOMPARE(document.documentRevision(), before);
            QTest::mouseRelease(&window, Qt::LeftButton, {}, key(to));
            QTRY_COMPARE(document.documentRevision(), before + 1);
        };
        stroke(1,5);
        const QString shared = "(120){4}1-3[4:1]*-5[4:1]/8,";
        QTRY_COMPARE(document.chartText(), shared);
        QTRY_COMPARE(controller.selectedNote(), 1);
        stroke(5,7);
        QTRY_COMPARE(document.chartText(), "(120){4}1-3[4:1]*-5-7[4:1]/8,");
        QTRY_COMPARE(controller.segmentIndex(), 1);
        controller.setSlideShape("p");
        QTRY_VERIFY(controller.mapReady() && document.chartText().contains("*-5p7"));
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_VERIFY(controller.mapReady() && document.chartText().contains("*-5-7"));
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == shared);
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
    }

    void singleSelectionClipboard_data()
    {
        QTest::addColumn<int>("id");
        QTest::addColumn<QString>("spelling");
        QTest::addColumn<QString>("remaining");
        QTest::newRow("first branch") << 0 << QStringLiteral("1bx-3b[4:1]") << QStringLiteral("1bx>6[8:1]/4/Cf");
        QTest::newRow("second branch") << 1 << QStringLiteral("1bx>6[8:1]") << QStringLiteral("1bx-3b[4:1]/4/Cf");
        QTest::newRow("tap") << 2 << QStringLiteral("4") << QStringLiteral("1bx-3b[4:1]*>6[8:1]/Cf");
        QTest::newRow("touch") << 3 << QStringLiteral("Cf") << QStringLiteral("1bx-3b[4:1]*>6[8:1]/4");
    }

    void singleSelectionClipboard()
    {
        QFETCH(int, id);
        QFETCH(QString, spelling);
        QFETCH(QString, remaining);
        const QString prefix = QStringLiteral("|| 选中音符\n(120){4}");
        const QString chord = QStringLiteral("1bx-3b[4:1]*>6[8:1]/4/Cf");
        const QString original = prefix + chord + ",7,,";
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 4
                    && controller.notes().first().toMap()["branchCount"].toInt() == 2);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1050}, {"height", 760}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1050, 760);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* reveal = findItem(area.get(), "visualShowSource");
        QVERIFY(tracks && reveal);
        controller.pressSlot(0, id, id == 3 ? 9 : id == 2 ? 4 : 1);
        controller.release(0);
        QCOMPARE(controller.selectedNote(), id);
        QVERIFY(area->property("canCopyNotes").toBool());
        QVERIFY(controller.boxNotes().isEmpty());
        const auto revision = document.documentRevision();
        QSignalSpy requests(area.get(), SIGNAL(sourceRequested(int,int)));
        auto* tool = findItem(area.get(), "visualTool_Tap");
        QVERIFY(tool);
        QTRY_VERIFY(reveal->isVisible() && reveal->width() >= 62
                    && reveal->mapToScene(QPointF{}).y() >= tool->mapToScene({0, tool->height()}).y());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, reveal->mapToScene(reveal->boundingRect().center()).toPoint());
        QTRY_COMPARE(requests.size(), 1);
        QVERIFY(area->property("codeOpen").toBool());
        const auto start = requests.first().at(0).toInt(), end = requests.first().at(1).toInt();
        QCOMPARE(original.mid(start, end - start), id == 1 ? QStringLiteral(">6[8:1]") : spelling);
        area->setProperty("codeOpen", false);
        tracks->forceActiveFocus();
        QTest::keySequence(window.get(), QKeySequence::Copy);
        QCOMPARE(QGuiApplication::clipboard()->text(), spelling);
        QVERIFY(controller.canPaste());
        for (const auto& action : {QString("copy"), QString("cut"), QString("paste")}) {
            auto* button = findItem(area.get(), "visualBox_" + action);
            auto* icon = findItem(area.get(), "visualBox_" + action + "_icon");
            QVERIFY(button && icon && button->property("iconOnly").toBool());
            QTRY_VERIFY(button->isVisible() && icon->property("status").toInt() == 1);
            QVERIFY(!button->property("tooltip").toString().isEmpty());
        }
        QTRY_VERIFY(reveal->width() >= 114);
        QCOMPARE(document.documentRevision(), revision);
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QTRY_COMPARE(document.chartText(), prefix + remaining + ",7,,");
        QCOMPARE(document.documentRevision(), revision + 1);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == original);
        controller.seekSlot(2);
        const auto pasteRevision = document.documentRevision();
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending());
        QCOMPARE(document.documentRevision(), pasteRevision);
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_COMPARE(document.chartText(), prefix + chord + ",7," + spelling + ",");
        QCOMPARE(document.documentRevision(), pasteRevision + 1);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
    }

    void visualSelectAllSkipsReadOnlyNotes()
    {
        const QString chart = "(120){4}1?-3[4:1]*-5[8:1]/4!-8[4:1]/7,3h[8:1],";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && !controller.notes().first().toMap()["editable"].toBool());
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1050}, {"height", 720}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1050, 720);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* track = findItem(area.get(), "visualChartTracks");
        auto* reveal = findItem(area.get(), "visualShowSource");
        auto* hint = findItem(area.get(), "visualToolHint");
        QVERIFY(track && reveal && hint);
        controller.pressSlot(0, 1, 1);
        controller.release(0);
        QVERIFY(!area->property("canCopyNotes").toBool());
        QVERIFY(hint->isVisible() && reveal->isVisible());
        QVERIFY(!findItem(area.get(), "visualDurationDen")->isVisible());
        controller.selectBranch(0);
        QCOMPARE(controller.selectedNote(), 0);
        controller.removeSelected();
        QCOMPARE(document.chartText(), chart);
        QSignalSpy requests(area.get(), SIGNAL(sourceRequested(int,int)));
        QVERIFY(QMetaObject::invokeMethod(reveal, "click"));
        controller.setTool("tap"); // Selection changed before the drawer was laid out.
        QCoreApplication::processEvents();
        QCOMPARE(requests.size(), 0);
        area->setProperty("codeOpen", false);
        track->forceActiveFocus();
        QTest::keySequence(window.get(), QKeySequence::SelectAll);
        QCOMPARE(controller.boxNotes(), QList<int>({3, 4}));
        QVERIFY(area->property("canCopyNotes").toBool());
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QTRY_COMPARE(document.chartText(), QString("(120){4}1?-3[4:1]*-5[8:1]/4!-8[4:1],,"));
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void secondButtonCancelsNoteDrag_data()
    {
        QTest::addColumn<bool>("onDisc");
        QTest::addColumn<int>("gesture");
        QTest::newRow("track move") << false << 0;
        QTest::newRow("disc move") << true << 0;
        QTest::newRow("track hold") << false << 1;
        QTest::newRow("disc hold") << true << 1;
        QTest::newRow("track right drag") << false << 2;
        QTest::newRow("disc right drag") << true << 2;
    }

    void secondButtonCancelsNoteDrag()
    {
        QFETCH(bool, onDisc);
        QFETCH(int, gesture);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1060}, {"height", 600}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 380}, {"height", 380}});
        auto window = createWindow();
        QVERIFY(area && disc && window);
        window->resize(1060, 600);
        area->setParentItem(window->contentItem());
        disc->setParentItem(area.get());
        disc->setX(680);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        controller.setTool(gesture == 1 ? "hold" : "tap");
        const auto sourceText = document.chartText();
        const auto revision = document.documentRevision();
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto field = controller.playfield({380, 380}, 1);
        const auto target = [&](int lane) {
            return onDisc ? disc->mapToScene(controller.targetCenter(field, lane, {})).toPoint()
                : tracks->mapToScene(QPointF(laneX(tracks, lane), tracks->property("lockY").toDouble())).toPoint();
        };
        const auto from = target(gesture == 1 ? 5 : 1);
        const auto to = target(2);
        if (gesture == 2) {
            QTest::mousePress(window.get(), Qt::RightButton, {}, from);
            QTest::mouseMove(window.get(), to);
            QTest::mouseMove(window.get(), from);
            QTest::mouseRelease(window.get(), Qt::RightButton, {}, from);
        } else {
            QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
            QTest::mouseMove(window.get(), to);
            QTest::mouseClick(window.get(), Qt::RightButton, {}, to);
            QTest::mouseRelease(window.get(), Qt::LeftButton, {}, to);
        }
        QCOMPARE(document.chartText(), sourceText);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(controller.placementStartKey(), 0);
        QVERIFY(!tracks->property("holding").toBool());
        QTest::mouseClick(window.get(), Qt::RightButton, {}, target(2));
        QTRY_COMPARE(document.documentRevision(), revision + 1);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), sourceText);
    }

    void dragSensorUsesGrabbedNote_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("pad");
        QTest::addColumn<QString>("suffix");
        QTest::newRow("Tap over Touch") << QString("tap") << QString("B1") << QString("f");
        QTest::newRow("Slide over Touch Hold") << QString("slide") << QString("A1") << QString("hf[4:1]");
        QTest::newRow("Hold over center") << QString("hold") << QString("C") << QString("h[4:1]");
        QTest::newRow("Touch with other defaults") << QString("touch") << QString("E8") << QString("hf[4:1]");
    }

    void dragSensorUsesGrabbedNote()
    {
        QFETCH(QString, tool);
        QFETCH(QString, pad);
        QFETCH(QString, suffix);
        const QString prefix = "(120){4}";
        const QString original = prefix + pad + suffix + ",";
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == original);
        controller.setTool("touch");
        const bool firework = suffix.contains('f');
        if (controller.defaultFirework() == firework) controller.toggleModifier("f");
        controller.setTool(tool);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 420}, {"height", 420}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(420, 420);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto field = controller.playfield({420, 420}, 1);
        const auto from = controller.targetCenter(field, 9, pad).toPoint();
        const auto to = controller.targetCenter(field, 9, "B6").toPoint();
        auto* tag = findItem(disc.get(), "visualSensorFirework");
        auto* code = findItem(disc.get(), "visualSensorCode");
        auto* guide = findItem(disc.get(), "visualMoveGuide");
        QVERIFY(tag && code && guide && !guide->isVisible());
        const auto revision = document.documentRevision();
        QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
        QTest::mouseMove(window.get(), to);
        const auto shown = code->isVisible() ? code->property("text").toString() : QString();
        const auto hasFlag = tag->isVisible();
        QVERIFY(guide->isVisible());
        QCOMPARE(disc->property("moveSensor").toString(), "B6");
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, to);
        QVERIFY(!guide->isVisible());
        QCOMPARE(controller.placementStartKey(), 0);
        QCOMPARE(controller.tool(), tool);
        QCOMPARE(document.chartText(), prefix + "B6" + suffix + ",");
        QCOMPARE(shown, "B6");
        QCOMPARE(hasFlag, firework);
        QCOMPARE(disc->property("touchTool").toBool(), tool == "touch");
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
    }

    void pointerEditOwnsShortcuts_data()
    {
        QTest::addColumn<bool>("onDisc");
        QTest::addColumn<bool>("history");
        QTest::newRow("track undo") << false << true;
        QTest::newRow("disc undo") << true << true;
        QTest::newRow("track tools") << false << false;
        QTest::newRow("disc tools") << true << false;
    }

    void pointerEditOwnsShortcuts()
    {
        QFETCH(bool, onDisc);
        QFETCH(bool, history);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1060}, {"height", 600}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 380}, {"height", 380}});
        auto window = createWindow();
        QVERIFY(area && disc && window);
        window->resize(1060, 600);
        area->setParentItem(window->contentItem());
        disc->setParentItem(area.get());
        disc->setX(680);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto field = controller.playfield({380, 380}, 1);
        const auto target = [&](int lane) {
            return onDisc ? disc->mapToScene(controller.targetCenter(field, lane, {})).toPoint()
                : tracks->mapToScene(QPointF(laneX(tracks, lane), tracks->property("lockY").toDouble())).toPoint();
        };

        // Leave a real previous edit in the undo stack before grabbing another note.
        const auto original = document.chartText();
        QTest::mouseClick(window.get(), Qt::RightButton, {}, target(2));
        QTRY_VERIFY(controller.mapReady() && document.chartText() != original);
        const auto edited = document.chartText();
        const auto revision = document.documentRevision();
        const auto playhead = controller.playheadSecond();
        QSignalSpy undo(&controller, &VisualChartEditorController::historyRequested);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, target(1));
        QTest::mouseMove(window.get(), target(6));
        QCOMPARE(controller.dragKey(), 6);
        auto* guide = findItem(disc.get(), "visualMoveGuide");
        QVERIFY(guide && guide->isVisible());
        QCOMPARE(area->property("statusName").toString(), QString("Tap 1 → 6"));
        if (history) {
            QTest::keySequence(window.get(), QKeySequence::Undo);
            QCOMPARE(undo.count(), 0);
            QCOMPARE(controller.dragKey(), 0);
            QVERIFY(!guide->isVisible());
            QTest::mouseRelease(window.get(), Qt::LeftButton, {}, target(6));
            QCOMPARE(document.documentRevision(), revision);
            QCOMPARE(document.chartText(), edited);
            QTest::mousePress(window.get(), Qt::LeftButton, {}, target(1));
            QTest::mouseMove(window.get(), target(6));
        } else {
            QTest::keyClick(window.get(), Qt::Key_Delete);
            QTest::keySequence(window.get(), QKeySequence::Cut);
            QTest::keyClick(window.get(), Qt::Key_2);
            QTest::keyClick(window.get(), Qt::Key_V);
            QTest::keyClick(window.get(), Qt::Key_Up);
            QCOMPARE(controller.tool(), "tap");
            QVERIFY(!controller.boxSelectionMode());
            QCOMPARE(controller.playheadSecond(), playhead);
        }
        QCOMPARE(controller.dragKey(), 6);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, target(6));
        QTRY_VERIFY(controller.mapReady() && document.chartText() != edited);
        QCOMPARE(document.documentRevision(), revision + 1);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), edited);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);

        // A disc click places a preset Hold immediately. Only the track can park its first point.
        controller.setTool(history ? "slide" : "hold");
        QTRY_VERIFY(controller.mapReady());
        const auto start = history ? target(5)
            : tracks->mapToScene(QPointF(laneX(tracks, 5), tracks->property("lockY").toDouble())).toPoint();
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, start);
        QCOMPARE(controller.placementStartKey(), 5);
        if (onDisc) disc->forceActiveFocus();
        undo.clear();
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QCOMPARE(undo.count(), 0);
        QCOMPARE(controller.placementStartKey(), 0);
        QCOMPARE(document.chartText(), original);
    }

    void draggingDoesNotQueueWheelSteps()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1060}, {"height", 600}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1060, 600);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto point = tracks->mapToScene(QPointF(laneX(tracks, 1), tracks->property("lockY").toDouble())).toPoint();
        const auto revision = document.documentRevision();
        const auto playhead = controller.playheadSecond();
        const auto oneStep = controller.stepSecond(playhead, controller.division(), 1);
        QVERIFY(oneStep > playhead);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, point);
        QVERIFY(tracks->property("holding").toBool());
        wheelAt(window.get(), point, {0, 360});
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, point);
        QCOMPARE(controller.playheadSecond(), playhead);
        wheelAt(window.get(), point, {0, 120});
        QCOMPARE(controller.playheadSecond(), oneStep);
        QCOMPARE(document.documentRevision(), revision);
    }

    void boxGestureProtectsPreviousSelection_data()
    {
        QTest::addColumn<bool>("onDisc");
        QTest::newRow("on track") << false;
        QTest::newRow("on disc") << true;
    }

    void boxGestureProtectsPreviousSelection()
    {
        QFETCH(bool, onDisc);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1060}, {"height", 600}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 380}, {"height", 380}});
        auto window = createWindow();
        QVERIFY(area && disc && window);
        window->resize(1060, 600);
        area->setParentItem(window->contentItem());
        disc->setParentItem(area.get());
        disc->setX(680);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        controller.setBoxSelectionMode(true);
        controller.selectBox(controller.mapEpoch(), {1});
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        auto* selection = onDisc ? findItem(disc.get(), "visualDiscSelection")
                                 : findItem(tracks, "visualBoxRectangle");
        QVERIFY(selection);
        const auto oldText = document.chartText();
        const auto revision = document.documentRevision();
        const auto field = controller.playfield({380, 380}, 1);
        const auto to = onDisc ? disc->mapToScene(controller.targetCenter(field, 1, {})).toPoint()
                               : tracks->mapToScene(QPointF(laneX(tracks, 1), tracks->property("lockY").toDouble())).toPoint();
        const auto from = to + QPoint(26, 29);
        const auto begin = [&] {
            QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
            QTest::mouseMove(window.get(), to);
        };
        begin();
        QVERIFY(selection->isVisible());
        QTRY_VERIFY(area->property("activeDragCount").toInt() >= 0);
        QTest::keyClick(window.get(), Qt::Key_Delete);
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QTest::keySequence(window.get(), QKeySequence::SelectAll);
        QTest::mouseClick(window.get(), Qt::RightButton, {}, to);
        QVERIFY(!selection->isVisible());
        QCOMPARE(area->property("activeDragCount").toInt(), -1);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, to);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(controller.boxNotes(), QList<int>{1});
        begin();
        QVERIFY(selection->isVisible());
        workspace.setPlaybackReadOnly(true);
        QTRY_VERIFY(!selection->isVisible());
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, to);
        workspace.setPlaybackReadOnly(false);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), oldText);
    }

    void boxFollowsChartWhilePanningAndCancelsCleanly()
    {
        const auto original = QStringLiteral("(120){4}") + QStringLiteral("1/8,").repeated(25);
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() >= 25);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 740}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 740);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* rect = findItem(area.get(), "visualBoxRectangle");
        QVERIFY(tracks && rect);
        const auto first = controller.playheadSecond();
        const auto revision = document.documentRevision();
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        const auto anchor = [&] { return tracks->property("anchor").toDouble(); };
        const auto point = [&](int lane, int dx, double y) {
            return tracks->mapToScene(QPointF(laneX(tracks, lane) + dx, y)).toPoint();
        };
        const auto head = tracks->property("header").toReal();
        const auto base = tracks->property("lockY").toReal();
        const auto pps = tracks->property("pixelsPerSecond").toReal();
        const auto from = point(1, -8, base + 5);
        const auto to = point(2, 4, base - pps * 0.5);
        const auto edge = point(2, 4, head + 2);

        // A temporary selection can extend past the original viewport.
        QTest::mousePress(window.get(), Qt::LeftButton, Qt::ShiftModifier, from);
        QTest::mouseMove(window.get(), to);
        QVERIFY(rect->isVisible());
        wheelAt(window.get(), to, {0, 480});
        QVERIFY(anchor() > first + (tracks->height() - base) / pps);
        const auto end = anchor() + (base - tracks->mapFromScene(to).y()) / pps;
        QList<int> expected;
        for (int i = 0; i < 25 && first + i / 2.0 <= end + 1e-7; ++i)
            expected << 2 * i;
        QVERIFY(expected.size() > 4);
        QCOMPARE(area->property("activeDragCount").toInt(), int(expected.size()));
        auto* mode = findItem(area.get(), "visualBoxMode");
        QVERIFY(mode && mode->property("selected").toBool());
        QVERIFY(!controller.boxSelectionMode());
        QVERIFY(rect->y() >= head && rect->y() + rect->height() <= tracks->height() + 1);
        QTest::mouseRelease(window.get(), Qt::LeftButton, Qt::ShiftModifier, to);
        QCOMPARE(controller.boxNotes(), expected);
        QCOMPARE(area->property("activeDragCount").toInt(), -1);
        QVERIFY(!mode->property("selected").toBool());
        QCOMPARE(controller.playheadSecond(), first);
        QVERIFY(!controller.boxSelectionMode());
        QVERIFY(seeks.isEmpty());
        QCOMPARE(document.documentRevision(), revision);
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QTRY_COMPARE(document.documentRevision(), revision + 1);
        QCOMPARE(document.chartText().count(QStringLiteral("1/8,")), 25 - expected.size());
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == original);
        controller.selectBox(controller.mapEpoch(), {1});
        controller.setBoxSelectionMode(true);
        tracks->setProperty("pannedSecond", 2.0);
        const auto restored = document.documentRevision();
        QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
        QTest::mouseMove(window.get(), edge);
        QTRY_VERIFY_WITH_TIMEOUT(anchor() > 2.12, 2500);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, edge);
        QVERIFY(!rect->isVisible());
        QCOMPARE(anchor(), 2.0);
        QCOMPARE(controller.boxNotes(), QList<int>{1});
        QCOMPARE(document.documentRevision(), restored);

        // Reverse drag must include rows that have scrolled above the view.
        tracks->setProperty("pannedSecond", 10.0);
        const auto revFrom = point(8, 6, base - 3);
        const auto revTo = point(7, -4, base + 3);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, revFrom);
        QTest::mouseMove(window.get(), revTo);
        wheelAt(window.get(), revTo, {0, -2400});
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, revTo);
        QCOMPARE(anchor(), 0.0);
        expected.clear();
        for (int i = 0; i < 25 && first + i / 2.0 <= 10.0; ++i)
            expected << 2 * i + 1;
        QCOMPARE(controller.boxNotes(), expected);
        QCOMPARE(document.documentRevision(), restored);
    }

    void liveBoxCountMatchesSplitTouchesAndCollapsedGroups()
    {
        const auto chart = QStringLiteral("(120){4}A1/B2,1/C/D1/E3,1?-5[4:1],");
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        QCOMPARE(controller.noteHeadsBetween(1., 3., {}, true, false), QList<int>{0});
        QCOMPARE(controller.noteHeadsBetween(1., 3., {}, false, true), QList<int>{1});
        QCOMPARE(controller.noteHeadsBetween(1., 3., {9}, false, false), QList<int>({3, 4, 5}));
        QCOMPARE(controller.noteHeadsBetween(1., 3., {1}, false, false), QList<int>{2});
        QCOMPARE(controller.noteHeadsBetween(1., 3., {1, 9}, true, true), QList<int>({0, 1, 2, 3, 4, 5}));
        QCOMPARE(controller.noteHeadsBetween(1.75, 1.75, {9}, false, false), QList<int>({3, 4, 5}));
        QVERIFY(controller.noteHeadsBetween(1.76, 1.77, {1, 9}, true, true).isEmpty());

        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1000}, {"height", 740}});
        auto window = createWindow();
        QVERIFY(window && area);
        area->setParentItem(window->contentItem());
        window->resize(1000, 740);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto t = tracks->property("touchLeft").toDouble();
        const auto w = tracks->property("touchWidth").toDouble();
        const auto y = tracks->property("lockY").toDouble();
        const auto start = tracks->mapToScene(QPointF(t + 1, y + 5)).toPoint();
        const auto end = tracks->mapToScene(QPointF(t + w * 0.60, y - 66)).toPoint();
        QTest::mousePress(window.get(), Qt::LeftButton, Qt::ShiftModifier, start);
        QTest::mouseMove(window.get(), end);
        QCOMPARE(area->property("activeDragCount").toInt(), 4);
        QTest::mouseRelease(window.get(), Qt::LeftButton, Qt::ShiftModifier, end);
        QCOMPARE(controller.boxNotes(), QList<int>({0, 3, 4, 5}));
        QCOMPARE(document.chartText(), chart);
    }

    void boxClipboardAndHistory()
    {
        const QString original = "(120){8}1/8,2h[8:1]/C,6,";
        document.setChartText(original);
        QTRY_COMPARE(controller.notes().size(), 2);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1100}, {"height", 800}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1100, 800);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* placeMode = findItem(area.get(), "visualPlaceMode");
        auto* boxMode = findItem(area.get(), "visualBoxMode");
        QVERIFY(tracks && placeMode && boxMode);
        QVERIFY(!controller.boxSelectionMode());
        QVERIFY(placeMode->property("selected").toBool() && !boxMode->property("selected").toBool());
        auto select = [&](Qt::KeyboardModifiers modifiers) {
            const auto y = tracks->property("lockY").toReal();
            const auto pps = tracks->property("pixelsPerSecond").toReal();
            const auto p = tracks->mapToScene({qreal(laneX(tracks, 1) - 5), y + 5}).toPoint();
            const auto q = tracks->mapToScene({qreal(laneX(tracks, 3)), y - pps / 4 - 5}).toPoint();
            QTest::mousePress(window.get(), Qt::LeftButton, modifiers, p);
            QTest::mouseMove(window.get(), q);
            QTest::mouseRelease(window.get(), Qt::LeftButton, modifiers, q);
            QTRY_COMPARE(controller.boxNotes(), QList<int>({0,2}));
        };
        select(Qt::ShiftModifier);
        QTest::keySequence(window.get(), QKeySequence::Copy);
        QTRY_VERIFY(controller.canPaste());
        const auto rev = document.documentRevision();
        area->setProperty("subdivision", 16);
        controller.seekGrid(1.375); // Unwritten 1/16 between the original first two slots.
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QVERIFY(controller.pastePending());
        QCOMPARE(document.documentRevision(), rev);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, tracks->mapToScene(
            {qreal(laneX(tracks, 4)), tracks->property("lockY").toReal()}).toPoint());
        QTRY_COMPARE(document.documentRevision(), rev + 1);
        QVERIFY(!controller.pastePending());
        QTRY_VERIFY(controller.mapReady());
        QVERIFY(document.chartText().contains("{16}1/8,1,"));
        QVERIFY(document.chartText().contains("2h[8:1]/C,2h[8:1],"));
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        QTRY_VERIFY(controller.mapReady());
        controller.seekSlot(0);
        const auto clickSegment = [&](QQuickItem* segment) {
            QVERIFY(segment->isEnabled() && segment->isVisible());
            const auto center = [&] { return segment->mapToScene(segment->boundingRect().center()).toPoint(); };
            const auto moveOntoSegment = [&] {
                QTest::mouseMove(window.get(), center());
                return segment->property("hovered").toBool();
            };
            QTRY_VERIFY(moveOntoSegment());
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, center());
        };
        clickSegment(boxMode);
        QVERIFY(controller.boxSelectionMode());
        QVERIFY(tracks->property("boxTool").toBool());
        QVERIFY(!placeMode->property("selected").toBool() && boxMode->property("selected").toBool());
        const auto beforeBoxClick = document.documentRevision();
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, tracks->mapToScene(
            {qreal(laneX(tracks, 4)), tracks->property("lockY").toReal()}).toPoint());
        QCOMPARE(document.documentRevision(), beforeBoxClick);
        select(Qt::NoModifier);
        controller.transformSelected("mirror_lr");
        QTRY_COMPARE(document.chartText(), "(120){8}8/8,7h[8:1]/C,6,");
        QTRY_COMPARE(controller.boxNotes().size(), 2);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == original);
        select(Qt::NoModifier);
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QTRY_COMPARE(document.chartText(), "(120){8}8,C,6,");
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        clickSegment(placeMode);
        QVERIFY(!controller.boxSelectionMode());
        QVERIFY(placeMode->property("selected").toBool() && !boxMode->property("selected").toBool());
        controller.setDivision(4);
    }

    void changingModeCancelsUnfinishedPlacement()
    {
        controller.setTool("slide");
        const auto start = controller.guideAt(controller.playheadSecond(), controller.division());
        controller.beginTimelineSlide(start, 4);
        QVERIFY(controller.timelineSlidePending());
        const auto revision = document.documentRevision();
        QSignalSpy changes(&controller, &VisualChartEditorController::boxSelectionModeChanged);
        controller.setBoxSelectionMode(true);
        QVERIFY(controller.boxSelectionMode() && !controller.timelineSlidePending());
        QCOMPARE(changes.size(), 1);
        controller.setBoxSelectionMode(true);
        QCOMPARE(changes.size(), 1);
        controller.setBoxSelectionMode(false);
        QVERIFY(!controller.boxSelectionMode());
        QCOMPARE(changes.size(), 2);
        QCOMPARE(document.documentRevision(), revision);
    }

    void largePastePreviewsOnlyVisibleRowsAndCommitsFullClip()
    {
        const auto chart = QStringLiteral("(120){16}") + QStringLiteral("1,2,3,4,5,6,7,8,").repeated(256);
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() >= 2048);
        controller.selectAllNotes();
        QCOMPARE(controller.boxNotes().size(), 2048);
        controller.copyBox(false);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1180}, {"height", 720}, {"subdivision", 16}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1180, 720);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        tracks->forceActiveFocus();
        const auto revision = document.documentRevision();
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending());
        QCOMPARE(controller.pasteInfo()["count"].toInt(), 2048);
        QCOMPARE(controller.pasteInfo()["endSecond"].toDouble(), 1.25 + 2047 * 0.125);
        QCOMPARE(controller.visiblePasteRows(16.0, 16.25).size(), 3);
        QVERIFY(controller.visiblePasteRows(-1, 1).isEmpty());
        QVERIFY(findItem(tracks, "visualPasteGhost_0"));
        QVERIFY(!findItem(tracks, "visualPasteGhost_2047"));
        QTest::keyClick(window.get(), Qt::Key_Up);
        QCOMPARE(controller.pasteInfo()["second"].toDouble(), 1.375);
        QCOMPARE(document.documentRevision(), revision);
        tracks->setProperty("pannedSecond", controller.pasteInfo()["endSecond"]);
        QTRY_VERIFY(findItem(tracks, "visualPasteGhost_2047"));
        QVERIFY(!findItem(tracks, "visualPasteGhost_0"));
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_VERIFY(!controller.pastePending() && controller.mapReady());
        QCOMPARE(edits.size(), 1);
        QCOMPARE(document.documentRevision(), revision + 1);
        controller.selectAllNotes();
        QCOMPARE(controller.boxNotes().size(), 4096);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void pasteRevealsAnchorAndRestoresPanOnlyOnCancel()
    {
        const QString chart = "(120){4}B1h[1:3]/C/B4f/D5hf[8:1]/E2,3,4,5,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 5);
        controller.selectAllNotes();
        controller.copyBox(false);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 740}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 740);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* layer = findItem(area.get(), "visualPastePreview");
        QVERIFY(tracks && layer);
        tracks->forceActiveFocus();
        const auto revision = document.documentRevision();
        tracks->setProperty("pannedSecond", 28.);
        QVERIFY(tracks->property("pannedOffscreen").toBool());
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending() && layer->isVisible());
        QCOMPARE(tracks->property("anchor").toReal(), 1.25);
        QCOMPARE(controller.pasteInfo()["count"].toInt(), 8);
        QCOMPARE(controller.pasteInfo()["endSecond"].toDouble(), 7.25);
        const auto pps = tracks->property("pixelsPerSecond").toReal();
        QCOMPARE(layer->property("firstY").toReal() - layer->property("lastY").toReal(), 6.0 * pps);
        const auto crossing = controller.visiblePasteRows(6.9, 7.0);
        QCOMPARE(crossing.size(), 1);
        QCOMPARE(crossing.first().toMap()["second"].toDouble(), 1.25);
        const auto* count = findItem(tracks, "visualPasteTouchCount_0");
        QVERIFY(count && count->isVisible());
        QCOMPARE(count->childItems().first()->property("text").toString(), "×5");
        QVERIFY(!findItem(tracks, "visualPasteGhost_1"));
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QCOMPARE(tracks->property("anchor").toReal(), 28.);
        QVERIFY(controller.pasteInfo().isEmpty());
        QCOMPARE(document.documentRevision(), revision);
        QTest::keySequence(window.get(), QKeySequence::Paste);
        tracks->setProperty("pannedSecond", 4.);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QCOMPARE(tracks->property("anchor").toReal(), 4.);
        QCOMPARE(document.documentRevision(), revision);
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTest::keyClick(window.get(), Qt::Key_Up);
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_VERIFY(!controller.pastePending() && controller.mapReady());
        QVERIFY(tracks->property("anchor").toReal() < 4.);
        QCOMPARE(document.documentRevision(), revision + 1);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void pastePlainHeadsFollowTempoWithoutMovingPlayhead()
    {
        const QString chart = "(120){8}1,A2,(240)1,A2,(90)1,A2,";
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=" + chart, {}, 5).accepted);
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() == 6);
        const int originalDivision = controller.division();
        controller.setDivision(8);
        controller.selectBox(controller.mapEpoch(), {0, 1});
        controller.copyBox(false);
        controller.pasteBox();
        for (int slot : {2, 4, 1, 0}) {
            const auto& beats = analysis.parsedSnapshot().editMap.beatSlots;
            controller.updatePastePreview(controller.guideAt(beats.at(slot).second, 8));
            const auto rows = controller.pasteRows();
            QCOMPARE(rows.size(), 2);
            QCOMPARE(controller.pasteInfo()["overlapCount"].toInt(), slot % 2 ? 0 : 2);
            for (int i = 0; i < 2; ++i) {
                const auto note = rows.at(i).toMap()["notes"].toList().first().toMap();
                QCOMPARE(note["second"].toDouble(), beats.at(slot + i).second);
                QCOMPARE(note["endSecond"].toDouble(), beats.at(slot + i).second);
            }
        }
        controller.cancelPlacement();
        controller.setDivision(originalDivision);
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(document.chartText(), chart);
        QVERIFY(!source->canUndo());
    }

    void pastePreviewTracksGridAndCancelsCleanly()
    {
        const QString original = "(120){8}1/2h[4:1],C/3-7[4:1],(240){8},,,,,";
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=" + original, {}, 5).accepted);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        QVERIFY(!document.dirty());
        controller.selectBox(controller.mapEpoch(), {0, 1, 2, 3});
        controller.copyBox(false);

        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1100}, {"height", 800}, {"subdivision", 8}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1100, 800);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* pasteButton = findItem(area.get(), "visualBox_paste");
        auto* ghost = findItem(area.get(), "visualPastePreview");
        QVERIFY(tracks && pasteButton && ghost);
        const auto buttonPoint = pasteButton->mapToScene(pasteButton->boundingRect().center()).toPoint();
        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const auto notesIn = [&](int i) { return controller.pasteRows().at(i).toMap()["notes"].toList(); };
        const auto timeAt = [&](int i) { return controller.pasteRows().at(i).toMap()["second"].toDouble(); };
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, buttonPoint);
        QVERIFY(controller.pastePending() && ghost->isVisible());
        QCOMPARE(controller.pasteRows().size(), 2);
        QCOMPARE(timeAt(0), 1.25);
        QCOMPARE(timeAt(1), 1.5);
        QCOMPARE(notesIn(0).first().toMap()["kind"].toString(), "tap");
        QCOMPARE(notesIn(0).last().toMap()["kind"].toString(), "hold");
        QCOMPARE(notesIn(1).first().toMap()["touchPad"].toString(), "C");
        QCOMPARE(notesIn(1).last().toMap()["endKey"].toInt(), 7);
        auto* slide = findItem(ghost, "visualGhostSlideLeg_3_0");
        QVERIFY(slide && slide->isVisible());

        const auto y = tracks->property("lockY").toReal();
        const auto pps = tracks->property("pixelsPerSecond").toReal();
        const auto point = tracks->mapToScene({qreal(laneX(tracks, 5)), y - pps / 2 + 3}).toPoint();
        QTest::mouseMove(window.get(), point);
        QTRY_COMPARE(timeAt(0), 1.75);
        QCOMPARE(timeAt(1), 1.875);
        QCOMPARE(notesIn(0).last().toMap()["endSecond"].toDouble(), 2.0);
        QCOMPARE(notesIn(1).last().toMap()["traceSecond"].toDouble(), 2.125);
        wheelAt(window.get(), point, {0, 120});
        QTRY_COMPARE(timeAt(0), 2.0);
        QCOMPARE(timeAt(1), 2.125);
        QCOMPARE(edits.size(), 0);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QVERIFY(!controller.pastePending() && !ghost->isVisible());
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(!document.dirty());

        QTest::mouseClick(window.get(), Qt::LeftButton, {}, buttonPoint);
        QVERIFY(controller.pastePending());
        QTest::mouseClick(window.get(), Qt::RightButton, {}, point);
        QVERIFY(!controller.pastePending() && controller.pasteRows().isEmpty());
        QCOMPARE(edits.size(), 0);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), original);
        QVERIFY(!document.dirty());
    }

    void movingAcrossLanesKeepsGridCached()
    {
        document.setChartText("(120){4}1-7[4:1]/4h[2:1],,4,");
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 180},
            {"width", 480}, {"height", 470}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        auto* background = findItem(tracks.get(), "visualTrackBackground");
        QVERIFY(background);
        QSignalSpy draws(background, SIGNAL(paint()));
        QVERIFY(draws.isValid());
        window->resize(480, 470);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        QTRY_VERIFY(!draws.isEmpty());
        const auto y = qRound(tracks->property("lockY").toReal()) - 135;
        QVERIFY(!window->grabWindow().isNull());
        draws.clear();
        for (int lane = 1; lane <= 8; ++lane) {
            QTest::mouseMove(window.get(), {laneX(tracks.get(), lane), y});
            auto* label = findItem(tracks.get(), "visualLaneHeader_" + QString::number(lane));
            QVERIFY(label && label->property("hot").toBool());
            QVERIFY(!window->grabWindow().isNull());
        }
        QCOMPARE(draws.size(), 0);
        tracks->setProperty("subdivision", 16);
        QTRY_VERIFY(!draws.isEmpty());
    }

    void sharedEndpointMatchesHover_data()
    {
        QTest::addColumn<int>("dx");
        QTest::addColumn<int>("note");
        QTest::newRow("center selects tap") << 0 << 1;
        QTest::newRow("left edge resizes hold") << -6 << 0;
        QTest::newRow("right edge resizes hold") << 6 << 0;
    }

    void sharedEndpointMatchesHover()
    {
        QFETCH(int, dx);
        QFETCH(int, note);
        const QString chart = "(120){4}4h[4:1],4,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() == 2);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 180},
            {"width", 480}, {"height", 480}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(480, 480);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto cursor = controller.playheadSecond();
        const auto revision = document.documentRevision();
        const auto at = QPoint(laneX(tracks.get(), 4) + dx, qRound(tracks->property("lockY").toReal()) - 90);
        QTest::mouseMove(window.get(), at);
        QCOMPARE(tracks->property("hoverNoteId").toInt(), note);
        QCOMPARE(window->cursor().shape(), note ? Qt::OpenHandCursor : Qt::SizeVerCursor);
        auto* grip = findItem(tracks.get(), "visualTailGrip");
        QVERIFY(grip && grip->isVisible() == !note);
        if (!note) {
            QVERIFY(grip->property("split").toBool() && grip->property("hot").toBool());
            QCOMPARE(qRound(grip->mapToScene(QPointF()).y()), at.y());
        }
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, at);
        QCOMPARE(controller.selectedNote(), note);
        QCOMPARE(controller.playheadSecond(), cursor);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void holdCentersAndEndCaps()
    {
        document.setChartText("(120){4}1h/4xh[#0.02]/8bh[4:1],");
        QTRY_COMPARE(controller.notes().size(), 3);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 150},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(701, 400);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::mouseMove(&window, {1,1});
        for (const int width : {360, 701}) {
            tracks->setWidth(width);
            const auto gutter = tracks->property("gutter").toReal();
            const auto laneWidth = tracks->property("laneWidth").toReal();
            const auto start = tracks->property("lockY").toReal();
            const auto& notes = analysis.parsedSnapshot().editMap.notes;
            for (int i = 0; i < notes.size(); ++i) {
                const auto id = QString::number(i);
                auto* glyph = findItem(tracks.get(), "visualHoldSkin_" + id);
                auto* body = findItem(tracks.get(), "visualHoldBody_" + id);
                auto* cap = findItem(tracks.get(), "visualHoldTail_" + id);
                QVERIFY(glyph && body && cap);
                QTRY_COMPARE(glyph->property("status").toInt(), 1);
                const qreal center = gutter + (notes[i].key - 0.5) * laneWidth;
                const qreal end = start - (notes[i].endSecond - notes[i].second) * 150;
                const auto bar = body->mapRectToItem(tracks.get(), body->boundingRect());
                const auto tip = cap->mapRectToItem(tracks.get(), cap->boundingRect());
                const auto painted = glyph->mapRectToItem(tracks.get(), glyph->boundingRect());
                QVERIFY(qAbs(bar.center().x() - center) < 0.001 && qAbs(tip.center().x() - center) < 0.001);
                QVERIFY(qAbs(bar.bottom() - start) < 0.001 && qAbs(bar.top() - end) < 0.001);
                QVERIFY(qAbs(tip.center().y() - end) < 0.001 && qAbs(tip.width() - bar.width()) < 0.001);
                QVERIFY(qAbs(painted.center().x() - center) < 0.001 && qAbs(painted.width() - bar.width()) < 0.001);
                const QSize native = glyph->property("sourceSize").toSize();
                QVERIFY(native.height() > 2 && native.width() > 1);
                const auto capHeight = (native.height() / 2) * painted.width() / native.width();
                if (start - end > capHeight + glyph->scale()) {
                    QVERIFY(qAbs(painted.top() + capHeight / 2 - end) < 0.001);
                    QVERIFY(qAbs(painted.bottom() - capHeight / 2 - start) < 0.001);
                } else {
                    QVERIFY(qAbs(painted.center().y() - bar.center().y()) < 0.001);
                    QVERIFY(qAbs(painted.height() - native.height() * glyph->scale()) < 0.001);
                }
                QVERIFY(!cap->property("highlighted").toBool());
            }
        }
        // The stretch band must show both colored rails with the chart visible between them.
        auto* bar = findItem(tracks.get(), "visualHoldBody_2");
        const auto middle = bar->mapToScene(bar->boundingRect().center());
        const auto hollow = [&](const QImage& frame) {
            if (frame.isNull()) return false;
            // Offscreen grabs can carry DPR 1 even when the buffer contains physical pixels.
            const qreal sx = qreal(frame.width()) / window.width();
            const qreal sy = qreal(frame.height()) / window.height();
            const int center = qRound(middle.x() * sx), y = qRound(middle.y() * sy);
            if (frame.pixelColor(center, y) != QColor(Qt::black)) return false;
            bool left = false, right = false;
            const int radius = qCeil(bar->width() * sx / 2);
            for (int dx = -radius; dx <= radius; ++dx) {
                const QColor color = frame.pixelColor(center + dx, y);
                if (color.red() > 125 && color.red() > color.green() * 1.4) {
                    left |= dx < 0;
                    right |= dx > 0;
                }
            }
            return left && right;
        };
        QTRY_VERIFY(hollow(window.grabWindow()));
        tracks->setProperty("pixelsPerSecond", 300);
        auto* glyph = findItem(tracks.get(), "visualHoldSkin_2");
        const auto painted = glyph->mapRectToItem(tracks.get(), glyph->boundingRect());
        const auto native = glyph->property("sourceSize").toSize();
        const double capHeight = (native.height() / 2) * glyph->scale();
        QVERIFY(qAbs(painted.height() - 150 - capHeight) < 0.001);
        tracks->setProperty("pixelsPerSecond", 150);
        auto* cap = findItem(tracks.get(), "visualHoldTail_2");
        const auto end = cap->mapToScene(cap->boundingRect().center()).toPoint();
        QTest::mouseMove(&window, end);
        QTRY_VERIFY(cap->property("highlighted").toBool());
        auto* focus = findItem(tracks.get(), "visualSustainFocus_2");
        QVERIFY(focus && focus->isVisible());
        // Zoom can replace the entire visible delegate band.
        bar = findItem(tracks.get(), "visualHoldBody_2");
        QVERIFY(bar);
        const auto bounds = focus->mapRectToItem(tracks.get(), focus->boundingRect());
        const auto bodyBounds = bar->mapRectToItem(tracks.get(), bar->boundingRect());
        QVERIFY(bounds.contains(bodyBounds));
        QTest::mouseClick(&window, Qt::LeftButton, {}, end);
        QTest::mouseMove(&window, {1,1});
        QCOMPARE(controller.selectedNote(), 2);
        QVERIFY(cap->property("highlighted").toBool());
        QVERIFY(focus->isVisible());
        controller.selectBox(controller.mapEpoch(), {0});
        auto* oldFocus = findItem(tracks.get(), "visualSustainFocus_2");
        auto* newFocus = findItem(tracks.get(), "visualSustainFocus_0");
        QVERIFY(oldFocus && !oldFocus->isVisible() && newFocus && newFocus->isVisible());
    }

    void skinHoldSlices()
    {
        auto* provider = static_cast<QQuickImageProvider*>(engine.imageProvider("noteicon"));
        for (const QString directory : {QString("skinSD"), QString("skinDX")}) {
            QScopedValueRollback<QString> skin(skinDirectory, QStringLiteral(MIACODE_SOURCE_ROOT "/assets/skin/") + directory);
            for (const QString icon : {"hold", "hold_each", "hold_break", "hold_ex", "hold_each_ex", "hold_break_ex"}) {
                const auto original = provider->requestImage(icon, nullptr, {});
                const auto strip = provider->requestImage("strip/" + icon, nullptr, {});
                QCOMPARE(strip.width(), original.width());
                const int cap = strip.height() / 2;
                QVERIFY(cap > 1 && strip.height() < original.height());
                QCOMPARE(strip.copy(0, 0, strip.width(), cap), original.copy(0, 0, strip.width(), cap));
                QCOMPARE(strip.copy(0, cap + 1, strip.width(), cap),
                         original.copy(0, original.height() - cap, strip.width(), cap));
                QCOMPARE(strip.copy(0, cap, strip.width(), 1),
                         original.copy(0, (original.height() - 1) / 2, strip.width(), 1));
                QCOMPARE(strip.pixelColor(strip.width() / 2, cap).alpha(), 0);
            }
        }
    }

    void touchPadIdsStayReadable_data()
    {
        QTest::addColumn<int>("width");
        QTest::newRow("compact") << 225;
        QTest::newRow("normal") << 384;
        QTest::newRow("wide") << 674;
    }

    void touchPadIdsStayReadable()
    {
        QFETCH(int, width);
        const QString chart = "(120){4}D2/E6,B4h[4:1],,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", width}, {"height", 420}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(width, 420);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto revision = document.documentRevision();
        const auto left = tracks->property("touchLeft").toDouble();
        const QStringList names{"D2", "E6", "B4"};
        QList<QRectF> heads;
        for (int i = 0; i < names.size(); ++i) {
            auto* pad = findItem(tracks.get(), "visualPad_" + QString::number(i));
            QVERIFY(pad && pad->isVisible());
            auto* text = findItem(pad, "visualPadCode");
            QVERIFY(text && text->isVisible() && text->property("text").toString() == names[i]);
            QTRY_VERIFY(text->width() > 0 && !text->property("truncated").toBool());
            const auto box = pad->mapRectToScene(pad->boundingRect());
            QVERIFY(box.left() >= left && box.right() <= width);
            for (const auto& other : heads) QVERIFY(!other.intersects(box));
            heads.append(box);
        }
        for (int i = 0; i < heads.size(); ++i) {
            const auto& box = heads[i];
            for (const auto x : {box.left() + 1.5, box.right() - 1.5}) {
                QTest::mouseClick(window.get(), Qt::LeftButton, {}, QPointF(x, box.center().y()).toPoint());
                QCOMPARE(controller.selectedNote(), i);
            }
        }
        controller.setPlayhead(1.25);
        controller.selectAllNotes();
        controller.copyBox(false);
        controller.pasteBox();
        QTRY_VERIFY(controller.pastePending());
        for (int i = 0; i < names.size(); ++i) {
            auto* pad = findItem(tracks.get(), "visualPastePad_" + QString::number(i));
            QVERIFY(pad && pad->isVisible());
            auto* text = findItem(pad, "visualPadCode");
            QVERIFY(text && text->property("text").toString() == names[i]);
            QCOMPARE(pad->width(), heads[i].width());
        }
        controller.cancelPlacement();
        QVERIFY(!controller.pastePending());
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void groupedTouchTargets()
    {
        const QString chart = "(120){4}B1h[4:1]/C/B4f/D5hf[8:1]/E2,,A1/B2h[4:1],";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 5);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(360,400);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto item = [&](const QString& name) { return findItem(tracks.get(), name); };
        const auto center = [](QQuickItem* it) { return it->mapToScene(it->boundingRect().center()).toPoint(); };
        auto* count = item("visualTouchCount_0");
        auto* longest = item("visualHoldBody_0");
        auto* first = item("visualNote_5");
        auto* second = item("visualNote_6");
        auto* list = item("visualTouchGroupList");
        QVERIFY(count && count->isVisible() && longest && first && second && list);
        QCOMPARE(count->childItems().first()->property("text").toString(), "×5");
        QVERIFY(!item("visualHoldBody_3") && !item("visualNote_2"));
        QCOMPARE(longest->height(), 80.);
        const auto touchWidth = tracks->property("touchWidth").toReal();
        const auto touchLeft = tracks->property("touchLeft").toReal();
        const auto ratio = touchWidth / tracks->property("laneWidth").toReal();
        QVERIFY(ratio >= 1.4 && ratio <= 1.6);
        QVERIFY(first->width() >= 18 && second->width() >= 18 && longest->width() >= 8);
        QVERIFY(center(first).x() > touchLeft && center(second).x() - center(first).x() >= first->width());
        const auto start = center(item("visualNote_0"));
        QTest::mouseMove(&window, {1,1});
        QTest::mouseMove(&window, start);
        QTRY_VERIFY(list->isVisible());
        QCOMPARE(list->property("count").toInt(), 5);
        const auto memberPoint = [&](int id) {
            auto* row = item("visualTouchMember_" + QString::number(id));
            return row ? row->mapToScene(QPointF(32, row->height() / 2)).toPoint() : QPoint();
        };
        QTRY_VERIFY(!memberPoint(3).isNull());
        QTest::mouseClick(&window, Qt::LeftButton, {}, memberPoint(3));
        QCOMPARE(controller.selectedNote(), 3);
        auto* shorter = item("visualHoldTail_3");
        QVERIFY(shorter && shorter->property("highlighted").toBool() && !item("visualHoldBody_3"));
        auto* focus = item("visualSustainFocus_3");
        QVERIFY(focus && focus->isVisible() && focus->height() < longest->height());
        QVERIFY(qAbs(shorter->mapToScene({0,0}).y() - (start.y() - 40)) < 1);
        QTest::mouseClick(&window, Qt::LeftButton, {}, start);
        QTRY_VERIFY(list->isVisible());
        QTRY_VERIFY(item("visualTouchResize_3"));
        auto* grip = item("visualTouchResize_3");
        QVERIFY(grip && grip->isVisible());
        QCOMPARE(grip->childItems().first()->property("text").toString(), "↕ 8:1");
        const auto from = center(grip);
        const auto to = from - QPoint(0,120);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mousePress(&window, Qt::LeftButton, {}, from);
        QTest::mouseMove(&window, to);
        QCOMPARE(document.chartText(), chart);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, to);
        QTRY_COMPARE(document.chartText(), QString(chart).replace("D5hf[8:1]", "D5hf[2:1]"));
        QCOMPARE(edits.count(), 1);
        controller.requestHistory(false);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == chart);
        QTest::mouseClick(&window, Qt::LeftButton, {}, start);
        QTRY_VERIFY(list->isVisible());
        QTRY_VERIFY(!memberPoint(2).isNull());
        QTest::mouseClick(&window, Qt::RightButton, {}, memberPoint(2));
        QTRY_COMPARE(document.chartText(), QString(chart).remove("/B4f"));
        QCOMPARE(edits.count(), 2);
        QTRY_COMPARE(controller.notes().size(), 4);
        document.setChartText("(120){4}A1/B2/C,");
        QTRY_COMPARE(controller.notes().size(), 3);
        QVERIFY(item("visualTouchCount_0") && !item("visualHoldBody_0"));
        QTest::mouseClick(&window, Qt::LeftButton, {}, start);
        QTRY_VERIFY(list->isVisible());
        QTRY_VERIFY(!memberPoint(1).isNull());
        QTest::mouseClick(&window, Qt::RightButton, {}, memberPoint(1));
        QTRY_COMPARE(controller.notes().size(), 2);
        QVERIFY(!item("visualTouchCount_0") && item("visualNote_0") && item("visualNote_1"));
        QCOMPARE(document.chartText(), "(120){4}A1/C,");
    }

    void cancellingGroupedTouchResizeReleasesThePointer()
    {
        const QString chart = "(120){4}B1h[4:1]/C/B4f/D5hf[8:1]/E2,,5,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 5);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(window && tracks);
        window->resize(360, 400);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto center = [](QQuickItem* item) { return item->mapToScene(item->boundingRect().center()).toPoint(); };
        const auto item = [&](const QString& name) { return findItem(tracks.get(), name); };
        auto* note = item("visualNote_0");
        QVERIFY(note);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, center(note));
        QTRY_VERIFY(item("visualTouchResize_3"));
        auto* grip = item("visualTouchResize_3");
        const auto from = center(grip);
        const auto to = from - QPoint(0, 110);
        const auto revision = document.documentRevision();
        QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
        QTest::mouseMove(window.get(), to);
        QVERIFY(tracks->property("holding").toBool());
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, to);
        QTRY_VERIFY(!tracks->property("holding").toBool());
        QVERIFY(!item("visualTouchGroupList")->isVisible());
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
        // A subsequent grid step must move the chart again.
        controller.seekGrid(1.75);
        QTRY_COMPARE(tracks->property("anchor").toDouble(), 1.75);
    }

    void groupedTouchScrollingStaysInTheList()
    {
        const auto chart = QStringLiteral("(120){4}A1/A2/A3/A4/A5/A6/A7/A8/B1/B2/B3/B4/B5/B6/B7/B8/C,1,2,");
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 17);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", 300}, {"height", 330}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(window && tracks);
        window->resize(300, 330);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto center = [](QQuickItem* item) { return item->mapToScene(item->boundingRect().center()).toPoint(); };
        const auto item = [&](const QString& name) { return findItem(tracks.get(), name); };
        auto* first = item("visualNote_0");
        auto* list = item("visualTouchGroupList");
        QVERIFY(first && list);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, center(first));
        QTRY_VERIFY(list->isVisible() && list->property("count").toInt() == 17);
        QTRY_VERIFY(list->height() > 0 && list->property("contentHeight").toDouble() > list->height());
        QTRY_VERIFY(item("visualGroupScroll_Touch") && item("visualGroupScroll_Touch")->isVisible());
        QTRY_VERIFY(item("visualTouchMember_0") && item("visualTouchMember_0")->isVisible());
        const auto here = center(list);
        QTest::mouseMove(window.get(), here);
        const auto initial = controller.playheadSecond();
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        wheelAt(window.get(), here, {0, 120});
        QCOMPARE(controller.playheadSecond(), initial);
        QVERIFY(list->isVisible());
        wheelAt(window.get(), here, {0, -120});
        QTRY_VERIFY_WITH_TIMEOUT(list->property("contentY").toDouble() > 0, 1200);
        wheelAt(window.get(), here, {0, -1200});
        QTRY_VERIFY_WITH_TIMEOUT(list->property("atYEnd").toBool(), 2500);
        wheelAt(window.get(), here, {0, -120});
        QVERIFY(list->isVisible());
        QVERIFY(seeks.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!list->property("moving").toBool(), 1500);
        auto* last = item("visualTouchMember_16");
        QVERIFY(last && last->isVisible());
        QVERIFY(list->boundingRect().contains(list->mapFromItem(last, last->boundingRect().center())));
        QTest::mouseMove(window.get(), center(last));
        QTRY_VERIFY_WITH_TIMEOUT(last->property("containsMouse").toBool(), 1000);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, center(last));
        QTRY_COMPARE_WITH_TIMEOUT(controller.selectedNote(), 16, 1000);
        QVERIFY(!list->isVisible());
        QCOMPARE(document.chartText(), chart);
    }

    void crowdedTempoLabels()
    {
        document.setChartText("(120){32},(140){32},(160){32},(180){32},");
        QTRY_COMPARE(controller.tempos().size(), 4);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 100},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(360,400);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* badge = findItem(tracks.get(), "visualTempoBadge_0");
        QVERIFY(badge && !findItem(tracks.get(), "visualTempoBadge_1"));
        const auto checkSpacing = [&](const char* name, double minimum) {
            auto values = tracks->property(name);
            if (values.canConvert<QJSValue>()) values = values.value<QJSValue>().toVariant();
            const auto guides = values.toList();
            QVERIFY(guides.size() > 1);
            double previous = -100;
            for (const auto& item : guides) {
                const auto mark = item.toMap()["second"].toDouble();
                QVERIFY((mark - previous) * 100 > minimum - 1e-5);
                previous = mark;
            }
        };
        checkSpacing("guides", 6.);
        checkSpacing("guideLabels", 16.);
        for (const auto& tempo : controller.tempos()) {
            const auto second = tempo.toMap()["second"].toDouble();
            QCOMPARE(controller.guideAt(second, 4)["second"].toDouble(), second);
        }
        auto* list = findItem(tracks.get(), "visualTempoGroupList");
        QVERIFY(list && !list->isVisible());
        QTest::mouseMove(&window, {180,30});
        QTest::mouseMove(&window, badge->mapToScene(badge->boundingRect().center()).toPoint());
        QTRY_VERIFY(list->isVisible());
        QCOMPARE(list->property("count").toInt(), 4);
        auto* time = findItem(tracks.get(), "visualTempoTime_0");
        QVERIFY(time && time->property("text").toString() == "0:01.250");
        QTRY_VERIFY_WITH_TIMEOUT(findItem(tracks.get(), "visualTempoMember_2"), 1500);
        auto* third = findItem(tracks.get(), "visualTempoMember_2");
        const auto at = third->mapToScene(third->boundingRect().center()).toPoint();
        const auto revision = document.documentRevision();
        QTest::mouseMove(&window, at);
        QTest::mouseClick(&window, Qt::LeftButton, {}, at);
        QTest::mouseDClick(&window, Qt::LeftButton, {}, at);
        auto* input = findItem(tracks.get(), "visualInlineBpm");
        QVERIFY(input);
        QTRY_VERIFY(input->hasActiveFocus() && !list->isVisible());
        QCOMPARE(input->property("text").toString(), "160");
        QTest::keyClick(&window, Qt::Key_0);
        QTest::keyClick(&window, Qt::Key_Return);
        QVERIFY(input->hasActiveFocus() && !input->property("validValue").toBool());
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!input->isVisible());
        QCOMPARE(document.documentRevision(), revision);
        tracks->setProperty("pixelsPerSecond", 600);
        QTRY_VERIFY(findItem(tracks.get(), "visualTempoBadge_1") && findItem(tracks.get(), "visualTempoBadge_3"));
    }

    void tempoBadgeGestures()
    {
        document.setChartText("(120){4}1,(180){4}2,");
        QTRY_COMPARE(controller.tempos().size(), 2);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 150},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(360, 400);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto badge = [&](int index) { return findItem(tracks.get(), "visualTempoBadge_" + QString::number(index)); };
        const auto center = [](QQuickItem* item) { return item->mapToScene(item->boundingRect().center()).toPoint(); };
        QVERIFY(badge(0) && badge(1));
        const auto revision = document.documentRevision();
        QTest::mouseClick(window.get(), Qt::RightButton, {}, center(badge(0)));
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, center(badge(1)));
        QTRY_COMPARE(controller.playheadSecond(), 1.75);
        controller.seekGrid(1.25);
        auto* input = findItem(tracks.get(), "visualInlineBpm");
        QVERIFY(input);
        const auto openEditor = [&](QQuickItem* item) {
            const QPoint pos = center(item);
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, pos);
            QTest::mouseDClick(window.get(), Qt::LeftButton, {}, pos);
        };
        openEditor(badge(1));
        QTRY_VERIFY(input->hasActiveFocus());
        QTest::keyClick(window.get(), Qt::Key_9);
        workspace.setPlaybackReadOnly(true);
        QTRY_VERIFY(!input->isVisible());
        QTest::mouseClick(window.get(), Qt::RightButton, {}, center(badge(1)));
        workspace.setPlaybackReadOnly(false);
        QCOMPARE(document.documentRevision(), revision);
        openEditor(badge(1));
        QTRY_VERIFY(input->hasActiveFocus());
        QTest::keyClick(window.get(), Qt::Key_2);
        QTest::keyClick(window.get(), Qt::Key_0);
        QTest::keyClick(window.get(), Qt::Key_5);
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_COMPARE(document.chartText(), "(120){4}1,(205){4}2,");
        QCOMPARE(document.documentRevision(), revision + 1);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), "(120){4}1,(180){4}2,");
        QTRY_COMPARE(controller.tempos().size(), 2);
        openEditor(badge(1));
        QTRY_VERIFY(input->hasActiveFocus());
        document.setChartText("(75){4}3,");
        QTRY_VERIFY(!input->isVisible());
        QCOMPARE(document.chartText(), "(75){4}3,");
        document.setChartText("");
        QTRY_VERIFY(controller.mapReady() && badge(-1));
        openEditor(badge(-1));
        QTRY_VERIFY(input->hasActiveFocus());
        QTest::keyClick(window.get(), Qt::Key_9);
        QTest::keyClick(window.get(), Qt::Key_0);
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_COMPARE(controller.initialBpm(), 90.0);
    }

    void pointerNavigationPausesWithoutConsumingTheGesture()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1040}, {"height", 800}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1040, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto point = [tracks](int x, int y) { return tracks->mapToScene(QPoint(x, y)).toPoint(); };
        const int y = qRound(tracks->property("lockY").toReal());
        const QPoint tap = point(laneX(tracks, 1), y);
        QSignalSpy pause(area.get(), SIGNAL(navigationGesture()));
        QVERIFY(pause.isValid());
        QVERIFY(connect(area.get(), SIGNAL(navigationGesture()), this, SLOT(pauseTestTransport())));
        const auto revision = document.documentRevision();

        workspace.setPlaybackReadOnly(true);
        QTest::mouseMove(window.get(), tap);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, tap);
        QCOMPARE(pause.size(), 0);
        const QPoint rail = point(10, 180);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, rail);
        QTest::mouseMove(window.get(), rail + QPoint(0, 1));
        QCOMPARE(pause.size(), 0);
        QTest::mouseMove(window.get(), rail + QPoint(0, 45));
        QCOMPARE(pause.size(), 1);
        QVERIFY(!workspace.playbackReadOnly());
        QTest::mouseMove(window.get(), rail + QPoint(0, 55));
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, rail + QPoint(0, 55));
        QCOMPARE(pause.size(), 1);
        QVERIFY(tracks->property("anchor").toDouble() > controller.playheadSecond());
        QCOMPARE(controller.playheadSecond(), 1.25);

        workspace.setPlaybackReadOnly(true);
        wheelAt(window.get(), tap, {0, 120});
        QCOMPARE(pause.size(), 2);
        QVERIFY(!workspace.playbackReadOnly());
        QCOMPARE(controller.playheadSecond(), 1.75);
        wheelAt(window.get(), tap, {0, 120}, {}, Qt::ShiftModifier);
        QCOMPARE(pause.size(), 3);
        QVERIFY(tracks->property("anchor").toDouble() > controller.playheadSecond());
        wheelAt(window.get(), tap, {0, 120}, {}, Qt::ControlModifier);
        QCOMPARE(pause.size(), 4);
        QVERIFY(area->property("zoom").toDouble() > 1.0);
        auto* reset = findItem(area.get(), "visualResetZoom");
        QVERIFY(reset && reset->isEnabled() && reset->isVisible());
        const auto anchor = tracks->property("anchor").toDouble();
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, reset->mapToScene(reset->boundingRect().center()).toPoint());
        QCOMPARE(area->property("zoom").toDouble(), 1.);
        QCOMPARE(tracks->property("anchor").toDouble(), anchor);
        QCOMPARE(controller.playheadSecond(), 1.75);
        QVERIFY(!reset->isEnabled() && tracks->hasActiveFocus());

        // Pausing on a lane drag must not turn its release into a chart edit.
        tracks->setProperty("pannedSecond", qQNaN());
        controller.seekSlot(0);
        workspace.setPlaybackReadOnly(true);
        const QPoint target = point(laneX(tracks, 6), y);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, tap);
        QTest::mouseMove(window.get(), target);
        QVERIFY(!workspace.playbackReadOnly());
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, target);
        QCOMPARE(pause.size(), 5);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, target);
        QCOMPARE(document.documentRevision(), revision + 1);
    }

    void workspaceControls()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1040}, {"height", 800}});
        QVERIFY(area);
        auto qmlWindow = createWindow();
        QVERIFY(qmlWindow);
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
        auto* rotate = findItem(area.get(), "visualTransform_rotate_cw_45");
        auto* left = findItem(area.get(), "visualTransform_mirror_lr");
        auto* up = findItem(area.get(), "visualTransform_mirror_ud");
        auto* counter = findItem(area.get(), "visualTransform_rotate_ccw_45");
        QVERIFY(rotate && left && up && counter);
        QCOMPARE(up->property("turn").toInt(), 90);
        QCOMPARE(left->property("turn").toInt(), 0);
        QVERIFY(!rotate->property("reverse").toBool() && counter->property("reverse").toBool());
        auto* tracks = area->findChild<QQuickItem*>("visualChartTracks");
        QVERIFY(tracks);
        const int slotCount = controller.slotCount();
        const auto revision = document.documentRevision();
        for (int division : {4, 8, 12, 16, 24, 32}) {
            auto* button = findItem(area.get(), "visualSubdivision_" + QString::number(division));
            QVERIFY(button);
            QTest::mouseClick(&window, Qt::LeftButton, {}, center(button));
            QCOMPARE(tracks->property("subdivision").toInt(), division);
            QVERIFY(button->property("selected").toBool());
        }
        QCOMPARE(controller.slotCount(), slotCount);
        QCOMPARE(document.documentRevision(), revision);
        const QString original = document.chartText();
        QVERIFY(!rotate->isVisible() && !rotate->isEnabled());
        frame.clear();
        controller.pressSlot(0, 3, 7);
        controller.release(0);
        // Selection inserts the transform section. Hit-test its first rendered frame.
        window.update();
        QTRY_VERIFY(!frame.isEmpty());
        QVERIFY(rotate->isVisible() && rotate->isEnabled());
        QCOMPARE(center(left).y(), center(up).y());
        QCOMPARE(center(rotate).y(), center(counter).y());
        QCOMPARE(center(left).x(), center(rotate).x());
        QVERIFY(center(up).x() > center(left).x() && center(rotate).y() > center(left).y());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(rotate));
        QTRY_COMPARE(document.chartText(), QString(original).replace("7x", "8x"));
        QTest::keySequence(&window, QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        QTRY_COMPARE(controller.slotId(), 0);
        auto* check = findItem(area.get(), "visualModifier_b");
        QVERIFY(check);
        const bool previous = controller.defaultBreak();
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(check));
        QCOMPARE(controller.defaultBreak(), !previous);
        auto* hold = findItem(area.get(), "visualTool_Hold");
        auto* touch = findItem(area.get(), "visualTool_Touch");
        auto* slide = findItem(area.get(), "visualTool_Slide");
        QVERIFY(hold && hold->isEnabled() && touch && touch->isEnabled() && slide && slide->isEnabled());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(slide));
        QCOMPARE(controller.tool(), "slide");
        const auto x = controller.defaultEx();
        controller.beginSlideStroke(4, -1);
        controller.finishSlideStroke(5, true);
        QTRY_COMPARE(controller.selectedNote(), 4);
        // Selection reveals the branch and segment rows above the shape grid.
        frame.clear();
        window.update();
        QTRY_VERIFY(!frame.isEmpty());
        auto* straight = findItem(area.get(), "visualSlideShape_-");
        auto* wifi = findItem(area.get(), "visualSlideShape_w");
        auto* curve = findItem(area.get(), "visualSlideShape_pp");
        QVERIFY(!straight && !wifi);
        QVERIFY(curve && curve->isEnabled() && curve->isVisible());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(curve));
        QTRY_VERIFY(controller.mapReady() && controller.selectedNote() == 4
            && controller.notes().last().toMap()["slideShape"].toString() == "pp");
        QQuickItem* duration = nullptr;
        QTRY_VERIFY((duration = findItem(area.get(), "visualSlideDuration_8:1"))
            && duration->isVisible() && duration->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(duration, "click"));
        QTRY_VERIFY(controller.selectedNote() == 4 && document.chartText().contains("pp5[8:1]"));
        QVERIFY(!findItem(area.get(), "visualModifier_?"));
        for (const QString flag : {"trackBreak", "x", "b"}) {
            auto* box = findItem(area.get(), "visualModifier_" + flag);
            QVERIFY(box && box->isEnabled());
            const int revision = document.documentRevision();
            QVERIFY(QMetaObject::invokeMethod(box, "click"));
            QTRY_VERIFY(document.documentRevision() == revision + 1 && controller.selectedNote() == 4);
        }
        QCOMPARE(controller.notes().last().toMap()["slideBreak"].toBool(), true);
        QCOMPARE(controller.notes().last().toMap()["isEx"].toBool(), !x);
        const auto solo = document.chartText();
        auto invokeButton = [&](const QString& name) {
            QQuickItem* button = nullptr;
            QTRY_VERIFY2((button = findItem(area.get(), name)) && button->isEnabled() && button->isVisible(), qPrintable(name));
            QVERIFY(QMetaObject::invokeMethod(button, "click"));
        };
        QVERIFY(!findItem(area.get(), "visualBranchPicker")->isVisible());
        invokeButton("visualAddBranch");
        QTRY_COMPARE(controller.selectedNote(), 5);
        QVERIFY(!findItem(area.get(), "visualPreviousBranches")->isVisible());
        QVERIFY(!findItem(area.get(), "visualNextBranches")->isVisible());
        const auto shared = document.chartText();
        QVERIFY(shared.contains('*'));
        invokeButton("visualExtendChain");
        QTRY_COMPARE(controller.segmentIndex(), 1);
        invokeButton("visualSegment_0");
        QCOMPARE(controller.segmentIndex(), 0);
        invokeButton("visualShortenChain");
        QTRY_VERIFY(controller.mapReady() && document.chartText() == shared);
        invokeButton("visualBranch_0");
        QCOMPARE(controller.selectedNote(), 4);
        invokeButton("visualBranch_1");
        invokeButton("visualRemoveBranch");
        QTRY_VERIFY(controller.mapReady() && document.chartText() == solo);
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(hold));
        QCOMPARE(controller.tool(), "hold");
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(touch));
        QCOMPARE(controller.tool(), "touch");
        frame.clear();
        window.update();
        QTRY_VERIFY(!frame.isEmpty());
        auto* touchHold = findItem(area.get(), "visualSubtool_touch_hold");
        QVERIFY(touchHold && touchHold->isVisible());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(touchHold));
        QCOMPARE(controller.tool(), "touch_hold");
        auto* touchIcon = findItem(touch, "visualToolIcon_Touch");
        QVERIFY(touchIcon);
        QTRY_COMPARE(touchIcon->property("source").toUrl().path(), "/touch_hold");
        auto* label = findItem(touch, "visualToolLabel_Touch");
        QVERIFY(label);
        QCOMPARE(label->property("text").toString(), "Touch Hold");
        QTRY_VERIFY(label->property("truncated").isValid() && !label->property("truncated").toBool());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(touch));
        QCOMPARE(controller.tool(), "touch");
        QTRY_COMPARE(touchIcon->property("source").toUrl().path(), "/touch");
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(touch));
        QCOMPARE(controller.tool(), "touch_hold");
        auto* firework = findItem(area.get(), "visualModifier_f");
        QVERIFY(firework && firework->isVisible());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center(exit));
        QVERIFY(!controller.enabled());
    }

    void wifiSharesOneHeadAndThreeTargets_data()
    {
        QTest::addColumn<int>("head");
        for (int key = 1; key <= 8; ++key)
            QTest::newRow(qPrintable(QString("star %1").arg(key))) << key;
    }

    void wifiSharesOneHeadAndThreeTargets()
    {
        QFETCH(int, head);
        const int end = (head + 3) % 8 + 1;
        const auto chart = QString("(120){4}%1w%2[4:1],,,").arg(head).arg(end);
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 180},
            {"width", 420}, {"height", 540}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(420, 540);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto revision = document.documentRevision();
        const auto lock = tracks->property("lockY").toDouble();
        const QList<int> lanes{end, (head + 2) % 8 + 1, (head + 4) % 8 + 1};
        for (int i = 0; i < lanes.size(); ++i) {
            auto* arm = findItem(tracks.get(), "visualSlideLeg_0_" + QString::number(i));
            QVERIFY(arm && arm->isVisible());
            const auto from = arm->property("from").toPointF();
            const auto to = arm->property("to").toPointF();
            QCOMPARE(qRound(from.x()), laneX(tracks.get(), head));
            QCOMPARE(qRound(to.x()), laneX(tracks.get(), lanes[i]));
            QCOMPARE(from.y(), lock - 90);
            QCOMPARE(to.y(), lock - 180);
            controller.selectBox(controller.mapEpoch(), {});
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, (from * 0.2 + to * 0.8).toPoint());
            QCOMPARE(controller.selectedNote(), 0);
            QCOMPARE(controller.segmentIndex(), 0);
            QVERIFY(arm->property("focusedLeg").toBool());
        }
        controller.copyBox(false);
        controller.pasteBox();
        QTRY_VERIFY(controller.pastePending());
        QCOMPARE(controller.pasteInfo()["count"].toInt(), 1);
        for (int i = 0; i < lanes.size(); ++i) {
            auto* arm = findItem(tracks.get(), "visualGhostSlideLeg_0_" + QString::number(i));
            QVERIFY(arm && arm->isVisible());
            QCOMPARE(qRound(arm->property("to").toPointF().x()), laneX(tracks.get(), lanes[i]));
        }
        controller.cancelPlacement();
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void placementToolsReflectDefaults()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1100}, {"height", 720}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1100, 720);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto item = [&](const QString& name) { return findItem(area.get(), name); };
        auto* tracks = item("visualChartTracks");
        auto* tap = item("visualToolIcon_Tap");
        auto* hold = item("visualToolIcon_Hold");
        auto* star = item("visualToolIcon_Slide");
        auto* fire = item("visualToolFirework_Touch");
        auto* path = item("visualToolTrack_Slide");
        QVERIFY(tracks && tap && hold && star && fire && path);
        tracks->forceActiveFocus();
        const auto rev = document.documentRevision();
        const auto flag = [&](Qt::Key k) { QTest::keyClick(window.get(), k); };
        auto sprite = [](QQuickItem* icon) { return icon->property("source").toUrl().path(); };
        if (!controller.defaultBreak()) flag(Qt::Key_B);
        if (!controller.defaultEx()) flag(Qt::Key_X);
        QCOMPARE(sprite(tap), "/tap_break_ex");
        QTRY_COMPARE(tap->property("status").toInt(), 1);
        flag(Qt::Key_2);
        QCOMPARE(sprite(tap), "/tap");
        QCOMPARE(sprite(hold), "/hold_break_ex");
        QTRY_COMPARE(hold->property("status").toInt(), 1);
        flag(Qt::Key_3);
        QCOMPARE(sprite(star), "/star_break_ex");
        QTRY_COMPARE(star->property("status").toInt(), 1);
        if (!controller.defaultSlideBreak()) controller.toggleModifier("trackBreak");
        QVERIFY(path->isVisible());
        QCOMPARE(sprite(path), "/track/slide_track_break");
        QTRY_COMPARE(path->property("status").toInt(), 1);
        controller.press(0, 1);
        controller.release(0);
        QCOMPARE(sprite(star), "/slide");
        QVERIFY(!path->isVisible());
        flag(Qt::Key_Escape);
        QVERIFY(path->isVisible());
        controller.toggleModifier("trackBreak");
        flag(Qt::Key_B);
        flag(Qt::Key_X);
        QCOMPARE(sprite(star), "/slide");
        flag(Qt::Key_4);
        if (!controller.defaultFirework()) flag(Qt::Key_F);
        QVERIFY(fire->isVisible());
        flag(Qt::Key_4);
        QCOMPARE(controller.tool(), "touch_hold");
        QVERIFY(fire->isVisible());
        flag(Qt::Key_V);
        QVERIFY(!fire->isVisible());
        flag(Qt::Key_V);
        QVERIFY(fire->isVisible());
        flag(Qt::Key_F);
        QVERIFY(!fire->isVisible());
        QCOMPARE(document.documentRevision(), rev);
    }

    void dragSlideHeadProjection_data()
    {
        QTest::addColumn<QString>("chord");
        QTest::addColumn<int>("key");
        QTest::addColumn<bool>("valid");
        QTest::newRow("straight") << QString("1-5[4:1]") << 2 << true;
        QTest::newRow("shared") << QString("1-5[4:1]*-7[4:1]") << 2 << true;
        QTest::newRow("invalid sibling") << QString("1-5[4:1]*-7[4:1]") << 7 << false;
        QTest::newRow("paired wifi") << QString("1w5[4:1]") << 3 << false;
    }

    void dragSlideHeadProjection()
    {
        QFETCH(QString, chord);
        QFETCH(int, key);
        QFETCH(bool, valid);
        const auto original = "(120){4}" + chord + ",";
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == original);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1210}, {"height", 800}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1210, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto target = [&](int lane) {
            return tracks->mapToScene(QPointF(laneX(tracks, lane), tracks->property("lockY").toDouble())).toPoint();
        };
        const auto revision = document.documentRevision();
        QTest::mousePress(window.get(), Qt::LeftButton, {}, target(1));
        QTest::mouseMove(window.get(), target(key));
        QCOMPARE(controller.dragKey(), key);
        QCOMPARE(tracks->property("previewStart").toInt(), valid ? key : 0);
        QCOMPARE(tracks->property("invalidHeadDrop").toBool(), !valid);
        auto* warning = findItem(tracks, "visualInvalidHeadDrop");
        QVERIFY(warning && warning->isVisible() == !valid);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, target(key));
        QCOMPARE(tracks->property("previewStart").toInt(), 0);
        QVERIFY(!tracks->property("invalidHeadDrop").toBool());
        if (valid) {
            chord.front() = QChar('0' + key);
            QTRY_COMPARE(document.chartText(), "(120){4}" + chord + ",");
            QCOMPARE(document.documentRevision(), revision + 1);
            QTest::keySequence(window.get(), QKeySequence::Undo);
        } else QCOMPARE(document.documentRevision(), revision);
        QTRY_COMPARE(document.chartText(), original);
    }

    void endpointPreviewIsTransient_data()
    {
        QTest::addColumn<QString>("chart");
        QTest::addColumn<int>("node");
        QTest::addColumn<int>("choice");
        QTest::addColumn<QString>("projected");
        QTest::newRow("paired end") << QString("(120){4}1w5[4:1],") << 1 << 3 << QString("73");
        QTest::newRow("shared head") << QString("(120){4}1-5[4:1]*-7[4:1],") << 0 << 2 << QString("2527");
        QTest::newRow("middle key") << QString("(120){4}1-4-8[4:1],") << 1 << 5 << QString("1558");
    }

    void endpointPreviewIsTransient()
    {
        QFETCH(QString, chart);
        QFETCH(int, node);
        QFETCH(int, choice);
        QFETCH(QString, projected);
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1210}, {"height", 800}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 410}, {"height", 410}});
        auto window = createWindow();
        QVERIFY(area && disc && window);
        window->resize(1210, 800);
        area->setParentItem(window->contentItem());
        disc->setParentItem(area->property("previewHost").value<QQuickItem*>());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto revision = document.documentRevision();
        auto* picker = findItem(area.get(), "visualLaneNode_" + QString::number(node));
        auto* preview = findItem(disc.get(), "visualSlidePreview");
        QVERIFY(picker && picker->isVisible() && preview);
        const auto center = [](QQuickItem* item) { return item->mapToScene(item->boundingRect().center()).toPoint(); };
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, center(picker));
        QQuickItem* option = nullptr;
        const auto name = QString("visualLaneOption_%1_%2").arg(node).arg(choice);
        QTRY_VERIFY_WITH_TIMEOUT((option = findItem(window->contentItem(), name)) && option->width() > 0, 1200);
        QTest::mouseMove(window.get(), center(option));
        QTRY_COMPARE_WITH_TIMEOUT(area->property("activeLanePicker").value<QQuickItem*>(), picker, 1200);
        disc->setProperty("endpointPreview", area->property("endpointPreview"));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        QString ends;
        for (const auto& leg : preview->property("segments").toList()) {
            const auto values = leg.toMap();
            ends += values["startKey"].toString() + values["endKey"].toString();
            const auto name = QString("visualSlideLeg_%1_%2").arg(values["id"].toInt()).arg(values["index"].toInt());
            auto* path = findItem(tracks, name);
            QVERIFY(path);
            QCOMPARE(qRound(path->property("from").toPointF().x()), laneX(tracks, values["startKey"].toInt()));
            QCOMPARE(qRound(path->property("to").toPointF().x()), laneX(tracks, values["endKey"].toInt()));
        }
        QCOMPARE(ends, projected);
        const auto label = area->property("statusName").toString();
        QVERIFY(label.contains(QString("%1 → %2").arg(projected[0]).arg(projected[1])));
        QCOMPARE(tracks->property("previewStart").toInt(), projected[0].digitValue());
        QCOMPARE(preview->property("start").toInt(), projected[0].digitValue());
        QCOMPARE(document.documentRevision(), revision);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!area->property("activeLanePicker").value<QQuickItem*>(), 1200);
        disc->setProperty("endpointPreview", area->property("endpointPreview"));
        QCOMPARE(preview->property("start").toInt(), 1);
        QCOMPARE(tracks->property("previewStart").toInt(), 0);
        auto* first = findItem(tracks, "visualSlideLeg_0_0");
        QVERIFY(first);
        QCOMPARE(qRound(first->property("from").toPointF().x()), laneX(tracks, 1));
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(controller.segmentIndex(), 0);
        QCOMPARE(document.chartText(), chart);
        QCOMPARE(document.documentRevision(), revision);
    }

    void inspectorControlsOwnKeys_data()
    {
        QTest::addColumn<QString>("control");
        QTest::addColumn<int>("key");
        QTest::newRow("zoom and Delete") << QString("zoom") << int(Qt::Key_Delete);
        QTest::newRow("zoom and Break") << QString("zoom") << int(Qt::Key_B);
        QTest::newRow("zoom and tool") << QString("zoom") << int(Qt::Key_3);
        QTest::newRow("zoom and subdivision") << QString("zoom") << int(Qt::Key_BracketRight);
        QTest::newRow("lane and Delete") << QString("lane") << int(Qt::Key_Delete);
        QTest::newRow("lane and mode") << QString("lane") << int(Qt::Key_V);
        QTest::newRow("lane and Ex") << QString("lane") << int(Qt::Key_X);
        QTest::newRow("choose wifi end lane") << QString("lane") << int(Qt::Key_3);
        QTest::newRow("open wifi end lane") << QString("popup") << int(Qt::Key_3);
        QTest::newRow("keypad end lane") << QString("keypad") << int(Qt::Key_3);
    }

    void inspectorControlsOwnKeys()
    {
        QFETCH(QString, control);
        QFETCH(int, key);
        const QString chart = "(120){4}1w5[4:1],";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1040}, {"height", 780}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1040, 780);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* node = findItem(area.get(), "visualLaneNode_1");
        auto* zoom = findItem(area.get(), "visualZoom");
        QVERIFY(node && node->isVisible() && zoom);
        const auto revision = document.documentRevision();
        const int division = controller.division();
        if (control == "zoom") {
            QQuickItem* knob = nullptr;
            for (auto* child : zoom->childItems())
                if (child->property("visualPosition").isValid() && child->property("stepSize").isValid()) knob = child;
            QVERIFY(knob);
            knob->forceActiveFocus();
            QTest::keyClick(window.get(), Qt::Key_Right);
            QCOMPARE(area->property("zoom").toDouble(), 1.05);
            QVERIFY(knob->hasActiveFocus());
            QVERIFY(area->property("adjustingZoom").toBool());
            QVERIFY(area->property("statusName").toString().endsWith("105%"));
        } else {
            node->forceActiveFocus();
            QVERIFY(node->hasActiveFocus());
        }
        if (control == "popup") {
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, node->mapToScene(node->boundingRect().center()).toPoint());
            auto* popup = node->property("popup").value<QObject*>();
            QVERIFY(popup);
            QTRY_VERIFY(popup->property("visible").toBool());
        }
        QTest::keyClick(window.get(), Qt::Key(key), control == "keypad" ? Qt::KeypadModifier : Qt::NoModifier);
        if (control != "zoom" && key == Qt::Key_3) {
            QCOMPARE(document.chartText(), "(120){4}7w3[4:1],");
            QCOMPARE(document.documentRevision(), revision + 1);
            controller.requestHistory(false);
            QTRY_COMPARE(document.chartText(), chart);
            return;
        }
        QCOMPARE(document.chartText(), chart);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(controller.tool(), "tap");
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(controller.division(), division);
        QVERIFY(!controller.boxSelectionMode());
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QCOMPARE(document.documentRevision(), revision);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks && tracks->hasActiveFocus());
        QCOMPARE(controller.selectedNote(), 0);
        QTest::keyClick(window.get(), Qt::Key_3);
        QCOMPARE(controller.tool(), "slide");
    }

    void shortInspectorJumpsToTempoAndBack()
    {
        document.setChartText("(120){4}1-3[4:1]*-5[4:1],,,,");
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 500}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 500);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* viewport = findItem(area.get(), "visualInspectorScroll");
        auto* badge = findItem(area.get(), "visualPositionBadge");
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* more = findItem(area.get(), "visualInspectorMore");
        auto* field = findItem(area.get(), "visualPointBpm");
        auto* title = findItem(area.get(), "visualInspectorTitle");
        auto* heading = findItem(area.get(), "visualPropertyHeading");
        auto* fold = findItem(area.get(), "visualFoldTransform");
        auto* mirror = findItem(area.get(), "visualTransform_mirror_lr");
        QVERIFY(viewport && badge && tracks && more && field && title && heading && fold && mirror);
        QTRY_VERIFY(more->isVisible() && fold->isVisible());
        QVERIFY(title->property("title").toString().contains("Tap"));
        QVERIFY(heading->property("text").toString().contains("1/2"));
        auto* flick = viewport->property("contentItem").value<QQuickItem*>();
        QVERIFY(flick);
        const auto click = [&](QQuickItem* button) {
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, button->mapToScene(button->boundingRect().center()).toPoint());
        };
        const auto revision = document.documentRevision();
        flick->setProperty("contentY", 30.);
        click(badge);
        QTRY_VERIFY(field->hasActiveFocus());
        QTRY_VERIFY(field->mapToItem(viewport, {0, field->height()}).y() <= viewport->height());
        QVERIFY(flick->property("contentY").toReal() > 30.);
        QTest::keyClick(window.get(), Qt::Key_9);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTRY_VERIFY(tracks->hasActiveFocus());
        QCOMPARE(flick->property("contentY").toReal(), 30.);
        QCOMPARE(field->property("text").toString(), "120");
        click(more);
        QTRY_VERIFY(flick->property("contentY").toReal() > 30.);
        fold->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window.get(), Qt::Key_Space);
        QTRY_VERIFY(!mirror->isVisible());
        QTest::keyClick(window.get(), Qt::Key_Space);
        QTRY_VERIFY(mirror->isVisible());
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(controller.tool(), "tap");
        QCOMPARE(document.documentRevision(), revision);
    }

    void emptyChartGuidanceFollowsTool()
    {
        document.setChartText("(120){4},,,,");
        QTRY_VERIFY(controller.emptyChart());
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1024}, {"height", 680}});
        QVERIFY(area);
        auto* hint = findItem(area.get(), "visualFirstNoteHint");
        QVERIFY(hint && hint->isVisible());
        QSet<QString> messages;
        for (const auto& tool : {"tap", "hold", "slide", "touch", "touch_hold"}) {
            controller.setTool(tool);
            QVERIFY(hint->isVisible());
            messages.insert(hint->property("text").toString());
        }
        QCOMPARE(messages.size(), 4);
        document.setChartText("(120){4},,,A2,");
        QTRY_VERIFY(controller.mapReady() && !controller.emptyChart());
        QVERIFY(!hint->isVisible());
    }

    void inspectorFocusAndDrafts()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1000}, {"height", 365}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1000, 365);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* viewport = findItem(area.get(), "visualInspectorScroll");
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* start = findItem(area.get(), "visualStartBpm");
        auto* point = findItem(area.get(), "visualPointBpm");
        auto* division = findItem(area.get(), "visualSubdivisionInput");
        QVERIFY(viewport && tracks && start && point && division);
        const auto inView = [&](QQuickItem* field) {
            const auto top = field->mapToItem(viewport, QPointF{}).y();
            return top >= 0 && top + field->height() <= viewport->height() + 0.5;
        };
        const auto type = [&](QQuickItem* field, const QString& digits) {
            field->forceActiveFocus(Qt::TabFocusReason);
            QTest::keySequence(window.get(), QKeySequence::SelectAll);
            for (QChar c : digits) QTest::keyClick(window.get(), Qt::Key(Qt::Key_0 + c.digitValue()));
            QCOMPARE(field->property("text").toString(), digits);
        };
        const auto revision = document.documentRevision();
        const auto original = document.chartText();
        type(start, "90");
        QTRY_VERIFY_WITH_TIMEOUT(inView(start), 1000);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QCOMPARE(start->property("text").toString(), "120");
        QVERIFY(tracks->hasActiveFocus());
        type(division, "17");
        QTRY_VERIFY_WITH_TIMEOUT(inView(division), 1000);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QCOMPARE(division->property("text").toString(), "4");
        QCOMPARE(controller.division(), 4);
        type(start, "0");
        tracks->forceActiveFocus();
        QCOMPARE(start->property("text").toString(), "120");

        controller.seekGrid(1.75);
        type(point, "189");
        QTRY_VERIFY_WITH_TIMEOUT(inView(point), 1000);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QCOMPARE(point->property("text").toString(), "120");
        type(point, "172");
        controller.seekGrid(2.25);
        QCOMPARE(point->property("text").toString(), "120");
        QCOMPARE(document.documentRevision(), revision);
        type(point, "180");
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_COMPARE(controller.tempos().size(), 2);
        QCOMPARE(controller.tempos().last().toMap().value("bpm").toDouble(), 180.0);
        QCOMPARE(controller.tempos().last().toMap().value("second").toDouble(), 2.25);
        QCOMPARE(document.documentRevision(), revision + 1);
        QVERIFY(tracks->hasActiveFocus());
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
    }

    void invalidInspectorInputRetainsFocus_data()
    {
        QTest::addColumn<QString>("inputName");
        QTest::addColumn<QString>("entry");
        QTest::newRow("subdivision") << QString("visualSubdivisionInput") << QString("385");
        QTest::newRow("start bpm") << QString("visualStartBpm") << QString("0");
        QTest::newRow("current bpm") << QString("visualPointBpm") << QString("0");
        QTest::newRow("unfinished offset") << QString("visualFirst") << QString("-");
        QTest::newRow("duration denominator") << QString("visualDurationDen") << QString("0");
        QTest::newRow("duration numerator") << QString("visualDurationNum") << QString("0");
    }

    void invalidInspectorInputRetainsFocus()
    {
        QFETCH(QString, inputName);
        QFETCH(QString, entry);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1000}, {"height", 650}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1000, 650);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        controller.setTool("hold");
        const auto revision = document.documentRevision();
        const auto source = document.chartText();
        auto* field = findItem(area.get(), inputName);
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(field && field->isVisible() && tracks);
        const auto original = field->property("text").toString();
        field->forceActiveFocus();
        QTest::keySequence(window.get(), QKeySequence::SelectAll);
        for (const auto ch : entry)
            QTest::keyClick(window.get(), ch == '-' ? Qt::Key_Minus : Qt::Key(Qt::Key_0 + ch.digitValue()));
        QCOMPARE(field->property("text").toString(), entry);
        // Entering the numerator must not silently discard a bad denominator.
        if (inputName == "visualDurationDen") findItem(area.get(), "visualDurationNum")->forceActiveFocus();
        QTest::keyClick(window.get(), inputName == "visualFirst" ? Qt::Key_Enter : Qt::Key_Return);
        QVERIFY(field->hasActiveFocus());
        QCOMPARE(field->property("selectedText").toString(), entry);
        QVERIFY(field->property("showError").toBool());
        QVERIFY(!field->property("errorHint").toString().isEmpty());
        QTest::keyClick(window.get(), Qt::Key_7);
        QCOMPARE(field->property("text").toString(), "7");
        QVERIFY(!field->property("showError").toBool());
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QCOMPARE(field->property("text").toString(), original);
        QVERIFY(tracks->hasActiveFocus());
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), source);
    }

    void rhythmControls()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 1200}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 1200);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* start = findItem(area.get(), "visualStartBpm");
        auto* point = findItem(area.get(), "visualPointBpm");
        auto* apply = findItem(area.get(), "visualApplyBpm");
        auto* offset = findItem(area.get(), "visualFirst");
        auto* remove = findItem(area.get(), "visualDeleteBpm");
        QVERIFY(start && offset && point && apply && remove);
        const auto center = [](QQuickItem* item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint(); };
        QCOMPARE(center(start).y(), center(offset).y());
        QCOMPARE(center(point).y(), center(apply).y());
        QCOMPARE(center(apply).y(), center(remove).y());
        QVERIFY(center(start).x() < center(offset).x() && center(point).x() < center(apply).x()
            && center(apply).x() < center(remove).x());
        const auto enter = [&](QQuickItem* field, const QList<Qt::Key>& digits) {
            field->forceActiveFocus();
            QTest::keySequence(window.get(), QKeySequence::SelectAll);
            for (const auto digit : digits) QTest::keyClick(window.get(), digit);
        };
        enter(start, {Qt::Key_9, Qt::Key_0});
        const auto revision = document.documentRevision();
        workspace.setPlaybackReadOnly(true);
        QVERIFY(!start->isEnabled() && !offset->isEnabled() && !apply->isEnabled());
        QCOMPARE(start->property("text").toString(), "120");
        workspace.setPlaybackReadOnly(false);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(start->isEnabled());
        enter(start, {Qt::Key_1, Qt::Key_5, Qt::Key_0});
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_COMPARE(controller.initialBpm(), 150.0);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(controller.initialBpm(), 120.0);
        QTest::keySequence(window.get(), QKeySequence::Redo);
        QTRY_COMPARE(controller.initialBpm(), 150.0);
        controller.seekGrid(1.65);
        enter(point, {Qt::Key_1, Qt::Key_8, Qt::Key_0});
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, apply->mapToScene(apply->boundingRect().center()).toPoint());
        QTRY_COMPARE(controller.tempos().size(), 2);
        QCOMPARE(controller.tempos().last().toMap().value("bpm").toDouble(), 180.0);
    }

    void readOnlyBeatLeadsToSource_data()
    {
        QTest::addColumn<QString>("chart");
        QTest::addColumn<double>("second");
        QTest::addColumn<QString>("tool");
        QTest::newRow("bad hold") << QString("(120){4}3h[,E") << 1.25 << QString("tap");
        QTest::newRow("finer grid") << QString("(120){4}3h[,E") << 1.5 << QString("hold");
        QTest::newRow("slide head") << QString("(120){4}3h[,E") << 1.25 << QString("slide");
        QTest::newRow("trailing note") << QString("(120){4}1,3") << 1.75 << QString("tap");
    }

    void readOnlyBeatLeadsToSource()
    {
        QFETCH(QString, chart);
        QFETCH(double, second);
        QFETCH(QString, tool);
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 660}, {"subdivision", 8}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 660);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* reveal = findItem(area.get(), "visualRevealBlocked");
        QVERIFY(tracks && reveal && !reveal->isVisible());
        QSignalSpy requests(area.get(), SIGNAL(sourceRequested(int,int)));
        const auto revision = document.documentRevision();
        controller.setTool(tool);
        controller.seekGrid(second);
        QVERIFY(controller.playheadBlocked());
        if (chart.startsWith("(120){4}3h[") && second == 1.25) {
            auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 320}, {"height", 320},
                {"iconSkinRevision", "sd"}});
            QVERIFY(disc);
            disc->setParentItem(area->property("previewHost").value<QQuickItem*>());
            auto pos = controller.targetCenter(controller.playfield({320, 320}, 1), 6, {});
            QTest::mouseMove(window.get(), disc->mapToScene(pos).toPoint());
            QTRY_VERIFY(disc->property("lockedPlacement").toBool());
            QVERIFY(disc->property("hoverIcon").toString().isEmpty());
            QVERIFY(!findItem(disc.get(), "visualDiscBadge_0"));
            QVERIFY(!findItem(tracks, "visualNote_0"));
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, disc->mapToScene(pos).toPoint());
            QTRY_VERIFY(reveal->isVisible());
            controller.seekGrid(2.0);
            QVERIFY(!controller.playheadBlocked());
            QVERIFY(!reveal->isVisible());
            controller.seekGrid(second);
        }
        const auto target = tracks->mapToScene({qreal(laneX(tracks, 6)), tracks->property("lockY").toReal()}).toPoint();
        QTest::mouseMove(window.get(), target);
        QVERIFY(tracks->property("blockedTarget").toBool());
        auto* lock = findItem(tracks, "visualBlockedCell");
        QVERIFY(lock && lock->isVisible());
        QVERIFY(lock->boundingRect().contains(lock->mapFromScene(target)));
        QVERIFY(!findItem(tracks, "visualHoverGhost")->isVisible());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, target);
        QVERIFY(reveal->isVisible());
        QVERIFY(!findItem(area.get(), "visualToolHint")->isVisible());
        QVERIFY(!tracks->property("holding").toBool());
        QVERIFY(!controller.timelineSlidePending());
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QVERIFY(!reveal->isVisible());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, target);
        // The notice may have a non-zero button width before its parent row
        // has moved into the inspector. Click the button in the presented frame.
        QSignalSpy frame(window.get(), &QQuickWindow::frameSwapped);
        window->update();
        QTRY_VERIFY(!frame.isEmpty());
        QVERIFY(reveal->isVisible() && reveal->isEnabled() && !reveal->boundingRect().isEmpty());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, reveal->mapToScene(reveal->boundingRect().center()).toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(requests.size(), 1, 1500);
        QVERIFY(area->property("codeOpen").toBool());
        const int start = requests.first().at(0).toInt();
        const int end = requests.first().at(1).toInt();
        QVERIFY(start >= 0 && start < end && end <= chart.size());
        QVERIFY(chart.mid(start, end - start).contains('3'));
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void selectFirstNoteAtNewBeat_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("before");
        QTest::addColumn<double>("second");
        QTest::newRow("tap on blank chart") << QString("tap") << QString() << 1.25;
        QTest::newRow("hold after last comma") << QString("hold") << QString("(120){4}1,E") << 2.25;
        QTest::newRow("touch on finer grid") << QString("touch") << QString("(120){4}1,2,") << 1.5;
        QTest::newRow("touch hold on empty chart") << QString("touch_hold") << QString("E") << 1.25;
        QTest::newRow("existing chord") << QString("tap") << QString("(120){4}1,2,") << 1.75;
    }

    void selectFirstNoteAtNewBeat()
    {
        QFETCH(QString, tool);
        QFETCH(QString, before);
        QFETCH(double, second);
        document.setChartText(before);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == before);
        const bool touch = tool.startsWith("touch");
        controller.setDivision(8);
        controller.setTool(tool);
        controller.seekGrid(second);
        const auto revision = document.documentRevision();
        const int lane = touch ? 9 : 4;
        controller.press(-1, lane, "B5");
        if (tool.endsWith("hold")) controller.releaseTail(second + 0.25);
        else controller.release(lane, "B5");
        QTRY_COMPARE(document.documentRevision(), revision + 1);
        QTRY_VERIFY(controller.mapReady() && !controller.notes().isEmpty());
        const auto placed = controller.notes().last().toMap();
        QCOMPARE(placed["kind"].toString(), tool);
        QCOMPARE(placed["second"].toDouble(), second);
        QCOMPARE(controller.selectedNote(), placed["noteId"].toInt());
        QCOMPARE(controller.playheadSecond(), second);
        const QString inserted = document.chartText();
        const auto currentDefault = [&] { return touch ? controller.defaultFirework() : controller.defaultEx(); };
        const bool previous = currentDefault();
        controller.toggleModifier(touch ? "f" : "x");
        QTRY_COMPARE(document.documentRevision(), revision + 2);
        QCOMPARE(currentDefault(), previous);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), inserted);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), before);
    }

    void crossScreenDuration_data()
    {
        QTest::addColumn<QString>("token");
        QTest::addColumn<QString>("tool");
        QTest::newRow("new hold") << QString() << QString("hold");
        QTest::newRow("new slide") << QString() << QString("slide");
        QTest::newRow("hold") << QString("4h[4:1]") << QString("tap");
        QTest::newRow("touch hold") << QString("B3hf[4:1]") << QString("tap");
        QTest::newRow("slide") << QString("4-8[4:1]") << QString("tap");
    }

    void crossScreenDuration()
    {
        QFETCH(QString, token);
        QFETCH(QString, tool);
        const QString chart = "(120){16}" + token + ",,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == (token.isEmpty() ? 0 : 1));
        controller.setTool(tool);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 200},
            {"subdivision", 16}, {"transportEnd", 20}, {"width", 480}, {"height", 425}, {"ink", "white"},
            {"muted", "gray"}, {"lineColor", "gray"}, {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(480, 425);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto revision = document.documentRevision();
        const auto cursor = controller.playheadSecond();
        const auto header = tracks->property("header").toInt();
        const auto lock = qRound(tracks->property("lockY").toReal());
        QPoint from(laneX(tracks.get(), 4), lock);
        if (!token.isEmpty()) {
            auto* handle = findItem(tracks.get(), "visualHoldTail_0");
            QVERIFY(handle && handle->isVisible());
            from = handle->mapToScene(handle->boundingRect().center()).toPoint();
        }
        const int endX = tool == "slide" ? laneX(tracks.get(), 8) : from.x();
        const QPoint edge(endX, header + 2);
        const QPoint end(endX, header + 57);
        const auto anchor = [&] { return tracks->property("anchor").toDouble(); };
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
        QTest::mouseMove(window.get(), edge);
        QTRY_VERIFY_WITH_TIMEOUT(anchor() > cursor + 0.08, 1200);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, edge);
        QCOMPARE(anchor(), cursor);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(edits.isEmpty());

        QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
        QTest::mouseMove(window.get(), end);
        wheelAt(window.get(), end, {0, 960});
        QVERIFY(anchor() > cursor + 3);
        QCOMPARE(controller.playheadSecond(), cursor);
        auto* stamp = findItem(tracks.get(), "visualDraftStamp");
        QVERIFY(stamp && stamp->isVisible());
        QVERIFY(tracks->boundingRect().contains(stamp->mapRectToItem(tracks.get(), stamp->boundingRect())));
        if (!token.isEmpty()) {
            auto* handle = findItem(tracks.get(), "visualHoldTail_0");
            QVERIFY(handle && handle->isVisible());
            QVERIFY(qAbs(handle->mapToScene(handle->boundingRect().center()).y() - end.y()) < 16);
        }
        const double snapped = tracks->property("draftSecond").toDouble();
        QVERIFY(snapped > cursor + 4);
        QCOMPARE(document.chartText(), chart);
        QVERIFY(edits.isEmpty());
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, end);
        QTRY_COMPARE(edits.size(), 1);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        QCOMPARE(controller.notes().first().toMap()["endSecond"].toDouble(), snapped);
        QVERIFY(!stamp->isVisible());
        QCOMPARE(controller.playheadSecond(), cursor);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void twoClickHoldAcrossPages()
    {
        document.setChartText("(120){4},,");
        QTRY_VERIFY(controller.mapReady() && controller.notes().isEmpty());
        controller.setTool("hold");
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 240},
            {"subdivision", 16}, {"transportEnd", 20}, {"width", 440}, {"height", 400}, {"ink", "white"},
            {"muted", "gray"}, {"lineColor", "gray"}, {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(440, 400);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const QPoint head(laneX(tracks.get(), 4), qRound(tracks->property("lockY").toReal()));
        auto* anchor = findItem(tracks.get(), "visualHoldStartAnchor");
        auto* strip = findItem(tracks.get(), "visualPendingHold");
        QVERIFY(anchor && strip);
        const auto original = document.chartText();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const auto start = [&] {
            QTest::mouseClick(&window, Qt::LeftButton, {}, head);
            QVERIFY(anchor->isVisible());
            QCOMPARE(controller.placementStartKey(), 4);
            QCOMPARE(edits.count(), 0);
        };
        start();
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!anchor->isVisible());
        start();
        QTest::mouseClick(&window, Qt::RightButton, {}, head + QPoint(20, -60));
        QVERIFY(!anchor->isVisible());
        start();
        QTest::mouseMove(&window, head - QPoint(0, 60));
        QTRY_VERIFY(strip->property("headY").toReal() - strip->property("tailY").toReal() > 58);
        wheelAt(&window, head, {0, 12 * 120});
        QCOMPARE(controller.playheadSecond(), 2.75);
        QCOMPARE(controller.placementStartSecond(), 1.25);
        QCOMPARE(document.chartText(), original);
        QTest::mouseClick(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 7), head.y()});
        QTRY_VERIFY(document.chartText().contains("4h[4:3]"));
        QCOMPARE(edits.count(), 1);
        QVERIFY(!anchor->isVisible());
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), original);
    }

    void sameBeatHold_data()
    {
        QTest::addColumn<QString>("gesture");
        QTest::newRow("two clicks") << QString("click");
        QTest::newRow("horizontal drag") << QString("horizontal");
        QTest::newRow("vertical drag snaps to start") << QString("vertical");
        QTest::newRow("resize existing hold to its head") << QString("resize");
    }
    void sameBeatHold()
    {
        QFETCH(QString, gesture);
        const bool resize = gesture == "resize";
        const QString original = resize ? "(120){4}2/1bxh[4:1]," : "(120){4}2,";
        document.setChartText(original);
        QTRY_COMPARE(controller.notes().size(), resize ? 2 : 1);
        controller.setTool("hold");
        const bool wasBreak = controller.defaultBreak(), wasEx = controller.defaultEx();
        if (!wasBreak) controller.toggleModifier("b");
        if (!wasEx) controller.toggleModifier("x");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 240},
            {"width", 480}, {"height", 480}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(480, 480);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const QPoint head(laneX(tracks.get(), 1), qRound(tracks->property("lockY").toReal()));
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const QPoint release = gesture == "horizontal" ? head + QPoint(8, 0)
            : gesture == "vertical" ? head - QPoint(0, 8) : head;
        QTest::mousePress(&window, Qt::LeftButton, {}, resize ? head - QPoint(0, 120) : head);
        if (gesture == "click") {
            QTest::mouseRelease(&window, Qt::LeftButton, {}, head);
            QCOMPARE(controller.placementStartKey(), 1);
            QTest::mousePress(&window, Qt::LeftButton, {}, head);
        } else QTest::mouseMove(&window, release);
        QCOMPARE(edits.size(), 0);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, release);
        QTRY_COMPARE(document.chartText(), "(120){4}2/1bxh[384:1],");
        QCOMPARE(edits.size(), 1);
        QTRY_COMPARE(controller.notes().size(), 2);
        const auto placed = controller.notes().last().toMap();
        QVERIFY(placed["isBreak"].toBool() && placed["isEx"].toBool());
        QCOMPARE(placed["endSecond"].toDouble(), 1.25 + 2.0 / 384);
        controller.requestHistory(false);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == original);
        if (!wasBreak) controller.toggleModifier("b");
        if (!wasEx) controller.toggleModifier("x");
    }

    void timelineSlidePlacement_data()
    {
        QTest::addColumn<bool>("drag");
        QTest::addColumn<int>("endKey");
        QTest::addColumn<double>("endSecond");
        QTest::addColumn<QString>("spelling");
        QTest::newRow("two clicks across tempo change") << false << 5 << 2.125 << "1-5[8:1]";
        QTest::newRow("drag across tempo change") << true << 5 << 2.125 << "1-5[8:1]";
        QTest::newRow("same beat uses preset") << false << 2 << 1.375 << "1^2[16:3]";
        QTest::newRow("exact wait boundary uses preset") << true << 1 << 1.875 << "1<1[16:3]";
    }
    void timelineSlidePlacement()
    {
        QFETCH(bool, drag);
        QFETCH(int, endKey);
        QFETCH(double, endSecond);
        QFETCH(QString, spelling);
        const QString original = "(120){4},(240){4}8,,";
        document.setChartText(original);
        QTRY_COMPARE(controller.tempos().size(), 2);
        controller.setTool("slide");
        controller.setSlideDuration(16, 3);
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        if (controller.defaultSlideBreak()) controller.toggleModifier("trackBreak");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 240},
            {"subdivision", 16}, {"transportEnd", 10}, {"width", 600}, {"height", 600}, {"ink", "white"},
            {"muted", "gray"}, {"lineColor", "gray"}, {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(600, 600);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto at = [&](int key, double t) {
            return QPoint(laneX(tracks.get(), key), qRound(tracks->property("lockY").toDouble()
                - (t - tracks->property("anchor").toDouble()) * 240));
        };
        const auto head = at(1, 1.375); // An unwritten subdivision.
        auto* anchor = findItem(tracks.get(), "visualTrackSlideStart");
        auto* hoverGhost = findItem(tracks.get(), "visualHoverGhost");
        QVERIFY(anchor && hoverGhost);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mouseMove(&window, head);
        QTRY_VERIFY(hoverGhost->isVisible());
        QCOMPARE(hoverGhost->opacity(), 0.4);
        controller.toggleModifier("b");
        controller.toggleModifier("x");
        QTRY_COMPARE(hoverGhost->property("source").toUrl().path(), "/star_break_ex");
        QTest::mouseClick(&window, Qt::LeftButton, {}, head);
        QVERIFY(anchor->isVisible());
        QCOMPARE(anchor->property("source").toUrl().path(), "/star_break_ex");
        QTRY_VERIFY(!tracks->property("discDraft").toMap().isEmpty());
        QCOMPARE(tracks->property("discDraft").toMap()["icon"].toString(), "star_break_ex");
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!anchor->isVisible());
        QVERIFY(tracks->property("discDraft").toMap().isEmpty());
        controller.toggleModifier("b");
        controller.toggleModifier("x");
        QTest::mouseClick(&window, Qt::LeftButton, {}, head);
        QTest::mouseClick(&window, Qt::RightButton, {}, head);
        QVERIFY(!anchor->isVisible());
        QTest::mousePress(&window, Qt::LeftButton, {}, head);
        if (!drag) {
            QTest::mouseRelease(&window, Qt::LeftButton, {}, head);
            wheelAt(&window, head, {0, 240});
            QCOMPARE(controller.playheadSecond(), 1.5);
        }
        QVERIFY(anchor->isVisible());
        const auto end = at(endKey, endSecond);
        QTest::mouseMove(&window, end);
        QTRY_VERIFY(findItem(tracks.get(), "visualTrackSlideDraft"));
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400},
            {"iconSkinRevision", "sd"}, {"timelineSlidePreview", tracks->property("discDraft")}});
        QVERIFY(disc);
        auto* draft = findItem(disc.get(), "visualSlidePreview");
        QVERIFY(draft && draft->property("fromTracks").toBool());
        QCOMPARE(draft->property("start").toInt(), 1);
        QCOMPARE(draft->property("end").toInt(), endKey);
        QVERIFY(!draft->property("paths").toList().isEmpty());
        const auto preview = controller.timelineSlidePreview(controller.guideAt(endSecond, 16), endKey);
        QCOMPARE(preview["traceSecond"].toDouble(), 1.875);
        QCOMPARE(preview["endSecond"].toDouble(), endSecond > 1.875 ? endSecond : 2.25);
        QCOMPARE(tracks->property("draftSecond").toDouble(), preview["endSecond"].toDouble());
        if (!drag) QTest::mousePress(&window, Qt::LeftButton, {}, end);
        QCOMPARE(edits.size(), 0);
        QCOMPARE(document.chartText(), original);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, end);
        QTRY_VERIFY(controller.selectedNote() >= 0 && document.chartText().contains(spelling));
        QCOMPARE(edits.count(), 1);
        QVERIFY(!draft->property("fromTracks").toBool());
        QVERIFY(tracks->property("discDraft").toMap().isEmpty());
        QVERIFY(!anchor->isVisible());
        const auto note = controller.notes().first().toMap();
        QCOMPARE(note["noteId"].toInt(), controller.selectedNote());
        QCOMPARE(note["second"].toDouble(), 1.375);
        QCOMPARE(note["traceSecond"].toDouble(), 1.875);
        QCOMPARE(note["endSecond"].toDouble(), endSecond > 1.875 ? endSecond : 2.25);
        controller.requestHistory(false);
        QTRY_VERIFY(controller.mapReady() && document.chartText() == original);
        controller.setSlideDuration(4, 1);
    }

    void timelineSlideKeepsSkinWhenHeadScrollsAway()
    {
        const QString chart = "(120){4}1-5[4:1],3,,,,,,,,,,,,,,,,,,,,,,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        controller.setTool("slide");
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        if (controller.defaultSlideBreak()) controller.toggleModifier("trackBreak");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 240},
            {"subdivision", 4}, {"transportEnd", 12}, {"width", 600}, {"height", 600}, {"ink", "white"},
            {"muted", "gray"}, {"lineColor", "gray"}, {"accent", "cyan"}, {"panelColor", "black"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(600, 600);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto revision = document.documentRevision();
        for (const double t : {1.25, 1.75}) {
            controller.beginTimelineSlide(controller.guideAt(t, 4), 4);
            tracks->setProperty("pannedSecond", 7.25);
            QTest::mouseMove(window.get(), {laneX(tracks.get(), 7), 200});
            QTRY_VERIFY(!tracks->property("discDraft").toMap().isEmpty());
            const auto draft = tracks->property("discDraft").toMap();
            QCOMPARE(draft["icon"].toString(), "star_each");
            QCOMPARE(draft["each"].toBool(), t == 1.25);
            QCOMPARE(draft["end"].toInt(), 7);
            auto* strip = findItem(tracks.get(), "visualGhostSlideTrack_-2_0");
            QVERIFY(strip);
            QCOMPARE(strip->property("source").toUrl().path().endsWith("_each"), t == 1.25);
            controller.cancelPlacement();
            QVERIFY(tracks->property("discDraft").toMap().isEmpty());
        }
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void twoClickSlideBranchesAndChain()
    {
        const QString original = "(120){4},,";
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && controller.notes().isEmpty());
        controller.setTool("slide");
        controller.setSlideDuration(4, 1);
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        if (controller.defaultSlideBreak()) controller.toggleModifier("trackBreak");
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400},
            {"iconSkinRevision", "sd"}});
        QVERIFY(disc);
        QQuickWindow window;
        window.resize(400, 400);
        disc->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto field = controller.playfield({400,400}, 1);
        const auto key = [&](int k) { return controller.targetCenter(field, k, {}).toPoint(); };
        const auto click = [&](int k) { QTest::mouseClick(&window, Qt::LeftButton, {}, key(k)); };
        auto* anchor = findItem(disc.get(), "visualSlideStartAnchor");
        auto* preview = findItem(disc.get(), "visualSlidePreview");
        QVERIFY(anchor && preview);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        click(1);
        QVERIFY(anchor->isVisible());
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!anchor->isVisible());
        click(1);
        QTest::mouseClick(&window, Qt::RightButton, {}, key(1));
        QVERIFY(!anchor->isVisible());
        const auto place = [&](int from, int to, int id, const QString& text) {
            const int before = edits.size();
            click(from);
            QVERIFY(anchor->isVisible());
            QTest::mouseMove(&window, key(to));
            QTRY_COMPARE(preview->property("end").toInt(), to);
            QVERIFY(!preview->property("paths").toList().isEmpty());
            auto* star = findItem(disc.get(), "visualDiscDraftStar");
            QVERIFY(star && star->isVisible());
            QTRY_COMPARE(star->property("source").toUrl().path(), id == 0 ? "/slide" : "/star_double");
            QCOMPARE(anchor->property("at").toPointF().toPoint(), key(1));
            QCOMPARE(edits.size(), before);
            click(to);
            QTRY_COMPARE(controller.selectedNote(), id);
            QTRY_COMPARE(document.chartText(), text);
            QCOMPARE(edits.size(), before + 1);
            QVERIFY(!anchor->isVisible());
        };
        const QString solo = "(120){4}1-5[4:1],,";
        const QString shared = "(120){4}1-5[4:1]*-7[4:1],,";
        place(1, 5, 0, solo);
        click(1);
        QVERIFY(anchor->isVisible());
        QTest::mouseClick(&window, Qt::RightButton, {}, key(1));
        QVERIFY(!anchor->isVisible());
        QCOMPARE(document.chartText(), solo);
        QCOMPARE(edits.size(), 1);
        place(1, 7, 1, shared);
        place(7, 3, 1, "(120){4}1-5[4:1]*-7-3[4:1],,");
        for (const auto& previous : {shared, solo, original}) {
            QTest::keySequence(&window, QKeySequence::Undo);
            QTRY_VERIFY(controller.mapReady() && document.chartText() == previous);
        }
    }

    void touchLaneNavigates_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::newRow("touch") << QString("touch");
        QTest::newRow("touch hold") << QString("touch_hold");
    }

    void touchLaneNavigates()
    {
        QFETCH(QString, tool);
        const QString chart = "(120){4}1,,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 1);
        controller.setTool(tool);
        if (controller.defaultFirework()) controller.toggleModifier("f");
        controller.setDurationPreset("[16:3]");
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 160},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        QVERIFY(tracks && disc);
        QQuickWindow window;
        window.resize(760, 400);
        tracks->setParentItem(window.contentItem());
        disc->setParentItem(window.contentItem());
        disc->setX(360);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const auto positionOnTrack = QPoint(340, qRound(tracks->property("lockY").toReal()) - 80);
        auto* seek = findItem(tracks.get(), "visualTouchSeek");
        QVERIFY(seek);
        QTest::mouseMove(&window, positionOnTrack);
        QVERIFY(seek->isVisible());
        QCOMPARE(tracks->property("touchSeekSecond").toDouble(), 1.75);
        QCOMPARE(qRound(seek->mapToScene(seek->boundingRect().center()).y()), positionOnTrack.y());
        QCOMPARE(controller.playheadSecond(), 1.25);
        QTest::mouseClick(&window, Qt::LeftButton, {}, positionOnTrack);
        QCOMPARE(controller.playheadSecond(), 1.75);
        QCOMPARE(controller.slotId(), 1);
        QCOMPARE(edits.count(), 0);
        QCOMPARE(document.chartText(), chart);
        const auto position = controller.targetCenter(controller.playfield({400,400}, 1), 9, "B4");
        QTest::mouseClick(&window, Qt::LeftButton, {}, disc->mapToScene(position).toPoint());
        QTRY_COMPARE(document.chartText(), tool == "touch" ? "(120){4}1,B4," : "(120){4}1,B4h[16:3],");
        QCOMPARE(edits.size(), 1);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void unifiedDurationPresets()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)}, {"width", 990}, {"height", 900}});
        QVERIFY(area);
        auto* denominator = findItem(area.get(), "visualDurationDen");
        auto* numerator = findItem(area.get(), "visualDurationNum");
        QVERIFY(denominator && numerator);
        QVERIFY(!findItem(area.get(), "visualSlideDivisionDuration"));
        QVERIFY(!findItem(area.get(), "visualUseDivisionDuration"));
        const auto shown = [&] {
            return denominator->property("text").toString() + ":" + numerator->property("text").toString();
        };
        const auto original = document.chartText();
        controller.setSlideDuration(4, 1);
        for (const QString tool : {"slide", "hold", "touch_hold"}) {
            area->setProperty("subdivision", 4);
            controller.setTool(tool);
            controller.setDurationPreset({});
            QVERIFY(denominator->isVisible() && numerator->isVisible());
            QCOMPARE(shown(), "4:1");
            area->setProperty("subdivision", 37);
            QCOMPARE(shown(), tool == "slide" ? "4:1" : "37:1");
            const QString prefix = tool == "slide" ? "visualSlideDuration_" : "visualSustainDuration_";
            for (const QString ratio : {"8:1", "16:3", "4:1", "2:1"}) {
                auto* preset = findItem(area.get(), prefix + ratio);
                QVERIFY(preset && preset->isVisible());
                QCOMPARE(preset->property("text").toString(), ratio);
                QVERIFY(QMetaObject::invokeMethod(preset, "click"));
                QCOMPARE(shown(), ratio);
                QVERIFY(preset->property("selected").toBool());
            }
            area->setProperty("subdivision", 16);
            QCOMPARE(shown(), "2:1");
            controller.seekSlot(1);
            if (tool == "slide") {
                controller.beginSlideStroke(2, -1);
                controller.finishSlideStroke(6, true);
            } else {
                const int key = tool == "hold" ? 2 : 9;
                controller.press(-1, key, "D3");
                controller.release(key, "D3");
            }
            QTRY_VERIFY(controller.mapReady() && document.chartText().contains("[2:1]"));
            const auto placed = document.chartText();
            const auto added = controller.notes().last().toMap();
            controller.pressSlot(controller.slotId(), added["noteId"].toInt(), tool == "touch_hold" ? 9 : 2);
            controller.release(0);
            QCOMPARE(shown(), "2:1");
            QVERIFY(QMetaObject::invokeMethod(findItem(area.get(), prefix + "16:3"), "click"));
            QTRY_VERIFY(controller.mapReady() && document.chartText().contains("[16:3]"));
            QCOMPARE(shown(), "16:3");
            controller.requestHistory(false);
            QTRY_VERIFY(controller.mapReady() && document.chartText() == placed);
            controller.requestHistory(false);
            QTRY_VERIFY(controller.mapReady() && document.chartText() == original);
        }
        document.setChartText("(120){4}1h[#0.75]/2h,");
        QTRY_COMPARE(controller.rows(0, 1).value(0).toMap()["notes"].toList().size(), 2);
        const auto revision = document.documentRevision();
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        QCOMPARE(shown(), "8:3");
        controller.pressSlot(0, 1, 2);
        controller.release(0);
        QCOMPARE(shown(), "1:0");
        QCOMPARE(document.documentRevision(), revision);
        controller.press(-1, 0);
        controller.setTool("slide");
        controller.setSlideDuration(4, 1);
    }

    void selectedNoteLocationIsExplicitAndKeepsTheSelection()
    {
        document.setChartText("(120){4}1,2h[4:1],3,");
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() >= 3);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 720}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 720);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        const auto revision = document.documentRevision();
        const auto label = [&] { return area->property("selectedNoteTime").toString(); };
        QVERIFY(label().isEmpty());
        controller.pressSlot(1, 1, 2);
        controller.release(0);
        QCOMPARE(controller.selectedNote(), 1);
        QCOMPARE(label(), "0:01.750");
        auto* caption = findItem(area.get(), "visualPropertyHeading");
        QVERIFY(caption && caption->property("text").toString().contains("Hold"));
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(seeks.size(), 0);
        controller.copyBox(false);
        controller.pasteBox();
        QVERIFY(controller.pastePending() && label().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(area.get(), "locateSelectedNote"));
        QCOMPARE(seeks.size(), 0);
        controller.cancelPlacement();
        QCOMPARE(label(), "0:01.750");
        tracks->setProperty("pannedSecond", 8.);
        QVERIFY(QMetaObject::invokeMethod(area.get(), "locateSelectedNote"));
        QCOMPARE(seeks.size(), 1);
        QCOMPARE(controller.playheadSecond(), 1.75);
        QCOMPARE(tracks->property("anchor").toDouble(), 1.75);
        QVERIFY(label().isEmpty() && tracks->hasActiveFocus());
        QCOMPARE(controller.selectedNote(), 1);
        QCOMPARE(document.documentRevision(), revision);
    }

    void revealLongNoteWithoutSeeking_data()
    {
        QTest::addColumn<QString>("token");
        QTest::newRow("hold") << QString("4h[1:4]");
        QTest::newRow("touch hold") << QString("B3hf[1:4]");
        QTest::newRow("slide") << QString("4-8[1:4]");
        QTest::newRow("wifi") << QString("4w8[1:4]");
        QTest::newRow("short hold") << QString("4h[4:1]");
        QTest::newRow("tap") << QString("4");
    }

    void revealLongNoteWithoutSeeking()
    {
        QFETCH(QString, token);
        const QString chart = "(120){4}" + token + ",,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1030}, {"height", 680}, {"zoom", 1.75}, {"transportEnd", 6.0}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1030, 680);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* jump = findItem(area.get(), "visualViewEndpoint");
        auto* reveal = findItem(area.get(), "visualShowSource");
        QVERIFY(tracks && jump && reveal && !jump->isVisible());
        const auto revision = document.documentRevision();
        const auto playhead = controller.playheadSecond();
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        controller.pressSlot(0, 0, token.startsWith('B') ? 0 : 4);
        controller.release(0);
        QCOMPARE(controller.selectedNote(), 0);
        const auto note = controller.notes().first().toMap();
        const double start = note["second"].toDouble(), end = note["endSecond"].toDouble();
        const auto y = [&](double t) {
            return tracks->property("lockY").toReal()
                - (t - tracks->property("anchor").toReal()) * tracks->property("pixelsPerSecond").toReal();
        };
        const auto inside = [&](double t) {
            return y(t) > tracks->property("header").toInt() + 10 && y(t) < tracks->height() - 10;
        };
        auto follow = [&](bool tail) {
            QSignalSpy frame(window.get(), &QQuickWindow::frameSwapped);
            window->update();
            QTRY_VERIFY(!frame.isEmpty());
            QVERIFY(jump->isVisible() && jump->isEnabled() && jump->width() > 28);
            QCOMPARE(jump->property("toEnd").toBool(), tail);
            QVERIFY(reveal->width() >= 60);
            auto* sourceToken = findItem(reveal, "visualSourceToken");
            QVERIFY(sourceToken && sourceToken->property("text").toString() == token);
            if (sourceToken->implicitWidth() <= sourceToken->parentItem()->width())
                QVERIFY(!sourceToken->property("truncated").toBool());
            QVERIFY(reveal->mapRectToScene(reveal->boundingRect()).right() <= jump->mapRectToScene(jump->boundingRect()).left());
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, jump->mapToScene(jump->boundingRect().center()).toPoint());
            QTRY_VERIFY(inside(tail ? end : start));
            QVERIFY(tracks->hasActiveFocus());
        };
        QVERIFY(inside(start));
        if (token.contains("1:4")) {
            QVERIFY(!inside(end));
            // The end can extend beyond the audio. The view may reach it
            // without extending playback or moving the live red line.
            controller.copyBox(false);
            follow(true);
            auto* grip = findItem(tracks, "visualTailGrip");
            QVERIFY(grip && grip->isVisible());
            QVERIFY(qAbs(grip->mapToItem(tracks, QPointF()).y() - y(end)) < 1);
            QVERIFY(!inside(start));
            follow(false);
            QVERIFY(qIsNaN(tracks->property("pannedSecond").toReal()));
            controller.pasteBox();
            QVERIFY(controller.pastePending() && !jump->isVisible());
            controller.cancelPlacement();
            QVERIFY(jump->isVisible());
            area->setProperty("zoom", 0.5);
            tracks->setProperty("pannedSecond", start + 1.05);
            QVERIFY(inside(start) && inside(end));
            QVERIFY(!jump->isVisible());
            area->setProperty("zoom", 1.75);
        } else {
            QVERIFY(!jump->isVisible());
            tracks->setProperty("pannedSecond", 7.);
            if (token == "4") QVERIFY(!jump->isVisible());
            else {
                follow(true);
                QVERIFY(inside(start) && !jump->isVisible());
            }
        }
        QCOMPARE(controller.playheadSecond(), playhead);
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(area->property("zoom").toReal(), 1.75);
        QVERIFY(seeks.isEmpty() && edits.isEmpty());
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void hoverShowsPointedNote_data()
    {
        QTest::addColumn<QString>("note");
        QTest::addColumn<QString>("label");
        QTest::newRow("tap flags") << QString("4bx") << QString("Tap 4bx");
        QTest::newRow("hold") << QString("3h[4:1]") << QString("Hold 3h[4:1]");
        QTest::newRow("touch firework") << QString("Cf") << QString("Touch Cf");
        QTest::newRow("touch hold") << QString("B3hf[4:1]") << QString("Touch Hold B3hf[4:1]");
        QTest::newRow("wifi") << QString("7w3[4:1]") << QString("Wi-Fi 7w3[4:1]");
        QTest::newRow("branch") << QString("1bx-3b[4:1]*>6[8:1]") << QString("Slide 1bx>6[8:1]");
    }

    void hoverShowsPointedNote()
    {
        QFETCH(QString, note);
        QFETCH(QString, label);
        const QString chart = "(120){4}2," + note + ",,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1090}, {"height", 700}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1090, 700);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto revision = document.documentRevision();
        controller.pressSlot(0, 0, 2);
        controller.release(0);
        const bool branch = note.contains('*');
        auto* target = findItem(tracks, branch ? "visualSlideLeg_2_0" : "visualNote_1");
        QVERIFY(target);
        const auto point = branch ? QPointF(0, target->property("length").toReal() * 0.45)
                                  : target->boundingRect().center();
        QTest::mouseMove(window.get(), {6, 6});
        QTest::mouseMove(window.get(), target->mapToScene(point).toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(tracks->property("hoverNoteId").toInt(), branch ? 2 : 1, 1200);
        const auto name = area->property("statusName").toString();
        QVERIFY2(name.contains(label), qPrintable(name));
        if (branch) QVERIFY(name.endsWith("2/2"));
        const auto detail = area->property("statusDetail").toString();
        QVERIFY2(detail.contains("0:01.750"), qPrintable(detail));
        QCOMPARE(controller.selectedSource()["text"].toString(), QString("2"));
        QVERIFY(controller.noteSource(controller.mapEpoch() - 1, 1).isEmpty());
        QVERIFY(controller.noteSource(controller.mapEpoch(), -1).isEmpty());
        QVERIFY(controller.noteSource(controller.mapEpoch(), 99).isEmpty());
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(controller.selectedNote(), 0);
        QTest::mouseMove(window.get(), {5, 5});
        QTRY_COMPARE(area->property("statusName").toString(), QString("Tap 2"));
        QVERIFY(!area->property("statusDetail").toString().contains("0:01.750"));
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void hoverStatusDistinguishesFineBeatFromPlayhead()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1070}, {"height", 720}, {"subdivision", 32}});
        auto window = createWindow();
        QVERIFY(window && area);
        window->resize(1070, 720);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* notch = findItem(area.get(), "visualSnapCursor");
        QVERIFY(tracks && notch);
        const auto initial = area->property("positionText");
        QVERIFY(!initial.toString().contains(QChar(0x00b7)));
        QVERIFY(area->property("statusDetail").toString().isEmpty());
        const auto revision = document.documentRevision();
        const auto lockY = tracks->property("lockY").toDouble();
        const auto pps = tracks->property("pixelsPerSecond").toDouble();
        const auto at = tracks->mapToScene(QPointF(laneX(tracks, 5), lockY - pps / 16)).toPoint();
        QTest::mouseMove(window.get(), at);
        QTRY_VERIFY(notch->isVisible());
        QCOMPARE(area->property("statusName").toString(), QString("Tap 5"));
        const auto detail = area->property("statusDetail").toString();
        QVERIFY2(detail.contains("1.125") && detail.contains("0:01.313"), qPrintable(detail));
        QVERIFY(!detail.contains("BPM") && !detail.contains(QChar(0x00b7)));
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(area->property("positionText"), initial);
        controller.setBoxSelectionMode(true);
        QTRY_VERIFY(!notch->isVisible());
        QVERIFY(!area->property("statusDetail").toString().contains("1.125"));
        QCOMPARE(document.documentRevision(), revision);
    }

    void denseAdjacentCellPlacement_data()
    {
        QTest::addColumn<int>("division");
        QTest::addColumn<int>("width");
        QTest::addColumn<bool>("hold");
        QTest::newRow("adjacent sixteenth at standard width") << 16 << 460 << false;
        QTest::newRow("adjacent thirty-second at narrow width") << 32 << 260 << false;
        QTest::newRow("adjacent thirty-second at wide width") << 32 << 540 << false;
        QTest::newRow("adjacent cell after a hold tail") << 32 << 460 << true;
    }

    void denseAdjacentCellPlacement()
    {
        QFETCH(int, division);
        QFETCH(int, width);
        QFETCH(bool, hold);
        const auto prefix = QStringLiteral("(120){%1}").arg(division)
            + (hold ? QStringLiteral("1h[4:1]") : QStringLiteral("1"));
        const int steps = hold ? division / 4 + 1 : 1;
        const auto original = prefix + QString(steps + 2, u',');
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 120},
            {"subdivision", division}, {"width", width}, {"height", 650}, {"ink", "white"}, {"muted", "gray"},
            {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
        auto window = createWindow();
        QVERIFY(window && tracks);
        tracks->setParentItem(window->contentItem());
        window->resize(width, 650);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto first = controller.playheadSecond();
        const auto next = controller.stepSecond(first, division, steps);
        const auto y = tracks->property("lockY").toReal();
        const QPoint head(laneX(tracks.get(), 1), qRound(y));
        const QPoint cell(head.x(), qRound(y - (next - first) * 120));
        const auto revision = document.documentRevision();
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, head);
        QCOMPARE(controller.selectedNote(), 0);
        QTest::mouseMove(window.get(), cell);
        auto* ghost = findItem(tracks.get(), "visualHoverGhost");
        QVERIFY(ghost);
        const bool previewed = ghost->isVisible() && qAbs(ghost->mapToScene(ghost->boundingRect().center()).y() - cell.y()) <= 0.55;
        auto* notches = findItem(tracks.get(), "visualSnapCursor");
        QVERIFY(notches && notches->isVisible());
        QVERIFY(qAbs(notches->mapToScene(notches->boundingRect().center()).y() - cell.y()) <= 0.55);
        QCOMPARE(tracks->property("placementSecond").toDouble(), next);
        const auto lane = tracks->property("laneWidth").toDouble();
        QVERIFY(ghost->width() >= 13 && ghost->width() < lane);
        QTest::mouseClick(window.get(), Qt::RightButton, {}, cell);
        QCOMPARE(document.chartText(), original);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(previewed);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, cell);
        QTRY_COMPARE_WITH_TIMEOUT(document.documentRevision(), revision + 1, 900);
        QTRY_VERIFY(controller.mapReady());
        QCOMPARE(document.chartText(), prefix + QString(steps, u',') + "1,,");
        QCOMPARE(controller.playheadSecond(), next);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), original);
    }

    void offCursorHitTargetsAndJitter()
    {
        document.setChartText("(120){4},1/3h[4:1]/B3h[4:1]/5-1[4:1]/7-3-8[0.75##8:1],");
        QTRY_VERIFY(controller.rows(1, 1).value(0).toMap()["notes"].toList().size() == 5);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 210},
            {"width", 600}, {"height", 560}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(600, 560);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const int headY = qRound(tracks->property("lockY").toReal()) - 105;
        const double size = tracks->property("headSize").toReal();
        const auto click = [&](int x, int y, int id) {
            QTest::mousePress(&window, Qt::LeftButton, {}, {x, y});
            QTest::mouseMove(&window, {x + 3, y + 2});
            QTest::mouseRelease(&window, Qt::LeftButton, {}, {x + 3, y + 2});
            QCOMPARE(controller.selectedNote(), id);
            QCOMPARE(controller.playheadSecond(), 1.25);
            QCOMPARE(seeks.size(), 0);
            QCOMPARE(edits.size(), 0);
        };
        click(laneX(tracks.get(), 1) + int(size / 2) + 6, headY, 0);
        click(laneX(tracks.get(), 3) + int(size / 2) + 6, headY - 50, 1);
        click(qRound(tracks->width() - tracks->property("touchWidth").toReal() / 2), headY - 50, 2);
        click(laneX(tracks.get(), 3) + 5, headY - 157, 3);
        auto* arrows = findItem(tracks.get(), "visualSlideTrack_3_0");
        QVERIFY(arrows);
        QTRY_COMPARE(arrows->property("status").toInt(), 1);
        QVERIFY(arrows->property("source").toUrl().path().contains("slide_track_each"));
        const auto checkLeg = [&](int id, int segment, int start, double startY, int end, double endY) {
            auto* leg = findItem(tracks.get(), QString("visualSlideLeg_%1_%2").arg(id).arg(segment));
            QVERIFY(leg);
            const auto from = leg->mapToItem(tracks.get(), {0, leg->property("length").toReal()});
            const auto to = leg->mapToItem(tracks.get(), QPointF());
            QVERIFY(QLineF(from, QPointF(laneX(tracks.get(), start), startY)).length() < 1);
            QVERIFY(QLineF(to, QPointF(laneX(tracks.get(), end), endY)).length() < 1);
        };
        checkLeg(3, 0, 5, headY - 105, 1, headY - 210);
        checkLeg(4, 0, 7, headY - 157.5, 3, headY - 183.75);
        checkLeg(4, 1, 3, headY - 183.75, 8, headY - 210);
        QVERIFY(!controller.rows(1, 1).first().toMap()["notes"].toList().last().toMap()["editable"].toBool());
        controller.setTool("slide");
        QTest::mouseClick(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 5), headY - 52});
        QVERIFY(controller.timelineSlidePending()); // The waiting gap is empty track, not a slide-body hit.
        controller.cancelPlacement();
        QCOMPARE(edits.size(), 0);
        for (const QString skin : {"skinSD", "skinDX"}) {
            QScopedValueRollback<QString> use(skinDirectory, QStringLiteral(MIACODE_SOURCE_ROOT "/assets/skin/") + skin);
            auto* provider = static_cast<QQuickImageProvider*>(engine.imageProvider("noteicon"));
            for (const QString key : {"slide_track", "slide_track_each", "slide_track_break"}) {
                const auto native = provider->requestImage(key, nullptr, {});
                QVERIFY(native.width() > 1);
                QCOMPARE(provider->requestImage("track/" + key, nullptr, {}), native.transformed(QTransform().rotate(90)));
            }
        }
    }

    void chainAcrossTracksAndSharedHead()
    {
        const QString chart = "(120){4}4^6-2[2:1]*-8b[4:1],";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 2);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 200},
            {"width", 610}, {"height", 550}, {"ink", "white"}, {"muted", "gray"}, {"lineColor", "gray"},
            {"accent", "cyan"}, {"panelColor", "black"}});
        QVERIFY(tracks);
        QQuickWindow window;
        window.resize(610, 550);
        tracks->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto point = [&](int lane, double offset) {
            return QPointF(laneX(tracks.get(), lane), tracks->property("lockY").toReal() - offset * 200);
        };
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        const auto check = [&](QString name, QPointF begin, QPointF end, int branch) {
            auto* arrow = findItem(tracks.get(), "visualSlideTrack_" + name);
            QVERIFY(arrow);
            QTRY_COMPARE(arrow->property("status").toInt(), 1);
            auto* strip = arrow->parentItem();
            QVERIFY(strip->height() > 0);
            const auto from = strip->mapToItem(tracks.get(), {strip->width() / 2, strip->height()});
            const auto to = strip->mapToItem(tracks.get(), {strip->width() / 2, 0});
            QVERIFY(QLineF(from, begin).length() < 1);
            QVERIFY(QLineF(to, end).length() < 1);
            const auto url = arrow->property("source").toUrl().path();
            QVERIFY(url.endsWith(branch ? "slide_track_break" : "slide_track_each"));
            QTest::mouseClick(&window, Qt::LeftButton, {}, ((begin + end) / 2).toPoint());
            QCOMPARE(controller.selectedNote(), branch);
            QCOMPARE(controller.segmentIndex(), name.section('_', 1).toInt());
            QVERIFY(arrow->parentItem()->parentItem()->property("focusedLeg").toBool());
            QCOMPARE(seeks.count(), 0);
            QCOMPARE(edits.count(), 0);
        };
        auto* head = findItem(tracks.get(), "visualNote_0");
        auto* focus = findItem(tracks.get(), "visualHeadFocus_0");
        QVERIFY(head && focus && !focus->isVisible());
        QVERIFY(!findItem(tracks.get(), "visualNote_1"));
        QCOMPARE(tracks->property("tracedHead").toInt(), -1);
        check("0_0", point(4, 0.5), point(6, 1.0), 0);
        check("0_1", point(6, 1.0), point(2, 1.5), 0);
        check("1_0", point(4, 0.5), point(8, 1.0), 1);
        controller.setBoxSelectionMode(true);
        check("0_1", point(6, 1.0), point(2, 1.5), 0);
        controller.setBoxSelectionMode(false);
        controller.selectBranch(1);
        QVERIFY(!findItem(tracks.get(), "visualSlideLeg_0_1")->property("focusedLeg").toBool());
        QVERIFY(findItem(tracks.get(), "visualSlideLeg_1_0")->property("focusedLeg").toBool());
        QVERIFY(focus->isVisible());
        QCOMPARE(tracks->property("tracedHead").toInt(), 0);
        auto capture = tracks->grabToImage(QSize(610, 550));
        QVERIFY(capture);
        QTRY_VERIFY(!capture->image().isNull());
        const auto frame = capture->image();
        const auto hasArrow = [&](QPointF position) {
            const auto center = QPoint(qRound(position.x() * frame.width() / tracks->width()),
                                       qRound(position.y() * frame.height() / tracks->height()));
            const int radius = qCeil(4.0 * frame.width() / tracks->width());
            for (int y = center.y() - radius; y <= center.y() + radius; ++y) {
                for (int x = center.x() - radius; x <= center.x() + radius; ++x) {
                    const auto color = frame.pixelColor(x, y);
                    if (color.red() > 155 && color.red() - color.blue() > 60) return true;
                }
            }
            return false;
        };
        QVERIFY(hasArrow(point(5, 0.75))); // Yellow chain to the right.
        QVERIFY(hasArrow(point(4, 1.25))); // Then back to the left.
        QVERIFY(hasArrow(point(6, 0.75))); // Break branch.
        QVERIFY(!hasArrow(point(4, 0.25))); // Empty waiting gap.
        auto* tail = findItem(tracks.get(), "visualHoldTail_0");
        QVERIFY(tail);
        const auto handle = tail->mapToItem(tracks.get(), tail->boundingRect().center());
        QVERIFY(QLineF(handle, point(2, 1.5)).length() < 1);
        QTest::mousePress(&window, Qt::LeftButton, {}, handle.toPoint());
        QTest::mouseMove(&window, point(2, 2).toPoint());
        QCOMPARE(edits.count(), 0);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, point(2, 2).toPoint());
        QTRY_COMPARE(document.chartText(), QString("(120){4}4^6-2[4:3]*-8b[4:1],"));
        QCOMPARE(edits.count(), 1);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void statusModeLabel()
    {
        QTranslator translator;
        QVERIFY(translator.load(QCoreApplication::applicationDirPath() + "/../en_US.qm"));
        QCoreApplication::installTranslator(&translator);
        const auto removeTr = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QStringLiteral(MIACODE_SOURCE_ROOT "/src/app/ui/chrome/StatusBar.qml")));
        std::unique_ptr<QQuickItem> bar(qobject_cast<QQuickItem*>(
            component.createWithInitialProperties({{"difficultyActive", true}})));
        QVERIFY2(bar, qPrintable(component.errorString()));
        auto* label = findItem(bar.get(), "statusBarEditorMode");
        QVERIFY(label && label->isVisible());
        QCOMPARE(label->property("text").toString(), "simai");
        auto* context = findItem(bar.get(), "statusBarCursorContext");
        QVERIFY(context && context->isVisible());
        const auto cursorText = context->property("text").toString();
        bar->setProperty("visualWorkspaceActive", true);
        bar->setProperty("visualContextText", "Slide 4 → 7");
        QCOMPARE(context->property("text").toString(), "Slide 4 → 7");
        QCOMPARE(label->property("text").toString(), "Visual");
        bar->setProperty("visualWorkspaceActive", false);
        QCOMPARE(context->property("text").toString(), cursorText);
        QCOMPARE(label->property("text").toString(), "simai");
    }

    void scrollableSlidePathKeepsActionsFixed()
    {
        const QString chart = "(120){4}8-6-2-6-2-6-2-6-2[4:1],";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 1);
        controller.pressSlot(0, 0, 8);
        controller.release(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)}, {"width", 960}, {"height", 900}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(960, 900);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* path = findItem(area.get(), "visualSlidePathBar");
        auto* add = findItem(area.get(), "visualExtendChain");
        auto* trim = findItem(area.get(), "visualShortenChain");
        QVERIFY(path && add && trim);
        auto* first = findItem(path, "visualLaneNode_0");
        auto* last = findItem(path, "visualLaneNode_8");
        QVERIFY(first && last);
        QVERIFY(!path->isAncestorOf(add) && !path->isAncestorOf(trim));
        QVERIFY(trim->isEnabled());
        QVERIFY(path->property("contentWidth").toReal() > path->width());
        QCOMPARE(first->mapToScene({}).y(), last->mapToScene({}).y());
        const QPointF buttonPosition = add->mapToScene({});
        QVERIFY(buttonPosition.y() >= path->mapToScene({0, path->height()}).y());
        QCOMPARE(buttonPosition.y(), trim->mapToScene({}).y());
        wheelAt(window.get(), first->mapToScene({8, 8}), {0, -120});
        QTRY_VERIFY(path->property("contentX").toReal() > 0);
        QCOMPARE(add->mapToScene({}), buttonPosition);
        controller.selectSegment(7);
        QTRY_VERIFY(last->mapToItem(path, {last->width(), 0}).x() <= path->width() + 1);
        QCOMPARE(add->mapToScene({}), buttonPosition);
        document.setChartText("(120){4}8-6[4:1],");
        QTRY_VERIFY(controller.mapReady() && controller.notes().value(0).toMap()["segments"].toList().size() == 1);
        controller.pressSlot(0, 0, 8);
        controller.release(0);
        QTRY_VERIFY(trim->isVisible() && !trim->isEnabled());
        QCOMPARE(path->property("contentX").toReal(), 0);
        QVERIFY(QMetaObject::invokeMethod(add, "click"));
        QTRY_VERIFY(controller.mapReady() && trim->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(trim, "click"));
        QTRY_COMPARE(document.chartText(), "(120){4}8-6[4:1],");
    }

    void pathChipsAndImmediateLaneChanges()
    {
        const QString chart = "(120){4}4^6-2[4:1],";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 1);
        controller.pressSlot(0, 0, 4);
        controller.release(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)}, {"width", 960}, {"height", 900}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(960, 900);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        for (const QString tool : {"Tap", "Hold", "Slide", "Touch"}) {
            auto* icon = findItem(area.get(), "visualToolIcon_" + tool);
            QVERIFY(icon);
            QTRY_COMPARE(icon->property("status").toInt(), 1);
            QCOMPARE(icon->property("source").toUrl().path(), "/" + tool.toLower());
        }
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const auto change = [&](int segment, const QString& button, Qt::Key key, const QString& expected) {
            auto* chip = findItem(area.get(), "visualSegment_" + QString::number(segment));
            QVERIFY(chip && chip->isVisible());
            QCOMPARE(chip->property("text").toString(), segment ? "-" : "^");
            QVERIFY(QMetaObject::invokeMethod(chip, "click"));
            QCOMPARE(controller.segmentIndex(), segment);
            auto* picker = findItem(area.get(), button);
            QVERIFY(picker && picker->isVisible());
            picker->forceActiveFocus();
            const int before = edits.count();
            QTest::keyClick(window.get(), key);
            QTRY_COMPARE(document.chartText(), expected);
            QTRY_COMPARE(controller.selectedNote(), 0);
            QCOMPARE(controller.segmentIndex(), segment);
            QCOMPARE(edits.count(), before + 1);
            controller.requestHistory(false);
            QTRY_VERIFY(controller.mapReady() && document.chartText() == chart);
            controller.pressSlot(0, 0, 4);
            controller.release(0);
        };
        change(0, "visualLaneNode_0", Qt::Key_Up, "(120){4}3^6-2[4:1],");
        change(1, "visualLaneNode_2", Qt::Key_Up, "(120){4}4^6-1[4:1],");

        // A wifi can still be moved in a single choice while keeping its two keys opposite.
        const QString wifi = "(120){4}1w5[4:1],";
        document.setChartText(wifi);
        QTRY_VERIFY(controller.mapReady() && controller.notes().first().toMap()["kind"] == "wifi");
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        auto* start = findItem(area.get(), "visualLaneNode_0");
        QVERIFY(start && start->isVisible());
        const auto before = edits.count();
        start->forceActiveFocus();
        QTest::keyClick(window.get(), Qt::Key_Down);
        QTRY_COMPARE(document.chartText(), "(120){4}2w6[4:1],");
        QCOMPARE(edits.count(), before + 1);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), wifi);
    }

    void customFractionInputs()
    {
        const QString chart = "(120){4},1h[8:1]/Chf[8:1]/3-7[8:1],";
        document.setChartText(chart);
        QTRY_VERIFY(controller.rows(1, 1).value(0).toMap()["notes"].toList().size() == 3);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)}, {"width", 1120}, {"height", 900}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1120, 900);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto type = [&](const QString& name, const QString& digits) {
            auto* field = findItem(area.get(), name);
            QVERIFY(field && field->isVisible() && field->isEnabled());
            field->forceActiveFocus();
            QTest::keySequence(window.get(), QKeySequence::SelectAll);
            for (QChar c : digits) QTest::keyClick(window.get(), Qt::Key(Qt::Key_0 + c.digitValue()));
        };
        type("visualSubdivisionInput", "37");
        QTest::keyClick(window.get(), Qt::Key_Return);
        QCOMPARE(controller.division(), 37);
        type("visualSubdivisionInput", "384");
        findItem(area.get(), "visualChartTracks")->forceActiveFocus();
        QTRY_COMPARE(controller.division(), 384);
        for (int id = 0; id < 3; ++id) {
            controller.pressSlot(1, id, id == 0 ? 1 : id == 1 ? 9 : 3);
            controller.release(0);
            QCOMPARE(controller.selectedNote(), id);
            const auto revision = document.documentRevision();
            type("visualDurationDen", "37");
            type("visualDurationNum", "13");
            QTest::keyClick(window.get(), Qt::Key_Escape);
            QCOMPARE(findItem(area.get(), "visualDurationDen")->property("text").toString(), "8");
            QCOMPARE(findItem(area.get(), "visualDurationNum")->property("text").toString(), "1");
            QVERIFY(findItem(area.get(), "visualChartTracks")->hasActiveFocus());
            QCOMPARE(document.documentRevision(), revision);
            type("visualDurationDen", "37");
            type("visualDurationNum", "13");
            QCOMPARE(document.documentRevision(), revision);
            if (id == 1) findItem(area.get(), "visualChartTracks")->forceActiveFocus();
            else QTest::keyClick(window.get(), Qt::Key_Return);
            const auto pieces = chart.split("[8:1]");
            QString expected = pieces.first();
            for (int i = 1; i < pieces.size(); ++i) expected += (i - 1 == id ? "[37:13]" : "[8:1]") + pieces[i];
            QTRY_COMPARE(document.chartText(), expected);
            QTRY_COMPARE(controller.selectedNote(), id);
            QCOMPARE(document.documentRevision(), revision + 1);
            QCOMPARE(controller.playheadSecond(), 1.25);
            controller.requestHistory(false);
            QTRY_VERIFY(controller.mapReady() && document.chartText() == chart);
        }
        controller.setTool("hold");
        type("visualDurationDen", "53");
        type("visualDurationNum", "9");
        QTest::keyClick(window.get(), Qt::Key_Return);
        QCOMPARE(controller.durationPreset(), "[53:9]");
        controller.press(-1, 1);
        controller.release(1);
        QTRY_VERIFY(document.chartText().contains("h[53:9]"));
    }

    void sharedHeadsStayOnDiscAndPreviewOneBranch()
    {
        const QString chart = "(120){4}8/1-3[4:1]" + QString("*-5[8:1]").repeated(11) + "/2,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 14);
        const auto revision = document.documentRevision();
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1240}, {"height", 820}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 420}, {"height", 420}});
        auto window = createWindow();
        QVERIFY(area && disc && window);
        window->resize(1240, 820);
        area->setParentItem(window->contentItem());
        disc->setParentItem(area->property("previewHost").value<QQuickItem*>());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* count = findItem(disc.get(), "visualDiscBranchCount_1");
        QVERIFY(count && count->isVisible());
        QVERIFY(!findItem(disc.get(), "visualDiscBadge_2"));
        for (const int id : {0, 1, 13}) {
            auto* head = findItem(disc.get(), "visualDiscBadge_" + QString::number(id));
            QVERIFY(head && head->isVisible());
            QVERIFY(disc->boundingRect().contains(head->mapRectToItem(disc.get(), head->boundingRect())));
        }
        QVERIFY(disc->boundingRect().contains(count->mapRectToItem(disc.get(), count->boundingRect())));
        const auto key = controller.targetCenter(controller.playfield({420, 420}, 1), 1, {});
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, disc->mapToScene(key).toPoint());
        QCOMPARE(controller.selectedNote(), 1);
        QVERIFY(!count->isVisible());
        QTRY_VERIFY(findItem(area.get(), "visualBranch_1"));
        auto* branch = findItem(area.get(), "visualBranch_1");
        QVERIFY(branch->property("text").toString().endsWith("→ 5"));
        const auto hover = [&] {
            QTest::mouseMove(window.get(), branch->mapToScene(branch->boundingRect().center()).toPoint());
            return area->property("branchPreviewId").toInt() == 2;
        };
        QTRY_VERIFY_WITH_TIMEOUT(hover(), 1200);
        disc->setProperty("branchPreviewId", area->property("branchPreviewId"));
        auto* preview = findItem(disc.get(), "visualSlidePreview");
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(preview && tracks);
        QVERIFY(!preview->property("branchPaths").toList().isEmpty());
        QCOMPARE(disc->property("previewEndKey").toInt(), 5);
        QCOMPARE(tracks->property("branchPreviewId").toInt(), 2);
        QVERIFY(area->property("statusName").toString().endsWith("2/12"));
        QCOMPARE(controller.selectedNote(), 1);
        auto* star = findItem(tracks, "visualNote_1");
        QVERIFY(star && !findItem(tracks, "visualNote_12"));
        QTest::mouseMove(window.get(), star->mapToScene({star->width() * 0.88, star->height() / 2}).toPoint());
        QTRY_VERIFY(area->property("branchPreviewId").toInt() > 2);
        const int pointed = area->property("branchPreviewId").toInt();
        QCOMPARE(tracks->property("hoverNoteId").toInt(), pointed);
        QCOMPARE(tracks->property("tracedHead").toInt(), 1);
        QVERIFY(area->property("statusName").toString().endsWith(QString::number(pointed) + "/12"));
        QCOMPARE(controller.selectedNote(), 1);
        QTest::mouseMove(window.get(), {15, 15});
        QTRY_COMPARE(area->property("branchPreviewId").toInt(), -1);
        QVERIFY(area->property("statusName").toString().endsWith("1/12"));
        QCOMPARE(controller.selectedNote(), 1);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, branch->mapToScene(branch->boundingRect().center()).toPoint());
        QCOMPARE(controller.selectedNote(), 2);
        controller.selectBranch(12);
        QCOMPARE(controller.selectedNote(), 12);
        controller.selectBox(controller.mapEpoch(), {});
        QTRY_VERIFY(count->isVisible());
        QCOMPARE(document.chartText(), chart);
        QCOMPARE(document.documentRevision(), revision);
    }

    void manyBranchesStayWithinPanel()
    {
        const QString chain = "1-3[4:1]" + QString("*-5[8:1]").repeated(11);
        document.setChartText("(120){4}" + chain + ",");
        QTRY_COMPARE(controller.notes().size(), 12);
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)}, {"width", 900}, {"height", 740}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(900, 740);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* list = findItem(area.get(), "visualBranchPicker");
        auto* add = findItem(area.get(), "visualAddBranch");
        QVERIFY(list && add && list->clip() && list->width() > 0);
        const QPointF addAt = add->mapToScene(QPointF());
        QVERIFY(list->mapToScene({0, 0}).y() >= addAt.y() + add->height());
        QVERIFY(list->property("contentWidth").toReal() > list->width());
        auto* next = findItem(area.get(), "visualNextBranches");
        auto* previous = findItem(area.get(), "visualPreviousBranches");
        auto* current = findItem(area.get(), "visualRevealBranch");
        auto* remove = findItem(area.get(), "visualRemoveBranch");
        QVERIFY(current && current->isVisible() && remove && remove->isEnabled());
        QCOMPARE(current->property("text").toString(), "1/12");
        QVERIFY(next && previous && next->isVisible() && previous->isVisible());
        const auto revision = document.documentRevision();
        const auto click = [&](QQuickItem* button) {
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, button->mapToScene(button->boundingRect().center()).toPoint());
        };
        QTRY_VERIFY_WITH_TIMEOUT(next->isEnabled() && !previous->isEnabled(), 1200);
        const auto page = list->property("pageSize").toInt();
        QVERIFY(page >= 2 && page <= 6);
        QTest::mouseMove(window.get(), next->mapToScene(next->boundingRect().center()).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(next->property("hovered").toBool(), 1200);
        QSignalSpy clicks(next, SIGNAL(clicked()));
        click(next);
        QCOMPARE(clicks.size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(previous->isEnabled(), 1500);
        const auto name = "visualBranch_" + QString::number(page);
        QTRY_VERIFY(findItem(list, name));
        auto* firstOnPage = findItem(list, name);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(firstOnPage->mapToItem(list, QPointF()).x()) < 1., 1500);
        auto* lastOnPage = findItem(list, "visualBranch_" + QString::number(2 * page - 1));
        QVERIFY(lastOnPage && qAbs(lastOnPage->mapToItem(list, {lastOnPage->width(), 0}).x() - list->width()) < 1.);
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(!remove->isEnabled());
        click(current);
        QTRY_VERIFY_WITH_TIMEOUT(!previous->isEnabled() && remove->isEnabled(), 1500);
        click(next);
        QTRY_VERIFY_WITH_TIMEOUT(previous->isEnabled() && !remove->isEnabled(), 1500);
        click(previous);
        QTRY_VERIFY(!previous->isEnabled() && next->isEnabled());
        const auto mid = list->mapToScene(list->boundingRect().center()).toPoint();
        QTest::mouseMove(window.get(), mid);
        wheelAt(window.get(), mid, {0, -60});
        QVERIFY(list->property("atXBeginning").toBool());
        wheelAt(window.get(), mid, {0, -60});
        QTRY_VERIFY_WITH_TIMEOUT(previous->isEnabled() && !list->property("moving").toBool(), 1500);
        const auto step = list->property("cellWidth").toDouble() + list->property("spacing").toDouble();
        QVERIFY(qAbs(list->property("contentX").toDouble() - list->property("originX").toDouble() - step) < 1.);
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(document.documentRevision(), revision);
        controller.selectBranch(11);
        QTRY_VERIFY(list->property("contentX").toReal() > 0);
        QCOMPARE(list->property("currentIndex").toInt(), 11);
        QVERIFY(QMetaObject::invokeMethod(add, "click"));
        QTRY_COMPARE(controller.selectedNote(), 12);
        QTRY_COMPARE(list->property("count").toInt(), 13);
        // The model changes before the inspector finishes its layout pass.
        QTRY_COMPARE_WITH_TIMEOUT(add->mapToScene(QPointF()), addAt, 1000);
        QTRY_VERIFY_WITH_TIMEOUT(list->property("atXEnd").toBool(), 1500);
        QCOMPARE(current->property("text").toString(), "13/13");
        QVERIFY(remove->isEnabled());
        controller.selectBranch(13);
        QCOMPARE(controller.selectedNote(), 12);
        controller.selectBranch(0);
        // A virtualized ListView can retain a nonzero origin after inserting a branch.
        QTRY_COMPARE(list->property("contentX").toReal(), list->property("originX").toReal());
        QVERIFY(list->property("atXBeginning").toBool());
    }

    void scrollAndStep_data()
    {
        QTest::addColumn<int>("division");
        for (const int value : {4, 8, 12, 16, 24, 32})
            QTest::newRow(qPrintable(QString::number(value))) << value;
    }

    void scrollAndStep()
    {
        QFETCH(int, division);
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText(document.chartText(), 1.25));
        timeline::view::State timeline;
        timeline.setTimelineData(parser.snapshot());
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 800}, {"subdivision", division}});
        QVERIFY(area);
        auto qmlWindow = createWindow();
        QVERIFY(qmlWindow);
        auto& window = *qmlWindow;
        window.resize(1080, 800);
        area->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* next = findItem(area.get(), "visualNext");
        auto* previous = findItem(area.get(), "visualPrevious");
        auto* zoom = findItem(area.get(), "visualZoom");
        QVERIFY(tracks && !next && !previous && zoom);
        const QPoint onTracks = tracks->mapToScene(tracks->boundingRect().center()).toPoint();
        const auto revision = document.documentRevision();
        const double step = 2.0 / division;
        wheelAt(&window, onTracks, {0, 60});
        QCOMPARE(controller.playheadSecond(), 1.25);
        wheelAt(&window, onTracks, {0, 60});
        QCOMPARE(controller.playheadSecond(), 1.25 + step);
        QCOMPARE(controller.slotId(), division == 4 ? 1 : -1);
        QVERIFY(timeline.subdivisionGuides(1.25, 2.0, division).contains(controller.playheadSecond()));
        QCOMPARE(document.documentRevision(), revision);
        wheelAt(&window, onTracks, {0, -120});
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(controller.slotId(), 0);
        wheelAt(&window, onTracks, {0, 120});
        QCOMPARE(controller.playheadSecond(), 1.25 + step);
        if (division > 4) wheelAt(&window, onTracks, {0, (division / 4 - 1) * 120});
        QCOMPARE(controller.playheadSecond(), 1.75);
        QCOMPARE(controller.slotId(), 1);
        wheelAt(&window, onTracks, {0, -120 * (division / 4 + 1)});
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(zoom->property("to").toDouble(), 500.0);
        wheelAt(&window, onTracks, {0, 120 * 60}, {}, Qt::ControlModifier);
        QCOMPARE(area->property("zoom").toDouble(), 5.0);
        QCOMPARE(zoom->property("value").toDouble(), 500.0);
        wheelAt(&window, onTracks, {0, -120 * 60}, {}, Qt::ControlModifier);
        QCOMPARE(area->property("zoom").toDouble(), 0.5);
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(document.documentRevision(), revision);
    }

    void tempoRailDrag_data()
    {
        QTest::addColumn<bool>("onBadge");
        QTest::newRow("empty rail") << false;
        QTest::newRow("tempo badge") << true;
    }

    void tempoRailDrag()
    {
        QFETCH(bool, onBadge);
        document.setChartText("(120){4}1,(180){4}2,");
        QTRY_COMPARE(controller.tempos().size(), 2);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 100},
            {"width", 360}, {"height", 427}, {"transportEnd", 6}, {"ink", "white"}, {"muted", "gray"},
            {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(360, 427);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* badge = findItem(tracks.get(), "visualTempoBadge_1");
        QVERIFY(badge);
        const QPoint start = onBadge ? badge->mapToScene(badge->boundingRect().center()).toPoint() : QPoint(10, 180);
        const auto anchor = [&] { return tracks->property("anchor").toDouble(); };
        controller.press(0, 1);
        controller.release(1);
        const auto revision = document.documentRevision();
        const auto tempos = controller.tempos();
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);

        QTest::mousePress(window.get(), Qt::LeftButton, {}, start);
        QTest::mouseMove(window.get(), start + QPoint(0, 45));
        QTRY_COMPARE(anchor(), 1.70);
        QTest::mouseMove(window.get(), start - QPoint(0, 35));
        QTRY_COMPARE(anchor(), 0.90);
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, start - QPoint(0, 35));
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 20);
        QCOMPARE(anchor(), 0.90);
        QCOMPARE(seeks.size(), 0);
        QCOMPARE(edits.size(), 0);
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(controller.tempos(), tempos);
    }

    void panReusesNotesAndTracksLongTails()
    {
        document.setChartText("(120){4}1h[1:6]/3-7[1:5],2,4,5,6,7,8,1,2,3,4,5,6,7,8,1,2,3,4,5,6,7,8,");
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() >= 23);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)},
            {"pixelsPerSecond", 120}, {"width", 360}, {"height", 400}, {"ink", "white"},
            {"muted", "gray"}, {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(360, 400);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto rev = document.documentRevision();
        const auto prop = tracks->metaObject()->property(tracks->metaObject()->indexOfProperty("rows"));
        QSignalSpy changes(tracks.get(), prop.notifySignal());
        for (int i = 0; i <= 48; ++i) {
            const double offset = i / 120.0;
            tracks->setProperty("pannedSecond", 1.25 + offset);
            auto* tap = findItem(tracks.get(), "visualNote_2");
            QVERIFY(tap);
            const auto center = tap->mapToItem(tracks.get(), tap->boundingRect().center());
            QVERIFY(qAbs(center.y() - (tracks->property("lockY").toDouble() - 60 + i)) < 0.5);
        }
        QVERIFY2(changes.size() <= 1, "Panning a few pixels must not recreate every note delegate");
        for (const auto second : {9.50, 2.05, 7.6, 1.25}) {
            tracks->setProperty("pannedSecond", second);
            QVERIFY(findItem(tracks.get(), "visualHoldBody_0"));
            QVERIFY(findItem(tracks.get(), "visualSlideLeg_1_0"));
            for (const auto& row : controller.visibleRows(tracks->property("startSecond").toDouble(),
                                                          tracks->property("endSecond").toDouble())) {
                for (const auto& note : row.toMap().value("notes").toList())
                    QVERIFY(findItem(tracks.get(), "visualNote_" + note.toMap().value("noteId").toString()));
            }
        }
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(document.documentRevision(), rev);
        document.setChartText("(120){4}8,");
        QTRY_VERIFY(controller.mapReady() && !findItem(tracks.get(), "visualHoldBody_0"));
        auto* changed = findItem(tracks.get(), "visualNote_0");
        QVERIFY(changed);
        QVERIFY(qAbs(changed->mapToItem(tracks.get(), changed->boundingRect().center()).x() - laneX(tracks.get(), 8)) < 1);
    }

    void shiftWheelPansView()
    {
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText(document.chartText(), 1.25));
        timeline::view::State timeline;
        timeline.setTimelineData(parser.snapshot());
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 100},
            {"width", 360}, {"height", 427}, {"transportEnd", 6}, {"ink", "white"}, {"muted", "gray"},
            {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
        QVERIFY(tracks);
        auto window = createWindow();
        QVERIFY(window);
        window->resize(360, 427);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const QPoint pos(180, 200);
        controller.press(0, 1);
        controller.release(1);
        const auto revision = document.documentRevision();
        QSignalSpy seeks(&controller, &VisualChartEditorController::seekRequested);
        const auto anchor = [&] { return tracks->property("anchor").toDouble(); };
        wheelAt(window.get(), pos, {0, 60});
        wheelAt(window.get(), pos, {0, 120}, {}, Qt::ShiftModifier);
        QCOMPARE(anchor(), 2.25);
        wheelAt(window.get(), pos, {}, {-25, 0}, Qt::ShiftModifier);
        QCOMPARE(anchor(), 2.0);
        wheelAt(window.get(), pos, {1200, 0}, {}, Qt::ShiftModifier);
        QCOMPARE(anchor(), 6.0);
        wheelAt(window.get(), pos, {0, -1200}, {}, Qt::ShiftModifier);
        QCOMPARE(anchor(), 0.0);
        QCOMPARE(controller.playheadSecond(), 1.25);
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(seeks.size(), 0);
        wheelAt(window.get(), pos, {0, 60});
        QCOMPARE(seeks.size(), 0);
        wheelAt(window.get(), pos, {0, 60});
        QCOMPARE(anchor(), 1.75);
        QCOMPARE(controller.playheadSecond(), anchor());
        QCOMPARE(seeks.size(), 1);
        QCOMPARE(document.documentRevision(), revision);
    }

    void stepWithoutAnySourceSlots()
    {
        document.setChartText("(120){4}");
        QTRY_VERIFY(analysis.parsedSnapshot().available
            && analysis.parsedSnapshot().editMap.version.revision == document.documentRevision());
        QCOMPARE(controller.slotCount(), 0);
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText(document.chartText(), 1.25));
        timeline::view::State timeline;
        timeline.setTimelineData(parser.snapshot());
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)}, {"pixelsPerSecond", 80},
            {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"}, {"panelColor", "black"},
            {"lineColor", "gray"}, {"accent", "cyan"}, {"subdivision", 16}});
        QVERIFY(tracks && tracks->property("canStepForward").toBool());
        QVERIFY(QMetaObject::invokeMethod(tracks.get(), "stepGrid", Q_ARG(QVariant, 1)));
        QCOMPARE(controller.playheadSecond(), 1.375);
        QCOMPARE(controller.slotId(), -1);
        QCOMPARE(document.chartText(), "(120){4}");
    }

    void sharedOffsetHistory_data()
    {
        QTest::addColumn<bool>("sameValue");
        QTest::newRow("out-of-order") << false;
        QTest::newRow("same-value-different-edit") << true;
    }

    void sharedOffsetHistory()
    {
        QFETCH(bool, sameValue);
        QTemporaryDir dir;
        const QString path = dir.filePath("maidata.txt");
        const QString raw = "&first=0\n&inote_5=(120){4}1,\nE\n&inote_6=(120){4}2,\nE";
        QVERIFY(workspace.openSource(raw, path, 5).accepted);
        QVERIFY(files.save(0).accepted);
        QSignalSpy warnings(&requests, &UiRequestService::toastRequested);
        const auto select = [&](int id) {
            document.selectDifficulty(id);
            QTRY_COMPARE(workspace.activeDifficultyId(), id);
            QTRY_VERIFY(controller.mapReady());
        };
        const auto check = [&](int value) {
            QCOMPARE(document.metadataFirst(), QString::number(value));
            QTRY_COMPARE(controller.firstSeconds(), double(value));
            QTRY_VERIFY(!workspace.metadataDirty());
            QFile disk(path);
            QVERIFY(disk.open(QIODevice::ReadOnly));
            QVERIFY(disk.readAll().replace("\r\n", "\n").contains("&first=" + QByteArray::number(value) + "\n"));
        };
        QTRY_VERIFY(controller.mapReady());
        controller.setOffset(1);
        check(1);
        select(6);
        controller.setOffset(2);
        check(2);
        if (sameValue) {
            controller.setOffset(1);
            check(1);
        }
        select(5);
        const auto revision = document.documentRevision();
        controller.requestHistory(false);
        QCOMPARE(warnings.size(), 1);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(source->canUndo() && !source->canRedo());
        check(sameValue ? 1 : 2);
        select(6);
        if (sameValue) {
            source->undo();
            check(2);
        }
        source->undo();
        check(1);
        QVERIFY(!source->canUndo() && source->canRedo());
        select(5);
        source->undo();
        check(0);
        QVERIFY(!source->canUndo() && source->canRedo());
        select(6);
        source->redo();
        check(0);
        QCOMPARE(warnings.size(), 2);
        QVERIFY(!source->canUndo() && source->canRedo());
        select(5);
        source->redo();
        check(1);
        select(6);
        controller.requestHistory(true);
        check(2);
        QVERIFY(files.open(path, ChartDocumentOrigin::Local, 5).accepted);
        check(2);
        QVERIFY(!source->canUndo() && !source->canRedo());
    }

    void externalOffsetEditsInvalidateOldMarkers()
    {
        controller.setOffset(1);
        QTRY_COMPARE(controller.firstSeconds(), 1.0);
        document.setMetadataFirst("2");
        document.setMetadataFirst("1");
        source->undo();
        QCOMPARE(document.metadataFirst(), "1");
        source->redo();
        QCOMPARE(document.metadataFirst(), "1");
    }

    void newTextBranchRetiresUnreachableOffsetRedos()
    {
        const QString raw = "&first=0\n&inote_5=(120){4}1,\nE\n&inote_6=(120){4}2,\nE";
        QVERIFY(workspace.openSource(raw, {}, 5).accepted);
        QTRY_VERIFY(controller.mapReady());
        controller.setOffset(1);
        document.selectDifficulty(6);
        QTRY_COMPARE(controller.firstSeconds(), 1.0);
        controller.setOffset(2);
        QTRY_COMPARE(controller.firstSeconds(), 2.0);
        source->undo();
        document.selectDifficulty(5);
        source->undo();
        QTRY_COMPARE(controller.firstSeconds(), 0.0);
        // Discard the redo in difficulty 5 by editing the chart text there.
        document.setChartText("(120){4}3,");
        QVERIFY(!source->canRedo());
        document.selectDifficulty(6);
        QSignalSpy warnings(&requests, &UiRequestService::toastRequested);
        source->redo();
        QCOMPARE(warnings.size(), 0);
        QCOMPARE(document.metadataFirst(), "0");
        QVERIFY(!source->canRedo());
    }

    void difficultyTextEditsStayIndependentOfSharedOffset()
    {
        const QString raw = "&first=0\n&inote_5=(120){4}1,\nE\n&inote_6=(120){4}2,\nE";
        QVERIFY(workspace.openSource(raw, {}, 5).accepted);
        QTRY_VERIFY(controller.mapReady());
        controller.setOffset(1);
        QTRY_COMPARE(controller.firstSeconds(), 1.0);
        const auto original = document.chartText();
        controller.pressSlot(0, -1, 6);
        controller.release(6);
        QTRY_VERIFY(controller.mapReady() && document.chartText() != original);
        document.selectDifficulty(6);
        QTRY_VERIFY(controller.mapReady());
        controller.setOffset(2);
        QTRY_COMPARE(controller.firstSeconds(), 2.0);
        document.selectDifficulty(5);
        source->undo();
        QCOMPARE(document.chartText(), original);
        QCOMPARE(document.metadataFirst(), "2");
        QVERIFY(source->canUndo() && source->canRedo());
        source->undo();
        QCOMPARE(document.metadataFirst(), "2");
        QVERIFY(source->canUndo() && source->canRedo());
        source->redo();
        QVERIFY(document.chartText() != original);
        QCOMPARE(document.metadataFirst(), "2");
    }

    void freeGridMouseAndRhythmHistory()
    {
        document.setChartText("");
        QTRY_VERIFY(controller.mapReady() && controller.slotCount() == 0);
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        timeline::view::State bridge;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&bridge)}, {"subdivision", 16},
            {"pixelsPerSecond", 400}, {"width", 360}, {"height", 400}, {"ink", "white"}, {"muted", "gray"},
            {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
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
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        QTest::mouseClick(&window, Qt::LeftButton, {}, {15, y - 50});
        QCOMPARE(controller.playheadSecond(), 1.375);
        QCOMPARE(edits.size(), 0);
        QTest::mouseClick(&window, Qt::LeftButton, {}, {laneX(tracks.get(), 1), y});
        QCOMPARE(document.chartText(), "(120){16},1,");
        QCOMPARE(edits.size(), 1);
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), "");
        controller.requestHistory(true);
        QTRY_COMPARE(controller.slotCount(), 2);
        const QString original = document.chartText();
        controller.setPlayhead(1.75); // bottom transport can seek to an unauthored grid point
        QCOMPARE(controller.slotId(), -1);
        const auto key3 = controller.targetCenter(controller.playfield({400,400}, 1), 3, {});
        QTest::mouseClick(&window, Qt::LeftButton, {}, disc->mapToScene(key3).toPoint());
        QCOMPARE(edits.size(), 2);
        QTRY_COMPARE(controller.notes().size(), 1);
        QCOMPARE(controller.notes().first().toMap().value("key").toInt(), 3);
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), original);
        QTRY_VERIFY(controller.mapReady());
        controller.setDivision(32);
        controller.seekGrid(1.3125);
        controller.setPointBpm(160);
        QTRY_COMPARE(controller.tempos().size(), 2);
        const QString split = document.chartText();
        QVERIFY(split.contains("(160)"));
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), original);
        controller.requestHistory(true);
        QTRY_COMPARE(controller.tempos().size(), 2);
        QCOMPARE(document.chartText(), split);
        controller.setPointBpm(180);
        QTRY_VERIFY(document.chartText().contains("(180)") && controller.mapReady());
        const QString updated = document.chartText();
        auto* badge = findItem(tracks.get(), "visualTempoBadge_1");
        QVERIFY(badge);
        QTest::mouseClick(&window, Qt::RightButton, {}, badge->mapToScene(badge->boundingRect().center()).toPoint());
        QTRY_COMPARE(controller.tempos().size(), 1);
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), updated);
        QTRY_VERIFY(controller.mapReady());
        controller.setStartBpm(100);
        QTRY_COMPARE(controller.initialBpm(), 100.0);
        controller.requestHistory(false);
        QCOMPARE(document.chartText(), updated);
        QTRY_VERIFY(controller.mapReady());
        controller.setOffset(-0.25);
        QCOMPARE(document.metadataFirst(), "-0.25");
        QTRY_COMPARE(controller.firstSeconds(), -0.25);
        controller.requestHistory(false);
        QCOMPARE(document.metadataFirst(), "1.25");
        controller.requestHistory(true);
        QTRY_COMPARE(controller.firstSeconds(), -0.25);
        QCOMPARE(document.chartText(), updated);
        const auto stale = controller.guideAt(1.0, 32);
        controller.pressGuide(stale, 7);
        document.setChartText("(165){8}4,");
        QTRY_VERIFY(controller.mapReady() && controller.initialBpm() == 165);
        controller.release(7);
        controller.pressGuide(stale, 7);
        controller.release(7);
        QCOMPARE(document.chartText(), "(165){8}4,");
    }

    void timelineTimingAndWaveform()
    {
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText("(120){4}1,2,3,4,(240){8}5,6,", 1.25));
        timeline::view::State bridge;
        bridge.setTimelineData(parser.snapshot());
        QCOMPARE(bridge.musicalPosition(1.75).value("beat").toDouble(), 2.0);
        const auto next = bridge.musicalPosition(3.25);
        QCOMPARE(next.value("measure").toInt(), 2);
        QCOMPARE(next.value("bpm").toDouble(), 240.0);
        QCOMPARE(bridge.subdivisionGuides(1.25, 1.75, 4), QVariantList{1.25});
        QCOMPARE(bridge.subdivisionGuides(1.25, 1.75, 8), (QVariantList{1.25, 1.50}));
        QCOMPARE(bridge.subdivisionGuides(1.75, 2.25, 16), (QVariantList{1.75, 1.875, 2.0, 2.125}));
        QCOMPARE(bridge.subdivisionGuides(3.0, 3.5, 8), (QVariantList{3.0, 3.25, 3.375}));
        QCOMPARE(bridge.steppedGridSecond(3.2, 16, 1, 0), 3.25);
        QCOMPARE(bridge.steppedGridSecond(3.25, 16, -1, 0), 3.125);
        QCOMPARE(bridge.steppedGridSecond(3.25, 16, 1, 0), 3.3125);
        QCOMPARE(bridge.steppedGridSecond(3.25, 16, 1, 3.3), 3.25);
        // Three quarter beats per bar: one sixteenth of this bar is 1.5 / 16 s.
        QVERIFY(parser.rebuildFromText("(120){4}1,|| 3/4\n2,3,4,", 1.25));
        bridge.setTimelineData(parser.snapshot());
        QCOMPARE(bridge.steppedGridSecond(1.75, 16, 1, 0), 1.84375);
        QCOMPARE(bridge.subdivisionGuides(1.75, 1.9, 16), (QVariantList{1.75, 1.84375}));
        auto audio = std::make_shared<waveform::WaveformData>();
        audio->durationSeconds = 1;
        audio->levels.append({0.25, {{0,0.2f}, {0,0.2f}, {-0.8f,0}, {-0.8f,0}}});
        bridge.setWaveformData(audio);
        const auto peaks = bridge.waveformPeaks(0, 1, 4);
        QCOMPARE(peaks.size(), 4);
        for (int i = 0; i < 4; ++i) QVERIFY(qAbs(peaks[i].toDouble() - (i < 2 ? 0.2 : 0.8)) < 1e-6);
        const auto padded = bridge.waveformPeaks(-0.25, 1.25, 6);
        QCOMPARE(padded.first().toDouble(), 0.0);
        QCOMPARE(padded.last().toDouble(), 0.0);
    }

    void workspaceSplittersAndPositionHeader()
    {
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText("(136){8}1^4-7[8:1]*-5[8:1],2,3,4,", 0.5));
        QVERIFY(workspace.openSource("&first=0.5\n&inote_5=(136){8}1^4-7[8:1]*-5[8:1],2,3,4,", {}, 5).accepted);
        controller.setPlayhead(0.5);
        controller.setEnabled(true);
        QTRY_VERIFY(controller.mapReady());

        timeline::view::State bridge;
        bridge.setTimelineData(parser.snapshot());

        QQmlComponent prefComp(&engine);
        prefComp.setData(
            "import QtQuick\nimport MiaCode.UI\nQtObject {\n"
            "    readonly property var themes: Theme.themeCatalog\n"
            "    property bool darkTheme: true\n"
            "    property string activeThemeToken: 'dark'\n"
            "    property string uiFontFamily: ''\n"
            "    property int fontSize: 13\n"
            "    property int uiScalePercent: 100\n"
            "    property bool blurMaterialsEnabled: true\n"
            "    property bool animationsEnabled: false\n"
            "    property int editorBlockSpacing: 0\n"
            "    property font codeFont: Qt.font({family: 'monospace', pixelSize: 13})\n"
            "    Component.onCompleted: Theme.preferences = this\n"
            "}\n", {});
        std::unique_ptr<QObject> prefs(prefComp.create());
        QVERIFY2(prefs, qPrintable(prefComp.errorString()));
        const auto resetPrefs = qScopeGuard([&] {
            QQmlComponent clearComp(&engine);
            clearComp.setData("import QtQuick\nimport MiaCode.UI\nQtObject { Component.onCompleted: Theme.preferences = null }", {});
            std::unique_ptr<QObject>(clearComp.create());
        });

        auto window = createWindow();
        QVERIFY(window);
        window->resize(1200, 800);
        auto area = surface("VisualChartWorkspace", {
            {"timeline", QVariant::fromValue(&bridge)},
            {"width", 1200}, {"height", 800}, {"subdivision", 8}
        });
        QVERIFY(area);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));

        auto* mainSplit = findItem(area.get(), "visualMainSplit");
        auto* columnsSplit = findItem(area.get(), "visualColumnsSplit");
        auto* tracksPane = findItem(area.get(), "visualTracksPane");
        auto* toolsPane = findItem(area.get(), "visualToolsPane");
        auto* badge = findItem(area.get(), "visualPositionBadge");
        QVERIFY(mainSplit && columnsSplit && tracksPane && toolsPane && badge);
        QVERIFY(badge->isVisible());
        QVERIFY(area->property("positionText").toString().contains("136"));

        // Stepping grid updates live position text; playbackReadOnly switches badge state.
        controller.seekGrid(0.5 + 60.0 / 136.0);
        QVERIFY(area->property("positionText").toString().contains("2"));
        workspace.setPlaybackReadOnly(true);
        QVERIFY(badge->isVisible());
        workspace.setPlaybackReadOnly(false);

        // Drag horizontal splitter between tracksPane and toolsPane to resize columns.
        const qreal beforeTracksWidth = tracksPane->width();
        const QPoint dividerPos = tracksPane->mapToScene(QPointF(tracksPane->width(), tracksPane->height() / 2)).toPoint();
        QTest::mousePress(window.get(), Qt::LeftButton, {}, dividerPos);
        QTest::mouseMove(window.get(), dividerPos + QPoint(60, 0));
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, dividerPos + QPoint(60, 0));
        QTRY_VERIFY(tracksPane->width() > beforeTracksWidth + 40);

        // Open code drawer and verify vertical SplitView resizes codeHost.
        area->setProperty("codeOpen", true);
        auto* codeHost = findItem(area.get(), "visualCodeHost");
        QVERIFY(codeHost);
        QTRY_VERIFY(codeHost->isVisible() && codeHost->height() >= 120);
        const qreal beforeCodeHeight = codeHost->height();
        const QPoint vDivider = codeHost->mapToScene(QPointF(codeHost->width() / 2, 0)).toPoint();
        QTest::mousePress(window.get(), Qt::LeftButton, {}, vDivider);
        QTest::mouseMove(window.get(), vDivider - QPoint(0, 50));
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, vDivider - QPoint(0, 50));
        QTRY_VERIFY(codeHost->height() > beforeCodeHeight + 30);

        // Theme switching updates panelColors while keeping stageColors dark for track sprites.
        const QColor darkStage = area->property("stageColors").toMap().value("background").toMap().value("surface").value<QColor>();
        prefs->setProperty("activeThemeToken", "light");
        prefs->setProperty("darkTheme", false);
        const QColor lightPanel = area->property("panelColors").toMap().value("background").toMap().value("panel").value<QColor>();
        const QColor lightStage = area->property("stageColors").toMap().value("background").toMap().value("surface").value<QColor>();
        QVERIFY(lightPanel.lightnessF() > 0.8);
        QCOMPARE(lightStage, darkStage);

        // Selected controls must remain legible when the user swaps any of
        // the bundled themes while the visual editor is active.
        const auto contrast = [](QColor a, QColor b) {
            const auto lightness = [](QColor c) {
                const auto linear = [](double s) {
                    return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
            };
            const auto x = lightness(a), y = lightness(b);
            return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
        };
        auto* mode = findItem(area.get(), "visualInteractionMode");
        auto* tap = findItem(area.get(), "visualTool_Tap");
        QVERIFY(mode && tap && tap->property("selected").toBool());
        auto* holdTool = findItem(area.get(), "visualTool_Hold");
        auto* idleFill = holdTool ? holdTool->property("background").value<QQuickItem*>() : nullptr;
        QVERIFY(idleFill);
        const auto catalog = prefs->property("themes").toMap();
        QVERIFY(!catalog.isEmpty());
        for (auto it = catalog.cbegin(); it != catalog.cend(); ++it) {
            prefs->setProperty("activeThemeToken", it.key());
            prefs->setProperty("darkTheme", it.value().toMap().value("dark").toBool());
            const auto buttonRatio = contrast(mode->property("activeForeground").value<QColor>(),
                                              mode->property("activeBackground").value<QColor>());
            const auto toolRatio = contrast(tap->property("foregroundColor").value<QColor>(),
                                            area->property("selectionFill").value<QColor>());
            const auto idleRatio = contrast(holdTool->property("foregroundColor").value<QColor>(),
                                            idleFill->property("baseColor").value<QColor>());
            const auto borderRatio = contrast(area->property("selectionInk").value<QColor>(),
                                              area->property("selectionFill").value<QColor>());
            QVERIFY2(buttonRatio >= 4.5 && toolRatio >= 4.5 && idleRatio >= 4.5 && borderRatio >= 3.,
                     qPrintable(QStringLiteral("%1 mode=%2 tool=%3 idle=%4 border=%5")
                                    .arg(it.key()).arg(buttonRatio).arg(toolRatio).arg(idleRatio).arg(borderRatio)));
        }

        // Box delete button keeps concise label without losing full accessible description.
        controller.setBoxSelectionMode(true);
        auto* boxDelete = findItem(area.get(), "visualBox_delete");
        QVERIFY(boxDelete && boxDelete->isVisible());
        QCOMPARE(boxDelete->property("text").toString(), qtTrId("metadata.delete"));
    }

    void returnToPlayheadPill()
    {
        document.setChartText("(120){4}1,2,3,4,5,6,7,8,1,2,3,4,");
        QTRY_VERIFY(controller.mapReady());
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {
            {"timeline", QVariant::fromValue(&timeline)},
            {"pixelsPerSecond", 140}, {"width", 360}, {"height", 360},
            {"transportEnd", 10.0}, {"ink", "white"}, {"muted", "gray"},
            {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}
        });
        auto window = createWindow();
        QVERIFY(tracks && window);
        window->resize(360, 360);
        tracks->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));

        auto* pill = findItem(tracks.get(), "visualReturnToPlayhead");
        QVERIFY(pill && !pill->isVisible());

        // Panning far ahead hides playhead below the viewport and shows downward return pill.
        QVERIFY(QMetaObject::invokeMethod(tracks.get(), "panTo", Q_ARG(QVariant, 5.5)));
        QTRY_VERIFY(pill->isVisible());
        QVERIFY(tracks->property("playheadBelow").toBool());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, pill->mapToScene(pill->boundingRect().center()).toPoint());
        QTRY_VERIFY(!pill->isVisible());
        QCOMPARE(tracks->property("anchor").toDouble(), controller.playheadSecond());

        // Seeking ahead and panning back behind the playhead shows upward return pill.
        controller.seekGrid(5.25);
        QVERIFY(QMetaObject::invokeMethod(tracks.get(), "panTo", Q_ARG(QVariant, 1.25)));
        QTRY_VERIFY(pill->isVisible());
        QVERIFY(!tracks->property("playheadBelow").toBool());
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, pill->mapToScene(pill->boundingRect().center()).toPoint());
        QTRY_VERIFY(!pill->isVisible());
        QCOMPARE(tracks->property("anchor").toDouble(), 5.25);
    }

    void discOverlayDeClutterAndStarAnchors()
    {
        document.setChartText("(120){4}1^4-7[8:1]*-5[8:1]/8,C1/B2,");
        QTRY_COMPARE(controller.notes().size(), 3);
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        QCOMPARE(controller.selectedNote(), 0);

        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 420}, {"height", 420}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(420, 420);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));

        auto* headAnchor = findItem(disc.get(), "visualDiscHeadAnchor");
        auto* tailAnchor = findItem(disc.get(), "visualDiscTailAnchor");
        QVERIFY(headAnchor && headAnchor->isVisible() && tailAnchor && tailAnchor->isVisible());

        // Vector star anchor renders crisp non-empty pixels without relying on system font glyphs.
        auto starCapture = headAnchor->grabToImage(QSize(64, 64));
        QVERIFY(starCapture);
        QTRY_VERIFY(!starCapture->image().isNull());
        const QRect starBounds = visiblePixels(starCapture->image());
        QVERIFY(starBounds.width() >= 36 && starBounds.height() >= 36);

        // Touch mode on C1 slot hides the redundant "C" background label so C1 stays legible.
        controller.setTool("touch");
        controller.seekSlot(1);
        QTRY_COMPARE(controller.slotId(), 1);
        int visibleCenterSensorLabels = 0;
        for (auto* child : disc->childItems()) {
            if (child->isVisible() && child->property("text").toString() == QStringLiteral("C"))
                ++visibleCenterSensorLabels;
        }
        QCOMPARE(visibleCenterSensorLabels, 0);
    }

    void shortcutGuidePreservesFocusAndSelection()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 980}, {"height", 630}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(980, 630);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* help = findItem(area.get(), "visualShortcutHelp");
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* input = findItem(area.get(), "visualSubdivisionInput");
        QVERIFY(help && tracks && input);
        const auto revision = document.documentRevision();
        controller.pressSlot(0, 2, 3);
        controller.release(0);
        QCOMPARE(controller.selectedNote(), 2);
        tracks->forceActiveFocus();
        QTest::keyClick(window.get(), Qt::Key_Slash, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(area->property("shortcutsVisible").toBool(), 1000);
        auto* sheet = findItem(window->contentItem(), "visualShortcutSheet");
        QVERIFY(sheet);
        QTRY_VERIFY(sheet->property("wide").toBool());
        for (const auto* tool : {"Tap", "Hold", "Slide", "Touch"}) {
            auto* icon = findItem(sheet, QStringLiteral("visualGuideTool_") + tool);
            QVERIFY(icon);
            QTRY_COMPARE(icon->property("status").toInt(), 1);
            QVERIFY(icon->isVisible() && icon->width() > 0);
        }
        QTest::keyClick(window.get(), Qt::Key_Delete);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!area->property("shortcutsVisible").toBool(), 1000);
        QCOMPARE(controller.selectedNote(), 2);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, help->mapToScene(help->boundingRect().center()).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(area->property("shortcutsVisible").toBool(), 1000);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!area->property("shortcutsVisible").toBool(), 1000);
        input->forceActiveFocus();
        QTest::keyClick(window.get(), Qt::Key_Slash, Qt::ShiftModifier);
        QVERIFY(!area->property("shortcutsVisible").toBool());
        QVERIFY(input->hasActiveFocus());
        QCOMPARE(document.documentRevision(), revision);
    }

    void keyboardAuthoringShortcuts()
    {
        document.setChartText("(120){4}1,2,3,4,");
        QTRY_VERIFY(controller.mapReady());
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText(document.chartText(), 1.25));
        timeline::view::State bridge;
        bridge.setTimelineData(parser.snapshot());

        auto window = createWindow();
        QVERIFY(window);
        window->resize(1080, 760);
        auto area = surface("VisualChartWorkspace", {
            {"timeline", QVariant::fromValue(&bridge)},
            {"width", 1080}, {"height", 760}, {"subdivision", 4}, {"transportEnd", 6.0}
        });
        QVERIFY(area);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));

        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* divInput = findItem(area.get(), "visualSubdivisionInput");
        QVERIFY(tracks && divInput);
        tracks->forceActiveFocus();

        // Tool switching 1..4 (pressing 4 twice cycles touch <-> touch_hold) & V box mode toggle
        QTest::keyClick(window.get(), Qt::Key_2);
        QCOMPARE(controller.tool(), QStringLiteral("hold"));
        QTest::keyClick(window.get(), Qt::Key_3);
        QCOMPARE(controller.tool(), QStringLiteral("slide"));
        QTest::keyClick(window.get(), Qt::Key_4);
        QCOMPARE(controller.tool(), QStringLiteral("touch"));
        QTest::keyClick(window.get(), Qt::Key_4);
        QCOMPARE(controller.tool(), QStringLiteral("touch_hold"));
        QTest::keyClick(window.get(), Qt::Key_V);
        QVERIFY(controller.boxSelectionMode());
        QTest::keyClick(window.get(), Qt::Key_1);
        QVERIFY(!controller.boxSelectionMode());
        QCOMPARE(controller.tool(), QStringLiteral("tap"));

        // Bracket keys step subdivision along musical ladder; Up/Down step grid beats
        QTest::keyClick(window.get(), Qt::Key_BracketRight);
        QCOMPARE(area->property("subdivision").toInt(), 6);
        QTest::keyClick(window.get(), Qt::Key_BracketRight);
        QCOMPARE(area->property("subdivision").toInt(), 8);
        QTest::keyClick(window.get(), Qt::Key_BracketLeft);
        QCOMPARE(area->property("subdivision").toInt(), 6);
        QTest::keyClick(window.get(), Qt::Key_BracketLeft);
        QCOMPARE(area->property("subdivision").toInt(), 4);

        QCOMPARE(controller.playheadSecond(), 1.25);
        QTest::keyClick(window.get(), Qt::Key_Up);
        QCOMPARE(controller.playheadSecond(), 1.75);
        QTest::keyClick(window.get(), Qt::Key_Down);
        QCOMPARE(controller.playheadSecond(), 1.25);

        // Home snaps panned view back to playhead
        QVERIFY(QMetaObject::invokeMethod(tracks, "panTo", Q_ARG(QVariant, 3.5)));
        QCOMPARE(tracks->property("anchor").toDouble(), 3.5);
        QTest::keyClick(window.get(), Qt::Key_Home);
        QCOMPARE(tracks->property("anchor").toDouble(), 1.25);

        // Focusing a TextInput isolates digits so typing '2' edits text instead of switching tools
        divInput->forceActiveFocus();
        QTest::keySequence(window.get(), QKeySequence::SelectAll);
        QTest::keyClick(window.get(), Qt::Key_2);
        QCOMPARE(controller.tool(), QStringLiteral("tap"));
        QTest::keyClick(window.get(), Qt::Key_Return);
        QCOMPARE(area->property("subdivision").toInt(), 2);
    }

    void allSensorOutlinesMatchNativeHitRegions()
    {
        controller.setTool("touch");
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 512}, {"height", 512}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(512, 512);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* highlight = findItem(disc.get(), "visualSensorHighlight");
        auto* guides = findItem(disc.get(), "visualSensorMap");
        QVERIFY(highlight && guides && guides->isVisible());
        const auto field = controller.playfield({512, 512}, 1);
        const auto revision = document.documentRevision();
        const auto pads = disc->property("sensors").toList();
        QCOMPARE(pads.size(), 33);
        for (const auto& value : pads) {
            const auto pad = value.toString();
            const auto center = controller.targetCenter(field, 9, pad);
            const auto radius = controller.sensorRadius(field, pad);
            QTest::mouseMove(window.get(), center.toPoint());
            QCOMPARE(disc->property("hoverPad").toString(), pad);
            QVERIFY(highlight->isVisible());
            QVERIFY(highlight->width() < field.width() * 0.3);
            QVERIFY(QLineF(highlight->mapToScene(highlight->boundingRect().center()), center).length() < 1);
            QVariant result;
            QVERIFY(QMetaObject::invokeMethod(disc.get(), "sensorContour", Q_RETURN_ARG(QVariant, result),
                                              Q_ARG(QVariant, value)));
            const auto points = result.toList();
            QCOMPARE(points.size(), 48);
            for (const auto& p : points) {
                const QPointF ray = p.toPointF() * radius;
                QVERIFY2(controller.sensorAt(field, center + 0.999 * ray) == pad, qPrintable(pad));
                QVERIFY2(controller.sensorAt(field, center + 1.025 * ray) != pad, qPrintable(pad));
            }
        }
        disc->setProperty("outlineHasSensorLabels", true);
        QVERIFY(!guides->isVisible());
        QCOMPARE(document.documentRevision(), revision);
    }

    void slideSkinFollowsPlaybackGroups()
    {
        document.setChartText("(120){4}1x-5[4:1]/3,1b-5b[4:1]*p7[4:1],");
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        const auto paired = controller.notes().first().toMap();
        QCOMPARE(paired["icon"].toString(), "star_each_ex");
        QVERIFY(!paired["slideEach"].toBool());
        controller.seekSlot(1);
        QTRY_COMPARE(controller.notes().size(), 2);
        const auto branches = controller.notes();
        QCOMPARE(branches.first().toMap()["icon"].toString(), "star_break_double");
        QVERIFY(branches.first().toMap()["slideBreak"].toBool());
        QVERIFY(branches.last().toMap()["slideEach"].toBool());
        QVERIFY(!branches.last().toMap()["slideBreak"].toBool());

        const auto field = controller.playfield({480, 480}, 1);
        QVERIFY(controller.slideArtwork(field, 1, "-", 2).isEmpty());
        const auto fan = controller.slideArtwork(field, 1, "w", 5);
        const auto arrows = fan["arrows"].toList();
        QCOMPARE(arrows.size(), 11);
        QSet<int> indices;
        for (const auto& arrow : arrows) indices.insert(arrow.toMap()["frame"].toInt());
        QCOMPARE(indices.size(), 11);
        auto* provider = static_cast<QQuickImageProvider*>(engine.imageProvider("noteicon"));
        for (int i = 0; i < 11; ++i) {
            QVERIFY(indices.contains(i));
            const auto asset = QStringLiteral("wifi_%1").arg(i);
            const QImage actual = provider->requestImage("disc/" + asset, nullptr, {});
            QVERIFY(actual.width() > 1);
            QCOMPARE(actual, QImage(skinDirectory + "/" + asset + ".png"));
        }
    }

    void discPaintsActiveSkinAndRefreshesWithoutEditing()
    {
        const QString chart = "(120){4}1-5[4:1],,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        const auto revision = document.documentRevision();
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 480}, {"height", 480},
            {"iconSkinRevision", "sd"}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(480, 480);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* star = findItem(disc.get(), "visualDiscHeadSprite");
        auto* sprite = findItem(disc.get(), "visualDiscSprite_slide_track");
        QVERIFY(star && sprite);
        QTRY_COMPARE(star->property("status").toInt(), 1);
        QCOMPARE(star->property("source").toUrl().path(), "/slide");
        const auto pixels = [&] {
            const auto shot = window->grabWindow();
            int matches = 0;
            for (int y = 190; y < 290; ++y) {
                for (int x = 190; x < 290; ++x) {
                    const QColor c = framePixel(shot, *window, x, y);
                    if (c.red() > 220 && c.blue() > 160 && c.green() < 60) ++matches;
                }
            }
            return matches;
        };
        QCOMPARE(pixels(), 0);
        // Verify actual canvas pixels, not just a new URL in the image provider.
        QTemporaryDir custom;
        QVERIFY(custom.isValid());
        for (const auto* file : {"tap.png", "star.png"})
            QVERIFY(QFile::copy(skinDirectory + "/" + file, custom.filePath(file)));
        QImage arrow(skinDirectory + "/slide.png");
        QVERIFY(!arrow.isNull());
        arrow.fill(QColor("#fa19d1"));
        QVERIFY(arrow.save(custom.filePath("slide.png")));
        QScopedValueRollback<QString> skin(skinDirectory, custom.path());
        disc->setProperty("iconSkinRevision", "custom-disc");
        QTRY_COMPARE(sprite->property("source").toUrl().query(), "skin=custom-disc");
        QTRY_VERIFY(pixels() > 120);
        disc->setProperty("slideShapePreview", "w");
        QTRY_VERIFY(findItem(disc.get(), "visualDiscSprite_wifi_10"));
        QTRY_COMPARE(pixels(), 0);
        disc->setProperty("slideShapePreview", "");
        QTRY_VERIFY(pixels() > 120);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void discHoverReusesUnchangedBranches()
    {
        const QString chart = "(120){4}1-5[4:1]*p3[4:1]*q7[4:1],,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 3);
        controller.pressSlot(0, 0, 1);
        controller.release(0);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 420}, {"height", 420},
            {"iconSkinRevision", "sd"}});
        auto window = createWindow();
        QVERIFY(disc && window);
        auto* backdrop = findItem(disc.get(), "visualDiscBranchBackdrop");
        auto* preview = findItem(disc.get(), "visualSlidePreview");
        QVERIFY(backdrop && preview);
        QSignalSpy basePaints(backdrop, SIGNAL(paint()));
        QSignalSpy highlights(preview, SIGNAL(paint()));
        QVERIFY(basePaints.isValid() && highlights.isValid());
        window->resize(420, 420);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        QTRY_VERIFY(!basePaints.isEmpty() && !highlights.isEmpty());
        QVERIFY(!window->grabWindow().isNull());
        basePaints.clear();
        for (const int branch : {1, 2, -1}) {
            highlights.clear();
            disc->setProperty("branchPreviewId", branch);
            QTRY_VERIFY_WITH_TIMEOUT(!highlights.isEmpty(), 1200);
            QCOMPARE(controller.selectedNote(), 0);
            QCOMPARE(basePaints.size(), 0);
        }
        disc->setSize({370, 370});
        QTRY_VERIFY(!basePaints.isEmpty());
        QCOMPARE(backdrop->size(), disc->size());
        controller.selectBox(controller.mapEpoch(), {});
        QTRY_VERIFY(!findItem(disc.get(), "visualDiscBranchBackdrop"));
        QCOMPARE(document.chartText(), chart);
    }

    void discSegmentTakesPriorityOverPlacement_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::newRow("touch") << QStringLiteral("touch");
        QTest::newRow("touch hold") << QStringLiteral("touch_hold");
        QTest::newRow("tap") << QStringLiteral("tap");
    }

    void discSegmentTakesPriorityOverPlacement()
    {
        QFETCH(QString, tool);
        const QString chart = "(120){4}1-5[4:1]*-3[4:1],,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 2);
        controller.setTool(tool);
        controller.pressSlot(0, 1, 1);
        controller.release(0);
        QCOMPARE(controller.selectedNote(), 1);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 480}, {"height", 480},
            {"iconSkinRevision", "sd"}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(480, 480);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto field = controller.playfield({480, 480}, 1);
        const auto center = controller.targetCenter(field, 9, "C").toPoint();
        auto* ghost = findItem(disc.get(), "visualHoveredSensor");
        auto* sensor = findItem(disc.get(), "visualSensorHighlight");
        QVERIFY(sensor && ghost);
        const auto revision = document.documentRevision();
        QTest::mouseMove(window.get(), {6, 6});
        QTest::mouseMove(window.get(), center);
        const bool promisedTouch = ghost->isVisible() || sensor->isVisible();
        const auto hovered = disc->property("pointedNoteId");
        QCOMPARE(controller.selectedNote(), 1);
        QTest::mousePress(window.get(), Qt::LeftButton, {}, center);
        const bool pressingShowsTouch = ghost->isVisible() || sensor->isVisible();
        QTest::mouseRelease(window.get(), Qt::LeftButton, {}, center);
        QTRY_COMPARE(controller.selectedNote(), 0);
        QVERIFY(!promisedTouch && !pressingShowsTouch);
        QVERIFY(hovered.isValid() && hovered.toInt() == 0);
        if (tool.startsWith("touch")) {
            const auto pad = controller.targetCenter(field, 9, "B6").toPoint();
            QTest::mouseMove(window.get(), pad);
            QTRY_VERIFY(ghost->isVisible() && sensor->isVisible());
            QCOMPARE(disc->property("pointedNoteId").toInt(), -1);
            QCOMPARE(disc->property("hoverPad").toString(), QStringLiteral("B6"));
        }
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), chart);
    }

    void discHoverReflectsToolWithoutEditing()
    {
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 420}, {"height", 420},
            {"iconSkinRevision", "sd"}, {"outlineHasSensorLabels", true}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(420, 420);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto field = controller.playfield({420, 420}, 1);
        const auto key = [&](int lane) { return controller.targetCenter(field, lane, {}).toPoint(); };
        const auto revision = document.documentRevision();
        const auto sourceText = document.chartText();
        auto* ghost = findItem(disc.get(), "visualDiscGhost_6");
        auto* sensor = findItem(disc.get(), "visualHoveredSensor");
        QVERIFY(ghost && sensor);
        if (controller.defaultBreak()) controller.toggleModifier("b");
        if (controller.defaultEx()) controller.toggleModifier("x");
        QTest::mouseMove(window.get(), key(6));
        QTRY_VERIFY(ghost->isVisible());
        QTRY_COMPARE(ghost->property("status").toInt(), 1);
        QCOMPARE(ghost->property("source").toUrl().path(), "/tap_each");
        controller.setTool("hold");
        QTRY_COMPARE(ghost->property("source").toUrl().path(), "/hold_each");
        controller.setTool("slide");
        controller.toggleModifier("b");
        controller.toggleModifier("x");
        QTRY_COMPARE(ghost->property("source").toUrl().path(), "/star_break_ex");
        QTRY_COMPARE(ghost->property("status").toInt(), 1);
        controller.setBoxSelectionMode(true);
        QVERIFY(!ghost->isVisible());
        controller.setBoxSelectionMode(false);
        QTest::mouseMove(window.get(), key(1));
        QTRY_VERIFY(disc->property("hoverIcon").toString().isEmpty());
        controller.setTool("touch");
        const auto b6 = controller.targetCenter(field, 9, QStringLiteral("B6"));
        QTest::mouseMove(window.get(), b6.toPoint());
        QTRY_VERIFY(sensor->isVisible());
        QVERIFY(QLineF(sensor->mapToItem(disc.get(), sensor->boundingRect().center()), b6).length() < 1.0);
        QCOMPARE(disc->property("hoverPad").toString(), "B6");
        auto* touchGhost = findItem(disc.get(), "visualSensorGhost");
        auto* firework = findItem(disc.get(), "visualSensorFirework");
        QVERIFY(touchGhost && firework);
        QTRY_VERIFY(touchGhost->isVisible() && touchGhost->property("status").toInt() == 1);
        QCOMPARE(touchGhost->property("source").toUrl().path(), "/touch_each");
        controller.setTool("touch_hold");
        QTRY_COMPARE(touchGhost->property("source").toUrl().path(), "/touch_hold_each");
        QCOMPARE(touchGhost->property("source").toUrl().query(), "skin=sd");
        if (controller.defaultFirework()) controller.toggleModifier("f");
        QVERIFY(!firework->isVisible());
        controller.toggleModifier("f");
        QTRY_VERIFY(firework->isVisible());
        auto* code = findItem(sensor, "visualSensorCode");
        QVERIFY(code && code->width() > 0);
        const auto codeBox = code->mapRectToItem(sensor, code->boundingRect());
        QVERIFY(!firework->mapRectToItem(sensor, firework->boundingRect()).intersects(codeBox));
        controller.setBoxSelectionMode(true);
        QVERIFY(!sensor->isVisible() && !touchGhost->isVisible() && !firework->isVisible());
        controller.setBoxSelectionMode(false);
        controller.toggleModifier("f");
        workspace.setPlaybackReadOnly(true);
        QVERIFY(!disc->isVisible());
        QVERIFY(!sensor->isVisible());
        workspace.setPlaybackReadOnly(false);
        QTRY_VERIFY(disc->isVisible());
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), sourceText);
    }

    void discSelectionNeverPlacesNotes()
    {
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 440}, {"height", 440}});
        auto window = createWindow();
        QVERIFY(disc && window);
        window->resize(440, 440);
        disc->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto field = controller.playfield({440, 440}, 1);
        const auto key = [&](int lane) { return controller.targetCenter(field, lane, {}).toPoint(); };
        const auto sourceText = document.chartText();
        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        controller.setBoxSelectionMode(true);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, key(5));
        QCOMPARE(edits.count(), 0);
        QCOMPARE(document.chartText(), sourceText);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, key(3));
        QCOMPARE(controller.selectedNote(), 2);

        const auto a = key(1) - QPoint(10, 10);
        const auto b = key(2) + QPoint(10, 10);
        auto drag = [&](Qt::KeyboardModifiers mods, bool cancel) {
            QTest::mousePress(window.get(), Qt::LeftButton, mods, a);
            QTest::mouseMove(window.get(), b);
            if (cancel) QTest::keyClick(window.get(), Qt::Key_Escape);
            QTest::mouseRelease(window.get(), Qt::LeftButton, mods, b);
        };
        drag({}, true);
        QVERIFY(controller.boxNotes().isEmpty());
        QCOMPARE(controller.selectedNote(), 2);
        drag({}, false);
        QCOMPARE(controller.boxNotes(), QList<int>({0, 1}));
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, key(5));
        QVERIFY(controller.boxNotes().isEmpty());
        controller.setBoxSelectionMode(false);
        drag(Qt::ShiftModifier, false);
        QCOMPARE(controller.boxNotes(), QList<int>({0, 1}));
        QVERIFY(!controller.boxSelectionMode());
        QCOMPARE(edits.count(), 0);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), sourceText);
    }

    void escapeCancelsPointerEditOnEitherSurface()
    {
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)},
            {"pixelsPerSecond", 90}, {"width", 360}, {"height", 400}, {"ink", "white"},
            {"muted", "gray"}, {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        auto window = createWindow();
        QVERIFY(tracks && disc && window);
        window->resize(760, 400);
        tracks->setParentItem(window->contentItem());
        disc->setParentItem(window->contentItem());
        disc->setX(360);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto y = qRound(tracks->property("lockY").toDouble());
        const auto field = controller.playfield({400, 400}, 1);
        const auto key = [&](int i) { return disc->mapToScene(controller.targetCenter(field, i, {})).toPoint(); };
        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        const auto cancel = [&](QPoint from, QPoint to) {
            QTest::mousePress(window.get(), Qt::LeftButton, {}, from);
            QTest::mouseMove(window.get(), to);
            QTest::keyClick(window.get(), Qt::Key_Escape);
            QTest::mouseRelease(window.get(), Qt::LeftButton, {}, to);
        };
        cancel({laneX(tracks.get(), 1), y}, {laneX(tracks.get(), 6), y});
        QCOMPARE(edits.count(), 0);
        cancel(key(1), key(6));
        QCOMPARE(edits.count(), 0);
        controller.setTool("slide");
        cancel(key(5), key(8));
        QVERIFY(!controller.placementStartKey());
        QCOMPARE(edits.count(), 0);
        QCOMPARE(document.documentRevision(), revision);
    }

    void rightClickDuringPlacement_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<bool>("onDisc");
        QTest::newRow("hold over track note") << QStringLiteral("hold") << false;
        QTest::newRow("hold over disc note") << QStringLiteral("hold") << true;
        QTest::newRow("slide over track note") << QStringLiteral("slide") << false;
        QTest::newRow("slide over disc note") << QStringLiteral("slide") << true;
    }

    void rightClickDuringPlacement()
    {
        QFETCH(QString, tool);
        QFETCH(bool, onDisc);
        timeline::view::State timeline;
        auto tracks = surface("VisualChartTracks", {{"timeline", QVariant::fromValue(&timeline)},
            {"pixelsPerSecond", 120}, {"width", 360}, {"height", 400}, {"ink", "white"},
            {"muted", "gray"}, {"panelColor", "black"}, {"lineColor", "gray"}, {"accent", "cyan"}});
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        auto window = createWindow();
        QVERIFY(tracks && disc && window);
        window->resize(760, 400);
        tracks->setParentItem(window->contentItem());
        disc->setParentItem(window->contentItem());
        disc->setX(360);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto revision = document.documentRevision();
        const auto original = document.chartText();
        const int y = qRound(tracks->property("lockY").toReal());
        const auto field = controller.playfield({400, 400}, 1);
        const auto note = onDisc ? disc->mapToScene(controller.targetCenter(field, 1, {})).toPoint()
                                 : QPoint(laneX(tracks.get(), 1), y);
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        controller.setTool(tool);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, QPoint(laneX(tracks.get(), 5), y));
        QCOMPARE(controller.placementStartKey(), 5);
        QTest::mouseClick(window.get(), Qt::RightButton, {}, note);
        QCOMPARE(controller.placementStartKey(), 0);
        QCOMPARE(edits.size(), 0);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(document.chartText(), original);

        // With no pending gesture the same right click still deletes the note.
        QTest::mouseClick(window.get(), Qt::RightButton, {}, note);
        QTRY_COMPARE(edits.size(), 1);
        QTRY_VERIFY(controller.mapReady() && document.chartText() != original);
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), original);
    }

    void pasteHighlightsReadOnlyDestinations_data()
    {
        QTest::addColumn<QString>("sourceText");
        QTest::addColumn<bool>("blocked");
        QTest::newRow("second head lands on broken hold") << QString("(120){4}1,2,") << true;
        QTest::newRow("sustain crosses but writes only its head") << QString("(120){4}1h[2:1],") << false;
        QTest::newRow("empty gap between copied heads") << QString("(120){4}1,,2,") << false;
    }

    void pasteHighlightsReadOnlyDestinations()
    {
        QFETCH(QString, sourceText);
        QFETCH(bool, blocked);
        document.setChartText(sourceText);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == sourceText);
        controller.selectAllNotes();
        controller.copyBox(false);
        const QString original = "(120){4}4,3h[,5,,6,,";
        document.setChartText(original);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == original);
        controller.seekSlot(0);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 760}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1080, 760);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* button = findItem(area.get(), "visualConfirmPaste");
        QVERIFY(tracks && button);
        const auto rev = document.documentRevision();
        tracks->forceActiveFocus();
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending());
        if (blocked) {
            QTest::keyClick(window.get(), Qt::Key_Return);
            QCOMPARE(document.chartText(), original);
            QCOMPARE(document.documentRevision(), rev);
            QVERIFY(controller.pastePending());
            QVERIFY(!button->isEnabled());
            auto* warning = findItem(tracks, "visualPasteBlockedRow");
            QVERIFY(warning && warning->isVisible());
            QCOMPARE(controller.pasteInfo()["blockedSecond"].toDouble(), 1.75);
            QTest::keyClick(window.get(), Qt::Key_Up);
            QTest::keyClick(window.get(), Qt::Key_Up);
            QVERIFY(!warning->isVisible());
        }
        QVERIFY(button->isEnabled() && !controller.pasteInfo().contains("blockedSecond"));
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_VERIFY(!controller.pastePending() && controller.mapReady());
        QCOMPARE(document.documentRevision(), rev + 1);
        QVERIFY(document.chartText().contains(",3h[,"));
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
    }

    void pasteButtonsReturnToExactOffGridBeat()
    {
        const QString chart = "(120){16}1,2,,3,,,,,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1100}, {"height", 720}, {"subdivision", 4}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1100, 720);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        const auto rev = document.documentRevision();
        controller.selectBox(controller.mapEpoch(), {0});
        controller.copyBox(false);
        controller.selectBox(controller.mapEpoch(), {});
        controller.seekSlot(1);
        QCOMPARE(controller.playheadSecond(), 1.375);
        tracks->forceActiveFocus();
        const auto at = [&]() { return controller.pasteInfo()["second"].toDouble(); };
        auto* notice = findItem(area.get(), "visualPlacementNotice");
        QVERIFY(notice);
        auto press = [&](const QString& name) {
            auto* button = findItem(area.get(), name);
            QVERIFY(button && button->isEnabled() && button->isVisible());
            QTRY_VERIFY(button->width() > 0 && button->height() > 0
                        && notice->boundingRect().contains(button->mapRectToItem(notice, button->boundingRect())));
            QTest::mouseClick(window.get(), Qt::LeftButton, {}, button->mapToScene(button->boundingRect().center()).toPoint());
        };
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending());
        QCOMPARE(at(), 1.375);
        // Returning to the red line must keep the captured clip and exact slot.
        QGuiApplication::clipboard()->setText("The clipboard has changed");
        press("visualPasteLater");
        const auto later = at();
        QVERIFY(later > 1.375 && tracks->hasActiveFocus());
        press("visualPasteEarlier");
        QVERIFY(at() < later);
        tracks->setProperty("pannedSecond", 12.);
        press("visualAlignPaste");
        QCOMPARE(at(), 1.375);
        QCOMPARE(tracks->property("anchor").toDouble(), 1.375);
        QCOMPARE(controller.playheadSecond(), 1.375);
        QCOMPARE(document.documentRevision(), rev);
        press("visualConfirmPaste");
        QTRY_VERIFY(!controller.pastePending() && controller.mapReady());
        QVERIFY(tracks->hasActiveFocus());
        QCOMPARE(document.documentRevision(), rev + 1);
        const auto& slotsAfter = analysis.parsedSnapshot().editMap.beatSlots;
        QVERIFY(slotsAfter.size() > 1);
        QCOMPARE(slotsAfter.at(1).noteCount, 2);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), chart);
    }

    void pasteOverlapUsesExactHeads_data()
    {
        QTest::addColumn<QString>("chart");
        QTest::addColumn<QByteArray>("clip");
        QTest::addColumn<int>("overlaps");
        QTest::addColumn<QString>("firstPad");
        QTest::newRow("shared-head") << QString("(120){4}1-3[4:1]*-5[4:1],")
            << QByteArray(R"([["0","1","1-3[4:1]*-5[4:1]"]])") << 1 << QString{};
        QTest::newRow("separate-targets") << QString("(120){4}1/A2/C,")
            << QByteArray(R"([["0","1","A1/2/B1"]])") << 0 << QString{};
        QTest::newRow("center-alias") << QString("(120){4}C1,")
            << QByteArray(R"([["0","1","C2h[4:1]"]])") << 1 << QString("C");
        QTest::newRow("cross-tempo") << QString("(120){12}A4,2,(180)34,")
            << QByteArray(R"([["0","1","A4f"],["1","12","1"],["1","6","3/4h[4:1]"]])") << 3 << QString("A4");
        QTest::newRow("near-but-not-equal") << QString("(120){4}1,2,")
            << QByteArray(R"([["0","1","5"],["250000001","1000000000","2"]])") << 0 << QString{};
    }

    void pasteOverlapUsesExactHeads()
    {
        QFETCH(QString, chart);
        QFETCH(QByteArray, clip);
        QFETCH(int, overlaps);
        QFETCH(QString, firstPad);
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=" + chart, {}, 5).accepted);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        auto* data = new QMimeData;
        data->setData("application/x-miacode-chart-selection", clip);
        QGuiApplication::clipboard()->setMimeData(data);
        controller.pasteBox();
        QVERIFY(controller.pastePending());
        QCOMPARE(controller.pasteInfo()["overlapCount"].toInt(), overlaps);
        QCOMPARE(controller.pasteInfo()["overlapPad"].toString(), firstPad);
        QVERIFY(!controller.pasteInfo().contains("blockedSecond"));
        controller.cancelPlacement();
        QCOMPARE(document.chartText(), chart);
        QVERIFY(!source->canUndo());
    }

    void menuUndoCancelsPreviewBeforeRevertingAnEdit()
    {
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
                                                     {"width", 1040}, {"height", 680}});
        QVERIFY(area);
        const auto original = document.chartText();
        controller.pressSlot(0, -1, 6);
        controller.release(6);
        QTRY_VERIFY(controller.mapReady() && document.chartText() != original);
        const auto edited = document.chartText();
        const auto revision = document.documentRevision();
        controller.selectAllNotes();
        controller.copyBox(false);
        controller.pasteBox();
        QVERIFY(controller.pastePending());
        QVERIFY(area->property("undoCancelsGesture").toBool());
        QSignalSpy history(&controller, &VisualChartEditorController::historyRequested);
        QVERIFY(QMetaObject::invokeMethod(area.get(), "undo"));
        QVERIFY(!controller.pastePending());
        QVERIFY(!area->property("undoCancelsGesture").toBool());

        controller.setTool("hold");
        controller.pressSlot(0, -1, 4);
        controller.parkHoldStart();
        QCOMPARE(controller.placementStartKey(), 4);
        QVERIFY(QMetaObject::invokeMethod(area.get(), "undo"));
        QCOMPARE(controller.placementStartKey(), 0);
        controller.setTool("slide");
        controller.beginSlideStroke(4, -1);
        QCOMPARE(controller.slideStrokeStart(), 4);
        QVERIFY(QMetaObject::invokeMethod(area.get(), "undo"));
        QCOMPARE(controller.slideStrokeStart(), 0);
        QCOMPARE(history.count(), 0);
        QCOMPARE(document.chartText(), edited);
        QCOMPARE(document.documentRevision(), revision);
        QVERIFY(source->canUndo());
        QVERIFY(QMetaObject::invokeMethod(area.get(), "undo"));
        QCOMPARE(history.count(), 1);
        QCOMPARE(document.chartText(), original);
    }

    void keyboardPasteDoesNotEditUntilConfirmed()
    {
        const QString original = "(120){4}1,2,3,4,";
        QVERIFY(workspace.openSource("&first=1.25\n&inote_5=" + original, {}, 5).accepted);
        QTRY_VERIFY(controller.mapReady() && controller.notes().size() == 1);
        controller.selectBox(controller.mapEpoch(), {0});
        controller.copyBox(false);
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
                                                     {"width", 1040}, {"height", 680}});
        auto window = createWindow();
        QVERIFY(area && window);
        area->setParentItem(window->contentItem());
        window->resize(1040, 680);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* tracks = findItem(area.get(), "visualChartTracks");
        auto* notice = findItem(area.get(), "visualPlacementNotice");
        auto* cancel = findItem(area.get(), "visualCancelPlacement");
        QVERIFY(tracks && notice && cancel);
        tracks->forceActiveFocus();
        QSignalSpy history(&controller, &VisualChartEditorController::historyRequested);
        const auto revision = document.documentRevision();
        QSignalSpy edits(&controller, &VisualChartEditorController::transactionRequested);
        auto target = [&]() { return controller.pasteRows().value(0).toMap().value("second").toDouble(); };
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending());
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QVERIFY(!controller.pastePending());
        QCOMPARE(history.count(), 0);
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(controller.pastePending() && notice->isVisible());
        auto* warning = findItem(area.get(), "visualPasteOverlapWarning");
        QVERIFY(warning && warning->isVisible());
        QCOMPARE(controller.pasteInfo()["overlapCount"].toInt(), 1);
        QCOMPARE(controller.pasteInfo()["overlapKey"].toInt(), 1);
        QTRY_VERIFY(findItem(tracks, "visualPasteOverlap_0"));
        QTest::keyClick(window.get(), Qt::Key_Up);
        QVERIFY(!warning->isVisible());
        QVERIFY(!controller.pasteInfo().contains("overlapCount"));
        QTest::keyClick(window.get(), Qt::Key_Up);
        QCOMPARE(target(), 2.25);
        QTest::keyClick(window.get(), Qt::Key_Down);
        QCOMPARE(target(), 1.75);
        QCOMPARE(controller.playheadSecond(), 1.25);
        QTest::keyClick(window.get(), Qt::Key_Delete);
        QTest::keySequence(window.get(), QKeySequence::Cut);
        QCOMPARE(target(), 1.75);
        QCOMPARE(document.documentRevision(), revision);
        QCOMPARE(edits.size(), 0);
        // A hidden button can retain its implicit size before the notice has
        // been laid out. Wait for its visible hit area, not a fixed delay.
        QTRY_VERIFY(cancel->isVisible() && cancel->width() > 0 && cancel->height() > 0
                    && notice->boundingRect().contains(cancel->mapRectToItem(notice, cancel->boundingRect())));
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, cancel->mapToScene(cancel->boundingRect().center()).toPoint());
        QTRY_VERIFY(!controller.pastePending() && !notice->isVisible());
        QCOMPARE(controller.boxNotes(), QList<int>{0});
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTRY_VERIFY(controller.boxNotes().isEmpty());
        QVERIFY(!document.dirty());
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTest::keyClick(window.get(), Qt::Key_Up);
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_VERIFY(!controller.pastePending() && controller.mapReady());
        QCOMPARE(edits.size(), 1);
        QCOMPARE(document.documentRevision(), revision + 1);
        QVERIFY(document.chartText() != original);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        QTRY_VERIFY(controller.mapReady());
        QTest::keySequence(window.get(), QKeySequence::Paste);
        QTRY_VERIFY(warning->isVisible());
        QTest::keyClick(window.get(), Qt::Key_Return);
        QTRY_COMPARE(document.chartText(), QString("(120){4}1/1,2,3,4,"));
        QCOMPARE(edits.size(), 2);
        QTest::keySequence(window.get(), QKeySequence::Undo);
        QTRY_COMPARE(document.chartText(), original);
        QVERIFY(!source->canUndo());
    }

    void inspectorReusesControlsWithoutStaleState()
    {
        const QString chart = "(120){4}1-5[4:1],2bx,Cf,4^5[4:1],,";
        document.setChartText(chart);
        QTRY_VERIFY(controller.mapReady() && analysis.parsedSnapshot().editMap.source == chart);
        const auto revision = document.documentRevision();
        timeline::view::State timeline;
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
            {"width", 1080}, {"height", 740}});
        auto window = createWindow();
        QVERIFY(area && window);
        window->resize(1080, 740);
        area->setParentItem(window->contentItem());
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        const auto select = [&](int id, int key) {
            controller.pressSlot(id, id, key);
            controller.release(0);
            QCOMPARE(controller.selectedNote(), id);
        };
        const auto button = [&](QString code) { return findItem(area.get(), "visualModifier_" + code); };
        select(0, 1);
        QTRY_VERIFY(findItem(area.get(), "visualSlideShape_w"));
        QPointer<QQuickItem> wifi = findItem(area.get(), "visualSlideShape_w");
        QPointer<QQuickItem> end = findItem(area.get(), "visualLaneNode_1");
        QPointer<QQuickItem> breakButton = button("b");
        auto* firework = button("f");
        auto* pathBreak = button("trackBreak");
        QVERIFY(wifi && end && breakButton && pathBreak && firework);
        for (int pass = 0; pass < 3; ++pass) {
            QVERIFY(wifi && wifi->isVisible() && wifi->isEnabled() && !wifi->property("selected").toBool());
            QCOMPARE(wifi.data(), findItem(area.get(), "visualSlideShape_w"));
            QVERIFY(end && end->isVisible() && end->property("lane").toInt() == 5);
            QVERIFY(pathBreak->isVisible() && !firework->isVisible());
            QVERIFY(!breakButton->property("checked").toBool());
            select(1, 2);
            QVERIFY(breakButton && breakButton->isVisible() && breakButton->property("checked").toBool());
            QVERIFY(!pathBreak->isVisible() && !firework->isVisible());
            QVERIFY(wifi && !wifi->isVisible() && !wifi->isEnabled());
            QVERIFY(end && !end->isVisible() && area->property("slideShapePreview").toString().isEmpty());
            select(2, 9);
            QVERIFY(firework->isVisible() && firework->property("checked").toBool());
            QVERIFY(!breakButton->isVisible() && !pathBreak->isVisible());
            select(3, 4);
            QVERIFY(!findItem(area.get(), "visualSlideShape_w"));
            QVERIFY(!findItem(area.get(), "visualSlideShape_-"));
            auto* arc = findItem(area.get(), "visualSlideShape_^");
            QVERIFY(arc && arc->isVisible() && arc->property("selected").toBool());
            controller.selectBox(controller.mapEpoch(), {});
            QVERIFY(end && !end->isVisible());
            select(0, 1);
        }
        QCOMPARE(document.chartText(), chart);
        QCOMPARE(document.documentRevision(), revision);
    }

    void shapeAuditionAndSensorLabels()
    {
        const QString chart = "(120){4}1-5[4:1],2,";
        document.setChartText(chart);
        QTRY_COMPARE(controller.notes().size(), 1);
        // Exercise the widest clipboard row even when this case runs alone.
        controller.selectBox(controller.mapEpoch(), {0});
        controller.copyBox(false);
        QVERIFY(controller.canPaste());
        controller.press(0, 1);
        controller.release(1);
        QCOMPARE(controller.selectedNote(), 0);
        const auto revision = document.documentRevision();
        timeline::view::State timeline;
        auto window = createWindow();
        QVERIFY(window);
        window->resize(1180, 820);
        auto area = surface("VisualChartWorkspace", {{"timeline", QVariant::fromValue(&timeline)},
                                                     {"width", 1180}, {"height", 820}});
        QVERIFY(area);
        area->setParentItem(window->contentItem());
        auto* host = area->property("previewHost").value<QQuickItem*>();
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}, {"width", 400}, {"height", 400}});
        QVERIFY(host && disc);
        disc->setParentItem(host);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        auto* curve = findItem(area.get(), "visualSlideShape_pp");
        auto* preview = findItem(disc.get(), "visualSlidePreview");
        QVERIFY(curve && preview);
        const auto buttonCenter = [&] { return curve->mapToScene(curve->boundingRect().center()).toPoint(); };
        QTest::mouseMove(window.get(), {20, 20});
        const auto hoverCurve = [&] {
            QTest::mouseMove(window.get(), buttonCenter());
            return curve->property("hovered").toBool();
        };
        QTRY_VERIFY(hoverCurve());
        auto* tools = findItem(area.get(), "visualToolsPane");
        QVERIFY(tools);
        QVERIFY(curve->mapRectToItem(tools, curve->boundingRect()).right() <= tools->width());
        QTRY_COMPARE(area->property("slideShapePreview").toString(), QString("pp"));
        disc->setProperty("slideShapePreview", area->property("slideShapePreview"));
        QTRY_VERIFY(preview->property("candidate").toList().size() > 0);
        QTest::mouseMove(window.get(), {20, 20});
        QTRY_VERIFY(area->property("slideShapePreview").toString().isEmpty());
        disc->setProperty("slideShapePreview", QString());
        QCOMPARE(controller.selectedNote(), 0);
        QCOMPARE(document.chartText(), chart);
        QCOMPARE(document.documentRevision(), revision);
        QTest::mouseClick(window.get(), Qt::LeftButton, {}, buttonCenter());
        QTRY_COMPARE(document.chartText(), QString("(120){4}1pp5[4:1],2,"));
        controller.requestHistory(false);
        QTRY_COMPARE(document.chartText(), chart);

        controller.setTool("touch");
        QTRY_VERIFY(findItem(disc.get(), "visualPadLabel_A3"));
        auto* mask = findItem(disc.get(), "visualSensorLabelMask");
        QVERIFY(mask && !mask->isVisible());
        disc->setProperty("labelMaskSource", QUrl::fromLocalFile(
            QStringLiteral(MIACODE_SOURCE_ROOT "/assets/background/region_labels_overlay_transparent_v3.png")));
        disc->setProperty("outlineHasSensorLabels", true);
        QTRY_VERIFY(!findItem(disc.get(), "visualPadLabel_A3") && mask->isVisible());
        QTRY_VERIFY(mask->opacity() > 0.50);
        disc->setWidth(366);
        disc->setProperty("layoutScale", 0.85);
        QTRY_COMPARE(mask->mapRectToItem(disc.get(), mask->boundingRect()), controller.playfield({366, 400}, 0.85));
        controller.setTool("tap");
        QTRY_VERIFY(mask->opacity() < 0.25);
        controller.setTool("touch");
        disc->setProperty("outlineHasSensorLabels", false);
        QTRY_VERIFY(!mask->isVisible() && findItem(disc.get(), "visualPadLabel_A3"));
    }

    void multilingualAndScaleMatrixLayout()
    {
        static bool fontsLoaded = false;
        QString cjkFamily;
        if (!fontsLoaded) {
            fontsLoaded = true;
            for (const QString& path : {
                     QStringLiteral("C:/Windows/Fonts/YuGothM.ttc"),
                     QStringLiteral("C:/Windows/Fonts/msyh.ttc"),
                     QStringLiteral(MIACODE_SOURCE_ROOT "/assets/fonts/MapleMonoNormalNL-CN-Regular.ttf")}) {
                if (QFile::exists(path)) {
                    const int id = QFontDatabase::addApplicationFont(path);
                    if (id >= 0 && cjkFamily.isEmpty()) {
                        const QStringList fams = QFontDatabase::applicationFontFamilies(id);
                        if (!fams.isEmpty()) cjkFamily = fams.first();
                    }
                }
            }
        }

        QVERIFY(workspace.openSource(
            "&title=MatrixCheck\n&first=0.5\n"
            "&inote_5=(136){8}1b-5-3[8:2]*>7[8:2]/Cf/B2,2h[8:2]/6x,3/7,4b/E6h[8:2],5^8[8:1],6,7/A7f,(180){16}8,1,2,3,4,\nE\n",
            {}, 5).accepted);
        timeline::model::Model parser;
        QVERIFY(parser.rebuildFromText(document.chartText(), 0.5));
        timeline::view::State bridge;
        bridge.setTimelineData(parser.snapshot());

        controller.setEnabled(false);
        controller.setPlayhead(0.5);
        controller.setEnabled(true);
        QTRY_VERIFY(controller.mapReady());

        QQmlComponent prefComp(&engine);
        prefComp.setData(
            "import QtQuick\nimport MiaCode.UI\nQtObject {\n"
            "    property bool darkTheme: true\n"
            "    property string activeThemeToken: 'dark'\n"
            "    property string uiFontFamily: ''\n"
            "    property int fontSize: 13\n"
            "    property int uiScalePercent: 100\n"
            "    property bool blurMaterialsEnabled: true\n"
            "    property bool animationsEnabled: false\n"
            "    property int editorBlockSpacing: 0\n"
            "    property font codeFont: Qt.font({family: 'monospace', pixelSize: 13})\n"
            "    Component.onCompleted: Theme.preferences = this\n"
            "}\n", {});
        std::unique_ptr<QObject> prefs(prefComp.create());
        QVERIFY2(prefs, qPrintable(prefComp.errorString()));
        if (!cjkFamily.isEmpty()) prefs->setProperty("uiFontFamily", cjkFamily);
        const auto resetPrefs = qScopeGuard([&] {
            QQmlComponent clearComp(&engine);
            clearComp.setData("import QtQuick\nimport MiaCode.UI\nQtObject { Component.onCompleted: Theme.preferences = null }", {});
            std::unique_ptr<QObject>(clearComp.create());
        });

        auto window = createWindow();
        QVERIFY(window);
        const int dpiTag = qRound(window->devicePixelRatio() * 100.0);
        window->resize(1280, 800);

        QQmlComponent hostComp(&engine);
        hostComp.setData(
            "import QtQuick\nimport MiaCode.UI\nUiScaleSurface {\n"
            "    anchors.fill: parent\n"
            "}\n", {});
        std::unique_ptr<QQuickItem> scaleHost(qobject_cast<QQuickItem*>(hostComp.create()));
        QVERIFY2(scaleHost, qPrintable(hostComp.errorString()));
        scaleHost->setParentItem(window->contentItem());

        auto area = surface("VisualChartWorkspace", {
            {"timeline", QVariant::fromValue(&bridge)},
            {"subdivision", 8}
        });
        QVERIFY(area);
        area->setParentItem(scaleHost.get());

        auto* previewHost = area->property("previewHost").value<QQuickItem*>();
        QVERIFY(previewHost);
        auto disc = surface("VisualChartOverlay", {{"layoutScale", 1.0}});
        QVERIFY(disc);
        disc->setParentItem(previewHost);

        auto syncSizes = [&] {
            const double s = prefs->property("uiScalePercent").toInt() / 100.0;
            area->setWidth(window->width() / s);
            area->setHeight(window->height() / s);
            const qreal side = std::max(180.0, std::min(previewHost->width(), previewHost->height()) - 16.0);
            disc->setWidth(side);
            disc->setHeight(side);
            disc->setX((previewHost->width() - side) * 0.5);
            disc->setY((previewHost->height() - side) * 0.5);
        };
        syncSizes();
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));

        // Select the multi-branch chained slide so the densest inspector state is active,
        // and seed clipboard so box copy/cut/paste/delete strip is also visible.
        auto* mime = new QMimeData;
        mime->setData("application/x-miacode-chart-selection", R"([["0","1","1"]])");
        QGuiApplication::clipboard()->setMimeData(mime);
        controller.press(0, 1);
        controller.release(1);
        QCOMPARE(controller.selectedNote(), 0);

        const QString captureDir = qEnvironmentVariable("MIACODE_CAPTURE_MATRIX_DIR");
        const QString buildRoot = QDir(QCoreApplication::applicationDirPath() + QStringLiteral("/..")).absolutePath();
        const QStringList locales{QStringLiteral("zh_CN"), QStringLiteral("en_US"), QStringLiteral("ja_JP")};

        auto collectTruncatedTexts = [](QQuickItem* rootItem, QStringList& report) {
            auto walk = [&](auto& self, QQuickItem* item) -> void {
                if (!item || !item->isVisible() || item->width() <= 0 || item->height() <= 0) return;
                if (item->inherits("QQuickText")) {
                    const bool trunc = item->property("truncated").toBool();
                    const QString txt = item->property("text").toString();
                    if (trunc && !txt.isEmpty()) {
                        QString owner = item->objectName();
                        for (auto* p = item->parentItem(); p && owner.isEmpty(); p = p->parentItem())
                            owner = p->objectName();
                        report.append(QStringLiteral("%1('%2' w=%3 imp=%4)")
                                          .arg(owner.isEmpty() ? QStringLiteral("<anon>") : owner, txt)
                                          .arg(item->width(), 0, 'f', 1)
                                          .arg(item->implicitWidth(), 0, 'f', 1));
                    }
                }
                for (auto* ch : item->childItems()) self(self, ch);
            };
            walk(walk, rootItem);
        };

        auto* toolsPane = findItem(area.get(), "visualToolsPane");
        auto* tracksPane = findItem(area.get(), "visualTracksPane");
        QVERIFY(toolsPane && tracksPane);

        QStringList allTruncations;
        for (const QString& locale : locales) {
            QTranslator translator;
            const QString qmPath = buildRoot + QLatin1Char('/') + locale + QStringLiteral(".qm");
            QVERIFY2(translator.load(qmPath), qPrintable(qmPath));
            QCoreApplication::installTranslator(&translator);
            const auto removeTr = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
            engine.retranslate();

            // Check standard 1280x800 logical layout at current OS DPI (100% / 150% / 200%)
            prefs->setProperty("uiScalePercent", 100);
            window->resize(1280, 800);
            syncSizes();
            QCoreApplication::processEvents();
            QTest::qWait(30);
            syncSizes();
            QCoreApplication::processEvents();

            QStringList truncatedAtStandard;
            collectTruncatedTexts(toolsPane, truncatedAtStandard);
            collectTruncatedTexts(tracksPane, truncatedAtStandard);
            if (!truncatedAtStandard.isEmpty()) {
                allTruncations.append(QStringLiteral("[%1 @ %2% DPI] %3")
                                          .arg(locale).arg(dpiTag).arg(truncatedAtStandard.join(", ")));
            }

            if (!captureDir.isEmpty()) {
                QDir().mkpath(captureDir);
                const QImage shot = window->grabWindow();
                QVERIFY(!shot.isNull());
                const QString outPath = QStringLiteral("%1/matrix-%2-dpi%3.png")
                                            .arg(captureDir, locale)
                                            .arg(dpiTag);
                QVERIFY2(shot.save(outPath), qPrintable(outPath));
            }

            // At 1280x800 the workbench leaves 717 logical pixels for the
            // workspace after window chrome. A selected two-branch Slide,
            // clipboard actions and the final BPM controls must all fit.
            auto* apply = findItem(area.get(), "visualApplyBpm");
            auto* scroll = findItem(area.get(), "visualInspectorScroll");
            QVERIFY(apply && scroll);
            for (const QSize available : {QSize(1280, 717), QSize(1366, 685)}) {
                window->resize(available);
                syncSizes();
                QTest::qWait(32);
                syncSizes();
                const auto last = apply->mapToItem(scroll, QPointF(0, apply->height()));
                QVERIFY2(last.y() <= scroll->height() + 1,
                         qPrintable(QStringLiteral("%1: bottom %2, viewport %3 at %4")
                             .arg(locale).arg(last.y()).arg(scroll->height()).arg(available.width())));
                QVERIFY(scroll->property("contentHeight").toReal() <= scroll->height() + 1);
                QStringList clipped;
                collectTruncatedTexts(toolsPane, clipped);
                QVERIFY2(clipped.isEmpty(), qPrintable(clipped.join(", ")));
            }

            // Also verify minimum-width narrow inspector (toolsPane squeezed to minimumWidth)
            const qreal origSplitWidth = window->width();
            window->resize(980, 720);
            syncSizes();
            QCoreApplication::processEvents();
            QTest::qWait(20);
            syncSizes();
            QCoreApplication::processEvents();

            QStringList truncatedAtNarrow;
            collectTruncatedTexts(toolsPane, truncatedAtNarrow);
            if (!truncatedAtNarrow.isEmpty()) {
                allTruncations.append(QStringLiteral("[%1 @ narrow 980x720] %2")
                                          .arg(locale, truncatedAtNarrow.join(", ")));
            }

            if (!captureDir.isEmpty() && dpiTag == 100 && locale != QLatin1String("zh_CN")) {
                const QImage narrowShot = window->grabWindow();
                const QString narrowPath = QStringLiteral("%1/matrix-narrow-%2.png").arg(captureDir, locale);
                QVERIFY2(narrowShot.save(narrowPath), qPrintable(narrowPath));
            }
            // In a short, magnified window every split pane, including the
            // preview's right edge and the bottom code drawer, must still fit.
            prefs->setProperty("uiScalePercent", 150);
            window->resize(1024, 700);
            auto* codeHost = findItem(area.get(), "visualCodeHost");
            QVERIFY(codeHost);
            for (const bool open : {false, true}) {
                area->setProperty("codeOpen", open);
                syncSizes();
                QTest::qWait(30);
                syncSizes();
                const auto panelRect = [](QQuickItem* panel) {
                    return panel->mapRectToScene(panel->boundingRect());
                };
                const auto previewBounds = panelRect(previewHost);
                QVERIFY2(previewBounds.right() <= window->width() + 1, qPrintable(locale));
                QVERIFY(previewBounds.width() > 200);
                QVERIFY(panelRect(tracksPane).right() <= panelRect(toolsPane).left() + 0.5);
                QVERIFY(panelRect(toolsPane).right() <= previewBounds.left() + 0.5);
                if (open) {
                    QVERIFY(previewBounds.bottom() <= panelRect(codeHost).top() + 0.5);
                    QVERIFY(panelRect(codeHost).bottom() <= window->height() + 1);
                }
                QStringList compact;
                collectTruncatedTexts(tracksPane, compact);
                collectTruncatedTexts(toolsPane, compact);
                if (!compact.isEmpty()) {
                    allTruncations.append(QStringLiteral("[%1 @ 1024x700 150%] %2").arg(locale, compact.join(", ")));
                }
            }
            area->setProperty("codeOpen", false);
            window->resize(int(origSplitWidth), 800);
        }
        QVERIFY2(allTruncations.isEmpty(), qPrintable(allTruncations.join(QLatin1Char('\n'))));

        // Workbench zoom is independent of the screen DPR. The red line drawn
        // in the canvas must still pass through the note hit plane at any scale.
        auto* tracks = findItem(area.get(), "visualChartTracks");
        QVERIFY(tracks);
        for (int scale : {125, 150, 100}) {
            prefs->setProperty("uiScalePercent", scale);
            window->resize(1280, 800);
            syncSizes();
            QTRY_VERIFY(qAbs(area->width() * scale / 100.0 - window->width()) < 1.0);
            auto aligned = [&] {
                const QImage image = window->grabWindow();
                if (image.isNull() || tracks->width() < 160) return false;
                const auto point = tracks->mapToScene({qreal(laneX(tracks, 5)), tracks->property("lockY").toReal() + 1.0});
                const auto x = qRound(point.x() * image.width() / window->width());
                const auto y = qRound(point.y() * image.height() / window->height());
                for (int delta = -2; delta <= 2; ++delta) {
                    if (!image.valid(x, y + delta)) continue;
                    const QColor c = image.pixelColor(x, y + delta);
                    if (c.red() > 180 && c.red() - c.green() > 90) return true;
                }
                return false;
            };
            QTRY_VERIFY2(aligned(), qPrintable(QString("Red line misses logical playhead at %1% scale").arg(scale)));
        }
    }
};

QTEST_MAIN(VisualChartWorkspaceSpec)
#include "VisualChartWorkspaceSpec.moc"
