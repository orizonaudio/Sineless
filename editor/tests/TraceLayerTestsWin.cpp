#include "TracePictures.h"
#include "editor/TraceView.h"
#include "engine/FramePacing.h"
#include "engine/MonotonicClock.h"
#include "win/TraceLayerWin.h"

// clang-format off
#define NOMINMAX
#include <windows.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

// The Windows counterpart of TraceLayerTests.mm, for what the Windows layer does itself: where its
// window and picture go, its swap chain's slot, its graphics device, its wait for the display's
// vertical blanks and its threads. What every native layer does at a refresh is TraceLayerCore's,
// and its tests'.

namespace orizon::editor {
namespace {

using namespace std::chrono_literals;

bool pumpUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition() && std::chrono::steady_clock::now() < deadline) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        std::this_thread::sleep_for(2ms);
    }
    return condition();
}

void pumpFor(std::chrono::milliseconds time)
{
    pumpUntil([] { return false; }, time);
}

// ----- Where the window and the picture go -----

// A host window that follows its monitor's scale has units that are device pixels; one that
// ignores it (Live with Auto-Scale on) has units the compositor magnifies.
enum class Host : std::uint8_t
{
    kFollowsTheScale,
    kIgnoresTheScale,
};

using Placement = std::tuple<std::pair<int, int>, double, Host>;

class LayerBoxTest : public ::testing::TestWithParam<Placement>
{
protected:
    // The container's size in CSS pixels, the display's scale, and the box for them.
    [[nodiscard]] int cssWidth() const { return std::get<0>(GetParam()).first; }
    [[nodiscard]] int cssHeight() const { return std::get<0>(GetParam()).second; }
    [[nodiscard]] double ratio() const { return std::get<1>(GetParam()); }
    [[nodiscard]] bool follows() const { return std::get<2>(GetParam()) == Host::kFollowsTheScale; }
    [[nodiscard]] int pixelsWide() const
    {
        return static_cast<int>(std::lround(cssWidth() * ratio()));
    }
    [[nodiscard]] int pixelsHigh() const
    {
        return static_cast<int>(std::lround(cssHeight() * ratio()));
    }
    [[nodiscard]] LayerBox box() const
    {
        // A window that follows the scale has device pixels for units; one that ignores it has
        // CSS pixels.
        return follows() ? layerBox(pixelsWide(), pixelsWide(), pixelsHigh(), ratio())
                         : layerBox(cssWidth(), pixelsWide(), pixelsHigh(), 1.0);
    }
};

// The picture stays on the page's screen: its top left within the border's width of the screen's
// rectangle at this scale, its bottom right no further than the page's viewport is rounded up by.
// A picture further off (the wrong inset, the scale applied twice) would leave a band of the
// editor's background inside the screen's border, or hide under it.
TEST_P(LayerBoxTest, KeepsThePictureOnThePagesScreen)
{
    const LayerBox placed = box();
    const ScreenRect screen = ScreenRect::of(cssWidth(), cssHeight());
    const double left = placed.x / placed.unitsPerPixel + placed.offsetX;
    const double top = placed.y / placed.unitsPerPixel + placed.offsetY;
    EXPECT_NEAR(placed.pixelRatio, ratio(), 1e-9);
    EXPECT_NEAR(left, std::round(left), 1e-3);
    EXPECT_NEAR(top, std::round(top), 1e-3);
    EXPECT_LE(std::abs(left - screen.x * ratio()), 1.0);
    EXPECT_LE(std::abs(top - screen.y * ratio()), 1.0);
    // The viewport is up to a CSS pixel and a device pixel larger than the container.
    const double slack = ratio() + 2.0;
    const double right = left + placed.pixelsWide - (screen.x + screen.width) * ratio();
    const double bottom = top + placed.pixelsHigh - (screen.y + screen.height) * ratio();
    EXPECT_GE(right, -1.0);
    EXPECT_LE(right, slack);
    EXPECT_GE(bottom, -1.0);
    EXPECT_LE(bottom, slack);
    EXPECT_TRUE(placed.visible);
}

