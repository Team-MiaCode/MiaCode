#pragma once

#include <QtGlobal>
#include <functional>
#include <memory>

class QObject;
class QQuickWindow;

namespace miacode::quick {

class WindowPresentation
{
public:
    using PresentedCallback = std::function<void(qint64)>;
    virtual ~WindowPresentation() = default;

    // GUI thread. Requests from consumers of one window share a display link.
    // A zero rate releases this consumer's request; owner destruction releases it too.
    virtual void setFrameRateRequest(QObject* owner, double framesPerSecond) = 0;
    virtual double maximumRefreshRate() const = 0;

    // Render thread, afterFrameEnd: Qt acquires its Metal drawable while ending
    // the swapchain frame. The callback receives steady-clock nanoseconds.
    // The return value reports handler registration; timestamps arrive asynchronously.
    virtual bool observeFrame(PresentedCallback callback) = 0;
};

// GUI thread. The window owns the controller; in-flight callbacks can outlive it.
std::shared_ptr<WindowPresentation> windowPresentation(QQuickWindow* window);

} // namespace miacode::quick
