#pragma once

#include "analyzer/FrameBody.h"
#include "analyzer/Freeze.h"
#include "analyzer/Readouts.h"
#include "analyzer/Reads.h"
#include "analyzer/SweepPlacer.h"
#include "analyzer/Window.h"
#include "engine/BlockStats.h"
#include "engine/Engine.h"
#include "engine/Meter.h"
#include "engine/Reducer.h"
#include "engine/Settings.h"
#include "engine/Sweep.h"
#include "engine/SweepImage.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace orizon::engine::analysis {

// Single's view of this track: its tempo-synced sweep (the image, placed live and held at a
// freeze), each channel view's columns as they are kept from frame to frame, the sweep's levels
// per block, and the frame of a sweep or a window.
class SingleView
{
public:
    // `placedSpan` is the beat span the sweeps were last drawn with, live, which the lanes share.
    SingleView(Engine& engine, Reads& counted, FrameBody& body, TrackReadouts& readouts,
               const Freeze& freeze, SweepPlacer& placer, protocol::BeatSpan& placedSpan);

    // What a Beats frame shows: the sweep's window, and the part of the image that holds the
    // span shown (less than all of it while frozen on a shorter span cropped from a longer
    // sweep).
    struct Shown
    {
        SweepWindow window;
        double subStart = 0.0;
        double subEnd = 1.0;
    };
    // The sweep to show over `beatSpan`. Live, the capture's new samples are placed up to `end`.
    // Frozen, the sweep stays as it is: a shorter span is cropped from it, and a longer one
    // rebuilt from the held audio, stepping down if it does not fit. None if no sweep fits or the
    // audio could not be read.
    [[nodiscard]] std::optional<Shown> placeSweep(std::uint64_t end, double sampleRate,
                                                  protocol::BeatSpan beatSpan);
    // Between frames: places the audio captured up to `end` into the sweep.
    void advanceSweep(std::uint64_t end, protocol::BeatSpan beatSpan);
    // The sweep, as the lanes' (see Lanes): drawn up to where the freeze holds the audio, on the
    // span it was drawn with.
    void catchUpToHold();
    // Frees the sweep's memory, where it is not shown (Multi).
    void clearSweep();
    [[nodiscard]] const SweepImage& sweep() const { return image; }

    // The frame of `window`: a sweep (`source` is then the sweep's image) or `sampleCount`
    // samples of the capture or the hold. `triggerView` is the view the trigger reads, which the
    // frame names. False if the audio could not be read.
    bool render(const SampleSource& source, const Settings& settings, double sampleRate,
                const Window& window, std::uint64_t sampleCount, std::size_t columns,
                protocol::ChannelView triggerView, std::vector<std::byte>& frame);

private:
    Engine& engine;
    Reads& counted;
    FrameBody& body;
    TrackReadouts& readouts;
    const Freeze& freeze;
    SweepPlacer& placer;
    protocol::BeatSpan& placedSpan;
    SweepImage image;
    std::optional<SweepWindow> imageWindow; // The window `image` was built for.
    // Each view's columns (tempo-synced sweep, or roll), and what they reduce.
    std::array<ColumnReduction, protocol::kChannelViewCount> viewReductions;
    std::array<RollColumns, protocol::kChannelViewCount> viewRolls;
    struct ViewReduction
    {
        std::size_t first = 0;
        int channels = 0;
        std::uint8_t views = 0;
    };
    ViewReduction viewReduction;
    // The levels per block of the tempo-synced sweep, and the channel count and view they were
    // measured for; with the Meter on, its statistics per block too.
    BlockStats sweepStats;
    int sweepStatsChannels = 0;
    protocol::ChannelView sweepStatsView = protocol::ChannelView::kMid;
    MeterBlocks sweepMeter;
    // The joins in the sweep's columns.
    std::vector<std::size_t> viewSeams;
    std::vector<float> viewSamples;
    std::vector<float> readScratch;
    std::vector<float> scratch;
};

} // namespace orizon::engine::analysis