// The window holds the whole picture and starts less than one of its units before it: a window
// that cut the picture would hide the traces' last column or row.
TEST_P(LayerBoxTest, HoldsThePictureInsideTheWindow)
{
    const LayerBox placed = box();
    EXPECT_GE(placed.offsetX, -1e-3F);
    EXPECT_GE(placed.offsetY, -1e-3F);
    EXPECT_LT(placed.offsetX * placed.unitsPerPixel, 1.0);
    EXPECT_LT(placed.offsetY * placed.unitsPerPixel, 1.0);
    EXPECT_LE((placed.offsetX + placed.pixelsWide) * placed.unitsPerPixel, placed.width + 1e-3);
    EXPECT_LE((placed.offsetY + placed.pixelsHigh) * placed.unitsPerPixel, placed.height + 1e-3);
    if (follows()) {
        // Its units are device pixels: the window is the picture.
        EXPECT_EQ(placed.width, placed.pixelsWide);
        EXPECT_EQ(placed.height, placed.pixelsHigh);
        EXPECT_NEAR(placed.unitsPerPixel, 1.0, 1e-9);
    } else {
        // The compositor magnifies the window by the scale: the picture is drawn that much
        // smaller in it, so that it lands on device pixels.
        EXPECT_NEAR(placed.unitsPerPixel, 1.0 / ratio(), 1e-9);
    }
}

std::string placementName(const ::testing::TestParamInfo<Placement>& info)
{
    const auto& [size, ratio, host] = info.param;
    return std::to_string(size.first) + "x" + std::to_string(size.second) + "At" +
           std::to_string(static_cast<int>(std::lround(ratio * 100.0))) + "Percent" +
           (host == Host::kFollowsTheScale ? "Following" : "Ignoring");
}

INSTANTIATE_TEST_SUITE_P(
    Hosts, LayerBoxTest,
    ::testing::Combine(::testing::Values(std::pair{1100, 620}, std::pair{1280, 720},
                                         std::pair{1733, 947}, std::pair{2561, 1313}),
                       ::testing::Values(1.0, 1.25, 1.5, 1.75, 2.0, 2.25, 3.0),
                       ::testing::Values(Host::kFollowsTheScale, Host::kIgnoresTheScale)),
    placementName);

// ----- The layer in a window -----

// What the editor gives the layer: frames on request, counted.
struct Source
{
    std::mutex mutex;
    std::vector<std::byte> frame;
    // Each take hands over a new frame (as with a moving trace), or only after a request.
    std::atomic<bool> always{false};
    // Frames to hand over in all (none: no end): frozen, there is one.
    std::optional<int> limit;
    bool ready = false;
    std::atomic<int> requests{0};
    std::atomic<int> takes{0};
    std::atomic<int> losses{0};
    engine::FramePacing* pacing = nullptr;
    // While set, the display clock as each frame is asked for: where the analyzer places the
    // frame (this source is then the clock's one reader).
    bool noteClocks = false;
    std::vector<std::uint64_t> clocks;
    // The threads that asked for a frame or took one, other than the first to.
    std::atomic<DWORD> firstThread{0};
    std::atomic<int> otherThreads{0};

    void noteThread()
    {
        DWORD none = 0;
        const DWORD here = GetCurrentThreadId();
        if (!firstThread.compare_exchange_strong(none, here) && none != here) {
            ++otherThreads;
        }
    }

    // No frame after the ones taken so far, as when frozen.
    void freeze()
    {
        const std::scoped_lock lock(mutex);
        limit = takes.load();
    }

    TraceLayerWin::Hooks hooks()
    {
        return {.requestFrame =
                    [this](std::uint64_t lateNanos) {
                        pacing->frameMade(lateNanos);
                        noteThread();
                        const std::scoped_lock lock(mutex);
                        ++requests;
                        ready = true;
                        if (noteClocks) {
                            clocks.push_back(pacing->clock(engine::monotonicNanos()));
                        }
                    },
                .takeFrame =
                    [this](std::vector<std::byte>& into) {
                        noteThread();
                        const std::scoped_lock lock(mutex);
                        if ((!always && !ready) || (limit && takes.load() >= *limit)) {
                            return false;
                        }
                        ready = false;
                        ++takes;
                        into = frame;
                        return true;
                    },
                .lost = [this] { ++losses; },
                .frameBarcode = false};
    }
};

LRESULT CALLBACK plainProcedure(HWND handle, UINT message, WPARAM wide, LPARAM wider)
{
    return DefWindowProcW(handle, message, wide, wider);
}

class TraceLayerWinTest : public ::testing::Test
{
protected:
    static constexpr int kWidth = 1100;
    static constexpr int kHeight = 620;

