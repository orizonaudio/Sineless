#include "AllocationCounter.h"
#include "Display.h"
#include "FrameDecoding.h"
#include "engine/Analyzer.h"
#include "engine/Reconstruction.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace orizon::engine {
namespace {

// These tests check which samples a frame shows and where: zoomed in far, read its samples alone
// (DeepZoom tests the wave between them).
DecodedFrame decodeSamples(const std::vector<std::byte>& bytes)
{
    return samplesOnly(decode(bytes));
}

using protocol::ChannelView;
using protocol::FrameFlag;
using protocol::FrameHeader;
using protocol::FrameMode;
using protocol::SettingId;

constexpr double kSampleRate = 48000.0;

// The time base that shows a span of `seconds` as the Seconds time base did before Free was one:
// Trigger up to its longest span, Free above.
protocol::TimeBase timeBaseFor(double seconds)
{
    return seconds > protocol::kLongestTriggerSpanSeconds ? protocol::TimeBase::kFree
                                                          : protocol::TimeBase::kTrigger;
}

// Sets the span of the time base that shows `seconds` (timeBaseFor), leaving the time base as is.
void setSpan(Engine& engine, double seconds)
{
    engine.settings().set(timeBaseFor(seconds) == protocol::TimeBase::kFree
                              ? SettingId::kFreeSpan
                              : SettingId::kTriggerSpan,
                          seconds);
}

// Shows `seconds` in the time base that holds it, at that span.
void showSpan(Engine& engine, double seconds)
{
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(timeBaseFor(seconds)));
    setSpan(engine, seconds);
}

// The Free time base at `seconds`.
void runFree(Engine& engine, double seconds)
{
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kFree));
    engine.settings().set(SettingId::kFreeSpan, seconds);
}

class AnalyzerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        engine.prepare(kSampleRate);
        // These tests use the Trigger time base at a 20 ms span unless they set another.
        engine.settings().set(SettingId::kTimeBase,
                              static_cast<double>(protocol::TimeBase::kTrigger));
        engine.settings().set(SettingId::kTriggerSpan, 0.02);
    }

    // Appends a tone on L and the same tone at half amplitude on R.
    void writeTone(double frequency, double seconds, double amplitude)
    {
        const auto count = static_cast<std::size_t>(seconds * kSampleRate);
        std::vector<float> left(count);
        std::vector<float> right(count);
        const std::uint64_t start = engine.captureRing().writeIndex();
        for (std::size_t i = 0; i < count; ++i) {
            const double time = static_cast<double>(start + i) / kSampleRate;
            left[i] =
                static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * frequency * time));
            right[i] = left[i] * 0.5f;
        }
        std::array<const float*, 2> channels{left.data(), right.data()};
        engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
    }

    void writeSilence(double seconds) { writeTone(0.0, seconds, 0.0); }

    // Appends `count` samples that hold their own index on both channels, so a frame's raw points
    // say which samples it shows.
    void writeRamp(std::size_t count)
    {
        std::vector<float> ramp(count);
        const std::uint64_t start = engine.captureRing().writeIndex();
        for (std::size_t i = 0; i < count; ++i) {
            ramp[i] = static_cast<float>(start + i);
        }
        std::array<const float*, 2> channels{ramp.data(), ramp.data()};
        engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
    }

    void setTriggerMode(protocol::TriggerMode mode)
    {
        engine.settings().set(SettingId::kTriggerMode, static_cast<double>(mode));
    }

    // The pan reach of the next frame, in seconds; NaN if none comes.
    float producePanReach()
    {
        std::vector<std::byte> bytes;
        if (!analyzer.produce(bytes)) {
            return std::numeric_limits<float>::quiet_NaN();
        }
        return get<float>(bytes, FrameHeader::kPanReachOffset);
    }

    std::optional<DecodedFrame> produce()
    {
        std::vector<std::byte> bytes;
        if (!analyzer.produce(bytes)) {
            return std::nullopt;
        }
        return decodeSamples(bytes);
    }

    Engine engine;
    Analyzer analyzer{engine};
};

// Views keep their columns from frame to frame; what they show must equal a fresh reduction.
TEST_F(AnalyzerTest, KeepsRollColumnsInStepWithAFreshReduction)
{
    showSpan(engine, 2.0);                                   // Rolls.
    engine.settings().set(SettingId::kChannelViews, 0b0101); // L and M.
    analyzer.setColumns(400);
    writeTone(220.0, 2.5, 0.5);
    std::optional<DecodedFrame> frame;
    for (int step = 0; step < 30; ++step) {
        writeTone(220.0 + step, 0.01, 0.5);
        if (auto produced = produce()) {
            frame = std::move(produced);
        }
    }
    ASSERT_TRUE(frame);
    ASSERT_TRUE(frame->has(FrameFlag::kFreeRunning));
    Analyzer fresh(engine);
    fresh.setColumns(400);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(fresh.produce(bytes));
    EXPECT_EQ(decodeSamples(bytes).data, frame->data) << "frame by frame equals all at once";
}

TEST_F(AnalyzerTest, KeepsSweepColumnsInStepWithAFreshReduction)
{
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    engine.settings().set(SettingId::kBeatSpan,
                          static_cast<double>(protocol::BeatSpan::kQuarterBar));
    engine.settings().set(SettingId::kChannelViews, 0b0011);
    analyzer.setColumns(300);
    std::uint64_t written = 0;
    std::optional<DecodedFrame> frame;
    for (int step = 0; step < 80; ++step) {
        writeTone(330.0 + step, 0.01, 0.5);
        engine.timeline().advance({.playing = true,
                                   .positionValid = true,
                                   .quarterNotes = static_cast<double>(written) / 24000.0,
                                   .tempoValid = true,
                                   .tempo = 120.0},
                                  480, kSampleRate);
        written += 480;
        if (auto produced = produce()) {
            frame = std::move(produced);
        }
    }
    ASSERT_TRUE(frame);
    ASSERT_TRUE(frame->has(FrameFlag::kSynced));
    ASSERT_EQ(frame->mode, FrameMode::kMinMax);
    Analyzer fresh(engine);
    fresh.setColumns(300);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(fresh.produce(bytes));
    EXPECT_EQ(decodeSamples(bytes).data, frame->data) << "frame by frame equals all at once";
}

// Plays half a second of a tone, then `silence` seconds of silence, in Beats mode at 120 BPM with
// frames on the way: the last sweep shown is of the tone, the newest audio silent.
void playBeatsThenSilence(Engine& engine, Analyzer& analyzer, double silence = 1.0)
{
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    engine.settings().set(SettingId::kBeatSpan,
                          static_cast<double>(protocol::BeatSpan::kQuarterBar));
    analyzer.setColumns(300);
    std::vector<std::byte> bytes;
    const auto steps = 50 + static_cast<std::uint64_t>(std::llround(silence * 100.0));
    for (std::uint64_t step = 0; step < steps; ++step) {
        std::vector<float> block(480);
        for (std::size_t i = 0; i < block.size() && step < 50; ++i) {
            const double time = static_cast<double>(step * 480 + i) / kSampleRate;
            block[i] = static_cast<float>(0.5 * std::sin(2 * std::numbers::pi * 330.0 * time));
        }
        std::array<const float*, 2> channels{block.data(), block.data()};
        engine.captureRing().write(channels.data(), 2, 480);
        engine.timeline().advance({.playing = true,
                                   .positionValid = true,
                                   .quarterNotes = static_cast<double>(step * 480) / 24000.0,
                                   .tempoValid = true,
                                   .tempo = 120.0},
                                  480, kSampleRate);
        (void)analyzer.produce(bytes);
    }
}

// An instance the host has not played through has no tempo: in Beats, its clock's 120 BPM is only a
// default, and a sweep placed by it would show bars that are not the project's. Until the host
// reports a tempo, one frame says so and nothing is drawn; then the sweep follows the host's.
// Audio without a tempo, as from a host that reports none, is not placed either. In every display
// mode.
TEST_F(AnalyzerTest, DrawsNoBeatsSweepUntilTheHostReportsATempo)
{
    for (const auto display : everyDisplay()) {
        SCOPED_TRACE(displayName(display));
        Engine fresh;
        fresh.prepare(kSampleRate);
        show(fresh.settings(), display);
        Analyzer view(fresh);
        view.setColumns(300);
        std::vector<float> block(480, 0.25f);
        std::array<const float*, 2> channels{block.data(), block.data()};
        const auto play = [&](bool tempoValid, int blocks) {
            for (int step = 0; step < blocks; ++step) {
                fresh.captureRing().write(channels.data(), 2, 480);
                fresh.timeline().advance({.playing = true,
                                          .positionValid = true,
                                          .tempoValid = tempoValid,
                                          .tempo = 90.0},
                                         480, kSampleRate);
            }
        };
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes)) << "it says why nothing is drawn";
        DecodedFrame frame = decodeSamples(bytes);
        EXPECT_TRUE(frame.has(FrameFlag::kSynced));
        EXPECT_TRUE(frame.has(FrameFlag::kNoTempo));
        EXPECT_EQ(frame.pointCount, 0U);
        EXPECT_EQ(get<float>(bytes, FrameHeader::kSpanQuarterNotesOffset), 0.0f)
            << "no bars made up";
        // Nothing measured yet: every readout travels as no value, never 0.
        for (const float readout : {frame.peak, frame.rms, frame.truePeak, frame.dcOffset,
                                    frame.loudness, frame.correlation}) {
            EXPECT_TRUE(std::isnan(readout)) << "no readouts yet";
        }
        EXPECT_FALSE(view.produce(bytes)) << "once";

        play(false, 20);
        EXPECT_FALSE(view.produce(bytes)) << "audio without a tempo is not placed";

        play(true, 20);
        ASSERT_TRUE(view.produce(bytes));
        frame = decodeSamples(bytes);
        EXPECT_FALSE(frame.has(FrameFlag::kNoTempo));
        EXPECT_GT(frame.pointCount, 0U);
        EXPECT_GT(get<float>(bytes, FrameHeader::kSpanQuarterNotesOffset), 0.0f)
            << "bars placed by the host";
    }
}

// Every frame names the channel its readouts measure, so the page never works it out: in Single
// the readout source when drawn (Side, with L hidden, never the header's zero value, L), else the
// first view drawn (L, with the default views, which leave out the default source, the Mid), and
// L on a mono track whatever the source; from the frame that says there is no tempo yet, and the
// first frame placed, which marks itself Single with no lane set. In Multi this
// track's lane channel (L on a mono track, which reads its one channel), with the lane set that
// marks them multi-track; Single ignores the lane channel.
TEST_F(AnalyzerTest, NamesTheReadoutChannelInEveryFrame)
{
    struct Track
    {
        const char* name;
        int channels;
        unsigned views;
        protocol::ChannelView source;
        protocol::ChannelView measured; // In Single.
    };
    constexpr std::array kTracks{
        Track{.name = "source drawn",
              .channels = 2,
              .views = 0b1100,
              .source = protocol::ChannelView::kSide,
              .measured = protocol::ChannelView::kSide},
        Track{.name = "source hidden",
              .channels = 2,
              .views = 0b0011,
              .source = protocol::ChannelView::kMid,
              .measured = protocol::ChannelView::kLeft},
        Track{.name = "mono",
              .channels = 1,
              .views = 0b1100,
              .source = protocol::ChannelView::kSide,
              .measured = protocol::ChannelView::kLeft},
    };
    for (const auto display : everyDisplay()) {
        for (std::size_t laneIndex = 0; laneIndex < protocol::kChannelViewCount; ++laneIndex) {
            for (const Track& track : kTracks) {
                const auto laneChannel = static_cast<protocol::ChannelView>(laneIndex);
                SCOPED_TRACE(::testing::Message() << displayName(display) << ", lane channel "
                                                  << laneIndex << ", " << track.name);
                const bool single = !isMulti(display);
                Engine fresh;
                fresh.prepare(kSampleRate);
                fresh.setInputChannels(track.channels);
                show(fresh.settings(), display);
                fresh.settings().set(SettingId::kLaneChannel, static_cast<double>(laneChannel));
                fresh.settings().set(SettingId::kChannelViews, static_cast<double>(track.views));
                fresh.settings().set(SettingId::kReadoutSource, static_cast<double>(track.source));
                // The trigger chooses by the same rule: its source, drawn or not, names the same
                // view.
                fresh.settings().set(SettingId::kTriggerSource, static_cast<double>(track.source));
                Analyzer view(fresh);
                view.setColumns(300);
                std::vector<float> block(480, 0.25f);
                std::array<const float*, 2> channels{block.data(), block.data()};
                const auto expected = single                ? track.measured
                                      : track.channels == 1 ? protocol::ChannelView::kLeft
                                                            : laneChannel;
                std::vector<std::byte> bytes;
                ASSERT_TRUE(view.produce(bytes));
                DecodedFrame frame = decodeSamples(bytes);
                ASSERT_TRUE(frame.has(FrameFlag::kNoTempo));
                EXPECT_EQ(frame.readoutView, expected) << "no tempo";
                EXPECT_EQ(frame.triggerView, expected) << "no tempo";
                EXPECT_EQ(frame.laneSet != 0, !single) << "no tempo";

                for (int step = 0; step < 20; ++step) {
                    fresh.captureRing().write(channels.data(), 2, 480);
                    fresh.timeline().advance(
                        {.playing = true, .positionValid = true, .tempoValid = true, .tempo = 90.0},
                        480, kSampleRate);
                }
                ASSERT_TRUE(view.produce(bytes));
                frame = decodeSamples(bytes);
                ASSERT_FALSE(frame.has(FrameFlag::kNoTempo));
                EXPECT_EQ(frame.readoutView, expected) << "placed";
                EXPECT_EQ(frame.triggerView, expected) << "placed";
                EXPECT_EQ(frame.laneSet != 0, !single) << "placed";
            }
        }
    }
}

// Without a host tempo, a track turned mono gets a new frame saying so, which names L, the one
// channel it now has, not the channel measured on the stereo track. In Single, where the readout
// source applies.
TEST_F(AnalyzerTest, RenamesTheReadoutChannelWithNoTempoWhenTheTrackTurnsMono)
{
    Engine fresh;
    fresh.prepare(kSampleRate);
    fresh.setInputChannels(2);
    fresh.settings().set(SettingId::kReadoutSource,
                         static_cast<double>(protocol::ChannelView::kRight));
    fresh.settings().set(SettingId::kTriggerSource,
                         static_cast<double>(protocol::ChannelView::kRight));
    Analyzer view(fresh);
    view.setColumns(300);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(view.produce(bytes));
    ASSERT_TRUE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
    ASSERT_EQ(decodeSamples(bytes).readoutView, protocol::ChannelView::kRight);
    ASSERT_EQ(decodeSamples(bytes).triggerView, protocol::ChannelView::kRight);
    EXPECT_FALSE(view.produce(bytes)) << "nothing changed";

    fresh.setInputChannels(1);
    ASSERT_TRUE(view.produce(bytes)) << "the track changed";
    EXPECT_TRUE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
    EXPECT_EQ(decodeSamples(bytes).readoutView, protocol::ChannelView::kLeft);
    EXPECT_EQ(decodeSamples(bytes).triggerView, protocol::ChannelView::kLeft);
}

// Without a host tempo, the frame saying so follows what the user does: frozen and unfrozen, so the
// page's Freeze button and chips follow it. A freeze made before the tempo holds none, so it
// places nothing even once the host reports one; live again, the sweep follows the host. In every
// display mode.
TEST_F(AnalyzerTest, SaysThereIsNoTempoFrozenAndUnfrozen)
{
    for (const auto display : everyDisplay()) {
        SCOPED_TRACE(displayName(display));
        Engine fresh;
        fresh.prepare(kSampleRate);
        show(fresh.settings(), display);
        Analyzer view(fresh);
        view.setColumns(300);
        std::vector<float> block(480, 0.25f);
        std::array<const float*, 2> channels{block.data(), block.data()};
        const auto play = [&](bool tempoValid) {
            for (int step = 0; step < 20; ++step) {
                fresh.captureRing().write(channels.data(), 2, 480);
                fresh.timeline().advance({.playing = true,
                                          .positionValid = true,
                                          .tempoValid = tempoValid,
                                          .tempo = 90.0},
                                         480, kSampleRate);
            }
        };
        const auto noTempoFrame = [&](bool frozen) {
            std::vector<std::byte> bytes;
            ASSERT_TRUE(view.produce(bytes));
            const DecodedFrame frame = decodeSamples(bytes);
            EXPECT_TRUE(frame.has(FrameFlag::kNoTempo));
            EXPECT_EQ(frame.has(FrameFlag::kFrozen), frozen);
            EXPECT_EQ(frame.pointCount, 0U);
        };
        std::vector<std::byte> bytes;

        noTempoFrame(false);
        play(false);
        view.setFrozen(true);
        noTempoFrame(true);
        play(true); // The host reports a tempo while frozen.
        EXPECT_FALSE(view.produce(bytes)) << "the freeze holds no tempo: still nothing placed";
        view.setFrozen(false);
        ASSERT_TRUE(view.produce(bytes)) << "live, the sweep follows the host";
        EXPECT_FALSE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
        EXPECT_GT(decodeSamples(bytes).pointCount, 0U);
    }
}

// Switched to Seconds from Beats before the host reported a tempo, with nothing to trigger on,
// Normal and Single show the newest span at once, as after a Beats sweep. In every display mode.
TEST_F(AnalyzerTest, ShowsTheNewestSpanOnSwitchingToSecondsBeforeATempo)
{
    for (const auto display : everyDisplay()) {
        for (const auto mode : {protocol::TriggerMode::kNormal, protocol::TriggerMode::kSingle}) {
            SCOPED_TRACE(::testing::Message()
                         << displayName(display) << ", trigger " << static_cast<int>(mode));
            Engine fresh;
            fresh.prepare(kSampleRate);
            show(fresh.settings(), display);
            fresh.settings().set(SettingId::kTriggerMode, static_cast<double>(mode));
            setSpan(fresh, 0.02);
            Analyzer view(fresh);
            view.setColumns(300);
            std::vector<std::byte> bytes;
            ASSERT_TRUE(view.produce(bytes));
            ASSERT_TRUE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
            std::vector<float> silence(24000, 0.0f);
            std::array<const float*, 2> channels{silence.data(), silence.data()};
            fresh.captureRing().write(channels.data(), 2, static_cast<int>(silence.size()));
            fresh.settings().set(SettingId::kTimeBase,
                                 static_cast<double>(protocol::TimeBase::kTrigger));
            ASSERT_TRUE(view.produce(bytes)) << "the switch shows at once";
            const DecodedFrame frame = decodeSamples(bytes);
            EXPECT_FALSE(frame.has(FrameFlag::kSynced));
            EXPECT_FALSE(frame.has(FrameFlag::kNoTempo));
            EXPECT_FALSE(frame.has(FrameFlag::kTriggered));
        }
    }
}

// Switched from Beats to Seconds with nothing to trigger on, Normal and Single show the newest
// span at once, untriggered, rather than wait on a Beats sweep or show the capture's oldest
// audio as if it were now; then they wait for a trigger as usual. In every display mode.
TEST_F(AnalyzerTest, ShowsTheNewestSpanOnSwitchingFromBeatsToSeconds)
{
    for (const auto display : everyDisplay()) {
        for (const auto mode : {protocol::TriggerMode::kNormal, protocol::TriggerMode::kSingle}) {
            SCOPED_TRACE(::testing::Message()
                         << displayName(display) << ", trigger " << static_cast<int>(mode));
            Engine fresh;
            fresh.prepare(kSampleRate);
            show(fresh.settings(), display);
            fresh.settings().set(SettingId::kTriggerMode, static_cast<double>(mode));
            setSpan(fresh, 0.02);
            Analyzer view(fresh);
            playBeatsThenSilence(fresh, view);
            fresh.settings().set(SettingId::kTimeBase,
                                 static_cast<double>(protocol::TimeBase::kTrigger));
            std::vector<std::byte> bytes;
            ASSERT_TRUE(view.produce(bytes)) << "the switch shows at once";
            const DecodedFrame frame = decodeSamples(bytes);
            EXPECT_FALSE(frame.has(FrameFlag::kSynced));
            EXPECT_FALSE(frame.has(FrameFlag::kTriggered));
            EXPECT_EQ(frame.peak, 0.0f) << "the newest span, silent, not the tone a second ago";
            EXPECT_FALSE(view.produce(bytes)) << "then it waits for a trigger";
        }
    }
}

// Every display, at a triggered span and at a rolling one.
std::vector<std::pair<Display, double>> displaysAndSpans()
{
    constexpr std::array kSpans{0.02, 2.0};
    std::vector<std::pair<Display, double>> cases;
    cases.reserve(everyDisplay().size() * kSpans.size());
    for (const auto display : everyDisplay()) {
        for (const double span : kSpans) {
            cases.emplace_back(display, span);
        }
    }
    return cases;
}

// Frozen in Beats and switched to Seconds, the view opens on the newest audio held, as a freeze
// made in Seconds does, not on the oldest. In every display mode, triggered and rolling.
TEST_F(AnalyzerTest, OpensOnTheNewestHeldAudioWhenFrozenInBeatsThenSeconds)
{
    // A triggered span, and a rolling one, whose view ends at an anchor of its own.
    for (const auto& [display, span] : displaysAndSpans()) {
        SCOPED_TRACE(::testing::Message() << displayName(display) << ", span " << span);
        Engine fresh;
        fresh.prepare(kSampleRate);
        show(fresh.settings(), display);
        fresh.settings().set(SettingId::kTriggerMode,
                             static_cast<double>(protocol::TriggerMode::kNormal));
        setSpan(fresh, span);
        Analyzer view(fresh);
        playBeatsThenSilence(fresh, view, 3.0); // Longer than the rolling span.
        view.setFrozen(true);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes));
        fresh.settings().set(SettingId::kTimeBase, static_cast<double>(timeBaseFor(span)));
        ASSERT_TRUE(view.produce(bytes));
        const DecodedFrame frame = decodeSamples(bytes);
        EXPECT_TRUE(frame.has(FrameFlag::kFrozen));
        EXPECT_FALSE(frame.has(FrameFlag::kSynced));
        EXPECT_EQ(frame.peak, 0.0f) << "the silence before the freeze, not the tone before it";
        EXPECT_GT(get<float>(bytes, FrameHeader::kPanReachOffset), 1.0f)
            << "and can pan back into the tone";
    }
}

// Plays a 330 Hz tone of `amplitude` for `seconds` in Seconds mode, with a frame at the end.
void playSecondsTone(Engine& engine, Analyzer& analyzer, double seconds, double amplitude)
{
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kTrigger));
    std::vector<float> tone(static_cast<std::size_t>(seconds * kSampleRate));
    const std::uint64_t start = engine.captureRing().writeIndex();
    for (std::size_t i = 0; i < tone.size(); ++i) {
        const double time = static_cast<double>(start + i) / kSampleRate;
        tone[i] = static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * 330.0 * time));
    }
    std::array<const float*, 2> channels{tone.data(), tone.data()};
    engine.captureRing().write(channels.data(), 2, static_cast<int>(tone.size()));
    std::vector<std::byte> bytes;
    (void)analyzer.produce(bytes);
}

// Back in Beats after Seconds, before the host has reported a tempo, the page is told again: it
// shows the Seconds frame until then.
TEST_F(AnalyzerTest, SaysThereIsNoTempoAgainBackFromSeconds)
{
    for (const auto display : everyDisplay()) {
        SCOPED_TRACE(displayName(display));
        Engine fresh;
        fresh.prepare(kSampleRate);
        show(fresh.settings(), display);
        Analyzer view(fresh);
        view.setColumns(300);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes));
        ASSERT_TRUE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
        // A page reloaded after its process crashed asks for a redraw: it is told again.
        view.redraw();
        ASSERT_TRUE(view.produce(bytes)) << "told the reloaded page";
        EXPECT_TRUE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
        playSecondsTone(fresh, view, 0.5, 0.25); // Seconds, a frame drawn.
        fresh.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
        ASSERT_TRUE(view.produce(bytes)) << "told again";
        EXPECT_TRUE(decodeSamples(bytes).has(FrameFlag::kNoTempo));
        EXPECT_TRUE(decodeSamples(bytes).has(FrameFlag::kSynced));
    }
}

