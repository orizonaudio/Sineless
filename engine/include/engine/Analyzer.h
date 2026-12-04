#pragma once

#include "engine/BlockClock.h"
#include "engine/BlockStats.h"
#include "engine/Engine.h"
#include "engine/FrameEncoder.h"
#include "engine/HoldBuffer.h"
#include "engine/InstanceRegistry.h"
#include "engine/LaneHold.h"
#include "engine/Meter.h"
#include "engine/PairAnalysis.h"
#include "engine/Reconstruction.h"
#include "engine/Reducer.h"
#include "engine/Settings.h"
#include "engine/SweepImage.h"
#include "engine/Trigger.h"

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

// A compared track's match is searched over the kMatchWindowSeconds of audio before the playhead
// (or the newest of the view, zoomed away from it), continuing at the right edge into the end of
// the previous pass when the playhead is near the left one: a match is a property of the routing,
// not of the whole span, and a search over a long view would stall the frames. Each track's match
// is searched again at most every kMatchRefreshSeconds of audio, one track at a time and at most
// one every kMatchSpacingSeconds, so that many tracks share the analysis thread. A long search is
// spread over frames (kMatchSearchWork), so at high rates the refreshes come further apart.
inline constexpr double kMatchWindowSeconds = protocol::kMatchWindowSeconds;
inline constexpr double kMatchRefreshSeconds = 0.5;
inline constexpr double kMatchSpacingSeconds = 0.1;
// A match search is spread over frames, at most about this many multiply-adds of it in each
// (passes over its window, and the transforms of its cross-correlation, each counted as the
// multiply-adds it takes as long as), so that a long window at a high rate (8 s at 96 kHz takes
// some 30 million) does not stall one frame: a millisecond or two's work on a fast machine, so a
// slower one still keeps its frames.
inline constexpr std::size_t kMatchSearchWork = std::size_t{1} << 23U;
// Trigger or Free's Compare gains are measured over frames too, reading or passing over at most
// about this many samples of the compared tracks in each: fifteen tracks over a 4 s view at
// 96 kHz, as recorded and as fixed, are some 11 million read and twice as many passed over.
inline constexpr std::size_t kGainReadWork = std::size_t{1} << 22U;
// A match search that could not read all its audio is tried again this soon. Frozen or stopped,
// searches are not spaced, and this keeps a search that keeps failing from running every frame.
inline constexpr double kMatchRetrySeconds = 0.05;
// Frozen, a match whose audio could not be read is tried again on the frames that follow (a held
// copy caught short is captured again on the next one), at most this many times in all: one that
// can never be read, such as a track holding too little of the view, then stops being tried, so
// that it does not keep the frozen view drawing.
inline constexpr int kFrozenReadTries = 3;

// Levels (peak and energy) are kept per block of this many seconds of audio, so that readouts and
// summing gains cost a pass over blocks; the Compare view judges per block whether tracks sound
// together.
inline constexpr double kStatsBlockSeconds = 0.01;

// When the parts of a Compare sum change (a track checked, or a match moved), its levels and
// columns are summed again over the whole sweep, at most this many samples of compared tracks per
// frame in all, shared by the sums and shifted tracks being redone: a long sweep of many tracks,
// or many matches moved at once, is redone over a few frames instead of stalling one.
inline constexpr std::size_t kSumRefreshSamples = std::size_t{1} << 21U;

// At most this many lanes are drawn in the multi-track view: tracks, and in the Compare view
// their sum; and at most this many tracks, so that the sum always has a lane.
inline constexpr std::size_t kMaxLanes = protocol::kMaxLanes;
inline constexpr std::size_t kMaxShownTracks = protocol::kMaxShownTracks;

// One track of the multi-track view, as the UI labels it.
struct LaneLabel
{
    std::uint64_t id = 0; // Stable while the track exists; the UI names tracks by it.
    std::string name;
    std::optional<std::uint32_t> colour;
    bool own = false; // The instance whose editor shows the lanes.
    // Its number among the instances on its track, shown or not; 0 for the only one.
    std::uint32_t instance = 0;

    bool operator==(const LaneLabel&) const = default;
};

// The tracks behind the lanes of frames whose laneSet is `id`, in lane order.
struct LaneSet
{
    std::uint32_t id = 0;
    std::vector<LaneLabel> lanes;
};

// One instance in the process, as the editor lists it to choose the tracks shown.
struct TrackEntry
{
    LaneLabel label;
    bool shown = false; // A lane of this instance's multi-track view; always for its own.

    bool operator==(const TrackEntry&) const = default;
};

// Every instance in the process, in lane order (the host's track order, then creation); `id`
// changes whenever the list does, from 1.
struct TrackList
{
    std::uint32_t id = 0;
    std::vector<TrackEntry> tracks;
};