    void SetUp() override
    {
        const nlohmann::json& entry = tracePictures().at("scenes").at(0);
        for (const std::uint8_t each : unbase64(entry.at("frame").get<std::string>())) {
            source.frame.push_back(static_cast<std::byte>(each));
        }
        const std::optional<TraceView> parsed = TraceView::parse(entry.at("traceView"));
        if (!parsed) {
            GTEST_FAIL() << "the scene's trace view does not parse";
        }
        view = *parsed;
        pacing = std::make_unique<engine::FramePacing>(60.0);
        source.pacing = pacing.get();
    }

    void TearDown() override
    {
        layer.reset();
        if (container != nullptr) {
            DestroyWindow(container);
        }
    }

    // A host's window for the editor, in the DPI awareness the host has, with the layer in it.
    void open(DPI_AWARENESS_CONTEXT awareness = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)
    {
        const DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(awareness);
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &plainProcedure;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"OrizonTraceLayerWinTest";
        RegisterClassExW(&windowClass); // Fails harmlessly once the class exists.
        container =
            CreateWindowExW(0, windowClass.lpszClassName, L"", WS_POPUP | WS_VISIBLE, 60, 60,
                            kWidth, kHeight, nullptr, nullptr, windowClass.hInstance, nullptr);
        ASSERT_NE(container, nullptr);
        // The container's units for each CSS pixel: the monitor's scale in a window that follows
        // it, one in a window that ignores it.
        scale = awareness == DPI_AWARENESS_CONTEXT_UNAWARE
                    ? 1.0
                    : static_cast<double>(GetDpiForWindow(container)) / 96.0;
        layer = TraceLayerWin::create(container, *pacing, source.hooks());
        layer->layout(kWidth, kHeight, scale);
        layer->setOnScreen(true);
        SetThreadDpiAwarenessContext(previous);
    }

    // The layer shown and drawing: the page up and its trace view sent.
    void show()
    {
        layer->setPageShown(true);
        layer->setTraceView(view);
    }

    [[nodiscard]] TraceLayerWin::Stats stats() const { return layer->statsForTesting(); }
    [[nodiscard]] std::uint64_t drawn() const { return stats().submitted; }
    [[nodiscard]] bool draws(std::uint64_t more = 5, std::chrono::milliseconds within = 5s)
    {
        const std::uint64_t before = drawn();
        return pumpUntil([&] { return drawn() >= before + more; }, within);
    }
    // What the layer has done, for a failure's message.
    [[nodiscard]] std::string state() const
    {
        const auto now = stats();
        return "refreshes " + std::to_string(now.callbacks) + ", pictures " +
               std::to_string(now.submitted) + ", none free " +
               std::to_string(now.refusedDrawables) + ", called " +
               std::to_string(static_cast<int>(now.linkRunning)) + ", lost " +
               std::to_string(static_cast<int>(layer->lost())) + ", requests " +
               std::to_string(source.requests.load()) + ", frames taken " +
               std::to_string(source.takes.load());
    }
    // The pictures stop: the frames have, and the last one has been drawn.
    void settle()
    {
        source.always = false;
        source.freeze();
        std::uint64_t last = 0;
        ASSERT_TRUE(pumpUntil(
            [&] {
                const std::uint64_t before = std::exchange(last, drawn());
                pumpFor(150ms);
                return drawn() == before;
            },
            5s))
            << state();
    }

    Source source;
    TraceView view;
    std::unique_ptr<engine::FramePacing> pacing;
    HWND container = nullptr;
    double scale = 1.0;
    std::unique_ptr<TraceLayerWin> layer;
};

// The layer's window is the lowest thing in the editor's container and takes no input: the page
// above it has every click, and what the page draws shows over the traces.
TEST_F(TraceLayerWinTest, SitsBelowEverythingElseAndTakesNoInput)
{
    open();
    // The page's window, as WebView2 adds it later.
    HWND above = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, kWidth, kHeight,
                                 container, nullptr, GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(above, nullptr);
    show();
    ASSERT_TRUE(draws()) << state();
    EXPECT_EQ(GetWindow(GetWindow(container, GW_CHILD), GW_HWNDLAST), layer->window());
    EXPECT_TRUE(IsWindowEnabled(layer->window()) == FALSE);
    POINT inside{.x = kWidth / 2, .y = kHeight / 2};
    EXPECT_EQ(ChildWindowFromPointEx(container, inside, CWP_SKIPDISABLED), above);
}

