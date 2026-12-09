#pragma once

#include "editor/DelayReturn.h"
#include "editor/FrameBarcode.h"
#include "editor/FrameView.h"
#include "editor/PresentedCounts.h"
#include "editor/TraceView.h"
#include "engine/FramePacing.h"
#include "engine/MonotonicClock.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <vector>

namespace orizon::editor {

// What a native trace layer does at each display refresh, whatever draws and presents the picture
// (AD-30): the display clock steps (FramePacing), the newest frame made for the display and the
// page's newest trace view are drawn when either changed, the frame the next shown refresh needs
// is asked for, and where pictures landed decides when to draw nothing for a refresh (DelayReturn).
// The platform's layer gives it a surface to draw into, calls it once a refresh from its render
// thread, and tells it what became of each picture.
//
// Threads. The platform has one render thread and calls from it: refresh, request, running,
// displayChanged and failedToStart. From the UI thread: setTraceView, setPageShown, setPlaced,
// reportLost and stop. From any thread, and from inside Surface::draw: redraw,
// presented, completed, lost and stats. After stop() nothing touches the pacing or the hooks; the
// render thread is ended only after it.
class TraceLayerCore
{
public:
    struct Hooks
    {
        // Render thread: the next shown refresh wants a frame (FrameFlow::requestForDisplay, and
        // the worker woken), asked for `lateNanos` after it was due: the timer fired that late.
        std::function<void(std::uint64_t lateNanos)> requestFrame;
        // Render thread: the newest frame made for the display since the last take, swapped into
        // `into`; false if none (FrameFlow::takeDisplayFrame).
        std::function<bool(std::vector<std::byte>& into)> takeFrame;
        // UI thread, at most once: native drawing stopped for good.
        std::function<void()> lost;
        // The diagnostic switch: each picture carries the frame barcode (frame-barcode.ts): its
        // number, and the target time it was drawn for.
        bool frameBarcode = false;
    };

    // How a renderer has drawn its frames' traces so far, as it counts them.
    struct TraceWork
    {
        std::uint64_t whole = 0;
        std::uint64_t parts = 0;
        std::uint64_t partColumns = 0;
    };

    // For tests and the benchmark.
    struct Stats
    {
        std::uint64_t callbacks = 0;
        // Pictures handed to the surface and presented by it.
        std::uint64_t submitted = 0;
        // What reached the screen, from the presented times the surface reports (PresentedCounts).
        PresentedCounts::Totals shown;
        // From the refresh that drew a picture to the screen, in seconds (PresentedDelay's
        // median); NaN while none has been presented since the layer last started running.
        double callbackToScreenSeconds = std::numeric_limits<double>::quiet_NaN();
        // Refreshes that had a picture to draw and nothing free to draw it into.
        std::uint64_t refusedDrawables = 0;
        // Refreshes that drew nothing on purpose, to bring the pictures back to the shorter delay
        // after a late one, and how long the later state has to last before the next
        // (DelayReturn).
        std::uint64_t returns = 0;
        double returnWaitSeconds = 0.0;
        // Refreshes each frame is shown for by design (the pacing's n, AD-12).
        int ticksPerFrame = 1;
        // The size of the picture last drawn, in device pixels.
        std::size_t drawnWidth = 0;
        std::size_t drawnHeight = 0;
        // How the frames' traces were drawn so far (PictureChange): afresh, whole, or only the
        // parts that differed from the frame before, and the pixel columns those parts spanned.
        TraceWork traces{};
        // The GPU's time for the pictures it has finished, where the platform reports it (Metal),
        // and how many they were.
        double gpuSeconds = 0.0;
        std::uint64_t gpuPictures = 0;
        // The frame barcode's values on the picture last drawn, while the switch is on.
        std::optional<BarcodeValues> barcode;
        // Whether the layer means to be called at each refresh (shown, on screen, not lost): a
        // wait with no refreshes while it does is the display's stall, not the layer's pause.
        bool linkRunning = false;
    };

