#pragma once

#include "analyzer/CommandInbox.h"
#include "analyzer/Crop.h"
#include "analyzer/FrameBody.h"
#include "analyzer/Freeze.h"
#include "analyzer/Keys.h"
#include "analyzer/Lanes.h"
#include "analyzer/Readouts.h"
#include "analyzer/Reads.h"
#include "analyzer/Window.h"
#include "engine/Analyzer.h"
#include "engine/BlockStats.h"
#include "engine/Engine.h"
#include "engine/FrameEncoder.h"
#include "engine/PairAnalysis.h"
#include "engine/Reconstruction.h"
#include "engine/Reducer.h"
#include "engine/Settings.h"
#include "engine/SweepImage.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace orizon::engine::analysis {

// Screen or window positions [first, end).
struct Positions
{
    std::size_t first = 0;
    std::size_t end = 0;
};

// How far a change of a track's audio reaches in what is drawn from it shifted: positions
// before it and after it.
struct Reach
{
    std::size_t before = 0;
    std::size_t after = 0;
};

// Where a lane's part of the window is: its source, where the part starts there, and how many
// channels to read it with (one for audio held as the lane channel alone).
struct LaneSource
{
    const SampleSource* source = nullptr;
    std::uint64_t start = 0;
    int channels = 1;
    // Frozen, held at another rate or in another channel: it has none of this window's audio,
    // at any position.
    bool none = false;
};

// One compared track as a part of the sum or the difference: which lane, and how it is shifted,
// signed and lined up.
// Tempo-synced Compare frames: screen positions where compared tracks changed this frame, the
// sum lane's columns with what they sum (each compared lane, shifted and signed as previewed),
// and the latest matches and summing gains.
struct SumPart
{
    std::size_t lane = 0;
    std::ptrdiff_t offset = 0;
    // What the track is multiplied by: 1 as recorded, -1 flipped by a fix or by Align, and
    // -1 for the other tracks of a difference, which is the sum of this track and the
    // others negated (so 1 again for one Align flips).
    float gain = 1.0f;
    // Lined up by Align: shifted a fraction of a sample further than `offset` (0 for none),
    // through the filter `taps` (none for a whole shift), and read beyond the window shown
    // as far as its audio is held, since an effect's latency can exceed a short window.
    float fraction = 0.0f;
    std::shared_ptr<const std::vector<float>> taps = nullptr;
    bool aligned = false;
};

// What makes every match due again when it changes: the lanes compared, whether the audio is
// held or live, the lane channel and the kind of search (to align, or for a fix).
struct SearchView
{
    std::uint32_t laneSet = 0;
    bool frozen = false;
    protocol::ChannelView channel = protocol::ChannelView::kMid;
    bool aligning = false;

    bool operator==(const SearchView&) const = default;
};

// The part of the audio shown that the sum's matches and the gains describe: positions
// [first, end) of a sweep or window of `length`, and the view as the page asked for it (a zoomed
// live free-running window draws only its visible part, so a pan of the same width changes no
// position: the view itself says where it is).
struct ShownPart
{
    std::size_t first = 0;
    std::size_t end = 0;
    std::size_t length = 0;
    double viewStart = 0.0;
    double viewEnd = 1.0;

    bool operator==(const ShownPart&) const = default;
};

// The Beats frame being produced, as the lanes' builder and Compare share it: the playhead as a
// screen position, where compared tracks and this track changed in the frame, the frame's number
// (what the kept sums follow), and the recomputations under way that share the frame's
// kSumRefreshSamples (of aligned lanes in this frame, of the sums in the one before).
struct SweepFrame
{
    std::size_t playhead = 0;
    std::vector<SweepImage::Range> changes;
    std::vector<SweepImage::Range> ownChanges;
    // Lanes frames drawn in Beats, from 1.
    std::uint64_t number = 0;
    std::size_t feedShares = 0;
    std::size_t sumShares = 0;
};

// The Compare view (FR-15): the compared tracks' sum or difference as one more lane, each track's
// match against this one, and the summing gains or the null depth. In Beats from the lanes'
// persistent sweeps and levels per block (appendComparison); in Trigger and Free from a window of
// each lane's audio (renderCompare). Searches and gains are spread over frames.
class Compare
{
public:
    // `frameSettings` is the settings of the frame being produced, which the analyzer keeps.
    Compare(Engine& engine, Lanes& lanes, const Freeze& freeze, Reads& counted, FrameBody& body,
            TrackReadouts& readouts, const Settings& frameSettings);