// Until the page has said how to draw, nothing shows where its screen will be: a picture drawn
// with no trace view would be a guess.
TEST_F(TraceLayerWinTest, ShowsNothingUntilThePageHasSentItsTraceView)
{
    open();
    source.always = true;
    layer->setPageShown(true);
    pumpFor(300ms);
    EXPECT_TRUE(IsWindowVisible(layer->window()) == FALSE);
    EXPECT_EQ(drawn(), 0U);
    layer->setTraceView(view);
    EXPECT_TRUE(IsWindowVisible(layer->window()) != FALSE);
    EXPECT_TRUE(draws()) << state();
}

// Frames are asked for from the layer's own thread as each refresh needs one, and each one made is
// drawn: with no request reaching the editor the traces would stand still, and one that waited
// for the host's main thread would wait with it.
TEST_F(TraceLayerWinTest, AsksForFramesAndDrawsEachOneMade)
{
    open();
    show();
    ASSERT_TRUE(draws(30)) << state();
    const int requests = source.requests.load();
    const int takes = source.takes.load();
    EXPECT_GE(requests, 25) << state();
    EXPECT_GE(takes, 25) << state();
    // A frame is drawn once: the first picture has no frame yet, and one may be on its way. A
    // refresh that found no slot free, or left its place to the picture before it, draws at the
    // next refresh the newest frame, which may be one taken since: the frame it held is not drawn.
    const TraceLayerWin::Stats counts = stats();
    EXPECT_LE(static_cast<std::uint64_t>(takes),
              drawn() + 1 + counts.refusedDrawables + counts.returns)
        << state();
    EXPECT_NE(source.firstThread.load(), GetCurrentThreadId());
    EXPECT_EQ(source.otherThreads.load(), 0);
}

// Frames are placed whole refreshes apart, by the display's vertical blanks, and not by the moment
// the layer's thread happened to run after each one: placed by that moment, every frame would
// carry its wake's lateness, and the traces would move unevenly (#316).
TEST_F(TraceLayerWinTest, PlacesFramesWholeRefreshesApartHoweverLateItsThreadRan)
{
    open();
    show();
    // Past the wakes that place the grid and the refreshes the clock measures its lead over.
    ASSERT_TRUE(draws(90)) << state();
    if (!layer->followsVerticalBlanksForTesting()) {
        GTEST_SKIP() << "this display gives no vertical blanks to wait for";
    }
    constexpr std::size_t kFrames = 300;
    {
        const std::scoped_lock lock(source.mutex);
        source.clocks.clear();
        source.noteClocks = true;
    }
    ASSERT_TRUE(pumpUntil(
        [&] {
            const std::scoped_lock lock(source.mutex);
            return source.clocks.size() >= kFrames;
        },
        15s))
        << state();
    std::vector<double> steps;
    {
        const std::scoped_lock lock(source.mutex);
        source.noteClocks = false;
        for (std::size_t index = 1; index < source.clocks.size(); ++index) {
            steps.push_back(static_cast<double>(source.clocks[index] - source.clocks[index - 1]) /
                            1e9);
        }
    }
    // The display's own period is the step most frames have; a refresh with no frame makes a step
    // of two.
    std::vector<double> sorted = steps;
    std::ranges::sort(sorted);
    const double period = sorted[sorted.size() / 2];
    // Judged on a real display only. One whose vertical blanks do not come at its mode's rate is
    // a virtual machine's, made by a timer: they come unevenly, and how evenly frames are placed
    // on them says nothing of the layer (a hosted runner's came 15.93 ms apart for a 60 or 64 Hz
    // mode, and its frames 0.12 ms off for one in twenty).
    if (const double perRefresh = period * layer->displayHertzForTesting();
        std::abs(perRefresh - 1.0) > 0.005) {
        GTEST_SKIP() << "the vertical blanks come " << period * 1000.0
                     << " ms apart on a display of " << layer->displayHertzForTesting()
                     << " Hz: not a real display's";
    }
    std::vector<double> off;
    off.reserve(steps.size());
    for (const double step : steps) {
        off.push_back(std::abs(step - std::max(1.0, std::round(step / period)) * period));
    }
    std::ranges::sort(off);
    const double worstOfMost = off[off.size() * 95 / 100];
    std::cout << "frames placed " << period * 1000.0 << " ms apart; off by "
              << off[off.size() / 2] * 1000.0 << " ms at the median, " << worstOfMost * 1000.0
              << " ms at the 95th percentile, " << off.back() * 1000.0 << " ms at most\n";
    // A tenth of a millisecond for nineteen frames in twenty: the wakes themselves are later
    // than that for more than one in twenty.
    EXPECT_LT(worstOfMost, 0.0001);
}