// Frozen in Seconds, a look at Beats and back keeps the view where it was frozen, on its trigger
// point, in every display mode.
TEST_F(AnalyzerTest, KeepsTheFrozenSecondsViewAcrossATripToBeats)
{
    for (const auto display : everyDisplay()) {
        SCOPED_TRACE(displayName(display));
        Engine fresh;
        fresh.prepare(kSampleRate);
        show(fresh.settings(), display);
        fresh.settings().set(SettingId::kTriggerMode,
                             static_cast<double>(protocol::TriggerMode::kNormal));
        setSpan(fresh, 0.02);
        Analyzer view(fresh);
        view.setColumns(300);
        playSecondsTone(fresh, view, 1.5, 0.25);
        view.setFrozen(true);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes));
        const DecodedFrame frozen = decodeSamples(bytes);
        ASSERT_TRUE(frozen.has(FrameFlag::kTriggered));

        fresh.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
        ASSERT_TRUE(view.produce(bytes));
        fresh.settings().set(SettingId::kTimeBase,
                             static_cast<double>(protocol::TimeBase::kTrigger));
        ASSERT_TRUE(view.produce(bytes));
        const DecodedFrame back = decodeSamples(bytes);
        EXPECT_TRUE(back.has(FrameFlag::kTriggered)) << "still on its trigger point";
        EXPECT_EQ(back.data, frozen.data) << "the same window as when frozen";
    }
}

// Live in Seconds, then a while in Beats, then frozen and back to Seconds: the view opens on the
// newest audio held, not on the Seconds window shown before the Beats spell. In every display
// mode.
TEST_F(AnalyzerTest, ForgetsTheSecondsWindowShownBeforeASpellInBeats)
{
    for (const auto display : everyDisplay()) {
        SCOPED_TRACE(displayName(display));
        Engine fresh;
        fresh.prepare(kSampleRate);
        show(fresh.settings(), display);
        fresh.settings().set(SettingId::kTriggerMode,
                             static_cast<double>(protocol::TriggerMode::kNormal));
        setSpan(fresh, 0.02);
        Analyzer view(fresh);
        view.setColumns(300);
        playSecondsTone(fresh, view, 0.5, 0.25); // A Seconds window of a tone.
        playBeatsThenSilence(fresh, view);       // Then Beats, ending in silence.
        view.setFrozen(true);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes));
        fresh.settings().set(SettingId::kTimeBase,
                             static_cast<double>(protocol::TimeBase::kTrigger));
        ASSERT_TRUE(view.produce(bytes));
        EXPECT_EQ(decodeSamples(bytes).peak, 0.0f) << "the silence before the freeze";
    }
}

TEST_F(AnalyzerTest, ProducesNothingUntilTheWidthIsKnown)
{
    writeTone(440.0, 0.5, 0.5);
    EXPECT_FALSE(produce());
    analyzer.setColumns(400);
    EXPECT_TRUE(produce());
}

TEST_F(AnalyzerTest, ProducesATriggeredMinMaxFrameWithReadouts)
{
    writeTone(440.0, 0.5, 0.5);
    analyzer.setColumns(400);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->mode, FrameMode::kMinMax);
    EXPECT_TRUE(frame->has(FrameFlag::kTriggered));
    EXPECT_FALSE(frame->has(FrameFlag::kFreeRunning));
    EXPECT_EQ(frame->views, 0b0011) << "default views: L + R";
    EXPECT_EQ(frame->pointCount, 400u);
    EXPECT_EQ(frame->data.size(), 2u * 400u * 2u) << "two views of min/max pairs";

    // The default readout source, Mid, is not among the default views: readouts measure the first
    // view drawn, L, of amplitude 0.5.
    EXPECT_EQ(frame->readoutView, protocol::ChannelView::kLeft);
    EXPECT_NEAR(frame->peak, 0.5f, 1e-3f);
    // 20 ms holds 8.8 cycles of 440 Hz; RMS over a partial cycle deviates by about 1%.
    EXPECT_NEAR(frame->rms, 0.5f / std::numbers::sqrt2_v<float>, 0.02f * 0.354f);
}

TEST_F(AnalyzerTest, AlignsTheTriggerAtTenPercentWithSubSampleAccuracy)
{
    writeTone(440.0, 0.5, 0.5);
    engine.settings().set(SettingId::kChannelViews, 0b0001);
    showSpan(engine, 0.0005); // 24 samples: raw points.
    analyzer.setColumns(400);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->mode, FrameMode::kRaw);
    ASSERT_EQ(frame->pointCount, 24u);
    // The trigger (rising zero crossing) sits 2.4 samples into the span; interpolating the
    // raw points there must give the trigger level.
    const double position = frame->startFraction + protocol::kDefaultTriggerPosition * 24.0;
    const auto index = static_cast<std::size_t>(position);
    const double fraction = position - static_cast<double>(index);
    const double value =
        frame->data[index] + fraction * (frame->data[index + 1] - frame->data[index]);
    EXPECT_NEAR(value, 0.0, 2e-3);
    EXPECT_LT(frame->data[index], frame->data[index + 2]) << "rising";
}

TEST_F(AnalyzerTest, HoldsUntilDataOrSettingsChange)
{
    writeTone(440.0, 0.5, 0.5);
    setTriggerMode(protocol::TriggerMode::kNormal);
    analyzer.setColumns(400);
    ASSERT_TRUE(produce());
    EXPECT_FALSE(produce()) << "no new trigger and nothing changed";

    engine.settings().set(SettingId::kChannelViews, 0b1100);
    const auto redrawn = produce();
    ASSERT_TRUE(redrawn) << "views changed: redraw the same window";
    EXPECT_EQ(redrawn->views, 0b1100);
}

TEST_F(AnalyzerTest, RollsSpansAboveOneSecond)
{
    writeTone(5.0, 3.0, 0.5);
    showSpan(engine, 2.0);
    analyzer.setColumns(500);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kFreeRunning));
    EXPECT_FALSE(frame->has(FrameFlag::kTriggered));
}

// Just after the plugin starts, a rolling span has less audio than one of its columns: there is
// nothing to draw yet, which must not be taken for a window to crop.
TEST_F(AnalyzerTest, RollsFromNothingBeforeAColumnOfAudioArrives)
{
    showSpan(engine, 2.0);
    analyzer.setColumns(500); // 192 samples a column at 48 kHz.
    writeSilence(100.0 / kSampleRate);
    if (const auto frame = produce()) {
        EXPECT_TRUE(frame->has(FrameFlag::kFreeRunning));
        EXPECT_EQ(frame->pointCount, 0U) << "no column is complete";
    }
    writeTone(5.0, 1.0, 0.5);
    const auto rolling = produce();
    ASSERT_TRUE(rolling);
    EXPECT_GT(rolling->pointCount, 0U);
}

// A free-running window's columns sit on a grid fixed to sample indices: a frame later, the same
// columns are shown shifted, whatever the span and the column count (here neither divides the
// other), so peaks do not regroup and flicker. At 1 s with Auto left on, and at 1.3 s with Normal:
// the trigger mode does not apply in Free.
TEST_F(AnalyzerTest, FreeRunningFramesShowTheSameColumnsShifted)
{
    for (const auto [span, mode] : {std::pair{1.0, protocol::TriggerMode::kAuto},
                                    std::pair{1.3, protocol::TriggerMode::kNormal}}) {
        SCOPED_TRACE(span);
        setTriggerMode(mode);
        runFree(engine, span);
        engine.settings().set(SettingId::kChannelViews, 0b0001);
        analyzer.setColumns(1234);
        std::uint64_t state = 12345;
        const auto writeNoise = [&](std::size_t count) {
            std::vector<float> noise(count);
            for (float& sample : noise) {
                state = state * 6364136223846793005ULL + 1442695040888963407ULL;
                sample = static_cast<float>(static_cast<double>(state >> 40U) / 16777216.0 - 0.5);
            }
            std::array<const float*, 2> channels{noise.data(), noise.data()};
            engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
        };
        writeNoise(static_cast<std::size_t>(2.0 * span * kSampleRate));
        const auto first = produce();
        ASSERT_TRUE(first);
        EXPECT_TRUE(first->has(FrameFlag::kFreeRunning));
        EXPECT_FALSE(first->has(FrameFlag::kTriggered));
        ASSERT_EQ(first->mode, FrameMode::kMinMax);
        writeNoise(512); // Not a whole number of columns.
        const auto later = produce();
        ASSERT_TRUE(later);
        const std::size_t columns = first->pointCount;
        // The shift that maps the later frame's columns onto the first's, if any.
        std::optional<std::size_t> shift;
        for (std::size_t candidate = 1; candidate < 20 && !shift; ++candidate) {
            bool same = true;
            for (std::size_t column = 0; column + candidate < columns && same; ++column) {
                same = later->data[column * 2] == first->data[(column + candidate) * 2] &&
                       later->data[column * 2 + 1] == first->data[(column + candidate) * 2 + 1];
            }
            if (same) {
                shift = candidate;
            }
        }
        EXPECT_TRUE(shift) << "the columns were regrouped";
        EXPECT_NEAR(later->visibleSamples, std::round(span * kSampleRate), 0.5)
            << "exactly the span";
    }
}

// An editor that draws the traces itself keeps a free-running view's traces and moves them by the
// difference of two frames' grid columns, drawing only the new columns (AD-30): the columns the
// frame kept have to be the frame before's, bit for bit, that many columns on, all but its newest
// few, or the editor draws them all again and saves nothing. With noise, where no two columns are
// alike, both views, and audio arriving in uneven amounts; at the lowest and highest rates, over
// the shortest span and one that does not divide into the columns.
TEST(FreeRunningGridColumn, SaysHowFarAFramesColumnsMoved)
{
    for (const double rate : {44100.0, 384000.0}) {
        for (const double span : {protocol::kShortestFreeSpanSeconds, 1.3}) {
            SCOPED_TRACE(std::to_string(rate) + " Hz, " + std::to_string(span) + " s");
            Engine engine;
            engine.prepare(rate);
            runFree(engine, span);
            engine.settings().set(SettingId::kChannelViews, 0b0011);
            Analyzer analyzer(engine);
            analyzer.setColumns(1234);
            const auto produce = [&]() -> std::optional<DecodedFrame> {
                std::vector<std::byte> bytes;
                if (!analyzer.produce(bytes)) {
                    return std::nullopt;
                }
                return decodeSamples(bytes);
            };
            std::uint64_t state = 12345;
            const auto writeNoise = [&](std::size_t count) {
                std::vector<float> left(count);
                std::vector<float> right(count);
                for (std::size_t index = 0; index < count; ++index) {
                    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
                    left[index] =
                        static_cast<float>(static_cast<double>(state >> 40U) / 16777216.0 - 0.5);
                    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
                    right[index] =
                        static_cast<float>(static_cast<double>(state >> 40U) / 16777216.0 - 0.5);
                }
                std::array<const float*, 2> channels{left.data(), right.data()};
                engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
            };
            writeNoise(static_cast<std::size_t>(2.0 * span * rate));
            auto before = produce();
            ASSERT_TRUE(before);
            ASSERT_EQ(before->mode, FrameMode::kMinMax);
            ASSERT_TRUE(std::isfinite(before->gridColumn));
            std::size_t rolled = 0;
            for (const std::size_t more : {512U, 300U, 1700U, 64U, 2048U}) {
                SCOPED_TRACE(more);
                writeNoise(more);
                const auto after = produce();
                ASSERT_TRUE(after);
                const double moved = after->gridColumn - before->gridColumn;
                ASSERT_TRUE(std::isfinite(moved));
                ASSERT_EQ(moved, std::floor(moved));
                ASSERT_GE(moved, 0.0);
                const auto shift = static_cast<std::size_t>(moved);
                rolled += shift;
                const std::size_t columns = after->pointCount;
                ASSERT_EQ(columns, before->pointCount);
                ASSERT_LT(shift, columns);
                // Each view's kept columns against the frame before's, at the shift the frame gives
                // and, to show the noise tells shifts apart, at one column more: how many differ,
                // and the first that does.
                std::size_t firstDiffering = columns;
                const auto differing = [&](std::size_t by) {
                    std::size_t count = 0;
                    for (std::size_t view = 0; view < 2; ++view) {
                        const std::size_t base = view * columns * 2;
                        for (std::size_t column = 0; column + by < columns; ++column) {
                            const bool same =
                                std::bit_cast<std::uint32_t>(after->data[base + column * 2]) ==
                                    std::bit_cast<std::uint32_t>(
                                        before->data[base + (column + by) * 2]) &&
                                std::bit_cast<std::uint32_t>(after->data[base + column * 2 + 1]) ==
                                    std::bit_cast<std::uint32_t>(
                                        before->data[base + (column + by) * 2 + 1]);
                            if (!same) {
                                ++count;
                                firstDiffering = std::min(firstDiffering, column);
                            }
                        }
                    }
                    return count;
                };
                EXPECT_GT(differing(shift + 1), columns)
                    << "every column alike: the check shows nothing";
                // But for the frame before's newest columns: with few samples to a column, the
                // wave between the samples there is drawn from samples that had not come yet, so
                // the engine sends them again, and the editor draws them with the new ones.
                firstDiffering = columns;
                const std::size_t again = differing(shift);
                const std::size_t kept = columns - shift;
                EXPECT_LE(again, 2 * (columns / 100))
                    << "kept columns sent again with other values";
                EXPECT_GE(firstDiffering + columns / 100, kept)
                    << "a kept column well before the newest sent again with other values";
                before = after;
            }
            EXPECT_GT(rolled, 0U);
        }
    }
}

// The grid's column is in a frame only where the columns are kept on the grid and rolled: not in a
// triggered frame, not where a free-running view shows raw samples, and not while frozen, where
// what is shown is placed and grouped afresh.
TEST_F(AnalyzerTest, CarriesAGridColumnOnlyWhereItsColumnsRoll)
{
    engine.settings().set(SettingId::kChannelViews, 0b0001);
    analyzer.setColumns(1234);
    writeTone(441.0, 3.0, 0.5);
    const auto triggered = produce();
    ASSERT_TRUE(triggered);
    EXPECT_TRUE(std::isnan(triggered->gridColumn));

    runFree(engine, 1.0);
    analyzer.setView(0.5, 0.5 + 1.0 / 256.0); // 187 samples across 1234 columns: raw.
    writeTone(441.0, 0.1, 0.5);
    const auto raw = produce();
    ASSERT_TRUE(raw);
    ASSERT_EQ(raw->mode, FrameMode::kRaw);
    EXPECT_TRUE(std::isnan(raw->gridColumn));

    analyzer.setView(0.0, 1.0);
    writeTone(441.0, 0.1, 0.5);
    const auto rolling = produce();
    ASSERT_TRUE(rolling);
    ASSERT_EQ(rolling->mode, FrameMode::kMinMax);
    EXPECT_TRUE(std::isfinite(rolling->gridColumn));

    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    ASSERT_TRUE(frozen->has(FrameFlag::kFrozen));
    EXPECT_TRUE(std::isnan(frozen->gridColumn));
}

// Frozen in Free at 4 s and switched to Trigger at 1 s, the view is the second that ends where the
// free window ended, the newest audio shown, as a live switch shows the newest span; and it pans
// back from there by just the time asked, as far as the audio held. It showed audio 3.7 s to 2.7 s
// back, and the first 0.9 s of pan moved nothing. At the lowest and highest rates.
TEST(FrozenFreeToTrigger, ShowsTheSecondEndingWhereTheFreeWindowEnded)
{
    for (const double rate : {44100.0, 384000.0}) {
        SCOPED_TRACE(rate);
        Engine engine;
        engine.prepare(rate);
        engine.settings().set(SettingId::kChannelViews, 0b0001);
        engine.settings().set(SettingId::kTriggerMode,
                              static_cast<double>(protocol::TriggerMode::kNormal));
        runFree(engine, 4.0);
        // Samples that hold their own index, so the frame's raw points say which it shows.
        const auto count = static_cast<std::size_t>(6.0 * rate);
        std::vector<float> ramp(count);
        for (std::size_t i = 0; i < count; ++i) {
            ramp[i] = static_cast<float>(i);
        }
        std::array<const float*, 2> channels{ramp.data(), ramp.data()};
        engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
        Analyzer view(engine);
        const auto span = static_cast<std::size_t>(rate); // 1 s.
        view.setColumns(span + 2);                        // Raw samples at 1 s.
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes));
        ASSERT_TRUE(decodeSamples(bytes).has(FrameFlag::kFreeRunning));
        view.setFrozen(true);
        ASSERT_TRUE(view.produce(bytes));

        showSpan(engine, 1.0);
        ASSERT_TRUE(view.produce(bytes));
        const DecodedFrame frozen = decodeSamples(bytes);
        ASSERT_TRUE(frozen.has(FrameFlag::kFrozen));
        ASSERT_FALSE(frozen.has(FrameFlag::kFreeRunning));
        ASSERT_EQ(frozen.mode, FrameMode::kRaw);
        const auto newest = static_cast<float>(count - 1);
        EXPECT_NEAR(frozen.data.back(), newest, 1.0F) << "ends at the newest audio shown";
        const auto reach = get<float>(bytes, FrameHeader::kPanReachOffset);
        EXPECT_NEAR(reach, protocol::kFrozenHoldSeconds - 1.0, 2.0 / rate)
            << "back to the oldest audio held";

        view.setPan(0.2);
        ASSERT_TRUE(view.produce(bytes));
        const DecodedFrame panned = decodeSamples(bytes);
        EXPECT_NEAR(frozen.data.front() - panned.data.front(), 0.2 * rate, 1.0)
            << "moved back by the time asked";
    }
}

// Switched from the Free time base to Trigger in a mode that holds the last trace until a trigger,
// the newest span is shown, untriggered, rather than the free-running frame staying on screen with
// its labels and chip, or a span from where the free-running window started, 2 s before. Every
// trigger mode.
TEST_F(AnalyzerTest, ShowsTheNewestSpanAfterAFreeRunningWindow)
{
    for (std::size_t index = 0; index < protocol::kTriggerModeCount; ++index) {
        const auto mode = static_cast<protocol::TriggerMode>(index);
        SCOPED_TRACE(protocol::kTriggerModeNames.at(index));
        Analyzer fresh(engine);
        fresh.setColumns(500);
        setTriggerMode(mode);
        runFree(engine, 2.0);
        // A falling ramp, so no rising edge to trigger on, and each sample says which it is.
        const auto count = static_cast<std::size_t>(2.5 * kSampleRate);
        std::vector<float> ramp(count);
        const std::uint64_t start = engine.captureRing().writeIndex();
        for (std::size_t i = 0; i < count; ++i) {
            ramp[i] = -static_cast<float>(start + i);
        }
        std::array<const float*, 2> channels{ramp.data(), ramp.data()};
        engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
        const auto newest = static_cast<float>(engine.captureRing().writeIndex() - 1);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(fresh.produce(bytes));
        ASSERT_TRUE(decodeSamples(bytes).has(FrameFlag::kFreeRunning));
        showSpan(engine, 0.02);
        ASSERT_TRUE(fresh.produce(bytes)) << "Trigger: a frame of its span";
        const DecodedFrame frame = decodeSamples(bytes);
        EXPECT_FALSE(frame.has(FrameFlag::kFreeRunning));
        EXPECT_FALSE(frame.has(FrameFlag::kTriggered));
        EXPECT_NEAR(frame.spanSeconds, 0.02, 1e-6);
        ASSERT_FALSE(frame.data.empty());
        EXPECT_NEAR(-std::ranges::min(frame.data), newest, 0.02 * kSampleRate) << "the newest span";
    }
}

