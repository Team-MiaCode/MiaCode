#include "audio/bass/BassRuntime.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>

#include <array>
#include <mutex>

#include "bass.h"

namespace miacode::audio {
namespace {
struct BassLibraries
{
    std::mutex mutex;
    QLibrary tempo;
    std::array<HPLUGIN, 3> codecs{};
};

BassLibraries& loadedLibraries()
{
    static BassLibraries libraries;
    return libraries;
}

QString platformLibraryName(const QString& baseName)
{
#ifdef Q_OS_WIN
    return baseName + QStringLiteral(".dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("lib") + baseName + QStringLiteral(".dylib");
#else
    return QStringLiteral("lib") + baseName + QStringLiteral(".so");
#endif
}
} // namespace

bool BassRuntime::initialize(int* errorCode)
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    static std::once_flag once;
    static bool success = false;
    static int error = BASS_OK;
    std::call_once(once, [] {
        success = BASS_SetConfig(BASS_CONFIG_DEV_DEFAULT, FALSE) != FALSE;
        if (!success) {
            error = static_cast<int>(BASS_ErrorGetCode());
        }
    });
    if (errorCode) {
        *errorCode = error;
    }
    return success;
#else
    if (errorCode) {
        *errorCode = BASS_OK;
    }
    return true;
#endif
}

QString BassRuntime::libraryPath(const QString& libraryName)
{
    const QDir appDir(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString frameworkPath = appDir.filePath(QStringLiteral("../Frameworks/") + libraryName);
    if (QFileInfo::exists(frameworkPath)) {
        return frameworkPath;
    }
#endif
    return appDir.filePath(libraryName);
}

void BassRuntime::loadCodecs()
{
    initialize();
    auto& state = loadedLibraries();
    const std::lock_guard lock(state.mutex);
    const std::array<QString, 3> names{
        QStringLiteral("bassflac"), QStringLiteral("bass_aac"), QStringLiteral("bassopus")};
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (state.codecs[index] != 0) {
            continue;
        }
        const QString path = libraryPath(platformLibraryName(names[index]));
#ifdef Q_OS_WIN
        if (QFileInfo::exists(path)) {
            state.codecs[index] = BASS_PluginLoad(path.utf16(), BASS_UNICODE);
        }
#else
        const QByteArray encodedPath = QFile::encodeName(path);
        if (QFileInfo::exists(path)) {
            state.codecs[index] = BASS_PluginLoad(encodedPath.constData(), 0);
        }
#endif
        if (state.codecs[index] == 0 && index == 0) {
            state.codecs[index] = BASS_PluginLoad("bassflac", 0);
        }
    }
}

quint32 BassRuntime::createTempoStream(quint32 source, QString* error)
{
    auto& state = loadedLibraries();
    const std::lock_guard lock(state.mutex);
    if (!state.tempo.isLoaded()) {
        state.tempo.setFileName(libraryPath(platformLibraryName(QStringLiteral("bass_fx"))));
        state.tempo.setLoadHints(QLibrary::PreventUnloadHint);
        if (!state.tempo.load()) {
            if (error) {
                *error = state.tempo.errorString();
            }
            return 0;
        }
    }
    using TempoCreate = DWORD(WINAPI*)(DWORD, DWORD);
    const auto createTempo = reinterpret_cast<TempoCreate>(state.tempo.resolve("BASS_FX_TempoCreate"));
    if (!createTempo) {
        if (error) {
            *error = state.tempo.errorString();
        }
        return 0;
    }
    // The caller retains its decoder; the tempo module has process lifetime.
    const DWORD tempoStream = createTempo(source, BASS_STREAM_DECODE);
    if (!tempoStream) {
        return 0;
    }
    // Compact40 sequence, seek window and overlap durations in milliseconds.
    if (!BASS_ChannelSetAttribute(tempoStream, 0x10013, 40.0f)
        || !BASS_ChannelSetAttribute(tempoStream, 0x10014, 15.0f)
        || !BASS_ChannelSetAttribute(tempoStream, 0x10015, 8.0f)) {
        if (error) {
            *error = QStringLiteral("BASS tempo window configuration failed err=%1")
                         .arg(static_cast<int>(BASS_ErrorGetCode()));
        }
        BASS_StreamFree(tempoStream);
        return 0;
    }
    return tempoStream;
}

} // namespace miacode::audio
