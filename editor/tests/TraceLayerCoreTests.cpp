#include "editor/TraceLayerCore.h"
#include "protocol/Protocol.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace orizon::editor {
namespace {

constexpr double kRate = 60.0;
constexpr double kPeriod = 1.0 / kRate;
constexpr double kFailureSeconds = 0.5;

// A frame the native drawing can read (protocol/tests/data).
std::vector<std::byte> goldenFrame()
{
    std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/golden-frame.json");
    const std::string hex = nlohmann::json::parse(file).at("hex").get<std::string>();
    std::vector<std::byte> bytes;
    for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
        bytes.push_back(static_cast<std::byte>(std::stoi(hex.substr(index, 2), nullptr, 16)));
    }
    return bytes;
}

// A layer's platform half and the editor's frame flow, with a display whose refreshes the test
// steps through: no thread, no wait.
class Layer final : public TraceLayerCore::Surface
{
public:
    explicit Layer(bool frameBarcode = false)
        : core(pacing,
               {.requestFrame =
                    [this](std::uint64_t lateNanos) {
                        ++requests;
                        lastLateNanos = lateNanos;
                        ready = true;
                    },
                .takeFrame =
                    [this](std::vector<std::byte>& into) {
                        ++takeCalls;
                        if (!ready || (limit && made >= *limit)) {
                            return false;
                        }
                        ready = false;
                        // Each frame carries its number as its playhead.
                        const auto number = static_cast<double>(++made);
                        into = base;
                        std::memcpy(into.data() + protocol::FrameHeader::kCursorOffset, &number,
                                    sizeof(number));
                        return true;
                    },
                .lost = [this] { ++losses; },
                .frameBarcode = frameBarcode},
               *this, {.failureSecondsBeforeLost = kFailureSeconds, .engineNanos = [this] {
                           return nanos();
                       }})
    {}

    // ----- The surface -----

    struct Seen
    {
        std::uint64_t picture = 0;
        // The frame's number (its playhead); 0 with no frame yet.
        int frame = 0;
        double viewStart = 0.0;
        std::optional<BarcodeValues> barcode;
        double target = 0.0;
    };
    Drawn draw(const Drawing& drawing) override
    {
        Result result = Result::kSubmitted;
        if (!results.empty()) {
            result = results.front();
            results.pop_front();
        }
        if (result != Result::kSubmitted) {
            return {.result = result};
        }
        drawn.push_back(
            {.picture = drawing.picture.number,
             .frame = drawing.frame != nullptr ? static_cast<int>(drawing.frame->cursor) : 0,
             .viewStart = drawing.view->view.start,
             .barcode = drawing.barcode != nullptr ? std::optional<BarcodeValues>(*drawing.barcode)
                                                   : std::optional<BarcodeValues>(),
             .target = drawing.picture.target});
        if (lands) {
            // Shown `depth` refreshes after its target; a late one keeps every later one late.
            flying.push_back({.picture = drawing.picture,
                              .at = drawing.picture.target + static_cast<double>(depth) * kPeriod});
        }
        // As a renderer counts them: the first frame's traces drawn afresh, the others' in parts.
        if (work.whole == 0) {
            ++work.whole;
        } else {
            ++work.parts;
            work.partColumns += 12;
        }
        return {.result = result, .width = 640, .height = 360, .traces = work};
    }
    void lost() override { ++lostCalls; }

    // ----- The display -----

