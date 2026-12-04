#pragma once

#include "analyzer/Crop.h"
#include "engine/FrameEncoder.h"
#include "engine/Reconstruction.h"
#include "engine/Reducer.h"

#include <cstddef>
#include <functional>
#include <span>
#include <vector>

namespace orizon::engine::analysis {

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
