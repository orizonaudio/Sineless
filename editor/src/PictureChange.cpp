#include "editor/PictureChange.h"

#include "editor/TraceGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>

namespace orizon::editor {

namespace {

// A frame's views, then its lanes: the blocks of values its traces are drawn from, in order.
template <typename Each> void forEachBlock(const FrameView& frame, Each each)
{
    for (const FrameView::View& view : frame.views) {
        each(view.values);
    }
    for (const std::span<const float> lane : frame.lanes) {
        each(lane);
    }
}

std::size_t valuesPerPoint(const FrameView& frame)
{
    return frame.mode == protocol::FrameMode::kMinMax ? 2 : 1;
}

// Values are compared as bit patterns, a run at a time: "no value" (NaN) equals itself, and a run
// that did not change, which is most of a frame, costs one call.
constexpr std::size_t kRunPoints = 64;

bool same(const float* a, const float* b, std::size_t count)
{
    return std::memcmp(a, b, count * sizeof(float)) == 0;
}

// The first point of `now` that differs from `before`, both `points` points of `stride` values;
// `points` when none does.
std::size_t firstDifference(const float* now, const float* before, std::size_t points,
                            std::size_t stride)
{
    std::size_t point = 0;
    while (point < points) {
        const std::size_t run = std::min(kRunPoints, points - point);
        if (!same(now + point * stride, before + point * stride, run * stride)) {
            break;
        }
        point += run;
    }
    while (point < points && same(now + point * stride, before + point * stride, stride)) {
        ++point;
    }
    return point;
}

// One past the last point that differs, at or after `from` (a point known to differ, or `points`).
std::size_t endOfDifferences(const float* now, const float* before, std::size_t points,
                             std::size_t stride, std::size_t from)
{
    std::size_t end = points;
    while (end > from) {
        const std::size_t run = std::min(kRunPoints, end - from);
        if (!same(now + (end - run) * stride, before + (end - run) * stride, run * stride)) {
            break;
        }
        end -= run;
    }
    while (end > from && same(now + (end - 1) * stride, before + (end - 1) * stride, stride)) {
        --end;
    }
    return end;
}

} // namespace

void DrawnFrame::keep(const FrameView& frame, const TraceView& traceView, std::size_t pictureWidth,
                      std::size_t pictureHeight, double ratio)
{
    placement = frame;
    view = traceView;
    width = pictureWidth;
    height = pictureHeight;
    pixelRatio = ratio;
    channels.clear();
    for (const FrameView::View& each : frame.views) {
        channels.push_back(each.channelView);
    }
    lengths.clear();
    std::size_t total = 0;
    forEachBlock(frame, [&](std::span<const float> block) {
        lengths.push_back(block.size());
        total += block.size();
    });
    values.resize(total);
    std::size_t at = 0;
    forEachBlock(frame, [&](std::span<const float> block) {
        if (!block.empty()) {
            std::memcpy(values.data() + at, block.data(), block.size_bytes());
        }
        at += block.size();
    });
    isHeld = true;
}

PictureChange PictureChange::between(const DrawnFrame& drawn, const FrameView& frame,
                                     const TraceView& view, std::size_t width, std::size_t height,
                                     double pixelRatio)
{
    const PictureChange everything;
    if (!drawn.isHeld || drawn.width != width || drawn.height != height ||
        drawn.pixelRatio != pixelRatio || width == 0 || frame.pointCount == 0 ||
        !(drawn.placement == static_cast<const FramePlacement&>(frame)) || !(drawn.view == view)) {
        return everything;
    }
    // The same views, of the same channels, and the same lanes, each as long as it was.
    if (drawn.channels.size() != frame.views.size() ||
        drawn.lengths.size() != frame.views.size() + frame.lanes.size()) {
        return everything;
    }
    for (std::size_t index = 0; index < frame.views.size(); ++index) {
        if (drawn.channels[index] != frame.views[index].channelView) {
            return everything;
        }
    }
    const std::size_t points = frame.pointCount;
    const std::size_t stride = valuesPerPoint(frame);
    {
        std::size_t block = 0;
        bool alike = true;
        forEachBlock(frame, [&](std::span<const float> values) {
            alike =
                alike && values.size() == points * stride && drawn.lengths[block] == values.size();
            ++block;
        });
        if (!alike) {
            return everything;
        }
    }

    // The points that differ, over every block: one range bounding them.
    std::size_t first = points;
    std::size_t end = 0;
    {
        std::size_t at = 0;
        forEachBlock(frame, [&](std::span<const float> values) {
            const float* before = drawn.values.data() + at;
            at += values.size();
            const std::size_t from = firstDifference(values.data(), before, points, stride);
            if (from == points) {
                return;
            }
            first = std::min(first, from);
            end = std::max(end, endOfDifferences(values.data(), before, points, stride, from));
        });
    }
    PictureChange change;
    change.whole = false;
    if (first >= end) {
        return change; // The same traces: none is drawn again.
    }

    // A changed point changes the pieces that join it to its two neighbours and theirs beside it
    // (a point beside a missing one draws its own line); a difference's filled parts taper a
    // point further (differenceAreas).
    const bool difference =
        frame.compared() && frame.compareLane == protocol::CompareLane::kDifference;
    const std::size_t reach = difference ? 2 : 1;
    const std::size_t firstPoint = first >= reach ? first - reach : 0;
    const std::size_t lastPoint = std::min(points - 1, end - 1 + reach);

    // To pixels, by the shaders' own placement, out to the furthest a piece draws from its points:
    // the traces' line, and the soft edge of a difference's parts.
    const TracePlacement placement = tracePlacement(frame, view.view);
    const auto pictureWidth = static_cast<double>(width);
    const TraceLine line =
        traceLine(frame, placement, view.traceShape, view.lineWidth, pictureWidth);
    const double margin =
        std::max(line.margin(), difference ? protocol::kFilledAreaLineHalf + kPiecePadPixels : 0.0);
    const double from = placement.pixel(static_cast<double>(firstPoint), pictureWidth) - margin;
    const double to = placement.pixel(static_cast<double>(lastPoint), pictureWidth) + margin;
    if (!(from < pictureWidth) || !(to > 0.0)) {
        return change; // What changed lies off the picture.
    }
    Part part;
    part.left = static_cast<std::size_t>(std::clamp(std::floor(from), 0.0, pictureWidth));
    part.right = static_cast<std::size_t>(std::clamp(std::ceil(to), 0.0, pictureWidth));
    if (part.left == 0 && part.right == width) {
        return everything;
    }
    // Every point with a piece that reaches the part, so that the part's pixels come out as a
    // whole picture's do: those a margin further either side, and a neighbour beyond.
    const double low =
        std::floor(placement.index(static_cast<double>(part.left) - margin, pictureWidth)) - 1.0;
    const double high =
        std::ceil(placement.index(static_cast<double>(part.right) + margin, pictureWidth)) + 1.0;
    const auto lastOfAll = static_cast<double>(points - 1);
    part.first = static_cast<std::size_t>(std::clamp(low, 0.0, lastOfAll));
    part.count = static_cast<std::size_t>(std::clamp(high, 0.0, lastOfAll)) - part.first + 1;
    change.parts[0] = part;
    change.partCount = 1;
    return change;
}

} // namespace orizon::editor
