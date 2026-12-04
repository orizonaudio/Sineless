#pragma once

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

} // namespace orizon::engine::analysis
