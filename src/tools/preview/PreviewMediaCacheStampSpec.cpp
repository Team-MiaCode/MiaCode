// Simulation spec for the preview media cache and prepared scene windows.
//
// What it proves (against REAL production code + the real filesystem):
//   1. miacode::fs::fileContentStamp — the exact function the BGM/stage-media
//      setChartPath() skip-decision uses — flips iff a same-path file's content
//      changes (size OR mtime) and stays equal when the file is untouched.
//   2. miacode::chart_assets::resolveTrackPath / resolveBackgroundMediaPath are
//      live (no caching): a sibling that is added / rewritten / removed is
//      reflected immediately, never shadowed by a stale resolved path.
//   3. End-to-end: a small "reload gate" that mirrors setChartPath's rule
//      (reload unless BOTH the resolved path AND its content stamp are
//      unchanged) makes the correct reload/skip decision as we simulate the
//      in-app audio/video tools rewriting track.mp3 / bg.png in place.
//   4. Track resolution recognizes the supported `track.*` audio candidates
//      used by the timeline waveform and preview/export audio paths.
//
// This is the regression net for the 2026-06-03 fix that removed the path-only
// resolved-path cache and switched the skip decision to a content stamp.

#include "core/chart/ChartAssetPaths.h"
#include "core/scene/PreviewPreparedSceneCache.h"
#include "common/FileContentStamp.h"
#include "preview/stage_media/PreviewVideoFrameQueue.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTextStream>
#include <QVector>

#include <chrono>
#include <filesystem>
#include <limits>
#include <memory>
#include <system_error>