    // What a picture carries from the refresh that drew it to its landing.
    struct Picture
    {
        // Counted from 1 as pictures are drawn.
        std::uint64_t number = 0;
        // The target of the refresh that drew it, when it was drawn, and the display's period
        // then (0 until measured): seconds on the platform's clock.
        double target = 0.0;
        double drawnAt = 0.0;
        double period = 0.0;
    };

    // The platform's half: where a picture is drawn and presented.
    class Surface
    {
    public:
        struct Drawing
        {
            // The newest frame, or none yet; the page's trace view; the barcode's values with the
            // switch on.
            const FrameView* frame = nullptr;
            const TraceView* view = nullptr;
            const BarcodeValues* barcode = nullptr;
            Picture picture;
        };
        enum class Result : std::uint8_t
        {
            // Drawn and handed over to be shown.
            kSubmitted,
            // Nothing was free to draw into: the next refresh draws the newest frame.
            kNoneFree,
            // It failed this time: lost only once draws or their completions have failed for
            // Config::failureSecondsBeforeLost.
            kFailed,
            // It cannot be drawn again (graphics memory refused): lost at once.
            kFailedForGood,
        };
        struct Drawn
        {
            Result result = Result::kNoneFree;
            // The picture's size in device pixels, when submitted.
            std::size_t width = 0;
            std::size_t height = 0;
            // The renderer's count of how it has drawn the traces, this picture's included.
            TraceWork traces{};
        };

        // Render thread, inside refresh().
        virtual Drawn draw(const Drawing& drawing) = 0;
        // Any thread, at most once: native drawing has stopped for good. The surface reaches the
        // UI thread and calls reportLost() there.
        virtual void lost() = 0;

    protected:
        ~Surface() = default;
    };

    struct Config
    {
        // Draws or completions failing for this long, whatever the error, stop native drawing.
        double failureSecondsBeforeLost = 0.0;
        // The engine's clock, at the instant of the call.
        std::function<std::uint64_t()> engineNanos = engine::monotonicNanos;
    };

    // `pacing`, the hooks' targets and `surface` outlive the core's last call.
    TraceLayerCore(engine::FramePacing& pacing, Hooks hooks, Surface& surface, Config config);

    // ----- UI thread -----

    struct Shown
    {
        // Whether the layer shows: the page is up, has said how to draw, and the screen is taller
        // than the chrome.
        bool visible = false;
        // Set when whether the layer is called at each refresh changed: the platform passes it to
        // running() on the render thread.
        std::optional<bool> run;
    };
    // The page's newest trace view (the first since the page was shown shows the layer).
    Shown setTraceView(const TraceView& newest);
    // The page was shown or hidden (loaded, or gone after a crash); hidden, the layer waits for
    // the next page's first trace view.
    Shown setPageShown(bool shown);
    // Where the layer is: whether the screen is taller than the chrome (ScreenRect::visible of the
    // container's size), and whether it is in a window on screen, not occluded.
    Shown setPlaced(bool screenVisible, bool nowOnScreen);
    // The surface's lost() reached the UI thread: the hook is called unless stopped.
    void reportLost();
    // No hook is called and the pacing is not touched once this returns.
    void stop();

    // ----- Render thread -----

    struct Refreshed
    {
        // Native drawing is lost: the platform stops calling at each refresh.
        bool stop = false;
        // Ask for the next frame this long from when the refresh was called: the platform calls
        // request() then, with how late it was.
        std::optional<double> requestAfterSeconds;
    };
    // One display refresh. `target`: the time of the next refresh; `now`: when this one is called;
    // both seconds on the platform's clock. `engineNow`: the engine's clock at the instant `now`
    // names. The display clock places a frame by the two together (FramePacing::callback), so they
    // must be one instant. A platform whose `now` is the moment of the call gives none, and the
    // engine's clock is read then; one whose `now` is another moment (Windows gives the grid's
    // time of the vertical blank, while its thread runs a varying while after it) gives that
    // moment's reading, or every frame would carry the lateness of its call.
    Refreshed refresh(double target, double now,
                      std::optional<std::uint64_t> engineNow = std::nullopt);
    // The request's time has come, `lateSeconds` after it was due.
    void request(double lateSeconds);
    // The layer starts or stops being called at each refresh (Shown::run). False once stopped or
    // lost: the platform then leaves its display link or wait as it is.
    [[nodiscard]] bool running(bool run);
    // The window is on another display: its rate, and the lead and the landings start again.
    void displayChanged(double screenRateHertz);
    // The surface could not be made: lost at once.
    void failedToStart();