// Zoomed in until a free-running window's view is drawn as raw samples, a frame reads only the
// samples in view, with one beyond each edge so the trace reaches past the screen's edges, not
// the whole span: the edge moves every frame, and the span is 4 s here (192,000 samples) for 750
// in view.
TEST_F(AnalyzerTest, ReadsOnlyTheViewOfAZoomedFreeRunningWindow)
{
    showSpan(engine, 4.0);
    engine.settings().set(SettingId::kChannelViews, 0b0001);
    analyzer.setColumns(2500);
    const double viewStart = 0.5;
    const double viewEnd = viewStart + 1.0 / 256.0;
    analyzer.setView(viewStart, viewEnd);
    writeRamp(250'000);
    ASSERT_TRUE(produce());
    writeRamp(512);
    const std::uint64_t before = analyzer.work().samplesRead;
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_TRUE(frame->has(FrameFlag::kFreeRunning));
    ASSERT_EQ(frame->mode, protocol::FrameMode::kRaw);
    const double span = 4.0 * kSampleRate;
    EXPECT_LT(analyzer.work().samplesRead - before, 2 * 750U) << "the whole span was read";
    // The view's samples [from, to), reaching past each edge by a sample at most.
    const auto end = static_cast<double>(engine.captureRing().writeIndex());
    const double from = end - span + viewStart * span;
    const double to = end - span + viewEnd * span;
    EXPECT_LE(frame->data.front(), from);
    EXPECT_GE(frame->data.front(), from - 1.0);
    EXPECT_GE(frame->data.back(), to);
    EXPECT_LE(frame->data.back(), to + 1.0);
    EXPECT_NEAR(frame->visibleSamples, 750.0F, 1.0F);
}

// Frozen while zoomed into a free-running window, the view stays on the samples it showed: the
// freeze anchors on the whole span's right edge, not on the zoomed part's start plus the span
// (which was off by the part left of the view, 24000 samples here, and only the hold's end hid
// it while no audio came between the last live frame and the freeze). Live, the zoomed part ends on
// its column grid, so the two agree to within a column (48 samples).
TEST_F(AnalyzerTest, FreezesAZoomedFreeRunningWindowWhereItWas)
{
    showSpan(engine, 2.0);
    engine.settings().set(SettingId::kChannelViews, 0b0001);
    analyzer.setColumns(500);
    writeRamp(200'000);
    analyzer.setView(0.25, 0.5);
    const auto live = produce();
    ASSERT_TRUE(live);
    ASSERT_TRUE(live->has(FrameFlag::kFreeRunning));
    writeRamp(14'400); // 0.3 s more before the freeze: the hold ends later than the view.
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    ASSERT_TRUE(frozen->has(FrameFlag::kFrozen));
    constexpr float kColumn = 48.0f; // 24000 samples shown over 500 columns.
    EXPECT_NEAR(frozen->data.front(), live->data.front(), kColumn) << "the first sample shown";
    EXPECT_NEAR(frozen->data.back(), live->data.back(), kColumn) << "the last sample shown";
}

// A host that changes the sample rate while processing (the VST3 rules allow it only while
// inactive) leaves the capture sized for the old rate: at 384 kHz, 2^20 samples can be read for
// 2.4 s. A
// longer span shows what is kept, live and frozen, and says it is limited, rather than drawing a
// flat trace or no frame.
TEST_F(AnalyzerTest, ShowsWhatTheCaptureKeepsOfASpanLongerThanIt)
{
    engine.prepare(192000.0);
    engine.setSampleRate(384000.0);
    showSpan(engine, 4.0);
    analyzer.setColumns(500);
    writeTone(5.0, 30.0, 0.5); // More than the capture holds.
    const auto live = produce();
    ASSERT_TRUE(live);
    EXPECT_TRUE(live->has(FrameFlag::kFreeRunning));
    EXPECT_TRUE(live->has(FrameFlag::kLimited));
    EXPECT_GT(*std::ranges::max_element(live->data), 0.4f) << "the tone, not a flat line";

    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen) << "frozen, the display goes on";
    EXPECT_TRUE(frozen->has(FrameFlag::kLimited));
    EXPECT_GT(*std::ranges::max_element(frozen->data), 0.4f);
}

// Frozen before a span of audio arrived, the freeze holds less than the span: it shows what is
// held, limited, rather than no frame.
TEST_F(AnalyzerTest, ShowsWhatAFreezeHoldsOfALongerSpan)
{
    showSpan(engine, 4.0);
    analyzer.setColumns(500);
    writeTone(5.0, 1.0, 0.5);
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    EXPECT_TRUE(frozen->has(FrameFlag::kLimited));
    EXPECT_GT(*std::ranges::max_element(frozen->data), 0.4f);
}

// Frozen at 384 kHz, the freeze holds the whole 4 s span. The host preparing again at 48 kHz
// shrinks the capture, not what was held: the frozen picture stays whole.
TEST_F(AnalyzerTest, KeepsAFreezeWholeWhenTheHostLowersTheRate)
{
    engine.prepare(384000.0);
    showSpan(engine, 4.0);
    analyzer.setColumns(500);
    writeTone(5.0, 40.0, 0.5); // 1.92 M samples: more than the span.
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    ASSERT_FALSE(frozen->has(FrameFlag::kLimited));

    engine.prepare(48000.0);
    analyzer.setColumns(400); // Something to draw again for.
    const auto after = produce();
    ASSERT_TRUE(after);
    EXPECT_TRUE(after->has(FrameFlag::kFrozen));
    EXPECT_FALSE(after->has(FrameFlag::kLimited));
    EXPECT_NEAR(after->visibleSamples, 4.0 * 384000.0, 400.0);
}

// A host may run at a rate that is not a whole number, 44.1 kHz pulled up by 1.001 for one. A
// freeze holds a whole number of samples, a fraction short of the longest span's length, and it is
// still the whole span.
TEST_F(AnalyzerTest, DoesNotLimitAWholeFreezeAtARateThatIsNotAWholeNumber)
{
    for (const double rate : {44100.0 * 1.001, 48000.0 / 1.001}) {
        SCOPED_TRACE(rate);
        Engine pulled;
        pulled.prepare(rate);
        runFree(pulled, 4.0);
        std::vector<float> tone(static_cast<std::size_t>(5.0 * rate), 0.25f);
        std::array<const float*, 2> channels{tone.data(), tone.data()};
        pulled.captureRing().write(channels.data(), 2, static_cast<int>(tone.size()));
        Analyzer view{pulled};
        view.setColumns(500);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(view.produce(bytes));
        view.setFrozen(true);
        ASSERT_TRUE(view.produce(bytes));
        const DecodedFrame frozen = decodeSamples(bytes);
        EXPECT_TRUE(frozen.has(FrameFlag::kFrozen));
        EXPECT_FALSE(frozen.has(FrameFlag::kLimited));
    }
}

// A span the capture keeps is not limited.
TEST_F(AnalyzerTest, DoesNotLimitASpanTheCaptureKeeps)
{
    showSpan(engine, 4.0);
    analyzer.setColumns(500);
    writeTone(5.0, 5.0, 0.5);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_FALSE(frame->has(FrameFlag::kLimited));
}

TEST_F(AnalyzerTest, FreezeKeepsShowingHeldDataWhileViewsStillChange)
{
    writeTone(440.0, 0.5, 0.5);
    analyzer.setColumns(400);
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    EXPECT_TRUE(frozen->has(FrameFlag::kFrozen));

    writeSilence(0.5); // Live signal goes silent; the frozen view must not.
    EXPECT_FALSE(produce()) << "nothing changed while frozen";
    showSpan(engine, 0.05);
    const auto rescaled = produce();
    ASSERT_TRUE(rescaled);
    EXPECT_TRUE(rescaled->has(FrameFlag::kFrozen));
    EXPECT_NEAR(rescaled->peak, 0.5f, 1e-3f) << "readouts work on held data";

    analyzer.setFrozen(false);
    writeSilence(0.5); // Longer than the trigger search region, so no edge remains in it.
    const auto live = produce();
    ASSERT_TRUE(live);
    EXPECT_FALSE(live->has(FrameFlag::kFrozen));
    EXPECT_NEAR(live->peak, 0.0f, 1e-6f);
}

TEST_F(AnalyzerTest, PanMovesTheFrozenViewBackInTime)
{
    writeTone(440.0, 0.25, 0.5);
    writeSilence(0.25);
    // Frozen before any live frame: the newest span (silence).
    analyzer.setColumns(400);
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    EXPECT_NEAR(frozen->peak, 0.0f, 1e-6f);

    analyzer.setPan(0.3); // Back into the tone.
    const auto panned = produce();
    ASSERT_TRUE(panned);
    EXPECT_NEAR(panned->peak, 0.5f, 1e-3f);
}

// 20 ms is 960 samples at 48 kHz: with more columns than that, a frame carries raw points.
constexpr std::size_t kRawColumns = 2000;
constexpr double kSpanSamples = 960.0;

// A pan of 0.1 s moves the frozen view back by 0.1 s of audio, not by some other amount.
TEST_F(AnalyzerTest, PanMovesTheFrozenViewBackByTheTimeAsked)
{
    analyzer.setColumns(kRawColumns);
    writeRamp(48000);
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    analyzer.setPan(0.1);
    const auto panned = produce();
    ASSERT_TRUE(panned);
    EXPECT_EQ(frozen->data.front() - panned->data.front(), 4800.0f);
}

// The UI clears its own pan when the display goes live but sends no pan of 0, so the engine must
// drop the pan itself: the next freeze opens on the newest audio, not 0.1 s before it.
TEST_F(AnalyzerTest, RefreezingAfterAPanShowsTheNewestAudio)
{
    analyzer.setColumns(kRawColumns);
    writeRamp(48000);
    analyzer.setFrozen(true);
    ASSERT_TRUE(produce());
    analyzer.setPan(0.1);
    ASSERT_TRUE(produce());

    analyzer.setFrozen(false);
    writeRamp(4800);
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    const auto refrozen = produce();
    ASSERT_TRUE(refrozen);
    EXPECT_EQ(refrozen->data.back(), 52799.0f) << "the newest sample before the freeze";
}

// Frozen before any live frame, the view ends at the newest sample held and can pan back to the
// oldest: the reach is the held audio before the view, so the UI can pan to its first sample.
TEST_F(AnalyzerTest, PansBackToTheOldestAudioHeld)
{
    analyzer.setColumns(kRawColumns);
    writeRamp(240000); // 5 s: more than the 4 s a freeze holds.
    analyzer.setFrozen(true);
    const float reach = producePanReach();
    EXPECT_NEAR(reach, protocol::kFrozenHoldSeconds - kSpanSamples / kSampleRate, 1e-4);
    analyzer.setPan(reach);
    const auto oldest = produce();
    ASSERT_TRUE(oldest);
    EXPECT_NEAR(oldest->data.front(), 240000.0 - protocol::kFrozenHoldSeconds * kSampleRate, 1.0)
        << "the first sample held";
}

// Normal mode with nothing to trigger on keeps the last triggered trace, and when the views
// change it redraws that same trace, not an untriggered window of whatever is there now.
TEST_F(AnalyzerTest, RedrawsTheLastTraceWhileWaitingForATrigger)
{
    setTriggerMode(protocol::TriggerMode::kNormal);
    analyzer.setColumns(400);
    writeSilence(0.5);
    writeTone(440.0, 0.5, 0.5);
    const auto triggered = produce();
    ASSERT_TRUE(triggered);
    ASSERT_TRUE(triggered->has(FrameFlag::kTriggered));

    writeSilence(0.5); // Longer than the trigger search region: no edge is left in it.
    EXPECT_FALSE(produce()) << "nothing new to show";
    engine.settings().set(SettingId::kChannelViews, 0b0101); // L and M.
    const auto redrawn = produce();
    ASSERT_TRUE(redrawn);
    EXPECT_TRUE(redrawn->has(FrameFlag::kTriggered));
    EXPECT_NEAR(redrawn->peak, 0.375f, 1e-3f) << "the tone, as last shown";
}

// The hold-off setting is in seconds: at 50 ms, a 440 Hz tone (an edge every 2.3 ms) triggers
// about once every 50 ms, so half a second of frames every 10 ms shows about ten new traces.
TEST_F(AnalyzerTest, TriggersNoMoreOftenThanTheHoldOff)
{
    setTriggerMode(protocol::TriggerMode::kNormal);
    engine.settings().set(SettingId::kTriggerHoldOff, 0.05);
    analyzer.setColumns(400);
    writeTone(440.0, 0.5, 0.5);
    ASSERT_TRUE(produce());
    int triggers = 0;
    for (int step = 0; step < 50; ++step) {
        writeTone(440.0, 0.01, 0.5);
        triggers += produce().has_value() ? 1 : 0;
    }
    EXPECT_GE(triggers, 8);
    EXPECT_LE(triggers, 11);
}

// Auto triggers on every edge it finds, and only shows an untriggered trace after the timeout
// without one: a 40 Hz tone has an edge every 25 ms, so every frame of it is triggered, even
// those made between two edges.
TEST_F(AnalyzerTest, AutoKeepsTriggeringOnALowTone)
{
    analyzer.setColumns(400);
    writeTone(40.0, 0.5, 0.5);
    int frames = 0;
    for (int step = 0; step < 50; ++step) {
        writeTone(40.0, 0.01, 0.5);
        if (const auto frame = produce()) {
            ++frames;
            EXPECT_TRUE(frame->has(FrameFlag::kTriggered)) << "after " << step * 10 << " ms";
        }
    }
    EXPECT_GT(frames, 10);
}

// Single mode captures once per Arm: making the display live again with Freeze does not capture
// again until Arm is pressed. Each capture here is of a quieter tone, so its peak says which.
TEST_F(AnalyzerTest, SingleCapturesAgainOnlyWhenArmed)
{
    setTriggerMode(protocol::TriggerMode::kSingle);
    analyzer.setColumns(400);
    writeTone(440.0, 0.5, 0.5);
    ASSERT_TRUE(produce());
    analyzer.arm();
    analyzer.setFrozen(false);
    writeTone(440.0, 0.2, 0.25);
    const auto rearmed = produce();
    ASSERT_TRUE(rearmed);
    EXPECT_NEAR(rearmed->peak, 0.25f, 1e-3f) << "armed: captured again (L, the first view drawn)";

    analyzer.setFrozen(false);
    int frames = 0;
    for (int step = 0; step < 5; ++step) {
        writeTone(440.0, 0.1, 0.125);
        if (const auto frame = produce()) {
            ++frames;
            EXPECT_NEAR(frame->peak, 0.25f, 1e-3f) << "not armed: still the last capture";
        }
    }
    EXPECT_GT(frames, 0) << "live again, it shows the last capture";
}

// A Single capture holds as much audio as a freeze does, so the captured trace can be panned
// back past its own span: here 0.65 s back, into the silence before the tone.
TEST_F(AnalyzerTest, SingleCaptureHoldsEnoughToPanBack)
{
    setTriggerMode(protocol::TriggerMode::kSingle);
    analyzer.setColumns(400);
    writeSilence(1.0);
    writeTone(440.0, 0.5, 0.5);
    const auto captured = produce();
    ASSERT_TRUE(captured);
    ASSERT_TRUE(captured->has(FrameFlag::kTriggered));
    analyzer.setPan(0.6);
    EXPECT_GT(producePanReach(), 1.4f);
    analyzer.setPan(0.65);
    const auto panned = produce();
    ASSERT_TRUE(panned);
    EXPECT_TRUE(panned->has(FrameFlag::kFrozen));
    EXPECT_NEAR(panned->peak, 0.0f, 1e-6f) << "the silence before the tone";
}

TEST_F(AnalyzerTest, SingleFreezesOnItsTriggerUntilRearmed)
{
    writeTone(440.0, 0.5, 0.5);
    setTriggerMode(protocol::TriggerMode::kSingle);
    analyzer.setColumns(400);
    const auto captured = produce();
    ASSERT_TRUE(captured);
    EXPECT_TRUE(captured->has(FrameFlag::kTriggered));

    writeTone(440.0, 0.1, 0.5);
    const auto held = produce();
    EXPECT_FALSE(held) << "frozen after the single capture";

    analyzer.arm();
    analyzer.setFrozen(false);
    writeTone(440.0, 0.1, 0.5);
    const auto rearmed = produce();
    ASSERT_TRUE(rearmed);
    EXPECT_TRUE(rearmed->has(FrameFlag::kTriggered));
}

TEST_F(AnalyzerTest, MonoInputProducesASingleView)
{
    engine.setInputChannels(1);
    writeTone(440.0, 0.5, 0.5);
    engine.settings().set(SettingId::kChannelViews, 0b1111);
    analyzer.setColumns(400);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->views, 0b0001);
    EXPECT_NEAR(frame->peak, 0.5f, 1e-3f) << "the Mid of a mono track is its one channel";
}

// View zoom: the left channel holds each sample's own index, so a zoomed frame's
// contents can be checked exactly.
class ZoomTest : public AnalyzerTest
{
protected:
    void SetUp() override
    {
        AnalyzerTest::SetUp();
        // Auto on a ramp, which never crosses the level: the newest span.
        engine.settings().set(SettingId::kChannelViews, 0b0001);
    }
};

TEST_F(ZoomTest, RendersOnlyTheVisiblePartAsRawSamples)
{
    writeRamp(48000);
    analyzer.setColumns(8000);
    analyzer.setView(0.25, 0.5); // 20 ms span = 960 samples; samples 240 to 480 of the window.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->mode, FrameMode::kRaw);
    const float windowStart = 48000.0f - 960.0f;
    EXPECT_EQ(frame->data.front(), windowStart + 240.0f);
    EXPECT_EQ(frame->data.back(), windowStart + 480.0f) << "one point past the right edge";
    EXPECT_EQ(frame->viewStart, 0.25f);
    EXPECT_EQ(frame->viewEnd, 0.5f);
    EXPECT_EQ(frame->visibleSamples, 240.0f);
    EXPECT_EQ(frame->startFraction, 0.0f);
}

TEST_F(ZoomTest, ReducesTheVisiblePartAtFullResolution)
{
    writeRamp(48000);
    runFree(engine, 0.1); // 4800 samples over 400 columns: 12 each.
    analyzer.setColumns(400);
    analyzer.setView(0.0, 0.1); // 480 visible samples: 1.2 per column.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->mode, FrameMode::kMinMax);
    ASSERT_EQ(frame->pointCount, 400u);
    EXPECT_EQ(frame->data[0], 48000.0f - 4800.0f) << "first column starts at the window start";
    EXPECT_LE(frame->data[1] - frame->data[0], 1.0f) << "a column holds one or two samples";
    EXPECT_EQ(frame->data[2 * 399 + 1], 48000.0f - 4800.0f + 480.0f - 1.0f)
        << "the last column ends with the visible part's last sample";
}

TEST_F(ZoomTest, KeepsReadoutsOverTheWholeSpan)
{
    writeTone(440.0, 0.5, 0.5);
    engine.settings().set(SettingId::kChannelViews, 0b0011);
    analyzer.setColumns(400);
    const auto whole = produce();
    analyzer.setView(0.0, 0.05);
    writeTone(440.0, 0.01, 0.5);
    const auto zoomed = produce();
    ASSERT_TRUE(whole && zoomed);
    EXPECT_NEAR(zoomed->rms, whole->rms, 0.01f);
}

TEST_F(ZoomTest, RedrawsWhenOnlyTheViewChanges)
{
    writeRamp(48000);
    setTriggerMode(protocol::TriggerMode::kNormal); // Holds without new edges.
    analyzer.setColumns(8000);
    EXPECT_FALSE(produce()) << "a ramp never crosses the trigger level";
    setTriggerMode(protocol::TriggerMode::kAuto);
    ASSERT_TRUE(produce());
    analyzer.setView(0.5, 1.0);
    const auto frame = produce();
    ASSERT_TRUE(frame) << "a new view is drawn without waiting for new audio";
    EXPECT_EQ(frame->viewStart, 0.5f);
}

TEST_F(ZoomTest, KeepsRollColumnsOnFixedBoundaries)
{
    writeRamp(200000);
    showSpan(engine, 2.0); // 96000 samples.
    analyzer.setColumns(500);
    analyzer.setView(0.5, 1.0); // The newest 48000 samples: 96 per column.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kFreeRunning));
    const float firstColumnMinimum = frame->data[0];
    EXPECT_EQ(static_cast<std::uint64_t>(firstColumnMinimum) % 96, 0u);
    EXPECT_EQ(frame->data[2] - firstColumnMinimum, 96.0f) << "each column holds 96 samples";
}

TEST_F(ZoomTest, IgnoresInvalidViews)
{
    writeRamp(48000);
    analyzer.setColumns(8000);
    analyzer.setView(0.6, 0.4);
    analyzer.setView(-0.1, 0.5);
    analyzer.setView(0.5, 1.5);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->viewStart, 0.0f);
    EXPECT_EQ(frame->viewEnd, 1.0f);
}

// Tempo sync: audio and the host clock advance together at 120 BPM, in 2/4 unless a test counts
// 4/4 bars, so the default 1/8-bar span is a quarter beat: 6000 samples.
class SweepTest : public AnalyzerTest
{
protected:
    void SetUp() override
    {
        AnalyzerTest::SetUp();
        engine.settings().set(SettingId::kTimeBase, 1.0); // Beats.
        engine.settings().set(
            SettingId::kBeatSpan,
            static_cast<double>(protocol::BeatSpan::kEighthBar)); // 6000 samples in 2/4.
        engine.settings().set(SettingId::kChannelViews, 0b0001);
        analyzer.setColumns(8000); // More columns than samples: raw points, exact values.
    }

    // Writes `count` samples whose left channel holds their own sample index.
    // `offset` moves the host position, in quarter notes, as a relocation of the transport does.
    void play(std::uint64_t count, bool playing = true, double offset = 0.0)
    {
        constexpr std::uint64_t kBlock = 480;
        for (std::uint64_t done = 0; done < count; done += kBlock) {
            const std::uint64_t start = engine.captureRing().writeIndex();
            std::vector<float> ramp(kBlock);
            for (std::uint64_t i = 0; i < kBlock; ++i) {
                ramp[i] = static_cast<float>(start + i);
            }
            std::array<const float*, 2> channels{ramp.data(), ramp.data()};
            engine.captureRing().write(channels.data(), 2, static_cast<int>(kBlock));
            engine.timeline().advance(
                {.playing = playing,
                 .positionValid = true,
                 .quarterNotes = static_cast<double>(start) * tempo / (60.0 * kSampleRate) + offset,
                 .tempoValid = true,
                 .tempo = tempo,
                 .timeSignatureValid = true,
                 .numerator = numerator,
                 .denominator = denominator},
                static_cast<int>(kBlock), kSampleRate);
        }
    }

    // Plays 0.1 s into the second bar of `barSamples` and checks that the one-bar sweep shows it.
    void expectBarSweep(std::uint64_t barSamples)
    {
        engine.settings().set(SettingId::kBeatSpan,
                              static_cast<double>(protocol::BeatSpan::kOneBar));
        analyzer.setColumns(96000); // Raw points.
        play(barSamples + 4800);
        const auto frame = produce();
        ASSERT_TRUE(frame);
        EXPECT_FLOAT_EQ(frame->visibleSamples, static_cast<float>(barSamples));
        EXPECT_NEAR(frame->cursor, 4800.0 / static_cast<double>(barSamples), 1e-6);
        EXPECT_EQ(frame->data.front(), static_cast<float>(barSamples))
            << "the second bar starts the sweep";
    }

    double tempo = 120.0;
    int numerator = 2;
    int denominator = 4;
};

// At 20 BPM four bars are 48 s: more than the capture holds. The sweep starts from what the
// capture holds and fills in over its first pass, and the frame says so meanwhile.
TEST_F(SweepTest, FillsASweepLongerThanTheCaptureAsItPlays)
{
    tempo = 20.0;
    numerator = 4;
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kFourBars));
    analyzer.setColumns(1000); // 2304 samples per column.
    play(1200000);             // 25 s: the capture holds the newest 21.8 s.
    const auto filling = produce();
    ASSERT_TRUE(filling);
    EXPECT_TRUE(filling->has(FrameFlag::kPartial));
    EXPECT_FALSE(filling->has(FrameFlag::kLimited));
    ASSERT_EQ(filling->mode, FrameMode::kMinMax);
    ASSERT_EQ(filling->pointCount, 1000u);
    EXPECT_NEAR(filling->cursor, 1200000.0f / 2304000.0f, 1e-4f);
    EXPECT_EQ(filling->data[0], 0.0f) << "not captured: silent";
    EXPECT_EQ(filling->data[1], 0.0f);
    EXPECT_EQ(filling->data[200], 230400.0f) << "column 100 holds what the capture held";
    EXPECT_EQ(filling->data[2 * 520 + 1], 1199999.0f) << "the newest sample, left of the cursor";

    std::optional<DecodedFrame> filled;
    for (int chunk = 0; chunk < 50; ++chunk) { // 50 s with frames: more than a whole pass.
        play(48000);
        filled = produce();
    }
    ASSERT_TRUE(filled);
    EXPECT_FALSE(filled->has(FrameFlag::kPartial));
    EXPECT_EQ(filled->data[0], 2304000.0f) << "the second cycle's first sample";
}

// Without frames (the page hidden), the worker still places the audio as it arrives, so a sweep
// longer than the capture misses nothing.
TEST_F(SweepTest, AdvancesTheSweepBetweenFrames)
{
    tempo = 20.0;
    numerator = 4;
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kFourBars));
    analyzer.setColumns(1000);
    for (int chunk = 0; chunk < 60; ++chunk) { // 60 s: more than a pass.
        play(48000);
        analyzer.advance();
    }
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_FALSE(frame->has(FrameFlag::kPartial)) << "every sample was placed as it arrived";
    EXPECT_EQ(frame->data[0], 2304000.0f);
}

// A bar span sweeps one of the host's bars: in 6/8 three quarter notes, in 7/8 three and a half,
// so the sweep restarts on the host's downbeats rather than every four quarter notes.
TEST_F(SweepTest, SweepsTheHostsBarInSixEight)
{
    numerator = 6;
    denominator = 8;
    expectBarSweep(72000); // Three quarter notes at 2 per second.
}

TEST_F(SweepTest, SweepsTheHostsBarInSevenEight)
{
    numerator = 7;
    denominator = 8;
    expectBarSweep(84000);
}

TEST_F(SweepTest, CropsAShorterSpanFromAFrozenSweepAndRebuildsALongerOne)
{
    numerator = 4;
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kOneBar));
    analyzer.setColumns(96000); // Raw points.
    play(120000);               // 1.25 bars: bar 2 began at sample 96000.
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    ASSERT_TRUE(produce());
    play(48000); // After the freeze: must not show.

    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kHalfBar));
    const auto cropped = produce();
    ASSERT_TRUE(cropped);
    EXPECT_TRUE(cropped->has(FrameFlag::kFrozen));
    EXPECT_FALSE(cropped->has(FrameFlag::kLimited));
    ASSERT_EQ(cropped->pointCount, 48001u) << "two beats cropped from the bar held, plus an edge";
    EXPECT_EQ(cropped->data.front(), 96000.0f) << "the cycle of quarter notes 4 to 6";
    EXPECT_EQ(cropped->data[23999], 119999.0f) << "the newest sample before the freeze";
    EXPECT_EQ(cropped->data[24000], 24000.0f) << "the previous cycle, as drawn in the bar";
    EXPECT_NEAR(cropped->cursor, 0.5f, 1e-6f);

    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kTwoBars));
    analyzer.setColumns(192000);
    const auto longer = produce();
    ASSERT_TRUE(longer);
    ASSERT_EQ(longer->pointCount, 192000u) << "two bars, from the audio held at the freeze";
    EXPECT_EQ(longer->data.front(), 0.0f);
    EXPECT_EQ(longer->data[119999], 119999.0f);
    EXPECT_EQ(longer->data[120000], 0.0f) << "not captured before the freeze";
    EXPECT_TRUE(longer->has(FrameFlag::kPartial));
    EXPECT_NEAR(longer->cursor, 0.625f, 1e-6f);
}

TEST_F(SweepTest, StartsTheScreenAtTheCycleStart)
{
    play(9600); // 0.4 beats: the 1/8-bar cycle (a quarter beat) started at sample 6000.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kSynced));
    EXPECT_FALSE(frame->has(FrameFlag::kTriggered));
    ASSERT_EQ(frame->pointCount, 6000u);
    EXPECT_EQ(frame->data.front(), 6000.0f) << "cycle start at the left edge";
    EXPECT_EQ(frame->data[3599], 9599.0f) << "newest sample just left of the cursor";
    EXPECT_EQ(frame->data[3600], 3600.0f) << "previous cycle continues right of the cursor";
    EXPECT_EQ(frame->data.back(), 5999.0f);
    EXPECT_NEAR(frame->cursor, 0.6f, 1e-6f);
}

TEST_F(SweepTest, KeepsSweepingWithTheTransportStopped)
{
    play(9600);
    ASSERT_TRUE(produce());
    play(1440, false); // Three blocks.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_NEAR(frame->cursor, 0.84f, 1e-6f) << "the cursor advanced while stopped";
}

// Stopping and playing again makes Live restart the clock from the play position. What was
// already drawn stays where it was; only new audio follows the new position.
TEST_F(SweepTest, KeepsEarlierDrawingWhenTheTransportJumps)
{
    play(9600); // Cursor at 3600: this cycle's 6000 to 9599, then the previous one's 3600 to 5999.
    ASSERT_TRUE(produce());
    play(480, true, 0.6); // Sample 9600 is now at 1 quarter note: a new cycle starts there.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->pointCount, 6000u);
    EXPECT_EQ(frame->data[0], 9600.0f) << "the new cycle at the left edge";
    EXPECT_EQ(frame->data[479], 10079.0f);
    EXPECT_EQ(frame->data[480], 6480.0f) << "earlier drawing did not shift";
    EXPECT_EQ(frame->data[3599], 9599.0f);
    EXPECT_EQ(frame->data[3600], 3600.0f);
    EXPECT_NEAR(frame->cursor, 0.08f, 1e-6f);
}

// Freezing at 1 bar, then choosing a longer span, still renders the held audio.
TEST_F(SweepTest, ShowsALongerSpanChosenWhileFrozen)
{
    numerator = 4;
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kOneBar));
    play(500160); // More than four bars (384000 samples at 120 BPM).
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    ASSERT_TRUE(produce());
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kFourBars));
    const auto frame = produce();
    ASSERT_TRUE(frame) << "the frozen sweep must not go blank";
    EXPECT_EQ(frame->visibleSamples, 384000.0f);
    EXPECT_FALSE(frame->has(FrameFlag::kLimited));
}