namespace {

int g_failures = 0;

void check(bool condition, const QString& label)
{
    QTextStream(stdout) << (condition ? "[ok]   " : "[FAIL] ") << label << '\n';
    if (!condition) {
        ++g_failures;
    }
}

void testPreparedWindowSeeks()
{
    using namespace miacode::preview::scene;
    PreviewPreparedLayerWindow<PreviewPreparedMarkerEntry> layer;
    PreviewLayerWindowCursor cursor;
    layer.entries.append({0, -1.0, 0.0});
    finalizePreparedLayerWindow(&layer);
    syncPreviewLayerWindowCursor(layer, 1e-6, &cursor);
    check(cursor.activePreparedIndices == QVector<int>{0}, "end tolerance includes the exact boundary");
    syncPreviewLayerWindowCursor(layer, 1.5e-6, &cursor);
    check(cursor.activePreparedIndices.isEmpty(), "a seek to the end boundary still retires the note");
    syncPreviewLayerWindowCursor(layer, 1e-6, &cursor);
    check(cursor.activePreparedIndices == QVector<int>{0}, "a sub-microsecond rewind restores the note");

    for (int count : {0, 1, 31, 32, 33, 64, 65, 2053}) {
        layer.clear();
        cursor.reset();
        for (int i = 0; i < count; ++i) {
            // Shuffle activation order, keep simultaneous starts, and span
            // most of the chart with a hold in the earliest block.
            const double start = ((i * 71 % count) / 2) * 0.125;
            const double end = i == 0 ? 120.0 : start + (i % 7) * 0.125;
            layer.entries.append({i, start, end});
        }
        finalizePreparedLayerWindow(&layer);
        const auto matchesScan = [&](double t) {
            syncPreviewLayerWindowCursor(layer, t, &cursor);
            QVector<int> expected;
            QBitArray membership(count);
            for (int i = 0; i < count; ++i) {
                const auto& entry = layer.entries.at(i);
                if (entry.activeStart <= t + 1e-6 && entry.activeEnd + 1e-6 >= t) {
                    expected.append(i);
                    membership.setBit(i);
                }
            }
            return cursor.valid && cursor.activePreparedIndices == expected
                && cursor.activePreparedMembership == membership;
        };
        bool ok = matchesScan(-1.0) && matchesScan(110.0) && matchesScan(0.0);
        for (int step = 0; ok && step < 200; ++step) {
            const double time = ((step * 137) % 2101) / 16.0;
            ok = matchesScan(time) && matchesScan(time + 1e-6) && matchesScan(time + 0.01);
        }
        syncPreviewLayerWindowCursor(layer, std::numeric_limits<double>::quiet_NaN(), &cursor);
        ok = ok && !cursor.valid && matchesScan(2.0);
        check(ok, QStringLiteral("seek and playback match a full visibility scan for %1 entries").arg(count));
    }
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    file.write(bytes);
    file.close();
    return true;
}

// Deterministically bump a file's mtime so a same-size rewrite still produces a
// different stamp, without depending on wall-clock resolution or sleeps.
void advanceMtimeSeconds(const QString& path, int seconds)
{
    std::error_code ec;
    const std::filesystem::path p(path.toStdWString());
    const auto current = std::filesystem::last_write_time(p, ec);
    if (!ec) {
        std::filesystem::last_write_time(p, current + std::chrono::seconds(seconds), ec);
    }
}

// Mirror of the PlaybackSession::setChartPath /
// PreviewStageMediaHost::setChartPath skip rule: reload unless the resolved
// path AND the content stamp are both unchanged. Returns true == "would reload".
struct ReloadGate {
    QString path;
    QString stamp;
    bool consider(const QString& newPath, const QString& newStamp)
    {
        const bool skip = (newPath == path && newStamp == stamp);
        path = newPath;
        stamp = newStamp;
        return !skip;
    }
};

void testStampSemantics(const QString& dir)
{
    const QString f = QDir(dir).filePath(QStringLiteral("stamp_probe.bin"));

    check(miacode::fs::fileContentStamp(f).isEmpty(),
          "absent file -> empty stamp");

    check(writeFile(f, QByteArray("AAAA")), "write probe (4 bytes)");
    const QString s1 = miacode::fs::fileContentStamp(f);
    check(!s1.isEmpty(), "existing file -> non-empty stamp");
    check(s1.contains(QLatin1Char(':')), "stamp is size:mtime");

    check(miacode::fs::fileContentStamp(f) == s1,
          "untouched file -> identical stamp (skip)");

    // Same path, DIFFERENT size -> must change (in-place rewrite, new content).
    check(writeFile(f, QByteArray("BBBBBBBB")), "rewrite probe (8 bytes)");
    const QString s2 = miacode::fs::fileContentStamp(f);
    check(s2 != s1, "same path + different size -> stamp changes (reload)");

    // Same path, SAME size, advanced mtime -> must change (relies on mtime leg).
    check(writeFile(f, QByteArray("12345678")), "rewrite probe (same 8 bytes)");
    advanceMtimeSeconds(f, 5);
    const QString s3 = miacode::fs::fileContentStamp(f);
    check(s3 != s2, "same path + same size + newer mtime -> stamp changes (reload)");

    QFile::remove(f);
    check(miacode::fs::fileContentStamp(f).isEmpty(),
          "removed file -> empty stamp again");
}

void testLiveResolution(const QString& dir)
{
    // A "chart" plus its sibling track.mp3 / bg.png, resolved the way the
    // preview backends resolve them.
    const QString chart = QDir(dir).filePath(QStringLiteral("maidata.txt"));
    const QString track = QDir(dir).filePath(QStringLiteral("track.mp3"));
    const QString bg = QDir(dir).filePath(QStringLiteral("bg.png"));
    check(writeFile(chart, QByteArray("&title=x\n")), "write maidata.txt");

    check(miacode::chart_assets::resolveTrackPath(chart).isEmpty(),
          "no sibling track -> resolveTrackPath empty");
    check(writeFile(track, QByteArray("ID3-fake")), "add track.mp3");
    check(miacode::chart_assets::resolveTrackPath(chart) == QDir::cleanPath(track),
          "sibling track present -> resolved live");
    QFile::remove(track);
    check(miacode::chart_assets::resolveTrackPath(chart).isEmpty(),
          "track removed -> resolver reflects it immediately (no stale cache)");

    check(miacode::chart_assets::resolveBackgroundMediaPath(chart).isEmpty(),
          "no sibling bg -> resolveBackgroundMediaPath empty");
    check(writeFile(bg, QByteArray("PNG-fake")), "add bg.png");
    check(miacode::chart_assets::resolveBackgroundMediaPath(chart) == QDir::cleanPath(bg),
          "sibling bg present -> resolved live");
}

void testSupportedTrackAudioCandidates(const QString& dir)
{
    const QString chart = QDir(dir).filePath(QStringLiteral("maidata.txt"));
    check(writeFile(chart, QByteArray("&title=z\n")), "write candidate maidata.txt");

    const QStringList candidates = miacode::chart_assets::trackCandidateFileNames();
    check(candidates.contains(QStringLiteral("track.mp3")), "track candidates include mp3");
    check(candidates.contains(QStringLiteral("track.wav")), "track candidates include wav");
    check(candidates.contains(QStringLiteral("track.flac")), "track candidates include flac");
    check(candidates.contains(QStringLiteral("track.ogg")), "track candidates include ogg");

    for (const QString& name : candidates) {
        QFile::remove(QDir(dir).filePath(name));
    }

    const QString wav = QDir(dir).filePath(QStringLiteral("track.wav"));
    check(writeFile(wav, QByteArray("WAV-fake")), "add track.wav");
    check(miacode::chart_assets::resolveTrackPath(chart) == QDir::cleanPath(wav),
          "track.wav resolves when no track.mp3 exists");

    const QString flac = QDir(dir).filePath(QStringLiteral("track.flac"));
    QFile::remove(wav);
    check(writeFile(flac, QByteArray("FLAC-fake")), "add track.flac");
    check(miacode::chart_assets::resolveTrackPath(chart) == QDir::cleanPath(flac),
          "track.flac resolves when earlier candidates are absent");

    const QString ogg = QDir(dir).filePath(QStringLiteral("track.ogg"));
    QFile::remove(flac);
    check(writeFile(ogg, QByteArray("OGG-fake")), "add track.ogg");
    check(miacode::chart_assets::resolveTrackPath(chart) == QDir::cleanPath(ogg),
          "track.ogg resolves when earlier candidates are absent");

    const QString mp3 = QDir(dir).filePath(QStringLiteral("track.mp3"));
    check(writeFile(mp3, QByteArray("MP3-fake")), "add track.mp3");
    check(miacode::chart_assets::resolveTrackPath(chart) == QDir::cleanPath(mp3),
          "track.mp3 keeps priority when multiple track files exist");

    for (const QString& name : candidates) {
        QFile::remove(QDir(dir).filePath(name));
    }
}

// Simulate the audio/video processing tools rewriting track.mp3 in place and
// confirm the reload gate flips correctly across the whole lifecycle.
void testInPlaceRewriteDecision(const QString& dir)
{
    const QString chart = QDir(dir).filePath(QStringLiteral("maidata.txt"));
    const QString track = QDir(dir).filePath(QStringLiteral("track.mp3"));
    writeFile(chart, QByteArray("&title=y\n"));

    auto resolved = [&]() { return miacode::chart_assets::resolveTrackPath(chart); };
    auto stamp = [&]() { return miacode::fs::fileContentStamp(resolved()); };

    ReloadGate gate;

    // (a) first time we see a track -> reload.
    writeFile(track, QByteArray("song-one"));
    check(gate.consider(resolved(), stamp()), "first track -> reload");

    // (b) nothing changed -> skip.
    check(!gate.consider(resolved(), stamp()), "unchanged track -> skip");

    // (c) tool rewrites track.mp3 in place, NEW content, SAME path -> reload.
    writeFile(track, QByteArray("song-two-longer"));
    check(gate.consider(resolved(), stamp()),
          "same-name new-content track -> reload (the core fix)");

    // (d) settled again -> skip.
    check(!gate.consider(resolved(), stamp()), "after reload, settled -> skip");

    // (e) same-size in-place rewrite (e.g. 44100Hz convert keeping length) with
    //     a newer mtime -> reload.
    writeFile(track, QByteArray("song-two-longeR"));  // same length as (c)
    advanceMtimeSeconds(track, 5);
    check(gate.consider(resolved(), stamp()),
          "same-name same-size newer-mtime track -> reload");

    // (f) track deleted -> reload (now resolves empty).
    QFile::remove(track);
    check(gate.consider(resolved(), stamp()), "track removed -> reload");

    // (g) track re-added -> reload.
    writeFile(track, QByteArray("song-three"));
    check(gate.consider(resolved(), stamp()), "track re-added -> reload");
}

void testPendingVideoFrames()
{
    struct Frame {
        int timestamp;
        std::shared_ptr<int> file;
        int pts() const { return timestamp; }
    };
    struct Delivery : miacode::preview::PreviewVideoFrameQueue<Frame> {};
    QObject receiver;
    QVector<int> delivered;
    const auto file = std::make_shared<int>(0);
    const auto consume = [&](const Frame& frame) { delivered.append(frame.pts()); };
    const auto queue = std::make_shared<Delivery>();
    const auto post = [&](int pts) { queue->post(&receiver, Frame{pts, file}, consume); };
    queue->setCoalescing(true);
    post(1);
    post(2);
    queue->seal();
    QMetaObject::invokeMethod(&receiver, [&] { delivered.append(-1); }, Qt::QueuedConnection);
    post(3);
    post(4);
    queue->setCoalescing(true);
    post(7);
    post(5);
    post(6);
    check(delivered.isEmpty() && file.use_count() == 6,
          "five queued frames retain one source reference each across a seek");
    QCoreApplication::sendPostedEvents(&receiver, QEvent::MetaCall);
    check(delivered == QVector<int>{2, -1, 3, 4, 7, 6} && file.use_count() == 1,
          "seek order, non-coalesced frames and decreasing timestamps survive delivery");

    delivered.clear();
    post(8);
    queue->seal();
    post(9);
    queue->setCoalescing(true);
    post(10);
    check(file.use_count() == 4, "sealed, unmerged and pending frames still refer to the file");
    queue->retire();
    post(11);
    check(file.use_count() == 1, "retiring releases every file reference before the GUI queue drains");
    QCoreApplication::sendPostedEvents(&receiver, QEvent::MetaCall);
    check(delivered.isEmpty(), "retired source cannot reach the consumer");

    {
        auto transient = std::make_shared<Delivery>();
        transient->post(&receiver, Frame{12, file}, consume);
    }
    check(file.use_count() == 1, "queued callbacks do not own the frame queue");
    QCoreApplication::sendPostedEvents(&receiver, QEvent::MetaCall);
    check(delivered.isEmpty(), "destroying the frame queue invalidates queued calls");
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    testPendingVideoFrames();
    testPreparedWindowSeeks();
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        QTextStream(stdout) << "[FAIL] could not create temp dir\n";
        return 1;
    }

    testStampSemantics(tmp.path());
    testLiveResolution(tmp.path());
    testSupportedTrackAudioCandidates(tmp.path());
    testInPlaceRewriteDecision(tmp.path());

    QTextStream(stdout) << (g_failures == 0 ? "ALL PASS\n"
                                            : QStringLiteral("%1 FAILURE(S)\n").arg(g_failures));
    return g_failures == 0 ? 0 : 1;
}
