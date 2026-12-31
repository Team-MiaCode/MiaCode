#include "app/services/AnalysisService.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QThreadPool>
#include <QTimer>

#include <memory>

namespace {

using namespace miacode;

const QString kSong = QStringLiteral("&title=Test\n&inote_5=(120){4}1,\nE");
const QString kSecond = QStringLiteral("(120){4}2,\nE");
const QString kThird = QStringLiteral("(120){4}3,4,\nE");

bool drainParses()
{
    // First the old worker, then the selected replacement. No wall-clock
    // assumption about which parse finished before the nested edit.
    for (int i = 0; i < 3; ++i) {
        if (!QThreadPool::globalInstance()->waitForDone(10000)) return false;
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
    return true;
}

bool nestedEditKeepsNewestRequest()
{
    ChartWorkspace workspace;
    AnalysisService service(workspace);
    service.setDiagnosticsDeferred(true);
    if (!workspace.openSource(kSong).accepted) return false;
    bool changedAgain = false;
    QObject::connect(&service, &AnalysisService::snapshotChanged, &service, [&](int, quint64) {
        if (!changedAgain) {
            changedAgain = true;
            workspace.replaceActiveDifficultyChart(kThird);
        }
    });
    if (!workspace.replaceActiveDifficultyChart(kSecond).accepted || !drainParses()) return false;
    const auto& parsed = service.parsedSnapshot();
    return changedAgain && parsed.available && parsed.revision == workspace.snapshot().revision
        && parsed.chartText == kThird && parsed.difficultyId == 5;
}

bool completionCannotAnnounceNextEdit()
{
    ChartWorkspace workspace;
    AnalysisService service(workspace);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    bool edited = false;
    bool wrongRevision = false;
    int ready = 0;
    QObject::connect(&service, &AnalysisService::snapshotChanged, &service, [&](int, quint64) {
        if (!edited && service.snapshot().available) {
            edited = true;
            workspace.replaceActiveDifficultyChart(kThird);
        }
    });
    QObject::connect(&service, &AnalysisService::analysisReady, &loop, [&](int id, quint64 revision) {
        ++ready;
        if (!service.snapshot().available || service.snapshot().pending || id != 5
            || revision != workspace.snapshot().revision || service.parsedSnapshot().chartText != kThird)
            wrongRevision = true;
        loop.quit();
    });
    if (!workspace.openSource(kSong).accepted) return false;
    timeout.start(10000);
    loop.exec();
    return edited && !wrongRevision && ready == 1 && timeout.isActive();
}

bool destroyDuringPublication()
{
    ChartWorkspace workspace;
    auto service = std::make_unique<AnalysisService>(workspace);
    QObject::connect(service.get(), &AnalysisService::parseReady, &workspace,
                     [&](int, quint64) { service.reset(); });
    if (!workspace.openSource(kSong).accepted || !drainParses() || service) return false;
    for (int i = 0; i < 32; ++i) {
        auto pending = std::make_unique<AnalysisService>(workspace);
        pending.reset();
    }
    return drainParses();
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (!nestedEditKeepsNewestRequest()) return 1;
    if (!completionCannotAnnounceNextEdit()) return 2;
    if (!destroyDuringPublication()) return 3;
    return 0;
}