// Once a refresh, at the display's own rate: twice would draw each frame late or twice, half would
// halve the motion.
TEST_F(TraceLayerWinTest, IsCalledOnceForEachRefreshOfItsDisplay)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws(30)) << state();
    const double hertz = layer->displayHertzForTesting();
    const std::uint64_t before = stats().callbacks;
    const auto started = std::chrono::steady_clock::now();
    pumpFor(1000ms);
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const double rate = static_cast<double>(stats().callbacks - before) / elapsed;
    EXPECT_GT(rate, hertz * 0.6) << state();
    EXPECT_LT(rate, hertz * 1.2) << state();
}

// While the editor is not on screen (its host window closed or minimised) the layer is not
// called and asks for nothing; back on screen, the traces go on.
TEST_F(TraceLayerWinTest, RestsWhileTheEditorIsOffScreen)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    layer->setOnScreen(false);
    ASSERT_TRUE(pumpUntil([&] { return !stats().linkRunning; }, 2s));
    pumpFor(100ms); // A refresh already on its way.
    const auto resting = stats();
    const int requests = source.requests.load();
    pumpFor(400ms);
    EXPECT_EQ(stats().callbacks, resting.callbacks);
    EXPECT_EQ(stats().submitted, resting.submitted);
    EXPECT_EQ(source.requests.load(), requests);
    layer->setOnScreen(true);
    EXPECT_TRUE(draws()) << state();
}

// With the traces frozen the one picture stays; when the editor is resized it is drawn again at
// the new size, though no new frame comes.
TEST_F(TraceLayerWinTest, DrawsTheFrozenPictureAgainAtANewSize)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    settle();
    const std::uint64_t before = drawn();
    const LayerBox old = layer->boxForTesting();
    SetWindowPos(container, nullptr, 0, 0, kWidth + 240, kHeight + 130,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    layer->layout(kWidth + 240, kHeight + 130, scale);
    const LayerBox grown = layer->boxForTesting();
    ASSERT_GT(grown.pixelsWide, old.pixelsWide);
    ASSERT_TRUE(pumpUntil([&] { return drawn() > before; }, 2s)) << state();
    EXPECT_EQ(stats().drawnWidth, static_cast<std::size_t>(grown.pixelsWide));
    EXPECT_EQ(stats().drawnHeight, static_cast<std::size_t>(grown.pixelsHigh));
    pumpFor(300ms);
    EXPECT_EQ(drawn(), before + 1) << "one picture for the one frame";
}

// In a host window that ignores its monitor's scale (Live with Auto-Scale on), the picture is
// still drawn at the display's own pixels, not at the window's fewer units magnified.
TEST_F(TraceLayerWinTest, DrawsAtTheDisplaysPixelsInAHostWindowThatIgnoresItsScale)
{
    open(DPI_AWARENESS_CONTEXT_UNAWARE);
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    // The compositor magnifies such a window by the system's scale: its size in device pixels,
    // which only a thread that follows the scale is told.
    const DPI_AWARENESS_CONTEXT previous =
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RECT pixels{};
    GetClientRect(container, &pixels);
    ASSERT_EQ(pixels.right, std::lround(kWidth * static_cast<double>(GetDpiForSystem()) / 96.0));
    const LayerBox expected = layerBox(kWidth, pixels.right, pixels.bottom, 1.0);
    EXPECT_EQ(stats().drawnWidth, static_cast<std::size_t>(expected.pixelsWide));
    EXPECT_EQ(stats().drawnHeight, static_cast<std::size_t>(expected.pixelsHigh));
    // And the window covers the picture on the screen: its box in the display's pixels.
    RECT placed{};
    GetWindowRect(layer->window(), &placed);
    SetThreadDpiAwarenessContext(previous);
    EXPECT_GE(placed.right - placed.left, expected.pixelsWide);
    EXPECT_GE(placed.bottom - placed.top, expected.pixelsHigh);
}

