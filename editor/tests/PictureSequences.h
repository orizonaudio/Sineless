#pragma once

#include "editor/FrameView.h"
#include "editor/TraceView.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Frames and trace views altered a step at a time, for the tests of what is drawn again from one
// frame to the next: of the change found (PictureChangeTests) and of each renderer's picture of
// it, which has to be the picture drawn from scratch.

namespace orizon::editor {

inline std::size_t valuesPerPoint(const FrameView& frame)
{
    return frame.mode == protocol::FrameMode::kMinMax ? 2 : 1;
}

inline std::size_t blockCount(const FrameView& frame)
{
    return frame.views.size() + frame.lanes.size();
}

// Where a value of block `block` at point `point` is in the frame's bytes.
inline std::size_t valueOffset(const FrameView& frame, std::size_t block, std::size_t point,
                               std::size_t within)
{
    const std::size_t perBlock = std::size_t{frame.pointCount} * valuesPerPoint(frame);
    return protocol::FrameHeader::kSize +
           (block * perBlock + point * valuesPerPoint(frame) + within) * sizeof(float);
}

inline void setValue(std::vector<std::byte>& bytes, const FrameView& frame, std::size_t block,
                     std::size_t point, std::size_t within, float value)
{
    std::memcpy(bytes.data() + valueOffset(frame, block, point, within), &value, sizeof(float));
}

inline float valueAt(const std::vector<std::byte>& bytes, const FrameView& frame, std::size_t block,
                     std::size_t point, std::size_t within)
{
    float value = 0.0f;
    std::memcpy(&value, bytes.data() + valueOffset(frame, block, point, within), sizeof(float));
    return value;
}

// The frame's bytes with the points [first, end) of one view or lane holding other values: a
// number where there was none, another number where there was one.
inline std::vector<std::byte> pointsAlteredIn(const std::vector<std::byte>& from, std::size_t block,
                                              std::size_t first, std::size_t end)
{
    std::vector<std::byte> bytes = from;
    const FrameView frame = FrameView::read(from).value_or(FrameView{});
    for (std::size_t point = first; point < end; ++point) {
        for (std::size_t within = 0; within < valuesPerPoint(frame); ++within) {
            const float value = valueAt(bytes, frame, block, point, within);
            setValue(bytes, frame, block, point, within,
                     std::isfinite(value) ? value * 0.5f + 0.125f : 0.25f);
        }
    }
    return bytes;
}

// The same in every view or lane.
inline std::vector<std::byte> pointsAltered(const std::vector<std::byte>& from, std::size_t first,
                                            std::size_t end)
{
    std::vector<std::byte> bytes = from;
    const std::size_t blocks = blockCount(FrameView::read(from).value_or(FrameView{}));
    for (std::size_t block = 0; block < blocks; ++block) {
        bytes = pointsAlteredIn(bytes, block, first, end);
    }
    return bytes;
}

// The frame's bytes as a free-running frame's whose first column is `column` of its grid.
inline std::vector<std::byte> onGrid(const std::vector<std::byte>& from, double column)
{
    std::vector<std::byte> bytes = from;
    std::memcpy(bytes.data() + protocol::FrameHeader::kGridColumnOffset, &column, sizeof(double));
    return bytes;
}

inline double gridColumnOf(const std::vector<std::byte>& bytes)
{
    double column = 0.0;
    std::memcpy(&column, bytes.data() + protocol::FrameHeader::kGridColumnOffset, sizeof(double));
    return column;
}

// The frame a roll makes of one on the grid, `shift` columns on: every view's or lane's points
// moved left by as many, other values in the points that come in at the right, and the grid's
// column on by as many.
inline std::vector<std::byte> rolledOn(const std::vector<std::byte>& from, std::size_t shift)
{
    std::vector<std::byte> bytes = from;
    const FrameView frame = FrameView::read(from).value_or(FrameView{});
    const std::size_t count = frame.pointCount;
    const std::size_t stride = valuesPerPoint(frame);
    for (std::size_t block = 0; block < blockCount(frame); ++block) {
        for (std::size_t point = 0; point < count; ++point) {
            for (std::size_t within = 0; within < stride; ++within) {
                const float value =
                    point + shift < count
                        ? valueAt(from, frame, block, point + shift, within)
                        : valueAt(from, frame, block, (point * 7 + block) % count, within) * 0.5f +
                              0.0625f * static_cast<float>(1 + (point + block) % 5);
                setValue(bytes, frame, block, point, within, value);
            }
        }
    }
    return onGrid(bytes, gridColumnOf(from) + static_cast<double>(shift));
}

// The frame's bytes with the playhead elsewhere.
inline std::vector<std::byte> playheadAt(const std::vector<std::byte>& from, double cursor)
{
    std::vector<std::byte> bytes = from;
    std::memcpy(bytes.data() + protocol::FrameHeader::kCursorOffset, &cursor, sizeof(double));
    return bytes;
}

// Every field of the frame's header is one of two kinds for the kept traces. A change in a field
// the traces are drawn from draws them all again. A change in the playhead's position, or in a
// field an editor does not read, draws none of them again: such fields change many times a second
// (the readouts every tenth of a second), and a kept picture drawn whole for them saves nothing.
// A field in neither list fails, so a new one is put in its list when it is added.
inline constexpr std::array<std::string_view, 16> kFieldsTheTracesAreDrawnFrom{
    "mode",
    "flags",
    "views",
    "laneCount",
    "pointCount",
    "viewStart",
    "viewEnd",
    "cycleStart",
    "startFraction",
    "laneSet",
    "spanQuarterNotes",
    "barQuarterNotes",
    "visibleSamples",
    "sampleRate",
    "pointsPerSample",
    "compareLane",
};
inline constexpr std::array<std::string_view, 18> kFieldsTheTracesIgnore{
    "cursor",          "cycleSeconds", "peak",        "rms",
    "sumGain",         "fixedGain",    "panReach",    "invalidSamples",
    "invalidLanes",    "spanSeconds",  "readoutView", "triggerView",
    "triggerPosition", "nullDepth",    "truePeak",    "dcOffset",
    "loudness",        "correlation",
};
// And the grid's column, alone of its kind: a frame further along its grid is a roll, the traces
// kept moved and compared with where they came from, so one whose values did not move with it is
// drawn afresh, and never left as it was.
inline constexpr std::string_view kFieldTheTracesRollBy = "gridColumn";
inline bool named(std::span<const std::string_view> list, std::string_view field)
{
    return std::ranges::find(list, field) != list.end();
}

// The frame's bytes with the field holding another value that still reads as a frame: one bit of
// its first byte flipped, the lowest that does. Of the views' mask, only the bits that name a view.
inline std::optional<std::vector<std::byte>> fieldAltered(const std::vector<std::byte>& from,
                                                          const protocol::FrameHeader::Field& field)
{
    const unsigned bits = field.name == "views" ? protocol::kChannelViewCount : 8;
    for (unsigned bit = 0; bit < bits; ++bit) {
        std::vector<std::byte> bytes = from;
        bytes[field.offset] ^= static_cast<std::byte>(1U << bit);
        if (FrameView::read(bytes)) {
            return bytes;
        }
    }
    return std::nullopt;
}

// Each member of the trace view, altered. `traces` says whether the traces are drawn from it: a
// change in one of those leaves no kept trace right. The others (the dimming, the grid, Compare's
// shading, the playhead, the screen's colour) are drawn over or under the traces in every picture,
// so a renderer may keep the traces through their change or not.
struct ViewChange
{
    std::string name;
    std::function<void(TraceView&)> alter;
    bool traces = true;
};

inline std::vector<ViewChange> viewChanges()
{
    const auto other = [](Rgba& colour) { colour[1] = colour[1] > 0.5f ? 0.25f : 0.75f; };
    return {
        {.name = "window", .alter = [](TraceView& view) { view.view.end = view.view.end - 0.01; }},
        {.name = "layout",
         .alter =
             [](TraceView& view) {
                 view.layout = view.layout == protocol::ViewLayout::kOverlaid
                                   ? protocol::ViewLayout::kStacked
                                   : protocol::ViewLayout::kOverlaid;
             }},
        {.name = "shape",
         .alter =
             [](TraceView& view) {
                 view.traceShape = view.traceShape == protocol::TraceShape::kLine
                                       ? protocol::TraceShape::kFilled
                                       : protocol::TraceShape::kLine;
             }},
        {.name = "scale", .alter = [](TraceView& view) { view.verticalScaleDb += 6.0; }},
        {.name = "waiting",
         .alter = [](TraceView& view) { view.dim = !view.dim; },
         .traces = false},
        {.name = "highlight",
         .alter =
             [](TraceView& view) {
                 view.highlight =
                     view.highlight
                         ? std::nullopt
                         : std::optional<std::variant<protocol::ChannelView, std::int64_t>>(
                               protocol::ChannelView::kLeft);
             }},
        {.name = "lineWidth", .alter = [](TraceView& view) { view.lineWidth += 0.5; }},
        {.name = "emptyFrameLanes", .alter = [](TraceView& view) { view.emptyFrameLanes += 1; }},
        {.name = "viewColour", .alter = [other](TraceView& view) { other(view.viewColours[0]); }},
        {.name = "laneSets",
         .alter =
             [](TraceView& view) {
                 view.laneSets.push_back({.laneSet = 77, .lanes = {{.id = 1}}});
             }},
        {.name = "fallbackColours",
         .alter = [](TraceView& view) { view.fallbackColours.push_back(Rgba{}); }},
        {.name = "sumColour", .alter = [other](TraceView& view) { other(view.sumColour); }},
        {.name = "screen",
         .alter = [other](TraceView& view) { other(view.screen); },
         .traces = false},
        {.name = "grid", .alter = [other](TraceView& view) { other(view.grid); }, .traces = false},
        {.name = "axis", .alter = [other](TraceView& view) { other(view.axis); }, .traces = false},
        {.name = "cursor",
         .alter = [other](TraceView& view) { other(view.cursor); },
         .traces = false},
        {.name = "cancellation",
         .alter = [other](TraceView& view) { other(view.cancellation); },
         .traces = false},
        {.name = "gained", .alter = [other](TraceView& view) { other(view.gained); }},
        {.name = "lost", .alter = [other](TraceView& view) { other(view.lost); }},
        {.name = "gridType",
         .alter =
             [](TraceView& view) {
                 view.gridType = view.gridType == protocol::GridType::kGrid
                                     ? protocol::GridType::kNone
                                     : protocol::GridType::kGrid;
             },
         .traces = false},
        {.name = "gridTime",
         .alter =
             [](TraceView& view) {
                 view.gridTime = view.gridTime == protocol::GridDensity::kMedium
                                     ? protocol::GridDensity::kFine
                                     : protocol::GridDensity::kMedium;
             },
         .traces = false},
        {.name = "gridLevel",
         .alter =
             [](TraceView& view) {
                 view.gridLevel = view.gridLevel == protocol::GridDensity::kMedium
                                      ? protocol::GridDensity::kFine
                                      : protocol::GridDensity::kMedium;
             },
         .traces = false},
        {.name = "beatDivision",
         .alter =
             [](TraceView& view) {
                 view.beatDivision = view.beatDivision == protocol::BeatDivision::kRegular
                                         ? protocol::BeatDivision::kTriplets
                                         : protocol::BeatDivision::kRegular;
             },
         .traces = false},
    };
}

} // namespace orizon::editor
