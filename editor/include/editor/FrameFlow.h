#pragma once

#include "editor/UiDispatcher.h"
#include "engine/Analyzer.h"
#include "engine/MonotonicClock.h"
#include "protocol/Protocol.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace orizon::editor {

// Whether two frames differ in what the page follows at once: any field of their headers that
// does not move with every frame of a running display (protocol::FrameHeader::kFields; the
// playhead's position, the trigger's sub-sample start and a free-running frame's column on its
// grid do). That is the frame's structure, and the readouts' values the header carries. Compared as
// bytes, so a field holding "no value" (NaN) equals itself. Both spans hold at least a header.
[[nodiscard]] bool frameStructureDiffers(std::span<const std::byte> frame,
                                         std::span<const std::byte> other);

// Credit-based frame flow: the worker produces a frame only while it holds the single
// credit, which the UI returns after drawing. Production therefore follows the display rate, no
// backlog can build up, and nothing is produced while the page is hidden; the analyzer still
// advances its sweeps then, so they miss nothing.
class FrameFlow
{
public:
    using Deliver = std::function<void(std::span<const std::byte> frame)>;

    // `deliver` runs on the UI thread through `dispatcher`.
    FrameFlow(engine::Analyzer& analyzer, UiDispatcher& dispatcher, Deliver deliver);

    // Any thread: the UI may receive one more frame.
    void grantCredit();

    // Worker thread: produces and hands over a frame if a credit is held.
    void step();

    // Native drawing (macOS, Windows; AD-30). While native, the display link's request is the
    // credit: the worker makes a frame for it, which the display link's thread takes; the page's
    // open request is no credit, and is answered with a copy of the newest frame made for the
    // display that the page has not had, when the page needs one. The page draws none of them: it
    // follows a frame's structure with its labels and controls, and reads the rest once a readout
    // interval. So its request is answered when the newest frame is the first it gets, differs from
    // the one it was last given in structure (frameStructureDiffers), is frozen (it may be the last
    // there is), or a readout interval (protocol::kReadoutIntervalSeconds, by `clock`) has passed
    // since it was given one; until then the frame waits, the newest only, and is given when the
    // interval ends, whether newer frames come or not. Without a request from the display link the
    // worker advances the sweeps. Any thread; beginning native drawing forgets what the page was
    // given.
    void setNative(bool native);
    // Display link thread: the next refresh wants a frame, asked for `lateNanos` after it was due
    // (counted in the time it took).
    void requestForDisplay(std::uint64_t lateNanos = 0);
    // Native: each frame made for the display reports, on the worker, how long it took from when
    // the request was due (the first while it was open) to being ready, by `clock`; none for a
    // request kept open because there was nothing new to show. `clock` also times the page's
    // copies. Set before the worker starts.
    void measureDisplayFrames(std::function<void(std::uint64_t nanos)> made,
                              std::function<std::uint64_t()> clock = engine::monotonicNanos);
    // Display link thread: the newest frame made for the display since the last take, swapped into
    // `into`; false if none.
    bool takeDisplayFrame(std::vector<std::byte>& into);

private:
    void deliverPending();
    // Native, with the mutex held: whether the page's open request is answered with `pending` now.
    [[nodiscard]] bool pageDue() const;

    engine::Analyzer& analyzer;
    UiDispatcher& dispatcher;
    Deliver deliver;

    std::mutex mutex;
    bool hasCredit = false;
    bool native = false;
    bool displayRequest = false;
    bool displayReady = false;
    std::optional<std::uint64_t> requestedAt; // Unset: none open, or one not to measure.
    std::function<void(std::uint64_t)> madeForDisplay;
    std::function<std::uint64_t()> clock = engine::monotonicNanos;
    bool pageBehind = false; // Native: `pending` holds a frame the page has not had.
    // The header of the frame the page was last given and when, by `clock`; none since native
    // drawing began while `pageGiven` is false.
    bool pageGiven = false;
    std::array<std::byte, protocol::FrameHeader::kSize> pageHeader{};
    std::uint64_t pageGivenAt = 0;
    std::vector<std::byte> displayFrame; // Made for the display, waiting for its thread.
    std::vector<std::byte> pending;      // Produced, waiting for the UI thread.
    std::vector<std::byte> producing;    // Worker-only.
    std::vector<std::byte> delivering;   // UI-thread-only.
};

} // namespace orizon::editor
