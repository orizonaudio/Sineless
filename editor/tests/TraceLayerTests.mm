#include "MacPageTesting.h"
#include "editor/DelayReturn.h"
#include "engine/MonotonicClock.h"
#include "mac/TraceLayerMac.h"

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace orizon::editor {
namespace {

using namespace std::chrono_literals;
using testing::pumpUntil;

// A frame as the engine sends it, and the trace view the page would send with it: the first of
// the renderer's parity scenes (protocol/tests/data/trace-pictures.json).
struct Scene
{
    std::vector<std::byte> frame;
    TraceView view;
};

Scene firstScene()
{
    std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/trace-pictures.json");
    const nlohmann::json entry = nlohmann::json::parse(file).at("scenes").at(0);
    Scene scene;
    NSData* bytes =
        [[NSData alloc] initWithBase64EncodedString:@(entry.at("frame").get<std::string>().c_str())
                                            options:0];
    const auto* data = static_cast<const std::byte*>(bytes.bytes);
    scene.frame.assign(data, data + bytes.length);
    scene.view = *TraceView::parse(entry.at("traceView"));
    return scene;
}

// What the editor gives the layer: frames on request, counted.
struct Source
{
    std::mutex mutex;
    std::vector<std::byte> frame;
    // Each take hands over a new frame (as with a moving trace), or only after a request. Set by
    // a test while the display thread takes frames.
    std::atomic<bool> always{false};
    // Frames to hand over in all (none: no end): frozen, or Single after its capture, there is one.
    std::optional<int> limit;
    // The diagnostic switch, as the editor reads it.
    bool frameBarcode = false;
    bool ready = false;
    std::atomic<int> requests{0};
    std::atomic<int> takes{0};
    // Whether every request came on the render thread.
    bool requestsOnRenderThread = true;
    std::atomic<int> losses{0};
    // Where a frame's time from request to ready goes, as the editor's frame flow reports it: this
    // source's frames are ready at once, so the time is how late the request's timer fired.
    engine::FramePacing* pacing = nullptr;
    // For each frame taken after a request, how long before the take the request came (seconds).
    std::vector<double> askedBeforeTake;
    std::optional<double> lastRequestAt;
    // How late the latest request's timer fired at most, since the source was made (seconds).
    double slowestRequestTimer = 0.0;
    // While set, the display clock each frame was asked at, as the analyzer reads it to place the
    // frame (this source is then the clock's one reader), for the frames taken, in order.
    bool noteClocks = false;
    std::optional<std::uint64_t> askedClock;
    std::vector<std::uint64_t> takenClocks;

    TraceLayer::Hooks hooks()
    {
        return {.requestFrame =
                    [this](std::uint64_t lateNanos) {
                        if (pacing != nullptr) {
                            pacing->frameMade(lateNanos);
                        }
                        const std::scoped_lock lock(mutex);
                        slowestRequestTimer =
                            std::max(slowestRequestTimer, static_cast<double>(lateNanos) / 1e9);
                        ++requests;
                        ready = true;
                        if (noteClocks && pacing != nullptr) {
                            askedClock = pacing->clock(engine::monotonicNanos());
                        }
                        lastRequestAt = CACurrentMediaTime();
                        requestsOnRenderThread =
                            requestsOnRenderThread &&
                            [NSThread.currentThread.name isEqualToString:@"Sineless traces"];
                    },
                .takeFrame =
                    [this](std::vector<std::byte>& into) {
                        const std::scoped_lock lock(mutex);
                        if ((!always && !ready) || (limit && takes.load() >= *limit)) {
                            return false;
                        }
                        ready = false;
                        ++takes;
                        into = frame;
                        if (askedClock) {
                            takenClocks.push_back(*askedClock);
                            askedClock.reset();
                        }
                        if (lastRequestAt) {
                            askedBeforeTake.push_back(CACurrentMediaTime() - *lastRequestAt);
                            lastRequestAt.reset();
                        }
                        return true;
                    },
                .lost = [this] { ++losses; },
                .frameBarcode = frameBarcode};
    }
};

class TraceLayerTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite() { [NSApplication sharedApplication]; }

    void SetUp() override
    {
        scene = firstScene();
        source.frame = scene.frame;
        window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 1080, 580)
                                             styleMask:NSWindowStyleMaskTitled
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
        window.releasedWhenClosed = NO;
        container = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1080, 580)];
        above = [[NSView alloc] initWithFrame:container.bounds];
        [container addSubview:above];
        window.contentView = container;
        [window orderFrontRegardless];
        // On screen, whatever the display reports: an idle one reports every window occluded,
        // though the display link still runs.
        TraceLayer::setOcclusionForTesting(false);
        pacing = std::make_unique<engine::FramePacing>(
            static_cast<double>(window.screen.maximumFramesPerSecond));
        source.pacing = pacing.get();
        layer = TraceLayer::create(container, above, *pacing, source.hooks());
    }

    void TearDown() override
    {
        destroyLayer();
        TraceLayer::setOcclusionForTesting(std::nullopt);
        [window orderOut:nil];
        [window close];
    }

    // How long a shown layer is left before it is destroyed. The render server tells a shown
    // layer's display link which display it is on, on Core Animation's own queue, some time after
    // the layer is shown (and possibly after it changes). Below macOS 27, a message handled while
    // the link is being invalidated reads the link's layer after the invalidation cleared it and
    // crashes (#445). Nothing signals the message, so the test waits for it.
    static constexpr auto kSettleBeforeDestroying = 250ms;

    // Destroys the layer once a display message for it has had time to be handled. The pump also
    // commits a layer change the test made outside a transaction.
    void destroyLayer()
    {
        if (layer == nullptr) {
            return;
        }
        pumpUntil([] { return false; }, kSettleBeforeDestroying);
        layer.reset();
    }

    // The layer shown and drawing: the page up and its trace view sent.
    void show()
    {
        layer->setPageShown(true);
        layer->setTraceView(scene.view);
    }

    std::uint64_t submitted() const { return layer->statsForTesting().submitted; }

    // Whether `met` held, and if not, whether the display link called back on at least
    // kRanFraction of the refreshes since `started` (`callbacks` then): only its callbacks draw,
    // take frames and find failed buffers. On a stalled CI display the test then skips
    // (MacPageTesting.h, "Waits on the display").
    testing::DisplayWait judge(bool met, std::uint64_t callbacks,
                               std::chrono::steady_clock::time_point started,
                               const std::string& what) const
    {
        if (met) {
            return {.met = true, .displayRan = true, .message = {}};
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        const auto stats = layer->statsForTesting();
        const std::uint64_t given = stats.callbacks - callbacks;
        const double hertz = static_cast<double>(window.screen.maximumFramesPerSecond);
        const double expected = testing::expectedRefreshes(elapsed, hertz);
        const bool ran = testing::linkRan(given, expected, stats.linkRunning);
        std::ostringstream message;
        message << what << ": not in " << elapsed.count()
                << " ms, in which the display link called "
                << "back " << given << " times of " << std::lround(expected) << " refreshes ("
                << std::lround(static_cast<double>(given) * 1000.0 /
                               static_cast<double>(std::max<std::int64_t>(elapsed.count(), 1)))
                << " a second; the screen reports " << hertz << " Hz); link "
                << (stats.linkRunning ? "running" : "paused by the layer") << ", layer hidden "
                << (layer->view().hidden ? "yes" : "no") << (ran ? "" : ": the display stalled");
        return {.met = false, .displayRan = ran, .message = message.str()};
    }

    // Waits for `condition`, which only the display link's callbacks bring about.
    testing::DisplayWait drawsWithin(const std::function<bool()>& condition,
                                     std::chrono::milliseconds within, const std::string& what)
    {
        const std::uint64_t callbacks = layer->statsForTesting().callbacks;
        const auto started = std::chrono::steady_clock::now();
        return judge(pumpUntil(condition, within), callbacks, started, what);
    }

    // A picture submitted after `before`, counted before the change that should draw one: the
    // link may submit it as soon as the change is made, before the test starts waiting.
    testing::DisplayWait presentsSince(std::uint64_t before,
                                       const std::string& what = "a picture presented",
                                       std::chrono::milliseconds within = 2s)
    {
        return drawsWithin([&] { return submitted() > before; }, within, what);
    }

    testing::DisplayWait presents(std::chrono::milliseconds within = 2s)
    {
        return presentsSince(submitted(), "a picture presented", within);
    }

    // The frame on screen drawn again: the window off screen and back.
    testing::DisplayWait redraw(const char* what)
    {
        TraceLayer::setOcclusionForTesting(true);
        [NSNotificationCenter.defaultCenter
            postNotificationName:NSWindowDidChangeOcclusionStateNotification
                          object:window];
        pumpUntil([] { return false; }, 100ms);
        const auto before = submitted();
        TraceLayer::setOcclusionForTesting(false);
        [NSNotificationCenter.defaultCenter
            postNotificationName:NSWindowDidChangeOcclusionStateNotification
                          object:window];
        return presentsSince(before, what);
    }

    // The screen's rectangle in the container's coordinates (from the bottom), and in device
    // pixels.
    NSRect expectedFrame() const
    {
        const NSSize size = container.bounds.size;
        const ScreenRect rect = ScreenRect::of(size.width, size.height);
        return NSMakeRect(rect.x, size.height - rect.y - rect.height, rect.width, rect.height);
    }

    Scene scene;
    Source source;
    NSWindow* window = nil;
    NSView* container = nil;
    NSView* above = nil;
    std::unique_ptr<engine::FramePacing> pacing;
    std::unique_ptr<TraceLayer> layer;
};

