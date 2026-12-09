#include "engine/Reducer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <ostream>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace orizon::engine {
namespace {

using protocol::FrameMode;

std::vector<float> randomSamples(std::size_t count, unsigned seed)
{
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> value(-1.0f, 1.0f);
    std::vector<float> samples(count);
    std::ranges::generate(samples, [&] { return value(random); });
    return samples;
}

// Independent reference: assigns each sample to its column by index, then takes min and max.
std::vector<float> bruteForceMinMax(const std::vector<float>& samples, std::size_t columns)
{
    std::vector<float> minimum(columns, std::numeric_limits<float>::infinity());
    std::vector<float> maximum(columns, -std::numeric_limits<float>::infinity());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        // Sample i belongs to the last column whose start is at or before i.
        std::size_t column = 0;
        while (column + 1 < columns && std::uint64_t{column + 1} * samples.size() / columns <= i) {
            ++column;
        }
        minimum[column] = std::min(minimum[column], samples[i]);
        maximum[column] = std::max(maximum[column], samples[i]);
    }
    std::vector<float> pairs;
    for (std::size_t column = 0; column < columns; ++column) {
        pairs.push_back(minimum[column]);
        pairs.push_back(maximum[column]);
    }
    return pairs;
}

// Every sample lands in its column: each column reaches at least its own samples' extremes (and,
// drawn from the wave between them, may reach beyond: ColumnWaveTests).
TEST(Reducer, CoversEverySampleAcrossSpansAndWidths)
{
    unsigned seed = 1;
    for (std::size_t count : {2U, 3U, 101U, 960U, 1000U, 4801U, 48000U}) {
        for (std::size_t columns : {1U, 2U, 7U, 100U, 640U, 1919U}) {
            if (count <= columns) {
                continue;
            }
            const auto samples = randomSamples(count, seed++);
            std::vector<float> output;
            ASSERT_EQ(reduceToColumns(samples, columns, output), FrameMode::kMinMax);
            const auto expected = bruteForceMinMax(samples, columns);
            for (std::size_t column = 0; column < columns; ++column) {
                ASSERT_LE(output[column * 2], expected[column * 2])
                    << count << " samples, " << columns << " columns, column " << column;
                ASSERT_GE(output[column * 2 + 1], expected[column * 2 + 1])
                    << count << " samples, " << columns << " columns, column " << column;
            }
        }
    }
}

// A sample that is not a number (a broken signal upstream) is left out of its column, wherever it
// falls in it: its first sample, which starts the search, as any other. The rest of the column
// still shows, at least as far as its other samples reach.
TEST(Reducer, LeavesOutSamplesThatAreNotNumbersWhereverTheyFall)
{
    auto samples = randomSamples(4800, 21);
    constexpr std::size_t kColumns = 100; // 48 samples a column.
    for (const std::size_t index : {0U, 480U, 489U, 1000U, 4799U}) {
        samples[index] = std::numeric_limits<float>::quiet_NaN();
    }
    std::vector<float> output;
    ASSERT_EQ(reduceToColumns(samples, kColumns, output), FrameMode::kMinMax);
    const auto expected = bruteForceMinMax(samples, kColumns);
    for (std::size_t column = 0; column < kColumns; ++column) {
        EXPECT_LE(output[column * 2], expected[column * 2]) << column;
        EXPECT_GE(output[column * 2 + 1], expected[column * 2 + 1]) << column;
    }
}

// A column with no number in it has no level to draw: "no value", not a full-scale bar.
TEST(Reducer, ShowsNoValueForAColumnOfNothingButNotANumbers)
{
    auto samples = randomSamples(4800, 22);
    constexpr std::size_t kColumns = 100;
    std::fill_n(samples.begin() + 480, 48, std::numeric_limits<float>::quiet_NaN()); // Column 10.
    std::vector<float> output;
    ASSERT_EQ(reduceToColumns(samples, kColumns, output), FrameMode::kMinMax);
    EXPECT_TRUE(std::isnan(output[20]) && std::isnan(output[21]));
    EXPECT_TRUE(std::isfinite(output[18]) && std::isfinite(output[23]));
}

