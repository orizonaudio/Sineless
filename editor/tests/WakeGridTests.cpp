#include "editor/WakeGrid.h"
#include "engine/FramePacing.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <vector>

namespace orizon::editor {
namespace {

// What the grid may add to a frame's placement: QS-14's millisecond a frame, less what the display
// clock's own two slews may use of it.
constexpr double kGridShareSeconds =
    0.001 - (engine::FramePacing::kMarginSlewSeconds + engine::FramePacing::kRegainSlewSeconds);

// A wake as a thread waiting for vertical blanks stamps it: the wait returns at the first blank
// after it began, and the stamp is taken `late` after that.
struct Wake
{
    double at = 0.0;
    std::int64_t blank = 0;
};

struct Display
{
    // The true refresh period: a little off the mode's, as displays are.
    double period;
    double time = 1000.0;

    Wake wake(double late)
    {
        const auto blank = static_cast<std::int64_t>(std::floor(time / period + 1e-9)) + 1;
        time = static_cast<double>(blank) * period + late;
        return {.at = time, .blank = blank};
    }
    // The wait misses `blanks` vertical blanks: the thread was kept from running.
    void miss(std::int64_t blanks) { time += static_cast<double>(blanks) * period; }
};

// How late the wakes recorded on the laptop were, in seconds (the file says how they were taken).
std::vector<double> recorded(const std::string& name)
{
    std::ifstream file(std::string(ORIZON_EDITOR_TEST_DATA_DIR) + "/" + name);
    std::vector<double> late;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.front() != '#') {
            late.push_back(std::stod(line) / 1e6);
        }
    }
    return late;
}

// Wakes most of which come within half a millisecond, with one in fifty up to three milliseconds
// late: the shape of the recorded ones, made without them.
std::vector<double> generated(std::size_t count)
{
    std::vector<double> late;
    for (std::size_t index = 0; index < count; ++index) {
        const double prompt = 0.00005 + 0.00045 * static_cast<double>((index * 7919) % 97) / 96.0;
        const bool slow = (index * 104729) % 50 == 7;
        late.push_back(slow ? 0.001 + 0.002 * static_cast<double>(index % 5) / 4.0 : prompt);
    }
    return late;
}

class WakeGridAtRate : public ::testing::TestWithParam<double>
{
protected:
    [[nodiscard]] double rate() const { return GetParam(); }
    // A display 0.015 % faster than its mode says (60.009 Hz for 60).
    [[nodiscard]] Display display() const { return Display{.period = 1.0 / (rate() * 1.00015)}; }
    // The longest a wake may be late and still be told from the next refresh's.
    [[nodiscard]] double tellable() const { return (1.0 - WakeGrid::kEarlyShare) / rate(); }

    // Wakes `late[i]` after their blanks go through a grid; the targets it gives, with each one's
    // vertical blank.
    struct Given
    {
        double target;
        std::int64_t blank;
    };
    static std::vector<Given> targets(WakeGrid& grid, Display& shown,
                                      const std::vector<double>& late)
    {
        std::vector<Given> given;
        for (const double each : late) {
            const Wake wake = shown.wake(each);
            if (const auto refresh = grid.wake(wake.at)) {
                given.push_back({.target = refresh->next, .blank = wake.blank});
            }
        }
        return given;
    }
    // Every target a whole number of true periods from the one before, as their blanks are.
    static void expectOnOneGrid(const std::vector<Given>& given, double period, double within)
    {
        for (std::size_t index = 1; index < given.size(); ++index) {
            const auto blanks = static_cast<double>(given[index].blank - given[index - 1].blank);
            EXPECT_NEAR(given[index].target - given[index - 1].target, blanks * period, within)
                << "at target " << index;
        }
    }
    [[nodiscard]] std::vector<double> prompt(std::size_t count) const
    {
        return std::vector<double>(count, 0.0001);
    }
};

