#pragma once

#include "editor/FrameView.h"
#include "editor/TraceView.h"

#include <array>
#include <cstddef>
#include <vector>

namespace orizon::editor {

// What an editor that draws the traces itself keeps between frames is the traces alone, in a layer
// of their own (AD-30): most of a frame's traces are those of the frame before, so only the pixels
// whose traces changed are drawn again. Everything else on the picture (the grid, Compare's
// shading, the dimming, the playhead) is drawn every frame and is no part of this.

// The frame a renderer's kept layer shows: what its traces were drawn from. A renderer keeps one
// beside its layer, and drops it whenever the layer no longer shows a whole frame.
class DrawnFrame
{
public:
    // The frame just drawn into the layer. The values are copied into storage that is kept, so a
    // frame of the same shape as the one before allocates nothing.
    void keep(const FrameView& frame, const TraceView& view, std::size_t width, std::size_t height,
              double pixelRatio);
    void drop() { isHeld = false; }
    [[nodiscard]] bool held() const { return isHeld; }

private:
    friend struct PictureChange;
    bool isHeld = false;
    FramePlacement placement;
    double gridColumn = 0.0;
    TraceView view;
    std::size_t width = 0;
    std::size_t height = 0;
    double pixelRatio = 0.0;
    // Each view's channel (none in a frame of lanes), each block's length, and the blocks' values
    // one after the other.
    std::vector<int> channels;
    std::vector<std::size_t> lengths;
    std::vector<float> values;
};

// What of a frame's traces differs from the frame drawn before it.
struct PictureChange
{
    // Pixel columns [left, right) to draw again, and the points whose pieces reach them: `count`
    // from `first`.
    struct Part
    {
        std::size_t left = 0;
        std::size_t right = 0;
        std::size_t first = 0;
        std::size_t count = 0;
    };

    // Every trace is drawn afresh; else the kept traces first move left by `rolled` pixel columns
    // (a free-running frame further along its grid of columns, FR-4; 0 otherwise) and only
    // `parts` are drawn, the first `partCount` of them from the left (none, when no trace
    // changed): after a roll, the left edge, whose first point has lost its neighbour, and the new
    // columns with whatever else changed.
    bool whole = true;
    std::size_t rolled = 0;
    std::array<Part, 2> parts{};
    std::size_t partCount = 0;

    // `frame` against the frame `drawn` holds, for a picture `width` by `height` device pixels.
    // Whole when nothing is held; when the size, the pixel ratio or the trace view differs; when
    // the frames differ in what places their traces (FramePlacement), in their views' channels or
    // in how many values they hold; when one frame is on the grid of columns and the other is
    // not, or this one is not a whole number of columns and of pixels on from the frame drawn,
    // less than the frame's width; or when the pixels to draw again span the whole width.
    // Otherwise the values are compared as bit patterns (a value that stays "no value" is no
    // change), each point against the one the roll moved it from, and a part holds every pixel a
    // piece of a changed point reaches: its own pieces and its two neighbours', out to the line's
    // margin.
    [[nodiscard]] static PictureChange between(const DrawnFrame& drawn, const FrameView& frame,
                                               const TraceView& view, std::size_t width,
                                               std::size_t height, double pixelRatio);
};

} // namespace orizon::editor