TEST(Reducer, KeepsASinglePeakVisible)
{
    std::vector<float> samples(48000, 0.0f);
    samples[12345] = 1.0f;
    samples[30000] = -1.0f;
    std::vector<float> output;
    reduceToColumns(samples, 800, output);
    EXPECT_EQ(*std::ranges::max_element(output), 1.0f);
    EXPECT_EQ(*std::ranges::min_element(output), -1.0f);
}

TEST(Reducer, PassesSamplesThroughAtOneOrFewerPerColumn)
{
    const auto samples = randomSamples(500, 3);
    std::vector<float> output;
    EXPECT_EQ(reduceToColumns(samples, 500, output), FrameMode::kRaw);
    EXPECT_EQ(output, samples);
    EXPECT_EQ(reduceToColumns(samples, 1920, output), FrameMode::kRaw);
    EXPECT_EQ(output, samples);
}

TEST(Reducer, HandlesEmptyInputAndZeroColumns)
{
    std::vector<float> output{1.0f};
    EXPECT_EQ(reduceToColumns({}, 100, output), FrameMode::kRaw);
    EXPECT_TRUE(output.empty());
    const auto samples = randomSamples(10, 4);
    EXPECT_EQ(reduceToColumns(samples, 0, output), FrameMode::kRaw);
    EXPECT_EQ(output, samples);
}

TEST(Reducer, ReusesOutputCapacity)
{
    const auto samples = randomSamples(48000, 5);
    std::vector<float> output;
    reduceToColumns(samples, 1000, output);
    const float* storage = output.data();
    reduceToColumns(samples, 1000, output);
    EXPECT_EQ(output.data(), storage);
}

// Reduces `samples` incrementally: a full pass, then again only [first, end) after changing it.
std::vector<float> incremental(std::vector<float>& samples, std::size_t columns, std::size_t first,
                               std::size_t end, unsigned seed)
{
    ColumnReduction reduction;
    const auto read = [&](std::size_t from, std::span<float> destination) {
        std::copy_n(samples.begin() + static_cast<std::ptrdiff_t>(from), destination.size(),
                    destination.begin());
        return true;
    };
    reduction.reset(samples.size(), columns);
    EXPECT_TRUE(reduction.update(0, samples.size(), read));
    const auto changed = randomSamples(end - first, seed);
    std::ranges::copy(changed, samples.begin() + static_cast<std::ptrdiff_t>(first));
    EXPECT_TRUE(reduction.update(first, end, read));
    return {reduction.values().begin(), reduction.values().end()};
}

TEST(ColumnReduction, MatchesAFullReductionAfterChangesAnywhere)
{
    for (const auto [first, end] : {std::pair<std::size_t, std::size_t>{0, 1},
                                    {47999, 48000},
                                    {1000, 1801},
                                    {0, 48000},
                                    {23999, 24001}}) {
        auto samples = randomSamples(48000, 6);
        const auto result = incremental(samples, 1366, first, end, 7);
        std::vector<float> expected;
        EXPECT_EQ(reduceToColumns(samples, 1366, expected), FrameMode::kMinMax);
        EXPECT_EQ(result, expected) << "changed [" << first << ", " << end << ")";
    }
}

TEST(ColumnReduction, PassesRawSamplesThroughWhenThereAreFew)
{
    auto samples = randomSamples(500, 8);
    const auto result = incremental(samples, 1366, 100, 140, 9);
    EXPECT_EQ(result, samples);
}

TEST(ColumnReduction, StartsOverWhenTheSpanOrWidthChanges)
{
    ColumnReduction reduction;
    reduction.reset(48000, 1000);
    EXPECT_TRUE(reduction.fits(48000, 1000));
    EXPECT_FALSE(reduction.fits(48000, 1200));
    reduction.invalidate();
    EXPECT_FALSE(reduction.fits(48000, 1000));
    EXPECT_FALSE(reduction.update(0, 10, [](std::size_t, std::span<float>) { return true; }));
}

