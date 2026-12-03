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
    QLibrary tempoLibrary;
    std::array<HPLUGIN, 3> codecHandles{};
};

BassLibraries& loadedLibraries()
{
    static BassLibraries librariesInstance;
    return librariesInstance;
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
    static std::once_flag configurationOnce;
    static bool configurationSucceeded = false;
    static int configurationErrorCode = BASS_OK;
    std::call_once(configurationOnce, [] {
        configurationSucceeded = BASS_SetConfig(BASS_CONFIG_DEV_DEFAULT, FALSE) != FALSE;
        if (!configurationSucceeded) {
            configurationErrorCode = static_cast<int>(BASS_ErrorGetCode());
        }
    });
    if (errorCode) {
        *errorCode = configurationErrorCode;
    }
    return configurationSucceeded;
#else
    if (errorCode) {
        *errorCode = BASS_OK;
    }
    return true;
#endif
}

QString BassRuntime::libraryPath(const QString& libraryName)
{
    const QDir executableDirectory(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString frameworkLibraryPath =
        executableDirectory.filePath(QStringLiteral("../Frameworks/") + libraryName);
    if (QFileInfo::exists(frameworkLibraryPath)) {
        return frameworkLibraryPath;
    }
#endif
    return executableDirectory.filePath(libraryName);
}

void BassRuntime::loadCodecs()
{
    initialize();
    auto& libraryState = loadedLibraries();
    const std::lock_guard lock(libraryState.mutex);
    const std::array<QString, 3> codecNames{
        QStringLiteral("bassflac"), QStringLiteral("bass_aac"), QStringLiteral("bassopus")};
    for (std::size_t index = 0; index < codecNames.size(); ++index) {
        if (libraryState.codecHandles[index] != 0) {
            continue;
        }
        const QString libraryFilePath = libraryPath(platformLibraryName(codecNames[index]));
#ifdef Q_OS_WIN
        if (QFileInfo::exists(libraryFilePath)) {
            libraryState.codecHandles[index] = BASS_PluginLoad(libraryFilePath.utf16(), BASS_UNICODE);
        }
#else
        const QByteArray encodedPath = QFile::encodeName(libraryFilePath);
        if (QFileInfo::exists(libraryFilePath)) {
            libraryState.codecHandles[index] = BASS_PluginLoad(encodedPath.constData(), 0);
        }
#endif
        if (libraryState.codecHandles[index] == 0 && index == 0) {
            libraryState.codecHandles[index] = BASS_PluginLoad("bassflac", 0);
        }
    }
}

quint32 BassRuntime::createTempoStream(quint32 sourceStreamHandle, QString* error)
{
    auto& libraryState = loadedLibraries();
    const std::lock_guard lock(libraryState.mutex);
    if (!libraryState.tempoLibrary.isLoaded()) {
        libraryState.tempoLibrary.setFileName(libraryPath(platformLibraryName(QStringLiteral("bass_fx"))));
        libraryState.tempoLibrary.setLoadHints(QLibrary::PreventUnloadHint);
        if (!libraryState.tempoLibrary.load()) {
            if (error) {
                *error = libraryState.tempoLibrary.errorString();
            }
            return 0;
        }
    }
    using TempoCreate = DWORD(WINAPI*)(DWORD, DWORD);
    const auto createTempo =
        reinterpret_cast<TempoCreate>(libraryState.tempoLibrary.resolve("BASS_FX_TempoCreate"));
    if (!createTempo) {
        if (error) {
            *error = libraryState.tempoLibrary.errorString();
        }
        return 0;
    }
    // The caller retains its decoder; the tempo module has process lifetime.
    const DWORD tempoStream = createTempo(sourceStreamHandle, BASS_STREAM_DECODE);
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
