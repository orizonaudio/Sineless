#include "editor/PresentedCounts.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace orizon::editor {

void PresentedCounts::add(double presentedTime, double periodSeconds)
{
    if (presentedTime <= 0.0) {
        dropped.fetch_add(1);
        return;
    }
    presented.fetch_add(1);
    const double previous = last.exchange(presentedTime);
    if (previous <= 0.0 || periodSeconds <= 0.0 || presentedTime <= previous) {
        return;
    }
    const auto refreshes =
        static_cast<std::uint64_t>(std::floor((presentedTime - previous) / periodSeconds + 0.5));
    if (refreshes > 1) {
        withoutNewFrame.fetch_add(refreshes - 1);
    }
    if (refreshes > 0) {
        intervals[std::min<std::uint64_t>(refreshes, kIntervalCounts) - 1].fetch_add(1);
        period.store(periodSeconds);
    }
}

PresentedCounts::Totals PresentedCounts::totals() const
{
    Totals totals{.presented = presented.load(),
                  .dropped = dropped.load(),
                  .refreshesWithoutNewFrame = withoutNewFrame.load(),
                  .intervals = {},
                  .periodSeconds = period.load()};
    for (std::size_t index = 0; index < kIntervalCounts; ++index) {
        totals.intervals[index] = intervals[index].load();
    }
    return totals;
}

PresentedIntervals
presentedIntervals(const std::array<std::uint64_t, PresentedCounts::kIntervalCounts>& intervals,
                   int ticksPerFrame, double periodSeconds)
{
    PresentedIntervals out;
    std::uint64_t late = 0;
    std::size_t longest = 0;
    for (std::size_t index = 0; index < intervals.size(); ++index) {
        out.count += intervals[index];
        if (intervals[index] > 0) {
            longest = index;
            if (std::cmp_greater(index + 1, ticksPerFrame)) {
                late += intervals[index];
            }
        }
    }
    if (out.count == 0 || !(periodSeconds > 0.0)) {
        return out;
    }
    // The refreshes of the interval at a position among all of them in rising order.
    const auto refreshesAt = [&](double fraction) {
        const auto position =
            static_cast<std::uint64_t>(std::llround(fraction * static_cast<double>(out.count - 1)));
        std::uint64_t before = 0;
        for (std::size_t index = 0; index < intervals.size(); ++index) {
            before += intervals[index];
            if (position < before) {
                return index + 1;
            }
        }
        return longest + 1;
    };
    const auto milliseconds = [&](std::size_t refreshes) {
        return static_cast<double>(refreshes) * periodSeconds * 1000.0;
    };
    out.medianMs = milliseconds(refreshesAt(0.5));
    out.p95Ms = milliseconds(refreshesAt(0.95));
    out.p99Ms = milliseconds(refreshesAt(0.99));
    out.maxMs = milliseconds(longest + 1);
    out.lateShare = static_cast<double>(late) / static_cast<double>(out.count);
    return out;
}

void PresentedDelay::add(double seconds)
{
    const std::scoped_lock lock(mutex);
    delays[next] = seconds;
    next = (next + 1) % kPictures;
    count = std::min(count + 1, kPictures);
}

void PresentedDelay::restart()
{
    const std::scoped_lock lock(mutex);
    count = 0;
    next = 0;
}

double PresentedDelay::medianSeconds() const
{
    std::array<double, kPictures> sorted{};
    std::size_t held = 0;
    {
        const std::scoped_lock lock(mutex);
        sorted = delays;
        held = count;
    }
    if (held == 0) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(held);
    std::sort(sorted.begin(), end);
    // The middle one, or the mean of the middle two.
    const std::size_t upper = held / 2;
    return held % 2 == 1 ? sorted[upper] : (sorted[upper - 1] + sorted[upper]) / 2.0;
}

} // namespace orizon::editor