    // ----- Any thread -----

    // The picture is stale (the layer's size or scale changed): the next refresh draws again.
    void redraw();
    // A picture reached the screen at `presentedSeconds` on the platform's clock; 0.0: it was
    // dropped.
    void presented(const Picture& picture, double presentedSeconds);
    enum class Outcome : std::uint8_t
    {
        // The picture's drawing finished.
        kDone,
        // It failed: the picture is drawn again, and lost once failing for long enough.
        kFailed,
        // The graphics device is gone or refused: lost at once.
        kGone,
    };
    void completed(Outcome outcome);
    // How long the GPU took over a picture it finished, where the platform says (any thread).
    void gpuTime(double seconds);
    // Native drawing stopped for good.
    [[nodiscard]] bool lost() const { return isLost.load(); }
    [[nodiscard]] Stats stats() const;

private:
    Shown update();
    void markLost();
    void failed();

    engine::FramePacing& pacing;
    Hooks hooks;
    Surface& surface;
    Config config;

    // Held through every render-thread call; once `stopped`, none touches the pacing or the hooks.
    std::mutex callbackMutex;
    bool stopped = false;

    std::mutex viewMutex;
    std::optional<TraceView> pendingView;

    std::atomic<bool> redrawAsked{true};
    std::atomic<bool> isLost{false};
    std::atomic<std::uint64_t> failingSince{0};
    std::atomic<bool> linkRunning{false};
    std::atomic<std::uint64_t> callbacks{0};
    std::atomic<std::uint64_t> submitted{0};
    PresentedCounts presentedCounts;
    PresentedDelay presentedDelay;
    std::atomic<std::uint64_t> refusedDrawables{0};
    // The newest picture presented: its number above its landing (refreshesAfterTarget); 0 until
    // one has been.
    std::atomic<std::uint64_t> landed{0};
    std::atomic<std::uint64_t> returns{0};
    std::atomic<double> returnWait{DelayReturn::kFirstWaitSeconds};
    std::atomic<int> ticksPerFrame{1};
    std::atomic<std::size_t> drawnWidth{0};
    std::atomic<std::size_t> drawnHeight{0};
    std::atomic<std::uint64_t> wholeFrames{0};
    std::atomic<std::uint64_t> partFrames{0};
    std::atomic<std::uint64_t> partColumns{0};
    std::atomic<std::uint64_t> gpuNanos{0};
    std::atomic<std::uint64_t> gpuPictures{0};
    // The frame barcode on the picture last drawn.
    std::atomic<bool> barcodeDrawn{false};
    std::atomic<std::uint64_t> barcodePicture{0};
    std::atomic<std::uint64_t> barcodeDrawnFor{0};

    // Render thread only.
    bool lostHandled = false;
    // When to draw nothing for a refresh, so the pictures come a refresh sooner again, and the
    // pictures drawn so far, numbered from 1.
    DelayReturn delayReturn;
    std::uint64_t pictures = 0;
    // The frame barcode: pictures drawn since the layer was made.
    std::uint64_t barcodePictures = 0;
    std::vector<std::byte> frame;
    std::vector<std::byte> incoming;
    bool haveFrame = false;
    std::optional<TraceView> view;

    // UI thread only.
    bool pageShown = false;
    bool viewKnown = false;
    bool rectVisible = true;
    bool onScreen = false;
    bool isRunning = false;
};

} // namespace orizon::editor
