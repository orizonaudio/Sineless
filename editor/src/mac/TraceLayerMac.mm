#include "TraceLayerMac.h"

#include "MetalHandoff.h"
#include "MetalTraceRenderer.h"
#include "UniqueClassName.h"
#include "editor/TraceLayerCore.h"

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <objc/message.h>
#include <objc/runtime.h>
#include <utility>

namespace orizon::editor {

namespace {

// MTLCommandBufferErrorDeviceRemoved, by its value: the SDK deprecates the name (it cannot occur on
// Apple silicon) and the build treats warnings as errors.
constexpr long kDeviceRemoved = 11;
// How long destroying the layer waits for its thread to finish; past that the thread finishes on
// its own, holding what it uses, and calls nothing of the editor's.
constexpr std::int64_t kStopWaitNanos = 2'000'000'000;

// What the main thread, the render thread and Metal's completion handlers share: the sequence
// every native layer runs (TraceLayerCore) and the Metal surface it draws into. The render thread
// keeps it alive while it runs.
struct Shared final : TraceLayerCore::Surface, std::enable_shared_from_this<Shared>
{
    Shared(engine::FramePacing& pacing, TraceLayer::Hooks hooks)
        : core(pacing, std::move(hooks), *this,
               {.failureSecondsBeforeLost = TraceLayer::kFailureSecondsBeforeLost})
    {}

    Drawn draw(const Drawing& drawing) override;
    void lost() override;

    TraceLayerCore core;

    std::atomic<double> pixelRatio{1.0};
    std::atomic<long> failCode{-1};
    std::atomic<bool> refuseTargets{false};
    std::atomic<bool> stalled{false};
    std::atomic<int> refuseDrawables{0};
    std::atomic<double> holdCommit{0.0};
    // A picture's commands failed on the GPU. Set on Metal's thread, which can still be running a
    // picture's handler after the render thread let the renderer go, so it is the render thread
    // that tells the renderer, before it draws the next picture.
    std::atomic<bool> pictureFailed{false};

    // Set before the render thread signals that it has started.
    CFRunLoopRef runLoop = nullptr;
    dispatch_semaphore_t started = dispatch_semaphore_create(0);
    dispatch_semaphore_t finished = dispatch_semaphore_create(0);

    // Render thread only.
    id<MTLCommandQueue> queue = nil;
    std::unique_ptr<MetalTraceRenderer> renderer;
    // The view's display link and its target, made on the main thread before the render thread
    // starts and used on the render thread from then on; and the layer it draws into, read there
    // for its drawables only.
    CADisplayLink* link = nil;
    id target = nil;
    CAMetalLayer* layer = nil;
    bool exit = false;