// When the swap chain has no slot free in time for a picture, the picture is drawn at the next
// refresh that has one, even with no new frame: the traces do not stay a frame behind. The slot
// held is waited for as the swap chain's is, so the wait's own limit is what ends it: a wait with
// no limit would hold the layer's thread, and the traces, for as long as the compositor held it.
TEST_F(TraceLayerWinTest, DrawsThePictureAtTheNextRefreshWhenNoSlotWasFree)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    settle();
    const auto before = stats();
    layer->holdSlotForTesting(3);
    layer->layout(kWidth, kHeight, scale); // The picture is stale: drawn again.
    ASSERT_TRUE(pumpUntil([&] { return drawn() > before.submitted; }, 2s)) << state();
    EXPECT_EQ(stats().refusedDrawables, before.refusedDrawables + 3);
    pumpFor(300ms);
    EXPECT_EQ(drawn(), before.submitted + 1);
}

// A graphics device removed while the editor is open (a driver update, a reset) is made again:
// the traces go on and nothing is reported. Whichever finds it gone first: presenting a picture,
// or the renderer, whose buffers and coverage targets a removed device refuses as one short of
// memory does; the device itself says it was removed.
TEST_F(TraceLayerWinTest, MakesItsGraphicsDeviceAgainAfterItIsRemoved)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    {
        SCOPED_TRACE("found when presenting");
        layer->removeDeviceForTesting();
        EXPECT_TRUE(draws(30)) << state();
        EXPECT_FALSE(layer->lost());
        EXPECT_EQ(source.losses.load(), 0);
    }
    {
        SCOPED_TRACE("found by the renderer");
        // The device made again after this present makes its buffers afresh, and is refused.
        const int failures = layer->rendererFailuresForTesting();
        layer->reportDeviceRemovedForTesting(true);
        layer->refuseGraphicsMemoryForTesting(true);
        layer->removeDeviceForTesting();
        ASSERT_TRUE(
            pumpUntil([&] { return layer->rendererFailuresForTesting() >= failures + 2; }, 2s))
            << state();
        layer->refuseGraphicsMemoryForTesting(false);
        layer->reportDeviceRemovedForTesting(false);
        EXPECT_TRUE(draws(30)) << state();
        EXPECT_FALSE(layer->lost());
        EXPECT_EQ(source.losses.load(), 0);
    }
}

// The renderer keeps the traces it drew and draws again only those that changed: a frame that
// comes again as it was draws none of its traces afresh. A device removed and made again has kept
// nothing, so the frame after it is drawn afresh.
TEST_F(TraceLayerWinTest, DrawsTheTracesAfreshOnlyWhenNothingOfThemIsKept)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws(10)) << state();
    const TraceLayerCore::TraceWork first = stats().traces;
    ASSERT_GE(first.whole, 1U) << state();
    ASSERT_TRUE(draws(10)) << state();
    const TraceLayerCore::TraceWork again = stats().traces;
    EXPECT_EQ(again.whole, first.whole) << "the same frame's traces drawn afresh";
    EXPECT_GT(again.parts, first.parts);
    EXPECT_EQ(again.partColumns, first.partColumns) << "columns of the same frame drawn again";
    layer->removeDeviceForTesting();
    EXPECT_TRUE(pumpUntil([&] { return stats().traces.whole > again.whole; }, 2s)) << state();
    EXPECT_FALSE(layer->lost());
}

// Graphics memory refused to a device that works stops native drawing at once, and the editor is
// told so, to say what to do: drawn again and again, the picture would be refused every time, for
// as long as the failures last before the layer gives up.
TEST_F(TraceLayerWinTest, StopsForGoodWhenGraphicsMemoryIsRefused)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    const int failures = layer->rendererFailuresForTesting();
    layer->refuseGraphicsMemoryForTesting(true);
    layer->removeDeviceForTesting(); // Its buffers are made afresh, and refused.
    EXPECT_TRUE(pumpUntil([&] { return source.losses.load() > 0; },
                          std::chrono::milliseconds(std::lround(
                              TraceLayerWin::kFailureSecondsBeforeLost * 1000.0 / 5.0))))
        << state();
    EXPECT_TRUE(layer->lost());
    EXPECT_EQ(layer->rendererFailuresForTesting(), failures + 1) << "not drawn again once lost";
    layer->refuseGraphicsMemoryForTesting(false);
    pumpFor(300ms);
    EXPECT_EQ(source.losses.load(), 1);
}