// A span and a width: min/max columns, one column, or raw samples (fewer than the columns).
struct InvalidCase
{
    std::size_t count = 0;
    std::size_t columns = 0;
};

// NOLINTNEXTLINE(readability-identifier-naming): the name GoogleTest looks for.
void PrintTo(const InvalidCase& c, std::ostream* out)
{
    *out << c.count << "_in_" << c.columns;
}

class ColumnReductionInvalid : public ::testing::TestWithParam<InvalidCase>
{
};

// The Beats chip's bit for a drawn trace: a reduction told to track samples that are not finite
// says whether any column it shows holds one, and stops saying so once that column is rewritten
// whole with finite samples, however little of it changed. Off unless asked for, and cleared by
// a reset or invalidate. NaN and infinity, in min/max columns, a single column and raw samples.
TEST_P(ColumnReductionInvalid, SaysWhetherAColumnHoldsASampleThatIsNotFinite)
{
    const InvalidCase c = GetParam();
    for (const float broken :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        SCOPED_TRACE(broken);
        auto samples = randomSamples(c.count, 11);
        const auto read = [&](std::size_t first, std::span<float> destination) {
            std::copy_n(samples.begin() + static_cast<std::ptrdiff_t>(first), destination.size(),
                        destination.begin());
            return true;
        };
        ColumnReduction reduction;
        reduction.reset(c.count, c.columns, true);
        ASSERT_TRUE(reduction.update(0, c.count, read));
        EXPECT_FALSE(reduction.holdsInvalid()) << "all finite";

        const std::size_t at = c.count / 2;
        samples[at] = broken;
        ASSERT_TRUE(reduction.update(at, at + 1, read));
        EXPECT_TRUE(reduction.holdsInvalid()) << "one broken";

        // A change elsewhere keeps it: in another column, and in the same column (min/max), which
        // is read again whole.
        ASSERT_TRUE(reduction.update(0, 1, read));
        EXPECT_TRUE(reduction.holdsInvalid()) << "changed elsewhere";
        const bool raw = c.count <= c.columns;
        if (!raw) {
            ASSERT_TRUE(reduction.update(at + 1, at + 2, read));
            EXPECT_TRUE(reduction.holdsInvalid()) << "its neighbour changed";
        }

        // Rewritten finite: min/max columns are read whole, so a change in the same column clears
        // it; raw samples clear when the sample itself is rewritten.
        samples[at] = 0.25f;
        const std::size_t changed = raw ? at : at + 1;
        ASSERT_TRUE(reduction.update(changed, changed + 1, read));
        EXPECT_FALSE(reduction.holdsInvalid()) << "rewritten finite";

        samples[at] = broken;
        ASSERT_TRUE(reduction.update(at, at + 1, read));
        reduction.reset(c.count, c.columns, true);
        EXPECT_FALSE(reduction.holdsInvalid()) << "reset";
        ASSERT_TRUE(reduction.update(0, c.count, read));
        ASSERT_TRUE(reduction.holdsInvalid());
        reduction.invalidate();
        EXPECT_FALSE(reduction.holdsInvalid()) << "invalidated";

        ColumnReduction untracked;
        untracked.reset(c.count, c.columns);
        ASSERT_TRUE(untracked.update(0, c.count, read));
        EXPECT_FALSE(untracked.holdsInvalid()) << "not asked for";
    }
}