    ~Shared()
    {
        if (runLoop != nullptr) {
            CFRelease(runLoop);
        }
    }
};

// Native drawing stopped for good: reported once, on the main thread, unless the layer is gone.
void Shared::lost()
{
    const std::weak_ptr<Shared> weak = weak_from_this();
    dispatch_async(dispatch_get_main_queue(), ^{
      if (const auto alive = weak.lock()) {
          alive->core.reportLost();
      }
    });
}

// Runs `block` on the render thread, between callbacks. The core's own calls do nothing once the
// layer has stopped. `state` comes by value: the block captures it, and it would capture a C++
// reference as a reference.
// NOLINTNEXTLINE(performance-unnecessary-value-param)
void perform(std::shared_ptr<Shared> state, void (^block)(Shared& shared))
{
    CFRunLoopPerformBlock(state->runLoop, kCFRunLoopDefaultMode, ^{
      block(*state);
    });
    CFRunLoopWakeUp(state->runLoop);
}

// A command buffer finished (Metal's thread). Persistent errors stop native drawing at once; any
// other error does once buffers have failed for kFailureSecondsBeforeLost, and meanwhile the
// picture is drawn again at the next callback (TraceLayerCore::completed).
void completed(const std::shared_ptr<Shared>& shared, id<MTLCommandBuffer> buffer)
{
    const long injected = shared->failCode.load();
    const long code = injected >= 0                                  ? injected
                      : buffer.status == MTLCommandBufferStatusError ? buffer.error.code
                                                                     : -1;
    if (code < 0) {
        shared->core.gpuTime(buffer.GPUEndTime - buffer.GPUStartTime);
        shared->core.completed(TraceLayerCore::Outcome::kDone);
        return;
    }
    // What the picture left in the renderer's kept layer is unknown: the next is drawn afresh.
    shared->pictureFailed.store(true);
    const bool persistent = code == kDeviceRemoved || code == MTLCommandBufferErrorAccessRevoked ||
                            code == MTLCommandBufferErrorNotPermitted;
    shared->core.completed(persistent ? TraceLayerCore::Outcome::kGone
                                      : TraceLayerCore::Outcome::kFailed);
}

// A picture, drawn into a drawable taken for it (render thread, inside the core's refresh). With
// every drawable in use the layer waits up to a second and gives none (a stalled GPU or window
// server): the next callback draws the picture.
TraceLayerCore::Surface::Drawn Shared::draw(const Drawing& drawing)
{
    id<CAMetalDrawable> drawable = nil;
    if (refuseDrawables.load() > 0) {
        refuseDrawables.fetch_sub(1);
    } else {
        drawable = [layer nextDrawable];
    }
    if (drawable == nil) {
        return {.result = Result::kNoneFree};
    }
    if (refuseTargets.exchange(false)) {
        renderer->refuseCoverageTargetsForTesting(true);
    }
    if (pictureFailed.exchange(false)) {
        renderer->pictureFailed();
    }
    id<MTLCommandBuffer> buffer = [queue commandBuffer];
    const auto result = renderer->encode(buffer, drawable.texture, drawing.frame, *drawing.view,
                                         pixelRatio.load(), true, drawing.barcode);
    if (result != MetalTraceRenderer::Result::kDrawn) {
        return {.result = Result::kFailedForGood};
    }
    // At once: the window server shows it at the first refresh whose deadline the GPU's work
    // makes, two refreshes after the callback, or three from a picture that missed it, until a
    // callback draws nothing (DelayReturn).
    [buffer presentDrawable:drawable];
    const std::weak_ptr<Shared> weak = weak_from_this();
    // When it reaches the screen, or 0.0 if dropped: the core counts it against the display's
    // period as it was when drawn and against the target of the callback that drew it.
    const TraceLayerCore::Picture picture = drawing.picture;
    [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
      handlerRuns(shown);
      if (const auto alive = weak.lock()) {
          alive->core.presented(picture, shown.presentedTime);
      }
    }];
    handlerAdded(drawable);
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
      handlerRuns(done);
      if (const auto alive = weak.lock()) {
          completed(alive, done);
      }
    }];
    handlerAdded(buffer);
    if (const double hold = holdCommit.exchange(0.0); hold > 0.0) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<std::int64_t>(hold * 1e9)),
                       dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
                         [buffer commit];
                       });
    } else {
        [buffer commit];
    }
    const MetalTraceRenderer::Work work = renderer->work();
    return {.result = Result::kSubmitted,
            .width = drawable.texture.width,
            .height = drawable.texture.height,
            .traces = {.whole = work.whole, .parts = work.parts, .partColumns = work.partColumns}};
}

// One display link callback (render thread): the core steps the clock, draws the newest frame
// and trace view when either changed, and says when to ask for the next shown refresh's frame.
// `target`: the link's target time, the next refresh's.
void callback(const std::shared_ptr<Shared>& shared, double target)
{
    Shared& s = *shared;
    if (s.stalled.load()) {
        return;
    }
    // When this callback ran, which the request's delay counts from (its drawing included).
    const CFAbsoluteTime calledAt = CFAbsoluteTimeGetCurrent();
    const TraceLayerCore::Refreshed refreshed = s.core.refresh(target, CACurrentMediaTime());
    if (refreshed.stop) {
        s.link.paused = YES;
        return;
    }
    if (refreshed.requestAfterSeconds) {
        // Asked for just before the next callback, which draws it, so the frame is made, and
        // placed, a refresh later than at this one. On this thread's run loop, so the request
        // stays on the render thread; once stopped or lost, the core makes none.
        const std::weak_ptr<Shared> weak = shared;
        const CFAbsoluteTime due = calledAt + *refreshed.requestAfterSeconds;
        CFRunLoopTimerRef timer = CFRunLoopTimerCreateWithHandler(
            kCFAllocatorDefault, due, 0, 0, 0, ^(CFRunLoopTimerRef) {
              if (const auto alive = weak.lock()) {
                  alive->core.request(CFAbsoluteTimeGetCurrent() - due);
              }
            });
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), timer, kCFRunLoopDefaultMode);
        CFRelease(timer);
    }
}

std::optional<bool>& occlusionForTests()
{
    static std::optional<bool> occluded;
    return occluded;
}