// When less audio was held than a newly chosen span needs, the longest span that fits is shown.
TEST_F(SweepTest, ShowsALongerSpanChosenWhileFrozenAsFarAsHeld)
{
    numerator = 4;
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kOneBar));
    play(200160); // About two bars in total.
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    ASSERT_TRUE(produce());
    engine.settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kFourBars));
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_FALSE(frame->has(FrameFlag::kLimited));
    EXPECT_TRUE(frame->has(FrameFlag::kPartial)) << "the held two bars fill half of the four";
    EXPECT_EQ(frame->visibleSamples, 384000.0f) << "four bars";
}

TEST_F(SweepTest, ZoomsIntoTheSweep)
{
    play(9600);
    analyzer.setView(0.0, 0.5); // The first half of the cycle, from its start.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->data.front(), 6000.0f) << "still the cycle start at the left edge";
    EXPECT_EQ(frame->visibleSamples, 3000.0f);
    EXPECT_NEAR(frame->cursor, 0.6f, 1e-6f) << "the cursor stays a fraction of the whole cycle";
}

// Single's capture in the frame that playing again resumes an Auto-freeze is Single's freeze, not
// Auto-freeze's: the next stop and play leave it frozen until Arm (FR-11, only an automatic freeze
// is ended by playback).
TEST_F(AnalyzerTest, KeepsASingleCaptureMadeAsPlayResumesAnAutoFreeze)
{
    setTriggerMode(protocol::TriggerMode::kSingle);
    analyzer.setColumns(400);
    const auto play = [&](bool playing, double seconds, double amplitude) {
        const auto start = static_cast<double>(engine.captureRing().writeIndex());
        writeTone(440.0, seconds, amplitude);
        engine.timeline().advance({.playing = playing,
                                   .positionValid = true,
                                   .quarterNotes = start * 2.0 / kSampleRate,
                                   .tempoValid = true,
                                   .tempo = 120.0},
                                  static_cast<int>(seconds * kSampleRate), kSampleRate);
    };
    std::size_t columns = 400;
    const auto frozen = [&] {
        columns = columns == 400 ? 401 : 400; // A frozen view sends a frame only for a change.
        analyzer.setColumns(columns);
        const auto frame = produce();
        return frame && frame->has(FrameFlag::kFrozen);
    };
    play(true, 0.1, 0.0);
    (void)produce();
    play(false, 0.01, 0.0);
    (void)produce(); // The stop freezes the display (Auto-freeze); armed on silence, nothing shows.
    play(true, 0.05, 0.5);
    const auto captured = produce();
    ASSERT_TRUE(captured);
    ASSERT_TRUE(captured->has(FrameFlag::kTriggered)) << "Single captured as play resumed";
    ASSERT_TRUE(frozen()) << "Single's capture froze the display";
    play(false, 0.01, 0.0);
    EXPECT_TRUE(frozen());
    play(true, 0.05, 0.0);
    EXPECT_TRUE(frozen()) << "playing again ended Single's freeze";
}

// Auto-freeze follows the transport, and is on in a new instance: these tests keep the default
// settings. A frozen sweep sends no new frames by itself, so each check changes the width to force
// one.
class AutoFreezeTest : public SweepTest
{
protected:
    bool frozen()
    {
        columns = columns == 8000 ? 7999 : 8000;
        analyzer.setColumns(columns);
        const auto frame = produce();
        EXPECT_TRUE(frame);
        return frame && frame->has(FrameFlag::kFrozen);
    }

    std::size_t columns = 8000;
};

TEST_F(AutoFreezeTest, FreezesOnStopAndResumesOnPlay)
{
    play(9600);
    EXPECT_FALSE(frozen());
    play(480, false);
    EXPECT_TRUE(frozen()) << "the stop froze the display";
    play(1440, false);
    EXPECT_TRUE(frozen()) << "still frozen while stopped";
    play(480);
    EXPECT_FALSE(frozen()) << "playing again resumed it";
    play(480);
    EXPECT_FALSE(frozen()) << "and it stays live";
}

// It acts on the transport stopping, not on its being stopped: an editor opened in a stopped
// project shows live audio.
TEST_F(AutoFreezeTest, StaysLiveWhenOpenedWhileStopped)
{
    play(9600, false);
    EXPECT_FALSE(frozen());
    play(480, false);
    EXPECT_FALSE(frozen()) << "no stop yet, so no freeze";
}

TEST_F(AutoFreezeTest, KeepsAFreezeByTheUser)
{
    play(9600);
    EXPECT_FALSE(frozen());
    analyzer.setFrozen(true);
    EXPECT_TRUE(frozen());
    play(480, false);
    EXPECT_TRUE(frozen());
    play(480);
    EXPECT_TRUE(frozen()) << "playing does not end a freeze the user made";
}

// Auto-freeze, then the user resumes and freezes again while stopped: that freeze is the user's,
// so playing does not end it.
TEST_F(AutoFreezeTest, KeepsAFreezeByTheUserAfterAnAutoFreeze)
{
    play(9600);
    EXPECT_FALSE(frozen());
    play(480, false);
    EXPECT_TRUE(frozen()) << "the stop froze the display";
    analyzer.setFrozen(false);
    EXPECT_FALSE(frozen());
    analyzer.setFrozen(true);
    play(480, false);
    EXPECT_TRUE(frozen());
    play(480);
    EXPECT_TRUE(frozen()) << "playing does not end a freeze the user made";
}

TEST_F(AutoFreezeTest, LeavesTheDisplayAloneWhenOff)
{
    engine.settings().set(SettingId::kAutoFreeze, static_cast<double>(protocol::Toggle::kOff));
    play(9600);
    EXPECT_FALSE(frozen());
    play(480, false);
    EXPECT_FALSE(frozen());
}

TEST_F(AutoFreezeTest, StaysLiveWhenResumedByTheUserWhileStopped)
{
    play(9600);
    EXPECT_FALSE(frozen());
    play(480, false);
    EXPECT_TRUE(frozen());
    analyzer.setFrozen(false);
    play(480, false);
    EXPECT_FALSE(frozen()) << "no new stop, no new freeze";
}

TEST_F(SweepTest, ProducesNothingNewWithoutNewAudio)
{
    play(9600);
    ASSERT_TRUE(produce());
    EXPECT_FALSE(produce());
}

TEST_F(SweepTest, FreezesTheWholeSweep)
{
    play(9600);
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    EXPECT_TRUE(frozen->has(FrameFlag::kFrozen));
    play(48000);
    engine.settings().set(SettingId::kChannelViews, 0b0011);
    const auto redrawn = produce();
    ASSERT_TRUE(redrawn);
    EXPECT_EQ(redrawn->data.front(), 6000.0f) << "still the sweep held at freeze time";
    EXPECT_NEAR(redrawn->cursor, 0.6f, 1e-6f);
}

// The multi-track view: several engines on one host clock, at 120 BPM in 2/4 unless a test counts
// 4/4 bars, with a 1/8-bar sweep: a quarter beat, 6000 samples. Each engine's lane is its Mid
// (the default lane channel); a track records the same audio on both channels unless given a
// right channel of its own, or one channel when mono.
class MultiTrackTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        own = join(1.0f);
        own->settings().set(SettingId::kDisplayMode,
                            static_cast<double>(protocol::DisplayMode::kMulti));
        own->settings().set(SettingId::kBeatSpan,
                            static_cast<double>(protocol::BeatSpan::kEighthBar));
        analyzer = std::make_unique<Analyzer>(*own, registry);
        analyzer->setColumns(8000); // More columns than samples: raw points, exact values.
    }

    // A track's audio, as a function of the host time in samples.
    using Signal = std::function<float(std::uint64_t)>;
    static float hostTime(std::uint64_t sample) { return static_cast<float>(sample); }

    // A new instance whose audio is `value` everywhere, or the host time when `value` is unset.
    // This track's Multi shows it, as when the user ticks it, unless `shown` is false.
    std::shared_ptr<Engine> join(std::optional<float> value = std::nullopt, bool shown = true)
    {
        return joinWith(value ? Signal([level = *value](std::uint64_t) { return level; })
                              : Signal(hostTime),
                        shown);
    }

    std::shared_ptr<Engine> joinWith(Signal signal, bool shown = true)
    {
        auto engine = std::make_shared<Engine>();
        engine->prepare(kSampleRate);
        registry.add(engine);
        tracks.emplace_back(engine, std::move(signal));
        if (own && shown) {
            std::vector<std::uint64_t> ids = own->shown();
            ids.push_back(idOf(engine));
            own->setShown(std::move(ids));
        }
        return engine;
    }

    // An instance's lane id in the registry, 0 for one not in it.
    std::uint64_t idOf(const std::shared_ptr<Engine>& engine) const
    {
        for (const Member& member : registry.members()) {
            if (member.engine == engine) {
                return member.serial;
            }
        }
        return 0;
    }

    // Every instance of `from` but this track's, by lane id: what ticking them all asks for.
    std::vector<std::uint64_t> othersIn(const InstanceRegistry& from) const
    {
        std::vector<std::uint64_t> ids;
        for (const Member& member : from.members()) {
            if (member.engine != own) {
                ids.push_back(member.serial);
            }
        }
        return ids;
    }

    // A track whose left and right channels differ.
    std::shared_ptr<Engine> joinStereo(Signal left, Signal right)
    {
        auto engine = joinWith(std::move(left));
        rightChannels.insert_or_assign(engine.get(), std::move(right));
        return engine;
    }

    // A mono track: one channel.
    std::shared_ptr<Engine> joinMono(Signal signal, bool shown = true)
    {
        auto engine = joinWith(std::move(signal), shown);
        engine->setInputChannels(1);
        return engine;
    }

    // Advances the host by `count` samples; every engine records its block on the same clock.
    void play(std::uint64_t count)
    {
        constexpr std::uint64_t kBlock = 480;
        for (std::uint64_t done = 0; done < count; done += kBlock) {
            for (const auto& [engine, signal] : tracks) {
                std::vector<float> block(kBlock);
                std::vector<float> right(kBlock);
                const auto ownRight = rightChannels.find(engine.get());
                for (std::uint64_t i = 0; i < kBlock; ++i) {
                    block[i] = signal(hostSample + i);
                    right[i] = ownRight != rightChannels.end() ? ownRight->second(hostSample + i)
                                                               : block[i];
                }
                std::array<const float*, 2> channels{block.data(), right.data()};
                engine->captureRing().write(channels.data(), engine->inputChannels(),
                                            static_cast<int>(kBlock));
                engine->timeline().advance({.playing = true,
                                            .positionValid = true,
                                            .quarterNotes = quarterNotes,
                                            .tempoValid = true,
                                            .tempo = tempo,
                                            .timeSignatureValid = true,
                                            .numerator = numerator,
                                            .denominator = 4},
                                           static_cast<int>(kBlock), kSampleRate);
            }
            hostSample += kBlock;
            quarterNotes += static_cast<double>(kBlock) * tempo / (60.0 * kSampleRate);
        }
    }

    std::optional<DecodedFrame> produce()
    {
        if (!analyzer->produce(analyzerBytes)) {
            return std::nullopt;
        }
        return decodeSamples(analyzerBytes);
    }

    static std::vector<float> lane(const DecodedFrame& frame, std::size_t index)
    {
        const auto begin =
            frame.data.begin() + static_cast<std::ptrdiff_t>(index * frame.pointCount);
        return {begin, begin + static_cast<std::ptrdiff_t>(frame.pointCount)};
    }

    InstanceRegistry registry;
    std::vector<std::pair<std::shared_ptr<Engine>, Signal>> tracks;
    std::map<const Engine*, Signal> rightChannels;
    std::shared_ptr<Engine> own;
    std::unique_ptr<Analyzer> analyzer;
    std::vector<std::byte> analyzerBytes; // The last frame, for header fields the decoder skips.
    std::uint64_t hostSample = 0;
    double tempo = 120.0;
    int numerator = 2;
    double quarterNotes = 0.0;
};

TEST_F(MultiTrackTest, DrawsALaneThatJoinsAfterASmallTempoChange)
{
    play(9600);
    ASSERT_TRUE(produce());
    // 0.05% faster: the own sweep keeps its length; a lane joining now would measure a slightly
    // different one.
    tempo = 120.06;
    join(2.0f);
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    const std::vector<float> joined = lane(*frame, 1);
    EXPECT_GT(std::ranges::count(joined, 2.0f), 0) << "drawn, not left silent";
}

TEST_F(MultiTrackTest, KeepsReducedLanesInStepWithAFreshReduction)
{
    joinWith([](std::uint64_t sample) { return std::sin(static_cast<float>(sample) * 0.01f); });
    analyzer->setColumns(300); // Fewer columns than samples: min/max pairs.
    std::optional<DecodedFrame> frame;
    for (int step = 0; step < 40; ++step) {
        play(480);
        if (auto produced = produce()) {
            frame = std::move(produced);
        }
    }
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->mode, FrameMode::kMinMax);
    Analyzer fresh(*own, registry);
    fresh.setColumns(300);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(fresh.produce(bytes));
    EXPECT_EQ(decodeSamples(bytes).data, frame->data) << "frame by frame equals all at once";
}

// The same for the lanes of Multi, and for Compare's with the tracks' sum: every lane's kept
// columns are the frame before's, the grid's column on, once the lanes have filled, but that
// frame's newest column, which the editor finds changed and draws again. A track that joined later
// (its capture starts elsewhere) keeps the same grid. Not in Beats, whose columns stay put.
TEST_F(MultiTrackTest, SaysByItsGridColumnHowFarFreeRunningLanesMoved)
{
    const auto noise = [](std::uint64_t seed) {
        return [seed](std::uint64_t sample) {
            std::uint64_t state = (sample + seed * 0x9E3779B97F4A7C15ULL) * 6364136223846793005ULL +
                                  1442695040888963407ULL;
            state ^= state >> 29U;
            state *= 0xBF58476D1CE4E5B9ULL;
            return static_cast<float>(static_cast<double>(state >> 40U) / 16777216.0 - 0.5);
        };
    };
    for (const Display display : {Display::kMulti, Display::kCompare}) {
        SCOPED_TRACE(displayName(display));
        show(own->settings(), display);
        tracks.front().second = noise(1);
        play(1440);
        const auto later = joinWith(noise(2));
        analyzer = std::make_unique<Analyzer>(*own, registry);
        analyzer->setColumns(1234);
        play(4096);
        const auto swept = produce();
        ASSERT_TRUE(swept);
        EXPECT_TRUE(std::isnan(swept->gridColumn)) << "a frame that is not free-running";

        runFree(*own, 2.0);
        play(std::uint64_t{96000} * 2);
        std::optional<DecodedFrame> before;
        for (int step = 0; step < 40; ++step) {
            play(480);
            if (auto produced = produce()) {
                before = std::move(produced);
            }
        }
        ASSERT_TRUE(before);
        ASSERT_TRUE(before->has(FrameFlag::kFreeRunning));
        ASSERT_EQ(before->mode, FrameMode::kMinMax);
        ASSERT_TRUE(std::isfinite(before->gridColumn));
        std::size_t rolled = 0;
        for (const std::uint64_t more : {480U, 300U, 1700U, 96U, 2048U}) {
            SCOPED_TRACE(more);
            play(more);
            const auto after = produce();
            ASSERT_TRUE(after);
            const double moved = after->gridColumn - before->gridColumn;
            ASSERT_TRUE(std::isfinite(moved));
            ASSERT_EQ(moved, std::floor(moved));
            ASSERT_GE(moved, 0.0);
            const auto shift = static_cast<std::size_t>(moved);
            rolled += shift;
            const std::size_t columns = after->pointCount;
            ASSERT_EQ(after->laneCount, before->laneCount);
            ASSERT_LT(shift, columns);
            // The frame before's newest column is left out: a column that read a neighbouring
            // sample not held yet is reduced again once it is.
            ASSERT_GT(columns, shift + 1);
            const std::size_t kept = columns - shift - 1;
            for (std::size_t lane = 0; lane < after->laneCount; ++lane) {
                const std::size_t base = lane * columns * 2;
                std::size_t differing = 0;
                for (std::size_t value = 0; value < kept * 2; ++value) {
                    differing +=
                        std::bit_cast<std::uint32_t>(after->data[base + value]) !=
                                std::bit_cast<std::uint32_t>(before->data[base + value + shift * 2])
                            ? 1
                            : 0;
                }
                EXPECT_EQ(differing, 0U) << "lane " << lane
                                         << ": kept columns sent again with "
                                            "other values";
            }
            before = after;
        }
        EXPECT_GT(rolled, 0U);
        registry.remove(*later);
        tracks.pop_back();
        // Back in Beats for the next display's first frame, which carries no grid column.
        own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    }
}

// Free-running in Seconds, each lane keeps its columns on the same grid from where its part of the
// window starts, also for a track whose capture started later (an offset of 1440 samples, not a
// whole number of columns) and a span that does not divide into the columns: frame by frame, the
// lanes (and Compare's sum) equal a fresh reduction.
TEST_F(MultiTrackTest, KeepsFreeRunningLanesInStepWithAFreshReduction)
{
    for (const Display display : {Display::kMulti, Display::kCompare}) {
        SCOPED_TRACE(displayName(display));
        show(own->settings(), display);
        runFree(*own, 2.0);
        own->settings().set(SettingId::kTriggerMode,
                            static_cast<double>(protocol::TriggerMode::kNormal)); // Not applied.
        tracks.front().second = [](std::uint64_t sample) {
            return std::sin(static_cast<float>(sample) * 0.013f);
        };
        play(1440);
        const auto later = joinWith(
            [](std::uint64_t sample) { return std::sin(static_cast<float>(sample) * 0.0071f); });
        analyzer = std::make_unique<Analyzer>(*own, registry);
        analyzer->setColumns(1234);
        std::optional<DecodedFrame> frame;
        play(std::uint64_t{96000} * 2);
        for (int step = 0; step < 40; ++step) {
            play(480);
            if (auto produced = produce()) {
                frame = std::move(produced);
            }
        }
        ASSERT_TRUE(frame);
        ASSERT_TRUE(frame->has(FrameFlag::kFreeRunning));
        ASSERT_EQ(frame->mode, FrameMode::kMinMax);
        Analyzer fresh(*own, registry);
        fresh.setColumns(1234);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(fresh.produce(bytes));
        const DecodedFrame expected = decodeSamples(bytes);
        const std::size_t laneValues = std::size_t{frame->laneCount} * frame->pointCount * 2;
        ASSERT_EQ(expected.laneCount, frame->laneCount);
        EXPECT_EQ(
            std::vector<float>(frame->data.begin(),
                               frame->data.begin() + static_cast<std::ptrdiff_t>(laneValues)),
            std::vector<float>(expected.data.begin(),
                               expected.data.begin() + static_cast<std::ptrdiff_t>(laneValues)))
            << "frame by frame equals all at once";
        registry.remove(*later);
        tracks.pop_back();
    }
}

// A new instance shows its own track alone, however many other instances the process has: the
// others are listed, for the user to tick.
TEST_F(MultiTrackTest, ShowsThisTrackAloneUntilOthersAreTicked)
{
    join(2.0f, false);
    join(3.0f, false);
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 1);
    EXPECT_EQ(lane(*frame, 0), std::vector<float>(6000, 1.0f));
    const TrackList list = analyzer->trackList();
    ASSERT_EQ(list.tracks.size(), 3u) << "every instance is listed";
    EXPECT_TRUE(list.tracks[0].label.own);
    EXPECT_TRUE(list.tracks[0].shown) << "this track is always shown";
    EXPECT_FALSE(list.tracks[1].shown);
    EXPECT_FALSE(list.tracks[2].shown);
}

TEST_F(MultiTrackTest, DrawsOneMidLanePerTrackShown)
{
    join(2.0f);
    join(9.0f, false);
    join(3.0f);
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->views, 0);
    ASSERT_EQ(frame->laneCount, 3) << "the track not ticked is not drawn";
    ASSERT_EQ(frame->pointCount, 6000u);
    EXPECT_TRUE(frame->has(FrameFlag::kSynced));
    EXPECT_EQ(lane(*frame, 0), std::vector<float>(6000, 1.0f)) << "creation order";
    EXPECT_EQ(lane(*frame, 1), std::vector<float>(6000, 2.0f));
    EXPECT_EQ(lane(*frame, 2), std::vector<float>(6000, 3.0f));

    const LaneSet lanes = analyzer->laneSet();
    EXPECT_EQ(frame->laneSet, lanes.id);
    ASSERT_EQ(lanes.lanes.size(), 3u);
    EXPECT_TRUE(lanes.lanes[0].own);
    EXPECT_FALSE(lanes.lanes[1].own);
    const TrackList list = analyzer->trackList();
    ASSERT_EQ(list.tracks.size(), 4u);
    EXPECT_FALSE(list.tracks[2].shown);
    EXPECT_TRUE(list.tracks[3].shown);
}

// The lanes follow the host's track order whatever the order the tracks were ticked in, this
// track's among them where the host has it, not first or last.
TEST_F(MultiTrackTest, ShowsTickedTracksInHostOrder)
{
    const auto third = join(3.0f, false);
    const auto first = join(2.0f, false);
    third->setTrackInfo({.name = "Third", .colour = std::nullopt, .index = 3});
    own->setTrackInfo({.name = "Second", .colour = std::nullopt, .index = 2});
    first->setTrackInfo({.name = "First", .colour = std::nullopt, .index = 1});
    analyzer->setShown({idOf(third), idOf(first)});
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 3);
    EXPECT_EQ(lane(*frame, 0).front(), 2.0f);
    EXPECT_EQ(lane(*frame, 1).front(), 1.0f) << "this track, between the others";
    EXPECT_EQ(lane(*frame, 2).front(), 3.0f);
    const LaneSet lanes = analyzer->laneSet();
    EXPECT_EQ(lanes.lanes[0].name, "First");
    EXPECT_TRUE(lanes.lanes[1].own);
}

// An instance added to the host later is listed, not shown: the user ticks what Multi shows.
TEST_F(MultiTrackTest, ListsANewInstanceUnticked)
{
    join(2.0f);
    play(9600);
    ASSERT_TRUE(produce());
    const std::uint32_t before = analyzer->trackList().id;
    const auto later = join(3.0f, false);
    play(480);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 2) << "the lanes are as they were";
    const TrackList list = analyzer->trackList();
    EXPECT_NE(list.id, before) << "the list changed, so the editor is told";
    ASSERT_EQ(list.tracks.size(), 3u);
    EXPECT_EQ(list.tracks[2].label.id, idOf(later));
    EXPECT_FALSE(list.tracks[2].shown);
}

// An instance that goes away leaves the list and the selection; if the host brings it back (an
// undo), it is a new entry, listed and not shown.
TEST_F(MultiTrackTest, DropsAGoneInstanceFromTheSelection)
{
    join(2.0f);
    const auto away = join(3.0f);
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 3);
    const std::uint64_t awayId = idOf(away);

    registry.remove(*away);
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 2);
    EXPECT_EQ(analyzer->trackList().tracks.size(), 2u);
    const std::vector<std::uint64_t> kept = own->shown();
    EXPECT_EQ(std::ranges::count(kept, awayId), 0) << "gone from the selection";

    registry.add(away);
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 2) << "back, but not shown unasked";
    const TrackList list = analyzer->trackList();
    ASSERT_EQ(list.tracks.size(), 3u);
    EXPECT_NE(list.tracks[2].label.id, awayId) << "a new entry";
    EXPECT_FALSE(list.tracks[2].shown);
}

// The selection is the instance's, not its editor's: closing and reopening the editor (a new
// analyzer on the same instance) keeps it, as does a look at Single in between.
TEST_F(MultiTrackTest, KeepsTheTickedTracksWhenTheEditorReopens)
{
    const auto first = join(2.0f, false);
    const auto second = join(3.0f, false);
    const auto third = join(4.0f, false);
    play(9600);
    ASSERT_TRUE(produce());
    analyzer->setShown({idOf(second), idOf(third)});
    ASSERT_TRUE(produce());
    show(own->settings(), Display::kSingle);
    play(480);
    ASSERT_TRUE(produce());
    show(own->settings(), Display::kMulti);

    analyzer.reset();
    Analyzer reopened(*own, registry);
    reopened.setColumns(8000);
    std::vector<std::byte> bytes;
    play(480);
    ASSERT_TRUE(reopened.produce(bytes));
    const LaneSet lanes = reopened.laneSet();
    ASSERT_EQ(lanes.lanes.size(), 3u);
    EXPECT_TRUE(lanes.lanes[0].own);
    EXPECT_EQ(lanes.lanes[1].id, idOf(second));
    EXPECT_EQ(lanes.lanes[2].id, idOf(third));
    const TrackList list = reopened.trackList();
    ASSERT_EQ(list.tracks.size(), 4u);
    EXPECT_EQ(list.tracks[1].label.id, idOf(first));
    EXPECT_FALSE(list.tracks[1].shown);
}

