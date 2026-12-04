#pragma once

#include "engine/Analyzer.h"
#include "engine/BlockStats.h"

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

// One part of a sum, as a key: its track, its shift in whole samples, and its gain and the
// fraction of a sample beyond the shift by their bits, so that any change of them is another part.
struct PartKey
{
    std::uint64_t serial = 0;
    std::ptrdiff_t offset = 0;
    std::int32_t gainBits = 0;
    std::int32_t fractionBits = 0;

    bool operator==(const PartKey&) const = default;
};

// What a sum's levels per block were built from: the sweep's length and each part as summed.
struct SumKey
{
    std::size_t length = 0;
    std::vector<PartKey> parts;

    bool operator==(const SumKey&) const = default;
};

// What a lane's levels as shifted were built from: the sweep's length, the shift, and whether the
// part is lined up (an aligned part is empty where it has no audio, which one a fix shifts is not).
struct ShiftKey
{
    std::size_t length = 0;
    std::ptrdiff_t offset = 0;
    std::int32_t fractionBits = 0;
    bool aligned = false;

    bool operator==(const ShiftKey&) const = default;
};

// What a lane's own columns were drawn from, when not its audio as recorded: its alignment.
struct FeedKey
{
    std::ptrdiff_t offset = 0;
    std::int32_t gainBits = 0;
    std::int32_t fractionBits = 0;

    bool operator==(const FeedKey&) const = default;
};

// What a sweep's sum lane was drawn over: the sweep's length, the part drawn and the columns.
struct SumGeometry
{
    std::size_t length = 0;
    std::size_t drawFirst = 0;
    std::size_t drawEnd = 0;
    std::size_t columns = 0;

    bool operator==(const SumGeometry&) const = default;
};

// What a window's rolled sum columns were reduced from: the window's length, the columns and the
// parts.
struct RollKey
{
    std::size_t count = 0;
    std::size_t columns = 0;
    std::vector<PartKey> parts;

    bool operator==(const RollKey&) const = default;
};

// What a structure kept from frame to frame was built from (its key), and the lanes frame it last
// followed. A Beats sum (its levels per block, its columns) is brought up to date only where
// each frame's audio changed it, so it holds what it is asked for only if it was built from
// the same key and has followed every lanes frame since: one that a frame left out (Compare
// off meanwhile) missed the audio placed then, and is redone. The one test for both.
template <typename Key> struct Kept
{
    Key key{};
    std::uint64_t frame = 0; // 0: never built.

    // Whether it holds `next` as of the frame before `now`.
    [[nodiscard]] bool holds(const Key& next, std::uint64_t now) const
    {
        return frame != 0 && frame + 1 >= now && key == next;
    }
    // The same, noting that it follows `next` from frame `now` on: the caller redoes it when
    // it did not hold.
    bool follows(const Key& next, std::uint64_t now)
    {
        const bool held = holds(next, now);
        key = next;
        frame = now;
        return held;
    }
};

// A sum's levels per block as they are kept: the levels, their recomputation under way, the key
// this frame asks them for, and what they were built from.
template <typename Key> struct KeptLevels
{
    BlockStats stats;
    SumRefresh refresh;
    Key key{};
    Kept<Key> kept;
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
