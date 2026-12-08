#include "SampleRates.h"
#include "engine/Engine.h"
#include "engine/MonotonicClock.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

// Engine::recordBlock, what every plugin format's audio callback and every simulated host calls
// once per block: across both sample sizes a host processes in, mono and stereo, every sample rate
// hosts run at, and blocks of no samples, one, and a host's usual 512.

// Whether the compiler checks what ORIZON_NONBLOCKING functions call (-Wfunction-effects), which
// one helper below silences. Nested: only Clang knows __has_warning, and other compilers read the
// whole of an #if line.
#if defined(__clang__)
#if __has_warning("-Wfunction-effects")
#define ORIZON_TEST_SILENCES_FUNCTION_EFFECTS
#endif
#endif

namespace orizon::engine {
namespace {

struct BlockCase
{
    bool doubles = false; // The host processes in 64 bit.
    int channels = 2;
    double rate = 48000.0;
    int length = 512;
};

std::vector<BlockCase> everyBlock(std::initializer_list<int> lengths)
{
    std::vector<BlockCase> cases;
    for (const bool doubles : {false, true}) {
        for (const int channels : {1, 2}) {
            for (const double rate : kSampleRates) {
                for (const int length : lengths) {
                    cases.push_back(
                        {.doubles = doubles, .channels = channels, .rate = rate, .length = length});
                }
            }
        }
    }
    return cases;
}

std::string blockName(const ::testing::TestParamInfo<BlockCase>& info)
{
    const BlockCase& c = info.param;
    return std::string(c.doubles ? "Double" : "Float") + (c.channels == 1 ? "Mono" : "Stereo") +
           std::to_string(static_cast<int>(c.rate)) + "Hz" + std::to_string(c.length) + "Samples";
}

// Sample `index` of a channel, counted from the first ever recorded: exact in a float, different
// in each channel and never the zero of a channel recorded as silence.
float sampleAt(int channel, std::uint64_t index)
{
    return (channel == 0 ? 1.0F : -1.0F) * static_cast<float>(index % 1000 + 1) / 1024.0F;
}

// The bit that flags `channel` silent, as a host sets it.
std::uint64_t flagOf(int channel)
{
    return std::uint64_t{1} << static_cast<unsigned>(channel);
}

// One block of `c`, starting at capture index `first`, as a host hands it to a plugin: recorded
// with the channels of `silent` flagged, stamped as `stamping` says, with the host's position
// read through `readHost`.
template <typename Sample, typename ReadHost>
void recordAs(Engine& engine, const BlockCase& c, std::uint64_t first, std::uint64_t silent,
              BlockStamping stamping, ReadHost& readHost)
{
    std::array<std::vector<Sample>, 2> samples;
    std::array<const Sample*, 2> channels{};
    for (int channel = 0; channel < c.channels; ++channel) {
        auto& buffer = samples.at(static_cast<std::size_t>(channel));
        for (int i = 0; i < c.length; ++i) {
            buffer.push_back(
                static_cast<Sample>(sampleAt(channel, first + static_cast<std::uint64_t>(i))));
        }
        channels.at(static_cast<std::size_t>(channel)) = buffer.data();
    }
    engine.recordBlock(channels.data(), c.channels, silent, c.length, stamping, c.rate, readHost);
}

template <typename ReadHost>
void record(Engine& engine, const BlockCase& c, std::uint64_t first, std::uint64_t silent,
            BlockStamping stamping, ReadHost readHost)
{
    if (c.doubles) {
        recordAs<double>(engine, c, first, silent, stamping, readHost);
    } else {
        recordAs<float>(engine, c, first, silent, stamping, readHost);
    }
}

// A host playing at 120 BPM from `quarterNotes`.
HostTimeline playingAt(double quarterNotes)
{
    return {.playing = true,
            .positionValid = true,
            .quarterNotes = quarterNotes,
            .tempoValid = true,
            .tempo = 120.0};
}

// What the audio thread had recorded when it asked the host for its position.
struct Recorded
{
    std::uint64_t written = 0;
    std::optional<BlockStampValue> stamp;
};

// Read from inside the host's callback. BlockStamp::latest is for threads other than the audio
// thread, so a format's callback must not call it; a test, to see the order of the steps, may.
Recorded recordedIn(const Engine& engine) noexcept ORIZON_NONBLOCKING
{
#ifdef ORIZON_TEST_SILENCES_FUNCTION_EFFECTS
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wfunction-effects"
#endif
    return {.written = engine.captureRing().writeIndex(), .stamp = engine.blockStamp().latest()};
#ifdef ORIZON_TEST_SILENCES_FUNCTION_EFFECTS
#pragma clang diagnostic pop
#endif
}

class RecordedBlock : public ::testing::TestWithParam<BlockCase>
{
};

// The audio a view shows is placed in the bar by the position of the samples it holds: each block
// lands in the capture with its position stamped at its own first sample, and the host is asked
// for that position only once the block and its arrival are recorded, so the time a format's host
// callbacks take never delays the arrival's stamp.
TEST_P(RecordedBlock, KeepsTheCaptureAndTheClockInStep)
{
    const BlockCase c = GetParam();
    const auto length = static_cast<std::uint64_t>(c.length);
    Engine engine;
    engine.prepare(c.rate);
    for (std::uint64_t block = 0; block < 3; ++block) {
        const std::uint64_t first = block * length;
        // The middle block's last channel is flagged silent, its buffer left as it was.
        const std::uint64_t silent = block == 1 ? flagOf(c.channels - 1) : 0;
        const double position = 16.0 + static_cast<double>(block);
        Recorded whenAsked;
        record(engine, c, first, silent, BlockStamping::at(1000 + block, true),
               [&]() noexcept ORIZON_NONBLOCKING {
                   whenAsked = recordedIn(engine);
                   return playingAt(position);
               });

        EXPECT_EQ(whenAsked.written, first + length) << "the block was captured before the host";
        ASSERT_TRUE(whenAsked.stamp.has_value()) << "and its arrival stamped";
        EXPECT_EQ(whenAsked.stamp->index, first + length);
        EXPECT_EQ(whenAsked.stamp->nanos, 1000 + block);

        for (int channel = 0; channel < c.channels; ++channel) {
            std::vector<float> held(length);
            ASSERT_TRUE(engine.captureRing().read(channel, first, held));
            const bool flagged = (silent & flagOf(channel)) != 0;
            for (std::uint64_t i = 0; i < length; ++i) {
                ASSERT_EQ(held[i], flagged ? 0.0F : sampleAt(channel, first + i))
                    << "block " << block << ", channel " << channel << ", sample " << i;
            }
        }
        const MusicalStamp clock = engine.timeline().latest();
        EXPECT_EQ(clock.sampleIndex, first) << "the position is that of the block's first sample";
        EXPECT_EQ(clock.quarterNotes, position);
        EXPECT_TRUE(clock.playing);
    }
}

// A view runs at an even pace only on blocks its host delivers in real time: each block that had
// samples is stamped where it ends with how its host paces it, at the time it arrived (a
// simulated host's own time, for one that keeps its own clock), and a host whose blocks arrive at
// no time stamps none.
TEST_P(RecordedBlock, StampsABlockThatHadSamplesAsItsHostPacesIt)
{
    const BlockCase c = GetParam();
    const auto length = static_cast<std::uint64_t>(c.length);
    const auto host = [] { return playingAt(0.0); };
    for (const bool paced : {true, false}) {
        Engine now;
        now.prepare(c.rate);
        const std::uint64_t before = monotonicNanos();
        record(now, c, 0, 0, BlockStamping::now(paced), host);
        const std::uint64_t after = monotonicNanos();
        const auto arrived = now.blockStamp().latest();
        ASSERT_TRUE(arrived.has_value());
        EXPECT_EQ(arrived->index, length);
        EXPECT_EQ(arrived->paced, paced);
        EXPECT_GE(arrived->nanos, before);
        EXPECT_LE(arrived->nanos, after);

        Engine given;
        given.prepare(c.rate);
        record(given, c, 0, 0, BlockStamping::at(123'456'789, paced), host);
        const auto simulated = given.blockStamp().latest();
        ASSERT_TRUE(simulated.has_value());
        EXPECT_EQ(simulated->index, length);
        EXPECT_EQ(simulated->paced, paced);
        EXPECT_EQ(simulated->nanos, 123'456'789U);
    }
    Engine unstamped;
    unstamped.prepare(c.rate);
    record(unstamped, c, 0, 0, BlockStamping::none(), host);
    EXPECT_EQ(unstamped.captureRing().writeIndex(), length) << "recorded all the same";
    EXPECT_FALSE(unstamped.blockStamp().latest().has_value());
}

INSTANTIATE_TEST_SUITE_P(EveryHost, RecordedBlock, ::testing::ValuesIn(everyBlock({1, 512})),
                         blockName);

class EmptyBlock : public ::testing::TestWithParam<BlockCase>
{
};

// Hosts call with no samples (to flush parameters, or an Audio Unit host's render of no frames):
// nothing is recorded, no arrival is stamped whatever the stamping, and the position stays where
// the last block that had samples put it.
TEST_P(EmptyBlock, ABlockWithNoSamplesMovesNothing)
{
    const BlockCase c = GetParam();
    for (const BlockStamping stamping :
         {BlockStamping::now(true), BlockStamping::at(99, true), BlockStamping::none()}) {
        Engine fresh;
        fresh.prepare(c.rate);
        record(fresh, c, 0, 0, stamping, [] { return playingAt(4.0); });
        EXPECT_EQ(fresh.captureRing().writeIndex(), 0U);
        EXPECT_FALSE(fresh.blockStamp().latest().has_value());

        // After a block that had samples: its stamp and its position stay.
        Engine playing;
        playing.prepare(c.rate);
        BlockCase one = c;
        one.length = 64;
        record(playing, one, 0, 0, BlockStamping::at(7, true), [] { return playingAt(8.0); });
        record(playing, c, 64, 0, stamping, [] { return playingAt(12.0); });
        EXPECT_EQ(playing.captureRing().writeIndex(), 64U);
        const auto arrived = playing.blockStamp().latest();
        ASSERT_TRUE(arrived.has_value());
        EXPECT_EQ(arrived->nanos, 7U);
        EXPECT_EQ(arrived->index, 64U);
        EXPECT_EQ(playing.timeline().latest().sampleIndex, 0U);
        EXPECT_EQ(playing.timeline().latest().quarterNotes, 8.0);
    }
}

INSTANTIATE_TEST_SUITE_P(EveryHost, EmptyBlock, ::testing::ValuesIn(everyBlock({0})), blockName);

} // namespace
} // namespace orizon::engine