TEST_F(MultiTrackTest, AlignsTracksThatStartedAtDifferentTimesOnTheClock)
{
    tracks.front().second = hostTime; // The own track records the host time too.
    play(3360);
    join(); // Its capture starts 3360 samples later, at a different index.
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    EXPECT_EQ(lane(*frame, 0), lane(*frame, 1)) << "the same host moment at every position";
    EXPECT_EQ(lane(*frame, 0).front(), 12000.0f) << "the cycle starts on the beat grid";
}

// Multi shows at most fifteen tracks, this one among them, so that Compare's lane always has a
// place: of twenty instances all asked for, this track and the first fourteen others in the host's
// order are shown, with Compare off and on, and the list says which.
TEST_F(MultiTrackTest, ShowsAtMostFifteenTracksSoCompareKeepsItsLane)
{
    InstanceRegistry crowded;
    for (std::size_t track = 0; track < 19; ++track) {
        auto engine = std::make_shared<Engine>();
        crowded.add(engine);
        tracks.emplace_back(
            engine, [level = static_cast<float>(track + 10)](std::uint64_t) { return level; });
    }
    crowded.add(own); // Created last: the twentieth in the host's order.
    own->setShown(othersIn(crowded));
    Analyzer lanes(*own, crowded);
    lanes.setColumns(8000);
    std::vector<std::byte> bytes;
    for (const Display display : {Display::kMulti, Display::kCompare, Display::kMulti}) {
        SCOPED_TRACE(displayName(display));
        show(own->settings(), display);
        play(9600);
        ASSERT_TRUE(lanes.produce(bytes));
        const DecodedFrame frame = decodeSamples(bytes);
        const bool comparing = display == Display::kCompare;
        EXPECT_EQ(frame.laneCount, kMaxShownTracks + (comparing ? 1 : 0))
            << "the tracks, and with Compare its lane";
        EXPECT_EQ(frame.has(FrameFlag::kCompared), comparing);
        const LaneSet set = lanes.laneSet();
        ASSERT_EQ(set.lanes.size(), kMaxShownTracks) << "Compare hides no track";
        EXPECT_TRUE(set.lanes.back().own) << "this track is always shown";
        EXPECT_EQ(lane(frame, kMaxShownTracks - 1).front(), 1.0f) << "its lane draws this track";
        EXPECT_EQ(lane(frame, kMaxShownTracks - 2).front(), 23.0f) << "the fourteenth other";
        const TrackList list = lanes.trackList();
        ASSERT_EQ(list.tracks.size(), 20u);
        EXPECT_EQ(std::ranges::count_if(list.tracks, &TrackEntry::shown),
                  static_cast<std::ptrdiff_t>(kMaxShownTracks));
        EXPECT_FALSE(list.tracks[14].shown) << "the fifteenth other is listed, not shown";
    }
}

// A lane is numbered by its place among its track's instances in the process, shown or not: an
// instance whose twin on the track is not ticked keeps its number, so the label does not change
// with what is shown.
TEST_F(MultiTrackTest, NumbersAnInstanceWhoseTwinIsNotShown)
{
    const auto named = [&](const char* name, bool shown) {
        auto engine = join(0.5f, shown);
        engine->setTrackInfo({.name = name, .colour = std::nullopt, .index = std::nullopt});
        return engine;
    };
    named("Bass", true);
    named("Drums", true);
    named("Bass", false); // The first Bass's twin, not ticked.
    own->setTrackInfo({.name = "Lead", .colour = std::nullopt, .index = std::nullopt});
    play(9600);
    ASSERT_TRUE(produce());
    const LaneSet set = analyzer->laneSet();
    ASSERT_EQ(set.lanes.size(), 3u);
    EXPECT_EQ(set.lanes[0].instance, 0u) << "this track, alone on its own";
    ASSERT_EQ(set.lanes[1].name, "Bass");
    EXPECT_EQ(set.lanes[1].instance, 1u);
    EXPECT_EQ(set.lanes[2].instance, 0u) << "a track's only instance";
    const TrackList list = analyzer->trackList();
    ASSERT_EQ(list.tracks.size(), 4u);
    EXPECT_EQ(list.tracks[3].label.instance, 2u) << "the twin's number, in the list";
}

TEST_F(MultiTrackTest, StartsANewLaneSetWhenTracksChange)
{
    play(9600);
    ASSERT_TRUE(produce());
    const std::uint32_t first = analyzer->laneSet().id;
    play(480);
    ASSERT_TRUE(produce());
    EXPECT_EQ(analyzer->laneSet().id, first) << "nothing changed";

    const auto bass = join(2.0f);
    play(480);
    ASSERT_TRUE(produce());
    const std::uint32_t joined = analyzer->laneSet().id;
    EXPECT_GT(joined, first);

    bass->setTrackInfo({.name = "Bass", .colour = 0x3060e0, .index = std::nullopt});
    play(480);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_GT(analyzer->laneSet().id, joined);
    EXPECT_EQ(frame->laneSet, analyzer->laneSet().id);
    EXPECT_EQ(analyzer->laneSet().lanes[1].name, "Bass");
    EXPECT_EQ(analyzer->laneSet().lanes[1].colour, 0x3060e0u);
}

TEST_F(MultiTrackTest, ShowsTheOwnTrackAloneWhenNotRegistered)
{
    join(2.0f);
    const InstanceRegistry empty;
    Analyzer alone(*own, empty);
    alone.setColumns(8000);
    play(9600);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(alone.produce(bytes));
    EXPECT_EQ(decodeSamples(bytes).laneCount, 1);
    EXPECT_TRUE(alone.laneSet().lanes.front().own);

    // Renamed in the host, its lane is named again, though no list of instances changed.
    own->setTrackInfo({.name = "Lead", .colour = std::nullopt, .index = std::nullopt});
    play(480);
    ASSERT_TRUE(alone.produce(bytes));
    EXPECT_EQ(alone.laneSet().lanes.front().name, "Lead");
}

// A track the host moves (its position in the host's track order changes, with frames already
// drawn) moves its lane: the lanes are chosen again when a track's details change, not once.
TEST_F(MultiTrackTest, MovesALaneWhenTheHostMovesItsTrack)
{
    const auto other = join(2.0f);
    own->setTrackInfo({.name = "Own", .colour = std::nullopt, .index = 1});
    other->setTrackInfo({.name = "Other", .colour = std::nullopt, .index = 2});
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    ASSERT_TRUE(analyzer->laneSet().lanes[0].own);
    const std::uint32_t before = analyzer->laneSet().id;

    other->setTrackInfo({.name = "Other", .colour = std::nullopt, .index = 0});
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    const LaneSet lanes = analyzer->laneSet();
    EXPECT_NE(lanes.id, before) << "the page is told the lanes changed";
    ASSERT_EQ(lanes.lanes.size(), 2u);
    EXPECT_EQ(lanes.lanes[0].name, "Other") << "the moved track's lane is first now";
    EXPECT_TRUE(lanes.lanes[1].own);
    EXPECT_EQ(lane(*frame, 0).front(), 2.0f);
    EXPECT_EQ(lane(*frame, 1).front(), 1.0f);
}

// An instance that ends without being removed from the registry (its plugin went away) leaves
// the track list at the next frame, as one removed does.
TEST_F(MultiTrackTest, DropsAnInstanceThatEndedFromTheList)
{
    join(2.0f);
    auto ended = join(3.0f, false);
    play(9600);
    ASSERT_TRUE(produce());
    ASSERT_EQ(analyzer->trackList().tracks.size(), 3u);
    const std::uint32_t before = analyzer->trackList().id;

    tracks.pop_back(); // The host no longer plays it...
    ended.reset();     // ...and nothing holds it: it was listed, not shown.
    play(480);
    ASSERT_TRUE(produce());
    const TrackList list = analyzer->trackList();
    EXPECT_NE(list.id, before) << "the list changed, so the editor is told";
    EXPECT_EQ(list.tracks.size(), 2u);
}

// A track unticked leaves the lanes at the next frame, and ticked again comes back.
TEST_F(MultiTrackTest, FollowsATrackUntickedAndTickedAgain)
{
    const auto other = join(2.0f);
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);

    analyzer->setShown({});
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 1);

    analyzer->setShown({idOf(other)});
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 2);
}

// Between frames the worker steps the analyzer every 2 ms. While nothing changes (no audio, no
// instance added or gone, no track renamed, moved or ticked) a step does not choose the lanes
// again: choosing them copies every instance's name and builds the lists anew, so a project with
// many instances would spend the analysis thread on it, the display stalling. The first value is
// the instances in the project; three of them are shown.
class SteadyLaneSteps : public MultiTrackTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(SteadyLaneSteps, AllocateNothingWhileNothingChanges)
{
    if (!testing::kCountsAllocations) {
        GTEST_SKIP() << "ThreadSanitizer's build counts no allocations (AllocationCounter.h)";
    }
    for (int instance = 1; instance < GetParam(); ++instance) {
        join(static_cast<float>(instance + 1), instance < 3);
    }
    play(9600);
    ASSERT_TRUE(produce());
    analyzer->advance(); // The step after a frame may still settle what the frame chose.
    // A host that sends the track's details again as they are, or an editor the same ticked
    // tracks, changes nothing either.
    own->setTrackInfo(own->trackInfo());
    analyzer->setShown(own->shown());
    std::size_t allocations = 0;
    {
        const testing::AllocationCounter counter;
        for (int step = 0; step < 50; ++step) {
            analyzer->advance();
        }
        allocations = counter.allocations();
    }
    EXPECT_EQ(allocations, 0u);
    // And the lanes are still chosen again when something does change.
    join(99.0f);
    play(480);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 4);
}

INSTANTIATE_TEST_SUITE_P(Instances, SteadyLaneSteps, ::testing::Values(3, 64),
                         [](const ::testing::TestParamInfo<int>& info) {
                             return std::to_string(info.param) + "Instances";
                         });

TEST_F(MultiTrackTest, DrawsChannelViewsInSingleMode)
{
    join(2.0f);
    own->settings().set(SettingId::kDisplayMode,
                        static_cast<double>(protocol::DisplayMode::kSingle));
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 0);
    EXPECT_NE(frame->views, 0);
}

TEST_F(MultiTrackTest, HoldsEveryLaneWhileFrozen)
{
    tracks.front().second = hostTime;
    join();
    play(9600);
    const auto live = produce();
    ASSERT_TRUE(live);
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    play(2400);
    analyzer->setColumns(7999); // Forces a frame.
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    EXPECT_TRUE(frozen->has(FrameFlag::kFrozen));
    ASSERT_EQ(frozen->laneCount, 2);
    EXPECT_EQ(lane(*frozen, 1), lane(*frozen, 0)) << "both lanes hold the same moment";
    EXPECT_EQ(frozen->cursor, live->cursor) << "the sweep stopped";
}

TEST_F(MultiTrackTest, ZoomsEveryLaneAtFullResolution)
{
    tracks.front().second = hostTime;
    join();
    play(9600);
    analyzer->setView(0.25, 0.5);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    EXPECT_EQ(frame->pointCount, 1501u) << "the visible quarter, with one point beyond an edge";
    EXPECT_EQ(lane(*frame, 0), lane(*frame, 1));
    EXPECT_EQ(lane(*frame, 0).front(), 7500.0f) << "a quarter into the cycle starting at 6000";
    EXPECT_DOUBLE_EQ(frame->viewStart, 0.25);
}

TEST_F(MultiTrackTest, CropsAShorterSpanFromFrozenLanes)
{
    tracks.front().second = hostTime;
    join();
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kHalfBar));
    play(26880); // 1.12 beats: the beat (half a bar) began at sample 24000.
    ASSERT_TRUE(produce());
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    play(4800);
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kEighthBar));
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    ASSERT_EQ(frame->pointCount, 6001u) << "a quarter beat cropped from the beat held";
    EXPECT_EQ(lane(*frame, 0), lane(*frame, 1));
    const std::vector<float> held = lane(*frame, 0);
    EXPECT_EQ(held.front(), 24000.0f) << "the quarter-beat cycle that held the freeze";
    EXPECT_EQ(held[2879], 26879.0f) << "the newest sample before the freeze";
    EXPECT_EQ(held[2880], 2880.0f) << "the previous cycle, as drawn in the beat";
    EXPECT_NEAR(frame->cursor, 0.48f, 1e-6f);
}

// Freezing holds every lane's audio, so a longer beat span chosen while frozen shows it.
TEST_F(MultiTrackTest, ShowsALongerSpanChosenWhileFrozenInEveryLane)
{
    tracks.front().second = hostTime;
    join();
    play(30000);
    const auto frozenAt = static_cast<float>(hostSample);
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    play(4800); // Audio after the freeze must not appear.
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kQuarterBar));
    analyzer->setColumns(12000); // Raw points for the longer span too.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    ASSERT_EQ(frame->pointCount, 12000u) << "half a beat";
    EXPECT_EQ(lane(*frame, 0), lane(*frame, 1)) << "both lanes from their held audio";
    const std::vector<float> held = lane(*frame, 0);
    EXPECT_EQ(held.front(), 24000.0f) << "the half-beat cycle that held the freeze";
    EXPECT_LT(*std::ranges::max_element(held), frozenAt) << "nothing after the freeze";
}

// Readouts of a tempo-synced sweep come from levels kept per block, so a long sweep is never
// scanned whole for a reading: frame by frame they equal a fresh measurement, in Multi mode (the
// own lane's Mid) and in Single mode (the trigger view).
TEST_F(MultiTrackTest, KeepsSweepReadoutsInStepWithAFreshMeasurement)
{
    constexpr float kRadiansPerSample = 0.1f;
    tracks.front().second = [](std::uint64_t sample) {
        return 0.5f * std::sin(static_cast<float>(sample) * kRadiansPerSample);
    };
    for (const auto mode : {protocol::DisplayMode::kMulti, protocol::DisplayMode::kSingle}) {
        own->settings().set(SettingId::kDisplayMode, static_cast<double>(mode));
        for (int step = 0; step < 40; ++step) {
            play(480);
            produce();
        }
        own->settings().set(SettingId::kVerticalScale, mode == protocol::DisplayMode::kMulti
                                                           ? -6.0
                                                           : -12.0); // Measures again now.
        const auto frame = produce();
        ASSERT_TRUE(frame);
        Analyzer fresh(*own, registry);
        fresh.setColumns(8000);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(fresh.produce(bytes));
        const DecodedFrame expected = decodeSamples(bytes);
        EXPECT_EQ(frame->peak, expected.peak) << "mode " << static_cast<int>(mode);
        EXPECT_EQ(frame->rms, expected.rms) << "mode " << static_cast<int>(mode);
        EXPECT_NEAR(frame->peak, 0.5f, 1e-3f);
        EXPECT_NEAR(frame->rms, 0.5f / std::numbers::sqrt2_v<float>, 0.01f);
    }
}

// Seconds mode: every lane shows the own track's window at the same host moments.
class SecondsLanesTest : public MultiTrackTest
{
protected:
    void SetUp() override
    {
        MultiTrackTest::SetUp();
        runFree(*own, 0.1);               // 4800 samples.
        tracks.front().second = hostTime; // Every track records the host time.
    }
};

TEST_F(SecondsLanesTest, ShowsTheSameMomentsInEveryLane)
{
    play(3360);
    join(); // Its capture starts 3360 samples later.
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 2);
    EXPECT_FALSE(frame->has(FrameFlag::kSynced));
    ASSERT_GE(frame->pointCount, 4800u);
    EXPECT_EQ(lane(*frame, 1), lane(*frame, 0)) << "the same host moment at every position";
    EXPECT_EQ(lane(*frame, 0).back(), static_cast<float>(hostSample - 1))
        << "Free mode shows the newest span";
}

TEST_F(SecondsLanesTest, HoldsEveryLaneAtTheFreeze)
{
    join();
    play(9600);
    const auto frozenAt = static_cast<float>(hostSample);
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    play(4800);
    analyzer->setColumns(7999); // Forces a frame.
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kFrozen));
    ASSERT_EQ(frame->laneCount, 2);
    EXPECT_EQ(lane(*frame, 1), lane(*frame, 0));
    const std::vector<float> held = lane(*frame, 0);
    EXPECT_EQ(held.back(), frozenAt - 1.0f) << "the newest sample before the freeze";
}

// Frozen in the multi-track view, then Single mode, live and frozen again, then back: the lanes
// show the second freeze, not what they held at the first.
TEST_F(SecondsLanesTest, ShowsTheLatestFreezeAfterASingleModeInterlude)
{
    join();
    play(9600);
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    own->settings().set(SettingId::kDisplayMode,
                        static_cast<double>(protocol::DisplayMode::kSingle));
    ASSERT_TRUE(produce());
    analyzer->setFrozen(false);
    play(4800);
    ASSERT_TRUE(produce());
    const auto frozenAt = static_cast<float>(hostSample);
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    play(4800);
    own->settings().set(SettingId::kDisplayMode,
                        static_cast<double>(protocol::DisplayMode::kMulti));
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kFrozen));
    ASSERT_EQ(frame->laneCount, 2);
    EXPECT_EQ(lane(*frame, 0).back(), frozenAt - 1.0f) << "the newest sample before this freeze";
    EXPECT_EQ(lane(*frame, 1), lane(*frame, 0));
}

// The lane channel: which channel every lane of Multi shows (FR-14.2). Tracks hold constant audio
// that differs between their channels, so each channel draws a value of its own: this track L 0.5
// and R 0.25, a stereo track L 0.25 and R 0.75, and a mono track 0.125 on its one channel.
class LaneChannelTest : public MultiTrackTest
{
protected:
    void SetUp() override
    {
        MultiTrackTest::SetUp();
        tracks.front().second = [](std::uint64_t) { return 0.5f; };
        rightChannels.insert_or_assign(own.get(), [](std::uint64_t) { return 0.25f; });
        joinStereo([](std::uint64_t) { return 0.25f; }, [](std::uint64_t) { return 0.75f; });
        joinMono([](std::uint64_t) { return 0.125f; });
        // Spans shorter than the columns: raw points, exact values.
        own->settings().set(SettingId::kTriggerSpan, 0.05);
        own->settings().set(SettingId::kFreeSpan, 0.1);
    }

    static float channelOf(protocol::ChannelView channel, float left, float right)
    {
        switch (channel) {
        case protocol::ChannelView::kLeft:
            return left;
        case protocol::ChannelView::kRight:
            return right;
        case protocol::ChannelView::kMid:
            return 0.5f * (left + right);
        case protocol::ChannelView::kSide:
            return 0.5f * (left - right);
        }
        return 0.0f;
    }

    // What each lane draws on `channel`: the tracks in creation order and, with Compare on, their
    // sum.
    static std::vector<float> expectedLanes(protocol::ChannelView channel, bool compare)
    {
        const float ownValue = channelOf(channel, 0.5f, 0.25f);
        const float stereo = channelOf(channel, 0.25f, 0.75f);
        std::vector<float> values{ownValue, stereo, 0.125f};
        if (compare) {
            values.push_back(ownValue + stereo + 0.125f);
        }
        return values;
    }

    void setLaneChannel(protocol::ChannelView channel)
    {
        own->settings().set(SettingId::kLaneChannel, static_cast<double>(channel));
    }

    static void expectLanes(const DecodedFrame& frame, protocol::ChannelView channel, bool compare)
    {
        const std::vector<float> expected = expectedLanes(channel, compare);
        ASSERT_EQ(frame.laneCount, expected.size());
        for (std::size_t index = 0; index < expected.size(); ++index) {
            EXPECT_EQ(lane(frame, index), std::vector<float>(frame.pointCount, expected[index]))
                << "lane " << index;
        }
    }
};

// What a lane-channel case does before the frame checked: draws live; freezes; or freezes and then
// shows a longer or shorter beat span, built again from the audio held.
enum class LaneHoldCase : std::uint8_t
{
    kLive,
    kFrozen,
    kFrozenLongerSpan,
    kFrozenShorterSpan,
};

struct LaneChannelCase
{
    protocol::ChannelView channel;
    protocol::TimeBase timeBase;
    bool compare;
    LaneHoldCase hold;
};

std::vector<LaneChannelCase> everyLaneChannelCase()
{
    std::vector<LaneChannelCase> cases;
    for (std::size_t channel = 0; channel < protocol::kChannelViewCount; ++channel) {
        for (std::size_t timeBase = 0; timeBase < protocol::kTimeBaseCount; ++timeBase) {
            for (const bool compare : {false, true}) {
                for (const LaneHoldCase hold :
                     {LaneHoldCase::kLive, LaneHoldCase::kFrozen, LaneHoldCase::kFrozenLongerSpan,
                      LaneHoldCase::kFrozenShorterSpan}) {
                    const auto base = static_cast<protocol::TimeBase>(timeBase);
                    const bool spanChange = hold == LaneHoldCase::kFrozenLongerSpan ||
                                            hold == LaneHoldCase::kFrozenShorterSpan;
                    if (spanChange && base != protocol::TimeBase::kBeats) {
                        continue; // Only a sweep is built again from the held audio.
                    }
                    cases.push_back({.channel = static_cast<protocol::ChannelView>(channel),
                                     .timeBase = base,
                                     .compare = compare,
                                     .hold = hold});
                }
            }
        }
    }
    return cases;
}

std::string laneChannelCaseName(const ::testing::TestParamInfo<LaneChannelCase>& info)
{
    constexpr std::array kChannels{"Left", "Right", "Mid", "Side"};
    constexpr std::array kTimeBases{"Trigger", "Beats", "Free"};
    constexpr std::array kHolds{"Live", "Frozen", "FrozenLongerSpan", "FrozenShorterSpan"};
    static_assert(kChannels.size() == protocol::kChannelViewCount);
    static_assert(kTimeBases.size() == protocol::kTimeBaseCount);
    const LaneChannelCase& c = info.param;
    return std::string(kChannels.at(static_cast<std::size_t>(c.channel))) +
           kTimeBases.at(static_cast<std::size_t>(c.timeBase)) + (c.compare ? "Compare" : "") +
           kHolds.at(static_cast<std::size_t>(c.hold));
}

class EveryLaneChannelTest : public LaneChannelTest,
                             public ::testing::WithParamInterface<LaneChannelCase>
{
};

// Every lane shows the chosen channel of its track, this track's included, a mono track its one
// channel, and with Compare on the sum is the sum of that channel: live, frozen (other tracks held
// as that channel, this track as both), and built again from the held audio for another span.
TEST_P(EveryLaneChannelTest, LanesShowTheChosenChannelOfEveryTrack)
{
    const LaneChannelCase& c = GetParam();
    own->settings().set(SettingId::kTimeBase, static_cast<double>(c.timeBase));
    show(own->settings(), c.compare ? Display::kCompare : Display::kMulti);
    setLaneChannel(c.channel);
    if (c.hold == LaneHoldCase::kFrozenShorterSpan) {
        own->settings().set(SettingId::kBeatSpan,
                            static_cast<double>(protocol::BeatSpan::kHalfBar));
    }
    play(48000);
    auto frame = produce();
    ASSERT_TRUE(frame);
    if (c.hold != LaneHoldCase::kLive) {
        analyzer->setFrozen(true);
        ASSERT_TRUE(produce());
        play(2400); // Audio after the freeze must not appear.
        if (c.hold == LaneHoldCase::kFrozenLongerSpan) {
            own->settings().set(SettingId::kBeatSpan,
                                static_cast<double>(protocol::BeatSpan::kQuarterBar));
            analyzer->setColumns(12000);
        } else if (c.hold == LaneHoldCase::kFrozenShorterSpan) {
            own->settings().set(SettingId::kBeatSpan,
                                static_cast<double>(protocol::BeatSpan::kEighthBar));
        } else {
            analyzer->setColumns(7999); // Forces a frame.
        }
        frame = produce();
        ASSERT_TRUE(frame);
    }
    EXPECT_EQ(frame->has(FrameFlag::kFrozen), c.hold != LaneHoldCase::kLive);
    expectLanes(*frame, c.channel, c.compare);
    EXPECT_EQ(frame->readoutView, c.channel);
    EXPECT_EQ(frame->triggerView, c.channel);
    // This track's level, steady: the Meter reads the lane channel it names.
    const float level = std::abs(channelOf(c.channel, 0.5f, 0.25f));
    EXPECT_NEAR(frame->peak, level, 1e-6f) << "the Meter's peak, on the lane channel";
    EXPECT_NEAR(frame->rms, level, 1e-6f) << "the Meter's RMS, on the lane channel";
}

INSTANTIATE_TEST_SUITE_P(Lanes, EveryLaneChannelTest, ::testing::ValuesIn(everyLaneChannelCase()),
                         laneChannelCaseName);