// Below the page, which takes every event, and inside the border's curve.
TEST_F(TraceLayerTest, SitsBelowThePageInsideTheScreensCorners)
{
    NSView* view = layer->view();
    ASSERT_EQ(container.subviews.count, 2U);
    EXPECT_EQ(container.subviews[0], view);
    EXPECT_EQ(container.subviews[1], above);
    EXPECT_EQ([view hitTest:NSMakePoint(NSMidX(view.frame), NSMidY(view.frame))], nil);
    EXPECT_EQ(view.layer.cornerRadius, protocol::kScreenRadius - protocol::kScreenBorder);
    EXPECT_TRUE(view.layer.masksToBounds);
}

// Nothing shows before the page says how to draw (its colours, its view): the page's colour
// behind it until then.
TEST_F(TraceLayerTest, DrawsNothingUntilThePageHasSentItsTraceView)
{
    layer->setPageShown(true);
    EXPECT_FALSE(presents(300ms).met);
    EXPECT_TRUE(layer->view().hidden);
    const auto before = submitted();
    layer->setTraceView(scene.view);
    EXPECT_FALSE(layer->view().hidden);
    ASSERT_DISPLAY_WAIT(presentsSince(before));
}

// The layer covers the page's screen exactly, its drawable the screen's size in device pixels as
// the page sizes its canvas, through every size change; the next frames are drawn at it. Below the
// minimum width it keeps the page's layout; shorter than the chrome, it hides.
TEST_F(TraceLayerTest, CoversThePagesScreenThroughEverySizeChange)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    source.always = true;
    const double scale = window.backingScaleFactor;
    for (const NSSize size : {NSMakeSize(1020, 400), NSMakeSize(1500, 900), NSMakeSize(1080, 580),
                              NSMakeSize(900, 500), NSMakeSize(1500, 900), NSMakeSize(1080, 580)}) {
        [window setContentSize:size];
        EXPECT_TRUE(NSEqualRects(layer->view().frame, expectedFrame()))
            << size.width << " × " << size.height;
        const NSSize frame = expectedFrame().size;
        const auto width = static_cast<std::size_t>(std::round(frame.width * scale));
        const auto height = static_cast<std::size_t>(std::round(frame.height * scale));
        const auto* metal = static_cast<CAMetalLayer*>(layer->view().layer);
        EXPECT_EQ(metal.drawableSize.width, width);
        EXPECT_EQ(metal.drawableSize.height, height);
        ASSERT_DISPLAY_WAIT(drawsWithin(
            [&] {
                const auto stats = layer->statsForTesting();
                return stats.drawnWidth == width && stats.drawnHeight == height;
            },
            2s, "drawn at " + std::to_string(size.width) + " × " + std::to_string(size.height)));
        EXPECT_FALSE(layer->view().hidden);
    }
    [window setContentSize:NSMakeSize(1080, protocol::kToolbarHeight + protocol::kStatusBarHeight)];
    EXPECT_TRUE(layer->view().hidden);
}

