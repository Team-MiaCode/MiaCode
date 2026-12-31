#pragma once

#include <QString>
#include <functional>

class QQmlEngine;

namespace miacode::ui {

void registerNoteImageProvider(QQmlEngine* engine, std::function<QString()> skinDirectory);

} // namespace miacode::ui
