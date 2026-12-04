#include "analyzer/LaneMapping.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace orizon::engine::analysis {

std::int64_t LaneMapping::sweepIndex(const MusicalStamp& ownLatest, const MusicalStamp& laneLatest,
                                     double ownRate, double laneRate, std::uint64_t ownIndex)
{
    constexpr double kOffsetToleranceSeconds = 0.001;
    // Placements, each as audio arrives and for each frame: about 0.6 s with 512-sample blocks at
    // 48 kHz, longer with longer blocks.
    constexpr int kOffsetPersistence = 100;
    const double scale = laneRate / ownRate;
    const std::int64_t measured =
        static_cast<std::int64_t>(laneLatest.sampleIndex) -
        std::llround(Timeline::sampleIndexAt(ownLatest, laneLatest.quarterNotes, ownRate) * scale);
    if (!indexOffset ||
        std::llabs(measured - *indexOffset) <= std::llround(kOffsetToleranceSeconds * laneRate) ||
        ++offsetDisagreements > kOffsetPersistence) {
        indexOffset = measured;
        offsetDisagreements = 0;
    }
    return std::llround(static_cast<double>(ownIndex) * scale) + *indexOffset;
}

std::uint64_t LaneMapping::windowStart(const MusicalStamp& ownClock, const MusicalStamp& laneClock,
                                       std::uint64_t ownStart, double sampleRate)
{
    const double startQuarterNotes = Timeline::quarterNotesAt(ownClock, ownStart, sampleRate);
    return static_cast<std::uint64_t>(std::max(
        std::round(Timeline::sampleIndexAt(laneClock, startQuarterNotes, sampleRate)), 0.0));
}

} // namespace orizon::engine::analysis
