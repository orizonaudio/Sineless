#pragma once

#include "analyzer/CommandInbox.h"
#include "analyzer/Compare.h"
#include "analyzer/Crop.h"
#include "analyzer/FrameBody.h"
#include "analyzer/FrameInputs.h"
#include "analyzer/Freeze.h"
#include "analyzer/Lanes.h"
#include "analyzer/Pacing.h"
#include "analyzer/Readouts.h"
#include "analyzer/Reads.h"
#include "analyzer/SweepPlacer.h"
#include "engine/Analyzer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace orizon::engine {

// The analysis behind Analyzer: everything a step reads and keeps. Commands may come from any
// non-audio thread; produce() and advance() run on the analysis worker.
class Analyzer::Impl
{
public:
    explicit Impl(Engine& engine, const InstanceRegistry& registry);

    // The page's commands; the public class's setters write here, from any non-audio thread.
    analysis::CommandInbox inbox;

    // The other tracks the multi-track view shows, by lane id: at most kMaxShownTracks with this
    // one, which is always shown. The selection is kept with the instance (Engine::shown), so that
    // it outlives this analyzer, but is not saved; a new instance shows its own track alone.
    void setShown(const std::vector<std::uint64_t>& ids);
    // The lanes of the latest multi-track frames, and every instance in the process. Any thread.
    [[nodiscard]] LaneSet laneSet() const { return lanes.laneSet(); }
    [[nodiscard]] TrackList trackList() const { return lanes.trackList(); }
    // The time free-running windows are paced by: monotonicNanos, or a simulated clock in tests.
    using Clock = std::function<std::uint64_t()>;
    void setClock(Clock clock) { pacing.setClock(std::move(clock)); }

    // Writes the next frame into `frame`. Returns false when there is nothing new to show.
    bool produce(std::vector<std::byte>& frame);
    // Places the audio captured since the last frame into the tempo-synced sweeps without
    // producing a frame: for when no frame is wanted, so that nothing is missed meanwhile however
    // short the capture. Runs on the analysis worker, like produce().
    void advance();

    // The work done so far. On the analysis worker, like produce().
    [[nodiscard]] const AnalysisWork& work() const { return counted.work; }

private:
    using Commands = analysis::Commands;
    using Crop = analysis::Crop;
    using ReadoutView = analysis::ReadoutView;
    using SumRefresh = analysis::SumRefresh;
    using Kept = analysis::Kept;
    using Lane = analysis::Lane;
    using Window = analysis::Window;
    using SumPart = analysis::SumPart;
    using Positions = analysis::Positions;
    using Reach = analysis::Reach;
    using LaneSource = analysis::LaneSource;

    std::uint64_t selectLanes(const Settings& settings);
    // Live: places each lane's new audio into its sweep. True if any lane changed.
    [[nodiscard]] analysis::FrameInputs inputsOf(const Settings& settings, const Commands& command,
                                                 std::uint32_t laneSetId) const;
    [[nodiscard]] bool inputsChanged(const Settings& settings, const Commands& command,
                                     std::uint32_t laneSetId) const;
    void rememberInputs(const Settings& settings, const Commands& command, std::uint32_t laneSetId);
    [[nodiscard]] bool formatsChanged(bool multi);
    // The view the trigger reads: in Single the trigger source when drawn, else the first view
    // drawn; this track's lane channel in Multi. The one place the trigger search and the
    // frames that name it decide it.
    [[nodiscard]] protocol::ChannelView triggerViewFor(const Settings& settings, bool multi) const;
    void catchUpImageToHold();
    // What produce draws, before it leaves out a frame that would repeat the last sent.
    bool produceFrame(std::vector<std::byte>& frame);
    // The frame was drawn only for analysis results (a search or gains that ended, with no new
    // audio, input or format): if it came out as the last frame sent, it is not sent again.
    bool resultsOnly = false;
    std::vector<std::byte> lastSent;
    bool produceLanes(const Settings& settings, const Commands& command,
                      std::vector<std::byte>& frame);
    // `sampleRate` is the rate of the audio shown: frozen, the one it was held at.
    bool renderLanes(const SampleSource& ownSource, const Window& window, std::uint64_t sampleCount,
                     double sampleRate, const Commands& command, std::vector<std::byte>& frame);
    bool render(const SampleSource& source, const Settings& settings, double sampleRate,
                const Window& window, std::uint64_t sampleCount, std::size_t columns,
                std::vector<std::byte>& frame);

