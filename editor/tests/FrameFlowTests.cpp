#include "editor/FrameFlow.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

namespace orizon::editor {
namespace {

// Runs posted work only when the test says so, like a busy UI thread.
class ManualDispatcher final : public UiDispatcher
{
public:
    void post(std::function<void()> work) override { queue.push_back(std::move(work)); }
    void every(std::chrono::milliseconds /*interval*/, std::function<void()> /*work*/) override {}

    void runAll()
    {
        while (!queue.empty()) {
            auto work = std::move(queue.front());
            queue.pop_front();
            work();
        }
    }

    std::deque<std::function<void()>> queue;
};

class FrameFlowTest : public ::testing::Test
{
protected:
    void runFree()
    {
        engine.settings().set(protocol::SettingId::kTimeBase,
                              static_cast<double>(protocol::TimeBase::kFree));
        engine.settings().set(protocol::SettingId::kFreeSpan, 1.0);
    }

    // Trigger in Normal, which holds on silence.
    void holdOnSilence()
    {
        engine.settings().set(protocol::SettingId::kTimeBase,
                              static_cast<double>(protocol::TimeBase::kTrigger));
        engine.settings().set(protocol::SettingId::kTriggerMode,
                              static_cast<double>(protocol::TriggerMode::kNormal));
    }

    void SetUp() override
    {
        engine.prepare(48000.0);
        // These tests run free at 1 s (always a frame); Beats is the default.
        runFree();
        writeSamples(48000);
        analyzer.setColumns(200);
        // Time is the test's: a native editor's page is given frames by it.
        flow.measureDisplayFrames({}, [this] { return now; });
    }

    // A sine at 441 Hz, continuous from call to call, with the host's clock playing at 120 BPM.
    void playSine(int count, bool silent = false)
    {
        std::vector<float> samples(static_cast<std::size_t>(count), 0.0f);
        if (!silent) {
            for (int index = 0; index < count; ++index) {
                const auto at = static_cast<double>(played + static_cast<std::uint64_t>(index));
                samples[static_cast<std::size_t>(index)] = static_cast<float>(
                    0.5 * std::sin(2.0 * std::numbers::pi * 441.0 * at / 48000.0));
            }
        }
        std::array<const float*, 2> channels{samples.data(), samples.data()};
        engine.captureRing().write(channels.data(), 2, count);
        engine.timeline().advance({.playing = true,
                                   .positionValid = true,
                                   .quarterNotes = static_cast<double>(played) / 24000.0,
                                   .tempoValid = true,
                                   .tempo = 120.0},
                                  count, 48000.0);
        played += static_cast<std::uint64_t>(count);
    }

    // What one refresh of a native editor did.
    struct Refreshed
    {
        bool drawn = false; // The display took a new frame.
        bool given = false; // The page was given one.
    };

    // One display refresh of a native editor at `rate` refreshes a second: the audio that arrived,
    // the display's request, the worker's step, the display taking its frame and the host's main
    // thread delivering the page's, whose page asks again at once, as it does after each frame.
    Refreshed refresh(double rate = 60.0, bool silent = false)
    {
        playSine(static_cast<int>(std::lround(48000.0 / rate)), silent);
        now += static_cast<std::uint64_t>(std::llround(1e9 / rate));
        flow.requestForDisplay();
        flow.step();
        Refreshed out;
        out.drawn = flow.takeDisplayFrame(shown);
        const int before = delivered;
        dispatcher.runAll();
        out.given = delivered > before;
        if (out.given) {
            givenAt.push_back(now);
            flow.grantCredit();
        }
        return out;
    }

    // Refreshes until the page has just been given a frame, so that its next is not yet due.
    void untilGiven()
    {
        for (int tries = 0; tries < 120; ++tries) {
            if (refresh().given) {
                return;
            }
        }
        FAIL() << "the page was given no frame in two seconds";
    }

    static constexpr auto kReadoutNanos =
        static_cast<std::uint64_t>(protocol::kReadoutIntervalSeconds * 1e9);

    void writeSamples(int count, float level = 0.25f)
    {
        std::vector<float> samples(static_cast<std::size_t>(count), level);
        std::array<const float*, 2> channels{samples.data(), samples.data()};
        engine.captureRing().write(channels.data(), 2, count);
    }

