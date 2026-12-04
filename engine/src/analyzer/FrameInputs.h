#pragma once

#include "engine/Settings.h"

#include <cstddef>
#include <cstdint>

namespace orizon::engine::analysis {

// Everything that decides a frame other than new audio: the settings, what the page asked for,
// the freeze and the lanes shown. A frame with the same inputs and no new audio would be the last
// frame again. One value, compared and stored whole, so that an input added here is compared
// wherever inputs are.
struct FrameInputs
{
    Settings settings;
    std::size_t columns = 0;
    double panSeconds = 0.0;
    bool frozen = false;
    double viewStart = 0.0;
    double viewEnd = 1.0;
    std::uint32_t laneSet = 0;
    bool previewFix = false;
    std::uint64_t redraws = 0;

    bool operator==(const FrameInputs&) const = default;
};

} // namespace orizon::engine::analysis