// Hidden with the page (a crash, a reload): hidden and paused until the next page has sent its
// trace view, then drawing again at once.
TEST_F(TraceLayerTest, HidesAndPausesWithThePage)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    layer->setPageShown(false);
    EXPECT_TRUE(layer->view().hidden);
    pumpUntil([] { return false; }, 100ms);
    const auto callbacks = layer->statsForTesting().callbacks;
    pumpUntil([] { return false; }, 300ms);
    EXPECT_EQ(layer->statsForTesting().callbacks, callbacks) << "the link runs while hidden";
    layer->setPageShown(true);
    EXPECT_TRUE(layer->view().hidden) << "before the new page's trace view";
    const auto before = submitted();
    layer->setTraceView(scene.view);
    EXPECT_FALSE(layer->view().hidden);
    ASSERT_DISPLAY_WAIT(presentsSince(before, "a picture once shown again"));
}

// A window off screen (behind others, minimised, on another space) pauses the link, and the
// clock follows the monotonic time; back on screen, it draws a current frame at once.
TEST_F(TraceLayerTest, PausesWhileItsWindowIsOffScreen)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    TraceLayer::setOcclusionForTesting(true);
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSWindowDidChangeOcclusionStateNotification
                      object:window];
    pumpUntil([] { return false; }, 100ms);
    const auto callbacks = layer->statsForTesting().callbacks;
    pumpUntil([] { return false; }, 300ms);
    EXPECT_EQ(layer->statsForTesting().callbacks, callbacks);
    const auto before = submitted();
    TraceLayer::setOcclusionForTesting(false);
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSWindowDidChangeOcclusionStateNotification
                      object:window];
    ASSERT_DISPLAY_WAIT(presentsSince(before, "a picture once back on screen"));
}

// Moved to another screen, the display's lead is measured again, for the new display's link calls
// back at its own lead: meanwhile the clock is the monotonic time, as at the start. Kept at the old
// display's lead, frames on a slower display would judder.
TEST_F(TraceLayerTest, MeasuresTheLeadAgainOnAnotherScreen)
{
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin(
        [&] {
            return layer->statsForTesting().callbacks >
                   static_cast<std::uint64_t>(engine::FramePacing::kLeadCallbacks) + 5;
        },
        3s, "the callbacks that measure the lead"));
    // The display clock, once the lead is known: behind the time now once a frame's moment has
    // passed (before it, a read gets the time now).
    ASSERT_TRUE(pumpUntil(
        [&] {
            const std::uint64_t measured = engine::monotonicNanos();
            return pacing->clock(measured) < measured;
        },
        1s))
        << "the display clock, once the lead is known";
    [NSNotificationCenter.defaultCenter postNotificationName:NSWindowDidChangeScreenNotification
                                                      object:window];
    pumpUntil([] { return false; }, 50ms); // A few callbacks: far fewer than measuring takes.
    const std::uint64_t now = engine::monotonicNanos();
    EXPECT_EQ(pacing->clock(now), now);
}

