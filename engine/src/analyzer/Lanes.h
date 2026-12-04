#pragma once

#include "analyzer/Freeze.h"
#include "analyzer/Keys.h"
#include "analyzer/LaneMapping.h"
#include "analyzer/Pacing.h"
#include "analyzer/SweepPlacer.h"
#include "engine/Analyzer.h"
#include "engine/BlockStats.h"
#include "engine/Engine.h"
#include "engine/InstanceRegistry.h"
#include "engine/LaneHold.h"
#include "engine/Meter.h"
#include "engine/Reducer.h"
#include "engine/Settings.h"
#include "engine/SweepImage.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace orizon::engine::analysis {

// One track of the multi-track view: its own persistent sweep, and its audio while frozen.
struct Lane
{
    // Another track's image holds its lane channel alone; this track's, its captured channels
    // (both of a stereo track), which the Meter reads Left and Right from.
    explicit Lane(int imageChannels = 1) : image(imageChannels) {}
    std::shared_ptr<Engine> engine;
    SweepImage image;
    std::optional<SweepWindow> window;
    std::uint64_t end = 0; // Where the last update placed the sweep to.
    // Where this track's audio is in this lane's capture (the captures started at different
    // moments): what Beats keeps of it from placement to placement.
    LaneMapping mapping;
    LaneHold hold;
    // Shown while the multi-track view was frozen: none of its audio was held at the freeze,
    // so its lane is empty until the display resumes (FR-6).
    bool heldNothing = false;
    // The lane's screen columns, and the part of the sweep they reduce.
    ColumnReduction reduction;
    std::size_t reducedFirst = 0;
    // Trigger or Free, rolling: the lane's columns, kept as they scroll.
    RollColumns roll;
    // The lane's levels per block of its sweep, for summing gains.
    BlockStats stats;
    // This track's lane: the Meter's statistics per block of its sweep.
    MeterBlocks meter;
    // Tempo-synced Compare, while the fix shifts this track: its levels per block as shifted,
    // for the fixed summing gain, the shift they were measured for and their pending
    // recomputation (see updateSumStats).
    KeptLevels<ShiftKey> shifted;
    bool shifting = false; // Whether its levels as shifted are kept now.
    // What the lane's columns were last drawn from: nothing for its audio as recorded, or the
    // alignment it was read through (feedKey). Columns drawn from another feed are drawn
    // again: a sweep's over the next frames (feedRefresh), rolled ones afresh.
    std::optional<FeedKey> reducedFeed;
    SumRefresh feedRefresh;
    std::optional<FeedKey> rolledFeed;
    // Tempo-synced, lined up between samples: the lane's audio as its alignment's filter
    // reads it (before its gain), over the positions this frame's new audio reaches. Its own
    // columns, its levels, and the difference's levels and columns each read that stretch
    // every frame: filtered once here, in the lanes frame `frame` (0: none).
    struct Lined
    {
        std::uint64_t frame = 0;
        std::ptrdiff_t offset = 0;
        float fraction = 0.0f;
        std::size_t length = 0; // The sweep's.
        std::size_t first = 0;
        std::vector<float> values;
    };
    Lined lined;
};

// The channel count a lane's image is read with: one view of the captured channels (another
// track's lane channel), or this track's captured channels.
inline int imageChannels(const SweepImage& image, int inputChannels)
{
    return image.channels() == 1 ? 1 : inputChannels;
}

// The tracks of the multi-track view: which are shown and in what order, each one's lane (its
// sweep, its held audio, its columns and levels), the labels the editor reads, and the lanes'
// sweeps: placed live at this track's playhead, held at a freeze and caught up to it.
class Lanes
{
public:
    // `placedSpan` is the beat span the sweeps were last drawn with, live, which Single's sweep
    // shares.
    Lanes(Engine& engine, const InstanceRegistry& registry, const Freeze& freeze, Pacing& pacing,
          SweepPlacer& placer, protocol::BeatSpan& placedSpan);

    // The selection is kept with the instance, so that it outlives the analyzer (the editor
    // closed and opened again); it is not saved. This track is always shown, whether or not it
    // is asked for: select shows it first and counts the others only.
    void setShown(const std::vector<std::uint64_t>& ids);
    // The lanes of the latest multi-track frames; the id changes whenever they do. Any thread.
    [[nodiscard]] LaneSet laneSet() const;
    // That set's id alone, for the analysis worker, which chose it.
    [[nodiscard]] std::uint32_t laneSetId() const { return setId; }
    // Every instance in the process as of the latest multi-track frame, and which are shown; none
    // (id 0) before the first. Any thread.
    [[nodiscard]] TrackList trackList() const;