// Dragged to another monitor, the editor is drawn for that one: the display clock takes its rate
// (a display above 95 Hz shows each frame for two refreshes), and the picture is laid out and
// drawn again, since the new monitor's scale may differ and no host says so to a window that
// ignores its scale. Left on the old monitor's rate the traces would judder for as long as the
// editor stayed open.
TEST_F(TraceLayerWinTest, FollowsTheEditorToAnotherDisplay)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    settle();
    // A display on the other side of 95 Hz from the one the test runs on.
    const int ticks = stats().ticksPerFrame;
    const double other = ticks == 1 ? 144.0 : 60.0;
    const std::uint64_t before = drawn();
    layer->moveToDisplayForTesting(other);
    EXPECT_TRUE(pumpUntil([&] { return layer->displayHertzForTesting() == other; }, 3s));
    EXPECT_TRUE(pumpUntil([&] { return stats().ticksPerFrame != ticks; }, 3s)) << state();
    EXPECT_TRUE(pumpUntil([&] { return drawn() > before; }, 3s))
        << "the frozen picture is not drawn again for the new display: " << state();
}

// A device that takes a while to come back (the driver is being replaced) is waited for: the
// traces go on when it does.
TEST_F(TraceLayerWinTest, WaitsForADeviceThatComesBackLater)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    layer->failDeviceCreationForTesting(true);
    layer->removeDeviceForTesting();
    pumpFor(std::chrono::milliseconds(
        std::lround(TraceLayerWin::kFailureSecondsBeforeLost * 1000.0 / 2.0)));
    EXPECT_FALSE(layer->lost()) << state();
    layer->failDeviceCreationForTesting(false);
    EXPECT_TRUE(draws(30)) << state();
    EXPECT_EQ(source.losses.load(), 0);
}

// A device that cannot be made again stops native drawing for good: the editor is told once, on
// its own thread, and asked for nothing more.
TEST_F(TraceLayerWinTest, StopsForGoodWhenItsDeviceCannotBeMadeAgain)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    layer->failDeviceCreationForTesting(true);
    layer->removeDeviceForTesting();
    ASSERT_TRUE(
        pumpUntil([&] { return source.losses.load() > 0; },
                  std::chrono::milliseconds(
                      std::lround(TraceLayerWin::kFailureSecondsBeforeLost * 1000.0) + 3000)))
        << state();
    EXPECT_TRUE(layer->lost());
    pumpFor(100ms); // A request already on its way.
    const int requests = source.requests.load();
    const std::uint64_t pictures = drawn();
    layer->failDeviceCreationForTesting(false);
    pumpFor(400ms);
    EXPECT_EQ(source.losses.load(), 1);
    EXPECT_EQ(source.requests.load(), requests);
    EXPECT_EQ(drawn(), pictures) << "lost for good: not started again";
}

// Where the layer's window or composition cannot be made at all, the editor is told once its page
// is up, which shows the message; once only, whatever the page does next.
TEST_F(TraceLayerWinTest, SaysOnceThatItCouldNotStart)
{
    TraceLayerWin::failStartForTesting(true);
    open();
    TraceLayerWin::failStartForTesting(false);
    EXPECT_TRUE(layer->lost());
    EXPECT_EQ(source.losses.load(), 0) << "before the page is up there is nowhere to say it";
    layer->setPageShown(true);
    EXPECT_EQ(source.losses.load(), 1);
    layer->setTraceView(view);
    layer->setPageShown(false);
    layer->setPageShown(true);
    layer->layout(kWidth + 100, kHeight, scale);
    pumpFor(300ms);
    EXPECT_EQ(source.losses.load(), 1);
    EXPECT_EQ(drawn(), 0U);
    EXPECT_EQ(source.requests.load(), 0);
}