    // Whether this frame compares tracks: Compare is on and another track is shown.
    [[nodiscard]] bool comparing() const { return comparingNow; }
    void setComparing(bool on) { comparingNow = on; }

    // At the start of a step: nothing has been stepped in it yet.
    void beginStep()
    {
        spreadStepped = false;
        searchEnded = false;
    }
    // Whether a frame is worth drawing for Compare alone: a match is due and its search can run
    // (live with the transport playing, searches are spaced by audio, so one needs new audio or
    // matches made due at once), or gains are not measured for what is shown and none are under
    // way.
    [[nodiscard]] bool wantsFrame(bool newAudio) const
    {
        return (matchesPending && !searchingSerial && (newAudio || searchAtOnce)) ||
               (!comparisonCache.valid && !gainJob.active);
    }
    // A search or gains are running over frames.
    [[nodiscard]] bool working() const { return searchingSerial.has_value() || gainJob.active; }
    [[nodiscard]] bool searching() const { return searchingSerial.has_value(); }
    // A match remains to search and no search is running.
    [[nodiscard]] bool searchWaiting() const { return matchesPending && !searchingSerial; }
    // Between frames that show something new: steps the search and gains in progress without
    // drawing. True when one ended, so that a frame shows it.
    bool stepSpreadWork(double liveRate);
    // Whether a sum is still being recomputed: frames go on meanwhile, also while frozen.
    // A track's shifted levels (Lane::fixedRefresh) need no term of their own: a shift that changes
    // them changes the fixed sum's parts too, and the sum, of at least two parts, is redone at
    // most half as fast, so it is still refreshing until they are done.
    // The same for a lane drawn from another alignment than the one now in use: a search that
    // ended in a frame, after its lanes were drawn, is shown by the next.
    [[nodiscard]] bool sumsRefreshing() const;

    // The Beats frame's scratch, which the lanes' builder fills before the lanes are drawn.
    SweepFrame sweep;
    // Trigger or Free: each lane's source and where this frame's window starts in it, in lane
    // order, which the lanes' builder fills before renderCompare.
    std::vector<LaneSource> laneSources;
    // Trigger or Free, not rolling or on another channel: the sum's rolled columns are dropped.
    void clearSumRoll() { sumRoll.clear(); }

    // What lane `lane`'s own columns are drawn from in the frame being produced: its audio as
    // recorded, or, compared in the difference with Align on, as its alignment has it.
    [[nodiscard]] SumPart laneFeed(std::size_t lane) const;
    // A feed as a key (Lane::reducedFeed): none for audio as recorded.
    [[nodiscard]] static std::optional<FeedKey> feedKey(const SumPart& feed);
    // What a change of `parts`' audio reaches (Reach).
    static Reach reachOf(const std::vector<SumPart>& parts);
    // Fills lane `lane`'s Lined for this frame: where its sweep or this track's changed, widened
    // by `reach` (what such a change reaches in anything lined up) and `slack` (the whole blocks
    // and columns around it that are read with it). None for a stretch longer than kLinedSamples
    // (a frame after a long pause, or a sweep that wrapped), which is then filtered as it is read.
    void lineUpChanges(std::size_t lane, std::size_t length, Reach reach, std::size_t slack);
    // The same for a block drawn with its neighbours, from `position`, which may lie before the
    // sweep's first position or reach past its last: those are read round the wrap from each
    // part's image, as the sweep's next or previous pass; NaN where a part is lined up (its shift
    // reads off the sweep there, FR-15.9) or its lane is not on that length.
    void readSumBlock(const std::vector<SumPart>& parts, std::size_t length, std::int64_t position,
                      std::span<float> into);
    // The sum lane, drawn over `crop`, and the matches and gains, measured over its visible part.
    // `playhead` is the sweep's playhead as a screen position, where the newest audio is; the
    // lanes' audio is at `sampleRate`.
    void appendComparison(FrameHeaderValues& header, const Crop& crop, std::uint64_t count,
                          std::size_t columns, bool previewFix, std::size_t playhead,
                          double sampleRate);
    // The joins in the sum lane's columns, as appendComparison left them.
    [[nodiscard]] std::span<const std::size_t> sumSeams() const { return sumSeamList; }
    // Trigger or Free: the Compare frame of `window` (`sampleCount` samples from `start` of this
    // track, shown over `crop`, at `factor` points per sample, `rolling` on fixed column
    // boundaries), from the lanes' sources in `laneSources`, whose audio is at `sampleRate`.
    void renderCompare(FrameHeaderValues header, const Window& window, std::uint64_t start,
                       std::uint64_t sampleCount, const Crop& crop, std::size_t factor,
                       bool rolling, double sampleRate, const Commands& command,
                       std::vector<std::byte>& frame);
    // The sum lane's bit in a frame's `invalidLanes`: set when a compared lane's is, since the sum
    // of a sample that is not finite is not finite either.
    [[nodiscard]] std::uint32_t sumLaneBit(std::uint32_t laneBits) const;

private:
    // Tempo-synced Compare frames, over screen positions of the sweep of `length` samples: lane
    // `index`'s lane channel from `from` (silent while the lane is not on that length), and the sum
    // of `parts` from `position`.
    void readLaneImage(std::size_t index, std::size_t length, std::uint64_t from,
                       std::span<float> into);
    void readSum(const std::vector<SumPart>& parts, std::size_t length, std::size_t position,
                 std::span<float> into);
    // Keeps `stats`, the levels of the sum of `parts` per block, in step: where compared tracks
    // changed this frame, widened by `reach` (positions before and after), and when they do not
    // hold `key` as of the frame before (`kept`: other parts, or a frame that left them out), all
    // of them again over the next frames, as one of `shares` recomputations under way (see
    // kSumRefreshSamples); all at once for a new length. True if levels were measured again beyond
    // this frame's changes.
    template <typename Key>
    bool updateSumStats(KeptLevels<Key>& levels, const std::vector<SumPart>& parts, Reach reach,
                        std::size_t length, std::size_t block, std::size_t shares);
    // The energies a summing gain over screen positions `ranges` needs: into `tracks`, each of
    // `parts` (shifted as it is), and into `sums` their sum, whose levels per block `sumStats`
    // keeps; per block inside each range and per piece of a block at its edges, so that the gain
    // covers exactly those positions.
    void collectEnergies(std::span<const Positions> ranges, std::size_t length, std::size_t block,
                         const std::vector<SumPart>& parts, const BlockStats& sumStats,
                         std::vector<std::vector<double>>& tracks,
                         std::vector<std::span<const double>>& spans, std::vector<double>& sums);
    // The compared track whose match to search this frame, as a lane index, if any.
    std::optional<std::size_t> matchToSearch(std::uint32_t laneSet, const ShownPart& shown,
                                             std::uint64_t now, std::uint64_t shownFrom);