// A channel chosen live redraws every lane in the next frame, with no new audio needed for what is
// on screen: a sweep's lanes are built again, a free-running window's rolled columns, and the
// sum's, reduced again.
TEST_F(LaneChannelTest, SwitchingChannelRedrawsLanesAtOnce)
{
    for (std::size_t timeBase = 0; timeBase < protocol::kTimeBaseCount; ++timeBase) {
        for (const bool compare : {false, true}) {
            SCOPED_TRACE(::testing::Message()
                         << "time base " << timeBase << ", compare " << compare);
            own->settings().set(SettingId::kTimeBase, static_cast<double>(timeBase));
            show(own->settings(), compare ? Display::kCompare : Display::kMulti);
            setLaneChannel(protocol::ChannelView::kLeft);
            play(48000);
            const auto before = produce();
            ASSERT_TRUE(before);
            expectLanes(*before, protocol::ChannelView::kLeft, compare);
            play(480);
            setLaneChannel(protocol::ChannelView::kRight);
            const auto after = produce();
            ASSERT_TRUE(after);
            expectLanes(*after, protocol::ChannelView::kRight, compare);
        }
    }
}

// A channel chosen while frozen redraws this track's lane from its hold, which holds both its
// channels, and leaves the other tracks' lanes empty until the display resumes: they were held as
// the channel chosen before. A mono track's lane stays, since every view reads its one channel.
// Compare then sums what is drawn and shows no match measured on the channel before.
// A free-running window longer than the columns keeps each lane's columns and the sum's as it
// rolls; a channel chosen live reduces them all again, so that the next frame shows no column of
// the old channel.
TEST_F(LaneChannelTest, SwitchingChannelReducesRolledColumnsAgain)
{
    own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kFree));
    own->settings().set(SettingId::kFreeSpan, 1.0);
    analyzer->setColumns(1000); // Fewer columns than samples: min/max pairs that roll.
    for (const bool compare : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "compare " << compare);
        show(own->settings(), compare ? Display::kCompare : Display::kMulti);
        // Every value of every lane, min and max alike: each track's level is steady.
        const auto expectRolled = [&](protocol::ChannelView channel) {
            play(480);
            const auto frame = produce();
            ASSERT_TRUE(frame);
            ASSERT_EQ(frame->mode, FrameMode::kMinMax);
            const std::vector<float> expected = expectedLanes(channel, compare);
            ASSERT_EQ(frame->laneCount, expected.size());
            const std::size_t values = std::size_t{2} * frame->pointCount;
            for (std::size_t index = 0; index < expected.size(); ++index) {
                const auto begin =
                    frame->data.begin() + static_cast<std::ptrdiff_t>(index * values);
                EXPECT_EQ(std::vector<float>(begin, begin + static_cast<std::ptrdiff_t>(values)),
                          std::vector<float>(values, expected[index]))
                    << "lane " << index;
            }
        };
        setLaneChannel(protocol::ChannelView::kLeft);
        play(96000);
        expectRolled(protocol::ChannelView::kLeft);
        setLaneChannel(protocol::ChannelView::kRight);
        expectRolled(protocol::ChannelView::kRight);
    }
}

// A mono track's lane shows its one channel whatever is chosen, so it stays as drawn when the
// channel changes, live or frozen: with a sweep longer than the capture (four bars at 20 BPM are
// 48 s), drawing it again would leave what the capture no longer holds blank.
TEST_F(LaneChannelTest, AMonoLaneStaysWholeWhenTheChannelChanges)
{
    own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kFourBars));
    tempo = 20.0;
    numerator = 4;
    analyzer->setColumns(1000);
    for (int chunk = 0; chunk < 55; ++chunk) { // 55 s with frames: more than a whole pass.
        play(48000);
        ASSERT_TRUE(produce());
    }
    const auto expectMonoWhole = [&](const char* when) {
        const auto frame = produce();
        ASSERT_TRUE(frame);
        ASSERT_EQ(frame->mode, FrameMode::kMinMax);
        ASSERT_EQ(frame->laneCount, 3);
        const std::size_t values = std::size_t{2} * frame->pointCount;
        const auto begin = frame->data.begin() + static_cast<std::ptrdiff_t>(2 * values);
        EXPECT_EQ(std::vector<float>(begin, begin + static_cast<std::ptrdiff_t>(values)),
                  std::vector<float>(values, 0.125f))
            << when;
    };
    setLaneChannel(protocol::ChannelView::kSide);
    expectMonoWhole("live");
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    setLaneChannel(protocol::ChannelView::kLeft);
    expectMonoWhole("frozen");
}

TEST_F(LaneChannelTest, AChannelChosenWhileFrozenRedrawsThisTrackAndEmptiesTheOthers)
{
    for (std::size_t timeBase = 0; timeBase < protocol::kTimeBaseCount; ++timeBase) {
        for (const bool compare : {false, true}) {
            SCOPED_TRACE(::testing::Message()
                         << "time base " << timeBase << ", compare " << compare);
            own->settings().set(SettingId::kTimeBase, static_cast<double>(timeBase));
            own->settings().set(SettingId::kBeatSpan,
                                static_cast<double>(protocol::BeatSpan::kEighthBar));
            show(own->settings(), compare ? Display::kCompare : Display::kMulti);
            setLaneChannel(protocol::ChannelView::kMid);
            analyzer->setColumns(8000);
            play(48000);
            ASSERT_TRUE(produce());
            analyzer->setFrozen(true);
            ASSERT_TRUE(produce());
            play(2400);
            setLaneChannel(protocol::ChannelView::kSide);
            const std::vector<float> side = expectedLanes(protocol::ChannelView::kSide, false);
            const auto expectFrozen = [&](const DecodedFrame& frame) {
                EXPECT_TRUE(frame.has(FrameFlag::kFrozen));
                ASSERT_EQ(frame.laneCount, compare ? 4u : 3u);
                EXPECT_EQ(frame.readoutView, protocol::ChannelView::kSide);
                const std::vector<float> silent(frame.pointCount, 0.0f);
                EXPECT_EQ(lane(frame, 0), std::vector<float>(frame.pointCount, side[0]))
                    << "this track, redrawn on Side";
                EXPECT_EQ(lane(frame, 1), silent) << "held as Mid: empty";
                EXPECT_EQ(lane(frame, 2), std::vector<float>(frame.pointCount, side[2]))
                    << "the mono track's one channel";
                if (compare) {
                    EXPECT_EQ(lane(frame, 3),
                              std::vector<float>(frame.pointCount, side[0] + side[2]))
                        << "the sum of what is drawn";
                }
            };
            // Back on the channel held: every lane as held.
            const auto expectHeld = [&] {
                setLaneChannel(protocol::ChannelView::kMid);
                const auto held = produce();
                ASSERT_TRUE(held);
                EXPECT_TRUE(held->has(FrameFlag::kFrozen));
                expectLanes(*held, protocol::ChannelView::kMid, compare);
            };
            auto frame = produce();
            ASSERT_TRUE(frame);
            expectFrozen(*frame);
            // With Compare on, a frame follows for each track's match as it is searched, one a
            // frame, the picture as it was.
            for (int step = 0; compare && step < 4; ++step) {
                const auto results = produce();
                if (!results) {
                    break;
                }
                expectFrozen(*results);
            }
            EXPECT_FALSE(produce()) << "nothing changed since: no frame drawn again";
            expectHeld();
            if (timeBase == static_cast<std::size_t>(protocol::TimeBase::kBeats)) {
                // A longer span after the choice, then before it: built again from the holds.
                setLaneChannel(protocol::ChannelView::kSide);
                ASSERT_TRUE(produce());
                own->settings().set(SettingId::kBeatSpan,
                                    static_cast<double>(protocol::BeatSpan::kQuarterBar));
                analyzer->setColumns(12000);
                frame = produce();
                ASSERT_TRUE(frame);
                expectFrozen(*frame);
                expectHeld();
                setLaneChannel(protocol::ChannelView::kSide);
                frame = produce();
                ASSERT_TRUE(frame);
                expectFrozen(*frame);
                expectHeld();
                own->settings().set(SettingId::kBeatSpan,
                                    static_cast<double>(protocol::BeatSpan::kEighthBar));
            }
            setLaneChannel(protocol::ChannelView::kSide);

            analyzer->setFrozen(false);
            play(4800);
            analyzer->setColumns(8001); // Forces a frame.
            const auto live = produce();
            ASSERT_TRUE(live);
            EXPECT_FALSE(live->has(FrameFlag::kFrozen));
            expectLanes(*live, protocol::ChannelView::kSide, compare);
        }
    }
}

class CropLaneChannelTest : public LaneChannelTest,
                            public ::testing::WithParamInterface<protocol::ChannelView>
{
};

// Frozen during a sweep's first pass, a shorter span crops lanes still filling in: each shows that
// span built again from its hold, in the lane channel, this track's from all its channels.
TEST_P(CropLaneChannelTest, CropsLanesStillFillingInOnTheLaneChannel)
{
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kHalfBar));
    setLaneChannel(GetParam());
    play(13440); // Part of the first half-bar cycle: the sweeps are still filling in.
    ASSERT_TRUE(produce());
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kEighthBar));
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kFrozen));
    const std::vector<float> expected = expectedLanes(GetParam(), false);
    ASSERT_EQ(frame->laneCount, expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        std::vector<float> shown = lane(*frame, index);
        shown.pop_back(); // The point beyond the right edge, past the crop.
        EXPECT_EQ(shown, std::vector<float>(shown.size(), expected[index])) << "lane " << index;
    }
}

std::vector<protocol::ChannelView> everyChannel()
{
    std::vector<protocol::ChannelView> channels;
    channels.reserve(protocol::kChannelViewCount);
    for (std::size_t channel = 0; channel < protocol::kChannelViewCount; ++channel) {
        channels.push_back(static_cast<protocol::ChannelView>(channel));
    }
    return channels;
}

std::string channelName(const ::testing::TestParamInfo<protocol::ChannelView>& info)
{
    constexpr std::array kChannels{"Left", "Right", "Mid", "Side"};
    static_assert(kChannels.size() == protocol::kChannelViewCount);
    return kChannels.at(static_cast<std::size_t>(info.param));
}

INSTANTIATE_TEST_SUITE_P(Lanes, CropLaneChannelTest, ::testing::ValuesIn(everyChannel()),
                         channelName);

// Multi triggers on this track's lane channel: a crossing on its left channel alone is not there
// on Right, and is found on Left.
// After a tempo change too small to resize the sweep, the images keep their length; a channel
// chosen while frozen redraws this track's lane at the sweep's new one, and the mono track's lane,
// which stays, with it, so that it is still drawn.
TEST_F(LaneChannelTest, AChannelChosenWhileFrozenKeepsTheLanesLengthAfterASmallTempoChange)
{
    own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    play(48000);
    ASSERT_TRUE(produce());
    tempo = 120.06; // 0.05% faster: the sweep keeps its length.
    play(9600);
    ASSERT_TRUE(produce());
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    setLaneChannel(protocol::ChannelView::kSide);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    const std::vector<float> side = expectedLanes(protocol::ChannelView::kSide, false);
    ASSERT_EQ(frame->laneCount, 3);
    EXPECT_EQ(lane(*frame, 0), std::vector<float>(frame->pointCount, side[0]))
        << "this track, redrawn on Side";
    EXPECT_EQ(lane(*frame, 2), std::vector<float>(frame->pointCount, side[2]))
        << "the mono track's lane stays";
}

TEST_F(LaneChannelTest, TriggersOnTheLaneChannel)
{
    // A step up on the left channel only, every 4800 samples.
    tracks.front().second = [](std::uint64_t sample) {
        return sample % 4800 < 2400 ? -0.5f : 0.5f;
    };
    rightChannels.insert_or_assign(own.get(), [](std::uint64_t) { return -0.25f; });
    own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kTrigger));
    own->settings().set(SettingId::kTriggerMode,
                        static_cast<double>(protocol::TriggerMode::kNormal));
    for (const auto channel : {protocol::ChannelView::kRight, protocol::ChannelView::kLeft}) {
        SCOPED_TRACE(::testing::Message() << "channel " << static_cast<int>(channel));
        setLaneChannel(channel);
        play(48000);
        const auto frame = produce();
        const bool triggered = frame && frame->has(FrameFlag::kTriggered);
        EXPECT_EQ(triggered, channel == protocol::ChannelView::kLeft);
    }
}

// A track shown while the display is frozen, in every time base, mono or stereo.
struct FrozenTick
{
    protocol::TimeBase timeBase;
    bool mono;
};

class FrozenTickTest : public MultiTrackTest, public ::testing::WithParamInterface<FrozenTick>
{
protected:
    void SetUp() override
    {
        MultiTrackTest::SetUp();
        own->settings().set(SettingId::kTimeBase, static_cast<double>(GetParam().timeBase));
        own->settings().set(SettingId::kFreeSpan, 0.1);
        own->settings().set(SettingId::kTriggerSpan, 0.1);
        tracks.front().second = hostTime;
    }

    std::shared_ptr<Engine> other(Signal signal, bool shown)
    {
        return GetParam().mono ? joinMono(std::move(signal), shown)
                               : joinWith(std::move(signal), shown);
    }

    static float loudest(const std::vector<float>& values)
    {
        float result = 0.0f;
        for (const float value : values) {
            result = std::max(result, std::abs(value));
        }
        return result;
    }

    // The frame after a change that draws one, or after forcing one.
    DecodedFrame frameNow()
    {
        auto frame = produce();
        if (!frame) {
            analyzer->setColumns(--columns); // Forces a frame.
            frame = produce();
        }
        EXPECT_TRUE(frame);
        return frame.value_or(DecodedFrame{});
    }

    std::size_t columns = 8000;
};

// A track ticked while Multi is frozen was not held at the freeze: what it has now is later
// audio, which would read as part of the frozen moment. Its lane is empty until the display
// resumes, also when it is unticked and ticked again; the lanes held at the freeze stay.
TEST_P(FrozenTickTest, DrawsATrackTickedWhileFrozenEmptyUntilResumed)
{
    join(3.0f);
    const auto late = other([](std::uint64_t) { return 2.0f; }, false);
    play(9600);
    ASSERT_TRUE(produce());
    analyzer->setFrozen(true);
    const DecodedFrame held = frameNow();
    ASSERT_EQ(held.laneCount, 2);
    play(2400);

    analyzer->setShown({idOf(tracks[1].first), idOf(late)});
    DecodedFrame frame = frameNow();
    ASSERT_TRUE(frame.has(FrameFlag::kFrozen));
    ASSERT_EQ(frame.laneCount, 3);
    EXPECT_EQ(lane(frame, 0), lane(held, 0)) << "this track's lane is as held";
    EXPECT_EQ(lane(frame, 1), lane(held, 1)) << "a lane held at the freeze is as held";
    EXPECT_EQ(loudest(lane(frame, 2)), 0.0f) << "ticked while frozen: empty";

    analyzer->setShown({idOf(tracks[1].first)});
    frame = frameNow();
    ASSERT_EQ(frame.laneCount, 2);
    analyzer->setShown({idOf(tracks[1].first), idOf(late)});
    frame = frameNow();
    ASSERT_EQ(frame.laneCount, 3);
    EXPECT_EQ(loudest(lane(frame, 2)), 0.0f) << "ticked again while frozen: still empty";

    analyzer->setFrozen(false);
    play(9600);
    frame = frameNow();
    ASSERT_FALSE(frame.has(FrameFlag::kFrozen));
    ASSERT_EQ(frame.laneCount, 3);
    EXPECT_EQ(loudest(lane(frame, 2)), 2.0f) << "live again, it is drawn";

    // Frozen again with the track shown, it is held like the others.
    analyzer->setFrozen(true);
    frame = frameNow();
    play(2400);
    frame = frameNow();
    ASSERT_EQ(frame.laneCount, 3);
    EXPECT_EQ(loudest(lane(frame, 2)), 2.0f) << "shown before this freeze: held";
}

// Frozen in Single, then Multi: every lane is new, but none was ticked while Multi was frozen.
// This track's lane and the ticked tracks' are drawn from the audio held, not empty.
TEST_P(FrozenTickTest, KeepsTheFrozenLanesWhenMultiFollowsAFrozenSingle)
{
    other(hostTime, true);
    other(hostTime, true);
    show(own->settings(), Display::kSingle);
    play(9600);
    ASSERT_TRUE(produce());
    analyzer->setFrozen(true);
    (void)frameNow();
    const auto frozenAt = static_cast<float>(hostSample);
    play(4800);
    show(own->settings(), Display::kMulti);
    const DecodedFrame frame = frameNow();
    ASSERT_TRUE(frame.has(FrameFlag::kFrozen));
    ASSERT_EQ(frame.laneCount, 3);
    EXPECT_GT(loudest(lane(frame, 0)), 0.0f) << "this track's lane is drawn";
    if (GetParam().timeBase != protocol::TimeBase::kBeats) {
        // Trigger and Free hold the audio of the freeze; a Beats lane first held now holds its
        // newest audio, as before this view could be frozen without lanes.
        EXPECT_LT(loudest(lane(frame, 0)), frozenAt) << "from before the freeze";
    }
    EXPECT_EQ(lane(frame, 1), lane(frame, 0)) << "a ticked track shows the same moments";
    EXPECT_EQ(lane(frame, 2), lane(frame, 0));
}

std::vector<FrozenTick> frozenTicks()
{
    std::vector<FrozenTick> cases;
    for (std::size_t timeBase = 0; timeBase < protocol::kTimeBaseCount; ++timeBase) {
        for (const bool mono : {false, true}) {
            cases.push_back({.timeBase = static_cast<protocol::TimeBase>(timeBase), .mono = mono});
        }
    }
    return cases;
}

INSTANTIATE_TEST_SUITE_P(
    EveryTimeBase, FrozenTickTest, ::testing::ValuesIn(frozenTicks()),
    [](const ::testing::TestParamInfo<FrozenTick>& info) {
        return std::string(
                   protocol::kTimeBaseNames[static_cast<std::size_t>(info.param.timeBase)]) +
               (info.param.mono ? "Mono" : "Stereo");
    });

// The Compare view: the tracks shown, with their sum or difference. Tracks carry
// deterministic noise of the host time, so a track can be this one's signal inverted, delayed, or
// unrelated.
float noiseAt(std::uint64_t sample, std::uint64_t seed)
{
    std::uint64_t x = sample * 0x9E3779B97F4A7C15ULL + seed * 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 30U;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27U;
    return static_cast<float>(x >> 40U) / static_cast<float>(1U << 24U) - 0.5f;
}

class CompareTest : public MultiTrackTest
{
protected:
    void SetUp() override
    {
        MultiTrackTest::SetUp();
        show(own->settings(), Display::kCompare);
        tracks.front().second = [](std::uint64_t sample) { return noiseAt(sample, 1); };
    }

    struct Match
    {
        float correlation = 0.0f;
        float offset = 0.0f;
        float polarity = 0.0f;
        [[nodiscard]] bool inverted() const { return polarity < 0.0f; }
    };

    // A track's match against this track, after the lanes (the tracks and their sum).
    static Match match(const DecodedFrame& frame, std::size_t track)
    {
        const std::size_t perPoint = frame.mode == FrameMode::kMinMax ? 2 : 1;
        const std::size_t at = std::size_t{frame.laneCount} * frame.pointCount * perPoint +
                               track * protocol::kMatchValues;
        return {.correlation = frame.data.at(at),
                .offset = frame.data.at(at + 1),
                .polarity = frame.data.at(at + 2)};
    }

    float sumGain() const { return get<float>(analyzerBytes, FrameHeader::kSumGainOffset); }

    static float loudest(const std::vector<float>& values)
    {
        float result = 0.0f;
        for (const float value : values) {
            result = std::max(result, std::abs(value));
        }
        return result;
    }
};

// Compare takes every track shown, with no choice of its own: the sum adds them all, the
// difference takes them all from this track, and each has its match.
TEST_F(CompareTest, ComparesEveryShownTrack)
{
    const auto inverted = joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    const auto other = joinWith([](std::uint64_t sample) { return noiseAt(sample, 2); });
    play(9600);
    // One match is searched per frame: a frame each.
    ASSERT_TRUE(produce());
    play(480);
    auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 4) << "the three tracks and the sum";
    ASSERT_EQ(frame->data.size(), std::size_t{4} * frame->pointCount + 3 * protocol::kMatchValues);
    EXPECT_TRUE(frame->has(FrameFlag::kCompared));
    const std::vector<float> unrelated = lane(*frame, 2);
    std::vector<float> sum = lane(*frame, 3);
    for (std::size_t i = 0; i < sum.size(); ++i) {
        ASSERT_NEAR(sum[i], unrelated[i], 1e-5f) << "this track and its inverted copy cancel";
    }
    EXPECT_TRUE(match(*frame, 1).inverted());
    EXPECT_NEAR(match(*frame, 1).correlation, -1.0f, 1e-4f);
    EXPECT_NEAR(match(*frame, 2).correlation, 0.0f, 0.05f) << "compared too, and unrelated";
    EXPECT_EQ(match(*frame, 2).polarity, 0.0f);

    const LaneSet lanes = analyzer->laneSet();
    ASSERT_EQ(lanes.lanes.size(), 3u);
    EXPECT_TRUE(lanes.lanes[0].own);
    EXPECT_EQ(lanes.lanes[1].id, idOf(inverted));
    EXPECT_EQ(lanes.lanes[2].id, idOf(other));

    // The difference, the tracks as recorded: this track minus both others.
    own->settings().set(SettingId::kAlign, static_cast<double>(protocol::Toggle::kOff));
    own->settings().set(SettingId::kCompareLane,
                        static_cast<double>(protocol::CompareLane::kDifference));
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 4);
    const std::vector<float> mine = lane(*frame, 0);
    const std::vector<float> flipped = lane(*frame, 1);
    const std::vector<float> third = lane(*frame, 2);
    const std::vector<float> difference = lane(*frame, 3);
    for (std::size_t i = 0; i < difference.size(); ++i) {
        ASSERT_NEAR(difference[i], mine[i] - flipped[i] - third[i], 1e-5f);
    }
}

TEST_F(CompareTest, SumsTheTracksShownAndNoOther)
{
    joinWith([](std::uint64_t sample) { return noiseAt(sample, 1); });
    const auto unrelated = joinWith([](std::uint64_t sample) { return noiseAt(sample, 2); });
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); }, false);
    play(9600);
    // One match is searched per frame: a frame each.
    ASSERT_TRUE(produce());
    play(480);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 4);
    const std::vector<float> ownTrack = lane(*frame, 0);
    const std::vector<float> other = lane(*frame, 2);
    const std::vector<float> sum = lane(*frame, 3);
    for (std::size_t i = 0; i < sum.size(); ++i) {
        ASSERT_NEAR(sum[i], 2.0f * ownTrack[i] + other[i], 1e-5f)
            << "the inverted track, not shown, is left out";
    }
    // Three equal levels, two of them alike: 10 log10(5 / 3).
    EXPECT_NEAR(sumGain(), 2.2f, 0.2f);
    EXPECT_NEAR(match(*frame, 1).correlation, 1.0f, 1e-4f);
    EXPECT_EQ(match(*frame, 1).polarity, 1.0f);
    EXPECT_NEAR(match(*frame, 2).correlation, 0.0f, 0.05f);
    EXPECT_EQ(match(*frame, 2).polarity, 0.0f) << "unrelated: no clear match";
    EXPECT_TRUE(std::isnan(match(*frame, 2).offset)) << "unrelated: no offset";
}

// Compare measures the lane channel: a track equal to this one on the left and inverted on the
// right matches it on Left and matches it inverted on Right, the sum reinforcing on one and
// cancelling on the other. Right after a switch nothing measured on the old channel is shown.
TEST_F(CompareTest, FollowsTheLaneChannel)
{
    joinStereo([](std::uint64_t sample) { return noiseAt(sample, 1); },
               [](std::uint64_t sample) { return -noiseAt(sample, 1); });
    own->settings().set(SettingId::kLaneChannel, static_cast<double>(protocol::ChannelView::kLeft));
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_NEAR(match(*frame, 1).correlation, 1.0f, 1e-4f);
    EXPECT_GT(sumGain(), 2.0f) << "a copy reinforces";

    own->settings().set(SettingId::kLaneChannel,
                        static_cast<double>(protocol::ChannelView::kRight));
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    const float switched = match(*frame, 1).correlation;
    EXPECT_TRUE(std::isnan(switched) || switched < -0.99f) << "never Left's match";
    EXPECT_TRUE(std::isnan(sumGain()) || sumGain() < -60.0f) << "never Left's gain";
    EXPECT_LT(loudest(lane(*frame, 2)), 1e-6f) << "the inverted copy cancels in the sum";
    for (int step = 0; step < 10 && std::isnan(match(*frame, 1).correlation); ++step) {
        play(480);
        frame = produce();
        ASSERT_TRUE(frame);
    }
    EXPECT_NEAR(match(*frame, 1).correlation, -1.0f, 1e-4f);
    EXPECT_TRUE(match(*frame, 1).inverted());
}

