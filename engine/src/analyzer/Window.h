#pragma once

#include "engine/Reducer.h"

#include <cmath>
#include <cstdint>
#include <limits>

namespace orizon::engine::analysis {

// The last window shown while live, which a freeze holds on to.
struct Window
{
    double start = 0.0;
    double span = 0.0;
    // Trigger: the sample time zero counts from (the trigger point, or where an untriggered
    // window puts it), and the start before any pan, which the frame's trigger position is
    // measured from. NaN in Free and Beats.
    double zero = std::numeric_limits<double>::quiet_NaN();
    double placedStart = 0.0;
    bool triggered = false;
    // Free-running: the window ends at the newest audio (the Free time base).
    bool freeRunning = false;
    // Free-running and live: the right edge of the whole span, which a freeze anchors on.
    double edge = 0.0;
    // Free-running: the window is the visible part alone. In columns, zoomed or not, on a
    // grid of its own (the grid of the part reduced and its first column), not cropped; in
    // raw samples, with a sample beyond each edge, cropped to the view.
    bool visiblePart = false;
    bool onGrid = false;
    ColumnGrid grid{};
    std::uint64_t firstColumn = 0;
    // Tempo-synced sweep, read from the sweep image; cursor in 0 to 1.
    bool synced = false;
    bool limited = false;
    double cursor = -1.0;
    double cycleStart = 0.0;
    double spanQuarterNotes = 0.0;
    double barQuarterNotes = 0.0;
    double cycleSeconds = 0.0;
    bool partial = false; // The sweep's first pass is still filling in.
    // The part of the source holding the span shown: less than all of it while frozen on a
    // shorter span cropped from a longer sweep.
    double subStart = 0.0;
    double subEnd = 1.0;
    // View zoom: the part of the window reduced into the frame (`crop`, fractions of the
    // window) and the part the frame reports covering (`view`, fractions of the span).
    double cropStart = 0.0;
    double cropEnd = 1.0;
    double viewStart = 0.0;
    double viewEnd = 1.0;
    // Frozen in Trigger or Free: how far back the view can be panned (seconds), to the start of
    // the held audio.
    double panReach = 0.0;
};

// Where a window's time zero sits across its unpanned span, for the frame; NaN without one.
inline float triggerPositionOf(const Window& window)
{
    return std::isfinite(window.zero)
               ? static_cast<float>((window.zero - window.placedStart) / window.span)
               : std::numeric_limits<float>::quiet_NaN();
}

// For the frame: the grid's index of the first column of a window whose columns are kept on the
// grid fixed to absolute sample positions and rolled (`rolling`), so that an editor that draws the
// traces itself can move the traces it kept by as much. NaN for every other frame, a frozen one
// included: what a freeze shows is placed and grouped afresh.
inline double gridColumnOf(const Window& window, bool rolling, bool frozen)
{
    return rolling && !frozen ? static_cast<double>(window.firstColumn)
                              : std::numeric_limits<double>::quiet_NaN();
}

} // namespace orizon::engine::analysis
