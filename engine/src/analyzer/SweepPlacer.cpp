#include "analyzer/SweepPlacer.h"

namespace orizon::engine::analysis {

SweepPlacer::SweepPlacer(AnalysisWork& work) : work(work) {}

// Positions come from the timeline's records, made where the audio thread saw them, so audio
// placed a delay behind the newest is placed by the position it was played at, whatever this
// sweep was doing when it arrived (frozen, in Trigger or Free, in the other display mode): a
// transport jump (a loop, a relocation, stop and start) moves the sweep only when the playhead
// reaches it, and never moves audio played before it (FR-9.2). Callers start no earlier than the
// source's oldest sample: a fresh image would otherwise replay every record kept, for audio long
// gone.
MusicalStamp SweepPlacer::placeThroughChanges(
    const Timeline& timeline, std::uint64_t from, std::uint64_t to, const MusicalStamp& fallback,
    const std::function<void(const MusicalStamp&, std::uint64_t)>& placeBefore)
{
    const std::size_t count = timeline.positionsSince(from, positions);
    if (count == 0) {
        return fallback;
    }
    std::size_t current = 0;
    for (std::size_t next = 1; next < count && positions[next].sampleIndex <= to; ++next) {
        if (positions[next].sampleIndex > from) {
            placeBefore(positions[current], positions[next].sampleIndex);
        }
        current = next;
    }
    return positions[current];
}

MusicalStamp SweepPlacer::clockAt(const Timeline& timeline, std::uint64_t end,
                                  const MusicalStamp& fallback)
{
    // The one in effect at `end` comes first, then each recorded after it. With none after, the
    // newest position places the hold as well (and as before, to the last rounding).
    return timeline.positionsSince(end, positions) >= 2 ? positions[0] : fallback;
}

} // namespace orizon::engine::analysis