    [[nodiscard]] std::uint64_t nanos() const
    {
        return static_cast<std::uint64_t>(std::llround((time + callLate) * 1e9));
    }
    // One refresh: pictures that have landed are reported, the core is called, and the request it
    // asks for is made before the next refresh.
    TraceLayerCore::Refreshed refresh()
    {
        time += kPeriod;
        while (!flying.empty() && flying.front().at < time) {
            core.presented(flying.front().picture, flying.front().at);
            flying.pop_front();
        }
        const std::size_t before = drawn.size();
        const auto refreshed =
            core.refresh(time + kPeriod, time,
                         givesEngineTime ? std::optional<std::uint64_t>(std::llround(time * 1e9))
                                         : std::nullopt);
        if (drawn.size() == before) {
            depth = 1; // A refresh that draws nothing lets the pictures catch up.
        }
        if (refreshed.requestAfterSeconds) {
            core.request(requestLateSeconds);
        }
        return refreshed;
    }
    void refreshes(int count)
    {
        for (int index = 0; index < count; ++index) {
            refresh();
        }
    }
    // What the platform does with a change of what shows.
    void apply(const TraceLayerCore::Shown& shown)
    {
        visible = shown.visible;
        if (shown.run) {
            const bool accepted = core.running(*shown.run);
            running = *shown.run && accepted;
        }
    }
    // The page up, on screen, with its first trace view.
    void show()
    {
        apply(core.setPageShown(true));
        apply(core.setPlaced(true, true));
        apply(core.setTraceView(TraceView{}));
    }

    engine::FramePacing pacing{kRate};
    double time = 1000.0;
    // How long after `time` the core is called: the engine's clock, read then, says so. And
    // whether the layer gives the core the engine's time of the refresh itself, as a platform does
    // whose refresh time is not the moment of the call.
    double callLate = 0.0;
    bool givesEngineTime = false;
    std::vector<std::byte> base = goldenFrame();

    // The frame flow: a frame is ready once asked for.
    bool ready = false;
    int made = 0;
    std::optional<int> limit;
    int requests = 0;
    int takeCalls = 0;
    std::uint64_t lastLateNanos = 0;
    double requestLateSeconds = 0.0;
    int losses = 0;

    // The surface's next results (submitted when empty), and what it drew.
    std::deque<Result> results;
    std::vector<Seen> drawn;
    TraceLayerCore::TraceWork work;
    int lostCalls = 0;
    // Whether pictures are reported landed, and how many refreshes after their target.
    bool lands = true;
    int depth = 1;
    struct Flying
    {
        TraceLayerCore::Picture picture;
        double at;
    };
    std::deque<Flying> flying;

    bool visible = false;
    bool running = false;

    TraceLayerCore core;
};

TEST(TraceLayerCore, DrawsNothingUntilThePageHasSentItsTraceView)
{
    Layer layer;
    layer.apply(layer.core.setPageShown(true));
    layer.apply(layer.core.setPlaced(true, true));
    EXPECT_FALSE(layer.visible);
    EXPECT_FALSE(layer.running);
    layer.refreshes(10);
    EXPECT_TRUE(layer.drawn.empty());

    layer.apply(layer.core.setTraceView(TraceView{}));
    EXPECT_TRUE(layer.visible);
    EXPECT_TRUE(layer.running);
    layer.refreshes(3);
    EXPECT_FALSE(layer.drawn.empty());
}

// Frozen, or Single after its capture, there is one frame: it is drawn again whenever the picture
// would change with no new frame, and not otherwise.
TEST(TraceLayerCore, DrawsTheLastFrameAgainWhenThePictureChanges)
{
    Layer layer;
    layer.limit = 1;
    layer.show();
    layer.refreshes(10);
    ASSERT_EQ(layer.made, 1);
    const std::size_t idle = layer.drawn.size();
    ASSERT_GE(idle, 1U);
    layer.refreshes(20);
    ASSERT_EQ(layer.drawn.size(), idle) << "nothing to draw again";

    layer.core.redraw(); // A new size or scale.
    layer.refreshes(3);
    ASSERT_EQ(layer.drawn.size(), idle + 1);
    EXPECT_EQ(layer.drawn.back().frame, 1);

    TraceView zoomed;
    zoomed.view = {.start = 0.25, .end = 0.75};
    layer.apply(layer.core.setTraceView(zoomed));
    layer.refreshes(3);
    ASSERT_EQ(layer.drawn.size(), idle + 2);
    EXPECT_EQ(layer.drawn.back().viewStart, 0.25);

    layer.apply(layer.core.setPlaced(true, false));
    layer.apply(layer.core.setPlaced(true, true)); // Back on screen: a current picture at once.
    layer.refreshes(3);
    EXPECT_EQ(layer.drawn.size(), idle + 3);
}