// Frozen, the summing gain is measured from the audio held, the other tracks' as the lane channel
// alone: a track with this one's channels swapped has the same Mid but the opposite Side, so on
// Side the two cancel, frozen as live (where Mid would reinforce).
TEST_F(CompareTest, MeasuresTheSameGainFrozenOnTheLaneChannel)
{
    rightChannels.insert_or_assign(own.get(),
                                   [](std::uint64_t sample) { return noiseAt(sample, 2); });
    joinStereo([](std::uint64_t sample) { return noiseAt(sample, 2); },
               [](std::uint64_t sample) { return noiseAt(sample, 1); });
    own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kTrigger));
    own->settings().set(SettingId::kTriggerSpan, 0.1);
    own->settings().set(SettingId::kLaneChannel, static_cast<double>(protocol::ChannelView::kSide));
    play(48000);
    ASSERT_TRUE(produce());
    for (int step = 0; step < 20 && std::isnan(sumGain()); ++step) {
        play(480);
        ASSERT_TRUE(produce());
    }
    ASSERT_LT(sumGain(), -60.0f) << "opposite Sides cancel";

    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    for (int step = 0; step < 20 && !(sumGain() < -60.0f); ++step) {
        analyzer->setColumns(7999 - step); // Forces a frame.
        ASSERT_TRUE(produce());
    }
    EXPECT_LT(sumGain(), -60.0f) << "measured on the held Sides, not on silence";
}

// Frozen in Beats on a mono track, a channel another track's hold lacks empties its lane, and the
// sum and summing gain leave it out too: here it cancelled this track on Mid, and on Side the sum
// is this track alone, with no gain, the two never sounding together.
TEST_F(CompareTest, LeavesALaneEmptiedWhileFrozenOutOfTheSum)
{
    own->setInputChannels(1);
    joinStereo([](std::uint64_t sample) { return -noiseAt(sample, 1); },
               [](std::uint64_t sample) { return -noiseAt(sample, 1); });
    own->settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    play(48000);
    auto frame = produce();
    ASSERT_TRUE(frame);
    for (int step = 0; step < 20 && std::isnan(sumGain()); ++step) {
        play(480);
        frame = produce();
        ASSERT_TRUE(frame);
    }
    ASSERT_LT(sumGain(), -60.0f) << "an inverted copy cancels on Mid";

    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    own->settings().set(SettingId::kLaneChannel, static_cast<double>(protocol::ChannelView::kSide));
    frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 3);
    EXPECT_LT(loudest(lane(*frame, 1)), 1e-6f) << "held as Mid: empty";
    EXPECT_EQ(lane(*frame, 2), lane(*frame, 0)) << "the sum is this track alone";
    EXPECT_TRUE(std::isnan(sumGain())) << "the two never sound together: no value";
}

// With only this track shown there is nothing to compare, though other instances are listed: no
// sum lane, and the frame says so, which the page tells the user.
TEST_F(CompareTest, HasNoComparisonWithOnlyThisTrackShown)
{
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); }, false);
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 1);
    EXPECT_FALSE(frame->has(FrameFlag::kCompared));

    analyzer->setShown({12345}); // No such track.
    play(480);
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 1);
    EXPECT_FALSE(frame->has(FrameFlag::kCompared));
}

// Sixteen bars at 120 BPM are a 32 s sweep. The other track is this one inverted for the first
// 14 s, then as it is: the match follows the newest 8 s before the playhead, not the whole view.
TEST_F(CompareTest, SearchesTheMatchOverTheNewestPartOfTheView)
{
    numerator = 4;
    constexpr std::uint64_t kFlipAt = std::uint64_t{14} * 48000;
    joinWith([](std::uint64_t sample) {
        return sample < kFlipAt ? -noiseAt(sample, 1) : noiseAt(sample, 1);
    });
    own->settings().set(SettingId::kBeatSpan,
                        static_cast<double>(protocol::BeatSpan::kSixteenBars));
    analyzer->setColumns(1000);
    play(std::uint64_t{24} * 48000);
    // The frames that follow with no more audio, until the match search (spread over a few
    // frames, kMatchSearchWork) has ended.
    auto frame = produce();
    for (int step = 0; step < 16; ++step) {
        if (auto next = produce()) {
            frame = std::move(next);
        }
    }
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 3);
    EXPECT_NEAR(frame->cursor, 0.75f, 1e-3f) << "the playhead at 24 of 32 s";
    EXPECT_EQ(match(*frame, 1).offset, 0.0f);
    EXPECT_NE(match(*frame, 1).polarity, 0.0f) << "related";
    EXPECT_FALSE(match(*frame, 1).inverted());
    EXPECT_NEAR(match(*frame, 1).correlation, 1.0f, 1e-3f);
}

// A change of the view makes every match due again; until each is searched again, one per
// frame, it stays on show.
TEST_F(CompareTest, KeepsMatchesOnShowWhileTheViewChanges)
{
    joinWith([](std::uint64_t sample) { return noiseAt(sample, 1); });
    const auto inverted = joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    play(9600);
    for (int step = 0; step < 3; ++step) {
        play(480);
        ASSERT_TRUE(produce());
    }
    analyzer->setView(0.25, 0.75);
    play(480);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(match(*frame, 1).polarity, 1.0f) << "kept on show while due again";
    EXPECT_TRUE(match(*frame, 2).inverted());
}

// The summing gains come from levels kept per block of each lane and of the sums, so a long view
// is never scanned whole: frame by frame they equal a fresh measurement, also over a zoomed part
// that starts and ends inside blocks.
TEST_F(CompareTest, KeepsGainsInStepWithAFreshMeasurement)
{
    const auto copy = joinWith([](std::uint64_t sample) { return noiseAt(sample, 1); });
    const auto quiet = joinWith([](std::uint64_t sample) { return 0.5f * noiseAt(sample, 2); });
    const auto inverted = joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    analyzer->setView(0.3, 0.6);
    // Frames start before the sweep is fully captured, and a match searched on a sweep still
    // filling is searched again half a second later: play past that, then 100 ms more, so the
    // last frame measures the gains again.
    for (int step = 0; step < 80; ++step) {
        play(480);
        produce();
    }
    // A fresh analyzer searches one match per frame: it gets a few frames, on the same audio,
    // then both measure the gains again after 100 ms more.
    Analyzer fresh(*own, registry);
    fresh.setColumns(8000);
    fresh.setView(0.3, 0.6);
    std::vector<std::byte> bytes;
    for (int step = 0; step < 4; ++step) {
        play(480);
        produce();
        ASSERT_TRUE(fresh.produce(bytes));
    }
    play(4800);
    ASSERT_TRUE(produce());
    ASSERT_TRUE(fresh.produce(bytes));
    const float incremental = sumGain();
    const auto incrementalFixed = get<float>(analyzerBytes, FrameHeader::kFixedGainOffset);
    EXPECT_NEAR(incremental, get<float>(bytes, FrameHeader::kSumGainOffset), 1e-4f);
    EXPECT_NEAR(incrementalFixed, get<float>(bytes, FrameHeader::kFixedGainOffset), 1e-4f);
    // The copy and the inverted copy cancel: the sum is this track plus the quiet one, against
    // four parts of 1, 1, 1/4 and 1 energy. With the fix, the inverted copy adds instead.
    EXPECT_NEAR(incremental, 10.0f * std::log10(1.25f / 3.25f), 0.3f);
    EXPECT_NEAR(incrementalFixed, 10.0f * std::log10(9.25f / 3.25f), 0.3f);
}

TEST_F(CompareTest, PreviewsTheFixForALateTrack)
{
    joinWith([](std::uint64_t sample) { return sample < 37 ? 0.0f : noiseAt(sample - 37, 1); });
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_FLOAT_EQ(match(*frame, 1).offset, 37.0f) << "37 late";
    EXPECT_FALSE(match(*frame, 1).inverted());
    EXPECT_NEAR(get<float>(analyzerBytes, FrameHeader::kFixedGainOffset), 3.0f, 0.1f);

    analyzer->setPreviewFix(true);
    frame = produce();
    ASSERT_TRUE(frame);
    const std::vector<float> a = lane(*frame, 0);
    const std::vector<float> sum = lane(*frame, 2);
    // The sweep's seam at the playhead joins two cycles; a shifted track crosses it there.
    const auto seam = static_cast<std::ptrdiff_t>(frame->cursor * static_cast<float>(a.size()));
    for (std::size_t i = 0; i + 37 < a.size(); ++i) {
        if (std::abs(static_cast<std::ptrdiff_t>(i) - seam) <= 37) {
            continue;
        }
        ASSERT_NEAR(sum[i], 2.0f * a[i], 1e-5f) << "lined up, the track doubles this one";
    }
}

// With the fix previewed, a part shifted by its match is silent where its shift reads off the
// sweep, so the sum has no neighbours past the sweep's ends: within a reach of each end its points
// lie on the line between its samples, not on a wave read from the track's unshifted audio round
// the wrap. (The playhead's join is left out: it is straight on its own account.)
TEST_F(CompareTest, DrawsAPreviewedSumStraightAtTheSweepsEnds)
{
    joinWith([](std::uint64_t sample) { return sample < 37 ? 0.0f : noiseAt(sample - 37, 1); });
    play(9600);
    ASSERT_TRUE(produce());
    analyzer->setPreviewFix(true);
    ASSERT_TRUE(produce());
    const DecodedFrame frame = decode(analyzerBytes);
    ASSERT_EQ(frame.mode, FrameMode::kRaw);
    const std::size_t factor = frame.pointsPerSample;
    ASSERT_GT(factor, 1U);
    const std::size_t points = frame.pointCount;
    ASSERT_GE(frame.data.size(), 3 * points) << "two lanes and the sum (then the matches)";
    const std::span<const float> sum(frame.data.data() + (2 * points), points);
    const std::size_t samples = ((points - 1) / factor) + 1;
    const double playhead = frame.cursor * static_cast<double>(samples);
    const auto straight = [&](std::size_t n) {
        const float from = sum[n * factor];
        const float to = sum[(n + 1) * factor];
        for (std::size_t phase = 1; phase < factor; ++phase) {
            const float line =
                from + ((to - from) * static_cast<float>(phase) / static_cast<float>(factor));
            if (std::abs(sum[(n * factor) + phase] - line) > 1e-5f) {
                return false;
            }
        }
        return true;
    };
    const std::size_t reach = kReconstructionReach - 2;
    for (std::size_t n = 0; n < reach; ++n) {
        for (const std::size_t gap : {n, samples - 2 - n}) {
            if (std::abs((static_cast<double>(gap) + 0.5) - playhead) <
                static_cast<double>(kReconstructionReach) + 2.0) {
                continue;
            }
            EXPECT_TRUE(straight(gap)) << "gap " << gap << " of " << samples - 1;
        }
    }
}

// Frozen with tracks that joined just before, whose captures hold too little to search a match
// in: each failed search is tried again later, not on every step, so a still view goes idle.
TEST_F(CompareTest, GoesIdleWhenFrozenTracksHoldTooLittleToMatch)
{
    runFree(*own, 0.1);
    play(9600);
    joinWith([](std::uint64_t sample) { return noiseAt(sample, 1); });
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    play(960); // 20 ms: less than the 0.1 s span the match is searched over.
    analyzer->setFrozen(true);
    for (int step = 0; step < 5; ++step) {
        (void)produce(); // The freeze, and a failed search of each track.
    }
    for (int step = 5; step < 20; ++step) {
        EXPECT_FALSE(produce()) << "nothing changes, so frames stop, at step " << step;
    }
}

TEST_F(CompareTest, RefreshesAMatchWhilePlaying)
{
    // In step until host sample 12000, inverted after.
    joinWith([](std::uint64_t sample) {
        return sample < 12000 ? noiseAt(sample, 1) : -noiseAt(sample, 1);
    });
    play(9600);
    auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(match(*frame, 1).polarity, 1.0f);
    play(12000); // The whole quarter-beat sweep is now past the change, but too soon to search.
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(match(*frame, 1).polarity, 1.0f) << "not searched again within 0.5 s";
    play(12480);
    frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(match(*frame, 1).polarity, -1.0f) << "searched again after 0.5 s of audio";
}

TEST_F(CompareTest, KeepsTheSumLaneInStepWithAFreshSum)
{
    joinWith([](std::uint64_t sample) { return sample < 37 ? 0.0f : noiseAt(sample - 37, 1); });
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    analyzer->setColumns(300); // Min/max columns, as on a real screen.
    for (const bool preview : {false, true}) {
        analyzer->setPreviewFix(preview);
        // Frames start before the sweep is captured whole, and a match found then is searched
        // again half a second later: play past that. A fresh analyzer searches one match per
        // frame, so it gets a few frames, on the same audio.
        for (int step = 0; step < 70; ++step) {
            play(480);
            produce();
        }
        Analyzer fresh(*own, registry);
        fresh.setColumns(300);
        fresh.setPreviewFix(preview);
        std::optional<DecodedFrame> frame;
        std::vector<std::byte> bytes;
        for (int step = 0; step < 3; ++step) {
            play(480);
            frame = produce();
            ASSERT_TRUE(fresh.produce(bytes));
        }
        ASSERT_TRUE(frame);
        ASSERT_EQ(frame->mode, FrameMode::kMinMax);
        const DecodedFrame expected = decodeSamples(bytes);
        const std::size_t laneValues = std::size_t{frame->laneCount} * frame->pointCount * 2;
        ASSERT_EQ(expected.laneCount, frame->laneCount);
        EXPECT_EQ(
            std::vector<float>(frame->data.begin(),
                               frame->data.begin() + static_cast<std::ptrdiff_t>(laneValues)),
            std::vector<float>(expected.data.begin(),
                               expected.data.begin() + static_cast<std::ptrdiff_t>(laneValues)))
            << "lanes and sum, frame by frame, equal all at once; preview " << preview;
    }
}

TEST_F(CompareTest, ShowsThisTrackAloneWithoutOtherTracks)
{
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, 1);
    EXPECT_FALSE(frame->has(FrameFlag::kCompared));
}

TEST_F(CompareTest, LeavesALaneForTheSum)
{
    for (std::size_t i = 0; i < kMaxLanes; ++i) {
        join(static_cast<float>(i));
    }
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->laneCount, kMaxLanes);
    const LaneSet lanes = analyzer->laneSet();
    EXPECT_EQ(lanes.lanes.size(), kMaxShownTracks);
}

// Rolling in Seconds mode, the Compare frame keeps each lane's and the sum's columns and reduces
// only those that scrolled in: frame by frame they equal a fresh reduction, with and without the
// fix.
TEST_F(CompareTest, KeepsTheSecondsSumLaneInStepWithAFreshSum)
{
    runFree(*own, 2.0); // 96000 samples: 320 per column.
    joinWith([](std::uint64_t sample) { return sample < 37 ? 0.0f : noiseAt(sample - 37, 1); });
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    analyzer->setColumns(300);
    for (const bool preview : {false, true}) {
        analyzer->setPreviewFix(preview);
        for (int step = 0; step < 70; ++step) {
            play(480);
            produce();
        }
        Analyzer fresh(*own, registry);
        fresh.setColumns(300);
        fresh.setPreviewFix(preview);
        std::optional<DecodedFrame> frame;
        std::vector<std::byte> bytes;
        for (int step = 0; step < 3; ++step) {
            play(480);
            frame = produce();
            ASSERT_TRUE(fresh.produce(bytes));
        }
        ASSERT_TRUE(frame);
        ASSERT_TRUE(frame->has(FrameFlag::kFreeRunning));
        ASSERT_EQ(frame->mode, FrameMode::kMinMax);
        const DecodedFrame expected = decodeSamples(bytes);
        const std::size_t laneValues = std::size_t{frame->laneCount} * frame->pointCount * 2;
        ASSERT_EQ(expected.laneCount, frame->laneCount);
        EXPECT_EQ(
            std::vector<float>(frame->data.begin(),
                               frame->data.begin() + static_cast<std::ptrdiff_t>(laneValues)),
            std::vector<float>(expected.data.begin(),
                               expected.data.begin() + static_cast<std::ptrdiff_t>(laneValues)))
            << "lanes and sum, frame by frame, equal all at once; preview " << preview;
        EXPECT_EQ(match(*frame, 2).polarity, -1.0f) << "the inverted track";
    }
}

// A track ticked while the audio plays joins a sum that is kept from frame to frame: its sweep
// comes all at once, and the sum is summed again over the next frames, not in that one (see
// MatrixTests, CompareSumWork). Once it has, with audio arriving meanwhile, the lanes, the sum's
// columns and its gain are those of a fresh analyzer on the same audio, in Beats and rolling, with
// and without the fix previewed.
class TickedWhilePlaying : public CompareTest, public ::testing::WithParamInterface<bool>
{
};

TEST_P(TickedWhilePlaying, SumsTheNewTrackAsAFreshAnalyzerDoes)
{
    const bool rolling = GetParam();
    if (rolling) {
        runFree(*own, 2.0); // 96000 samples: 320 per column.
    } else {
        // Eight bars of 4/4 at 120 BPM: a 16 s sweep, the longest the capture holds whole at this
        // rate (so a fresh analyzer draws all of it), 768 000 samples of each of three tracks and
        // of two sums: more than one frame sums again.
        numerator = 4;
        own->settings().set(SettingId::kBeatSpan,
                            static_cast<double>(protocol::BeatSpan::kEightBars));
    }
    joinWith([](std::uint64_t sample) { return sample < 37 ? 0.0f : noiseAt(sample - 37, 1); });
    const auto ticked =
        joinWith([](std::uint64_t sample) { return -0.5f * noiseAt(sample, 1); }, false);
    analyzer->setColumns(300);       // Min/max columns, as on a real screen.
    play(std::uint64_t{17} * 48000); // The sweep, full.
    for (const bool preview : {false, true}) {
        analyzer->setShown({idOf(tracks[1].first)});
        analyzer->setPreviewFix(preview);
        for (int step = 0; step < 70; ++step) {
            play(480);
            produce();
        }
        ASSERT_EQ(decodeSamples(analyzerBytes).laneCount, 3) << "two tracks and their sum";
        // Ticked now, while frames go on with new audio in each.
        analyzer->setShown({idOf(tracks[1].first), idOf(ticked)});
        for (int step = 0; step < 70; ++step) {
            play(480);
            produce();
        }
        Analyzer fresh(*own, registry);
        fresh.setColumns(300);
        fresh.setPreviewFix(preview);
        std::optional<DecodedFrame> frame;
        std::vector<std::byte> bytes;
        // A fresh analyzer searches each track's match over a few frames (the window is 8 s):
        // it gets them, on the same audio.
        for (int step = 0; step < 60; ++step) {
            play(480);
            frame = produce();
            ASSERT_TRUE(fresh.produce(bytes));
        }
        ASSERT_TRUE(frame);
        ASSERT_EQ(frame->laneCount, 4) << "three tracks and their sum";
        ASSERT_EQ(frame->mode, FrameMode::kMinMax);
        const DecodedFrame expected = decodeSamples(bytes);
        const std::size_t laneValues = std::size_t{frame->laneCount} * frame->pointCount * 2;
        ASSERT_EQ(expected.laneCount, frame->laneCount);
        EXPECT_EQ(
            std::vector<float>(frame->data.begin(),
                               frame->data.begin() + static_cast<std::ptrdiff_t>(laneValues)),
            std::vector<float>(expected.data.begin(),
                               expected.data.begin() + static_cast<std::ptrdiff_t>(laneValues)))
            << "lanes and sum equal a fresh analyzer's; preview " << preview;
        // The gains are measured every 100 ms: after as much again, both have measured this audio.
        play(4800);
        ASSERT_TRUE(produce());
        ASSERT_TRUE(fresh.produce(bytes));
        EXPECT_NEAR(sumGain(), get<float>(bytes, FrameHeader::kSumGainOffset), 1e-3f)
            << "preview " << preview;
        EXPECT_NEAR(get<float>(analyzerBytes, FrameHeader::kFixedGainOffset),
                    get<float>(bytes, FrameHeader::kFixedGainOffset), 1e-3f)
            << "preview " << preview;
    }
}

INSTANTIATE_TEST_SUITE_P(BeatsAndRolling, TickedWhilePlaying, ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool>& info) {
                             return info.param ? "Rolling" : "Beats";
                         });

// A late track's match comes out alike in both time bases, live and frozen: its offset, its
// polarity and a measured correlation (at no offset, so near 0 for noise this late), as Beats and
// Seconds pack the matches the same way.
TEST_F(CompareTest, MeasuresALateTrackAlikeInBothTimeBases)
{
    joinWith([](std::uint64_t sample) { return sample < 37 ? 0.0f : noiseAt(sample - 37, 1); });
    own->settings().set(SettingId::kFreeSpan, 0.1);
    for (const auto timeBase : {protocol::TimeBase::kBeats, protocol::TimeBase::kFree}) {
        for (const bool frozen : {false, true}) {
            SCOPED_TRACE(std::string(timeBase == protocol::TimeBase::kBeats ? "Beats" : "Free") +
                         (frozen ? ", frozen" : ", live"));
            analyzer->setFrozen(false);
            own->settings().set(SettingId::kTimeBase, static_cast<double>(timeBase));
            play(9600);
            if (frozen) {
                ASSERT_TRUE(produce()) << "measured live before the freeze";
                analyzer->setFrozen(true);
                play(480);
            }
            const auto frame = produce();
            ASSERT_TRUE(frame);
            EXPECT_FLOAT_EQ(match(*frame, 1).offset, 37.0f) << "37 late";
            const float correlation = match(*frame, 1).correlation;
            EXPECT_TRUE(std::isfinite(correlation)) << "measured";
            EXPECT_LE(std::abs(correlation), 1.0f);
            EXPECT_EQ(match(*frame, 1).polarity, 1.0f) << "related, not inverted";
        }
    }
}

// This track has no match in either time base, live and frozen: no correlation or offset (NaN) and
// polarity 0, never a correlation or offset of 0.
TEST_F(CompareTest, SendsNoMatchForThisTrack)
{
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    joinWith([](std::uint64_t sample) { return noiseAt(sample, 2); });
    own->settings().set(SettingId::kFreeSpan, 0.1);
    for (const auto timeBase : {protocol::TimeBase::kBeats, protocol::TimeBase::kFree}) {
        for (const bool frozen : {false, true}) {
            SCOPED_TRACE(std::string(timeBase == protocol::TimeBase::kBeats ? "Beats" : "Free") +
                         (frozen ? ", frozen" : ", live"));
            analyzer->setFrozen(false);
            own->settings().set(SettingId::kTimeBase, static_cast<double>(timeBase));
            play(9600);
            if (frozen) {
                analyzer->setFrozen(true);
                play(480);
            }
            const auto frame = produce();
            ASSERT_TRUE(frame);
            ASSERT_EQ(frame->laneCount, 4);
            EXPECT_TRUE(match(*frame, 1).inverted()) << "the compared track is matched";
            for (const std::size_t track : {std::size_t{0}}) {
                EXPECT_TRUE(std::isnan(match(*frame, track).correlation)) << "track " << track;
                EXPECT_TRUE(std::isnan(match(*frame, track).offset)) << "track " << track;
                EXPECT_EQ(match(*frame, track).polarity, 0.0f) << "track " << track;
            }
        }
    }
}

TEST_F(CompareTest, ComparesInSecondsModeToo)
{
    runFree(*own, 0.1);
    play(3360);
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); }); // Starts later.
    play(9600);
    const auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 3);
    EXPECT_FALSE(frame->has(FrameFlag::kSynced));
    EXPECT_TRUE(match(*frame, 1).inverted());
    EXPECT_LT(sumGain(), -60.0f);
}

// A track that joins has no audio of the view yet: its first search fails, and it is searched again
// soon after its capture holds the view rather than at the next refresh, half a second later.
TEST_F(CompareTest, MeasuresATrackThatJoinsSoonAfterItsAudioArrives)
{
    runFree(*own, 0.1);
    play(9600);
    produce();
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    play(960);
    auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_FALSE(match(*frame, 1).inverted()) << "its capture does not hold the view yet";
    for (int step = 0; step < 12; ++step) { // 0.12 s more.
        play(480);
        if (auto produced = produce()) {
            frame = std::move(produced);
        }
    }
    EXPECT_TRUE(match(*frame, 1).inverted()) << "searched again soon";
    EXPECT_LT(sumGain(), -60.0f) << "an inverted copy cancels";
}