// What the grid is for: the display clock, given its targets, places successive frames whole
// refreshes apart, from the first frame it asks for.
TEST_P(WakeGridAtRate, TheDisplayClockPlacesFramesWholeRefreshesApart)
{
    struct Source
    {
        std::string name;
        std::vector<double> late;
    };
    const std::vector<Source> sources{
        {.name = "recorded, one track", .late = recorded("wake-lateness-light.txt")},
        {.name = "recorded, eleven tracks", .late = recorded("wake-lateness-heavy.txt")},
        {.name = "generated", .late = generated(4000)},
    };
    // The mode's rate exact, and a tenth of a percent off (59.94 against 60).
    for (const double nominal : {rate(), rate() * 0.999}) {
        for (const Source& source : sources) {
            SCOPED_TRACE(source.name + ", seeded at " + std::to_string(nominal) + " Hz");
            ASSERT_GT(source.late.size(), 3000U);
            Display shown = display();
            WakeGrid grid(nominal);
            engine::FramePacing pacing(nominal);
            struct Frame
            {
                std::uint64_t clock;
                std::int64_t blank;
            };
            std::vector<Frame> frames;
            int callbacks = 0;
            for (const double late : source.late) {
                // A wake too late to tell from the next refresh's is another test's.
                const Wake wake = shown.wake(std::min(late, 0.9 * tellable()));
                const auto refresh = grid.wake(wake.at);
                if (!refresh) {
                    continue;
                }
                // The clock is called with the grid's times, as the layer calls it.
                const auto now = static_cast<std::uint64_t>(std::llround(refresh->blank * 1e9));
                const auto decision = pacing.callback(refresh->next, refresh->blank, now);
                // The clock's lead is measured over its first callbacks.
                if (++callbacks > engine::FramePacing::kLeadCallbacks + 2 &&
                    decision.requestFrame) {
                    // And asked for as long after the wake as the clock means to: a callback
                    // period less its margin, so that the frame is made for the refresh that
                    // draws it. Given a next refresh that is not a period after the wake's, the
                    // clock would ask at the wake and place every frame a refresh early.
                    ASSERT_NEAR(decision.requestAfterSeconds, pacing.requestDelaySeconds(),
                                kGridShareSeconds)
                        << "at callback " << callbacks;
                    const auto asked = now + static_cast<std::uint64_t>(
                                                 std::llround(decision.requestAfterSeconds * 1e9));
                    frames.push_back({.clock = pacing.clock(asked), .blank = wake.blank});
                }
            }
            ASSERT_GT(frames.size(), 500U);
            for (std::size_t index = 1; index < frames.size(); ++index) {
                const auto blanks =
                    static_cast<double>(frames[index].blank - frames[index - 1].blank);
                const double step =
                    static_cast<double>(frames[index].clock - frames[index - 1].clock) / 1e9;
                ASSERT_NEAR(step, blanks * shown.period, kGridShareSeconds) << "at frame " << index;
            }
        }
    }
}

TEST_P(WakeGridAtRate, AWakeLateByMostOfAPeriodKeepsItsRefreshAndMovesNoTarget)
{
    std::vector<double> late = prompt(400);
    late[200] = 0.95 * tellable();
    Display shown = display();
    WakeGrid grid(rate());
    const auto given = targets(grid, shown, late);
    // Every wake got its own refresh's target, the late one too.
    ASSERT_EQ(given.size(), late.size() - WakeGrid::kSeedWakes);
    expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
}

TEST_P(WakeGridAtRate, AWakeTooLateToTellIsTakenForTheNextRefreshAndMovesNoTargetAfterIt)
{
    Display shown = display();
    WakeGrid grid(rate());
    // Each target with the vertical blank it should be: the one after the wake's own, but for the
    // late wake, whose target is a refresh further on.
    std::vector<Given> given;
    for (int index = 0; index < 400; ++index) {
        const bool late = index == 200;
        const Wake wake = shown.wake(late ? tellable() + 0.1 / rate() : 0.0001);
        const auto refresh = grid.wake(wake.at);
        if (index == 201) {
            // The next wake came at the point already given.
            EXPECT_FALSE(refresh);
        } else if (refresh) {
            given.push_back({.target = refresh->next, .blank = wake.blank + (late ? 2 : 1)});
        }
    }
    ASSERT_EQ(given.size(), 400U - WakeGrid::kSeedWakes - 1);
    expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
}

TEST_P(WakeGridAtRate, AWakeThatComesEarlyIsNoRefresh)
{
    Display shown = display();
    WakeGrid grid(rate());
    std::vector<Given> given;
    for (int index = 0; index < 400; ++index) {
        const Wake wake = shown.wake(0.0001);
        if (const auto refresh = grid.wake(wake.at)) {
            given.push_back({.target = refresh->next, .blank = wake.blank});
        }
        if (index == 200) {
            // The wait returns again 0.3 of a period on, with no vertical blank.
            EXPECT_FALSE(grid.wake(wake.at + 0.3 * shown.period));
        }
    }
    ASSERT_EQ(given.size(), 400U - WakeGrid::kSeedWakes);
    expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
}

TEST_P(WakeGridAtRate, MissedWakesGiveTheRightPointAndLeaveThePeriodAlone)
{
    // One vertical blank missed, then a fifth of a second of them (a stalled machine).
    for (const double missedSeconds : {1.0 / rate(), 0.2}) {
        SCOPED_TRACE(missedSeconds);
        Display shown = display();
        WakeGrid grid(rate());
        // The same display with nothing missed, for its period.
        Display whole = display();
        WakeGrid undisturbed(rate());
        std::vector<Given> given;
        for (int index = 0; index < 600; ++index) {
            if (index == 300) {
                shown.miss(static_cast<std::int64_t>(std::llround(missedSeconds * rate())));
            }
            const Wake wake = shown.wake(0.0001);
            if (const auto refresh = grid.wake(wake.at)) {
                given.push_back({.target = refresh->next, .blank = wake.blank});
            }
            (void)undisturbed.wake(whole.wake(0.0001).at);
        }
        ASSERT_EQ(given.size(), 600U - WakeGrid::kSeedWakes);
        expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
        EXPECT_NEAR(grid.periodSeconds(), undisturbed.periodSeconds(), 1e-9);
    }
}

