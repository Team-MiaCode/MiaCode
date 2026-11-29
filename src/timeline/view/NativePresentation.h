#pragma once

#include <QtGlobal>
#include <memory>

class QQuickWindow;
namespace miacode::timeline::view { class PresentationClock; }

#ifdef Q_OS_MACOS
void observeTimelineNativePresentation(
    QQuickWindow* window, const std::shared_ptr<miacode::timeline::view::PresentationClock>& clock);
#endif
