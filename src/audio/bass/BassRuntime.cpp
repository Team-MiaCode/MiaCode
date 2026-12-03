#include "audio/bass/BassRuntime.h"

#include "audio/bass/PreviewBassDefaultDevice.h"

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
struct ProcessLibraries {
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
}  // namespace

bool BassRuntime::initialize(int* errorCode)
{
    return miacode::audio::disableBassDefaultDeviceEntry(errorCode);
}
QString BassRuntime::libraryPath(const QString& libraryName)
{
    const QDir executable(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString framework = executable.filePath(QStringLiteral("../Frameworks/") + libraryName);
    if (QFileInfo::exists(framework)) return framework;
#endif
    return executable.filePath(libraryName);
}
void BassRuntime::loadCodecs()
{
    initialize();
    auto& state = libraries();
    const std::lock_guard lock(state.mutex);
    const std::array<QString, 3> names{QStringLiteral("bassflac"), QStringLiteral("bass_aac"),
                                     QStringLiteral("bassopus")};
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (state.codecs[index] != 0) continue;
        const QString path = libraryPath(platformLibraryName(names[index]));
#ifdef Q_OS_WIN
        if (QFileInfo::exists(path)) {
            state.codecs[index] = BASS_PluginLoad(path.utf16(), BASS_UNICODE);
        }
#else
        const QByteArray encodedPath = QFile::encodeName(path);
        if (QFileInfo::exists(path)) state.codecs[index] = BASS_PluginLoad(encodedPath.constData(), 0);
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
            if (error) *error = state.tempo.errorString();
            return 0;
        }
    }
    using TempoCreate = DWORD (WINAPI*)(DWORD, DWORD);
    const auto create = reinterpret_cast<TempoCreate>(state.tempo.resolve("BASS_FX_TempoCreate"));
    if (!create) {
        if (error) *error = state.tempo.errorString();
        return 0;
    }
    // The tempo stream owns its decoder. Its module remains loaded for the process.
    return create(source, 0x10000 | BASS_STREAM_DECODE);
}

}  // namespace miacode::audio
