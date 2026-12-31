#include "audio/AudioService.h"
#include "audio/AudioSettings.h"
#include "common/DebugLog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTextStream>

#include <chrono>
#include <thread>

namespace {

using miacode::audio::NonGuiBarrierWaitStatus;

struct BarrierWaitSummary {
    NonGuiBarrierWaitStatus ready = NonGuiBarrierWaitStatus::Timeout;
    NonGuiBarrierWaitStatus reload = NonGuiBarrierWaitStatus::Timeout;
    NonGuiBarrierWaitStatus start = NonGuiBarrierWaitStatus::Timeout;

    bool allSucceeded() const {
        return ready == NonGuiBarrierWaitStatus::Ready && reload == NonGuiBarrierWaitStatus::Completed
            && start == NonGuiBarrierWaitStatus::Completed;
    }
};

AudioSettings makeMusicOnlySettings() {
    AudioSettings settings;
    settings.trackVolume = 1.0;
    settings.answerVolume = 0.0;
    settings.slideVolume = 0.0;
    settings.breakVolume = 0.0;
    settings.exVolume = 0.0;
    settings.touchVolume = 0.0;
    settings.touchHoldVolume = 0.0;
    settings.normalize();
    return settings;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);

    const QStringList args = app.arguments();
    if (args.size() <= 1) {
        out << "usage: miacode_audio_probe <path-to-maidata.txt> [rate] [runMs]\n";
        return 2;
    }

    const QString chartPath = QDir::cleanPath(args.at(1));
    const double playbackRate = args.size() > 2 ? args.at(2).toDouble() : 0.5;
    const int runDurationMs = args.size() > 3 ? args.at(3).toInt() : 8000;

    out << "miacode_audio_probe started at " << QDateTime::currentDateTime().toString(Qt::ISODate) << "\n"
        << "chartPath=" << chartPath << "\n"
        << "rate=" << playbackRate << " runMs=" << runDurationMs << "\n"
        << "logPath=" << miacode::debug_log::audioLogPath() << "\n";
    out.flush();

    if (!QFileInfo::exists(chartPath)) {
        out << "chart file not found\n";
        return 2;
    }

    AudioService service;
    const AudioService::AssetSubmission reload = service.loadChart(chartPath, makeMusicOnlySettings());
    service.setBackgroundOffset(0.0);
    service.setPlaybackRate(playbackRate);
    service.setPlaybackTransactionId(1);
    service.preparePlayback(0.0, false, playbackRate);
    const miacode::audio::WorkerPostResult start = service.commitPlayback();

    if (!reload.post.accepted || !start.accepted) {
        out << "initial preview-audio command rejected\n";
        return 1;
    }

    BarrierWaitSummary waitSummary;
    std::thread waiter([&] {
        waitSummary.ready = service.waitForReadyForNonGui(std::chrono::seconds(5));
        if (waitSummary.ready != NonGuiBarrierWaitStatus::Ready) {
            return;
        }
        waitSummary.reload = service.waitForCompletionForNonGui(reload.identity.sequence, std::chrono::seconds(10));
        if (waitSummary.reload != NonGuiBarrierWaitStatus::Completed) {
            return;
        }
        waitSummary.start = service.waitForCompletionForNonGui(start.sequence, std::chrono::seconds(10));
    });
    waiter.join();

    if (!waitSummary.allSucceeded()) {
        out << "preview-audio worker barrier failed"
            << " ready=" << static_cast<int>(waitSummary.ready)
            << " reload=" << static_cast<int>(waitSummary.reload)
            << " start=" << static_cast<int>(waitSummary.start) << "\n";
        return 1;
    }

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < runDurationMs) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    out << "hasMusic=" << (service.hasMusic() ? "true" : "false") << "\n"
        << "isMusicRunning=" << (service.isMusicRunning() ? "true" : "false") << "\n"
        << "musicChartPosition=" << service.musicChartPosition() << "\n"
        << "done\n";
    out.flush();
    return 0;
}