TEST(TraceLayerCore, NumbersEachPictureItDrawsWithTheSwitchOn)
{
    {
        Layer off;
        off.show();
        off.refreshes(5);
        ASSERT_FALSE(off.drawn.empty());
        EXPECT_FALSE(off.drawn.back().barcode);
        EXPECT_FALSE(off.core.stats().barcode);
    }
    Layer layer(true);
    layer.show();
    layer.refreshes(40);
    ASSERT_GE(layer.drawn.size(), 30U);
    constexpr std::uint64_t kRange = std::uint64_t{1} << protocol::kBarcodeDataBits;
    for (std::size_t index = 1; index < layer.drawn.size(); ++index) {
        ASSERT_TRUE(layer.drawn[index - 1].barcode && layer.drawn[index].barcode);
        const BarcodeValues before = layer.drawn[index - 1].barcode.value_or(BarcodeValues{});
        const BarcodeValues now = layer.drawn[index].barcode.value_or(BarcodeValues{});
        EXPECT_EQ(now.picture, before.picture + 1);
        // Drawn for the next refresh's time, in the strip's quarter-milliseconds.
        const std::uint64_t step = (now.drawnFor + kRange - before.drawnFor) % kRange;
        const double refreshes =
            (layer.drawn[index].target - layer.drawn[index - 1].target) / kPeriod;
        EXPECT_NEAR(static_cast<double>(step),
                    refreshes * kPeriod * 1000.0 * protocol::kBarcodeTicksPerMillisecond, 1.0);
    }
    const auto last = layer.core.stats().barcode;
    ASSERT_TRUE(last && layer.drawn.back().barcode);
    EXPECT_EQ(last.value_or(BarcodeValues{}).picture,
              layer.drawn.back().barcode.value_or(BarcodeValues{}).picture);
}

TEST(TraceLayerCore, AsksForFramesAndDrawsEachOneMade)
{
    Layer layer;
    layer.show();
    layer.refreshes(120);
    EXPECT_GE(layer.requests, 100);
    ASSERT_GE(layer.made, 100);
    // Every frame made was drawn, in order, none twice.
    int next = 1;
    for (const Layer::Seen& picture : layer.drawn) {
        if (picture.frame == 0) {
            continue; // Drawn before the first frame came.
        }
        EXPECT_EQ(picture.frame, next) << "picture " << picture.picture;
        next = picture.frame + 1;
    }
    EXPECT_GE(next, layer.made);
    EXPECT_EQ(layer.core.stats().submitted, layer.drawn.size());
    EXPECT_EQ(layer.core.stats().drawnWidth, 640U);
    EXPECT_EQ(layer.core.stats().drawnHeight, 360U);
}

// The benchmark reads from the layer how the frames' traces were drawn and what a picture cost the
// GPU: the renderer's own counts as of the newest picture, and the GPU's times added up.
TEST(TraceLayerCore, ReportsHowTheTracesWereDrawnAndTheGpusTime)
{
    Layer layer;
    layer.show();
    layer.refreshes(30);
    ASSERT_GE(layer.drawn.size(), 2U);
    TraceLayerCore::Stats stats = layer.core.stats();
    EXPECT_EQ(stats.traces.whole, 1U);
    EXPECT_EQ(stats.traces.parts, layer.drawn.size() - 1);
    EXPECT_EQ(stats.traces.partColumns, 12 * (layer.drawn.size() - 1));
    EXPECT_EQ(stats.gpuPictures, 0U);
    layer.core.gpuTime(0.002);
    layer.core.gpuTime(0.004);
    stats = layer.core.stats();
    EXPECT_EQ(stats.gpuPictures, 2U);
    EXPECT_NEAR(stats.gpuSeconds, 0.006, 1e-6);
}