    Engine& engine;
    Lanes& lanes;
    const Freeze& freeze;
    Reads& counted;
    FrameBody& body;
    TrackReadouts& readouts;
    const Settings& frameSettings;
    bool comparingNow = false;
    RollColumns sumRoll;
    std::vector<float> sumSamples;
    std::vector<std::vector<float>> laneSamples;
    std::vector<std::vector<float>> fixedLanes;
    std::vector<std::span<const float>> rawTracks;
    std::vector<std::span<const float>> fixedTracks;
    // Each compared track's last match by serial, with the capture end when it was searched, and
    // the lanes and visible part it was searched over.
    struct MatchState
    {
        PairAnalysis analysis;
        // Searched to align the tracks (the difference's kind, over Align's reach), not for a
        // fix: which of the analysis's fields it filled.
        bool aligned = false;
        std::uint64_t analysedAt = 0;
        std::uint64_t wait = 0; // Audio to pass after analysedAt before the next search.
        int failedReads = 0;    // Tries since its audio was last read, in this view.
    };
    std::map<std::uint64_t, MatchState> matchStates;
    // The search in progress, spread over frames (kMatchSearchWork): the track it measures, and the
    // capture end when it started, which its match is dated by.
    PairSearch matchSearch;
    bool searchAligning = false; // The kind of the search in progress.
    std::optional<std::uint64_t> searchingSerial;
    std::uint64_t searchStartedAt = 0;
    // Trigger or Free, Compare: the summing gains being measured over frames (kGainReadWork), of
    // the window where it was when they began (each lane's start then), with the parts then; the
    // parts read so far, and then the gains measured so far (the sum as recorded, then fixed).
    struct GainJob
    {
        bool active = false;
        std::uint64_t at = 0; // The capture end when it began.
        std::size_t first = 0;
        std::size_t visibleCount = 0;
        std::size_t fixedFirst = 0;
        std::size_t fixedEnd = 0;
        std::vector<std::uint64_t> laneStarts;
        // Per lane, the oldest sample its parts read that its source held when they began.
        std::vector<std::uint64_t> needFrom;
        std::vector<std::uint64_t> tracks; // The tracks compared, in lane order.
        std::vector<SumPart> raw;
        std::vector<SumPart> fixed;
        // The positions of the visible part where every aligned part read so far had its audio:
        // the difference is measured there alone.
        Positions held;
        // The last lane is the difference: `raw` holds its parts, whose sum is measured against
        // part `reference` (this track) for the null depth, and nothing is measured as fixed.
        bool difference = false;
        std::size_t reference = 0;
        std::size_t next = 0;
        int measured = 0;       // Gains measured: as recorded, then as fixed.
        bool measuring = false; // The next gain's measurement has begun.
        GainMeasure measure;
        float sumGain = 0.0f;
        std::uint64_t count = 0; // The window's length when they began, and its levels' block.
        std::size_t block = 0;
        // A match ended while it ran: the parts it read are not the newest, so the gains are
        // measured again once it ends.
        bool stale = false;
    };
    GainJob gainJob;
    // The stages both time bases share.
    void beginSearch(std::size_t lane, std::size_t reach, std::size_t block, bool aligning,
                     std::uint64_t now);
    [[nodiscard]] bool searchStepped(double liveRate);
    void appendPartsKey(const std::vector<SumPart>& parts, std::vector<PartKey>& key) const;
    void appendTrailer(FrameHeaderValues& header);
    // Steps the search in progress; true when it ended this frame and its match is stored.
    bool continueMatchSearch(double liveRate);
    void adoptAlignment(std::uint64_t serial, const PairAnalysis& match);
    // The compared tracks as parts of the sum, in rawParts and fixedParts: as recorded, and
    // shifted and flipped as matched; and as parts of the difference. Both time bases build them
    // here, so they agree.
    void buildParts();
    // Whether the frame being produced shows the difference in Compare's last lane.
    [[nodiscard]] bool differenceShown() const;
    // The last lane's parts: the difference's, or the sum's as recorded or as the fix previews.
    [[nodiscard]] const std::vector<SumPart>& shownParts(bool previewFix) const;
    // Which of `parts` is this track.
    [[nodiscard]] std::size_t ownPart(const std::vector<SumPart>& parts) const;
    // Starts the gains afresh when the last lane is not the one they were measured for.
    void followLane();
    // The matches' values, one set per lane, into comparisonCache.matches.
    void packMatches();
    // The earliest (at most 0) and latest (at least 0) sample `parts` read, from the position
    // each is shown at: their shifts, and around an aligned part's the reach of its filter.
    static std::pair<std::ptrdiff_t, std::ptrdiff_t> fixedReach(const std::vector<SumPart>& parts);
    // The first and last sample `part` reads, from the position it is shown at.
    static std::pair<std::ptrdiff_t, std::ptrdiff_t> readsOf(const SumPart& part);
    // Steps the gains in progress by a frame's budget; true when they were published.
    bool stepGainJob();
    // The gains are due again for the live audio that arrived since they were measured.
    [[nodiscard]] bool gainsDueByTime(std::uint64_t now, std::uint64_t interval) const;
    // A track's capture has moved past audio the gains in progress need.
    [[nodiscard]] bool gainAudioReplaced() const;
    bool spreadStepped = false; // This produce stepped them already.
    bool searchEnded = false;   // ...and a search ended, which the frame drawn shows.
    // Adds `part` to `into` over positions from `position` of a window of `count` samples: each
    // shows the part's sample at position + offset, flipped if it is, and silence beyond the
    // window, read by `read`. False if the part's capture does not hold its samples yet.
    template <typename Read>
    bool addPartFrom(const Read& read, const SumPart& part, std::size_t position,
                     std::uint64_t count, std::span<float> into);
    std::uint64_t lastMatchSearch = 0; // Capture end of the last search.
    bool matchesPending = false;       // Matches remain to search: frames go on meanwhile.
    // How Align lines a compared track up with this one: the shift in whole samples and the
    // fraction beyond, the filter that reads the wave there, and whether it is flipped. Its
    // level is left as it is: a change of level is part of what an effect did, and belongs in
    // the difference.
    struct Alignment
    {
        std::ptrdiff_t offset = 0;
        float fraction = 0.0f;
        bool flipped = false;
        std::shared_ptr<const std::vector<float>> taps = nullptr;
    };
    // The alignment in use of each compared track, by serial: the last one a search found, kept
    // until one finds another (a steady routing redoes nothing), and dropped with the matches.
    std::map<std::uint64_t, Alignment> alignments;
    // The part a compared track is in the difference, or in its own lane when Align lines it up:
    // as recorded, or as its alignment has it while Align is on.
    [[nodiscard]] SumPart alignedPart(std::size_t lane, float sign) const;
    // Samples either side of a position that an aligned part's filter reads.
    static constexpr std::size_t kAlignReach = kReconstructionReach;
    Reconstruction alignFilter{kAlignReach};

