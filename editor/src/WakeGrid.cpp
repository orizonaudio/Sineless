#include "editor/WakeGrid.h"

#include <algorithm>
#include <cmath>

namespace orizon::editor {
namespace {

// The upper median, as the display clock takes its own (engine::FramePacing).
template <std::size_t Size> double median(std::array<double, Size> values, std::size_t count)
{
    const auto end = values.begin() + static_cast<std::ptrdiff_t>(count);
    std::sort(values.begin(), end);
    return values[count / 2];
}

} // namespace

WakeGrid::WakeGrid(double nominalHertz) : period(1.0 / nominalHertz) {}

void WakeGrid::restart(double nominalHertz)
{
    period = 1.0 / nominalHertz;
    startAgain();
}

void WakeGrid::startAgain()
{
    wakeCount = 0;
    nextWake = 0;
    seeded = 0;
    lastWake.reset();
    point.reset();
}

double WakeGrid::placeAgainst(double against) const
{
    std::array<double, kWakesKept> remainders{};
    for (std::size_t index = 0; index < wakeCount; ++index) {
        const double distance = wakes[index] - against;
        remainders[index] = distance - std::round(distance / period) * period;
    }
    return median(remainders, wakeCount);
}

std::optional<WakeGrid::Refresh> WakeGrid::wake(double seconds)
{
    if (lastWake && seconds - *lastWake > kRestartGapSeconds) {
        startAgain();
    }
    lastWake = seconds;
    wakes[nextWake] = seconds;
    nextWake = (nextWake + 1) % kWakesKept;
    wakeCount = std::min(wakeCount + 1, kWakesKept);

    if (seeded < kSeedWakes) {
        ++seeded;
        if (seeded == kSeedWakes) {
            point = seconds + placeAgainst(seconds);
        }
        return std::nullopt;
    }
    const double periods = std::floor((seconds - *point) / period + kEarlyShare);
    if (periods < 1.0) {
        return std::nullopt;
    }
    *point += periods * period;
    const double off = placeAgainst(*point);
    *point += off * kGridPull;
    period += off * kPeriodPull;
    return Refresh{.blank = *point, .next = *point + period};
}

} // namespace orizon::editor