    // The tracks of the multi-track view: this instance's own and the others it shows, in the
    // host's order, at most kMaxShownTracks (the Compare view adds one lane, their sum).
    // Publishes their labels and the list of every instance, keeps each lane's state across
    // frames, and holds each lane's audio while frozen. Returns the own lane's serial. Called at
    // every step: the tracks are chosen again only when what they are chosen from changed (the
    // instances, a track's name, colour or place in the host's order, the tracks ticked), so a
    // step with nothing new reads a few counts and allocates nothing.
    std::uint64_t select(const Settings& settings);
    // Frees the lanes' sweeps and holds, outside the multi-track view.
    void clear()
    {
        lanes.clear();
        chosenFrom.reset();
    }

    [[nodiscard]] Lane& lane(std::uint64_t serial) { return *lanes.at(serial); }
    [[nodiscard]] const Lane& lane(std::uint64_t serial) const { return *lanes.at(serial); }
    // The lanes' serials in their order on screen, and this instance's.
    [[nodiscard]] const std::vector<std::uint64_t>& order() const { return laneOrder; }
    [[nodiscard]] std::uint64_t ownSerial() const { return ownLane; }
    // Every lane, by serial.
    [[nodiscard]] auto begin() const { return lanes.begin(); }
    [[nodiscard]] auto end() const { return lanes.end(); }

    // Live: places each lane's new audio into its sweep of `span`, this track's first (the
    // others take its length); every lane again when `settingsChanged`. True if any lane changed.
    bool place(const Settings& settings, protocol::BeatSpan span, bool settingsChanged);
    // The length a lane's image takes for `sweep`: this track's image's when the sweep is within
    // the tolerance of it, the sweep's own otherwise.
    [[nodiscard]] std::uint64_t sharedLength(std::uint64_t serial, const SweepWindow& sweep) const;
    // Frozen, a span cropped from the lanes, over [start, end) of the own lane's image: each lane
    // still filling in shows that span rebuilt from its held audio (see showHeldPart); a whole
    // lane keeps the crop, with all it drew. True if any lane's part changed.
    bool showFrozenParts(protocol::BeatSpan span, double start, double end,
                         const Settings& settings);

    // The channel every lane shows in Multi: the one `settings` choose. Frozen, another track's
    // lane held in another channel is drawn empty.
    [[nodiscard]] static protocol::ChannelView laneChannel(const Settings& settings);
    // What this track's lane reads, which the frame names: its lane channel, or L on a mono
    // track, whose one channel every view reads.
    [[nodiscard]] protocol::ChannelView ownLaneView(const Settings& settings) const;
    // The view `lane`'s image holds of `channel`: L on a mono track, whose one channel every view
    // reads, so that its image is kept when the channel changes.
    [[nodiscard]] static protocol::ChannelView laneView(const Lane& lane,
                                                        protocol::ChannelView channel);

private:
    // What the tracks shown are chosen from, as counts of its changes.
    struct ChosenFrom
    {
        InstanceRegistry::Stamp instances;
        std::uint64_t ownTrack = 0; // This track's info: it is shown alone when not registered.
        std::uint64_t shown = 0;    // The tracks ticked.

        bool operator==(const ChosenFrom&) const = default;
    };
    // Chooses the tracks shown and their order, publishes them, and makes the lanes of those
    // newly shown; `from` is what they are chosen from, read before it.
    void choose(ChosenFrom from);
    // What every step does for the lanes chosen: starts one over when its track's channel count
    // changed, holds each at a freeze (again, when a hold was caught short) and releases the
    // holds live.
    void keepUp(const Settings& settings);
    void publishLanes(std::vector<LaneLabel> labels, std::vector<TrackEntry> tracks);
    // Where another track's lane is placed to: where this track's playhead stands, in the lane's
    // capture.
    [[nodiscard]] std::uint64_t laneSweepEdge(Lane& lane, const Lane& own);
    void catchUpToHold(Lane& lane, const Settings& settings);

    Engine& engine;
    const InstanceRegistry& registry;
    const Freeze& freeze;
    Pacing& pacing;
    SweepPlacer& placer;
    protocol::BeatSpan& placedSpan;
    // Lanes by member serial, and their order on screen.
    std::map<std::uint64_t, std::unique_ptr<Lane>> lanes;
    std::vector<std::uint64_t> laneOrder;
    std::uint64_t ownLane = 0;            // Serial of this instance's lane.
    std::optional<ChosenFrom> chosenFrom; // None: not chosen yet, or cleared since.
    std::uint32_t setId = 0;              // published.id, as the worker last set it.
    mutable std::mutex laneMutex;
    LaneSet published;
    TrackList publishedTracks;
    std::vector<float> scratch;
};

} // namespace orizon::engine::analysis