// A move between a Retina and a 1x display changes the backing scale but no size: the drawable
// follows the new scale.
TEST_F(TraceLayerTest, FollowsTheBackingScaleWithNoSizeChange)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    auto* metal = static_cast<CAMetalLayer*>(layer->view().layer);
    const double scale = window.backingScaleFactor;
    const CGSize drawable = metal.drawableSize;
    // As the layer stood on a display of another scale.
    metal.contentsScale = scale * 2.0;
    metal.drawableSize = CGSizeMake(drawable.width * 2.0, drawable.height * 2.0);
    [layer->view() viewDidChangeBackingProperties];
    EXPECT_EQ(metal.contentsScale, scale);
    EXPECT_TRUE(CGSizeEqualToSize(metal.drawableSize, drawable));
}

// Frozen, or in Single after its capture, one frame comes and then none: the layer draws it again
// by itself whenever the picture would change, and not otherwise. Without a redraw it would keep
// a stale picture, or none, until the next frame, which may never come.
TEST_F(TraceLayerTest, DrawsTheLastFrameAgainWhenThePictureChanges)
{
    source.limit = 1;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.takes.load() == 1; }, 3s, "the one frame"));
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 1; }, 2s, "the one frame drawn"));
    pumpUntil([] { return false; }, 200ms); // Any redraw the start asked for lands.
    const auto idle = layer->statsForTesting().submitted;
    pumpUntil([] { return false; }, 300ms);
    ASSERT_EQ(layer->statsForTesting().submitted, idle) << "nothing to draw again";

    auto before = submitted();
    [window setContentSize:NSMakeSize(1200, 640)];
    ASSERT_DISPLAY_WAIT(presentsSince(before, "a resize"));
    before = submitted();
    [layer->view() viewDidChangeBackingProperties];
    ASSERT_DISPLAY_WAIT(presentsSince(before, "a backing-scale change"));
    TraceView zoomed = scene.view;
    zoomed.view = {.start = 0.25, .end = 0.75};
    before = submitted();
    layer->setTraceView(zoomed);
    ASSERT_DISPLAY_WAIT(presentsSince(before, "a new trace view"));
    TraceLayer::setOcclusionForTesting(true);
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSWindowDidChangeOcclusionStateNotification
                      object:window];
    pumpUntil([] { return false; }, 100ms);
    before = submitted();
    TraceLayer::setOcclusionForTesting(false);
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSWindowDidChangeOcclusionStateNotification
                      object:window];
    ASSERT_DISPLAY_WAIT(presentsSince(before, "back on screen"));

    // A buffer that failed for a while is drawn again at each callback until one succeeds.
    pumpUntil([] { return false; }, 100ms);
    layer->failCommandBuffersForTesting(MTLCommandBufferErrorTimeout);
    [window setContentSize:NSMakeSize(1080, 580)];
    const auto failing = layer->statsForTesting().submitted;
    const std::uint64_t callbacks = layer->statsForTesting().callbacks;
    const auto started = std::chrono::steady_clock::now();
    // Shorter than kFailureSecondsBeforeLost, so the failures alone cannot lose the layer.
    pumpUntil([] { return false; }, 200ms);
    layer->failCommandBuffersForTesting(std::nullopt);
    ASSERT_DISPLAY_WAIT(judge(layer->statsForTesting().submitted >= failing + 3, callbacks, started,
                              "drawn again after failing"));
    EXPECT_FALSE(layer->lost());
    EXPECT_EQ(source.takes.load(), 1);
}

// The renderer keeps the traces it drew and draws again only those that changed. A picture whose
// commands failed on the GPU leaves what it kept unknown, so the frame after it is drawn afresh
// though nothing of it changed; after a clean picture, a redraw draws no trace again.
TEST_F(TraceLayerTest, DrawsTheTracesAfreshAfterAPictureThatFailed)
{
    source.limit = 1;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.takes.load() == 1; }, 3s, "the one frame"));
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 1; }, 2s, "the one frame drawn"));
    pumpUntil([] { return false; }, 200ms); // Any redraw the start asked for lands.
    const auto first = layer->statsForTesting().traces;
    ASSERT_GE(first.whole, 1U);
    ASSERT_DISPLAY_WAIT(redraw("a redraw"));
    pumpUntil([] { return false; }, 100ms);
    const auto clean = layer->statsForTesting().traces;
    EXPECT_EQ(clean.whole, first.whole) << "the same frame's traces drawn afresh";
    EXPECT_GT(clean.parts, first.parts);
    // The benchmark's reading of what a picture cost the GPU comes from the pictures drawn here.
    EXPECT_GT(layer->statsForTesting().gpuPictures, 0U);
    EXPECT_GT(layer->statsForTesting().gpuSeconds, 0.0);

    layer->failCommandBuffersForTesting(MTLCommandBufferErrorTimeout);
    ASSERT_DISPLAY_WAIT(redraw("a picture that fails"));
    // Shorter than kFailureSecondsBeforeLost, so the failures alone cannot lose the layer.
    pumpUntil([] { return false; }, 100ms);
    layer->failCommandBuffersForTesting(std::nullopt);
    // Drawn again at each callback until a picture succeeds: every one after a failed one afresh.
    ASSERT_DISPLAY_WAIT(
        drawsWithin([&] { return layer->statsForTesting().traces.whole > clean.whole; }, 2s,
                    "the traces drawn afresh"));
    EXPECT_FALSE(layer->lost());
}

