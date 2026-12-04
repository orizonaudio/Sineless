#pragma once

#include "analyzer/CommandInbox.h"
#include "analyzer/Freeze.h"
#include "analyzer/Reads.h"
#include "analyzer/Window.h"
#include "engine/Engine.h"
#include "engine/SampleSource.h"
#include "engine/Settings.h"
#include "engine/Trigger.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace orizon::engine::analysis {

// Where a Trigger or Free window is placed in this track's audio: by the trigger, at the paced
// edge, or, frozen, around what the last live window showed. It remembers the last window shown
// and the last shown live, which a freeze and a change of time base go on from.
class WindowPlacement
{
public:
    WindowPlacement(Engine& engine, Reads& counted, const Freeze& freeze);

    // Single trigger mode: wait for the next trigger again.
    void arm() { trigger.arm(); }

    // Each takes the window as begun (its span, whether it is free-running, whether the span is
    // limited) and returns it placed.

    // Frozen: keeps the trigger point (triggered) or the right edge (free-running) of the last
    // live window where it was, panned back by what the page asks, within the audio held.
    [[nodiscard]] Window placeFrozen(Window window, const Settings& settings,
                                     const Commands& command, double sampleRate) const;
    // What a placed free-running window reads: the window, and its samples of `source`.
    struct Placed
    {
        Window window;
        std::uint64_t sampleCount = 0;
    };
    // Free, live: the window ends at `edge`, the paced edge; its visible part alone, in raw
    // samples or on a grid of columns of its own.
    [[nodiscard]] static Placed placeFreeRunning(Window window, const Commands& command,
                                                 std::uint64_t edge, const SampleSource& source);
    // What the trigger decided: the window, and whether Single trigger mode freezes on it once
    // it is drawn.
    struct Triggered
    {
        Window window;
        bool freezeAfter = false;
    };
    // Trigger, live: the window the trigger places, read on `triggerView`; untriggered, Auto's
    // newest span ending at `edge`, or the trace held. None when there is nothing new to draw
    // (a held trace with nothing `changed`), or the audio could not be read.
    [[nodiscard]] std::optional<Triggered> placeTriggered(Window window, const Settings& settings,
                                                          double sampleRate, std::uint64_t edge,
                                                          protocol::ChannelView triggerView,
                                                          bool changed);

    // The last frame showed a window, not a sweep; and one neither triggered nor a sweep (Auto
    // drawing untriggered, or a free-running window).
    [[nodiscard]] bool lastWasWindow() const { return lastShown && !lastShown->synced; }
    [[nodiscard]] bool lastWasUntriggeredWindow() const
    {
        return lastShown && !lastShown->triggered && !lastShown->synced;
    }
    // A frame showed `window`; live, a later freeze holds on to it.
    void showedLive(const Window& window) { lastLive = window; }
    void showed(const Window& window) { lastShown = window; }
    // A Beats sweep was shown (or a frame saying there is no tempo yet): a later Seconds frame
    // has no window of its own to go on, and, `live`, a later freeze no live one.
    void showedSweep(bool live)
    {
        lastShown = Window{.synced = true};
        if (live) {
            lastLive = lastShown;
        }
    }

private:
    Engine& engine;
    Reads& counted;
    const Freeze& freeze;
    TriggerState trigger;
    // The last window shown while live, which a freeze holds on to; and the last shown.
    std::optional<Window> lastLive;
    std::optional<Window> lastShown;
    std::vector<float> triggerSamples;
    std::vector<float> scratch;
};

} // namespace orizon::engine::analysis