// How late the request's timer fired is the editor's to know: it counts as part of the frame's
// making.
TEST(TraceLayerCore, PassesOnHowLateEachRequestWas)
{
    Layer layer;
    layer.show();
    layer.requestLateSeconds = 0.0015;
    layer.refreshes(5);
    EXPECT_EQ(layer.lastLateNanos, 1'500'000U);
    layer.requestLateSeconds = -0.001; // A timer that fired early is not late.
    layer.refreshes(2);
    EXPECT_EQ(layer.lastLateNanos, 0U);
}

// A picture that misses the display's deadline is shown a refresh later, and so is every picture
// after it, until a refresh draws nothing. Once that has lasted, one refresh draws nothing on
// purpose: the pictures are back at the shorter delay, and no frame made was left undrawn.
TEST(TraceLayerCore, ComesBackToTheShorterDelayAfterALatePictureWithNoFrameDropped)
{
    Layer layer;
    layer.show();
    layer.refreshes(120);
    ASSERT_EQ(layer.core.stats().returns, 0U);
    const double wait = layer.core.stats().returnWaitSeconds;
    layer.depth = 2; // The next picture is late.
    layer.refreshes(static_cast<int>(DelayReturn::kFirstWaitSeconds * kRate) + 60);
    EXPECT_EQ(layer.core.stats().returns, 1U);
    EXPECT_EQ(layer.depth, 1);
    layer.refreshes(120);
    EXPECT_EQ(layer.core.stats().returns, 1U) << "it holds";
    // The return worked, so the next one waits no longer than this one did: judged by a picture
    // drawn before it, still on its way to the screen, it would be taken for one that failed, and
    // the traces would stay a refresh late for twice as long after every hiccup.
    EXPECT_EQ(layer.core.stats().returnWaitSeconds, wait);

    int next = 1;
    for (const Layer::Seen& picture : layer.drawn) {
        if (picture.frame != 0) {
            EXPECT_EQ(picture.frame, next) << "picture " << picture.picture;
            next = picture.frame + 1;
        }
    }
    EXPECT_GE(next, layer.made);
}

// With nothing free to draw into, nothing is drawn, the clock goes on, and the next refresh draws
// the newest frame.
TEST(TraceLayerCore, DrawsTheNewestFrameAtTheNextRefreshWhenNoneIsFree)
{
    Layer layer(true);
    layer.show();
    layer.refreshes(40);
    const std::size_t before = layer.drawn.size();
    const Layer::Seen last = layer.drawn.back();
    layer.results.push_back(TraceLayerCore::Surface::Result::kNoneFree);
    layer.refresh();
    EXPECT_EQ(layer.drawn.size(), before);
    EXPECT_EQ(layer.core.stats().refusedDrawables, 1U);
    layer.refresh();
    ASSERT_EQ(layer.drawn.size(), before + 1);
    // The frame made meanwhile, not the one the refused refresh held; the next picture number and
    // the next barcode number, none used up by the refusal.
    EXPECT_EQ(layer.drawn.back().frame, last.frame + 2);
    EXPECT_EQ(layer.drawn.back().picture, last.picture + 1);
    ASSERT_TRUE(layer.drawn.back().barcode && last.barcode);
    EXPECT_EQ(layer.drawn.back().barcode.value_or(BarcodeValues{}).picture,
              last.barcode.value_or(BarcodeValues{}).picture + 1);
    EXPECT_FALSE(layer.core.lost());
}