// The host closes the editor while a picture's commands are still with the GPU, and they fail (a
// GPU error, or its device going away as the window closes). The picture's failure is noted with
// the renderer already let go, and the host goes on.
TEST_F(TraceLayerTest, ClosesWhileAPictureIsFailingOnTheGpu)
{
    source.limit = 1;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.takes.load() == 1; }, 3s, "the one frame"));
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 1; }, 2s, "the one frame drawn"));
    pumpUntil([] { return false; }, 200ms); // Any redraw the start asked for lands.
    layer->failCommandBuffersForTesting(MTLCommandBufferErrorTimeout);
    // Its commands reach the GPU only once the layer is closing: well past the time the layer is
    // left before it is destroyed.
    layer->holdCommitForTesting(4.0 *
                                std::chrono::duration<double>(kSettleBeforeDestroying).count());
    ASSERT_DISPLAY_WAIT(redraw("a picture whose commands are held back"));
    destroyLayer();
}

// With the diagnostic switch, each picture the layer draws carries the frame barcode: its number,
// stepping by one on every draw, a redraw with no new frame included, and the link's target time
// it was drawn for. Without it, none.
TEST_F(TraceLayerTest, NumbersEachPictureItDrawsWithTheSwitchOn)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    EXPECT_FALSE(layer->statsForTesting().barcode) << "off";

    destroyLayer();
    source.frameBarcode = true;
    source.limit = 1;
    source.takes = 0;
    layer = TraceLayer::create(container, above, *pacing, source.hooks());
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.takes.load() == 1; }, 3s, "the one frame"));
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return layer->statsForTesting().barcode.has_value(); },
                                    2s, "the one frame drawn"));
    pumpUntil([] { return false; }, 200ms); // Any redraw the start asked for lands.
    const auto first = layer->statsForTesting().barcode;
    ASSERT_TRUE(first);
    const auto before = submitted();
    [window setContentSize:NSMakeSize(1200, 640)];
    ASSERT_DISPLAY_WAIT(presentsSince(before, "a redraw with no new frame"));
    const auto second = layer->statsForTesting().barcode;
    ASSERT_TRUE(second);
    EXPECT_EQ(second->picture, first->picture + 1);
    constexpr std::uint64_t kRange = std::uint64_t{1} << protocol::kBarcodeDataBits;
    const std::uint64_t step = (second->drawnFor + kRange - first->drawnFor) % kRange;
    // Drawn for a later refresh, by less than a second: the link's target time, in the strip's
    // quarter-milliseconds (seconds or another unit would step by nothing or by far more).
    EXPECT_GT(step, 0U);
    EXPECT_LT(step, 1000U * protocol::kBarcodeTicksPerMillisecond);
}

// What reached the screen is counted from Metal's presented times: some frames, never more than
// were submitted. A display that reports no presented times (an idle one) is skipped, saying so.
TEST_F(TraceLayerTest, CountsTheFramesThatReachedTheScreen)
{
    source.always = true;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 30; }, 3s, "30 pictures"));
    if (!pumpUntil([&] { return layer->statsForTesting().shown.presented > 0; }, 2s)) {
        GTEST_SKIP() << "this display reports no presented times";
    }
    const auto stats = layer->statsForTesting();
    EXPECT_GT(stats.shown.presented, 0U);
    EXPECT_LE(stats.shown.presented + stats.shown.dropped, stats.submitted);
}

// A picture reaches the screen two refreshes after the callback that drew it, not three: under two
// and a half display periods, halfway between, as the delay falls on whole refreshes. One late
// picture leaves every later one a refresh later until a callback draws nothing (the layer makes
// one after two seconds: ComesBackToTwoRefreshesAfterALatePicture), which is
// not what this test is for: it measures again after giving the layer no frame for a moment, up to
// three times. A display that reports no presented times is skipped, saying so.
TEST_F(TraceLayerTest, ShowsEachPictureWithinTwoRefreshesOfDrawingIt)
{
    source.always = true;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 30; }, 3s, "30 pictures"));
    if (!pumpUntil([&] { return layer->statsForTesting().shown.presented > 0; }, 2s)) {
        GTEST_SKIP() << "this display reports no presented times";
    }
    std::vector<double> periods;
    for (int measurement = 0; measurement < 3; ++measurement) {
        // A median over pictures presented since the last measurement only.
        const auto before = layer->statsForTesting().shown.presented;
        ASSERT_DISPLAY_WAIT(drawsWithin(
            [&] {
                return layer->statsForTesting().shown.presented >=
                       before + PresentedDelay::kPictures;
            },
            4s, "a second of pictures on screen"));
        const double period = pacing->displayPeriodSeconds();
        ASSERT_GT(period, 0.0) << "the display's period, measured by then";
        periods.push_back(layer->statsForTesting().callbackToScreenSeconds / period);
        if (periods.back() < 2.5) {
            break;
        }
        // No frame for a tenth of a second: callbacks draw nothing, and the pictures waiting are
        // shown.
        {
            const std::scoped_lock lock(source.mutex);
            source.limit = source.takes.load();
        }
        pumpUntil([] { return false; }, 100ms);
        const std::scoped_lock lock(source.mutex);
        source.limit.reset();
    }
    EXPECT_LT(periods.back(), 2.5)
        << "display periods from callback to screen, in " << periods.size()
        << " measurements, the first " << periods.front();
}

