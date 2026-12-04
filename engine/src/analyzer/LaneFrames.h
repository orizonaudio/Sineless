#pragma once

#include "analyzer/CommandInbox.h"
#include "analyzer/Compare.h"
#include "analyzer/FrameBody.h"
#include "analyzer/Freeze.h"
#include "analyzer/Lanes.h"
#include "analyzer/Readouts.h"
#include "analyzer/Reads.h"
#include "analyzer/Window.h"
#include "engine/Engine.h"
#include "engine/Settings.h"
#include "engine/Sweep.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace orizon::engine::analysis {

// Multi's frames: one lane per track shown, then Compare's lane when it is on. In Beats each
// lane is its track's persistent sweep on its own musical clock (drawSweep); in Trigger and Free
// every lane shows this track's window, placed in each other track's capture through the musical
// clock that all instances share with the host (renderWindow).
class LaneFrames
{
public:
    LaneFrames(Engine& engine, Reads& counted, FrameBody& body, TrackReadouts& readouts,
               const Freeze& freeze, Lanes& lanes, Compare& compare);

    // Beats: the frame of the lanes as placed, over `window`, this track's sweep, of which
    // [subStart, subEnd) is the span shown (less than all of it while frozen on a shorter span
    // cropped from a longer sweep). Each lane keeps its columns from frame to frame; only those
    // holding samples placed since the last frame are reduced again.
    void drawSweep(const Settings& settings, const Commands& command, const SweepWindow& window,
                   double subStart, double subEnd, std::uint32_t laneSetId,
                   std::vector<std::byte>& frame);
    // Trigger or Free: the frame of `window` (`sampleCount` samples of `ownSource`, this track's
    // capture or hold). `sampleRate` is the rate of the audio shown: frozen, the one it was held
    // at.
    bool renderWindow(const SampleSource& ownSource, const Window& window,
                      std::uint64_t sampleCount, double sampleRate, const Settings& settings,
                      const Commands& command, std::vector<std::byte>& frame);

private:
    Engine& engine;
    Reads& counted;
    FrameBody& body;
    TrackReadouts& readouts;
    const Freeze& freeze;
    Lanes& lanes;
    Compare& compare;
    // The lane channel the lanes' rolled columns, and the sum's, were reduced from.
    protocol::ChannelView rolledLaneChannel = protocol::ChannelView::kMid;
    // One part read alone, a feed as a key, and where a lane is drawn again.
    std::vector<SumPart> onePart;
    std::vector<std::int64_t> feedScratch;
    std::vector<SweepImage::Range> feedChanges;
    // Reading a lane's image of two channels as its lane channel, which may be Mid or Side.
    std::vector<float> laneScratch;
    // The joins in a lane's columns, and each Multi lane's, in lane order.
    std::vector<std::size_t> laneSeams;
    std::vector<std::vector<std::size_t>> lanesSeams;
    std::vector<float> readScratch;
    std::vector<float> viewSamples;
    std::vector<float> scratch;
};

} // namespace orizon::engine::analysis
