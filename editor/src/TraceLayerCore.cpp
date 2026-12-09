#include "editor/TraceLayerCore.h"

#include "protocol/Protocol.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace orizon::editor {
namespace {

constexpr unsigned kLandingBits = 8;
constexpr std::uint64_t kLandingMask = (std::uint64_t{1} << kLandingBits) - 1;

} // namespace

TraceLayerCore::TraceLayerCore(engine::FramePacing& pacing, Hooks hooks, Surface& surface,
                               Config config)
    : pacing(pacing), hooks(std::move(hooks)), surface(surface), config(std::move(config))
{}

// ----- UI thread -----

// Shown once the page is up and has said how to draw, at a screen taller than the chrome; called
// at each refresh while shown on screen, and paused (the clock on the monotonic time) otherwise.
TraceLayerCore::Shown TraceLayerCore::update()
{
    const bool visible = pageShown && viewKnown && rectVisible;
    const bool run = visible && onScreen;
    if (run == isRunning) {
        return {.visible = visible, .run = std::nullopt};
    }
    isRunning = run;
    linkRunning.store(run && !isLost.load());
    return {.visible = visible, .run = run};
}

TraceLayerCore::Shown TraceLayerCore::setTraceView(const TraceView& newest)
{
    {
        const std::scoped_lock lock(viewMutex);
        pendingView = newest;
    }
    viewKnown = true;
    return update();
}

TraceLayerCore::Shown TraceLayerCore::setPageShown(bool shown)
{
    pageShown = shown;
    if (!shown) {
        viewKnown = false; // The next page sends its own.
    }
    return update();
}

TraceLayerCore::Shown TraceLayerCore::setPlaced(bool screenVisible, bool nowOnScreen)
{
    rectVisible = screenVisible;
    onScreen = nowOnScreen;
    return update();
}

void TraceLayerCore::reportLost()
{
    {
        const std::scoped_lock lock(callbackMutex);
        if (stopped) {
            return;
        }
    }
    if (hooks.lost) {
        hooks.lost();
    }
}

void TraceLayerCore::stop()
{
    const std::scoped_lock lock(callbackMutex);
    stopped = true;
}

// ----- Any thread -----

void TraceLayerCore::redraw()
{
    redrawAsked.store(true);
}

// Native drawing stopped for good: reported once, through the surface, to the UI thread.
void TraceLayerCore::markLost()
{
    if (!isLost.exchange(true)) {
        surface.lost();
    }
}

// A draw or its completion failed: lost once they have failed for the configured time, and
// meanwhile the picture is drawn again at the next refresh.
void TraceLayerCore::failed()
{
    const std::uint64_t now = config.engineNanos();
    std::uint64_t since = 0;
    if (failingSince.compare_exchange_strong(since, now)) {
        since = now;
    }
    const auto failingFor = static_cast<double>(now - since) / 1e9;
    if (failingFor >= config.failureSecondsBeforeLost) {
        markLost();
        return;
    }
    redrawAsked.store(true);
}

void TraceLayerCore::completed(Outcome outcome)
{
    switch (outcome) {
    case Outcome::kDone:
        failingSince.store(0);
        return;
    case Outcome::kGone:
        markLost();
        return;
    case Outcome::kFailed:
        failed();
        return;
    }
}

void TraceLayerCore::gpuTime(double seconds)
{
    if (seconds > 0.0) {
        gpuNanos.fetch_add(static_cast<std::uint64_t>(seconds * 1e9));
        gpuPictures.fetch_add(1);
    }
}

// When a picture reaches the screen, or 0.0 if dropped: counted against the display's period as
// it was when drawn, and against the target of the refresh that drew it.
void TraceLayerCore::presented(const Picture& picture, double presentedSeconds)
{
    presentedCounts.add(presentedSeconds, picture.period);
    if (presentedSeconds > 0.0) {
        presentedDelay.add(presentedSeconds - picture.drawnAt);
    }
    const auto refreshes = refreshesAfterTarget(presentedSeconds, picture.target, picture.period);
    if (!refreshes) {
        return;
    }
    // The newest picture's number and landing are kept.
    const std::uint64_t value =
        (picture.number << kLandingBits) |
        std::min(static_cast<std::uint64_t>(std::max(*refreshes, 0)), kLandingMask);
    std::uint64_t newest = landed.load();
    while ((newest >> kLandingBits) < picture.number &&
           !landed.compare_exchange_weak(newest, value)) {
    }
}

TraceLayerCore::Stats TraceLayerCore::stats() const
{
    std::optional<BarcodeValues> barcode;
    if (barcodeDrawn.load()) {
        barcode =
            BarcodeValues{.picture = barcodePicture.load(), .drawnFor = barcodeDrawnFor.load()};
    }
    return {.callbacks = callbacks.load(),
            .submitted = submitted.load(),
            .shown = presentedCounts.totals(),
            .callbackToScreenSeconds = presentedDelay.medianSeconds(),
            .refusedDrawables = refusedDrawables.load(),
            .returns = returns.load(),
            .returnWaitSeconds = returnWait.load(),
            .ticksPerFrame = ticksPerFrame.load(),
            .drawnWidth = drawnWidth.load(),
            .drawnHeight = drawnHeight.load(),
            .traces = {.whole = wholeFrames.load(),
                       .parts = partFrames.load(),
                       .partColumns = partColumns.load()},
            .gpuSeconds = static_cast<double>(gpuNanos.load()) / 1e9,
            .gpuPictures = gpuPictures.load(),
            .barcode = barcode,
            .linkRunning = linkRunning.load()};
}

// ----- Render thread -----