    engine::Engine engine;
    engine::Analyzer analyzer{engine};
    ManualDispatcher dispatcher;
    std::uint64_t now = 1'000'000'000;  // The flow's clock, in nanoseconds.
    std::uint64_t played = 0;           // Samples of playSine so far.
    std::vector<std::byte> shown;       // The frame the display last took.
    std::vector<std::uint64_t> givenAt; // When refresh() saw the page given a frame.
    int delivered = 0;
    std::uint8_t lastFlags = 0;
    std::vector<std::byte> lastDelivered;
    FrameFlow flow{analyzer, dispatcher, [this](std::span<const std::byte> frame) {
                       EXPECT_GE(frame.size(), protocol::FrameHeader::kSize);
                       lastDelivered.assign(frame.begin(), frame.end());
                       lastFlags =
                           static_cast<std::uint8_t>(frame[protocol::FrameHeader::kFlagsOffset]);
                       ++delivered;
                   }};
};

// Without a credit (the page hidden), the worker still advances tempo-synced sweeps, so a sweep
// longer than the capture misses nothing meanwhile.
TEST_F(FrameFlowTest, AdvancesSweepsWithoutACredit)
{
    engine.settings().set(protocol::SettingId::kTimeBase,
                          static_cast<double>(protocol::TimeBase::kBeats));
    engine.settings().set(protocol::SettingId::kBeatSpan,
                          static_cast<double>(protocol::BeatSpan::kFourBars));
    // At 20 BPM four bars are 48 s, more than the capture holds; play 60 s in 10 ms blocks.
    std::uint64_t sample = 0;
    for (int block = 0; block < 6000; ++block) {
        writeSamples(480);
        engine.timeline().advance({.playing = true,
                                   .positionValid = true,
                                   .quarterNotes = static_cast<double>(sample) / 144000.0,
                                   .tempoValid = true,
                                   .tempo = 20.0},
                                  480, 48000.0);
        sample += 480;
        if (block % 100 == 0) {
            flow.step();
        }
    }
    EXPECT_EQ(delivered, 0);
    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    ASSERT_EQ(delivered, 1);
    EXPECT_EQ(lastFlags & static_cast<std::uint8_t>(protocol::FrameFlag::kPartial), 0)
        << "the whole sweep was placed while no frame was wanted";
}

TEST_F(FrameFlowTest, ProducesNothingWithoutACredit)
{
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 0);
}

// Fault injection: a page that never loads never asks for a frame. However long the editor stays
// open, the worker hands the UI thread nothing, so no work or frame queues up for it.
TEST_F(FrameFlowTest, QueuesNothingForAPageThatNeverAsks)
{
    for (int step = 0; step < 1000; ++step) {
        writeSamples(480);
        flow.step();
        ASSERT_TRUE(dispatcher.queue.empty()) << "step " << step;
    }
    EXPECT_EQ(delivered, 0);
    // A page that loads late gets a frame on its first request.
    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1);
}

TEST_F(FrameFlowTest, DeliversOneFramePerCreditOnTheUiThread)
{
    flow.grantCredit();
    flow.step();
    EXPECT_EQ(delivered, 0) << "delivery waits for the UI thread";
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1);

    writeSamples(480);
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1) << "the credit was used";

    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 2);
}

// A UI that stops returning credits (hidden page) stops production, and nothing piles up.
TEST_F(FrameFlowTest, BuildsNoBacklogWhileTheUiIsBusy)
{
    flow.grantCredit();
    for (int step = 0; step < 50; ++step) {
        writeSamples(480);
        flow.step();
    }
    EXPECT_EQ(dispatcher.queue.size(), 1u);
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1);
}

TEST_F(FrameFlowTest, KeepsTheCreditWhenThereIsNothingNew)
{
    holdOnSilence();
    std::vector<float> silence(48000, 0.0f);
    std::array<const float*, 2> channels{silence.data(), silence.data()};
    engine.captureRing().write(channels.data(), 2, 48000);

    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 0);

    runFree();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1) << "the unused credit still allows the next frame";
}

// ----- macOS native drawing (AD-30) -----

