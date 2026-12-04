#pragma once

#include "analyzer/Crop.h"
#include "engine/Analyzer.h"
#include "engine/BlockStats.h"
#include "engine/FrameEncoder.h"
#include "engine/Reconstruction.h"
#include "engine/Reducer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace orizon::engine::analysis {

constexpr std::uint8_t flag(protocol::FrameFlag value)
{
    return static_cast<std::uint8_t>(value);
}

// Lane `index`'s bit in a frame's `invalidLanes`: the lanes, then the sum after them.
static_assert(kMaxLanes < 32, "every lane and the sum have a bit");
inline std::uint32_t laneBit(std::size_t index)
{
    return std::uint32_t{1} << index;
}

// Whether any of `samples` is not finite (NaN or infinite, from a broken signal upstream).
inline bool holdsInvalid(std::span<const float> samples)
{
    return !std::ranges::all_of(samples, [](float sample) { return std::isfinite(sample); });
}

// Whether the blocks of `stats` holding samples [first, end) have any that is not finite.
inline bool holdsInvalid(const BlockStats& stats, std::size_t first, std::size_t end)
{
    const std::size_t block = stats.blockSamples();
    const std::span<const BlockStats::Block> blocks = stats.blocks();
    const std::size_t firstBlock = std::min(first / block, blocks.size());
    const std::size_t endBlock = std::min((end + block - 1) / block, blocks.size());
    return std::any_of(blocks.begin() + static_cast<std::ptrdiff_t>(firstBlock),
                       blocks.begin() + static_cast<std::ptrdiff_t>(endBlock),
                       [](const BlockStats::Block& level) { return level.invalid > 0; });
}

// A frame's points while it is built: the views' or lanes' blocks one after another (and, after
// them, a Compare frame's matches), with the scratch that reduces a window afresh and draws the
// wave between a raw frame's samples.
class FrameBody
{
public:
    std::vector<float> data;

    // Reduces `samples`, a block read with `crop`'s neighbours, into `columns` columns or its
    // raw points, appended to the frame. Returns the mode it came out in.
    protocol::FrameMode appendAfresh(std::span<const float> samples, const Crop& crop,
                                     std::size_t columns);
    // Replaces each of the first `blocks` blocks of a raw frame's points, read with `crop`'s
    // neighbours, by the wave through its samples at `factor` points per sample, with no curve
    // across any of `seams(block)`, the joins in that block (a view's, a lane's, the sum's), as
    // indices into it. Data after the blocks is kept.
    void reconstruct(FrameHeaderValues& header, std::size_t blocks, const Crop& crop,
                     std::size_t factor,
                     const std::function<std::span<const std::size_t>(std::size_t)>& seams);

private:
    std::vector<float> reduced;
    // Min/max columns of windows reduced afresh: the wave around their extreme samples.
    ColumnPeaks columnPeaks;
    // Raw frames: the wave between the samples.
    Reconstruction reconstruction;
    std::vector<float> upsampled;
    std::vector<float> reconstructed;
};

} // namespace orizon::engine::analysis
