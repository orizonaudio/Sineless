#pragma once

#include "editor/FrameView.h"
#include "editor/TraceGeometry.h"
#include "protocol/Protocol.h"

#include <array>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <variant>
#include <vector>

namespace orizon::editor {

// Red, green, blue and alpha, 0 to 1 (sRGB, not premultiplied).
using Rgba = std::array<float, 4>;

// What only the page knows about drawing the traces, from its traceView message
// (protocol/src/messages.ts, TraceViewMessage): the view window on screen, the layout, the trace
// shape, the vertical scale, the Waiting dim, the line width, the colours and the grid the page
// draws.
struct TraceView
{
    ViewWindow view;
    protocol::ViewLayout layout = protocol::ViewLayout::kOverlaid;
    // Each trace's wave as a line, or the area between it and zero.
    protocol::TraceShape traceShape = protocol::TraceShape::kLine;
    double verticalScaleDb = 0.0;
    bool dim = false;
    // The overlaid trace highlighted (FR-16.4): a view in Single, a lane's track id (an id of
    // `laneSets`) in Multi, or none.
    std::optional<std::variant<protocol::ChannelView, std::int64_t>> highlight;
    double lineWidth = 1.0;
    // The lanes the page lays out for a frame with no views and no lanes (No tempo).
    std::size_t emptyFrameLanes = 1;
    std::array<Rgba, protocol::kChannelViewCount> viewColours{};
    struct LaneColour
    {
        std::int64_t id = 0;
        Rgba colour{};
        bool own = false; // This track's.

        bool operator==(const LaneColour&) const = default;
    };
    struct LaneSet
    {
        std::uint32_t laneSet = 0;
        std::vector<LaneColour> lanes;

        bool operator==(const LaneSet&) const = default;
    };
    std::vector<LaneSet> laneSets;
    std::vector<Rgba> fallbackColours;
    Rgba sumColour{};
    Rgba screen{};
    Rgba grid{};
    Rgba axis{};
    Rgba cursor{};
    Rgba cancellation{};
    // A difference's lane: what only the other tracks cover, and what only this track does.
    Rgba gained{};
    Rgba lost{};
    // The grid the page draws (its gridChoice).
    protocol::GridType gridType = protocol::GridType::kGrid;
    protocol::GridDensity gridTime = protocol::GridDensity::kMedium;
    protocol::GridDensity gridLevel = protocol::GridDensity::kMedium;
    protocol::BeatDivision beatDivision = protocol::BeatDivision::kRegular;

    // Whether two trace views draw a frame alike: any difference draws it afresh (PictureChange).
    bool operator==(const TraceView&) const = default;

    // A frame's lane colours, as the page picks them: its lane set's (the newest held when the
    // frame's is not), the Sum's last in Compare; by position from the fallback palette when the
    // count does not match.
    [[nodiscard]] std::vector<Rgba> laneColours(const FrameView& frame) const;
    // Which of a frame's lanes is this track's (the first, when its lane set is not held yet).
    [[nodiscard]] std::size_t ownLane(const FrameView& frame) const;
    // Which of the frame's traces is highlighted: the view's index among the frame's views, or the
    // lane whose track id it is in the lane styles the colours come from (the frame's set, else the
    // newest held); none when those do not match the frame's lanes or name no such trace.
    [[nodiscard]] std::optional<std::size_t> highlightedTrace(const FrameView& frame) const;

    // The message parsed, or nullopt when any field is missing, of the wrong type, not finite or
    // out of range: the editor keeps the last good one (QS-7).
    static std::optional<TraceView> parse(const nlohmann::json& message);
};

// The screen's padding box in the container, in its points from the top left, worked out from the
// container's size and the page's insets (protocol/src/limits.ts): the page lays out at its
// minimum width when a host holds the view narrower, and the height is floored at one point,
// where `visible` is false (a host holding the window shorter than the toolbar and status bar).
struct ScreenRect
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    bool visible = true;

    static ScreenRect of(double containerWidth, double containerHeight);
};

} // namespace orizon::editor
