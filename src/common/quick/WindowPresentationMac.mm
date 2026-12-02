#include "common/quick/WindowPresentation.h"
#include "common/ThreadScheduling.h"
#include "common/DebugLog.h"

#include <QEvent>
#include <QHash>
#include <QPointer>
#include <QQuickWindow>
#include <QSGRendererInterface>

#include <chrono>
#include <atomic>
#include <mutex>

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
#import <objc/message.h>

@interface MiaCodeMetalPresentationState : NSObject {
@public
    IMP nextDrawableImplementation;
    id<CAMetalDrawable> pendingDrawable;
}
@end
@implementation MiaCodeMetalPresentationState
@end

API_AVAILABLE(macos(14.0))
@interface MiaCodeDisplayLinkTarget : NSObject
@property(nonatomic, copy) void (^tick)(void);
- (void)displayLinkTick:(CADisplayLink*)link;
@end
@implementation MiaCodeDisplayLinkTarget
- (void)displayLinkTick:(CADisplayLink*)link
{
    Q_UNUSED(link);
    if (self.tick) self.tick();
}
@end

namespace miacode::quick {
namespace {

char presentationStateKey;

id nextWindowDrawable(CAMetalLayer* layer, SEL selector)
{
    auto* state = static_cast<MiaCodeMetalPresentationState*>(
        objc_getAssociatedObject(layer, &presentationStateKey));
    const auto original = reinterpret_cast<id (*)(id, SEL)>(state->nextDrawableImplementation);
    id<CAMetalDrawable> drawable = original(layer, selector);
    state->pendingDrawable = drawable;
    return drawable;
}

CAMetalLayer* findMetalLayer(CALayer* root)
{
    if ([root isKindOfClass:CAMetalLayer.class]) return static_cast<CAMetalLayer*>(root);
    for (CALayer* child in root.sublayers) {
        if (CAMetalLayer* layer = findMetalLayer(child)) return layer;
    }
    return nil;
}

class MacWindowPresentation final : public QObject, public WindowPresentation
{
public:
    explicit MacWindowPresentation(QQuickWindow* window) : window_(window)
    {
        window->installEventFilter(this);
        connect(window, &QQuickWindow::sceneGraphInitialized, this,
            [this] { prepareMetalObserver(); }, Qt::QueuedConnection);
        connect(window, &QQuickWindow::sceneGraphInvalidated, this, [this] {
            std::lock_guard guard(metalMutex_);
            metalState_ = nil;
            observerReady_.store(false, std::memory_order_release);
        }, Qt::DirectConnection);
        connect(window, &QQuickWindow::beforeSynchronizing, window,
            [] { ensureInteractiveRenderThreadScheduling(); }, Qt::DirectConnection);
        connect(window, &QQuickWindow::frameSwapped, this, [this] {
            if (!observerReady_) prepareMetalObserver();
        }, Qt::QueuedConnection);
        connect(window, &QWindow::screenChanged, this, [this] { refreshRequest(); });
        connect(window, &QWindow::visibilityChanged, this, [this] { refreshRequest(); });
        prepareMetalObserver();
    }

    ~MacWindowPresentation() override { stop(); }

    void shutdown()
    {
        stop();
        window_ = nullptr;
        std::lock_guard guard(metalMutex_);
        metalState_ = nil;
    }

    void setFrameRateRequest(QObject* owner, double framesPerSecond) override
    {
        if (owner == nullptr) return;
        const double rate = qIsFinite(framesPerSecond) ? qMax(0.0, framesPerSecond) : 0.0;
        auto it = requests_.find(owner);
        if (it != requests_.end() && it->rate == rate) return;
        if (it != requests_.end()) {
            disconnect(it->destroyed);
            requests_.erase(it);
        }
        if (rate > 0.0) {
            const auto destroyed = connect(owner, &QObject::destroyed, this, [this, owner] {
                requests_.remove(owner);
                refreshRequest();
            });
            requests_.insert(owner, Request{rate, destroyed});
        }
        refreshRequest();
    }

    double maximumRefreshRate() const override
    {
        if (window_ == nullptr || !window_->handle()) return 0.0;
        auto* view = (__bridge NSView*)reinterpret_cast<void*>(window_->winId());
        return static_cast<double>(view.window.screen.maximumFramesPerSecond);
    }

