#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>

namespace orizon::editor {

// What reached the screen, from Metal's presented times (MTLDrawable presentedTime, host seconds,
// 0.0 when the drawable was dropped): frames presented, drawables dropped, and refreshes that
// showed no new frame, counted from the interval between consecutive presented times in display
// periods (half up; one is steady). A dropped drawable is no time: the interval runs on from the
// last frame shown. The first frame, or any before the display's period is known, starts an
// interval but judges none. Only interval rounding is done, so the period's small wander does not
// accumulate. Each interval judged is also counted by its refreshes, so that how evenly frames
// reached the screen can be read afterwards (presentedIntervals). Fed from Metal's presented
// handlers; read from any thread.
class PresentedCounts
{
public:
    // The counts of intervals: one refresh after the last frame, two, and so on, the last count
    // holding this many refreshes or more. Enough to tell a frame held a refresh too long from one
    // on time at the most refreshes a frame is held for by design (4, at 360 Hz: AD-12).
    static constexpr std::size_t kIntervalCounts = 8;

    struct Totals
    {
        std::uint64_t presented = 0;
        std::uint64_t dropped = 0;
        std::uint64_t refreshesWithoutNewFrame = 0;
        // Frames by the refreshes since the frame before: [0] one, [1] two, and the last
        // kIntervalCounts or more. Their sum is the intervals judged.
        std::array<std::uint64_t, kIntervalCounts> intervals{};
        // The display's period the newest interval was counted in, in seconds; 0 before any.
        double periodSeconds = 0.0;
    };

    // `periodSeconds`: the display's refresh period when the drawable was drawn; 0 if unknown.
    void add(double presentedTime, double periodSeconds);
    // The link paused (hidden, occluded): the next frame starts an interval rather than counting
    // the pause as refreshes without a new frame.
    void restart() { last.store(0.0); }
    [[nodiscard]] Totals totals() const;

private:
    std::atomic<std::uint64_t> presented{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> withoutNewFrame{0};
    std::array<std::atomic<std::uint64_t>, kIntervalCounts> intervals{};
    std::atomic<double> period{0.0};
    std::atomic<double> last{0.0};
};

// How evenly frames reached the screen, read from the intervals PresentedCounts counted over a
// run, by the page's own definitions of the same figures (ui/src/frame-times.ts), so that a
// benchmark judges the native layer's frames as it judges the page's: an interval is late when it
// lasted more refreshes than a frame is held for by design (`ticksPerFrame`, AD-12's n: the
// page's "more than half a tick past the interval aimed for", in whole refreshes), and the median
// and percentiles are the intervals in order at the page's index, round(fraction x (count - 1)).
// In milliseconds, refreshes times the display's period. An interval in the last count lasted
// kIntervalCounts refreshes or more, so a figure that falls there is a lower bound. With no
// interval judged, or no period, every figure is NaN: nothing was measured, which is not 0 ms.
struct PresentedIntervals
{
    std::uint64_t count = 0; // The intervals judged: the share's denominator.
    double medianMs = std::numeric_limits<double>::quiet_NaN();
    double p95Ms = std::numeric_limits<double>::quiet_NaN();
    double p99Ms = std::numeric_limits<double>::quiet_NaN();
    double maxMs = std::numeric_limits<double>::quiet_NaN();
    double lateShare = std::numeric_limits<double>::quiet_NaN();
};
[[nodiscard]] PresentedIntervals
presentedIntervals(const std::array<std::uint64_t, PresentedCounts::kIntervalCounts>& intervals,
                   int ticksPerFrame, double periodSeconds);

// How long pictures take from the display link's callback that drew them to the screen (Metal's
// presented time less the callback's, in seconds): the median of the last kPictures presented, so
// one picture shown late does not move it and a change of a whole refresh does. NaN until a
// picture is presented, and again after a restart. Fed from Metal's presented handlers; read from
// any thread (never the audio thread: it locks).
class PresentedDelay
{
public:
    // The pictures the median is taken over: a second of them at 60 Hz, long enough to ride over
    // a hiccup and short enough to follow the display within a test's or a benchmark's wait.
    static constexpr std::size_t kPictures = 60;

    // A presented picture's delay. A dropped drawable has none and is not added.
    void add(double seconds);
    // The link paused (hidden, occluded): the pictures before it say nothing of those after.
    void restart();
    [[nodiscard]] double medianSeconds() const;

private:
    mutable std::mutex mutex;
    std::array<double, kPictures> delays{};
    std::size_t count = 0;
    std::size_t next = 0;
};

} // namespace orizon::editor