// With no display to wait on (asleep, or gone: the wait returns at once or fails), the traces
// still move at about the display's rate, and the wait is not spun on; when the display is back
// the layer follows it again.
TEST_F(TraceLayerWinTest, GoesOnAtAboutTheDisplaysRateWithNoVerticalBlanksToWaitFor)
{
    open();
    source.always = true;
    show();
    ASSERT_TRUE(draws()) << state();
    const double hertz = layer->displayHertzForTesting();
    for (const bool returnsAtOnce : {true, false}) {
        SCOPED_TRACE(returnsAtOnce ? "the wait returns at once" : "the wait fails");
        layer->faultVerticalBlankWaitForTesting(returnsAtOnce);
        pumpFor(200ms);
        const auto before = stats();
        const std::uint64_t wakesBefore = layer->wakesForTesting();
        const auto started = std::chrono::steady_clock::now();
        pumpFor(1000ms);
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        const auto after = stats();
        const double rate = static_cast<double>(after.callbacks - before.callbacks) / elapsed;
        // A sleep of a refresh wakes up to a timer tick late (15.6 ms): half the rate at worst.
        EXPECT_GT(rate, hertz * 0.4) << state();
        EXPECT_LT(rate, hertz * 1.2) << state();
        EXPECT_GT(after.submitted, before.submitted + 10) << state();
        // The waiting thread itself comes round no faster: spinning, it would take a core at the
        // highest priority for as long as the display slept.
        EXPECT_LT(static_cast<double>(layer->wakesForTesting() - wakesBefore) / elapsed,
                  hertz * 1.2);
    }
    layer->faultVerticalBlankWaitForTesting(std::nullopt);
    EXPECT_TRUE(draws(30)) << state();
    EXPECT_FALSE(layer->lost());
}

// Opened and closed again and again, as an editor is while its user works: a layer that left its
// threads, its events or its graphics device behind would add handles to the host at every close.
// The layer that draws does so on the software device: a hardware driver may keep handles of its
// own for shaders that have drawn, after they and their device are released (Intel's kept one
// event for each pair of shaders, measured with a single triangle and no code of the layer's,
// 2026-12-08), and those are not the layer's to give back.
class TraceLayerWinLeakTest : public TraceLayerWinTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(TraceLayerWinLeakTest, LeavesNoHandlesBehind)
{
    constexpr int kCycles = 30;
    DWORD handlesAtStart = 0;
    TraceLayerWin::useSoftwareDevicesForTesting(true);
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        if (cycle == 3) { // After the graphics driver's one-time setup.
            GetProcessHandleCount(GetCurrentProcess(), &handlesAtStart);
        }
        open();
        source.always = true;
        if (GetParam() == 2) {
            show();
            ASSERT_TRUE(draws(3)) << "cycle " << cycle << ": " << state();
        } else if (GetParam() == 1) {
            // Called at each refresh, with no graphics device to draw with.
            layer->failDeviceCreationForTesting(true);
            show();
            const std::uint64_t before = stats().callbacks;
            ASSERT_TRUE(pumpUntil([&] { return stats().callbacks > before + 5; }, 5s))
                << "cycle " << cycle << ": " << state();
        }
        layer.reset();
        DestroyWindow(container);
        container = nullptr;
        pumpFor(20ms);
    }
    TraceLayerWin::useSoftwareDevicesForTesting(false);
    pumpFor(500ms);
    DWORD handlesAtEnd = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesAtEnd);
    EXPECT_LE(static_cast<int>(handlesAtEnd) - static_cast<int>(handlesAtStart), 6)
        << handlesAtStart << " handles before, " << handlesAtEnd << " after " << kCycles - 3
        << " more layers";
}

INSTANTIATE_TEST_SUITE_P(Layers, TraceLayerWinLeakTest, ::testing::Values(0, 1, 2),
                         [](const ::testing::TestParamInfo<int>& info) {
                             return std::string(info.param == 0   ? "NeverShown"
                                                : info.param == 1 ? "CalledWithNoDevice"
                                                                  : "ThatDrew");
                         });

// Closed while it draws, or before it ever did: nothing of the editor's is called afterwards.
TEST_F(TraceLayerWinTest, CallsNothingOnceDestroyed)
{
    for (const bool drawing : {true, false}) {
        SCOPED_TRACE(drawing ? "while drawing" : "before the page was up");
        open();
        source.always = true;
        if (drawing) {
            show();
            ASSERT_TRUE(draws()) << state();
        }
        layer.reset();
        const int requests = source.requests.load();
        const int takes = source.takes.load();
        pumpFor(300ms);
        EXPECT_EQ(source.requests.load(), requests);
        EXPECT_EQ(source.takes.load(), takes);
        EXPECT_EQ(source.losses.load(), 0);
        DestroyWindow(container);
        container = nullptr;
    }
}

} // namespace
} // namespace orizon::editor