// The same with no newer frame coming (frozen): the picture refused is still owed, and drawn at
// the next refresh.
TEST(TraceLayerCore, DrawsThePictureItOwesWhenNoneWasFreeAndNoNewFrameComes)
{
    Layer layer;
    layer.limit = 1;
    layer.show();
    layer.refreshes(10);
    const std::size_t before = layer.drawn.size();
    layer.core.redraw();
    layer.results.push_back(TraceLayerCore::Surface::Result::kNoneFree);
    layer.results.push_back(TraceLayerCore::Surface::Result::kNoneFree);
    layer.refreshes(2);
    EXPECT_EQ(layer.drawn.size(), before);
    layer.refreshes(3);
    ASSERT_EQ(layer.drawn.size(), before + 1) << "once";
    EXPECT_EQ(layer.drawn.back().frame, 1);
}

TEST(TraceLayerCore, IsLostOnceDrawingHasFailedForTheConfiguredTimeAndNotBefore)
{
    Layer layer;
    layer.show();
    layer.refreshes(20);
    // Every picture's drawing fails from now on.
    const int untilLost = static_cast<int>(std::ceil(kFailureSeconds * kRate));
    for (int refresh = 0; refresh < untilLost; ++refresh) {
        ASSERT_FALSE(layer.core.lost()) << "after " << refresh << " refreshes";
        const std::size_t before = layer.drawn.size();
        layer.core.completed(TraceLayerCore::Outcome::kFailed);
        layer.refresh();
        EXPECT_EQ(layer.drawn.size(), before + 1) << "the picture is drawn again";
    }
    layer.refresh();
    layer.core.completed(TraceLayerCore::Outcome::kFailed);
    EXPECT_TRUE(layer.core.lost());
    EXPECT_EQ(layer.lostCalls, 1);
    EXPECT_EQ(layer.losses, 0) << "the editor is told on the UI thread";
    layer.core.reportLost();
    EXPECT_EQ(layer.losses, 1);

    // The layer stops being called, asks for no more frames and draws no more.
    const std::size_t drawn = layer.drawn.size();
    const int requests = layer.requests;
    EXPECT_TRUE(layer.refresh().stop);
    layer.core.request(0.0);
    EXPECT_EQ(layer.drawn.size(), drawn);
    EXPECT_EQ(layer.requests, requests);
    EXPECT_FALSE(layer.core.stats().linkRunning);
    layer.core.completed(TraceLayerCore::Outcome::kGone);
    EXPECT_EQ(layer.lostCalls, 1) << "once";
}

TEST(TraceLayerCore, AFailureThatPassesIsForgotten)
{
    Layer layer;
    layer.show();
    layer.refreshes(20);
    const int half = static_cast<int>(kFailureSeconds * kRate / 2.0);
    for (int round = 0; round < 4; ++round) {
        for (int refresh = 0; refresh < half; ++refresh) {
            layer.core.completed(TraceLayerCore::Outcome::kFailed);
            layer.refresh();
        }
        layer.core.completed(TraceLayerCore::Outcome::kDone);
        layer.refresh();
    }
    EXPECT_FALSE(layer.core.lost());
}

TEST(TraceLayerCore, IsLostAtOnceWhenTheDeviceIsGoneOrGraphicsMemoryIsRefused)
{
    {
        Layer layer;
        layer.show();
        layer.refreshes(5);
        layer.core.completed(TraceLayerCore::Outcome::kGone);
        EXPECT_TRUE(layer.core.lost());
        EXPECT_EQ(layer.lostCalls, 1);
    }
    {
        Layer layer;
        layer.show();
        layer.refreshes(5);
        layer.results.push_back(TraceLayerCore::Surface::Result::kFailedForGood);
        layer.core.redraw();
        layer.refresh();
        EXPECT_TRUE(layer.core.lost());
        EXPECT_EQ(layer.lostCalls, 1);
        EXPECT_TRUE(layer.refresh().stop);
    }
    {
        Layer layer;
        layer.core.failedToStart();
        EXPECT_TRUE(layer.core.lost());
        EXPECT_EQ(layer.lostCalls, 1);
        layer.show();
        EXPECT_FALSE(layer.running) << "nothing to start";
    }
}