// The display link's request makes one frame, which its thread takes once; the page gets nothing
// it did not ask for.
TEST_F(FrameFlowTest, MakesOneFramePerDisplayRequestForTheDisplayToTake)
{
    flow.setNative(true);
    std::vector<std::byte> taken;
    EXPECT_FALSE(flow.takeDisplayFrame(taken)) << "nothing asked for yet";
    flow.requestForDisplay();
    flow.step();
    ASSERT_TRUE(flow.takeDisplayFrame(taken));
    EXPECT_GE(taken.size(), protocol::FrameHeader::kSize);
    EXPECT_FALSE(flow.takeDisplayFrame(taken)) << "taken once";
    writeSamples(480);
    flow.step();
    EXPECT_FALSE(flow.takeDisplayFrame(taken)) << "one frame per request";
    dispatcher.runAll();
    EXPECT_EQ(delivered, 0);
}

// The page's fetch in native mode makes no frame of its own: it is answered with a copy of the
// next frame made for the display, so readouts and hover read the frame on screen.
TEST_F(FrameFlowTest, AnswersThePagesFetchWithACopyOfTheDisplaysFrame)
{
    flow.setNative(true);
    flow.grantCredit();
    for (int step = 0; step < 10; ++step) {
        writeSamples(480);
        flow.step();
    }
    dispatcher.runAll();
    EXPECT_EQ(delivered, 0) << "the page's fetch alone makes no frame";
    std::vector<std::byte> copied;
    FrameFlow copying{analyzer, dispatcher, [&copied](std::span<const std::byte> frame) {
                          copied.assign(frame.begin(), frame.end());
                      }};
    copying.setNative(true);
    copying.grantCredit();
    copying.requestForDisplay();
    copying.step();
    std::vector<std::byte> taken;
    ASSERT_TRUE(copying.takeDisplayFrame(taken));
    dispatcher.runAll();
    EXPECT_EQ(copied, taken);
}

// One fetch, one copy: once answered, the frames the display draws next queue nothing for the page,
// whose next fetch gets the next one. A page that stops asking (hidden, busy) costs the host's main
// thread nothing per refresh.
TEST_F(FrameFlowTest, AnswersEachOfThePagesFetchesWithOneCopy)
{
    flow.setNative(true);
    flow.grantCredit();
    std::vector<std::byte> taken;
    const auto drawFrame = [&] {
        writeSamples(480);
        flow.requestForDisplay();
        flow.step();
        ASSERT_TRUE(flow.takeDisplayFrame(taken));
    };
    drawFrame();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1);
    for (int refresh = 0; refresh < 10; ++refresh) {
        drawFrame();
        ASSERT_TRUE(dispatcher.queue.empty()) << "refresh " << refresh;
    }
    EXPECT_EQ(delivered, 1);
    // The page's next copy is due a readout interval after its last (the frames here are alike).
    now += kReadoutNanos;
    flow.grantCredit();
    drawFrame();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 2);
}

// A frame made while the page's fetch is closed reaches the page once it asks again, though no
// newer frame comes: frozen, or Single after its capture, the engine makes one frame and then
// none, and the page's Freeze button and readouts follow that frame alone.
TEST_F(FrameFlowTest, GivesThePageTheFrameItMissedWhenItAsksAgain)
{
    flow.setNative(true);
    writeSamples(480);
    flow.requestForDisplay();
    flow.step();
    std::vector<std::byte> taken;
    ASSERT_TRUE(flow.takeDisplayFrame(taken));
    flow.grantCredit();
    for (int step = 0; step < 3; ++step) {
        flow.requestForDisplay();
        flow.step(); // Nothing new.
    }
    dispatcher.runAll();
    ASSERT_EQ(delivered, 1);
    EXPECT_EQ(lastDelivered, taken);
    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1) << "the missed frame is given once";
}

// Of several frames drawn while the page's fetch is closed, it gets the newest; and a frame it
// missed never comes after a newer one it was given: frozen, the newer is the last frame there is.
TEST_F(FrameFlowTest, GivesThePageOnlyTheNewestFrameItMissed)
{
    flow.setNative(true);
    std::vector<std::byte> taken;
    float level = 0.1f; // Each frame its own level, so the frames differ.
    const auto drawFrame = [&] {
        level += 0.1f;
        writeSamples(48000, level);
        flow.requestForDisplay();
        flow.step();
        EXPECT_TRUE(flow.takeDisplayFrame(taken));
        return taken;
    };
    const auto oldest = drawFrame();
    drawFrame();
    const auto newest = drawFrame();
    ASSERT_NE(oldest, newest);
    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    ASSERT_EQ(delivered, 1);
    EXPECT_EQ(lastDelivered, newest) << "the newest of the frames missed";

    const auto missed = drawFrame();
    flow.grantCredit();
    const auto given = drawFrame();
    dispatcher.runAll();
    ASSERT_EQ(delivered, 2);
    EXPECT_EQ(lastDelivered, given);
    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 2) << "the older frame missed comes after the newer one given";
    EXPECT_NE(lastDelivered, missed);
}

