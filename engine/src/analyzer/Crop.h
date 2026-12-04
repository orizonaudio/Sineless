#pragma once

#include "engine/ChannelViews.h"
#include "engine/Reconstruction.h"
#include "engine/Reducer.h"
#include "engine/SampleSource.h"
#include "engine/SweepImage.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

// What a frame shows of a window or a sweep, in samples: the part read (Crop), reads round a
// sweep's wrap and past a window's ends, and the joins no wave is drawn across.
namespace orizon::engine::analysis {

// The part of a window that the screen shows, as indices of a block that starts `offset` samples
// before the window's first sample (index i is window position i - offset), with one extra point
// beyond each edge so a raw trace reaches the screen edges, and `lead` and `trail` more each side
// read only as neighbours for the wave between the samples (the raw view's reach for raw frames,
// the columns' for min/max columns); the frame drops them. With an offset, those neighbours may
// lie past the window's ends, read from the audio around it, NaN where none is held.
// `startFraction` is where the visible part starts, in samples from `first`.
struct Crop
{
    std::size_t first = 0;
    std::size_t end = 0;
    double startFraction = 0.0;
    double visibleSamples = 0.0;
    std::size_t lead = 0;
    std::size_t trail = 0;
    std::size_t offset = 0;
};

// The part of a window of `count` samples that the screen shows (Crop). The window starts
// `fraction` of a sample after its first sample. A window of no samples (a failed read, or a
// free-running span before its first column of audio) shows none. With a `margin`, up to that many
// more samples each side are read as neighbours for reconstructing the wave between the samples:
// within the window, or with `pastWindow` beyond its ends too, the block then starting `margin`
// samples before the window (Crop::offset), so its neighbours come from the audio around it.
inline Crop cropOf(double count, double fraction, double cropStart, double cropEnd,
                   std::size_t margin = 0, bool pastWindow = false)
{
    if (count < 1.0) {
        return {};
    }
    const double visibleFrom = fraction + cropStart * count;
    const double visibleTo = fraction + cropEnd * count;
    const auto first = static_cast<std::size_t>(
        std::clamp(std::floor(visibleFrom), 0.0, std::max(count - 1.0, 0.0)));
    const auto end = static_cast<std::size_t>(
        std::clamp(std::ceil(visibleTo) + 1.0, static_cast<double>(first) + 1.0, count));
    const std::size_t offset = pastWindow ? margin : 0;
    const std::size_t lead = std::min(margin, first + offset);
    const std::size_t trail = std::min(margin, static_cast<std::size_t>(count) - end + offset);
    const std::size_t blockFirst = first + offset - lead;
    return {.first = blockFirst,
            .end = end + offset + trail,
            .startFraction =
                visibleFrom + static_cast<double>(offset) - static_cast<double>(blockFirst),
            .visibleSamples = (cropEnd - cropStart) * count,
            .lead = lead,
            .trail = trail,
            .offset = offset};
}

// Fills `block` with window positions from `position` (a crop's first, less its offset) of a
// window of `count` samples that starts at `windowStart` in `source`: the window's own positions
// through `readWindow(from, destination)` (from a window position), and the neighbours past its
// ends as `source` holds them, NaN where it does not. A source that `holdsNone` of this window (a
// lane frozen at another rate or channel, placed past its hold) has no neighbours either, though it
// holds audio there. `scratch` holds at least the block. What `readWindow` returns (true when the
// block holds none of the window).
template <typename ReadWindow>
bool fillBlock(const SampleSource& source, int channels, protocol::ChannelView view,
               std::int64_t windowStart, std::int64_t count, std::int64_t position,
               std::span<float> block, std::span<float> scratch, const ReadWindow& readWindow,
               bool holdsNone = false)
{
    const auto size = static_cast<std::int64_t>(block.size());
    const std::int64_t inFirst = std::clamp<std::int64_t>(-position, 0, size);
    const std::int64_t inEnd = std::clamp<std::int64_t>(count - position, inFirst, size);
    const auto readMargin = [&](std::int64_t from, std::span<float> margin) {
        if (holdsNone) {
            std::ranges::fill(margin, std::numeric_limits<float>::quiet_NaN());
        } else {
            readViewHeldOrNaN(source, channels, view, windowStart + from, margin, scratch);
        }
    };
    if (inFirst > 0) {
        readMargin(position, block.first(static_cast<std::size_t>(inFirst)));
    }
    if (inEnd < size) {
        readMargin(position + inEnd, block.subspan(static_cast<std::size_t>(inEnd)));
    }
    if (inFirst == inEnd) {
        return true;
    }
    return readWindow(position + inFirst, block.subspan(static_cast<std::size_t>(inFirst),
                                                        static_cast<std::size_t>(inEnd - inFirst)));
}

// The samples of a block read with `crop`'s margins that the screen shows.
inline std::span<const float> shownPart(std::span<const float> block, const Crop& crop)
{
    const std::size_t lead = std::min(crop.lead, block.size());
    return block.subspan(lead, block.size() - lead - std::min(crop.trail, block.size() - lead));
}

// What a view shows of a window (cropOf's arguments) across `columns`, and its points per sample.
// One number decides the frame's mode, the samples shown: raw while there are at most as many as
// columns, drawn as the wave between them (at least kMinPointsPerSample points a sample, never
// straight) and read with the raw view's reach of neighbours each side; min/max columns otherwise,
// read with the columns' reach (kColumnReach) for the wave around their extreme samples. The
// neighbours decide what is read, never the mode. With `pastWindow`, they are read past the
// window's ends too (cropOf).
struct ViewCrop
{
    Crop crop;
    std::size_t factor = 1;
};

inline ViewCrop viewCropOf(double count, double fraction, double cropStart, double cropEnd,
                           std::size_t columns, bool pastWindow = false)
{
    const Crop shown = cropOf(count, fraction, cropStart, cropEnd);
    if (shown.end - shown.first > columns) {
        return {.crop = cropOf(count, fraction, cropStart, cropEnd, kColumnReach, pastWindow),
                .factor = 1};
    }
    return {.crop = cropOf(count, fraction, cropStart, cropEnd, kReconstructionReach, pastWindow),
            .factor = Reconstruction::pointsPerSample(shown.visibleSamples, columns)};
}

// The image position of a block's first sample, read with `crop` from a sweep image: before the
// image's first position when its neighbours are read across the wrap (Crop::offset).
inline std::int64_t blockStart(const Crop& crop)
{
    return static_cast<std::int64_t>(crop.first) - static_cast<std::int64_t>(crop.offset);
}

// `position` taken round an image of `count` samples, into [0, count).
inline std::int64_t wrapped(std::int64_t position, std::int64_t count)
{
    const std::int64_t rest = position % count;
    return rest < 0 ? rest + count : rest;
}

// Reads image positions from `position` into `into` through `read(first, destination)`, which
// reads within the image, going round its wrap: a sweep's screen is written cyclically, the
// position after its last the next sample of the audio (the next pass's first) unless a join lies
// there, which the seams mark. False if a read fails or the image is empty.
template <typename Read>
bool readWrapped(const Read& read, std::uint64_t count, std::int64_t position,
                 std::span<float> into)
{
    if (count == 0) {
        return into.empty();
    }
    std::size_t done = 0;
    auto from = static_cast<std::uint64_t>(wrapped(position, static_cast<std::int64_t>(count)));
    while (done < into.size()) {
        const std::size_t length =
            std::min<std::size_t>(into.size() - done, static_cast<std::size_t>(count - from));
        if (!read(from, into.subspan(done, length))) {
            return false;
        }
        done += length;
        from = 0;
    }
    return true;
}

// Calls `apply(from, end)` with the block indices that image positions [first, end) of an image of
// `count` samples fall on, in a block of `size` read with `crop`, round the wrap. The positions
// may reach a little past the image's ends (a change widened by what it reaches).
template <typename Apply>
void forEachInBlock(std::int64_t first, std::int64_t end, const Crop& crop, std::size_t size,
                    std::uint64_t count, const Apply& apply)
{
    const auto length = static_cast<std::int64_t>(count);
    for (const std::int64_t turn : {-length, std::int64_t{0}, length}) {
        const std::int64_t from = std::max<std::int64_t>(first + turn - blockStart(crop), 0);
        const std::int64_t to =
            std::min<std::int64_t>(end + turn - blockStart(crop), static_cast<std::int64_t>(size));
        if (from < to) {
            apply(static_cast<std::size_t>(from), static_cast<std::size_t>(to));
        }
    }
}

// Adds to `seams` the block indices that image position `join` (the first after a join) falls on,
// in a block read with `crop` from an image of `count` samples, round the wrap: a join at a
// block's first sample has nothing before it to join.
inline void addSeam(std::int64_t join, const Crop& crop, std::uint64_t count,
                    std::vector<std::size_t>& seams)
{
    if (count == 0) {
        return;
    }
    const auto length = static_cast<std::int64_t>(count);
    const auto size = static_cast<std::int64_t>(crop.end - crop.first);
    for (std::int64_t index = wrapped(join - blockStart(crop), length); index < size;
         index += length) {
        if (index > 0) {
            seams.push_back(static_cast<std::size_t>(index));
        }
    }
}

// Adds to `seams` where a sweep's playhead, at `position` (0 to 1) of an image of `count` samples,
// falls in a block read with `crop`: the first sample of the previous pass. None with no playhead
// (a negative position).
inline void addPlayhead(double position, std::uint64_t count, const Crop& crop,
                        std::vector<std::size_t>& seams)
{
    if (position >= 0.0) {
        addSeam(std::llround(position * static_cast<double>(count)), crop, count, seams);
    }
}

// Adds to `seams` an image's joins (SweepImage::joins) that lie in `crop`, as indices into it,
// round the wrap; and, while it shows a part (a frozen shorter span rebuilt from the held audio),
// that part's two edges, beside which the image's own samples are of another layout. For a lane
// drawn lined up, each lies `shift` samples before where the image has it.
inline void addJoins(const SweepImage& image, const Crop& crop, std::vector<std::size_t>& seams,
                     std::ptrdiff_t shift = 0)
{
    for (const std::uint64_t join : image.joins()) {
        addSeam(static_cast<std::int64_t>(join) - shift, crop, image.length(), seams);
    }
    if (const auto part = image.shownPart()) {
        addSeam(static_cast<std::int64_t>(part->first) - shift, crop, image.length(), seams);
        addSeam(static_cast<std::int64_t>(part->end) - shift, crop, image.length(), seams);
    }
}

// Merges `ranges` that overlap or touch, in place, in position order: the positions where several
// tracks' sweeps changed (all of them alike, as tracks play together) are then summed once.
inline void mergeRanges(std::vector<SweepImage::Range>& ranges)
{
    std::ranges::sort(ranges, {}, &SweepImage::Range::first);
    std::size_t kept = 0;
    for (std::size_t index = 0; index < ranges.size(); ++index) {
        if (kept > 0 && ranges[index].first <= ranges[kept - 1].end) {
            ranges[kept - 1].end = std::max(ranges[kept - 1].end, ranges[index].end);
        } else {
            ranges[kept++] = ranges[index];
        }
    }
    ranges.resize(kept);
}

} // namespace orizon::engine::analysis
