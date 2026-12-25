#include "app/ui/drop/ChartDropBridge.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QGuiApplication>
#include <QMimeData>
#include <QTemporaryDir>
#include <QUrl>

#include <memory>

using namespace miacode::ui;

int main(int argc, char** argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QObject window;
    QTemporaryDir directory;
    QFile chart(directory.filePath(QStringLiteral("maidata.txt")));
    if (!directory.isValid() || !chart.open(QIODevice::WriteOnly)) return 10;
    chart.close();
    QMimeData data;
    data.setUrls({QUrl::fromLocalFile(chart.fileName())});
    ChartDropBridge::Completion finish;
    ChartDropResult result;
    int completed = 0;
    int notified = 0;
    std::unique_ptr<ChartDropBridge> bridge;
    bool closeOnCompletion = false;
    auto drop = [&] {
        QDropEvent e({}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&window, &e);
        return e.isAccepted() && bridge->busy() && finish;
    };
    auto setup = [&] {
        finish = {};
        bridge = std::make_unique<ChartDropBridge>(
            window, [] {},
            [&](const QStringList&, quint64 id, quint64 generation, ChartDropBridge::Completion callback) {
                result = {id, generation, true, true, false, 1, 0, {}};
                finish = std::move(callback);
            },
            [&](const ChartDropResult&) {
                ++completed;
                if (closeOnCompletion) bridge.reset();
            });
        QObject::connect(bridge.get(), &ChartDropBridge::dropCompleted, &window, [&] { ++notified; });
    };

    setup();
    if (!drop()) return 1;
    const auto stale = finish;
    finish(result);
    if (bridge->busy() || completed != 1 || notified != 1) return 2;
    if (!drop()) return 3;
    stale(result);
    if (!bridge->busy() || completed != 1) return 4;
    bridge->release();
    finish(result);
    if (bridge->busy() || completed != 1 || notified != 1) return 5;

    setup();
    if (!drop()) return 6;
    bridge.reset();
    finish(result);
    if (completed != 1 || notified != 1) return 7;

    setup();
    if (!drop()) return 8;
    closeOnCompletion = true;
    finish(result);
    if (bridge || completed != 2 || notified != 1) return 9;

    setup();
    if (!drop()) return 11;
    QObject::connect(bridge.get(), &ChartDropBridge::busyChanged, &window, [&] { bridge.reset(); });
    bridge->release();
    finish(result);
    if (bridge || completed != 2 || notified != 1) return 12;

    setup();
    if (!drop()) return 13;
    QDragEnterEvent enter(QPoint(), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &enter);
    if (!bridge->dragActive()) return 14;
    QObject::connect(bridge.get(), &ChartDropBridge::dragActiveChanged, &window, [&] { bridge.reset(); });
    QDropEvent duplicate({}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &duplicate);
    finish(result);
    if (bridge || duplicate.isAccepted() || completed != 2 || notified != 1) return 15;
    return 0;
}