// A broken sample is found wherever it lies: at every position of two neighbouring columns,
// first and last samples included, and among the last of the span; and only in its own column, so
// rewriting it finite clears the flag, though the column before was read while it was broken. In
// min/max columns, a single column and raw samples.
TEST_P(ColumnReductionInvalid, FindsABrokenSampleAtEveryPosition)
{
    const InvalidCase c = GetParam();
    auto samples = randomSamples(c.count, 12);
    const auto read = [&](std::size_t first, std::span<float> destination) {
        std::copy_n(samples.begin() + static_cast<std::ptrdiff_t>(first), destination.size(),
                    destination.begin());
        return true;
    };
    ColumnReduction reduction;
    reduction.reset(c.count, c.columns, true);
    ASSERT_TRUE(reduction.update(0, c.count, read));
    // Two columns from the middle, or as many samples where a column holds one or fewer.
    const std::size_t width = std::max<std::size_t>(c.count / c.columns, 1);
    const std::size_t from = (c.count / 2 / width) * width;
    std::vector<std::size_t> positions;
    for (std::size_t at = from; at < std::min(c.count, from + 2 * width + 2); ++at) {
        positions.push_back(at);
    }
    for (std::size_t at = c.count - std::min<std::size_t>(c.count, 9); at < c.count; ++at) {
        positions.push_back(at);
    }
    for (const std::size_t at : positions) {
        SCOPED_TRACE(at);
        const float kept = samples[at];
        samples[at] = std::numeric_limits<float>::quiet_NaN();
        // With the sample before it, so that its neighbouring column is read again too, and
        // must not take it for its own.
        ASSERT_TRUE(reduction.update(at > 0 ? at - 1 : at, at + 1, read));
        EXPECT_TRUE(reduction.holdsInvalid()) << "broken";
        samples[at] = kept;
        ASSERT_TRUE(reduction.update(at, at + 1, read));
        EXPECT_FALSE(reduction.holdsInvalid()) << "rewritten finite";
    }
}

INSTANTIATE_TEST_SUITE_P(Widths, ColumnReductionInvalid,
                         ::testing::Values(InvalidCase{.count = 48000, .columns = 1366},
                                           InvalidCase{.count = 48000, .columns = 1},
                                           InvalidCase{.count = 500, .columns = 1366}),
                         [](const ::testing::TestParamInfo<InvalidCase>& info) {
                             return std::to_string(info.param.count) + "In" +
                                    std::to_string(info.param.columns);
                         });

TEST(RollColumns, MatchesAFullReductionAsTheWindowRolls)
{
    const auto signal = randomSamples(200000, 10);
    std::size_t reads = 0;
    std::uint64_t available = 150000; // Audio captured so far.
    const auto read = [&](std::uint64_t first, std::span<float> destination) {
        if (first + destination.size() > available) {
            return false;
        }
        reads += destination.size();
        std::copy_n(signal.begin() + static_cast<std::ptrdiff_t>(first), destination.size(),
                    destination.begin());
        return true;
    };
    RollColumns roll;
    constexpr std::size_t kColumns = 500;
    constexpr std::uint64_t kPerColumn = 96;
    for (const std::uint64_t start : {9600, 9600 + 96 * 3, 9600 + 96 * 40, 9600 + 96 * 41}) {
        reads = 0;
        const auto values =
            roll.update(0, start / kPerColumn,
                        {.spanSamples = kColumns * kPerColumn, .columns = kColumns}, read);
        // The window with the neighbours its columns read each side.
        std::vector<float> expected;
        reduceToColumns(std::span(signal).subspan(start - kColumnReach,
                                                  (kColumns * kPerColumn) + (2 * kColumnReach)),
                        kColumnReach, kColumnReach, kColumns, expected);
        EXPECT_EQ(std::vector<float>(values.begin(), values.end()), expected) << start;
        if (start != 9600) {
            EXPECT_LE(reads, (41 * kPerColumn) + (2 * kColumnReach))
                << "only the new columns are read";
        }
    }
}

// 100 columns of 100 samples each.
constexpr ColumnGrid kGrid{.spanSamples = 10000, .columns = 100};

TEST(RollColumns, FillsInColumnsWhoseAudioArrivesLater)
{
    const auto signal = randomSamples(20000, 11);
    std::uint64_t available = 9000;
    const auto read = [&](std::uint64_t first, std::span<float> destination) {
        if (first + destination.size() > available) {
            return false;
        }
        std::copy_n(signal.begin() + static_cast<std::ptrdiff_t>(first), destination.size(),
                    destination.begin());
        return true;
    };
    RollColumns roll;
    auto values = roll.update(0, 0, kGrid, read); // Wants 10000 samples; 9000 are there.
    EXPECT_EQ(values[std::size_t{2} * 99], 0.0f) << "silent until its audio arrives";
    available = 10000;
    values = roll.update(0, 0, kGrid, read);
    std::vector<float> expected;
    reduceToColumns(std::span(signal).first(10000), 100, expected);
    EXPECT_EQ(std::vector<float>(values.begin(), values.end()), expected);
}