// The analysis's work since it was created, counted rather than timed, so that tests and
// benchmarks can check that a frame's cost follows what changed, not the size of what is shown.
// Copying audio is not counted: placing it into sweeps (all of a sweep when one is rebuilt, as
// when its length changes) and holding it on freeze. A rebuilt sweep's columns are then all
// reduced again, which is.
struct AnalysisWork
{
    // Samples read back from the capture, held audio or sweep images to reduce, measure, sum or
    // search them: one per channel view read, so a Mid read from a stereo capture counts once.
    std::uint64_t samplesRead = 0;
    // Of those, the samples reduced into screen columns: views, lanes and the Compare sum lane.
    std::uint64_t samplesReduced = 0;
    // Samples of compared tracks added into a Compare sum, for its columns or its levels.
    std::uint64_t samplesSummed = 0;
    // Of those read, the samples read for match searches: of both tracks of each pair searched,
    // over the newest kMatchWindowSeconds (or less, of a shorter sweep or view).
    std::uint64_t samplesSearched = 0;
    // Searches for a compared track's match, and their multiply-adds (each spread over frames).
    std::uint64_t matchSearches = 0;
    std::uint64_t searchWork = 0;
    // Samples passed over measuring Compare's summing gains (each measurement spread over frames).
    std::uint64_t gainWork = 0;
    // Live Beats sweeps updated to take new audio, one per sweep or lane each time: as audio
    // arrives and for each frame, not on every analysis step.
    std::uint64_t sweepUpdates = 0;
};

// The part of a window that the screen shows, as indices of a block that starts `offset` samples
// before the window's first sample (index i is window position i - offset), with one extra point
// beyond each edge so a raw trace reaches the screen edges, and `lead` and `trail` more each side
// read only as neighbours for the wave between the samples (the raw view's reach for raw frames,
// the columns' for min/max columns); the frame drops them. With an offset, those neighbours may
// lie past the window's ends, read from the audio around it, NaN where none is held.
// `startFraction` is where the visible part starts, in samples from `first`.
struct Crop
{
    std::size_t first = 0;
    std::size_t end = 0;
    double startFraction = 0.0;
    double visibleSamples = 0.0;
    std::size_t lead = 0;
    std::size_t trail = 0;
    std::size_t offset = 0;
};

// Per-editor-session analysis: turns the capture into display frames. It is
// created when the editor opens, so the hold buffer is allocated only then.
//
// In the multi-track view it reads the other instances shown from `registry`.
//
// Commands may come from any non-audio thread; produce() runs on the analysis worker.
class Analyzer
{
public:
    explicit Analyzer(Engine& engine,
                      const InstanceRegistry& registry = InstanceRegistry::shared());
    ~Analyzer();
    Analyzer(const Analyzer&) = delete;
    Analyzer& operator=(const Analyzer&) = delete;

    // Device-pixel width of the trace area; no frames are produced while it is 0.
    void setColumns(std::size_t columns);
    void setFrozen(bool frozen);
    // While frozen: how far back to move the view, in seconds.
    void setPan(double seconds);
    // Single mode: wait for the next trigger again.
    void arm();
    // View zoom: the part of the span on screen, as fractions. Out-of-range or reversed
    // values are ignored. Only that part is reduced to screen columns.
    void setView(double start, double end);
    // The other tracks the multi-track view shows, by lane id: at most kMaxShownTracks with this
    // one, which is always shown. The selection is kept with the instance (Engine::shown), so that
    // it outlives this analyzer, but is not saved; a new instance shows its own track alone.
    void setShown(const std::vector<std::uint64_t>& ids);
    // Compare view: whether the sum previews the fix.
    void setPreviewFix(bool on);
    // Draws the frame again at the next request, whatever has changed: for a page that has just
    // loaded (or loaded again after its process ended) and has no frame yet.
    void redraw();
    // The time free-running windows are paced by: monotonicNanos, or a simulated clock in tests.
    using Clock = std::function<std::uint64_t()>;
    void setClock(Clock clock);

    // Writes the next frame into `frame`. Returns false when there is nothing new to show.
    bool produce(std::vector<std::byte>& frame);
    // Places the audio captured since the last frame into the tempo-synced sweeps without
    // producing a frame: for when no frame is wanted, so that nothing is missed meanwhile however
    // short the capture. Runs on the analysis worker, like produce().
    void advance();

    // The lanes of the latest multi-track frames; the id changes whenever they do. Any thread.
    [[nodiscard]] LaneSet laneSet() const;
    // Every instance in the process as of the latest multi-track frame, and which are shown; none
    // (id 0) before the first. Any thread.
    [[nodiscard]] TrackList trackList() const;

    // The work done so far. On the analysis worker, like produce().
    [[nodiscard]] const AnalysisWork& work() const;

private:
    // The analysis itself (engine/src/analyzer/): its state is no part of this interface.
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace orizon::engine
