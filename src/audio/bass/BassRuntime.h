#pragma once

#include <QString>
#include <QtGlobal>

namespace miacode::audio {

class BassRuntime final
{
public:
    static bool initialize(int* errorCode = nullptr);
    static void loadCodecs();
    static quint32 createTempoStream(quint32 sourceStreamHandle, QString* error = nullptr);
    static QString libraryPath(const QString& libraryName);
};

} // namespace miacode::audio
