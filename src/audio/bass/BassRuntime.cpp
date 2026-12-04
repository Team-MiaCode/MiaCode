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

// BASS_FX SoundTouch tempo window attribute IDs and Compact40 tuning (ms).
constexpr DWORD kTempoSequenceMsAttrib = 0x10013;
constexpr DWORD kTempoSeekWindowMsAttrib = 0x10014;
constexpr DWORD kTempoOverlapMsAttrib = 0x10015;
constexpr float kTempoSequenceMs = 40.0f;
constexpr float kTempoSeekWindowMs = 15.0f;
constexpr float kTempoOverlapMs = 8.0f;

constexpr std::size_t kCodecCount = 3;

struct BassLibraries {
    std::mutex mutex;
    QLibrary tempo;
    std::array<HPLUGIN, kCodecCount> codecs{};
};

BassLibraries& loadedLibraries() {
    static BassLibraries libraries;
    return libraries;
}

QString platformLibraryName(const QString& baseName) {
#ifdef Q_OS_WIN
    return baseName + QStringLiteral(".dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("lib") + baseName + QStringLiteral(".dylib");
#else
    return QStringLiteral("lib") + baseName + QStringLiteral(".so");
#endif
}

HPLUGIN loadCodecPlugin(const QString& pluginName, bool allowSystemFallback) {
    HPLUGIN plugin = 0;
    const QString path = BassRuntime::libraryPath(platformLibraryName(pluginName));

    if (QFileInfo::exists(path)) {
#ifdef Q_OS_WIN
        plugin = BASS_PluginLoad(path.toStdWString().c_str(), BASS_UNICODE);
#else
        const QByteArray encodedPath = QFile::encodeName(path);
        plugin = BASS_PluginLoad(encodedPath.constData(), 0);
#endif
    }

    if (plugin == 0 && allowSystemFallback) {
        const QByteArray fallbackName = pluginName.toLatin1();
        plugin = BASS_PluginLoad(fallbackName.constData(), 0);
    }
    return plugin;
}

bool ensureTempoLibraryLoaded(BassLibraries& libraries, QString* error) {
    if (libraries.tempo.isLoaded()) {
        return true;
    }

    libraries.tempo.setFileName(BassRuntime::libraryPath(platformLibraryName(QStringLiteral("bass_fx"))));
    libraries.tempo.setLoadHints(QLibrary::PreventUnloadHint);
    if (libraries.tempo.load()) {
        return true;
    }

    if (error != nullptr) {
        *error = libraries.tempo.errorString();
    }
    return false;
}

} // namespace

bool BassRuntime::initialize(int* errorCode) {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    static std::once_flag once;
    static bool initialized = false;
    static int initError = BASS_OK;

    std::call_once(once, [] {
        initialized = BASS_SetConfig(BASS_CONFIG_DEV_DEFAULT, FALSE) != FALSE;
        if (!initialized) {
            initError = static_cast<int>(BASS_ErrorGetCode());
        }
    });

    if (errorCode != nullptr) {
        *errorCode = initError;
    }
    return initialized;
#else
    if (errorCode != nullptr) {
        *errorCode = BASS_OK;
    }
    return true;
#endif
}

QString BassRuntime::libraryPath(const QString& libraryName) {
    const QDir appDir(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString frameworkPath = appDir.filePath(QStringLiteral("../Frameworks/") + libraryName);
    if (QFileInfo::exists(frameworkPath)) {
        return frameworkPath;
    }
#endif
    return appDir.filePath(libraryName);
}

void BassRuntime::loadCodecs() {
    initialize();

    auto& libraries = loadedLibraries();
    const std::lock_guard lock(libraries.mutex);

    const std::array<QString, kCodecCount> codecNames{
        QStringLiteral("bassflac"),
        QStringLiteral("bass_aac"),
        QStringLiteral("bassopus"),
    };

    for (std::size_t index = 0; index < codecNames.size(); ++index) {
        if (libraries.codecs[index] != 0) {
            continue;
        }
        libraries.codecs[index] = loadCodecPlugin(codecNames[index], index == 0);
    }
}

quint32 BassRuntime::createTempoStream(quint32 sourceStream, QString* error) {
    auto& libraries = loadedLibraries();
    const std::lock_guard lock(libraries.mutex);

    if (!ensureTempoLibraryLoaded(libraries, error)) {
        return 0;
    }

    using TempoCreateFn = DWORD(WINAPI*)(DWORD, DWORD);
    const auto createTempo = reinterpret_cast<TempoCreateFn>(libraries.tempo.resolve("BASS_FX_TempoCreate"));
    if (createTempo == nullptr) {
        if (error != nullptr) {
            *error = libraries.tempo.errorString();
        }
        return 0;
    }

    // Caller retains ownership of sourceStream; the tempo library stays loaded for process lifetime.
    const DWORD tempoStream = createTempo(sourceStream, BASS_STREAM_DECODE);
    if (tempoStream == 0) {
        return 0;
    }

    const bool configured = BASS_ChannelSetAttribute(tempoStream, kTempoSequenceMsAttrib, kTempoSequenceMs)
        && BASS_ChannelSetAttribute(tempoStream, kTempoSeekWindowMsAttrib, kTempoSeekWindowMs)
        && BASS_ChannelSetAttribute(tempoStream, kTempoOverlapMsAttrib, kTempoOverlapMs);
    if (!configured) {
        if (error != nullptr) {
            *error = QStringLiteral("BASS tempo window configuration failed err=%1")
                         .arg(static_cast<int>(BASS_ErrorGetCode()));
        }
        BASS_StreamFree(tempoStream);
        return 0;
    }

    return tempoStream;
}

} // namespace miacode::audio
