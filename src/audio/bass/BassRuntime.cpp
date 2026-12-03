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
struct ProcessLibraries
{
    std::mutex mutex;
    QLibrary tempo;
    std::array<HPLUGIN, 3> codecs{};
};

ProcessLibraries& libraries()
{
    static ProcessLibraries instance;
    return instance;
}

QString platformLibraryName(const QString& name)
{
#ifdef Q_OS_WIN
    return name + QStringLiteral(".dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("lib") + name + QStringLiteral(".dylib");
#else
    return QStringLiteral("lib") + name + QStringLiteral(".so");
#endif
}
} // namespace

bool BassRuntime::initialize(int* errorCode)
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    static std::once_flag configured;
    static bool success = false;
    static int failure = BASS_OK;
    std::call_once(configured, [] {
        success = BASS_SetConfig(BASS_CONFIG_DEV_DEFAULT, FALSE) != FALSE;
        if (!success) {
            failure = static_cast<int>(BASS_ErrorGetCode());
        }
    });
    if (errorCode) {
        *errorCode = failure;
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
    const QDir executable(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString framework = executable.filePath(QStringLiteral("../Frameworks/") + libraryName);
    if (QFileInfo::exists(framework)) {
        return framework;
    }
#endif
    return executable.filePath(libraryName);
}

void BassRuntime::loadCodecs()
{
    initialize();
    auto& state = libraries();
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
    auto& state = libraries();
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
    const auto create = reinterpret_cast<TempoCreate>(state.tempo.resolve("BASS_FX_TempoCreate"));
    if (!create) {
        if (error) {
            *error = state.tempo.errorString();
        }
        return 0;
    }
    // The caller retains its decoder; the tempo module has process lifetime.
    const DWORD stream = create(source, BASS_STREAM_DECODE);
    if (!stream) {
        return 0;
    }
    // Preserve the established compact40 SoundTouch window across the rebuild.
    if (!BASS_ChannelSetAttribute(stream, 0x10013, 40.0f) || !BASS_ChannelSetAttribute(stream, 0x10014, 15.0f)
        || !BASS_ChannelSetAttribute(stream, 0x10015, 8.0f)) {
        if (error) {
            *error = QStringLiteral("BASS tempo window configuration failed err=%1")
                         .arg(static_cast<int>(BASS_ErrorGetCode()));
        }
        BASS_StreamFree(stream);
        return 0;
    }
    return stream;
}

} // namespace miacode::audio