// The audio held ends within the span, not where a stretch of columns ends (a lane read through a
// shift ends the shift short of the newest audio): one update draws every column whose audio is
// held, not only the first stretch that could be read whole, so a view with no frame to follow
// (frozen, or the transport stopped) is not left part drawn.
TEST(RollColumns, DrawsEveryColumnHeldInOneUpdate)
{
    const auto signal = randomSamples(20000, 12);
    const std::uint64_t available = 9000 + kColumnReach; // 90 columns and their neighbours.
    const auto read = [&](std::uint64_t first, std::span<float> destination) {
        if (first + destination.size() > available) {
            return false;
        }
        std::copy_n(signal.begin() + static_cast<std::ptrdiff_t>(first), destination.size(),
                    destination.begin());
        return true;
    };
    RollColumns roll;
    const auto values = roll.update(0, 0, kGrid, read);
    std::vector<float> expected;
    reduceToColumns(std::span(signal).first(9000 + kColumnReach), 0, kColumnReach, 90, expected);
    EXPECT_EQ(std::vector<float>(values.begin(), values.begin() + 180), expected);
    EXPECT_TRUE(std::all_of(values.begin() + 180, values.end(), [](float value) {
        return value == 0.0f;
    })) << "silent where no audio is held";
}

// A lane whose audio has not reached the span (a track that lags, or has only just been
// inserted) is drawn silent and unready, even where it showed audio before, and the update
// returns: every read fails, down to the shortest stretch, and none is tried again. A reader that
// keeps being asked fails the test rather than hanging it.
TEST(RollColumns, LeavesALaneWithoutAudioSilentAndReturns)
{
    auto signal = randomSamples(20000, 13);
    signal[550] = std::numeric_limits<float>::quiet_NaN();
    std::uint64_t available = signal.size();
    int reads = 0;
    const auto read = [&](std::uint64_t first, std::span<float> destination) {
        if (++reads > 1000) {
            ADD_FAILURE() << "still reading after " << reads << " tries";
            std::ranges::fill(destination, 0.0f);
            return true;
        }
        if (first + destination.size() > available) {
            return false;
        }
        std::copy_n(signal.begin() + static_cast<std::ptrdiff_t>(first), destination.size(),
                    destination.begin());
        return true;
    };
    RollColumns roll;
    auto values = roll.update(0, 0, kGrid, read);
    ASSERT_TRUE(roll.holdsInvalid()) << "drawn, with a sample that is not a number";

    // Further on than any column kept, and past the end of the lane's audio.
    available = 14000;
    reads = 0;
    values = roll.update(0, 150, kGrid, read);
    EXPECT_TRUE(std::ranges::all_of(values, [](float value) { return value == 0.0f; }));
    EXPECT_FALSE(roll.holdsInvalid());
}

// Whether samples hold one that is not finite, as the views, rolled columns and lanes flag a
// broken signal: for NaN, either infinity, the largest finite value and the smallest subnormal at
// every position of short runs and of the last few samples after whole vector lanes, the same
// answer as asking each sample.
TEST(NonFinite, IsFoundAtEveryPositionAndOnlyThere)
{
    const std::array<float, 5> kValues{
        std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(),
        std::numeric_limits<float>::denorm_min()};
    for (std::size_t length = 0; length <= 20; ++length) {
        EXPECT_FALSE(holdsNonFinite(std::vector<float>(length, 0.25f))) << length;
        for (std::size_t at = 0; at < length; ++at) {
            for (const float value : kValues) {
                std::vector<float> samples(length, -0.25f);
                samples[at] = value;
                EXPECT_EQ(holdsNonFinite(samples), !std::isfinite(value))
                    << length << " " << at << " " << value;
            }
        }
    }
}

} // namespace
} // namespace orizon::engine
