#pragma once

#include "engine/Timeline.h"

#include <cstdint>
#include <optional>

namespace orizon::engine::analysis {

// Where this track's sample is in another track's capture. Instances share no sample clock: each
// capture counts from its own start, and the only common reference is the host's musical position
// (AD-15), which every instance's timeline follows. Both time bases ask here.
//
// The two answers are not the same answer yet. Beats (sweepIndex) keeps an offset between the two
// captures, measured at every placement and kept through a measurement that disagrees for a
// moment, scales this track's indices to the lane's rate, and has no answer until both instances
// have played with a host position (known). Trigger and Free (windowStart) go through the two
// clocks afresh at every frame, at one rate, with none of those rules. Giving both the first
// answer changes what Trigger and Free show before the first play and between tracks at different
// rates: AD-15 and FR-14.4 state today's, so that is the owner's decision.
class LaneMapping
{
public:
    // Whether the two timelines say which audio was played together: only once both have played
    // with a host position. Before that each runs on from where it started; after it, also while
    // stopped, every clock runs on from the same last position.
    [[nodiscard]] static bool known(const MusicalStamp& ownLatest, const MusicalStamp& laneLatest)
    {
        return ownLatest.anchored && laneLatest.anchored;
    }

    // Beats, live: the lane's capture index of the audio played with this track's `ownIndex`,
    // from the two tracks' newest stamps. The same audio has indices a constant apart, measured
    // here; a measurement more than a millisecond off the one kept means one track has seen a
    // transport jump the other has not yet, and is taken only when it lasts (the offset itself
    // changed, as when a track's processing restarted). At any rates: this track's indices count
    // at its rate, so they are scaled to the lane's before the offset, in the lane's samples, is
    // added.
    [[nodiscard]] std::int64_t sweepIndex(const MusicalStamp& ownLatest,
                                          const MusicalStamp& laneLatest, double ownRate,
                                          double laneRate, std::uint64_t ownIndex);
    // Nothing is known of the two captures any more (this track's blocks stopped, or a track has
    // not played with a position): the next measurement is taken as it is.
    void forget() { indexOffset.reset(); }

    // Trigger and Free: where a window starting at this track's `ownStart` starts in the lane's
    // capture, through this track's clock to quarter notes and the lane's clock back to a sample
    // index, both at `sampleRate`.
    [[nodiscard]] static std::uint64_t windowStart(const MusicalStamp& ownClock,
                                                   const MusicalStamp& laneClock,
                                                   std::uint64_t ownStart, double sampleRate);

private:
    // The lane's index of the audio played with this track's index i is i (scaled) + indexOffset,
    // and how many placements in a row a measurement disagreed with it.
    std::optional<std::int64_t> indexOffset;
    int offsetDisagreements = 0;
};

} // namespace orizon::engine::analysis