    // Tempo-synced: empties `into`, read from `position` of a sweep of `length`, where the
    // aligned `part` has no audio of the moments shown there: where it would read past the
    // sweep's edges, or across the playhead, beyond which the sweep holds the previous pass.
    void blankUnheld(const SumPart& part, std::size_t length, std::size_t position,
                     std::span<float> into) const;
    // Trigger or Free: adds the aligned `part` to `into` over window positions from `position`
    // (which may lie before the window, as a column's neighbours do), read from `lane`, whose
    // part of the window starts at `laneStart`, as far beyond the window as it holds audio.
    // Returns the positions of `into` where it holds every sample read; nothing is added
    // elsewhere.
    Positions addAlignedPart(const LaneSource& lane, std::uint64_t laneStart, const SumPart& part,
                             std::int64_t position, std::span<float> into);
    std::vector<float> alignScratch;
    static constexpr std::size_t kLinedSamples = std::size_t{1} << 17U;
    struct ComparisonCache
    {
        std::vector<float> matches;
        float sumGain = 0.0f;
        float fixedGain = 0.0f;
        // The difference's null depth, and which the last lane was when all three were measured:
        // the sum has the gains and no depth, the difference the depth and no gains.
        float nullDepth = std::numeric_limits<float>::quiet_NaN();
        protocol::CompareLane lane = protocol::CompareLane::kSum;
        bool aligned = false;              // Whether Align lined the difference's tracks up then.
        std::vector<std::uint64_t> tracks; // The tracks the gains were measured for.
        std::uint64_t at = 0;
        bool valid = false;
    };
    ColumnReduction sumReduction;
    std::vector<SumPart> rawParts;   // The compared tracks as recorded...
    std::vector<SumPart> fixedParts; // ...and shifted and flipped as matched.
    // The difference: this track, and the other compared tracks negated.
    std::vector<SumPart> differenceParts;
    // The sum lane's columns in Beats: the parts this frame draws, and what the columns kept
    // were drawn from. In Trigger and Free: the rolled columns' key this frame, and the one kept.
    // A Compare frame of one time base leaves nothing kept for the other: its next frame draws
    // every column again (appendComparison, renderCompare).
    std::vector<PartKey> sumKey;
    Kept<std::vector<PartKey>> sumKept;
    RollKey rollKey;
    RollKey rolledSumKey;
    bool sumRolled = false; // Whether the rolled columns kept are rolledSumKey's.
    // Tempo-synced: the sum lane's span, visible part and columns, and its pending recomputation.
    std::optional<SumGeometry> lastSumGeometry;
    SumRefresh sumRefresh;
    std::vector<float> sumScratch;
    // A compared lane's or a sum part's neighbours past a window's ends, and their read.
    std::vector<float> marginSamples;
    std::vector<float> marginScratch;
    // The sums' levels per block, and the parts they were measured for.
    KeptLevels<SumKey> rawSum;
    KeptLevels<SumKey> fixedSum;
    // The difference's levels per block, kept only while it is the lane on show (as the sums'
    // are only while the sum is), for its null depth.
    KeptLevels<SumKey> differenceSum;
    // The match search's copies of the visible part, and the gains' energies.
    std::vector<float> matchOwn;
    std::vector<float> matchTrack;
    std::vector<float> pieceScratch;
    std::vector<float> pieceSumScratch;
    std::vector<std::vector<double>> trackEnergies;
    std::vector<std::span<const double>> energySpans;
    std::vector<std::vector<double>> fixedTrackEnergies;
    std::vector<std::span<const double>> fixedEnergySpans;
    std::vector<SumPart> onePart; // One part of a sum, read alone.
    std::vector<double> sumEnergies;
    std::vector<double> fixedSumEnergies;
    ComparisonCache comparisonCache;
    // What the matches on show were made due for: the lanes, the freeze, the channel and the kind
    // of search; and the part of the audio shown.
    SearchView matchedSearch;
    ShownPart matchedPart;
    std::uint64_t matchShownFrom =
        0;                     // Frozen in Trigger or Free: where the window starts, as panned.
    bool panning = false;      // Frozen and panned this frame: its searches and gains wait a frame.
    bool searchAtOnce = false; // Matches made due with no audio to space their searches by.
    std::vector<std::size_t> sumSeamList;
    std::vector<float> laneScratch;
    std::vector<float> readScratch;
    std::vector<float> viewSamples;
    std::vector<float> scratch;
};

} // namespace orizon::engine::analysis