// Whether no part of the window is on screen (behind others, minimised, on another space): the
// link pauses.
bool isOccluded(NSWindow* window)
{
    return occlusionForTests().value_or((window.occlusionState & NSWindowOcclusionStateVisible) ==
                                        0);
}

// ----- Objective-C classes, made at run time with names unique to this binary -----

const char kOwnerKeyTag = 0;
const void* const kOwnerKey = &kOwnerKeyTag;

class LayerMac;

template <typename Owner> Owner* ownerOf(id object)
{
    NSValue* value = objc_getAssociatedObject(object, kOwnerKey);
    return static_cast<Owner*>(value.pointerValue);
}

void setOwner(id object, void* owner)
{
    objc_setAssociatedObject(object, kOwnerKey,
                             owner != nullptr ? [NSValue valueWithPointer:owner] : nil,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

void step(id self, SEL /*cmd*/, CADisplayLink* link)
{
    // The render thread's own reference, held for as long as the link exists.
    if (auto* shared = ownerOf<std::shared_ptr<Shared>>(self)) {
        callback(*shared, link.targetTimestamp);
    }
}

Class targetClass()
{
    static Class cls = [] {
        Class created =
            objc_allocateClassPair([NSObject class], uniqueClassName("TraceLinkTarget").c_str(), 0);
        // void step:(CADisplayLink*)link
        class_addMethod(created, @selector(step:), reinterpret_cast<IMP>(&step), "v@:@");
        objc_registerClassPair(created);
        return created;
    }();
    return cls;
}

class LayerMac final : public TraceLayer
{
public:
    LayerMac(NSView* container, NSView* above, engine::FramePacing& pacing, Hooks hooks);
    ~LayerMac() override;
    LayerMac(const LayerMac&) = delete;
    LayerMac& operator=(const LayerMac&) = delete;

    [[nodiscard]] NSView* view() const override { return layerView; }
    void setTraceView(const TraceView& view) override;
    void layout() override;
    void setPageShown(bool shown) override;
    [[nodiscard]] bool lost() const override { return shared->core.lost(); }
    [[nodiscard]] Stats statsForTesting() const override { return shared->core.stats(); }
    void failCommandBuffersForTesting(std::optional<long> code) override
    {
        shared->failCode.store(code.value_or(-1));
    }
    void refuseCoverageTargetsForTesting() override { shared->refuseTargets.store(true); }
    void refuseDrawablesForTesting(int count) override { shared->refuseDrawables.store(count); }
    void holdCommitForTesting(double seconds) override { shared->holdCommit.store(seconds); }
    void stallForTesting(bool stalled) override { shared->stalled.store(stalled); }

    void windowChanged();

private:
    void update();
    void apply(const TraceLayerCore::Shown& shown);
    void observe(NSWindow* window);
    void stopObserving();

    NSView* container;
    NSView* layerView;
    CAMetalLayer* metalLayer;
    std::shared_ptr<Shared> shared;
    bool rectVisible = true;
    bool occluded = false;
    std::vector<id> observers;
};

CALayer* makeBackingLayer(id /*self*/, SEL /*cmd*/)
{
    return [CAMetalLayer layer];
}

NSView* hitTest(id /*self*/, SEL /*cmd*/, NSPoint /*point*/)
{
    return nil; // The page above takes every event.
}

// The container resized: the screen's rectangle from its new size, not autoresizing, so below the
// page's minimum width the layer keeps the page's layout and is clipped with it.
void resizeWithOldSuperviewSize(id self, SEL /*cmd*/, NSSize /*size*/)
{
    if (auto* owner = ownerOf<LayerMac>(self)) {
        owner->layout();
    }
}

void viewDidChangeBackingProperties(id self, SEL cmd)
{
    const struct objc_super parent = {.receiver = self, .super_class = [NSView class]};
    reinterpret_cast<void (*)(const struct objc_super*, SEL)>(objc_msgSendSuper)(&parent, cmd);
    if (auto* owner = ownerOf<LayerMac>(self)) {
        owner->layout(); // A move between a Retina and a 1x display changes no size.
    }
}

void viewDidMoveToWindow(id self, SEL cmd)
{
    const struct objc_super parent = {.receiver = self, .super_class = [NSView class]};
    reinterpret_cast<void (*)(const struct objc_super*, SEL)>(objc_msgSendSuper)(&parent, cmd);
    if (auto* owner = ownerOf<LayerMac>(self)) {
        owner->windowChanged();
    }
}

Class layerViewClass()
{
    static Class cls = [] {
        Class created =
            objc_allocateClassPair([NSView class], uniqueClassName("TraceLayerView").c_str(), 0);
        const auto add = [&](SEL selector, IMP implementation) {
            class_addMethod(
                created, selector, implementation,
                method_getTypeEncoding(class_getInstanceMethod([NSView class], selector)));
        };
        add(@selector(makeBackingLayer), reinterpret_cast<IMP>(&makeBackingLayer));
        add(@selector(hitTest:), reinterpret_cast<IMP>(&hitTest));
        add(@selector(resizeWithOldSuperviewSize:),
            reinterpret_cast<IMP>(&resizeWithOldSuperviewSize));
        add(@selector(viewDidChangeBackingProperties),
            reinterpret_cast<IMP>(&viewDidChangeBackingProperties));
        add(@selector(viewDidMoveToWindow), reinterpret_cast<IMP>(&viewDidMoveToWindow));
        objc_registerClassPair(created);
        return created;
    }();
    return cls;
}

LayerMac::LayerMac(NSView* container, NSView* above, engine::FramePacing& pacing, Hooks hooks)
    : container(container), shared(std::make_shared<Shared>(pacing, std::move(hooks)))
{
    layerView = [[layerViewClass() alloc] initWithFrame:NSZeroRect];
    layerView.wantsLayer = YES;
    metalLayer = static_cast<CAMetalLayer*>(layerView.layer);
    metalLayer.device = MTLCreateSystemDefaultDevice();
    metalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    metalLayer.opaque = YES;
    // Presented from the display link's thread, never inside the main thread's transaction.
    metalLayer.presentsWithTransaction = NO;
    // Three, the default, said because the delay to the screen was measured with it: a picture that
    // missed the window server's deadline waits behind the one on screen, and every later one is
    // then shown a refresh later, steadily (AD-30); one more late picture while one waits is held
    // in nextDrawable for a few milliseconds.
    metalLayer.maximumDrawableCount = 3;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    metalLayer.colorspace = srgb;
    CGColorSpaceRelease(srgb);
    // Inside the border's curve: the page's border, drawn above, overlaps the layer's edge.
    metalLayer.cornerRadius = protocol::kScreenRadius - protocol::kScreenBorder;
    metalLayer.masksToBounds = YES;
    layerView.hidden = YES;
    // AppKit tells a subview of its superview's size changes only when it has a mask; the view
    // lays itself out from the screen's rectangle instead (resizeWithOldSuperviewSize:).
    layerView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    // The view's display link (macOS 14) follows the display the view is on, and calls back on the
    // run loop it is added to: the render thread's. Its target holds the render thread's
    // reference to what it draws with, freed as the thread ends.
    shared->layer = metalLayer;
    shared->target = [[targetClass() alloc] init];
    setOwner(shared->target, new std::shared_ptr<Shared>(shared));
    shared->link = [layerView displayLinkWithTarget:shared->target selector:@selector(step:)];
    shared->link.paused = YES;

    const std::shared_ptr<Shared> state = shared;
    CAMetalLayer* layer = metalLayer;
    NSThread* thread = [[NSThread alloc] initWithBlock:^{
      state->runLoop = CFRunLoopGetCurrent();
      CFRetain(state->runLoop);
      // A port keeps the run loop waiting while the link is paused.
      [NSRunLoop.currentRunLoop addPort:[NSMachPort port] forMode:NSDefaultRunLoopMode];
      dispatch_semaphore_signal(state->started);
      if (layer.device != nil) {
          state->queue = [layer.device newCommandQueue];
          state->renderer = MetalTraceRenderer::create(layer.device);
      }
      if (state->queue == nil || state->renderer == nullptr) {
          // Neither is expected on macOS 14: the one failure path, native graphics lost.
          state->core.failedToStart();
      } else {
          [state->link addToRunLoop:NSRunLoop.currentRunLoop forMode:NSDefaultRunLoopMode];
      }
      while (!state->exit) {
          [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:NSDate.distantFuture];
      }
      // The link holds its target until invalidated.
      [state->link invalidate];
      state->link = nil;
      delete ownerOf<std::shared_ptr<Shared>>(state->target);
      setOwner(state->target, nullptr);
      state->target = nil;
      state->layer = nil;
      state->renderer.reset(); // Waits for the GPU to finish with its buffers.
      state->queue = nil;
      dispatch_semaphore_signal(state->finished);
    }];
    thread.name = @"Sineless traces";
    thread.qualityOfService = NSQualityOfServiceUserInteractive;
    [thread start];
    dispatch_semaphore_wait(shared->started, DISPATCH_TIME_FOREVER);
    // Added once its thread runs: moving into the window already calls back.
    setOwner(layerView, this);
    [container addSubview:layerView positioned:NSWindowBelow relativeTo:above];
    windowChanged();
}

LayerMac::~LayerMac()
{
    shared->core.stop();
    stopObserving();
    setOwner(layerView, nullptr);
    const std::shared_ptr<Shared> state = shared;
    CFRunLoopPerformBlock(state->runLoop, kCFRunLoopDefaultMode, ^{
      state->exit = true;
      CFRunLoopStop(CFRunLoopGetCurrent());
    });
    CFRunLoopWakeUp(state->runLoop);
    dispatch_semaphore_wait(state->finished, dispatch_time(DISPATCH_TIME_NOW, kStopWaitNanos));
    [layerView removeFromSuperview];
}

void LayerMac::setTraceView(const TraceView& view)
{
    apply(shared->core.setTraceView(view));
}

void LayerMac::setPageShown(bool shown)
{
    apply(shared->core.setPageShown(shown));
}

void LayerMac::layout()
{
    const NSSize size = container.bounds.size;
    const ScreenRect rect = ScreenRect::of(size.width, size.height);
    NSWindow* window = layerView.window;
    const double scale =
        window != nil ? window.backingScaleFactor : NSScreen.mainScreen.backingScaleFactor;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    // From the top on the page; AppKit's origin is at the bottom unless the container is flipped.
    const double y = container.isFlipped ? rect.y : size.height - rect.y - rect.height;
    layerView.frame = NSMakeRect(rect.x, y, rect.width, rect.height);
    metalLayer.contentsScale = scale;
    // As the page sizes its canvas: the screen's size in device pixels, rounded.
    metalLayer.drawableSize = CGSizeMake(std::max(1.0, std::round(rect.width * scale)),
                                         std::max(1.0, std::round(rect.height * scale)));
    [CATransaction commit];
    shared->pixelRatio.store(scale);
    shared->core.redraw();
    rectVisible = rect.visible;
    update();
}

void LayerMac::windowChanged()
{
    NSWindow* window = layerView.window;
    observe(window);
    occluded = window != nil && isOccluded(window);
    if (window.screen != nil) {
        const double rate = static_cast<double>(window.screen.maximumFramesPerSecond);
        perform(shared, ^(Shared& state) {
          state.core.displayChanged(rate);
        });
    }
    layout();
}

void LayerMac::stopObserving()
{
    for (id observer : observers) {
        [NSNotificationCenter.defaultCenter removeObserver:observer];
    }
    observers.clear();
}

void LayerMac::observe(NSWindow* window)
{
    stopObserving();
    if (window == nil) {
        return;
    }
    // Owned by the layer and removed before it goes: the blocks never outlive it.
    LayerMac* self = this;
    observers.push_back([NSNotificationCenter.defaultCenter
        addObserverForName:NSWindowDidChangeOcclusionStateNotification
                    object:window
                     queue:nil
                usingBlock:^(NSNotification* /*note*/) {
                  self->occluded = isOccluded(window);
                  self->update();
                }]);
    observers.push_back([NSNotificationCenter.defaultCenter
        addObserverForName:NSWindowDidChangeScreenNotification
                    object:window
                     queue:nil
                usingBlock:^(NSNotification* /*note*/) {
                  self->windowChanged();
                }]);
}

// Shown once the page is up and has said how to draw, at a screen taller than the chrome; the
// link runs while shown on screen, and is paused (the clock on the monotonic time) otherwise: the
// core's rule, told here where the layer is.
void LayerMac::update()
{
    apply(shared->core.setPlaced(rectVisible, layerView.window != nil && !occluded));
}

void LayerMac::apply(const TraceLayerCore::Shown& shown)
{
    layerView.hidden = !shown.visible;
    if (!shown.run) {
        return;
    }
    const bool run = *shown.run;
    perform(shared, ^(Shared& state) {
      if (state.link == nil || !state.core.running(run)) {
          return;
      }
      state.link.paused = !run;
    });
}

} // namespace

void TraceLayer::setOcclusionForTesting(std::optional<bool> occluded)
{
    occlusionForTests() = occluded;
}

std::unique_ptr<TraceLayer> TraceLayer::create(NSView* container, NSView* above,
                                               engine::FramePacing& pacing, Hooks hooks)
{
    return std::make_unique<LayerMac>(container, above, pacing, std::move(hooks));
}

} // namespace orizon::editor