TEST_P(WakeGridAtRate, AfterSecondsWithoutAWakeItStartsAgainOnTheSameGrid)
{
    Display shown = display();
    WakeGrid grid(rate());
    auto before = targets(grid, shown, prompt(400));
    shown.miss(static_cast<std::int64_t>(std::llround(5.0 * rate())));
    // Nothing until the grid is placed again; then targets on the display's blanks as before.
    const Wake first = shown.wake(0.0001);
    EXPECT_FALSE(grid.wake(first.at));
    const auto after = targets(grid, shown, prompt(400));
    ASSERT_FALSE(after.empty());
    expectOnOneGrid(after, shown.period, kGridShareSeconds / 10.0);
    const auto blanks = static_cast<double>(after.front().blank - before.back().blank);
    EXPECT_NEAR(after.front().target - before.back().target, blanks * shown.period,
                kGridShareSeconds);
}

TEST_P(WakeGridAtRate, TheFirstTargetsAreAsSteadyAsLaterOnesWithALateWakeAmongTheFirst)
{
    // Among the wakes that only place the grid, or the very last of them, at which it is placed.
    for (const bool lastOne : {false, true}) {
        SCOPED_TRACE(lastOne ? "the wake the grid is placed at" : "two of the earlier ones");
        std::vector<double> late = prompt(600);
        if (lastOne) {
            late[WakeGrid::kSeedWakes - 1] = 0.5 / rate();
        } else {
            late[3] = 0.6 / rate();
            late[9] = 0.4 / rate();
        }
        Display shown = display();
        WakeGrid grid(rate());
        const auto given = targets(grid, shown, late);
        ASSERT_GT(given.size(), 500U);
        expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
        // The first target is where the settled grid puts it.
        const auto blanks = static_cast<double>(given.back().blank - given.front().blank);
        EXPECT_NEAR(given.back().target - given.front().target, blanks * shown.period,
                    kGridShareSeconds / 10.0);
    }
}

// A few wakes late in a row, as when another thread kept the processor for some refreshes, move
// no target, whichever of the last half second's wakes they are: the grid sits where most of
// those wakes put it. Placed by fewer of them, it would take the late ones for the display's.
TEST_P(WakeGridAtRate, AFewLateWakesInARowMoveNoTarget)
{
    std::vector<double> late = prompt(1200);
    const double lateness = std::min(0.002, 0.6 * tellable());
    // Every 37 wakes, so that the runs fall on every part of the wakes kept in turn.
    for (std::size_t run = 100; run + 3 < late.size(); run += 37) {
        late[run] = late[run + 1] = late[run + 2] = lateness;
    }
    Display shown = display();
    WakeGrid grid(rate());
    const auto given = targets(grid, shown, late);
    ASSERT_GT(given.size(), 1100U);
    expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
}

TEST_P(WakeGridAtRate, StartedAgainItFollowsAnotherDisplaysRate)
{
    Display shown = display();
    WakeGrid grid(rate());
    (void)targets(grid, shown, prompt(300));
    // The window moves to a display half as fast again.
    const double other = rate() * 1.5;
    Display moved{.period = 1.0 / (other * 1.00015), .time = shown.time};
    grid.restart(other);
    const auto given = targets(grid, moved, prompt(400));
    ASSERT_FALSE(given.empty());
    expectOnOneGrid(given, moved.period, kGridShareSeconds / 10.0);
}

// The editor hidden for some seconds and shown again: the layer starts its grid again, and the
// first targets are as steady as on a fresh grid, late wakes among the first and all. The wakes
// kept from before the pause are not counted with the new ones: the mode's period is a little off
// the display's, so over those seconds they have drifted from where its vertical blanks are now.
TEST_P(WakeGridAtRate, StartedAgainAfterAPauseItsFirstTargetsAreAsSteadyAsLaterOnes)
{
    Display shown = display();
    WakeGrid grid(rate());
    (void)targets(grid, shown, prompt(300));
    shown.miss(static_cast<std::int64_t>(std::llround(4.0 * rate())));
    grid.restart(rate());
    std::vector<double> late = prompt(400);
    late[3] = 0.6 / rate();
    late[9] = 0.4 / rate();
    const auto given = targets(grid, shown, late);
    ASSERT_GT(given.size(), 300U);
    expectOnOneGrid(given, shown.period, kGridShareSeconds / 10.0);
    const auto blanks = static_cast<double>(given.back().blank - given.front().blank);
    EXPECT_NEAR(given.back().target - given.front().target, blanks * shown.period,
                kGridShareSeconds / 10.0);
}

INSTANTIATE_TEST_SUITE_P(Rates, WakeGridAtRate, ::testing::Values(60.0, 75.0, 120.0, 144.0, 240.0),
                         [](const ::testing::TestParamInfo<double>& info) {
                             return std::to_string(static_cast<int>(info.param)) + "Hz";
                         });

} // namespace
} // namespace orizon::editor