// In native mode the page's open fetch is not a credit: with no request from the display link the
// worker advances the sweeps, so a sweep longer than the capture is complete when drawn (FR-9.5).
TEST_F(FrameFlowTest, AdvancesSweepsWhileOnlyThePagesFetchIsOpen)
{
    flow.setNative(true);
    flow.grantCredit();
    engine.settings().set(protocol::SettingId::kTimeBase,
                          static_cast<double>(protocol::TimeBase::kBeats));
    engine.settings().set(protocol::SettingId::kBeatSpan,
                          static_cast<double>(protocol::BeatSpan::kFourBars));
    std::uint64_t sample = 0;
    for (int block = 0; block < 6000; ++block) {
        writeSamples(480);
        engine.timeline().advance({.playing = true,
                                   .positionValid = true,
                                   .quarterNotes = static_cast<double>(sample) / 144000.0,
                                   .tempoValid = true,
                                   .tempo = 20.0},
                                  480, 48000.0);
        sample += 480;
        if (block % 100 == 0) {
            flow.step();
        }
    }
    flow.requestForDisplay();
    flow.step();
    std::vector<std::byte> taken;
    ASSERT_TRUE(flow.takeDisplayFrame(taken));
    EXPECT_EQ(static_cast<std::uint8_t>(taken[protocol::FrameHeader::kFlagsOffset]) &
                  static_cast<std::uint8_t>(protocol::FrameFlag::kPartial),
              0)
        << "the whole sweep was placed while only the page's fetch was open";
}

// A frame that would repeat the last (nothing changed) is not made; the display's request stays
// open for the next step that has something new.
TEST_F(FrameFlowTest, KeepsTheDisplaysRequestWhenThereIsNothingNew)
{
    flow.setNative(true);
    holdOnSilence();
    std::vector<float> silence(48000, 0.0f);
    std::array<const float*, 2> channels{silence.data(), silence.data()};
    engine.captureRing().write(channels.data(), 2, 48000);
    flow.requestForDisplay();
    flow.step();
    std::vector<std::byte> taken;
    EXPECT_FALSE(flow.takeDisplayFrame(taken));
    runFree();
    flow.step();
    EXPECT_TRUE(flow.takeDisplayFrame(taken)) << "the open request allows the next frame";
}

// The pacing asks for frames as early as they take to make (FramePacing::frameMade): each frame
// made for the display reports how long it took from when the request was due, the request's
// timer firing late and the worker's wait included, counted from the first request while it was
// open, as a refresh that asks again does not make the frame any quicker.
TEST_F(FrameFlowTest, ReportsHowLongEachDisplayFrameTookFromItsRequest)
{
    std::uint64_t now = 1000;
    std::vector<std::uint64_t> reported;
    flow.measureDisplayFrames([&](std::uint64_t nanos) { reported.push_back(nanos); },
                              [&] { return now; });
    flow.setNative(true);
    flow.requestForDisplay(700); // Its timer fired 700 ns late.
    now = 1500;
    flow.requestForDisplay(); // The next refresh, before the frame is ready.
    now = 4000;
    flow.step();
    std::vector<std::byte> taken;
    ASSERT_TRUE(flow.takeDisplayFrame(taken));
    EXPECT_EQ(reported, std::vector<std::uint64_t>{3700});
}

// A request kept open because there was nothing new to show (silence held, frozen) waited for
// audio, not for the making: the frame that ends that wait reports nothing, so a frozen spell does
// not make the next frames asked for seconds early. The next request is measured again.
TEST_F(FrameFlowTest, ReportsNothingForAFrameThatWaitedForSomethingNew)
{
    std::uint64_t now = 1000;
    std::vector<std::uint64_t> reported;
    flow.measureDisplayFrames([&](std::uint64_t nanos) { reported.push_back(nanos); },
                              [&] { return now; });
    flow.setNative(true);
    holdOnSilence();
    std::vector<float> silence(48000, 0.0f);
    std::array<const float*, 2> channels{silence.data(), silence.data()};
    engine.captureRing().write(channels.data(), 2, 48000);
    flow.requestForDisplay();
    flow.step();
    std::vector<std::byte> taken;
    ASSERT_FALSE(flow.takeDisplayFrame(taken));
    now = 900000000;
    flow.requestForDisplay(); // Refreshes go on asking meanwhile.
    runFree();
    flow.step();
    ASSERT_TRUE(flow.takeDisplayFrame(taken));
    EXPECT_TRUE(reported.empty()) << "reported the wait for audio as making";
    flow.requestForDisplay();
    now += 2000;
    writeSamples(480);
    flow.step();
    ASSERT_TRUE(flow.takeDisplayFrame(taken));
    EXPECT_EQ(reported, std::vector<std::uint64_t>{2000});
}