// A draw that fails (a graphics device being made again) and then works: the picture is drawn at
// the next refresh and nothing is lost.
TEST(TraceLayerCore, GoesOnWhenADrawFailsAndThenWorks)
{
    Layer layer;
    layer.show();
    layer.refreshes(20);
    const std::size_t before = layer.drawn.size();
    for (int failure = 0; failure < 5; ++failure) {
        layer.results.push_back(TraceLayerCore::Surface::Result::kFailed);
    }
    layer.refreshes(5);
    EXPECT_EQ(layer.drawn.size(), before);
    EXPECT_FALSE(layer.core.lost());
    layer.refresh();
    ASSERT_EQ(layer.drawn.size(), before + 1);
    EXPECT_EQ(layer.drawn.back().frame, layer.made) << "the newest frame";
    layer.core.completed(TraceLayerCore::Outcome::kDone);
    // The failures before do not count against a later one.
    layer.time += kFailureSeconds;
    layer.results.push_back(TraceLayerCore::Surface::Result::kFailed);
    layer.refresh();
    EXPECT_FALSE(layer.core.lost());
}

TEST(TraceLayerCore, ADrawFailingForTheConfiguredTimeIsLost)
{
    Layer layer;
    layer.show();
    layer.refreshes(20);
    const int untilLost = static_cast<int>(std::ceil(kFailureSeconds * kRate));
    for (int refresh = 0; refresh < untilLost; ++refresh) {
        ASSERT_FALSE(layer.core.lost()) << "after " << refresh << " refreshes";
        layer.results.push_back(TraceLayerCore::Surface::Result::kFailed);
        layer.refresh();
    }
    layer.results.push_back(TraceLayerCore::Surface::Result::kFailed);
    layer.refresh();
    layer.results.push_back(TraceLayerCore::Surface::Result::kFailed);
    layer.refresh();
    EXPECT_TRUE(layer.core.lost());
    EXPECT_EQ(layer.lostCalls, 1);
}

TEST(TraceLayerCore, HidesAndPausesWithThePageAndWaitsForTheNextPagesView)
{
    Layer layer;
    layer.show();
    layer.refreshes(10);
    ASSERT_TRUE(layer.visible);
    layer.apply(layer.core.setPageShown(false));
    EXPECT_FALSE(layer.visible);
    EXPECT_FALSE(layer.running);
    EXPECT_FALSE(layer.core.stats().linkRunning);
    layer.apply(layer.core.setPageShown(true));
    EXPECT_FALSE(layer.visible) << "the page before's view is not this page's";
    layer.apply(layer.core.setTraceView(TraceView{}));
    EXPECT_TRUE(layer.visible);
    EXPECT_TRUE(layer.running);
    EXPECT_TRUE(layer.core.stats().linkRunning);
}

// A platform whose refresh time is not the moment of the call (Windows: the grid's time of the
// vertical blank, while its thread runs a varying while later) gives the engine's time of that
// refresh, and frames are placed by it: whole refreshes apart, however late each call came.
// Placed by the clock as read at the call, every frame would carry its call's lateness, and the
// traces would move unevenly.
TEST(TraceLayerCore, PlacesFramesByTheEngineTimeItIsGivenNotByWhenItWasCalled)
{
    Layer layer;
    layer.givesEngineTime = true;
    layer.show();
    layer.refreshes(engine::FramePacing::kLeadCallbacks + 5);
    const std::vector<double> lateness{0.0001, 0.0009, 0.0003, 0.002, 0.0, 0.0012};
    std::vector<std::uint64_t> placed;
    for (std::size_t index = 0; index < 60; ++index) {
        layer.callLate = lateness[index % lateness.size()];
        layer.refresh();
        // Read just before the next refresh, past the moment this one's frame is placed at.
        placed.push_back(layer.pacing.clock(
            static_cast<std::uint64_t>(std::llround((layer.time + 0.9 * kPeriod) * 1e9))));
    }
    for (std::size_t index = 1; index < placed.size(); ++index) {
        // Within a twentieth of a millisecond: a fraction of the least lateness given.
        EXPECT_NEAR(static_cast<double>(placed[index] - placed[index - 1]) / 1e9, kPeriod, 0.00005)
            << "at refresh " << index;
    }
}