TEST_F(CompareTest, MeasuresTheFixOnRealSamplesInSecondsMode)
{
    // A copy 5 ms late in a 100 ms view: fixed, it sums as identical signals do (+3 dB). At the
    // right edge its shift reaches past the newest audio; summed with that silence it read 2.7 dB.
    runFree(*own, 0.1);
    joinWith([](std::uint64_t sample) { return sample < 240 ? 0.0f : noiseAt(sample - 240, 1); });
    analyzer->setPreviewFix(true);
    play(9600);
    std::optional<DecodedFrame> frame;
    for (int step = 0; step < 80; ++step) {
        play(480);
        if (auto produced = produce()) {
            frame = std::move(produced);
        }
    }
    ASSERT_TRUE(frame);
    EXPECT_EQ(match(*frame, 1).offset, 240.0f);
    EXPECT_NEAR(get<float>(analyzerBytes, FrameHeader::kFixedGainOffset), 3.01f, 0.2f);
}

// In Beats mode, a late copy's fixed gain follows its shift as the delay changes, to 37 samples
// late, in step, and late again: each shift's levels are measured again (over frames, which go on
// until done), none stay pending while the copy is in step, and once frozen the frames stop.
TEST_F(CompareTest, FollowsTheFixAsTheDelayChanges)
{
    std::uint64_t delay = 37;
    joinWith([&delay](std::uint64_t sample) {
        return sample < delay ? 0.0f : noiseAt(sample - delay, 1);
    });
    const double identical = 10.0 * std::log10(2.0);
    for (const std::uint64_t step : {37U, 0U, 37U}) {
        SCOPED_TRACE(step);
        delay = step;
        std::optional<DecodedFrame> frame;
        for (int frames = 0; frames < 100; ++frames) { // A second, a frame every 10 ms.
            play(480);
            if (auto produced = produce()) {
                frame = std::move(produced);
            }
        }
        ASSERT_TRUE(frame);
        EXPECT_EQ(match(*frame, 1).offset, static_cast<float>(step));
        EXPECT_NEAR(get<float>(analyzerBytes, FrameHeader::kFixedGainOffset), identical, 0.01);
    }
    analyzer->setFrozen(true);
    int frames = 0;
    while (produce() && frames < 10) {
        ++frames;
    }
    EXPECT_LT(frames, 10) << "frames stop once frozen and measured";
}

// On a sweep longer than the audio between two matches, the shifted track's levels are measured
// again as soon as its shift changes, not as the playhead rewrites the sweep: the fixed gain
// agrees with an analyzer measuring everything afresh on the same audio. The copy plays 37 samples
// late, then in step at a quarter of the level, then late again; the levels from before the
// in-step part would otherwise stand for it. Both tracks sound in alternate 20 ms bursts, the other
// ones while in step, so that each block's level depends on the part of the song it holds.
TEST_F(CompareTest, MeasuresAShiftedTrackAgainWhenItsShiftChanges)
{
    numerator = 4;
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kFourBars));
    std::uint64_t delay = 37;
    std::uint64_t phase = 0;
    const auto burst = [&phase](std::uint64_t sample) {
        return (sample / 960 + phase) % 2 == 0 ? noiseAt(sample, 1) : 0.0f;
    };
    tracks.front().second = burst;
    joinWith([&](std::uint64_t sample) { return sample < delay ? 0.0f : burst(sample - delay); });
    analyzer->setPreviewFix(true);
    // A frame every 100 ms: one sweep is 8 s.
    const auto playFor = [&](double seconds) {
        std::optional<DecodedFrame> frame;
        for (int step = 0; step < static_cast<int>(seconds * 10.0); ++step) {
            play(4800);
            if (auto produced = produce()) {
                frame = std::move(produced);
            }
        }
        return frame;
    };
    auto frame = playFor(10.0);
    ASSERT_TRUE(frame);
    ASSERT_EQ(match(*frame, 1).offset, 37.0f);
    delay = 0;
    phase = 1;
    frame = playFor(6.0);
    ASSERT_TRUE(frame);
    ASSERT_EQ(match(*frame, 1).offset, 0.0f) << "the in-step part leads the sweep";
    delay = 37;
    phase = 0;
    frame = playFor(6.0);
    ASSERT_TRUE(frame);
    ASSERT_EQ(match(*frame, 1).offset, 37.0f) << "late again over most of the sweep";

    // A fresh analyzer searches one match per frame: it gets a few frames, on the same audio,
    // then both measure the gains again after 100 ms more.
    Analyzer fresh(*own, registry);
    fresh.setColumns(8000);
    fresh.setPreviewFix(true);
    std::vector<std::byte> bytes;
    for (int step = 0; step < 4; ++step) {
        play(480);
        produce();
        ASSERT_TRUE(fresh.produce(bytes));
    }
    play(4800);
    ASSERT_TRUE(produce());
    ASSERT_TRUE(fresh.produce(bytes));
    ASSERT_EQ(match(decodeSamples(bytes), 1).offset, 37.0f);
    EXPECT_NEAR(get<float>(analyzerBytes, FrameHeader::kFixedGainOffset),
                get<float>(bytes, FrameHeader::kFixedGainOffset), 1e-3f);
}

TEST_F(CompareTest, RedrawsAFrozenSecondsFrameWhenTheTracksShownChange)
{
    runFree(*own, 0.1);
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    play(9600);
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    // Freezing makes the match due again: its search goes on over a few frames.
    for (int step = 0; step < 16 && produce(); ++step) {
    }
    ASSERT_FALSE(produce()) << "nothing new while frozen";

    analyzer->setPreviewFix(true);
    ASSERT_TRUE(produce());
    analyzer->setShown({});
    const auto frame = produce();
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->has(FrameFlag::kFrozen));
    EXPECT_EQ(frame->laneCount, 1) << "this track alone";
    EXPECT_FALSE(frame->has(FrameFlag::kCompared)) << "with nothing to compare";
}

// Just after the playhead wraps to the left edge, the match search continues at the right edge,
// where the end of the previous pass is: a snare on beats 2 and 4 and its exact copy stay related
// all round the bar, instead of reading as unrelated while the bar's first beat has no snare.
TEST_F(CompareTest, KeepsAMatchThroughTheCycleStart)
{
    numerator = 4;
    const auto snare = [](std::uint64_t sample) {
        const std::uint64_t beat = (sample / 24000) % 4;
        return (beat == 1 || beat == 3) && sample % 24000 < 4800 ? noiseAt(sample, 1) : 0.0f;
    };
    tracks.front().second = snare;
    joinWith(snare);
    own->settings().set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kOneBar));
    analyzer->setColumns(1000);
    play(std::uint64_t{4} * 48000);
    int frames = 0;
    for (int step = 0; step < 400; ++step) { // Two bars, a frame every 10 ms.
        play(480);
        const auto frame = produce();
        if (!frame) {
            continue;
        }
        ++frames;
        ASSERT_EQ(match(*frame, 1).polarity, 1.0f) << "at playhead " << frame->cursor;
    }
    EXPECT_GT(frames, 300);
}

// When the parts of the sum change, here by the fix previewed while frozen, a long sweep is summed
// again over a few frames, which keep coming until it is done. Thirty-two seconds of two tracks
// take two frames.
TEST_F(CompareTest, SumsALongSweepAgainOverFrames)
{
    numerator = 4;
    joinWith([](std::uint64_t sample) { return -noiseAt(sample, 1); });
    own->settings().set(SettingId::kBeatSpan,
                        static_cast<double>(protocol::BeatSpan::kSixteenBars));
    analyzer->setColumns(1000);
    play(std::uint64_t{33} * 48000);
    for (int step = 0; step < 3; ++step) {
        play(480);
        produce();
    }
    analyzer->setFrozen(true);
    ASSERT_TRUE(produce());
    // Freezing makes the match due again: its search goes on over a few frames.
    for (int step = 0; step < 16 && produce(); ++step) {
    }
    ASSERT_FALSE(produce()) << "nothing new while frozen";

    // Columns of lane `index`: (min, max) pairs.
    const auto columnsOf = [](const DecodedFrame& frame, std::size_t index) {
        const std::size_t values = std::size_t{2} * frame.pointCount;
        const auto begin = frame.data.begin() + static_cast<std::ptrdiff_t>(index * values);
        return std::vector<float>(begin, begin + static_cast<std::ptrdiff_t>(values));
    };
    // The copy is inverted: fixed, the sum is twice this track.
    const auto fixedEverywhere = [&](const DecodedFrame& frame) {
        const std::vector<float> track = columnsOf(frame, 0);
        const std::vector<float> sum = columnsOf(frame, 2);
        for (std::size_t i = 0; i < track.size(); ++i) {
            if (sum[i] != 2.0f * track[i]) {
                return false;
            }
        }
        return true;
    };
    analyzer->setPreviewFix(true);
    auto frame = produce();
    ASSERT_TRUE(frame);
    ASSERT_EQ(frame->laneCount, 3);
    EXPECT_FALSE(fixedEverywhere(*frame)) << "partly summed again";
    frame = produce();
    ASSERT_TRUE(frame) << "frames go on while the sum is redone";
    EXPECT_TRUE(fixedEverywhere(*frame));
    EXPECT_FALSE(produce()) << "and stop once it is done";
}

// The Position setting: where the trigger point sits, and the frame saying where it is.
class TriggerPositionTest : public AnalyzerTest
{
protected:
    void SetUp() override
    {
        AnalyzerTest::SetUp();
        engine.settings().set(SettingId::kChannelViews, 0b0001); // L only.
        analyzer.setColumns(kRawColumns);                        // Raw samples at 20 ms.
    }

    void setPosition(double position)
    {
        engine.settings().set(SettingId::kTriggerPosition, position);
    }

    // Appends `count` samples on both channels holding their index less `edge`: a ramp that rises
    // through 0 at `edge` alone (one rising edge), whose values say which sample each is.
    void writeRampThrough(double edge, std::size_t count)
    {
        std::vector<float> ramp(count);
        const std::uint64_t start = engine.captureRing().writeIndex();
        for (std::size_t i = 0; i < count; ++i) {
            ramp[i] = static_cast<float>(static_cast<double>(start + i) - edge);
        }
        std::array<const float*, 2> channels{ramp.data(), ramp.data()};
        engine.captureRing().write(channels.data(), 2, static_cast<int>(count));
    }

    // Appends a ramp with its edge `before` seconds in and `after` seconds after it.
    double writeEdge(double before, double after)
    {
        const double edge =
            static_cast<double>(engine.captureRing().writeIndex()) + before * kSampleRate - 0.5;
        writeRampThrough(edge, static_cast<std::size_t>((before + after) * kSampleRate));
        return edge;
    }

    // Where the rising zero crossing sits across a raw frame's span (0 at the left edge), read from
    // its points, not from its header.
    static double edgePlace(const DecodedFrame& frame)
    {
        for (std::size_t k = 0; k + 1 < frame.data.size(); ++k) {
            if (frame.data[k] < 0.0f && frame.data[k + 1] >= 0.0f) {
                const double crossing =
                    static_cast<double>(k) + (-frame.data[k]) / (frame.data[k + 1] - frame.data[k]);
                return (crossing - frame.startFraction) / frame.visibleSamples;
            }
        }
        return std::numeric_limits<double>::quiet_NaN();
    }

    // The sample index at a raw frame's left edge, from the ramp's values.
    static double firstShown(const DecodedFrame& frame, double edge)
    {
        return frame.data.front() + edge + frame.startFraction;
    }

    static constexpr double kPlace = 1.5 / kSpanSamples; // A sample and a half of the span.
};

TEST_F(TriggerPositionTest, PutsTheTriggerPointWhereThePositionSaysAndTheFrameSaysSo)
{
    for (const double position : {0.0, 0.1, 0.5, 1.0}) {
        SCOPED_TRACE(position);
        Analyzer fresh(engine);
        fresh.setColumns(kRawColumns);
        setTriggerMode(protocol::TriggerMode::kNormal);
        setPosition(position);
        writeEdge(0.1, 0.1);
        std::vector<std::byte> bytes;
        ASSERT_TRUE(fresh.produce(bytes));
        const DecodedFrame frame = decodeSamples(bytes);
        ASSERT_TRUE(frame.has(FrameFlag::kTriggered));
        EXPECT_NEAR(frame.triggerPosition, position, 1e-6);
        if (position < 1.0) { // At 100% the crossing's later sample lies past the span.
            EXPECT_NEAR(edgePlace(frame), position, kPlace) << "the edge is drawn there";
        }
    }
}

// Untriggered frames (Auto timed out) count time from the Position, as from 10% before it was a
// setting, so the trigger line stays put as Auto goes between triggered and untriggered.
TEST_F(TriggerPositionTest, CarriesThePositionInBothStatesOfAuto)
{
    setPosition(0.3);
    writeEdge(0.1, 0.05);
    const auto triggered = produce();
    ASSERT_TRUE(triggered);
    ASSERT_TRUE(triggered->has(FrameFlag::kTriggered));
    EXPECT_NEAR(triggered->triggerPosition, 0.3, 1e-6);
    writeSilence(0.5); // No edge: Auto times out.
    const auto untriggered = produce();
    ASSERT_TRUE(untriggered);
    ASSERT_FALSE(untriggered->has(FrameFlag::kTriggered));
    EXPECT_NEAR(untriggered->triggerPosition, 0.3, 1e-6);
}

TEST_F(TriggerPositionTest, CarriesNoPositionWhenRunningFreeOrBeforeATempo)
{
    writeSilence(1.0);
    runFree(engine, 0.5);
    const auto free = produce();
    ASSERT_TRUE(free);
    ASSERT_TRUE(free->has(FrameFlag::kFreeRunning));
    EXPECT_TRUE(std::isnan(free->triggerPosition));
    analyzer.setFrozen(true);
    analyzer.setColumns(kRawColumns + 1); // Forces a frame.
    const auto frozen = produce();
    ASSERT_TRUE(frozen);
    EXPECT_TRUE(std::isnan(frozen->triggerPosition)) << "frozen in Free";
    analyzer.setFrozen(false);
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    const auto beats = produce();
    ASSERT_TRUE(beats);
    ASSERT_TRUE(beats->has(FrameFlag::kNoTempo));
    EXPECT_TRUE(std::isnan(beats->triggerPosition)) << "Beats before a tempo";
}

// Frozen, a new Position places the frozen span around the same trigger, as a new span does.
TEST_F(TriggerPositionTest, PlacesAFrozenViewAroundItsTrigger)
{
    setTriggerMode(protocol::TriggerMode::kNormal);
    writeEdge(0.1, 0.1);
    ASSERT_TRUE(produce());
    analyzer.setFrozen(true);
    ASSERT_TRUE(produce());
    for (const double position : {0.5, 1.0, 0.0}) {
        SCOPED_TRACE(position);
        setPosition(position);
        const auto frame = produce();
        ASSERT_TRUE(frame);
        ASSERT_TRUE(frame->has(FrameFlag::kFrozen));
        EXPECT_NEAR(frame->triggerPosition, position, 1e-6);
        if (position < 1.0) {
            EXPECT_NEAR(edgePlace(*frame), position, kPlace);
        }
    }
}

// Frozen right after a Single capture at 100%, little audio is held after the trigger: at 0% the
// span is placed as late as the audio held allows, and the frame says where the trigger then is,
// so the line and labels stay on it. The whole pan reach moves the view, back to the oldest audio
// held.
TEST_F(TriggerPositionTest, SaysWhereAClampedFrozenTriggerIsAndPansAllTheWayBack)
{
    setTriggerMode(protocol::TriggerMode::kSingle);
    setPosition(1.0);
    const double edge = static_cast<double>(engine.captureRing().writeIndex()) + 5.0 * kSampleRate;
    writeRampThrough(edge, static_cast<std::size_t>(5.0 * kSampleRate)); // Up to the edge.
    std::optional<DecodedFrame> captured;
    for (int chunk = 0; chunk < 10 && !captured; ++chunk) {
        writeRampThrough(edge, 48);
        captured = produce();
    }
    ASSERT_TRUE(captured);
    ASSERT_TRUE(captured->has(FrameFlag::kTriggered));
    EXPECT_NEAR(captured->triggerPosition, 1.0, 1e-6);

    setPosition(0.0);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(analyzer.produce(bytes));
    const DecodedFrame clamped = decodeSamples(bytes);
    ASSERT_TRUE(clamped.has(FrameFlag::kFrozen)) << "Single froze on its capture";
    EXPECT_GT(clamped.triggerPosition, 0.9) << "not where the setting asks: too little held";
    EXPECT_NEAR(clamped.triggerPosition, edgePlace(clamped), kPlace) << "where the edge is";

    const auto held = static_cast<double>(engine.captureRing().writeIndex());
    const double reach = get<float>(bytes, FrameHeader::kPanReachOffset);
    analyzer.setPan(reach / 2.0);
    const auto half = produce();
    ASSERT_TRUE(half);
    EXPECT_NEAR(firstShown(clamped, edge) - firstShown(*half, edge), reach / 2.0 * kSampleRate, 1.5)
        << "half the reach moves the view by half of it: no dead zone";
    analyzer.setPan(reach);
    const auto oldest = produce();
    ASSERT_TRUE(oldest);
    EXPECT_NEAR(firstShown(*oldest, edge), held - protocol::kFrozenHoldSeconds * kSampleRate, 1.5)
        << "the whole reach reaches the oldest audio held";
}

// The same with a longer span after a Single capture at the default Position: the trigger point
// stays where the trace has it, not at 10% of the longer span.
TEST_F(TriggerPositionTest, SaysWhereTheTriggerIsWhenALongerFrozenSpanIsClamped)
{
    analyzer.setColumns(6000); // Raw samples at 100 ms.
    setTriggerMode(protocol::TriggerMode::kSingle);
    const double edge = static_cast<double>(engine.captureRing().writeIndex()) + 2.0 * kSampleRate;
    writeRampThrough(edge, static_cast<std::size_t>(2.0 * kSampleRate));
    std::optional<DecodedFrame> captured;
    for (int chunk = 0; chunk < 40 && !captured; ++chunk) {
        writeRampThrough(edge, 48);
        captured = produce();
    }
    ASSERT_TRUE(captured);
    setSpan(engine, 0.1);
    const auto longer = produce();
    ASSERT_TRUE(longer);
    EXPECT_GT(longer->triggerPosition, 0.5) << "clamped to the audio held after the trigger";
    EXPECT_NEAR(longer->triggerPosition, edgePlace(*longer), 1.5 / 4800.0);
}

// A frozen view from an untriggered Auto frame follows the Position, as an untriggered live one
// does, even where too little is held to keep its old place.
TEST_F(TriggerPositionTest, AFrozenUntriggeredViewFollowsThePosition)
{
    setPosition(0.5);
    writeSilence(1.0);
    const auto live = produce();
    ASSERT_TRUE(live);
    ASSERT_FALSE(live->has(FrameFlag::kTriggered));
    analyzer.setFrozen(true);
    ASSERT_TRUE(produce());
    for (const double position : {0.1, 0.0}) {
        SCOPED_TRACE(position);
        setPosition(position);
        const auto frame = produce();
        ASSERT_TRUE(frame);
        EXPECT_NEAR(frame->triggerPosition, position, 1e-6);
    }
}

// Frozen in Free, then Trigger chosen, or frozen before any live frame: the span ends at the right
// edge as before, and time counts from the Position.
TEST_F(TriggerPositionTest, CountsFromThePositionFrozenFromTheRightEdge)
{
    for (const bool fromFree : {true, false}) {
        SCOPED_TRACE(fromFree ? "frozen in Free" : "frozen before a live frame");
        Analyzer fresh(engine);
        fresh.setColumns(kRawColumns);
        setPosition(protocol::kDefaultTriggerPosition);
        writeSilence(1.0);
        std::vector<std::byte> bytes;
        if (fromFree) {
            runFree(engine, 0.5);
            ASSERT_TRUE(fresh.produce(bytes));
        }
        fresh.setFrozen(true);
        (void)fresh.produce(bytes);
        showSpan(engine, 0.02);
        for (const double position : {0.5, 0.1}) {
            SCOPED_TRACE(position);
            setPosition(position);
            ASSERT_TRUE(fresh.produce(bytes));
            const DecodedFrame frame = decodeSamples(bytes);
            ASSERT_TRUE(frame.has(FrameFlag::kFrozen));
            EXPECT_NEAR(frame.triggerPosition, position, 1e-6);
        }
    }
}

// Normal holding its last trace keeps it, with its trigger point, when the Position or span
// changes: the new Position applies from the next trigger.
TEST_F(TriggerPositionTest, KeepsAHeldTraceAndItsTriggerPoint)
{
    setTriggerMode(protocol::TriggerMode::kNormal);
    writeEdge(0.1, 0.1);
    ASSERT_TRUE(produce());
    EXPECT_FALSE(produce()) << "held";
    setPosition(0.5);
    const auto moved = produce();
    ASSERT_TRUE(moved);
    EXPECT_NEAR(moved->triggerPosition, protocol::kDefaultTriggerPosition, 1e-6);
    EXPECT_NEAR(edgePlace(*moved), protocol::kDefaultTriggerPosition, kPlace);
    analyzer.setColumns(4000);
    setSpan(engine, 0.04); // Twice the span, from the same start.
    const auto longer = produce();
    ASSERT_TRUE(longer);
    EXPECT_NEAR(longer->triggerPosition, protocol::kDefaultTriggerPosition / 2.0, 1e-6)
        << "the held trigger, at its place in the longer span";
    EXPECT_NEAR(edgePlace(*longer), longer->triggerPosition, 1.5 / 1920.0);
}

// Normal waiting with nothing triggered yet (switched from Free, or after Auto timed out) shows an
// untriggered window, whose time counts from the Position, whatever it and the span are set to.
TEST_F(TriggerPositionTest, AHeldUntriggeredWindowFollowsThePositionAndSpan)
{
    for (const bool fromFree : {true, false}) {
        SCOPED_TRACE(fromFree ? "from Free" : "from Auto timed out");
        Analyzer fresh(engine);
        fresh.setColumns(4000);
        setPosition(protocol::kDefaultTriggerPosition);
        setSpan(engine, 0.02);
        writeSilence(1.0);
        std::vector<std::byte> bytes;
        if (fromFree) {
            setTriggerMode(protocol::TriggerMode::kNormal);
            runFree(engine, 0.5);
            ASSERT_TRUE(fresh.produce(bytes));
            showSpan(engine, 0.02);
        } else {
            setTriggerMode(protocol::TriggerMode::kAuto);
            ASSERT_TRUE(fresh.produce(bytes));
            ASSERT_FALSE(decodeSamples(bytes).has(FrameFlag::kTriggered));
            setTriggerMode(protocol::TriggerMode::kNormal);
        }
        (void)fresh.produce(bytes);
        setPosition(0.5);
        ASSERT_TRUE(fresh.produce(bytes));
        EXPECT_FALSE(decodeSamples(bytes).has(FrameFlag::kTriggered));
        EXPECT_NEAR(decodeSamples(bytes).triggerPosition, 0.5, 1e-6);
        setSpan(engine, 0.01); // Shorter: a held window holds no audio past its end.
        ASSERT_TRUE(fresh.produce(bytes));
        EXPECT_NEAR(decodeSamples(bytes).triggerPosition, 0.5, 1e-6) << "after a span change";
    }
}

// Multi and Compare show the time window the own track's trigger places (FR-14.4), and say where
// its trigger point is; a Beats sweep of lanes says there is none.
TEST_F(MultiTrackTest, SaysWhereTheOwnTracksTriggerPointIs)
{
    play(9600);
    const auto beats = produce();
    ASSERT_TRUE(beats);
    EXPECT_TRUE(std::isnan(beats->triggerPosition)) << "Beats lanes";
    for (const Display display : {Display::kMulti, Display::kCompare}) {
        SCOPED_TRACE(display == Display::kMulti ? "Multi" : "Compare");
        show(own->settings(), display);
        own->settings().set(SettingId::kTimeBase,
                            static_cast<double>(protocol::TimeBase::kTrigger));
        own->settings().set(SettingId::kTriggerSpan, 0.02);
        own->settings().set(SettingId::kTriggerPosition, 0.5);
        // A ramp through 0 halfway into the next 0.2 s: one rising edge on the own track.
        const double edge = static_cast<double>(hostSample) + 4800.0 - 0.5;
        tracks.front().second = [edge](std::uint64_t sample) {
            return static_cast<float>(static_cast<double>(sample) - edge);
        };
        play(9600);
        const auto frame = produce();
        ASSERT_TRUE(frame);
        ASSERT_TRUE(frame->has(FrameFlag::kTriggered));
        EXPECT_NEAR(frame->triggerPosition, 0.5, 1e-6);
        const std::vector<float> ownLane = lane(*frame, 0);
        const auto at = std::ranges::find_if(ownLane, [](float value) { return value >= 0.0f; });
        ASSERT_NE(at, ownLane.end());
        const double place =
            (static_cast<double>(at - ownLane.begin()) - 0.5 - frame->startFraction) /
            frame->visibleSamples;
        EXPECT_NEAR(place, 0.5, 1.5 / 960.0) << "the own track's edge sits there";
    }
}

} // namespace
} // namespace orizon::engine