// One picture that misses the window server's deadline leaves every later one a refresh later.
// The layer brings them back: once that has lasted the wait, one callback draws nothing, with no
// refresh on screen left without a new picture, and the pictures are two refreshes from their
// callbacks again. Nothing steps: every frame taken is drawn, and each is placed one refresh
// after the one before, across the return too (a layer that told the display clock too late, or
// not at all, drops the frame it held and shows two refreshes' worth of motion in one). And the
// return is seen to have worked: the wait is as it was, not the long one of a return that gained
// nothing. A late picture of the machine's own during the few seconds this takes spoils the
// reading, so a spoilt run is made again on a new layer, up to three times; a layer that is
// wrong is wrong every time. A display that reports no presented times is skipped, saying so.
TEST_F(TraceLayerTest, ComesBackToTwoRefreshesAfterALatePicture)
{
    source.noteClocks = true;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 30; }, 3s, "30 pictures"));
    if (!pumpUntil([&] { return layer->statsForTesting().shown.presented > 0; }, 2s)) {
        GTEST_SKIP() << "this display reports no presented times";
    }
    const auto periods = [&] {
        const double period = pacing->displayPeriodSeconds();
        return period > 0.0 ? layer->statsForTesting().callbackToScreenSeconds / period : 0.0;
    };
    const auto settledSince = [&](std::uint64_t presented) {
        return layer->statsForTesting().shown.presented >= presented + PresentedDelay::kPictures;
    };
    // Frames taken less pictures drawn. A callback takes its frame a moment before its picture
    // is counted, so the least of a few readings is the one between callbacks.
    const auto takenNotDrawn = [&] {
        int least = std::numeric_limits<int>::max();
        for (int reading = 0; reading < 4; ++reading) {
            least = std::min(least, source.takes.load() - static_cast<int>(submitted()));
            pumpUntil([] { return false; }, 5ms);
        }
        return least;
    };
    // One late picture and the return after it: what went wrong, or nothing.
    const auto lateThenBack = [&]() -> std::string {
        std::ostringstream wrong;
        // At the shorter delay to begin with: the layer's own first pictures may have been late.
        auto presented = layer->statsForTesting().shown.presented;
        if (!pumpUntil(
                [&] { return settledSince(presented) && periods() > 0.0 && periods() < 2.5; },
                8s)) {
            return "the pictures were not two refreshes from their callbacks to begin with";
        }
        // A late picture, until the pictures are a refresh later (a display with room may show
        // one in time).
        const double period = pacing->displayPeriodSeconds();
        bool later = false;
        for (int held = 0; held < 5 && !later; ++held) {
            presented = layer->statsForTesting().shown.presented;
            layer->holdCommitForTesting(0.9 * period);
            later = pumpUntil([&] { return settledSince(presented) && periods() > 2.5; }, 1500ms);
        }
        if (!later) {
            return "a picture committed 0.9 of a period late left the others in time";
        }
        const int heldBefore = takenNotDrawn();
        const auto before = layer->statsForTesting();
        const auto takenBefore = static_cast<std::size_t>(source.takes.load());
        if (!pumpUntil(
                [&] {
                    const auto stats = layer->statsForTesting();
                    return stats.returns > before.returns &&
                           stats.shown.presented >=
                               before.shown.presented + PresentedDelay::kPictures &&
                           periods() < 2.5;
                },
                std::chrono::milliseconds(static_cast<int>(1000.0 * before.returnWaitSeconds)) +
                    4s)) {
            wrong << "the pictures did not come back to two refreshes from their callbacks ("
                  << periods() << " display periods, "
                  << layer->statsForTesting().returns - before.returns << " returns); ";
        }
        pumpUntil([] { return false; }, 200ms); // The picture after the return has landed.
        const auto after = layer->statsForTesting();
        if (after.returns != before.returns + 1) {
            wrong << after.returns - before.returns << " returns for the one late picture; ";
        }
        if (after.shown.refreshesWithoutNewFrame != before.shown.refreshesWithoutNewFrame) {
            wrong << after.shown.refreshesWithoutNewFrame - before.shown.refreshesWithoutNewFrame
                  << " refreshes with no new picture; ";
        }
        if (after.returnWaitSeconds != before.returnWaitSeconds) {
            wrong << "the wait went from " << before.returnWaitSeconds << " to "
                  << after.returnWaitSeconds
                  << " s (a return judged by a picture that was not the first drawn after it "
                     "waits the longest); ";
        }
        if (const int held = takenNotDrawn(); held != heldBefore) {
            wrong << held - heldBefore << " frames taken and never drawn; ";
        }
        std::vector<std::uint64_t> clocks;
        {
            const std::scoped_lock lock(source.mutex);
            clocks = source.takenClocks;
        }
        for (std::size_t frame = std::max<std::size_t>(takenBefore, 1); frame < clocks.size();
             ++frame) {
            const double step = static_cast<double>(clocks[frame] - clocks[frame - 1]) / 1e9;
            if (std::abs(step - period) > 0.001) {
                wrong << "frame " << frame - takenBefore << " after the late picture placed "
                      << step / period << " refreshes after the one before; ";
            }
        }
        return wrong.str();
    };
    std::string wrong;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt > 0) {
            // A new layer, with nothing the spoilt run left in it (its wait, a refresh held).
            destroyLayer();
            pacing = std::make_unique<engine::FramePacing>(
                static_cast<double>(window.screen.maximumFramesPerSecond));
            {
                const std::scoped_lock lock(source.mutex);
                source.pacing = pacing.get();
                source.takes = 0;
                source.ready = false;
                source.askedClock.reset();
                source.takenClocks.clear();
            }
            layer = TraceLayer::create(container, above, *pacing, source.hooks());
            show();
        }
        const std::string result = lateThenBack();
        if (result.empty()) {
            wrong.clear();
            break;
        }
        wrong += "\n  run " + std::to_string(attempt + 1) + ": " + result;
    }
    EXPECT_TRUE(wrong.empty()) << "after a late picture, in each of three runs:" << wrong;
}