// One display refresh: the clock steps, the newest frame and trace view are drawn when either
// changed, and the next shown refresh's frame is asked for.
TraceLayerCore::Refreshed TraceLayerCore::refresh(double target, double now,
                                                  std::optional<std::uint64_t> engineNow)
{
    const std::scoped_lock lock(callbackMutex);
    if (stopped) {
        return {};
    }
    callbacks.fetch_add(1);
    if (isLost.load()) {
        if (!lostHandled) {
            lostHandled = true;
            pacing.lose();
            linkRunning.store(false);
        }
        return {.stop = true, .requestAfterSeconds = std::nullopt};
    }
    bool changed = redrawAsked.exchange(false);
    if (hooks.takeFrame(incoming)) {
        std::swap(frame, incoming);
        haveFrame = true;
        changed = true;
    }
    {
        const std::scoped_lock viewLock(viewMutex);
        if (pendingView) {
            view = std::move(pendingView);
            pendingView.reset();
            changed = true;
        }
    }
    // Before the clock steps: a return holds the clock back at this very refresh, so the frame
    // just taken, drawn at the next refresh, is a refresh's worth on from the last picture shown.
    const bool drawing = changed && view.has_value();
    std::optional<DelayReturn::Landed> newest;
    if (const std::uint64_t value = landed.load(); value != 0) {
        newest = DelayReturn::Landed{.picture = value >> kLandingBits,
                                     .refreshes = static_cast<int>(value & kLandingMask)};
    }
    const bool comeBack = delayReturn.callback(
        {.time = target, .drawing = drawing, .lastPicture = pictures, .newest = newest});
    if (comeBack) {
        pacing.shownSooner();
    }
    const auto decision =
        pacing.callback(target, now, engineNow ? *engineNow : config.engineNanos());
    ticksPerFrame.store(pacing.ticks());
    if (comeBack) {
        // Nothing drawn: the picture waiting to be shown fills this refresh, and the next
        // refresh draws the frame kept here.
        returns.fetch_add(1);
        redrawAsked.store(true);
    } else if (drawing) {
        const std::optional<FrameView> read =
            haveFrame ? FrameView::read(frame) : std::optional<FrameView>{};
        std::optional<BarcodeValues> barcode;
        if (hooks.frameBarcode) {
            constexpr std::uint64_t kRange = std::uint64_t{1} << protocol::kBarcodeDataBits;
            const auto ticks = static_cast<std::uint64_t>(std::llround(
                target * 1000.0 * static_cast<double>(protocol::kBarcodeTicksPerMillisecond)));
            barcode = BarcodeValues{.picture = barcodePictures, .drawnFor = ticks % kRange};
        }
        const Surface::Drawn drawn =
            surface.draw({.frame = read ? &*read : nullptr,
                          .view = &*view,
                          .barcode = barcode ? &*barcode : nullptr,
                          .picture = {.number = pictures + 1,
                                      .target = target,
                                      .drawnAt = now,
                                      .period = pacing.displayPeriodSeconds()}});
        switch (drawn.result) {
        case Surface::Result::kSubmitted:
            ++pictures;
            drawnWidth.store(drawn.width);
            drawnHeight.store(drawn.height);
            wholeFrames.store(drawn.traces.whole);
            partFrames.store(drawn.traces.parts);
            partColumns.store(drawn.traces.partColumns);
            if (barcode) {
                ++barcodePictures; // A number is used up only by a picture handed over.
                barcodePicture.store(barcode->picture);
                barcodeDrawnFor.store(barcode->drawnFor);
                barcodeDrawn.store(true);
            }
            // Last: whoever sees the count go up reads this picture's size and barcode, not the
            // last's.
            submitted.fetch_add(1);
            break;
        case Surface::Result::kNoneFree:
            // The next refresh draws the picture.
            refusedDrawables.fetch_add(1);
            redrawAsked.store(true);
            delayReturn.drewNothing(pictures);
            break;
        case Surface::Result::kFailed:
            failed();
            redrawAsked.store(true);
            delayReturn.drewNothing(pictures);
            break;
        case Surface::Result::kFailedForGood:
            markLost();
            break;
        }
    }
    returnWait.store(delayReturn.waitSeconds());
    // Asked for just before the next refresh, which draws it, so the frame is made, and placed, a
    // refresh later than at this one (FramePacing::Decision::requestAfterSeconds).
    return {.stop = false,
            .requestAfterSeconds = decision.requestFrame
                                       ? std::optional<double>(decision.requestAfterSeconds)
                                       : std::nullopt};
}

// How late the request is counts as part of the frame's making (FramePacing::frameMade): a busy
// machine's late timers ask earlier too.
void TraceLayerCore::request(double lateSeconds)
{
    const std::scoped_lock lock(callbackMutex);
    if (!stopped && !isLost.load()) {
        hooks.requestFrame(
            static_cast<std::uint64_t>(std::llround(std::max(0.0, lateSeconds) * 1e9)));
    }
}

bool TraceLayerCore::running(bool run)
{
    const std::scoped_lock lock(callbackMutex);
    if (stopped || lostHandled) {
        return false;
    }
    if (run) {
        redrawAsked.store(true); // A current frame at once.
    } else {
        pacing.pause();
        presentedCounts.restart();
        presentedDelay.restart();
        delayReturn.pause();
    }
    return true;
}

void TraceLayerCore::displayChanged(double screenRateHertz)
{
    const std::scoped_lock lock(callbackMutex);
    if (stopped) {
        return;
    }
    pacing.setScreenRate(screenRateHertz);
    delayReturn.displayChanged();
}

void TraceLayerCore::failedToStart()
{
    const std::scoped_lock lock(callbackMutex);
    lostHandled = true;
    pacing.lose();
    markLost();
}

} // namespace orizon::editor
