#pragma once

#include "analyzer/Crop.h"
#include "analyzer/Reads.h"
#include "engine/BlockStats.h"
#include "engine/Engine.h"
#include "engine/FrameEncoder.h"
#include "engine/Meter.h"
#include "engine/Settings.h"
#include "engine/SweepImage.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace orizon::engine::analysis {

// Samples per block of levels: kStatsBlockSeconds of audio.
[[nodiscard]] std::size_t statsBlock(double sampleRate);

// The samples of a block read with `crop` that the Meter measures: those whose positions lie in the
// visible part [visibleFrom, visibleTo), so that two views side by side count each sample once.
// Positions from the window's first sample, within [0, count).
[[nodiscard]] std::pair<std::size_t, std::size_t> meterRange(const Crop& crop, std::size_t count);

// What the Meter's readouts were measured over: the zoom, which changes the visible part
// without new audio (a pan does so only while frozen, when they are always measured).
struct ReadoutView
{
    double viewStart = 0.0;
    double viewEnd = 1.0;
    bool operator==(const ReadoutView&) const = default;
};

// This track's readouts: when they are due, the last ones measured, and what measures them, the
// levels per block of a sweep or the samples of a window, with the Meter's statistics while it
// shows.
class TrackReadouts
{
public:
    TrackReadouts(const Engine& engine, Reads& counted);

    // Readouts are shown at most every 100 ms, so live they are measured no more often than every
    // 100 ms of audio, unless the settings, the view to measure (`view`, which a track turned mono
    // changes) or the zoom (`shown`) changed. Frozen frames come only when something changed (such
    // as a pan), so they always measure. `end` is this track's capture end.
    [[nodiscard]] bool due(std::uint64_t end, protocol::ChannelView view, const ReadoutView& shown,
                           const Settings& settings, bool frozen) const;
    // Keeps `values`, measured on `view` up to the capture end `end`, for this and later frames.
    // Nothing where a read failed: the readouts stay as they were, and the next frame measures
    // again.
    void store(const std::optional<Readouts>& values, std::uint64_t end, protocol::ChannelView view,
               const ReadoutView& shown);
    // Puts the latest readouts, and the view they measured, in `header`, and notes what they were
    // measured under.
    void apply(FrameHeaderValues& header, const Settings& settings, bool frozen);

    // Whether the Meter shows: the engine then measures its true peak, DC offset, loudness and
    // correlation, which nothing else reads; else its levels alone, for the Invalid samples chip
    // and for the Meter as it is switched on (FR-7).
    [[nodiscard]] static bool metered(const Settings& settings);

    // The Meter's readouts over samples [first, end) of `source` (a window's visible part, of this
    // track's capture or its hold, by capture index): the readout channel `view`, and Left and
    // Right, of `channels` captured channels, at `sampleRate`. With the Meter on, from statistics
    // per block that follow the audio; off, the levels alone, from the samples. Nothing if the
    // source does not hold the samples or a read fails.
    [[nodiscard]] std::optional<Readouts> measureWindow(const SampleSource& source, int channels,
                                                        protocol::ChannelView view,
                                                        std::uint64_t first, std::uint64_t end,
                                                        double sampleRate,
                                                        const Settings& settings);

    // Reads `view` of `source` for a span's levels per block.
    BlockStats::Reader statsReader(const SampleSource& source, int channels,
                                   protocol::ChannelView view);
    // The Peak, RMS and invalid count of samples [first, end) of a span, from its levels per block
    // and the samples of the blocks at the edges: what the engine measures of the Meter while it
    // is off. No value for an empty part; nothing if a read fails.
    [[nodiscard]] static std::optional<Readouts>
    levelsOf(BlockStats& stats, std::size_t first, std::size_t end, const BlockStats::Reader& read);
    // Keeps `stats`, the levels of `view` of `image` per block, in step with the samples placed
    // since the last frame; all of them, in blocks of `block` samples, when `fresh`. False if the
    // image could not be read.
    bool updateStats(BlockStats& stats, const SweepImage& image, protocol::ChannelView view,
                     int channels, bool fresh, std::size_t block);
    // Keeps `meter`, the Meter's statistics of `image` per block, in step with the samples placed
    // since the last frame; all of them when `fresh`. False if the image could not be read.
    bool updateMeter(MeterBlocks& meter, const SweepImage& image, protocol::ChannelView view,
                     int channels, bool fresh, std::size_t block, double sampleRate);
    // The Meter's reader of `image` (or a window's `source` from `origin`), as MeterBlocks reads.
    MeterBlocks::Reader meterReader(const SampleSource& source, int channels,
                                    protocol::ChannelView view, std::int64_t origin);
    // `image`'s joins in position order, as the Meter's statistics take them; until the next call.
    [[nodiscard]] std::span<const std::size_t> sortedJoins(const SweepImage& image);

private:
    const Engine& engine;
    Reads& counted;
    // The last readouts and the capture end they were measured at.
    struct ReadoutCache
    {
        Readouts values;
        std::uint64_t end = 0;
        protocol::ChannelView view = protocol::ChannelView::kMid;
        bool valid = false;
        ReadoutView shown;
        // What they were measured under: frames with other settings or freezing measure again.
        std::optional<Settings> settings;
        bool frozen = false;
    };
    ReadoutCache readoutCache;
    // Trigger and Free, with the Meter on: its statistics per block of this track's audio, which
    // follow it (position 0 is capture index `streamOrigin`), and the readout view and channel
    // count they were measured for; and those of a trace held from before what they keep,
    // measured afresh on the readout schedule.
    MeterBlocks streamMeter;
    std::uint64_t streamOrigin = 0;
    protocol::ChannelView streamView = protocol::ChannelView::kMid;
    int streamChannels = 0;
    MeterBlocks spotMeter;
    std::vector<float> meterView;
    std::vector<std::size_t> meterJoins;
    std::vector<float> readScratch;
};

} // namespace orizon::engine::analysis