    bool observeFrame(PresentedCallback callback) override
    {
        id<CAMetalDrawable> drawable;
        {
            std::lock_guard guard(metalMutex_);
            drawable = metalState_ != nil ? metalState_->pendingDrawable : nil;
        }
        if (drawable == nil) return false;
        [drawable addPresentedHandler:^(id<MTLDrawable> presented) {
            const double time = presented.presentedTime;
            if (time <= 0.0) return;
            const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            callback(nowNs - qRound64((CACurrentMediaTime() - time) * 1'000'000'000.0));
        }];
        return true;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Expose || event->type() == QEvent::Show
            || event->type() == QEvent::Hide || event->type() == QEvent::WindowStateChange) {
            refreshRequest();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void prepareMetalObserver()
    {
        if (window_ == nullptr || !window_->handle()
            || window_->rendererInterface()->graphicsApi() != QSGRendererInterface::Metal) return;
        auto* view = (__bridge NSView*)reinterpret_cast<void*>(window_->winId());
        CALayer* contentLayer = view.layer;
        const SEL contentSelector = NSSelectorFromString(@"contentLayer");
        if ([contentLayer respondsToSelector:contentSelector]) {
            contentLayer = reinterpret_cast<CALayer* (*)(id, SEL)>(objc_msgSend)(contentLayer, contentSelector);
        }
        CAMetalLayer* layer = findMetalLayer(contentLayer);
        if (layer == nil) return;
        auto* state = static_cast<MiaCodeMetalPresentationState*>(
            objc_getAssociatedObject(layer, &presentationStateKey));
        if (state == nil) {
            Class originalClass = object_getClass(layer);
            NSString* name = [@"MiaCodePresentation_" stringByAppendingString:NSStringFromClass(originalClass)];
            Class observedClass = NSClassFromString(name);
            if (observedClass == Nil) {
                observedClass = objc_allocateClassPair(originalClass, name.UTF8String, 0);
                class_addMethod(observedClass, @selector(nextDrawable),
                    reinterpret_cast<IMP>(nextWindowDrawable), "@@:");
                objc_registerClassPair(observedClass);
            }
            state = [MiaCodeMetalPresentationState new];
            state->nextDrawableImplementation = class_getMethodImplementation(originalClass, @selector(nextDrawable));
            objc_setAssociatedObject(layer, &presentationStateKey, state, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            object_setClass(layer, observedClass);
            debug_log::appendLine(debug_log::Channel::Runtime, QStringLiteral("window/presentation"),
                QStringLiteral("action=native_drawable_observer backend=metal"));
        }
        std::lock_guard guard(metalMutex_);
        metalState_ = state;
        observerReady_ = true;
        debug_log::appendLine(debug_log::Channel::Runtime, QStringLiteral("window/presentation"),
            QStringLiteral("action=metal_layer transaction=%1 display_sync=%2 drawable_count=%3")
                .arg(layer.presentsWithTransaction ? 1 : 0)
                .arg(layer.displaySyncEnabled ? 1 : 0)
                .arg(layer.maximumDrawableCount));
    }

    void refreshRequest()
    {
        double rate = 0.0;
        if (window_ != nullptr && window_->isVisible() && window_->isExposed()
            && window_->visibility() != QWindow::Minimized) {
            for (const auto& request : requests_) rate = qMax(rate, request.rate);
        }
        if (rate == activeRate_) return;
        stop();
        if (rate <= 0.0 || window_ == nullptr) return;
        activity_ = [NSProcessInfo.processInfo beginActivityWithOptions:
            NSActivityUserInteractive | NSActivityLatencyCritical
            reason:@"MiaCode interactive visual session"];
        if (@available(macOS 14.0, *)) {
            auto* view = (__bridge NSView*)reinterpret_cast<void*>(window_->winId());
            target_ = [MiaCodeDisplayLinkTarget new];
            target_.tick = ^{};
            displayLink_ = [view displayLinkWithTarget:target_ selector:@selector(displayLinkTick:)];
            const double maximum = maximumRefreshRate();
            const float requested = static_cast<float>(maximum > 0.0 ? qMin(rate, maximum) : rate);
            const float minimum = requested > 60.0F ? qMax(60.0F, requested * 2.0F / 3.0F)
                                                     : requested;
            displayLink_.preferredFrameRateRange = CAFrameRateRangeMake(
                minimum, requested, requested);
            [displayLink_ addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        }
        activeRate_ = rate;
        debug_log::appendLine(debug_log::Channel::Runtime, QStringLiteral("window/presentation"),
            QStringLiteral("action=frame_rate_request target_fps=%1 display_link=%2 "
                           "activity=%3 drives_updates=0")
                .arg(rate).arg(displayLink_ != nil ? 1 : 0).arg(activity_ != nil ? 1 : 0));
    }

    void stop()
    {
        if (@available(macOS 14.0, *)) {
            [displayLink_ invalidate];
            displayLink_ = nil;
            target_.tick = nil;
            target_ = nil;
        }
        if (activity_ != nil) {
            [NSProcessInfo.processInfo endActivity:activity_];
            activity_ = nil;
        }
        activeRate_ = 0.0;
    }

    struct Request { double rate; QMetaObject::Connection destroyed; };
    QPointer<QQuickWindow> window_;
    QHash<QObject*, Request> requests_;
    double activeRate_ = 0.0;
    id<NSObject> activity_ = nil;
    CADisplayLink* displayLink_ = nil;
    MiaCodeDisplayLinkTarget* target_ = nil;
    std::mutex metalMutex_;
    MiaCodeMetalPresentationState* metalState_ = nil;
    std::atomic<bool> observerReady_{false};
};

} // namespace

std::shared_ptr<WindowPresentation> windowPresentation(QQuickWindow* window)
{
    if (window == nullptr) return {};
    static QHash<QQuickWindow*, std::weak_ptr<MacWindowPresentation>> controllers;
    if (auto controller = controllers.value(window).lock()) return controller;
    auto controller = std::make_shared<MacWindowPresentation>(window);
    controllers.insert(window, controller);
    QObject::connect(window, &QObject::destroyed, [window, controller] {
        controller->shutdown();
        controllers.remove(window);
    });
    return controller;
}

} // namespace miacode::quick