// Native drawing lost: the page's fetch makes frames again, as on Windows, so readouts stay live.
TEST_F(FrameFlowTest, MakesFramesForThePageAgainOnceNativeDrawingStops)
{
    flow.setNative(true);
    flow.grantCredit();
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 0);
    flow.setNative(false);
    flow.step();
    dispatcher.runAll();
    EXPECT_EQ(delivered, 1);
}

// ----- The page's copies in native mode (AD-30) -----

// A time base, a trigger mode and a display's rate.
struct Pace
{
    protocol::TimeBase timeBase = protocol::TimeBase::kFree;
    protocol::TriggerMode triggerMode = protocol::TriggerMode::kAuto;
    double rate = 60.0;
};

// Every time base, in Trigger with every trigger mode, at the slowest and the fastest display link
// (QS-14) and the common one.
std::vector<Pace> paces()
{
    std::vector<Pace> out;
    for (std::size_t base = 0; base < protocol::kTimeBaseCount; ++base) {
        const auto timeBase = static_cast<protocol::TimeBase>(base);
        const std::size_t modes =
            timeBase == protocol::TimeBase::kTrigger ? protocol::kTriggerModeCount : 1;
        for (std::size_t mode = 0; mode < modes; ++mode) {
            for (const double rate : {50.0, 60.0, 240.0}) {
                out.push_back({.timeBase = timeBase,
                               .triggerMode = static_cast<protocol::TriggerMode>(mode),
                               .rate = rate});
            }
        }
    }
    return out;
}

std::string paceName(const ::testing::TestParamInfo<Pace>& info)
{
    std::string name(protocol::kTimeBaseNames.at(static_cast<std::size_t>(info.param.timeBase)));
    if (info.param.timeBase == protocol::TimeBase::kTrigger) {
        name += '_';
        name += protocol::kTriggerModeNames.at(static_cast<std::size_t>(info.param.triggerMode));
    }
    return name + "_at" + std::to_string(static_cast<int>(info.param.rate)) + "Hz";
}

class FrameFlowPageCopies : public FrameFlowTest, public ::testing::WithParamInterface<Pace>
{
};

// The display takes every frame; the page, which draws none of them, is given a copy as its
// readouts need one, not one per refresh: at most two in any readout interval (one for the
// interval, one when the readouts' values change within it). And it is never left behind: when
// the frame on screen is newer than the page's, the page was given one less than a readout
// interval ago, whether frames keep coming or have stopped (Single, after its capture).
TEST_P(FrameFlowPageCopies, AreGivenAsThePageNeedsThemWhileTheDisplayTakesEveryFrame)
{
    const Pace& pace = GetParam();
    engine.settings().set(protocol::SettingId::kTimeBase, static_cast<double>(pace.timeBase));
    engine.settings().set(protocol::SettingId::kTriggerMode, static_cast<double>(pace.triggerMode));
    flow.setNative(true);
    flow.grantCredit();
    // The first second fills what a triggered frame needs; the next two are counted.
    const int warmUp = static_cast<int>(pace.rate);
    const int refreshes = static_cast<int>(3.0 * pace.rate);
    int drawn = 0;
    for (int index = 0; index < refreshes; ++index) {
        const bool took = refresh(pace.rate).drawn;
        drawn += took && index >= warmUp ? 1 : 0;
        if (!givenAt.empty() && shown != lastDelivered) {
            ASSERT_LT(now - givenAt.back(), kReadoutNanos)
                << "refresh " << index << ": the page is behind the screen and overdue";
        }
    }
    // Single draws its one capture and stops; every other mode draws on.
    const bool goesOn = pace.triggerMode != protocol::TriggerMode::kSingle;
    if (goesOn) {
        EXPECT_GE(drawn, (refreshes - warmUp) * 9 / 10) << "the display takes a frame each refresh";
    }
    ASSERT_GE(givenAt.size(), goesOn ? 3U : 1U);
    for (std::size_t index = 2; index < givenAt.size(); ++index) {
        ASSERT_GE(givenAt[index] - givenAt[index - 2], kReadoutNanos)
            << "three copies within a readout interval, ending at " << givenAt[index];
    }
}