// A callback with a picture to draw and no drawable free (the window server holding them all)
// presents nothing and is not the end of native drawing: the next callback draws the picture.
TEST_F(TraceLayerTest, DrawsAgainWhenNoDrawableIsFree)
{
    source.limit = 1;
    show();
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return submitted() >= 1; }, 3s, "the one frame drawn"));
    pumpUntil([] { return false; }, 200ms); // Any redraw the start asked for lands.
    const auto before = submitted();
    layer->refuseDrawablesForTesting(1);
    [window setContentSize:NSMakeSize(1200, 640)];
    ASSERT_DISPLAY_WAIT(presentsSince(before, "the picture, drawn by the next callback"));
    pumpUntil([] { return false; }, 100ms);
    EXPECT_EQ(layer->statsForTesting().refusedDrawables, 1U);
    EXPECT_EQ(submitted(), before + 1) << "one picture for the one change";
    EXPECT_FALSE(layer->lost());
    EXPECT_EQ(source.losses.load(), 0);
}

// Each shown refresh asks for its frame, and each frame made is drawn.
TEST_F(TraceLayerTest, AsksForFramesAndDrawsEachOneMade)
{
    show();
    ASSERT_DISPLAY_WAIT(
        drawsWithin([&] { return source.takes.load() >= 10; }, 3s, "10 frames taken"));
    EXPECT_GE(source.requests.load(), 10);
    EXPECT_GE(layer->statsForTesting().submitted, 10U);
}

// The frame a refresh draws is asked for after the callback before it, on a timer, not at that
// callback: still on the render thread, as the hook says, and in time for the refresh that draws
// it, so each refresh finds its frame, and close to it, so the frame is fresh: most are asked for
// well under a callback period before they are taken (asked for at the callback before, a whole
// period). (When it is asked for, and so how fresh the picture is, is
// FramePacing's: DisplayClock.PlacesEachFrameWhenItIsMade.)
// The margin follows the slowest recent timer, by design (FramePacing::frameMade), so on a machine
// that holds this process's timers back the frames are asked for early and the bound cannot hold:
// a CI runner fires them in bursts, up to 100 ms late, and the test then skips there, saying so.
TEST_F(TraceLayerTest, AsksForEachFrameOnTheRenderThreadInTime)
{
    show();
    // Past the first few refreshes (the lead being measured), then over 60 more.
    ASSERT_DISPLAY_WAIT(
        drawsWithin([&] { return source.takes.load() >= 20; }, 3s, "20 frames taken"));
    const int takesBefore = source.takes.load();
    const std::uint64_t callbacksBefore = layer->statsForTesting().callbacks;
    {
        const std::scoped_lock lock(source.mutex);
        source.askedBeforeTake.clear();
    }
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.takes.load() >= takesBefore + 60; }, 4s,
                                    "60 more frames taken"));
    const int takes = source.takes.load() - takesBefore;
    const std::uint64_t callbacks = layer->statsForTesting().callbacks - callbacksBefore;
    const std::scoped_lock lock(source.mutex);
    EXPECT_TRUE(source.requestsOnRenderThread);
    // Each refresh takes the frame it asked for (but the one or two whose take is still to come).
    EXPECT_GE(static_cast<double>(takes), 0.9 * static_cast<double>(callbacks))
        << "refreshes found no frame";
    std::vector<double> before = source.askedBeforeTake;
    ASSERT_GT(before.size(), 30U);
    std::nth_element(before.begin(),
                     before.begin() + static_cast<std::ptrdiff_t>(before.size() / 2), before.end());
    const double period = 1.0 / static_cast<double>(window.screen.maximumFramesPerSecond);
    const double median = before[before.size() / 2];
    const double bound = 0.75 * period;
    // A timer later than this takes the margin, its slack above the timer's lateness, past the
    // bound for the second of frames it is remembered for.
    const bool timersInTime =
        source.slowestRequestTimer < bound - engine::FramePacing::kHandOffSlackSeconds;
    std::ostringstream message;
    message << "frames asked for a whole callback before they are drawn: " << median * 1e3
            << " ms before, at the median; the slowest request timer fired "
            << source.slowestRequestTimer * 1e3 << " ms late"
            << (timersInTime ? "" : ": the machine held the timers back");
    ASSERT_DISPLAY_WAIT((testing::DisplayWait{
        .met = median < bound, .displayRan = timersInTime, .message = message.str()}));
}

