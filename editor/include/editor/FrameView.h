#pragma once

#include "protocol/Protocol.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace orizon::editor {

// Every header value an editor that draws the traces itself reads from a frame, but the playhead's
// position and the views or lanes themselves: what places the traces. Two frames that differ in
// any of them are drawn afresh, whole (PictureChange); a value the renderers come to read belongs
// here, so that it is compared with the rest.
struct FramePlacement
{
    protocol::FrameMode mode = protocol::FrameMode::kRaw;
    std::uint8_t flags = 0;
    std::uint32_t pointCount = 0;
    std::uint32_t laneSet = 0;
    float startFraction = 0.0f;
    double cycleStart = 0.0;
    float spanQuarterNotes = 0.0f;
    float barQuarterNotes = 0.0f;
    double viewStart = 0.0;
    double viewEnd = 1.0;
    float visibleSamples = 0.0f;
    // The rate of the audio the frame shows, which turns its points into time.
    float sampleRate = 0.0f;
    // Points per sample of a raw frame: above 1, the wave between the samples is reconstructed.
    std::uint32_t pointsPerSample = 1;
    // Compare frames: what the last lane is, the tracks' sum or their difference.
    protocol::CompareLane compareLane = protocol::CompareLane::kSum;

    bool operator==(const FramePlacement&) const = default;
};

// What an editor that draws the traces itself reads from a frame (protocol/src/frame.ts): the
// header fields that place the traces, the views or lanes (spans into the frame's bytes), and
// Compare's matches. A view of the bytes, which must outlive it; nullopt when they are shorter than
// the header announces, as the page's decoder refuses them.
struct FrameView : FramePlacement
{
    double cursor = -1.0;
    // A free-running frame whose columns sit on the grid fixed to absolute sample positions: the
    // grid's index of its first column, from which a renderer takes how far the traces it kept
    // have moved (PictureChange). NaN in every other frame.
    double gridColumn = std::numeric_limits<double>::quiet_NaN();
    // Views present, in ChannelView order, each with its ChannelView index; empty in lane frames.
    struct View
    {
        int channelView = 0;
        std::span<const float> values;
    };
    std::vector<View> views;
    std::vector<std::span<const float>> lanes;

    [[nodiscard]] bool has(protocol::FrameFlag flag) const
    {
        return (flags & static_cast<std::uint8_t>(flag)) != 0;
    }
    [[nodiscard]] bool compared() const { return has(protocol::FrameFlag::kCompared); }

    static std::optional<FrameView> read(std::span<const std::byte> bytes);
};

} // namespace orizon::editor