INSTANTIATE_TEST_SUITE_P(Paces, FrameFlowPageCopies, ::testing::ValuesIn(paces()), paceName);

// A change the page's labels, markers and controls follow reaches it with the frame that carries
// it, however lately it was given the one before: a freeze and its end, another time base, another
// span, a zoomed view.
TEST_F(FrameFlowTest, GivesThePageAFrameWhoseStructureChangedAtOnce)
{
    flow.setNative(true);
    flow.grantCredit();
    // `settled`: the page has only just been given a frame (frozen, no frame comes to wait for).
    const auto atOnce = [&](const char* what, const std::function<void()>& change,
                            bool settled = false) {
        if (!settled) {
            untilGiven();
        }
        const std::vector<std::byte> before = lastDelivered;
        change();
        for (int tries = 0; tries < 6; ++tries) {
            const Refreshed refreshed = refresh();
            if (refreshed.drawn && frameStructureDiffers(shown, before)) {
                if (!refreshed.given || givenAt.size() < 2) {
                    ADD_FAILURE() << what << ": held back";
                    return;
                }
                EXPECT_EQ(lastDelivered, shown) << what;
                EXPECT_LT(givenAt.back() - givenAt[givenAt.size() - 2], kReadoutNanos)
                    << what << ": no sooner than the interval gives it anyway";
                return;
            }
        }
        ADD_FAILURE() << what << ": no frame carried the change";
    };
    atOnce("a zoomed view", [&] { analyzer.setView(0.25, 0.75); });
    atOnce("another span", [&] { engine.settings().set(protocol::SettingId::kFreeSpan, 0.5); });
    atOnce("frozen", [&] { analyzer.setFrozen(true); });
    atOnce("resumed", [&] { analyzer.setFrozen(false); }, true);
    atOnce("another time base", [&] {
        engine.settings().set(protocol::SettingId::kTimeBase,
                              static_cast<double>(protocol::TimeBase::kTrigger));
    });
}

// A tempo-synced sweep's bar labels sit over the grid the editor draws: the frame that starts a
// new cycle reaches the page in the refresh that shows it.
TEST_F(FrameFlowTest, GivesThePageTheFrameThatStartsANewSweepCycleAtOnce)
{
    engine.settings().set(protocol::SettingId::kTimeBase,
                          static_cast<double>(protocol::TimeBase::kBeats));
    engine.settings().set(protocol::SettingId::kBeatSpan,
                          static_cast<double>(protocol::BeatSpan::kQuarterBar));
    flow.setNative(true);
    flow.grantCredit();
    const auto cycleOf = [](const std::vector<std::byte>& frame) {
        return std::vector<std::byte>(frame.begin() + protocol::FrameHeader::kCycleStartOffset,
                                      frame.begin() + protocol::FrameHeader::kCycleStartOffset +
                                          sizeof(double));
    };
    int cycles = 0;
    std::vector<std::byte> cycle;
    for (int index = 0; index < 240; ++index) {
        const Refreshed refreshed = refresh();
        if (!refreshed.drawn) {
            continue;
        }
        if (!cycle.empty() && cycleOf(shown) != cycle) {
            ++cycles;
            EXPECT_TRUE(refreshed.given) << "refresh " << index;
            EXPECT_EQ(lastDelivered, shown) << "refresh " << index;
        }
        cycle = cycleOf(shown);
    }
    EXPECT_GE(cycles, 4) << "a quarter bar at 120 BPM is half a second";
}

