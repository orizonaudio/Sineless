#include "analyzer/FrameBody.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace orizon::engine::analysis {

protocol::FrameMode FrameBody::appendAfresh(std::span<const float> samples, const Crop& crop,
                                            std::size_t columns)
{
    const protocol::FrameMode mode =
        reduceToColumns(samples, crop.lead, crop.trail, columns, reduced, kNoSeam, &columnPeaks);
    data.insert(data.end(), reduced.begin(), reduced.end());
    return mode;
}

void FrameBody::reconstruct(FrameHeaderValues& header, std::size_t blocks, const Crop& crop,
                            std::size_t factor,
                            const std::function<std::span<const std::size_t>(std::size_t)>& seams)
{
    const std::size_t points = header.pointCount;
    if (header.mode != protocol::FrameMode::kRaw || points == 0 ||
        (factor <= 1 && crop.lead + crop.trail == 0)) {
        return;
    }
    blocks = std::min(blocks, data.size() / points);
    reconstructed.clear();
    for (std::size_t block = 0; block < blocks; ++block) {
        reconstruction.upsample(std::span(data).subspan(block * points, points), crop.lead,
                                crop.trail, factor, upsampled, seams(block));
        reconstructed.insert(reconstructed.end(), upsampled.begin(), upsampled.end());
    }
    // Data after the blocks (a Compare frame's matches) is kept as it is.
    reconstructed.insert(reconstructed.end(),
                         data.begin() + static_cast<std::ptrdiff_t>(blocks * points), data.end());
    std::swap(data, reconstructed);
    header.pointCount = static_cast<std::uint32_t>(upsampled.size());
    header.startFraction = static_cast<float>(crop.startFraction - static_cast<double>(crop.lead));
    header.pointsPerSample = static_cast<std::uint32_t>(std::max<std::size_t>(factor, 1));
}

} // namespace orizon::engine::analysis