// A wait through which the running display link did not call back is read as the display
// stalling, as a CI machine's display does, and not as the layer failing: the tests then skip on
// CI.
TEST_F(TraceLayerTest, ReadsAWaitWithNoCallbacksAsTheDisplayStalling)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    layer->stallForTesting(true);
    const testing::DisplayWait wait = drawsWithin([] { return false; }, 300ms, "nothing");
    EXPECT_FALSE(wait.met);
    EXPECT_FALSE(wait.displayRan) << wait.message;
    EXPECT_NE(wait.message.find("the display stalled"), std::string::npos) << wait.message;
}

// A link the layer paused itself (here off screen) is not a stalled display: a wait on it fails,
// on CI too, so a layer that never resumes its link is caught there.
TEST_F(TraceLayerTest, ReadsALinkTheLayerPausedAsNoStall)
{
    show();
    TraceLayer::setOcclusionForTesting(true);
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSWindowDidChangeOcclusionStateNotification
                      object:window];
    ASSERT_TRUE(pumpUntil([&] { return !layer->statsForTesting().linkRunning; }, 1s));
    const testing::DisplayWait wait = drawsWithin([] { return false; }, 300ms, "nothing");
    EXPECT_FALSE(wait.met);
    EXPECT_TRUE(wait.displayRan) << wait.message;
}

class TraceLayerLossTest : public TraceLayerTest, public ::testing::WithParamInterface<long>
{
};

// A removed GPU, revoked access or no permission: native drawing stops for good, said once, and
// nothing is presented after.
TEST_P(TraceLayerLossTest, StopsForGoodWhenTheGpuIsGone)
{
    source.always = true;
    show();
    ASSERT_DISPLAY_WAIT(presents());
    layer->failCommandBuffersForTesting(GetParam());
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.losses.load() == 1; }, 2s, "the loss"));
    EXPECT_TRUE(layer->lost());
    pumpUntil([] { return false; }, 100ms);
    const auto presented = layer->statsForTesting().submitted;
    pumpUntil([] { return false; }, 300ms);
    EXPECT_EQ(layer->statsForTesting().submitted, presented);
    EXPECT_EQ(source.losses.load(), 1);
}

INSTANTIATE_TEST_SUITE_P(PersistentErrors, TraceLayerLossTest,
                         ::testing::Values(11L,
                                           static_cast<long>(MTLCommandBufferErrorAccessRevoked),
                                           static_cast<long>(MTLCommandBufferErrorNotPermitted)),
                         [](const ::testing::TestParamInfo<long>& info) {
                             return info.param == 11L ? std::string("DeviceRemoved")
                                    : info.param == MTLCommandBufferErrorAccessRevoked
                                        ? std::string("AccessRevoked")
                                        : std::string("NotPermitted");
                         });

// Other errors (a GPU timeout, a fault) stop it only once every command buffer has failed for
// kFailureSecondsBeforeLost: a shorter run of failures recovers.
TEST_F(TraceLayerTest, StopsAfterFailingForHalfASecondNotBefore)
{
    source.always = true;
    show();
    ASSERT_DISPLAY_WAIT(presents());
    const auto threshold =
        std::chrono::milliseconds(static_cast<int>(TraceLayer::kFailureSecondsBeforeLost * 1000));
    layer->failCommandBuffersForTesting(MTLCommandBufferErrorTimeout);
    pumpUntil([] { return false; }, threshold * 6 / 10);
    layer->failCommandBuffersForTesting(std::nullopt);
    ASSERT_DISPLAY_WAIT(presents());
    pumpUntil([] { return false; }, threshold * 6 / 10);
    EXPECT_FALSE(layer->lost()) << "failures broken by a clean buffer";

    const auto started = std::chrono::steady_clock::now();
    layer->failCommandBuffersForTesting(MTLCommandBufferErrorTimeout);
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return layer->lost(); }, threshold * 4, "lost"));
    EXPECT_GE(std::chrono::steady_clock::now() - started, threshold * 9 / 10);
    EXPECT_TRUE(pumpUntil([&] { return source.losses.load() == 1; }, 1s));
}

// Graphics memory refused for a larger screen: native drawing stops for good, said once.
TEST_F(TraceLayerTest, StopsWhenGraphicsMemoryIsRefused)
{
    show();
    ASSERT_DISPLAY_WAIT(presents());
    layer->refuseCoverageTargetsForTesting();
    [window setContentSize:NSMakeSize(1400, 800)];
    ASSERT_DISPLAY_WAIT(drawsWithin([&] { return source.losses.load() == 1; }, 2s, "the loss"));
    EXPECT_TRUE(layer->lost());
}

// Once destroyed, nothing of the editor's is called: the worker and the frame flow it asks may go.
TEST_F(TraceLayerTest, CallsNothingOnceDestroyed)
{
    source.always = true;
    show();
    ASSERT_DISPLAY_WAIT(presents());
    destroyLayer();
    const int requests = source.requests.load();
    const int takes = source.takes.load();
    pumpUntil([] { return false; }, 300ms);
    EXPECT_EQ(source.requests.load(), requests);
    EXPECT_EQ(source.takes.load(), takes);
    EXPECT_EQ(container.subviews.count, 1U);
}

} // namespace
} // namespace orizon::editor