    Engine& engine;
    analysis::Reads counted;
    analysis::FrameBody body;
    analysis::TrackReadouts readouts;
    analysis::Pacing pacing;
    analysis::SweepPlacer placer;
    analysis::Freeze freeze;
    // The beat span the sweeps (Single mode's, or the lanes') were last drawn with, live.
    protocol::BeatSpan placedSpan = protocol::BeatSpan::kOneBar;
    analysis::Lanes lanes;
    analysis::Compare compare;
    SweepImage image;
    std::optional<SweepWindow> imageWindow; // The window `image` was built for.
    TriggerState trigger;

    // A Beats frame saying the host has not reported a tempo was the last sent: whether it was
    // frozen.
    std::optional<bool> sentNoTempo;
    std::optional<Window> lastLive;
    std::optional<Window> lastShown;
    // Trigger or Free, live: the capture end of this track and of each lane shown, now and when the
    // last frame was drawn. A frame with the same ends and the same inputs would be the same.
    std::vector<std::uint64_t> liveEnds;
    std::vector<std::uint64_t> lastLiveEnds;
    // Live, in either time base: the channel counts and sample rates of this track and of each lane
    // shown, now and when the last frame was drawn, which are inputs too (formatsChanged).
    std::vector<std::uint64_t> liveFormats;
    std::vector<std::uint64_t> lastLiveFormats;
    // What decided the last frame made, besides its audio; none before the first.
    std::optional<analysis::FrameInputs> lastInputs;
    // The lane channel the lanes' rolled columns, and the sum's, were reduced from.
    protocol::ChannelView rolledLaneChannel = protocol::ChannelView::kMid;
    std::uint64_t lastEnd = 0;
    // New audio placed in the lanes between frames (advance), which the next frame draws.
    bool lanesPlaced = false;
    // The captured audio, summed over the tracks placed, when advance last placed the sweeps.
    std::uint64_t advancedCaptured = 0;
    // Single mode: each view's columns (tempo-synced sweep, or roll), and what they reduce.
    std::array<ColumnReduction, protocol::kChannelViewCount> viewReductions;
    std::array<RollColumns, protocol::kChannelViewCount> viewRolls;
    struct ViewReduction
    {
        std::size_t first = 0;
        int channels = 0;
        std::uint8_t views = 0;
    };
    ViewReduction viewReduction;
    // Single mode: the levels per block of the tempo-synced sweep, and the channel count and
    // view they were measured for; with the Meter on, its statistics per block too.
    BlockStats sweepStats;
    int sweepStatsChannels = 0;
    protocol::ChannelView sweepStatsView = protocol::ChannelView::kMid;
    MeterBlocks sweepMeter;
    // Reading a lane's image of two channels as its lane channel, which may be Mid or Side.
    // The lanes' frame: one part read alone, a feed as a key, and where a lane is drawn again.
    std::vector<SumPart> onePart;
    std::vector<std::int64_t> feedScratch;
    std::vector<SweepImage::Range> feedChanges;
    std::vector<float> laneScratch;
    Settings frameSettings; // The settings of the frame being produced.
    std::vector<float> readScratch;
    std::vector<float> triggerSamples;
    std::vector<float> viewSamples;
    std::vector<float> scratch;
    // The joins in a sweep's columns: the views', a lane's, and the Compare sum's (the playhead's
    // and every lane's).
    std::vector<std::size_t> viewSeams;
    std::vector<std::size_t> laneSeams;
    std::vector<std::vector<std::size_t>> lanesSeams; // Each Multi lane's, in lane order.
};

} // namespace orizon::engine
