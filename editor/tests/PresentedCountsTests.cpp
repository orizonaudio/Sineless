#include "editor/PresentedCounts.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace orizon::editor {
namespace {

// Presented times one display period apart, at `rate`, with every `missEvery`-th refresh showing
// no new frame (0: none missed).
PresentedCounts::Totals steady(double rate, int frames, int missEvery = 0)
{
    PresentedCounts counts;
    const double period = 1.0 / rate;
    double time = 1000.0;
    for (int frame = 0; frame < frames; ++frame) {
        counts.add(time, period);
        time += period;
        if (missEvery > 0 && frame % missEvery == missEvery - 1) {
            time += period; // A refresh that showed the frame before again.
        }
    }
    return counts.totals();
}

// Every refresh a new frame: nothing held, at each rate.
TEST(PresentedCounts, CountsASteadyRunAsNothingHeld)
{
    for (const double rate : {50.0, 60.0, 120.0}) {
        const auto totals = steady(rate, 600);
        EXPECT_EQ(totals.presented, 600U) << rate;
        EXPECT_EQ(totals.dropped, 0U) << rate;
        EXPECT_EQ(totals.refreshesWithoutNewFrame, 0U) << rate;
    }
}

// A refresh that showed the previous frame again is counted, at each rate.
TEST(PresentedCounts, CountsEachRefreshWithoutANewFrame)
{
    for (const double rate : {50.0, 60.0, 120.0}) {
        // Every tenth frame is held a refresh: 59 times, the last with no frame after it.
        const auto totals = steady(rate, 600, 10);
        EXPECT_EQ(totals.refreshesWithoutNewFrame, 59U) << rate;
    }
}

// An interval is rounded to whole refreshes, half up: a late timestamp within half a period is
// still the next refresh, beyond it the one after.
TEST(PresentedCounts, RoundsIntervalsToWholeRefreshes)
{
    const double period = 1.0 / 60.0;
    PresentedCounts below;
    below.add(10.0, period);
    below.add(10.0 + 1.49 * period, period);
    EXPECT_EQ(below.totals().refreshesWithoutNewFrame, 0U);
    PresentedCounts above;
    above.add(10.0, period);
    above.add(10.0 + 1.51 * period, period);
    EXPECT_EQ(above.totals().refreshesWithoutNewFrame, 1U);
}

// Each frame is counted by how many refreshes after the last it came: one when steady, two, up to
// seven, and eight or more together. The benchmark reads how evenly frames reached the screen
// from these.
TEST(PresentedCounts, CountsFramesByTheRefreshesSinceTheLast)
{
    for (const double rate : {50.0, 60.0, 240.0}) {
        const double period = 1.0 / rate;
        PresentedCounts counts;
        double time = 10.0;
        counts.add(time, period);
        for (const int refreshes : {1, 1, 2, 3, 7, 8, 20}) {
            time += refreshes * period;
            counts.add(time, period);
        }
        const auto totals = counts.totals();
        const std::array<std::uint64_t, PresentedCounts::kIntervalCounts> expected{2, 1, 1, 0,
                                                                                   0, 0, 1, 2};
        EXPECT_EQ(totals.intervals, expected) << rate;
        EXPECT_EQ(totals.presented, 8U) << rate;
        // With the period they were counted in, which turns them back into time.
        EXPECT_DOUBLE_EQ(totals.periodSeconds, period) << rate;
    }
}

// What judges no interval counts none: the first frame, a dropped drawable, a frame drawn before
// the display's period was known, and the first frame after the link paused.
TEST(PresentedCounts, CountsNoIntervalWhereNoneIsJudged)
{
    const double period = 1.0 / 60.0;
    const auto intervals = [](const PresentedCounts& counts) {
        std::uint64_t sum = 0;
        for (const std::uint64_t count : counts.totals().intervals) {
            sum += count;
        }
        return sum;
    };
    PresentedCounts counts;
    counts.add(10.0, period);
    EXPECT_EQ(intervals(counts), 0U) << "the first frame";
    EXPECT_EQ(counts.totals().periodSeconds, 0.0) << "no interval, no period";
    counts.add(0.0, period);
    EXPECT_EQ(intervals(counts), 0U) << "a dropped drawable";
    counts.add(10.0 + period, 0.0);
    EXPECT_EQ(intervals(counts), 0U) << "no period known";
    counts.restart();
    counts.add(20.0, period);
    EXPECT_EQ(intervals(counts), 0U) << "the first after a pause";
    counts.add(20.0 + period, period);
    EXPECT_EQ(intervals(counts), 1U);
}

// A display's rate and the refreshes a frame is held for there by design (AD-12), from the cases
// the page's and the engine's pacing share.
struct Paced
{
    double rateHz = 0.0;
    int ticksPerFrame = 1;
};

std::vector<Paced> pacedDisplays()
{
    std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/ticks-per-frame.json");
    const nlohmann::json shared = nlohmann::json::parse(file);
    std::vector<Paced> out;
    for (const nlohmann::json& each : shared.at("cases")) {
        // A real display measured for the first time: the cases at a line's edge test the rule.
        if (each.contains("rateHz") && !each.contains("previous")) {
            out.push_back({.rateHz = each.at("rateHz").get<double>(),
                           .ticksPerFrame = each.at("n").get<int>()});
        }
    }
    return out;
}

std::string pacedName(const ::testing::TestParamInfo<Paced>& info)
{
    std::string rate = std::to_string(info.param.rateHz);
    rate.erase(rate.find_last_not_of('0') + 1);
    std::ranges::replace(rate, '.', '_');
    return "At" + rate + "HzHeld" + std::to_string(info.param.ticksPerFrame);
}

class PresentedIntervalsAtEachPacing : public ::testing::TestWithParam<Paced>
{
protected:
    // A hundred intervals: `late` of them a refresh longer than the frames are held for, the
    // rest on time.
    [[nodiscard]] PresentedIntervals hundred(std::uint64_t late) const
    {
        std::array<std::uint64_t, PresentedCounts::kIntervalCounts> intervals{};
        const auto held = static_cast<std::size_t>(GetParam().ticksPerFrame);
        intervals.at(held - 1) = 100 - late;
        intervals.at(held) = late;
        return presentedIntervals(intervals, GetParam().ticksPerFrame, 1.0 / GetParam().rateHz);
    }
    [[nodiscard]] double refreshes(int count) const { return count * 1000.0 / GetParam().rateHz; }
};

// What the benchmark judges a native run by, at every display's pacing: frames that come as many
// refreshes apart as they are held for are on time, and every figure is that interval; a frame a
// refresh later is late, and counts in the share. So a run that skips a refresh now and then
// fails the benchmark's limit on late frames, and a steady one passes.
TEST_P(PresentedIntervalsAtEachPacing, JudgesAFrameLateWhenItComesARefreshAfterItWasDue)
{
    const int held = GetParam().ticksPerFrame;
    const PresentedIntervals steady = hundred(0);
    EXPECT_EQ(steady.count, 100U);
    EXPECT_DOUBLE_EQ(steady.lateShare, 0.0);
    for (const double figure : {steady.medianMs, steady.p95Ms, steady.p99Ms, steady.maxMs}) {
        EXPECT_DOUBLE_EQ(figure, refreshes(held));
    }
    const PresentedIntervals six = hundred(6);
    EXPECT_DOUBLE_EQ(six.lateShare, 0.06);
    EXPECT_DOUBLE_EQ(six.medianMs, refreshes(held));
    EXPECT_DOUBLE_EQ(six.p95Ms, refreshes(held + 1));
    EXPECT_DOUBLE_EQ(six.maxMs, refreshes(held + 1));
}

// The 99th percentile is the interval the page's rule picks (frame-times.ts): of a hundred, the
// one before the longest. One late frame does not move it, two do.
TEST_P(PresentedIntervalsAtEachPacing, PicksThePercentilesAsThePageDoes)
{
    const int held = GetParam().ticksPerFrame;
    EXPECT_DOUBLE_EQ(hundred(1).p99Ms, refreshes(held));
    EXPECT_DOUBLE_EQ(hundred(1).maxMs, refreshes(held + 1));
    EXPECT_DOUBLE_EQ(hundred(2).p99Ms, refreshes(held + 1));
    EXPECT_DOUBLE_EQ(hundred(5).p95Ms, refreshes(held));
    EXPECT_DOUBLE_EQ(hundred(6).p95Ms, refreshes(held + 1));
    // The median of a hundred is the fifty-first in order (index 50, as the page rounds 49.5).
    EXPECT_DOUBLE_EQ(hundred(49).medianMs, refreshes(held));
    EXPECT_DOUBLE_EQ(hundred(50).medianMs, refreshes(held + 1));
}

// A frame that came sooner than frames are held for is not late, and a stall is: one as long as
// the last count or longer reads as at least that many refreshes.
TEST_P(PresentedIntervalsAtEachPacing, JudgesAStallLateAndAnEarlyFrameNot)
{
    const int held = GetParam().ticksPerFrame;
    std::array<std::uint64_t, PresentedCounts::kIntervalCounts> intervals{};
    intervals.at(0) += 10; // One refresh apart: early wherever frames are held for more.
    intervals.at(static_cast<std::size_t>(held) - 1) += 89;
    intervals.back() += 1;
    const PresentedIntervals figures = presentedIntervals(intervals, held, 1.0 / GetParam().rateHz);
    EXPECT_EQ(figures.count, 100U);
    EXPECT_DOUBLE_EQ(figures.lateShare, 0.01);
    EXPECT_DOUBLE_EQ(figures.maxMs, refreshes(static_cast<int>(PresentedCounts::kIntervalCounts)));
}

INSTANTIATE_TEST_SUITE_P(Displays, PresentedIntervalsAtEachPacing,
                         ::testing::ValuesIn(pacedDisplays()), pacedName);

// The pacing's cases reach every count of refreshes a frame is held for.
TEST(PresentedIntervals, CoverEveryPacing)
{
    int most = 0;
    for (const Paced& each : pacedDisplays()) {
        most = std::max(most, each.ticksPerFrame);
    }
    EXPECT_GE(most, 3);
    EXPECT_LT(static_cast<std::size_t>(most), PresentedCounts::kIntervalCounts)
        << "a frame a refresh late needs a count of its own";
}

// Nothing measured is not a perfect run: with no interval judged, or no period known, every
// figure is "no value", so a benchmark cannot pass its limits on a run that showed nothing.
TEST(PresentedIntervals, GiveNoValueWhenNothingWasMeasured)
{
    const std::array<std::uint64_t, PresentedCounts::kIntervalCounts> none{};
    std::array<std::uint64_t, PresentedCounts::kIntervalCounts> some{};
    some.at(0) = 100;
    for (const PresentedIntervals& figures :
         {presentedIntervals(none, 1, 1.0 / 60.0), presentedIntervals(some, 1, 0.0),
          presentedIntervals(some, 1, std::nan(""))}) {
        for (const double figure :
             {figures.medianMs, figures.p95Ms, figures.p99Ms, figures.maxMs, figures.lateShare}) {
            EXPECT_TRUE(std::isnan(figure));
        }
    }
    EXPECT_EQ(presentedIntervals(none, 1, 1.0 / 60.0).count, 0U);
}

// A dropped drawable (presented time 0.0) is counted dropped and is no time: the interval runs on
// from the last frame shown.
TEST(PresentedCounts, CountsADroppedDrawableWithoutEndingTheInterval)
{
    const double period = 1.0 / 60.0;
    PresentedCounts counts;
    counts.add(10.0, period);
    counts.add(0.0, period);
    counts.add(10.0 + 2.0 * period, period);
    const auto totals = counts.totals();
    EXPECT_EQ(totals.presented, 2U);
    EXPECT_EQ(totals.dropped, 1U);
    EXPECT_EQ(totals.refreshesWithoutNewFrame, 1U);
}

// The first frame starts the count; until the display's period is known no interval is judged.
TEST(PresentedCounts, JudgesNoIntervalBeforeThereIsOneOrAPeriod)
{
    PresentedCounts counts;
    counts.add(10.0, 1.0 / 60.0);
    EXPECT_EQ(counts.totals().refreshesWithoutNewFrame, 0U);
    PresentedCounts unknown;
    unknown.add(10.0, 0.0);
    unknown.add(10.5, 0.0);
    EXPECT_EQ(unknown.totals().presented, 2U);
    EXPECT_EQ(unknown.totals().refreshesWithoutNewFrame, 0U);
}

// A period that changes (a window moved to a display of another rate) is used from the frame it
// comes with.
TEST(PresentedCounts, FollowsAChangingPeriod)
{
    PresentedCounts counts;
    double time = 10.0;
    for (int frame = 0; frame < 60; ++frame) {
        counts.add(time, 1.0 / 60.0);
        time += 1.0 / 60.0;
    }
    // The first frame at the new rate, one of its refreshes after the last at the old.
    time += 1.0 / 120.0 - 1.0 / 60.0;
    for (int frame = 0; frame < 120; ++frame) {
        counts.add(time, 1.0 / 120.0);
        time += 1.0 / 120.0;
    }
    // One frame held a 120 Hz refresh: one, not none (as against the old period it would be).
    time += 1.0 / 120.0;
    counts.add(time, 1.0 / 120.0);
    EXPECT_EQ(counts.totals().refreshesWithoutNewFrame, 1U);
    // Back at 60 Hz, a frame a 60 Hz refresh on is steady (against 120 Hz it would be one held).
    counts.add(time + 1.0 / 60.0, 1.0 / 60.0);
    EXPECT_EQ(counts.totals().refreshesWithoutNewFrame, 1U);
}

// After the link pauses, the next frame starts an interval: the pause is no held refreshes.
TEST(PresentedCounts, CountsNoHeldRefreshesAcrossAPause)
{
    PresentedCounts counts;
    counts.add(10.0, 1.0 / 60.0);
    counts.restart();
    counts.add(25.0, 1.0 / 60.0);
    counts.add(25.0 + 1.0 / 60.0, 1.0 / 60.0);
    EXPECT_EQ(counts.totals().refreshesWithoutNewFrame, 0U);
}

// A presented time at or before the last (out of order, or the same refresh) counts the frame and
// judges no interval.
TEST(PresentedCounts, JudgesNoIntervalBackwards)
{
    PresentedCounts counts;
    counts.add(10.0, 1.0 / 60.0);
    counts.add(9.9, 1.0 / 60.0);
    counts.add(9.9, 1.0 / 60.0);
    EXPECT_EQ(counts.totals().presented, 3U);
    EXPECT_EQ(counts.totals().refreshesWithoutNewFrame, 0U);
}

// No picture on screen yet is no value, never a delay of 0.
TEST(PresentedDelay, HasNoValueBeforeAPictureIsPresented)
{
    const PresentedDelay delay;
    EXPECT_TRUE(std::isnan(delay.medianSeconds()));
}

// One picture shown a refresh late among steady ones does not move the delay reported.
TEST(PresentedDelay, ReportsTheMiddleDelayNotALatePictures)
{
    PresentedDelay delay;
    for (int picture = 0; picture < 9; ++picture) {
        delay.add(picture == 4 ? 0.050 : 0.033);
    }
    EXPECT_DOUBLE_EQ(delay.medianSeconds(), 0.033);
    // An even number: between the middle two.
    PresentedDelay even;
    for (const double seconds : {0.030, 0.050, 0.040, 0.020}) {
        even.add(seconds);
    }
    EXPECT_DOUBLE_EQ(even.medianSeconds(), 0.035);
}

// Once the display shows every picture a refresh later, the delay reported follows within the
// pictures it keeps: older ones are forgotten.
TEST(PresentedDelay, FollowsTheNewestPictures)
{
    PresentedDelay delay;
    for (std::size_t picture = 0; picture < PresentedDelay::kPictures; ++picture) {
        delay.add(0.033);
    }
    for (std::size_t picture = 0; picture < PresentedDelay::kPictures / 2 + 1; ++picture) {
        delay.add(0.050);
    }
    EXPECT_DOUBLE_EQ(delay.medianSeconds(), 0.050);
    for (std::size_t picture = 0; picture < PresentedDelay::kPictures; ++picture) {
        delay.add(0.033);
    }
    EXPECT_DOUBLE_EQ(delay.medianSeconds(), 0.033);
}

// A pause forgets the pictures before it: none since is no value.
TEST(PresentedDelay, StartsAgainAfterAPause)
{
    PresentedDelay delay;
    delay.add(0.050);
    delay.add(0.050);
    delay.restart();
    EXPECT_TRUE(std::isnan(delay.medianSeconds()));
    delay.add(0.033);
    EXPECT_DOUBLE_EQ(delay.medianSeconds(), 0.033);
}

} // namespace
} // namespace orizon::editor
