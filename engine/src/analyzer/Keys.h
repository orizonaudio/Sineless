#pragma once

#include "engine/Analyzer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

// What the analysis keeps from frame to frame, and the records of what it was built from.
namespace orizon::engine::analysis {

// A sum's recomputation spread over frames: `remaining` positions from `cursor`, wrapping.
struct SumRefresh
{
    std::size_t cursor = 0;
    std::size_t remaining = 0;
};

// What a structure kept from frame to frame was built from, and the lanes frame it last
// followed. A Beats sum (its levels per block, its columns) is brought up to date only where
// each frame's audio changed it, so it holds what it is asked for only if it was built from
// the same parts and has followed every lanes frame since: one that a frame left out (Compare
// off meanwhile) missed the audio placed then, and is redone. The one test for both.
struct Kept
{
    std::vector<std::int64_t> key;
    std::uint64_t frame = 0; // 0: never built.

    // Whether it holds `next` as of the frame before `now`.
    [[nodiscard]] bool holds(const std::vector<std::int64_t>& next, std::uint64_t now) const
    {
        return frame != 0 && frame + 1 >= now && key == next;
    }
    // The same, noting that it follows `next` from frame `now` on: the caller redoes it when
    // it did not hold.
    bool follows(const std::vector<std::int64_t>& next, std::uint64_t now)
    {
        const bool held = holds(next, now);
        key = next;
        frame = now;
        return held;
    }
};

// Goes on with a sum's pending recomputation (an Analyzer::Impl::SumRefresh): up to `step`
// positions of a span of `length`, from where it stopped, wrapping at the end.
template <typename Refresh, typename Update>
void continueRefresh(Refresh& refresh, std::size_t length, std::size_t step, const Update& update)
{
    if (length == 0) {
        refresh = {};
        return;
    }
    std::size_t budget = std::min(std::max<std::size_t>(step, 1), refresh.remaining);
    refresh.remaining -= budget;
    while (budget > 0) {
        refresh.cursor %= length;
        const std::size_t run = std::min(budget, length - refresh.cursor);
        update(refresh.cursor, refresh.cursor + run);
        refresh.cursor += run;
        budget -= run;
    }
}

// How many positions of a sum of `parts` tracks to recompute per frame, as one of `shares`
// recomputations under way together, which share the frame's kSumRefreshSamples.
inline std::size_t refreshStep(std::size_t parts, std::size_t shares)
{
    return kSumRefreshSamples / std::max<std::size_t>(shares, 1) / std::max<std::size_t>(parts, 1);
}

} // namespace orizon::engine::analysis