// The platform is told to start or stop being called only when that changes. The page sends a
// trace view at every frame while a view is dragged: told to start again at each, a layer would
// start its wait for the display over every time, and draw nothing while the drag lasts.
TEST(TraceLayerCore, SaysToStartOrStopOnlyWhenThatChanges)
{
    Layer layer;
    layer.show();
    ASSERT_TRUE(layer.running);
    EXPECT_EQ(layer.core.setTraceView(TraceView{}).run, std::nullopt);
    EXPECT_EQ(layer.core.setPlaced(true, true).run, std::nullopt);
    EXPECT_EQ(layer.core.setPageShown(true).run, std::nullopt);
    EXPECT_EQ(layer.core.setPlaced(true, false).run, std::optional<bool>(false));
    EXPECT_EQ(layer.core.setPlaced(true, false).run, std::nullopt);
    EXPECT_EQ(layer.core.setTraceView(TraceView{}).run, std::nullopt);
    EXPECT_EQ(layer.core.setPlaced(true, true).run, std::optional<bool>(true));
    EXPECT_EQ(layer.core.setPlaced(true, true).run, std::nullopt);
}

TEST(TraceLayerCore, PausesOffScreenAndHidesOnAScreenShorterThanTheChrome)
{
    Layer layer;
    layer.show();
    layer.apply(layer.core.setPlaced(true, false));
    EXPECT_TRUE(layer.visible);
    EXPECT_FALSE(layer.running);
    layer.apply(layer.core.setPlaced(true, true));
    EXPECT_TRUE(layer.running);
    layer.apply(layer.core.setPlaced(false, true));
    EXPECT_FALSE(layer.visible);
    EXPECT_FALSE(layer.running);
}

// A platform that cannot say where pictures landed reports none: no refresh is given up for a
// return, and nothing is counted as shown or missed.
TEST(TraceLayerCore, WithNoLandingReportedItNeverGivesUpARefresh)
{
    Layer layer;
    layer.lands = false;
    layer.show();
    layer.refreshes(static_cast<int>(3.0 * DelayReturn::kFirstWaitSeconds * kRate));
    const auto stats = layer.core.stats();
    EXPECT_EQ(stats.returns, 0U);
    EXPECT_EQ(stats.shown.presented, 0U);
    EXPECT_EQ(stats.shown.refreshesWithoutNewFrame, 0U);
    EXPECT_EQ(stats.submitted, layer.drawn.size());
}

TEST(TraceLayerCore, TakesAnotherDisplaysRate)
{
    Layer layer;
    layer.show();
    layer.refreshes(40);
    EXPECT_EQ(layer.core.stats().ticksPerFrame, 1);
    layer.core.displayChanged(240.0);
    layer.refresh();
    EXPECT_GT(layer.core.stats().ticksPerFrame, 1);
}

TEST(TraceLayerCore, CallsNoHookOnceStopped)
{
    Layer layer;
    layer.show();
    layer.refreshes(10);
    layer.core.completed(TraceLayerCore::Outcome::kGone);
    layer.core.stop();
    const int takes = layer.takeCalls;
    const int requests = layer.requests;
    const std::size_t drawn = layer.drawn.size();
    layer.core.redraw();
    layer.refreshes(5);
    layer.core.request(0.0);
    layer.core.reportLost();
    EXPECT_FALSE(layer.core.running(true));
    EXPECT_EQ(layer.takeCalls, takes);
    EXPECT_EQ(layer.requests, requests);
    EXPECT_EQ(layer.drawn.size(), drawn);
    EXPECT_EQ(layer.losses, 0);
}

} // namespace
} // namespace orizon::editor