// When frames stop (Trigger in Normal, the signal gone) the page ends on the last frame made,
// within a readout interval of its last copy; and the first frame after the pause reaches it at
// once, which is what ends its Waiting.
TEST_F(FrameFlowTest, GivesThePageTheLastFrameBeforeAPauseAndTheFirstAfterIt)
{
    holdOnSilence();
    flow.setNative(true);
    flow.grantCredit();
    for (int index = 0; index < 60; ++index) {
        refresh();
    }
    // Normal goes on drawing while the audio it searches still holds a trigger: about a second.
    std::uint64_t lastDrawn = 0;
    for (int index = 0; index < 180; ++index) {
        if (refresh(60.0, true).drawn) {
            lastDrawn = now;
        }
    }
    ASSERT_GT(lastDrawn, 0U);
    ASSERT_LT(lastDrawn, now - 5 * kReadoutNanos) << "the frames stopped with the signal";
    EXPECT_EQ(lastDelivered, shown) << "the page did not end on the last frame made";
    EXPECT_LE(givenAt.back(), lastDrawn + kReadoutNanos + kReadoutNanos / 4);
    // A triggered frame needs the audio after its trigger point too: part of a span.
    for (int index = 0; index < 120; ++index) {
        const Refreshed refreshed = refresh();
        if (refreshed.drawn) {
            EXPECT_TRUE(refreshed.given) << "the first frame after the pause";
            EXPECT_EQ(lastDelivered, shown);
            return;
        }
    }
    FAIL() << "no frame after the signal came back";
}

// Frozen, every frame may be the last there is, and the page's cursors and readouts are read off
// it: each one made (a pan) reaches the page in its own refresh.
TEST_F(FrameFlowTest, GivesThePageEveryFrozenFrameAtOnce)
{
    flow.setNative(true);
    flow.grantCredit();
    for (int index = 0; index < 90; ++index) {
        refresh();
    }
    analyzer.setFrozen(true);
    untilGiven();
    int panned = 0;
    for (int step = 1; step <= 6; ++step) {
        analyzer.setPan(0.05 * step);
        const Refreshed refreshed = refresh();
        if (refreshed.drawn) {
            ++panned;
            EXPECT_TRUE(refreshed.given) << "pan " << step;
            EXPECT_EQ(lastDelivered, shown) << "pan " << step;
        }
    }
    EXPECT_GE(panned, 4) << "each pan makes a frame";
}

// Native drawing begun again starts the page anew: its first frame comes at once.
TEST_F(FrameFlowTest, GivesThePageItsFirstFrameAtOnceWheneverNativeDrawingBegins)
{
    flow.setNative(true);
    flow.grantCredit();
    untilGiven();
    flow.setNative(false);
    flow.setNative(true);
    EXPECT_TRUE(refresh().given);
}

std::string fieldName(const ::testing::TestParamInfo<protocol::FrameHeader::Field>& info)
{
    return std::string(info.param.name);
}

class FrameStructure : public ::testing::TestWithParam<protocol::FrameHeader::Field>
{
};

// What the page follows at once is every field of the header but those the protocol marks as
// moving with every frame: a change in any one byte of such a field alone is no change of
// structure, a change in any other field is.
TEST_P(FrameStructure, DiffersWithEveryFieldButThoseThatMoveWithEveryFrame)
{
    const protocol::FrameHeader::Field& field = GetParam();
    std::vector<std::byte> frame(protocol::FrameHeader::kSize, std::byte{0x5A});
    for (std::size_t byte = 0; byte < field.size; ++byte) {
        std::vector<std::byte> other = frame;
        other[field.offset + byte] ^= std::byte{0x01};
        EXPECT_EQ(frameStructureDiffers(frame, other), !field.everyFrame) << "byte " << byte;
        EXPECT_EQ(frameStructureDiffers(other, frame), !field.everyFrame) << "byte " << byte;
    }
}

INSTANTIATE_TEST_SUITE_P(Fields, FrameStructure,
                         ::testing::ValuesIn(protocol::FrameHeader::kFields), fieldName);

// "No value" is NaN, which no number equals, itself included: two frames whose fields all hold it
// are the same structure, or a display with no trigger point, or Compare off, would hand the page
// every frame.
TEST(FrameStructureOfNoValues, IsTheSame)
{
    std::vector<std::byte> frame(protocol::FrameHeader::kSize);
    const float none = std::numeric_limits<float>::quiet_NaN();
    for (std::size_t offset = 0; offset + sizeof(float) <= frame.size(); offset += sizeof(float)) {
        std::memcpy(frame.data() + offset, &none, sizeof(float));
    }
    EXPECT_FALSE(frameStructureDiffers(frame, frame));
    EXPECT_FALSE(frameStructureDiffers(frame, std::vector<std::byte>(frame)));
}

} // namespace
} // namespace orizon::editor
