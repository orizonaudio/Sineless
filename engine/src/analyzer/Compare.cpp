#include "analyzer/Compare.h"

#include "engine/ChannelViews.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <utility>

namespace orizon::engine::analysis {

using protocol::ChannelView;
using protocol::FrameFlag;
using protocol::SettingId;

namespace {

// `lanes` matches that are none: no correlation or offset (NaN), and not related (polarity 0).
void assignNoMatches(std::vector<float>& values, std::size_t lanes)
{
    values.assign(lanes * protocol::kMatchValues, std::numeric_limits<float>::quiet_NaN());
    for (std::size_t lane = 0; lane < lanes; ++lane) {
        values[(lane * protocol::kMatchValues) + 2] = 0.0f;
    }
}

// A part's gain as a whole number for a sum's key: its bits, so that any change of it is one.
std::int64_t gainKey(float gain)
{
    return std::bit_cast<std::int32_t>(gain);
}

// Adds to `into` the wave through `neighbours` a fraction of a sample on, as `taps` weigh it,
// times `gain`: point i from neighbours i to i + taps.size() - 1. A stretch at a time, tap by
// tap: each pass adds one tap's share to every point of the stretch, with no sum carried from
// one multiply to the next, so the compiler does several points at once; summed point by point,
// a filter of 32 taps takes five times as long.
void addFiltered(std::span<const float> taps, const float* neighbours, float gain,
                 std::span<float> into)
{
    constexpr std::size_t kStretch = 512; // With its neighbours, well inside the nearest cache.
    for (std::size_t first = 0; first < into.size(); first += kStretch) {
        const std::size_t count = std::min(kStretch, into.size() - first);
        const float* const samples = neighbours + first;
        std::array<float, kStretch> sums{};
        for (std::size_t k = 0; k < taps.size(); ++k) {
            const float tap = taps[k];
            const float* const shifted = samples + k;
            for (std::size_t i = 0; i < count; ++i) {
                sums[i] += tap * shifted[i];
            }
        }
        float* const out = into.data() + first;
        for (std::size_t i = 0; i < count; ++i) {
            out[i] += gain * sums[i];
        }
    }
}

// What a sum of `parts` costs to recompute, in tracks read: a part read through a filter counts
// as four.
template <typename Parts> std::size_t weightOf(const Parts& parts)
{
    std::size_t weight = 0;
    for (const auto& part : parts) {
        weight += part.taps ? 4 : 1;
    }
    return weight;
}

// Whether a part's levels per block are other than its lane's as recorded: shifted (a flip
// changes no level).
template <typename Part> bool changesLevels(const Part& part)
{
    return part.offset != 0 || part.fraction != 0.0f;
}

// Where the fixed sum is measured, of positions [first, end) of a span of `count`: where every
// compared track, shifted by its fix (offsets from `earliest`, at most 0, to `latest`, at least 0),
// has samples of its own. At the span's edges a shift reaches past them (into audio not captured
// yet, at the right edge live), and a track summed with that silence would read as a weaker fix
// than it is. Empty (first == end) when no position has them all.
std::pair<std::size_t, std::size_t> fixedPart(std::size_t first, std::size_t end, std::size_t count,
                                              std::ptrdiff_t earliest, std::ptrdiff_t latest)
{
    const auto from = std::max<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(first), -earliest);
    const auto to =
        std::max(from, std::min<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(end),
                                                static_cast<std::ptrdiff_t>(count) - latest));
    return {static_cast<std::size_t>(from), static_cast<std::size_t>(to)};
}

} // namespace

Compare::Compare(Engine& engine, Lanes& lanes, const Freeze& freeze, Reads& counted,
                 FrameBody& body, TrackReadouts& readouts, const Settings& frameSettings)
    : engine(engine), lanes(lanes), freeze(freeze), counted(counted), body(body),
      readouts(readouts), frameSettings(frameSettings)
{}

// The sum lane's bit in a frame's `invalidLanes`: set when a compared lane's is, since the sum
// of a sample that is not finite is not finite either.
std::uint32_t Compare::sumLaneBit(std::uint32_t laneBits) const
{
    const std::uint32_t tracks = laneBit(lanes.order().size()) - 1U;
    return comparingNow && (laneBits & tracks) != 0 ? laneBit(lanes.order().size()) : 0U;
}

// The compared track whose match to search next: a track without a match first, else the
// one with the oldest match that is due, provided kMatchSpacingSeconds of audio passed since the
// last search. A change of the tracks compared, the view or the span, or a freeze or its end,
// makes every match due, but keeps it on show until its search; so does panning a frozen view
// (`shownFrom`, where its window starts). Frozen, or with the transport stopped, no audio may
// arrive to space those searches by: they come one after another instead, and the later
// refreshes are spaced again; frozen, the audio is held, so there are none. None while a search
// runs. Notes whether matches remain to search.
std::optional<std::size_t> Compare::matchToSearch(std::uint32_t laneSet, std::size_t first,
                                                  std::size_t end, std::size_t length,
                                                  std::uint64_t now, std::uint64_t shownFrom,
                                                  double viewStart, double viewEnd)
{
    // A zoomed live free-running window draws only its visible part, so a pan of the same width
    // changes no crop or length: the view itself says where it is.
    const ChannelView channel = Lanes::laneChannel(frameSettings);
    // The sum's matches describe the part of the audio shown, so they follow the view. Aligning,
    // a match is the routing's (an effect's latency), searched over audio that does not depend on
    // the view, and stays through any zoom or pan: only the lanes, a freeze, the channel or the
    // kind of search make it due again.
    const bool aligning = differenceShown();
    const bool sameSearch = laneSet == matchLaneSet && freeze.frozen() == matchFrozen &&
                            channel == matchLaneChannel && aligning == matchAligning;
    const bool sameView = sameSearch && first == matchFirst && end == matchEnd &&
                          length == matchCount && viewStart == matchViewStart &&
                          viewEnd == matchViewEnd;
    if (channel != matchLaneChannel) {
        // Matches, alignments and gains measured on another channel are not this one's: none on
        // show until measured on it.
        matchStates.clear();
        alignments.clear();
        comparisonCache.tracks.clear();
        matchLaneChannel = channel;
    }
    // Panned and nothing else: a drag moves the view a little each frame.
    const bool panned = sameView && freeze.frozen() && shownFrom != matchShownFrom;
    panning = false;
    if (!sameView || panned) {
        if (!aligning || !sameSearch) {
            for (auto& [serial, state] : matchStates) {
                state.wait = 0;
                state.failedReads = 0;
            }
            searchAtOnce = freeze.frozen() || !engine.timeline().latest().playing;
            // A search of the audio shown before measures what is no longer shown: forgotten, it
            // is not stepped again, and the next search starts afresh.
            searchingSerial.reset();
        }
        // The gains measure the visible part either way.
        comparisonCache.valid = false;
        matchLaneSet = laneSet;
        matchFirst = first;
        matchEnd = end;
        matchCount = length;
        matchFrozen = freeze.frozen();
        matchAligning = aligning;
        matchShownFrom = shownFrom;
        matchViewStart = viewStart;
        matchViewEnd = viewEnd;
        gainJob.active = false;
        if (panned) {
            // Nothing begins until the view stays where it is for a frame: while it is dragged,
            // each search and measurement would be ended by the next frame's move.
            panning = true;
            matchesPending = true;
            return std::nullopt;
        }
    }
    const auto gone = [&](const auto& entry) {
        return std::ranges::find(lanes.order(), entry.first) == lanes.order().end();
    };
    std::erase_if(matchStates, gone);
    std::erase_if(alignments, gone);
    // One search at a time: frames go on meanwhile, as they do while matches remain to search.
    if (searchingSerial) {
        matchesPending = true;
        return std::nullopt;
    }
    const double sampleRate = engine.sampleRate();
    std::optional<std::size_t> chosen;
    std::uint64_t chosenAt = 0;
    bool missing = false;
    std::size_t candidates = 0;
    for (std::size_t lane = 0; lane < lanes.order().size(); ++lane) {
        const std::uint64_t serial = lanes.order()[lane];
        if (!comparingNow || serial == lanes.ownSerial()) {
            continue;
        }
        const auto found = matchStates.find(serial);
        if (found == matchStates.end()) {
            ++candidates;
            if (!missing) {
                chosen = lane;
                missing = true;
            }
        } else if (found->second.wait == 0 ||
                   (!freeze.frozen() && (now < found->second.analysedAt ||
                                         now - found->second.analysedAt >= found->second.wait))) {
            // Made due by a change of view, or by the audio played since its search. Frozen,
            // the audio shown is held and does not change: a match found there stays.
            ++candidates;
            if (!missing && (!chosen || found->second.analysedAt < chosenAt)) {
                chosen = lane;
                chosenAt = found->second.analysedAt;
            }
        }
    }
    const auto spacing = static_cast<std::uint64_t>(std::lround(kMatchSpacingSeconds * sampleRate));
    if (!chosen || (!missing && !searchAtOnce && now - lastMatchSearch < spacing)) {
        matchesPending = chosen.has_value();
        searchAtOnce = searchAtOnce && chosen.has_value();
        return std::nullopt;
    }
    matchesPending = candidates > 1;
    searchAtOnce = searchAtOnce && matchesPending;
    lastMatchSearch = now;
    return chosen;
}

void Compare::buildParts()
{
    rawParts.clear();
    fixedParts.clear();
    differenceParts.clear();
    if (!comparingNow) {
        return;
    }
    // Every lane is a part: Compare takes every track shown.
    for (std::size_t lane = 0; lane < lanes.order().size(); ++lane) {
        const std::uint64_t serial = lanes.order()[lane];
        SumPart fixed{.lane = lane};
        if (const auto found = matchStates.find(serial); found != matchStates.end()) {
            fixed.offset = found->second.analysis.offset;
            fixed.gain = found->second.analysis.inverted ? -1.0f : 1.0f;
        }
        rawParts.push_back({.lane = lane});
        fixedParts.push_back(fixed);
        differenceParts.push_back(serial == lanes.ownSerial() ? SumPart{.lane = lane}
                                                              : alignedPart(lane, -1.0f));
    }
}

bool Compare::differenceShown() const
{
    return frameSettings.enumValue<protocol::CompareLane>(SettingId::kCompareLane) ==
           protocol::CompareLane::kDifference;
}

const std::vector<SumPart>& Compare::shownParts(bool previewFix) const
{
    // Preview fix is the sum's: the difference is drawn as it is.
    return differenceShown() ? differenceParts : previewFix ? fixedParts : rawParts;
}

std::size_t Compare::ownPart(const std::vector<SumPart>& parts) const
{
    const auto own = std::ranges::find_if(
        parts, [&](const SumPart& part) { return lanes.order()[part.lane] == lanes.ownSerial(); });
    return static_cast<std::size_t>(own - parts.begin());
}

void Compare::followLane()
{
    const protocol::CompareLane lane =
        differenceShown() ? protocol::CompareLane::kDifference : protocol::CompareLane::kSum;
    // Align switched: the depth is measured again, the last one on show until it is.
    const bool aligned = differenceShown() && frameSettings.enumValue<protocol::Toggle>(
                                                  SettingId::kAlign) == protocol::Toggle::kOn;
    if (std::exchange(comparisonCache.aligned, aligned) != aligned) {
        comparisonCache.valid = false;
        gainJob.active = false;
    }
    if (comparisonCache.lane == lane) {
        return;
    }
    // The other lane's figures are not this one's: none until they are measured, at once.
    comparisonCache.lane = lane;
    comparisonCache.valid = false;
    comparisonCache.sumGain = std::numeric_limits<float>::quiet_NaN();
    comparisonCache.fixedGain = std::numeric_limits<float>::quiet_NaN();
    comparisonCache.nullDepth = std::numeric_limits<float>::quiet_NaN();
    gainJob.active = false;
}

void Compare::packMatches()
{
    std::vector<float>& matchValues = comparisonCache.matches;
    assignNoMatches(matchValues, lanes.order().size());
    for (std::size_t lane = 0; lane < lanes.order().size(); ++lane) {
        const std::uint64_t serial = lanes.order()[lane];
        const auto found = matchStates.find(serial);
        if (!comparingNow || found == matchStates.end()) {
            continue; // This track has none.
        }
        const PairAnalysis& match = found->second.analysis;
        float* const values = matchValues.data() + lane * protocol::kMatchValues;
        values[0] = match.measured ? static_cast<float>(match.correlation)
                                   : std::numeric_limits<float>::quiet_NaN();
        // A search made to align the tracks gives the delay to a fraction of a sample; one for
        // a fix, the whole samples a fix shifts by.
        const bool aligned = found->second.aligned;
        values[1] = !match.related ? std::numeric_limits<float>::quiet_NaN()
                    : aligned      ? static_cast<float>(match.delay)
                                   : static_cast<float>(match.offset);
        values[2] = !match.related ? 0.0f : match.inverted ? -1.0f : 1.0f;
    }
}

std::pair<std::ptrdiff_t, std::ptrdiff_t> Compare::readsOf(const SumPart& part)
{
    // A filter's point is read from the samples 1 - reach to reach around it (weightsAt).
    const auto reach = static_cast<std::ptrdiff_t>(part.taps ? part.taps->size() / 2 : 0);
    return {part.offset + (reach > 0 ? 1 - reach : 0), part.offset + reach};
}

std::pair<std::ptrdiff_t, std::ptrdiff_t> Compare::fixedReach(const std::vector<SumPart>& parts)
{
    std::ptrdiff_t earliest = 0;
    std::ptrdiff_t latest = 0;
    for (const SumPart& part : parts) {
        const auto [first, last] = readsOf(part);
        earliest = std::min(earliest, first);
        latest = std::max(latest, last);
    }
    return {earliest, latest};
}

Reach Compare::reachOf(const std::vector<SumPart>& parts)
{
    // A sample that changed at position c is read by the positions c - latest to c - earliest;
    // and where a part has no audio around the playhead moves with it, as far.
    const auto [earliest, latest] = fixedReach(parts);
    return {.before = static_cast<std::size_t>(latest),
            .after = static_cast<std::size_t>(-earliest)};
}

SumPart Compare::laneFeed(std::size_t lane) const
{
    const std::uint64_t serial = lanes.order()[lane];
    if (!comparingNow || serial == lanes.ownSerial()) {
        return {.lane = lane};
    }
    return alignedPart(lane, 1.0f);
}

void Compare::feedKey(const SumPart& feed, std::vector<std::int64_t>& key)
{
    key.clear();
    if (feed.aligned) {
        key.assign({feed.offset, gainKey(feed.gain), gainKey(feed.fraction)});
    }
}

bool Compare::sumsRefreshing() const
{
    if (sumRefresh.remaining > 0 || rawSumRefresh.remaining > 0 || fixedSumRefresh.remaining > 0 ||
        differenceRefresh.remaining > 0) {
        return true;
    }
    for (std::size_t index = 0; index < lanes.order().size(); ++index) {
        const Lane& lane = lanes.lane(lanes.order()[index]);
        const SumPart feed = laneFeed(index);
        const std::vector<std::int64_t>& drawn = lane.reducedFeed;
        const bool same = feed.aligned ? drawn.size() == 3 && drawn[0] == feed.offset &&
                                             drawn[1] == gainKey(feed.gain) &&
                                             drawn[2] == gainKey(feed.fraction)
                                       : drawn.empty();
        if (lane.feedRefresh.remaining > 0 || !same) {
            return true;
        }
    }
    return false;
}

void Compare::blankUnheld(const SumPart& part, std::size_t length, std::size_t position,
                          std::span<float> into) const
{
    const auto [first, last] = readsOf(part);
    const std::ptrdiff_t earliest = std::min<std::ptrdiff_t>(first, 0);
    const std::ptrdiff_t latest = std::max<std::ptrdiff_t>(last, 0);
    const auto size = static_cast<std::ptrdiff_t>(into.size());
    const auto at = static_cast<std::ptrdiff_t>(position);
    const auto end = static_cast<std::ptrdiff_t>(length);
    // Screen positions [from, to), as far as `into` shows them.
    const auto blank = [&](std::ptrdiff_t from, std::ptrdiff_t to) {
        const std::ptrdiff_t begin = std::clamp<std::ptrdiff_t>(from - at, 0, size);
        const std::ptrdiff_t stop = std::clamp<std::ptrdiff_t>(to - at, begin, size);
        std::fill(into.begin() + begin, into.begin() + stop, 0.0f);
    };
    blank(0, -earliest);
    blank(end - latest, end);
    if (sweep.playhead <= length) {
        // Before the playhead the sweep shows the newest pass, from it on the one before: a
        // position has the part's audio when everything it reads lies on its own side.
        const auto playhead = static_cast<std::ptrdiff_t>(sweep.playhead);
        blank(playhead - latest, playhead - earliest);
    }
}

void Compare::lineUpChanges(std::size_t laneIndex, std::size_t length, Reach reach,
                            std::size_t slack)
{
    Lane& lane = lanes.lane(lanes.order()[laneIndex]);
    Lane::Lined& lined = lane.lined;
    lined.frame = 0;
    const SumPart feed = laneFeed(laneIndex);
    if (!feed.taps) {
        return;
    }
    std::uint64_t from = length;
    std::uint64_t to = 0;
    const auto cover = [&](const std::vector<SweepImage::Range>& ranges) {
        for (const SweepImage::Range& range : ranges) {
            from = std::min(from, range.first);
            to = std::max(to, range.end);
        }
    };
    cover(lane.image.changes());
    cover(sweep.ownChanges);
    const std::size_t before = reach.before + slack;
    const auto first = static_cast<std::size_t>(from > before ? from - before : 0);
    const auto end =
        static_cast<std::size_t>(std::min<std::uint64_t>(to + reach.after + slack, length));
    if (from >= to || end - first > kLinedSamples) {
        return;
    }
    // As readSum reads it: the samples around each position, silent beyond the sweep.
    const auto [earliest, latest] = readsOf(feed);
    const std::ptrdiff_t source = static_cast<std::ptrdiff_t>(first) + earliest;
    const std::size_t reads = (end - first) + static_cast<std::size_t>(latest - earliest);
    const std::ptrdiff_t begin = std::max<std::ptrdiff_t>(0, -source);
    const std::ptrdiff_t stop = std::min<std::ptrdiff_t>(
        static_cast<std::ptrdiff_t>(reads), static_cast<std::ptrdiff_t>(length) - source);
    lined.values.assign(end - first, 0.0f);
    if (begin < stop) {
        alignScratch.assign(reads, 0.0f);
        const std::span<float> read =
            std::span(alignScratch)
                .subspan(static_cast<std::size_t>(begin), static_cast<std::size_t>(stop - begin));
        counted.work.samplesSummed += read.size();
        readLaneImage(laneIndex, length, static_cast<std::uint64_t>(source + begin), read);
        addFiltered(*feed.taps, alignScratch.data(), 1.0f, lined.values);
    }
    lined.offset = feed.offset;
    lined.fraction = feed.fraction;
    lined.length = length;
    lined.first = first;
    lined.frame = sweep.number;
}

Positions Compare::addAlignedPart(const LaneSource& lane, std::uint64_t laneStart,
                                  const SumPart& part, std::int64_t position, std::span<float> into)
{
    if (lane.none) {
        return {};
    }
    const auto [first, last] = readsOf(part);
    const auto size = static_cast<std::int64_t>(into.size());
    // The sample position i reads first, in the lane's own indices, and how many it reads.
    const std::int64_t base = static_cast<std::int64_t>(laneStart) + position + first;
    const std::int64_t reads = last - first;
    const auto oldest = static_cast<std::int64_t>(lane.source->beginIndex());
    const auto newest = static_cast<std::int64_t>(lane.source->endIndex());
    const std::int64_t begin = std::clamp<std::int64_t>(oldest - base, 0, size);
    const std::int64_t stop = std::clamp<std::int64_t>(newest - reads - base, begin, size);
    if (begin >= stop) {
        return {};
    }
    const auto count = static_cast<std::size_t>(stop - begin);
    alignScratch.resize(count + static_cast<std::size_t>(reads));
    readScratch.resize(std::max(readScratch.size(), alignScratch.size()));
    counted.work.samplesSummed += alignScratch.size();
    // All of it or none: a capture that moved on over it during the copy has it no more.
    if (!counted.readSamples(*lane.source, lane.channels, Lanes::laneChannel(frameSettings),
                             static_cast<std::uint64_t>(base + begin), alignScratch, readScratch)) {
        return {};
    }
    const std::span<float> held = into.subspan(static_cast<std::size_t>(begin), count);
    if (part.taps) {
        addFiltered(*part.taps, alignScratch.data(), part.gain, held);
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            held[i] += part.gain * alignScratch[i];
        }
    }
    return {.first = static_cast<std::size_t>(begin), .end = static_cast<std::size_t>(stop)};
}

// Starts the search for lane `lane`'s match, over the audio read into matchOwn and matchTrack:
// within `reach` samples either way, aligning (the difference's kind) or for a fix. Dated `now`,
// the capture end.
void Compare::beginSearch(std::size_t lane, std::size_t reach, std::size_t block, bool aligning,
                          std::uint64_t now)
{
    ++counted.work.matchSearches;
    matchSearch.start(matchOwn, matchTrack, reach, block, aligning);
    searchAligning = aligning;
    searchingSerial = lanes.order()[lane];
    searchStartedAt = now;
}

// The search's step of this frame: taken once, here or already between frames (stepSpreadWork).
// True when it ended.
bool Compare::searchStepped(double liveRate)
{
    return spreadStepped ? std::exchange(searchEnded, false) : continueMatchSearch(liveRate);
}

// Adds each of `parts` to a sum's key: its track, shift, gain and fraction.
void Compare::appendPartsKey(const std::vector<SumPart>& parts,
                             std::vector<std::int64_t>& key) const
{
    for (const SumPart& part : parts) {
        key.insert(key.end(), {static_cast<std::int64_t>(lanes.order()[part.lane]), part.offset,
                               gainKey(part.gain), gainKey(part.fraction)});
    }
}

// What a Compare frame carries after its lanes: each track's match, and in the header the gains,
// the null depth and which lane they are of.
void Compare::appendTrailer(FrameHeaderValues& header)
{
    body.data.insert(body.data.end(), comparisonCache.matches.begin(),
                     comparisonCache.matches.end());
    header.flags = static_cast<std::uint8_t>(header.flags | flag(FrameFlag::kCompared));
    header.sumGain = comparisonCache.sumGain;
    header.fixedGain = comparisonCache.fixedGain;
    header.compareLane = comparisonCache.lane;
    header.nullDepth = comparisonCache.nullDepth;
}

bool Compare::continueMatchSearch(double liveRate)
{
    if (!searchingSerial) {
        return false;
    }
    const std::uint64_t before = matchSearch.work();
    const bool ended = matchSearch.step(kMatchSearchWork);
    counted.work.searchWork += matchSearch.work() - before;
    if (!ended) {
        matchesPending = true; // Frames go on until it ends, frozen too.
        return false;
    }
    matchStates.insert_or_assign(*searchingSerial,
                                 MatchState{.analysis = matchSearch.result(),
                                            .aligned = searchAligning,
                                            .analysedAt = searchStartedAt,
                                            .wait = static_cast<std::uint64_t>(
                                                std::lround(kMatchRefreshSeconds * liveRate))});
    if (searchAligning) {
        adoptAlignment(*searchingSerial, matchSearch.result());
    }
    searchingSerial.reset();
    return true;
}

// The alignment a search found for the track `serial`, taken into use unless it is the one in
// use within rounding (a ten-thousandth of a sample, and the same polarity), so that nothing
// drawn from it is redone while the routing holds. None for a track not related.
void Compare::adoptAlignment(std::uint64_t serial, const PairAnalysis& match)
{
    if (!match.related) {
        alignments.erase(serial);
        return;
    }
    const double whole = std::floor(match.delay);
    Alignment next{.offset = static_cast<std::ptrdiff_t>(whole),
                   .fraction = static_cast<float>(match.delay - whole),
                   .flipped = match.inverted};
    if (const auto found = alignments.find(serial); found != alignments.end()) {
        const Alignment& inUse = found->second;
        const double moved =
            std::abs(static_cast<double>(inUse.offset) + inUse.fraction - match.delay);
        if (moved <= 1e-4 && inUse.flipped == next.flipped) {
            return;
        }
    }
    if (next.fraction > 0.0f) {
        auto taps = std::make_shared<std::vector<float>>();
        alignFilter.weightsAt(next.fraction, *taps);
        next.taps = std::move(taps);
    }
    alignments.insert_or_assign(serial, std::move(next));
}

SumPart Compare::alignedPart(std::size_t lane, float sign) const
{
    SumPart part{.lane = lane, .gain = sign};
    const bool on = differenceShown() && frameSettings.enumValue<protocol::Toggle>(
                                             SettingId::kAlign) == protocol::Toggle::kOn;
    if (const auto found = alignments.find(lanes.order()[lane]); on && found != alignments.end()) {
        const Alignment& alignment = found->second;
        part.offset = alignment.offset;
        part.fraction = alignment.fraction;
        part.taps = alignment.taps;
        // The delay and a flip are taken out, which change nothing of the track's own sound; its
        // level is not: a change of level is part of what the effect did.
        part.gain = alignment.flipped ? -sign : sign;
        part.aligned = true;
    }
    return part;
}

void Compare::readLaneImage(std::size_t index, std::size_t length, std::uint64_t from,
                            std::span<float> into)
{
    const Lane& lane = lanes.lane(lanes.order()[index]);
    // Another track's image holds the lane channel alone; this track's, its captured channels.
    laneScratch.resize(std::max(laneScratch.size(), into.size()));
    if (lane.image.length() != length ||
        !counted.readSamples(lane.image, imageChannels(lane.image, lane.engine->inputChannels()),
                             Lanes::laneView(lane, Lanes::laneChannel(frameSettings)), from, into,
                             laneScratch)) {
        std::ranges::fill(into, 0.0f);
    }
}

void Compare::readSum(const std::vector<SumPart>& parts, std::size_t length, std::size_t position,
                      std::span<float> into)
{
    std::ranges::fill(into, 0.0f);
    for (const SumPart& part : parts) {
        // Positions position + i show this track's sample at position + i + offset; through a
        // filter, the wave a fraction of a sample after it, read from the samples around it,
        // silent beyond the sweep.
        if (part.taps) {
            // The stretch this frame's new audio reaches is filtered once a frame (Lane::Lined).
            const Lane::Lined& lined = lanes.lane(lanes.order()[part.lane]).lined;
            if (lined.frame == sweep.number && lined.offset == part.offset &&
                lined.fraction == part.fraction && lined.length == length &&
                position >= lined.first &&
                position + into.size() <= lined.first + lined.values.size()) {
                const float* const values = lined.values.data() + (position - lined.first);
                for (std::size_t i = 0; i < into.size(); ++i) {
                    into[i] += part.gain * values[i];
                }
                continue;
            }
        }
        const auto [first, last] = readsOf(part);
        const std::ptrdiff_t source = static_cast<std::ptrdiff_t>(position) + first;
        const std::size_t reads = into.size() + static_cast<std::size_t>(last - first);
        const std::ptrdiff_t begin = std::max<std::ptrdiff_t>(0, -source);
        const std::ptrdiff_t stop = std::min<std::ptrdiff_t>(
            static_cast<std::ptrdiff_t>(reads), static_cast<std::ptrdiff_t>(length) - source);
        if (begin >= stop) {
            continue;
        }
        const std::span<float> read = [&] {
            if (!part.taps) {
                sumScratch.resize(static_cast<std::size_t>(stop - begin));
                return std::span(sumScratch);
            }
            alignScratch.assign(reads, 0.0f);
            return std::span(alignScratch)
                .subspan(static_cast<std::size_t>(begin), static_cast<std::size_t>(stop - begin));
        }();
        counted.work.samplesSummed += read.size();
        readLaneImage(part.lane, length, static_cast<std::uint64_t>(source + begin), read);
        if (part.taps) {
            addFiltered(*part.taps, alignScratch.data(), part.gain, into);
            continue;
        }
        for (std::ptrdiff_t i = begin; i < stop; ++i) {
            into[static_cast<std::size_t>(i)] +=
                part.gain * sumScratch[static_cast<std::size_t>(i - begin)];
        }
    }
    // Where an aligned part has no audio of the moments shown, nothing is: not the other parts
    // alone, which would read as a large difference.
    for (const SumPart& part : parts) {
        if (part.aligned) {
            blankUnheld(part, length, position, into);
        }
    }
}

// A compared part's neighbours past a window's or a sweep's ends are read the way its samples are
// read, and are NaN wherever that read holds nothing, so the wave beside them is straight there
// rather than bending towards audio the part does not show (AD-32). As recorded: the capture or
// hold in a window (fillBlock, renderCompare's addSumMargin), round the wrap in a sweep (here).
// Lined up by Align in a window: through its alignment, as far as held (addAlignedPart, then
// markUnheldMargins and addSumMargin's lined-up branch). Lined up or shifted in a sweep, or shifted
// by Fix preview in a window: silent off the sweep or window, so none (here, and addSumMargin).
void Compare::readSumBlock(const std::vector<SumPart>& parts, std::size_t length,
                           std::int64_t position, std::span<float> into)
{
    const auto size = static_cast<std::int64_t>(into.size());
    const std::int64_t inFirst = std::clamp<std::int64_t>(-position, 0, size);
    const std::int64_t inEnd =
        std::clamp<std::int64_t>(static_cast<std::int64_t>(length) - position, inFirst, size);
    if (inFirst < inEnd) {
        readSum(parts, length, static_cast<std::size_t>(position + inFirst),
                into.subspan(static_cast<std::size_t>(inFirst),
                             static_cast<std::size_t>(inEnd - inFirst)));
    }
    // Past the sweep's ends: each part round the wrap, or none.
    const auto pastEnds = [&](std::int64_t from, std::span<float> margin) {
        if (margin.empty()) {
            return;
        }
        std::ranges::fill(margin, 0.0f);
        for (const SumPart& part : parts) {
            const Lane& lane = lanes.lane(lanes.order()[part.lane]);
            // Lined up, or shifted by Fix preview (silent where the shift reads off the sweep), or
            // not on this length: no neighbours past the sweep's ends.
            if (part.aligned || part.offset != 0 || lane.image.length() != length) {
                std::ranges::fill(margin, std::numeric_limits<float>::quiet_NaN());
                return;
            }
            marginSamples.resize(margin.size());
            marginScratch.resize(std::max(marginScratch.size(), margin.size()));
            const int channels = imageChannels(lane.image, lane.engine->inputChannels());
            // Within an image of this length, on one of its channels: the read cannot fail.
            (void)readWrapped(
                [&](std::uint64_t first, std::span<float> destination) {
                    return counted.readSamples(
                        lane.image, channels,
                        Lanes::laneView(lane, Lanes::laneChannel(frameSettings)), first,
                        destination, marginScratch);
                },
                length, from, marginSamples);
            for (std::size_t i = 0; i < margin.size(); ++i) {
                margin[i] += part.gain * marginSamples[i];
            }
        }
    };
    pastEnds(position, into.first(static_cast<std::size_t>(inFirst)));
    pastEnds(position + inEnd, into.subspan(static_cast<std::size_t>(inEnd)));
}

bool Compare::updateSumStats(BlockStats& stats, SumRefresh& refresh,
                             const std::vector<std::int64_t>& key, Kept& kept,
                             const std::vector<SumPart>& parts, Reach reach, std::size_t length,
                             std::size_t block, std::size_t shares)
{
    const auto read = [&](std::size_t from, std::span<float> into) {
        readSum(parts, length, from, into);
        return true;
    };
    if (!stats.fits(length, block)) {
        stats.reset(length, block);
        stats.update(0, length, read);
        (void)kept.follows(key, sweep.number);
        refresh = {};
        return true;
    }
    if (!kept.follows(key, sweep.number)) {
        // Other parts, or frames that left these levels out: every block again, over the next
        // frames; meanwhile the blocks not redone yet still hold the levels they had. This
        // frame's changes are among them, and are not summed now: a track just shown changes its
        // whole sweep at once, which would be the whole of every part in one frame.
        refresh.remaining = length;
    } else {
        for (const SweepImage::Range& range : sweep.changes) {
            const auto from = static_cast<std::size_t>(
                range.first > reach.before ? range.first - reach.before : 0);
            const auto to =
                static_cast<std::size_t>(std::min<std::uint64_t>(range.end + reach.after, length));
            if (from < to) {
                stats.update(from, to, read);
            }
        }
    }
    const bool refreshing = refresh.remaining > 0;
    continueRefresh(refresh, length, refreshStep(weightOf(parts), shares),
                    [&](std::size_t from, std::size_t to) { stats.update(from, to, read); });
    return refreshing;
}

void Compare::collectEnergies(std::span<const Positions> ranges, std::size_t length,
                              std::size_t block, const std::vector<SumPart>& parts,
                              const BlockStats& sumStats, std::vector<std::vector<double>>& tracks,
                              std::vector<std::span<const double>>& spans,
                              std::vector<double>& sums)
{
    tracks.resize(parts.size());
    for (std::vector<double>& energies : tracks) {
        energies.clear();
    }
    sums.clear();
    const bool summed = sumStats.fits(length, block);
    // Positions [from, to) measured from their samples. A position where the sum is not finite,
    // as it is wherever a compared track's sample is not (a broken signal upstream), is left out
    // of the sum and of every part alike, as in Trigger or Free.
    const auto measureExactly = [&](Positions positions) {
        const std::size_t size = positions.end - positions.first;
        pieceSumScratch.resize(size);
        readSum(parts, length, positions.first, pieceSumScratch);
        double sum = 0.0;
        for (const float value : pieceSumScratch) {
            if (std::isfinite(value)) {
                sum += static_cast<double>(value) * value;
            }
        }
        sums.push_back(sum);
        for (std::size_t part = 0; part < parts.size(); ++part) {
            pieceScratch.resize(size);
            onePart.assign(1, parts[part]);
            readSum(onePart, length, positions.first, pieceScratch);
            double energy = 0.0;
            for (std::size_t i = 0; i < size; ++i) {
                if (std::isfinite(pieceSumScratch[i])) {
                    energy += static_cast<double>(pieceScratch[i]) * pieceScratch[i];
                }
            }
            tracks[part].push_back(energy);
        }
    };
    for (const Positions range : ranges) {
        if (range.first >= range.end) {
            continue;
        }
        const std::size_t firstBlock = (range.first + block - 1) / block;
        const std::size_t endBlock = range.end / block;
        const bool wholeBlocks = endBlock > firstBlock;
        if (!wholeBlocks) {
            measureExactly(range);
            continue;
        }
        // The pieces of blocks at the edges of the range, measured from their samples; whole
        // blocks from the levels kept per block, unless a sample in them is not finite.
        if (range.first < firstBlock * block) {
            measureExactly({.first = range.first, .end = firstBlock * block});
        }
        for (std::size_t index = firstBlock; index < endBlock; ++index) {
            if (summed && sumStats.blocks()[index].invalid > 0) {
                measureExactly({.first = index * block, .end = (index + 1) * block});
                continue;
            }
            sums.push_back(summed ? sumStats.blocks()[index].sumSquares : 0.0);
            for (std::size_t part = 0; part < parts.size(); ++part) {
                // A part as recorded has the lane's own levels; one the fix or Align shifts,
                // its levels as shifted.
                const Lane& lane = lanes.lane(lanes.order()[parts[part].lane]);
                const BlockStats& stats = changesLevels(parts[part]) ? lane.fixedStats : lane.stats;
                tracks[part].push_back(stats.fits(length, block) ? stats.blocks()[index].sumSquares
                                                                 : 0.0);
            }
        }
        if (endBlock * block < range.end) {
            measureExactly({.first = endBlock * block, .end = range.end});
        }
    }
    spans.clear();
    for (const std::vector<double>& energies : tracks) {
        spans.emplace_back(energies);
    }
}

// The Compare part of a tempo-synced frame whose track lanes are already in `body.data`: the sum
// of the compared tracks as one more lane, then each track's match. Like the track lanes, the sum
// lane keeps its columns, and only those where compared tracks changed (moved by the largest
// correction while the fix is previewed) are summed again; all of them when a correction
// changes, spread over frames (see kSumRefreshSamples). The sums' levels per block are kept the
// same way, so the summing gains, measured with the matches or at most every 100 ms of audio,
// cost a pass over blocks. Matches are searched only when due (see kMatchRefreshSeconds).
void Compare::appendComparison(FrameHeaderValues& header, const Crop& crop, std::uint64_t count,
                               std::size_t columns, bool previewFix, std::size_t playhead,
                               double sampleRate)
{
    // The visible part, in sweep positions, which the matches and gains measure; the sum lane is
    // drawn over the crop, its neighbours for reconstruction included, read round the sweep's wrap
    // from blockStart(crop) (drawFirst and drawEnd are the crop's own indices).
    const std::size_t first = crop.first + crop.lead - crop.offset;
    const std::size_t end = crop.end - crop.trail - crop.offset;
    const std::size_t drawFirst = crop.first;
    const std::size_t drawEnd = crop.end;
    // Waits are measured in the capture's new audio, at its rate now.
    const double liveRate = engine.sampleRate();
    // The lane on show decides the search: the sum's, for a fix within its reach, or the
    // difference's, which lines the tracks up over Align's.
    const bool difference = differenceShown();
    const auto maxOffset =
        static_cast<std::size_t>(std::lround(protocol::kMatchReachSeconds * sampleRate));
    const auto alignOffset =
        static_cast<std::size_t>(std::lround(protocol::kAlignReachSeconds * sampleRate));
    const std::size_t block = statsBlock(sampleRate);
    const std::uint64_t now = engine.captureRing().endIndex();
    const auto length = static_cast<std::size_t>(count);
    const auto ownIndex = static_cast<std::size_t>(
        std::ranges::find(lanes.order(), lanes.ownSerial()) - lanes.order().begin());

    // The match search: one track at a time, over the audio just before the playhead, continuing
    // at the right edge into the end of the previous pass when the playhead is near the left one
    // (the sweep's positions there are the moments just before), or over the newest part visible
    // when the playhead is elsewhere. Aligning, before the playhead whether it is shown or not:
    // the delay is the routing's, whatever the view is zoomed to.
    const std::size_t windowSamples =
        std::min(static_cast<std::size_t>(std::lround(kMatchWindowSeconds * sampleRate)), length);
    const bool playheadShown =
        (playhead > first && playhead < end) || (difference && playhead <= length);
    const std::size_t searchEnd = playheadShown ? playhead : end;
    const std::size_t searchCount =
        playheadShown ? windowSamples : std::min(windowSamples, end - first);
    // Positions [searchEnd - searchCount, searchEnd), the part before 0 from the right edge.
    const auto readSearch = [&](std::size_t index, std::span<float> into) {
        counted.work.samplesSearched += into.size();
        const std::size_t wrapped = searchCount > searchEnd ? searchCount - searchEnd : 0;
        readLaneImage(index, length, length - wrapped, into.first(wrapped));
        readLaneImage(index, length, searchEnd + wrapped - searchCount, into.subspan(wrapped));
    };
    if (const auto lane = matchToSearch(header.laneSet, first, end, length, now, 0, 0.0, 1.0)) {
        matchOwn.resize(searchCount);
        matchTrack.resize(searchCount);
        readSearch(ownIndex, matchOwn);
        readSearch(*lane, matchTrack);
        beginSearch(*lane, difference ? alignOffset : maxOffset, block, difference, now);
    }
    const bool searched = searchStepped(liveRate);

    buildParts();
    followLane();
    // The lane on show decides which sums are kept too: the sum's as recorded and as fixed, with
    // each shifted track's levels, or the difference's, with each aligned track's. The others are
    // left as they are, and redone when their lane comes back (Kept).
    // What the incremental sums were built from: a change of tracks, shifts or signs starts them
    // afresh.
    rawSumKey.assign({static_cast<std::int64_t>(length)});
    fixedSumKey.assign({static_cast<std::int64_t>(length)});
    differenceKey.assign({static_cast<std::int64_t>(length)});
    for (const SumPart& part : differenceParts) {
        differenceKey.insert(differenceKey.end(),
                             {static_cast<std::int64_t>(lanes.order()[part.lane]), part.offset,
                              gainKey(part.gain), gainKey(part.fraction)});
    }
    for (const SumPart& fixed : fixedParts) {
        const auto serial = static_cast<std::int64_t>(lanes.order()[fixed.lane]);
        rawSumKey.push_back(serial);
        fixedSumKey.insert(fixedSumKey.end(), {serial, fixed.offset, gainKey(fixed.gain)});
    }
    // Each track the fix shifts: its levels per block as shifted, which the fixed gain weighs the
    // fixed sum against; in the difference, each track Align shifts, which the null
    // depth's blocks are chosen by. A track summed as recorded (or no longer compared) keeps none
    // pending, and measures them all again once it is not: starting from its levels as recorded
    // and redone over the next frames, as when its match moves.
    const std::vector<SumPart>& shiftedParts = difference ? differenceParts : fixedParts;
    const auto shiftedPart = [&](std::uint64_t serial) {
        const auto part = std::ranges::find_if(shiftedParts, [&](const SumPart& candidate) {
            return lanes.order()[candidate.lane] == serial;
        });
        return part == shiftedParts.end() || !changesLevels(*part) ? nullptr : &*part;
    };
    for (const std::uint64_t serial : lanes.order()) {
        Lane& lane = lanes.lane(serial);
        if (const SumPart* const part = shiftedPart(serial)) {
            // An aligned part is empty where it has no audio, which one the fix shifts is not.
            lane.fixedKey.assign({static_cast<std::int64_t>(length), part->offset,
                                  gainKey(part->fraction), part->aligned ? 1 : 0});
            if (!lane.fixedStats.fits(length, block) && lane.stats.fits(length, block)) {
                lane.fixedStats = lane.stats;
            }
        } else {
            lane.fixedRefresh = {};
            lane.fixedKey.clear();
            lane.fixedKept = {};
        }
    }

    // The sum lane, with its parts as previewed. Its geometry: the span and visible part, and the
    // columns; its key: each part as summed.
    const std::vector<SumPart>& parts = shownParts(previewFix);
    sumGeometry.assign({static_cast<std::int64_t>(length), static_cast<std::int64_t>(drawFirst),
                        static_cast<std::int64_t>(drawEnd), static_cast<std::int64_t>(columns)});
    sumKey.clear();
    appendPartsKey(parts, sumKey);
    const std::size_t visibleCount = drawEnd - drawFirst;
    const bool sumRebuilt = sumGeometry != lastSumGeometry ||
                            !sumReduction.fits(visibleCount, columns, crop.lead, crop.trail);

    // The recomputations under way this frame, which share its kSumRefreshSamples, so that many
    // at once (every match moved) take no longer per frame than one.
    const auto pending = [&](const BlockStats& stats, const SumRefresh& refresh,
                             const std::vector<std::int64_t>& key, const Kept& kept) {
        return stats.fits(length, block) &&
                       (refresh.remaining > 0 || !kept.holds(key, sweep.number))
                   ? 1U
                   : 0U;
    };
    std::size_t shares =
        difference ? pending(differenceStats, differenceRefresh, differenceKey, differenceKept)
                   : pending(rawSumStats, rawSumRefresh, rawSumKey, rawSumKept) +
                         pending(fixedSumStats, fixedSumRefresh, fixedSumKey, fixedSumKept);
    for (const std::uint64_t serial : lanes.order()) {
        const Lane& lane = lanes.lane(serial);
        if (!lane.fixedKey.empty()) {
            shares += pending(lane.fixedStats, lane.fixedRefresh, lane.fixedKey, lane.fixedKept);
        }
    }
    if (!sumRebuilt && (sumRefresh.remaining > 0 || !sumKept.holds(sumKey, sweep.number))) {
        ++shares;
    }
    // The aligned lanes being drawn again share the budget too (produceLanes).
    sweep.sumShares = shares;
    shares += sweep.feedShares;

    // Measured again beyond this frame's changes: the gains follow, so they settle as the
    // recomputation ends.
    // What a change of a compared track's audio reaches in a fixed sum: the fix's reach either
    // way; in the difference, as far as its parts are shifted and their filters read.
    const Reach fixReach{.before = maxOffset, .after = maxOffset};
    const bool differenceMeasured =
        difference &&
        updateSumStats(differenceStats, differenceRefresh, differenceKey, differenceKept,
                       differenceParts, reachOf(differenceParts), length, block, shares);
    const bool rawMeasured =
        !difference && updateSumStats(rawSumStats, rawSumRefresh, rawSumKey, rawSumKept, rawParts,
                                      {}, length, block, shares);
    bool fixedMeasured =
        !difference && updateSumStats(fixedSumStats, fixedSumRefresh, fixedSumKey, fixedSumKept,
                                      fixedParts, fixReach, length, block, shares);
    for (const std::uint64_t serial : lanes.order()) {
        Lane& lane = lanes.lane(serial);
        if (lane.fixedKey.empty()) {
            continue;
        }
        onePart.assign(1, *shiftedPart(serial));
        fixedMeasured =
            updateSumStats(lane.fixedStats, lane.fixedRefresh, lane.fixedKey, lane.fixedKept,
                           onePart, difference ? reachOf(onePart) : fixReach, length, block,
                           shares) ||
            fixedMeasured;
    }

    // The matches' values and the gains, when due.
    const auto gainInterval =
        static_cast<std::uint64_t>(protocol::kReadoutIntervalSeconds * liveRate);
    if (searched || rawMeasured || fixedMeasured || differenceMeasured || !comparisonCache.valid ||
        gainsDueByTime(now, gainInterval)) {
        packMatches();
        // The sum as recorded over the visible part; the fix, and the difference of aligned
        // tracks, where every shifted track has samples of the same moments as the others: not
        // past the sweep's edges, nor where a shift reaches across the playhead, beyond which the
        // sweep holds the previous pass.
        const auto [earliest, latest] = fixedReach(shiftedParts);
        const auto [fixedFirst, fixedEnd] = fixedPart(first, end, length, earliest, latest);
        std::array<Positions, 2> fixedRanges{Positions{.first = fixedFirst, .end = fixedEnd},
                                             Positions{.first = fixedEnd, .end = fixedEnd}};
        if (playhead <= length) {
            // Positions p whose shifted reads p + offset lie on the other side of the playhead.
            const auto seamFirst = static_cast<std::size_t>(
                std::max<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(playhead) - latest, 0));
            const std::size_t seamEnd =
                std::min(length, playhead + static_cast<std::size_t>(-earliest));
            fixedRanges[0].end = std::clamp(seamFirst, fixedFirst, fixedEnd);
            fixedRanges[1].first = std::clamp(seamEnd, fixedFirst, fixedEnd);
        }
        const std::array<Positions, 1> visible{Positions{.first = first, .end = end}};
        if (difference) {
            // How deep the difference nulls against this track, over the visible part (as far as
            // the aligned tracks have their audio); the sum's gains are not measured while it is
            // not shown.
            const bool shifted = earliest != 0 || latest != 0;
            collectEnergies(shifted ? std::span<const Positions>(fixedRanges)
                                    : std::span<const Positions>(visible),
                            length, block, differenceParts, differenceStats, trackEnergies,
                            energySpans, sumEnergies);
            comparisonCache.nullDepth = static_cast<float>(
                nullDepthOfBlocks(energySpans, sumEnergies, block, ownPart(differenceParts)));
        } else {
            collectEnergies(visible, length, block, rawParts, rawSumStats, trackEnergies,
                            energySpans, sumEnergies);
            collectEnergies(fixedRanges, length, block, fixedParts, fixedSumStats,
                            fixedTrackEnergies, fixedEnergySpans, fixedSumEnergies);
            comparisonCache.sumGain =
                static_cast<float>(overlapGainOfBlocks(energySpans, sumEnergies, block));
            comparisonCache.fixedGain =
                static_cast<float>(overlapGainOfBlocks(fixedEnergySpans, fixedSumEnergies, block));
        }
        comparisonCache.at = now;
        comparisonCache.valid = true;
    }

    // The sum lane's columns.
    const auto readVisibleSum = [&](std::size_t from, std::span<float> into) {
        counted.work.samplesReduced += into.size();
        readSumBlock(parts, length, blockStart(crop) + static_cast<std::int64_t>(from), into);
        return true;
    };
    // The playhead joins the newest pass to the previous one, and each lane's image its own: the
    // sum holds every join, with no wave across any of them. (With Fix preview, a shifted part's
    // join lies its shift away, not marked: DESIGN.md, AD-32.)
    sumSeamList.clear();
    addSeam(static_cast<std::int64_t>(playhead), crop, length, sumSeamList);
    for (const std::uint64_t serial : lanes.order()) {
        addJoins(lanes.lane(serial).image, crop, sumSeamList);
    }
    if (sumRebuilt) {
        sumReduction.reset(visibleCount, columns, false, crop.lead, crop.trail);
        sumReduction.update(0, visibleCount, readVisibleSum, sumSeamList);
        lastSumGeometry = sumGeometry;
        (void)sumKept.follows(sumKey, sweep.number);
        sumRefresh = {};
    } else {
        const Reach reach = difference ? reachOf(parts) : previewFix ? fixReach : Reach{};
        if (!sumKept.follows(sumKey, sweep.number)) {
            // Other parts, or frames that left the sum out: every column again, over the next
            // frames, from left to right; this frame's changes with them (updateSumStats).
            sumRefresh.remaining = visibleCount;
            sumRefresh.cursor = 0;
        } else {
            for (const SweepImage::Range& range : sweep.changes) {
                forEachInBlock(static_cast<std::int64_t>(range.first) -
                                   static_cast<std::int64_t>(reach.before),
                               static_cast<std::int64_t>(range.end + reach.after), crop,
                               visibleCount, length, [&](std::size_t from, std::size_t to) {
                                   sumReduction.update(from, to, readVisibleSum, sumSeamList);
                               });
            }
        }
        continueRefresh(sumRefresh, visibleCount, refreshStep(weightOf(parts), shares),
                        [&](std::size_t from, std::size_t to) {
                            sumReduction.update(from, to, readVisibleSum, sumSeamList);
                        });
    }
    body.data.insert(body.data.end(), sumReduction.values().begin(), sumReduction.values().end());
    header.laneCount = static_cast<std::uint8_t>(lanes.order().size() + 1);
    appendTrailer(header);
}

template <typename Read>
bool Compare::addPartFrom(const Read& read, const SumPart& part, std::size_t position,
                          std::uint64_t count, std::span<float> into)
{
    const std::ptrdiff_t source = static_cast<std::ptrdiff_t>(position) + part.offset;
    const std::ptrdiff_t begin = std::max<std::ptrdiff_t>(0, -source);
    const std::ptrdiff_t stop = std::min<std::ptrdiff_t>(
        static_cast<std::ptrdiff_t>(into.size()), static_cast<std::ptrdiff_t>(count) - source);
    if (begin >= stop) {
        return true;
    }
    sumScratch.resize(static_cast<std::size_t>(stop - begin));
    counted.work.samplesSummed += sumScratch.size();
    const std::ptrdiff_t from = source + begin;
    const bool held = read(part.lane, static_cast<std::uint64_t>(from), sumScratch);
    for (std::ptrdiff_t i = begin; i < stop; ++i) {
        into[static_cast<std::size_t>(i)] +=
            part.gain * sumScratch[static_cast<std::size_t>(i - begin)];
    }
    return held;
}

bool Compare::gainsDueByTime(std::uint64_t now, std::uint64_t interval) const
{
    // Frozen, the audio shown is held and does not change: gains measured there stay until the
    // view or the matches change.
    return !freeze.frozen() && (now < comparisonCache.at || now - comparisonCache.at >= interval);
}

bool Compare::gainAudioReplaced() const
{
    // Resumed after the frames stopped for a while (a hidden page asks for none): a track's
    // capture may have moved past audio the gains need since they began.
    for (std::size_t index = 0; index < lanes.order().size(); ++index) {
        if (laneSources[index].source->beginIndex() > gainJob.needFrom[index]) {
            return true;
        }
    }
    return false;
}

bool Compare::stepGainJob()
{
    if (gainAudioReplaced()) {
        gainJob.active = false; // Measured again once due, rather than from silence.
        return false;
    }
    // Lane `index`'s lane channel where the window was when the gains began.
    const auto readJobWindow = [&](std::size_t index, std::uint64_t from, std::span<float> into) {
        readScratch.resize(std::max(readScratch.size(), into.size()));
        return counted.readSamplesHeld(*laneSources[index].source, laneSources[index].channels,
                                       Lanes::laneChannel(frameSettings),
                                       gainJob.laneStarts[index] + from, into, readScratch);
    };
    laneSamples.resize(lanes.order().size());
    fixedLanes.resize(lanes.order().size());
    // Reads the parts, each lane as recorded and as the fix shifts it, then measures the sum as
    // recorded, then fixed: as much as the frame's budget allows, so a short view is done at once,
    // as it was before it could be spread.
    std::size_t budget = kGainReadWork;
    while (gainJob.active && budget > 0) {
        if (gainJob.next < gainJob.raw.size()) {
            const std::size_t part = gainJob.next++;
            const std::size_t lane = gainJob.raw[part].lane;
            std::vector<float>& samples = laneSamples[lane];
            samples.resize(gainJob.visibleCount);
            readJobWindow(lane, gainJob.first, samples);
            std::vector<float>& fixed = fixedLanes[lane];
            if (gainJob.raw[part].aligned) {
                // Lined up by Align: read as the difference draws it, and measured only where
                // every such part has its audio.
                std::ranges::fill(samples, 0.0f);
                const LaneSource source{.source = laneSources[lane].source,
                                        .start = gainJob.laneStarts[lane],
                                        .channels = laneSources[lane].channels,
                                        .none = laneSources[lane].none};
                const Positions has =
                    addAlignedPart(source, source.start, gainJob.raw[part],
                                   static_cast<std::int64_t>(gainJob.first), samples);
                gainJob.held.first = std::max(gainJob.held.first, has.first);
                gainJob.held.end =
                    std::max(gainJob.held.first, std::min(gainJob.held.end, has.end));
                fixed.clear();
                budget -= std::min(budget, 3 * samples.size());
            } else if (gainJob.difference) {
                // The part as the difference has it (another track negated); nothing as fixed.
                const float gain = gainJob.raw[part].gain;
                for (float& sample : samples) {
                    sample *= gain;
                }
                fixed.clear();
            } else {
                fixed.assign(gainJob.fixedEnd - gainJob.fixedFirst, 0.0f);
                addPartFrom(readJobWindow, gainJob.fixed[part], gainJob.fixedFirst, gainJob.count,
                            fixed);
            }
            budget -= std::min(budget, samples.size() + fixed.size());
            continue;
        }
        if (!gainJob.measuring) {
            std::vector<std::span<const float>>& tracks =
                gainJob.measured == 0 ? rawTracks : fixedTracks;
            tracks.clear();
            for (const SumPart& part : gainJob.raw) {
                if (gainJob.difference) {
                    std::vector<float>& samples = laneSamples[part.lane];
                    std::ranges::fill(std::span(samples).first(gainJob.held.first), 0.0f);
                    std::ranges::fill(std::span(samples).subspan(gainJob.held.end), 0.0f);
                }
                tracks.emplace_back(gainJob.measured == 0 ? laneSamples[part.lane]
                                                          : fixedLanes[part.lane]);
            }
            gainJob.measure.start(tracks, gainJob.block);
            gainJob.measuring = true;
        }
        const std::uint64_t before = gainJob.measure.work();
        const bool ended = gainJob.measure.step(budget);
        const std::uint64_t passed = gainJob.measure.work() - before;
        counted.work.gainWork += passed;
        budget -= static_cast<std::size_t>(std::min<std::uint64_t>(budget, passed));
        if (!ended) {
            continue;
        }
        gainJob.measuring = false;
        const auto gain = static_cast<float>(gainJob.measure.result());
        if (gainJob.measured == 0 && !gainJob.difference) {
            gainJob.sumGain = gain;
            gainJob.measured = 1;
        } else {
            // The difference: its depth against this track, and no gains; the sum: its gains as
            // recorded and as fixed, and no depth.
            const float none = std::numeric_limits<float>::quiet_NaN();
            comparisonCache.sumGain = gainJob.difference ? none : gainJob.sumGain;
            comparisonCache.fixedGain = gainJob.difference ? none : gain;
            comparisonCache.nullDepth =
                gainJob.difference ? static_cast<float>(gainJob.measure.depth(gainJob.reference))
                                   : none;
            comparisonCache.tracks = gainJob.tracks;
            // A match that ended meanwhile is measured next: due at once, frozen too.
            comparisonCache.valid = !gainJob.stale;
            comparisonCache.at = gainJob.at;
            gainJob.active = false;
            return true;
        }
    }
    return false;
}

bool Compare::stepSpreadWork(double liveRate)
{
    spreadStepped = true;
    bool ended = false;
    if (searchingSerial && continueMatchSearch(liveRate)) {
        searchEnded = true;
        ended = true;
        if (gainJob.active) {
            gainJob.stale = true; // As when the search ends in a frame drawn.
        }
    }
    if (gainJob.active && stepGainJob()) {
        ended = true;
    }
    return ended;
}

// A Compare frame in Trigger or Free: every track's lane over the window, then the sum of
// the compared tracks, then each track's match against this track. Rolling, each lane and the
// sum keep their columns and reduce only those that scrolled in, the sum through a reader that
// adds the compared lanes (shifted and flipped as previewed); otherwise the visible part
// [first, end) is reduced afresh. Matches are searched one at a time, over the newest part of the
// visible part; the summing gains (over the visible part) and the readouts (over the whole
// window) are measured at most every 100 ms of audio, the gains over frames.
void Compare::renderCompare(FrameHeaderValues header, const Window& window, std::uint64_t start,
                            std::uint64_t sampleCount, const Crop& crop, std::size_t factor,
                            bool rolling, double sampleRate, const Commands& command,
                            std::vector<std::byte>& frame)
{
    // The visible part, in window positions, which the matches and gains measure; the lanes and
    // the sum are drawn over the crop, their neighbours for reconstruction included, which may lie
    // past the window's ends (from window position blockPosition).
    const std::size_t first = crop.first + crop.lead - crop.offset;
    const std::size_t end = crop.end - crop.trail - crop.offset;
    const std::size_t drawCount = crop.end - crop.first;
    const std::int64_t blockPosition =
        static_cast<std::int64_t>(crop.first) - static_cast<std::int64_t>(crop.offset);
    // Waits are measured in the capture's new audio, at its rate now.
    const double liveRate = engine.sampleRate();
    // The lane on show decides the search: the sum's, for a fix within its reach, or the
    // difference's, which lines the tracks up over Align's.
    const bool difference = differenceShown();
    const auto maxOffset = static_cast<std::size_t>(std::lround(
        (difference ? protocol::kAlignReachSeconds : protocol::kMatchReachSeconds) * sampleRate));
    const std::size_t block = statsBlock(sampleRate);
    const std::size_t columns = command.columns;
    const bool previewFix = command.previewFix;
    const auto count = static_cast<std::size_t>(sampleCount);
    const std::size_t visibleCount = end - first;
    const auto ownIndex = static_cast<std::size_t>(
        std::ranges::find(lanes.order(), lanes.ownSerial()) - lanes.order().begin());
    const std::uint64_t now = engine.captureRing().endIndex();

    // Lane `index`'s lane channel over window samples from `from`, silent where its capture does
    // not hold them: false then (not captured yet, or any more).
    const ChannelView channel = Lanes::laneChannel(frameSettings);
    const auto readLaneWindow = [&](std::size_t index, std::uint64_t from, std::span<float> into) {
        const LaneSource& lane = laneSources[index];
        readScratch.resize(std::max(readScratch.size(), into.size()));
        return counted.readSamplesHeld(*lane.source, lane.channels, channel, lane.start + from,
                                       into, readScratch);
    };

    const auto addPart = [&](const SumPart& part, std::size_t position, std::span<float> into) {
        return addPartFrom(readLaneWindow, part, position, count, into);
    };

    // The match search: one track at a time, over the newest part of the visible part, which
    // ends at its right edge.
    const auto windowSamples =
        static_cast<std::size_t>(std::lround(kMatchWindowSeconds * sampleRate));
    const std::size_t searchFirst = end - std::min(windowSamples, visibleCount);
    // Aligning, over the newest audio that this track and the other both hold, wherever the view
    // is and however short: the delay is the routing's, and an effect's latency can exceed the
    // window. As window positions, which may lie before the window or after it; none (empty) for
    // a track that holds none of this window's audio.
    const auto alignWindow = [&](std::size_t other) {
        std::int64_t from = std::numeric_limits<std::int64_t>::min();
        std::int64_t to = std::numeric_limits<std::int64_t>::max();
        for (const std::size_t index : {ownIndex, other}) {
            const LaneSource& lane = laneSources[index];
            if (lane.none) {
                return std::pair<std::int64_t, std::int64_t>{0, 0};
            }
            const std::uint64_t oldest = lane.source->beginIndex();
            const std::uint64_t newest = lane.source->endIndex();
            // Live, not the oldest eighth a capture holds: the audio thread writes on over it
            // while the search's copy is read.
            const std::uint64_t spare = freeze.frozen() ? 0 : (newest - oldest) / 8;
            const auto start = static_cast<std::int64_t>(lane.start);
            from = std::max(from, static_cast<std::int64_t>(oldest + spare) - start);
            to = std::min(to, static_cast<std::int64_t>(newest) - start);
        }
        from = std::max(from, to - static_cast<std::int64_t>(windowSamples));
        return std::pair<std::int64_t, std::int64_t>{from, std::max(from, to)};
    };
    // The view as zoomed: a triggered window starts a different fraction of a sample in each
    // frame, which moves the samples shown by one now and then, and that is not another view.
    const Crop view = cropOf(static_cast<double>(count), 0.0, window.cropStart, window.cropEnd);
    if (const auto lane = matchToSearch(header.laneSet, view.first, view.end, count, now, start,
                                        window.viewStart, window.viewEnd)) {
        const auto [searchFrom, searchTo] =
            difference ? alignWindow(*lane)
                       : std::pair<std::int64_t, std::int64_t>{searchFirst, end};
        matchOwn.resize(static_cast<std::size_t>(searchTo - searchFrom));
        matchTrack.resize(matchOwn.size());
        // A failed read (a capture overwritten during the copy, or not holding this audio yet)
        // keeps the match as it was rather than one from partly silent audio. It counts as this
        // track's turn, so the others are searched first, but is tried again soon rather than at
        // the next refresh.
        const auto readSearch = [&](std::size_t index, std::span<float> into) {
            counted.work.samplesSearched += into.size();
            // A position before the window wraps, as the lane's start plus it does back.
            return readLaneWindow(index, static_cast<std::uint64_t>(searchFrom), into);
        };
        if (searchTo > searchFrom && readSearch(ownIndex, matchOwn) &&
            readSearch(*lane, matchTrack)) {
            beginSearch(*lane, maxOffset, block, difference, now);
        } else {
            MatchState& state = matchStates.try_emplace(lanes.order()[*lane]).first->second;
            state.wait = static_cast<std::uint64_t>(std::lround(kMatchRetrySeconds * liveRate));
            state.analysedAt = now;
            // Frozen, no audio comes due again by time: due again at once, a few times.
            if (freeze.frozen() && ++state.failedReads < kFrozenReadTries) {
                state.wait = 0;
                // A frame to try it in, though nothing else is due, and no audio to wait for.
                matchesPending = true;
                searchAtOnce = true;
            }
        }
    }
    const bool searched = searchStepped(liveRate);

    buildParts();
    followLane();

    // The matches' values when due, and the summing gains over the visible part: measured over
    // the next frames (kGainReadWork samples read in each), of the window as it was when they
    // began, so that no frame reads every compared track's whole view at once.
    const auto gainInterval =
        static_cast<std::uint64_t>(protocol::kReadoutIntervalSeconds * liveRate);
    if (gainJob.active && gainAudioReplaced()) {
        gainJob.active = false; // They begin afresh below.
    }
    if (searched && gainJob.active) {
        gainJob.stale = true;
    }
    if (searched || !comparisonCache.valid || gainsDueByTime(now, gainInterval)) {
        packMatches();
        if (!gainJob.active && !panning) {
            // The fix is measured where every shifted track has samples in the window.
            const auto [earliest, latest] = fixedReach(fixedParts);
            const auto [fixedFirst, fixedEnd] = fixedPart(first, end, count, earliest, latest);
            gainJob.active = true;
            gainJob.at = now;
            gainJob.count = count;
            gainJob.block = block;
            gainJob.first = first;
            gainJob.visibleCount = visibleCount;
            gainJob.fixedFirst = fixedFirst;
            gainJob.fixedEnd = fixedEnd;
            gainJob.raw = difference ? differenceParts : rawParts;
            gainJob.fixed = fixedParts;
            gainJob.held = {.first = 0, .end = visibleCount};
            gainJob.difference = difference;
            gainJob.reference = ownPart(gainJob.raw);
            gainJob.next = 0;
            gainJob.measured = 0;
            gainJob.measuring = false;
            // The oldest sample each lane's parts read, as recorded or shifted, or the oldest
            // its source holds now if later: audio it loses before the end is audio since replaced.
            const auto [oldestRead, newestRead] =
                difference ? fixedReach(differenceParts) : std::pair{earliest, latest};
            const auto reach = static_cast<std::uint64_t>(std::max(-oldestRead, newestRead));
            const std::size_t oldest = difference ? first : std::min(first, fixedFirst);
            gainJob.laneStarts.clear();
            gainJob.needFrom.clear();
            for (const LaneSource& lane : laneSources) {
                gainJob.laneStarts.push_back(lane.start);
                const std::uint64_t from = lane.start + oldest;
                gainJob.needFrom.push_back(
                    std::max(from - std::min(from, reach), lane.source->beginIndex()));
            }
            gainJob.stale = false;
            gainJob.tracks.clear();
            for (const SumPart& part : rawParts) {
                gainJob.tracks.push_back(lanes.order()[part.lane]);
            }
            if (!comparisonCache.valid && comparisonCache.tracks != gainJob.tracks) {
                // Nothing measured for these tracks yet: no value until it is. For the same
                // tracks over another view (while panning or zooming), or under other lanes'
                // labels, the last stays shown.
                comparisonCache.sumGain = std::numeric_limits<float>::quiet_NaN();
                comparisonCache.fixedGain = std::numeric_limits<float>::quiet_NaN();
                comparisonCache.nullDepth = std::numeric_limits<float>::quiet_NaN();
            }
        }
    }
    if (gainJob.active && !spreadStepped) {
        (void)stepGainJob();
    }

    // The lanes' columns: rolling, each lane keeps its columns and reduces only those that
    // scrolled in, as in the multi-track view; otherwise the visible part is reduced afresh.
    body.data.clear();
    std::size_t pointCount = 0;
    const auto addColumns = [&](std::span<const float> values) {
        header.mode = protocol::FrameMode::kMinMax;
        pointCount = columns;
        body.data.insert(body.data.end(), values.begin(), values.end());
    };
    const auto addVisible = [&](std::span<const float> samples) {
        counted.work.samplesReduced += samples.size();
        header.mode = body.appendAfresh(samples, crop, columns);
        pointCount = header.mode == protocol::FrameMode::kMinMax ? columns : samples.size();
    };
    // The block's samples past the window's ends that lie outside `held` (block indices) are no
    // neighbours: none is held there (the rule above readSumBlock). Those within the window are
    // left as read.
    const auto markUnheldMargins = [&](std::span<float> block, Positions held) {
        for (std::size_t i = 0; i < block.size(); ++i) {
            const std::int64_t position = blockPosition + static_cast<std::int64_t>(i);
            const bool pastWindow = position < 0 || std::cmp_greater_equal(position, count);
            if (pastWindow && (i < held.first || i >= held.end)) {
                block[i] = std::numeric_limits<float>::quiet_NaN();
            }
        }
    };
    for (std::size_t lane = 0; lane < lanes.order().size(); ++lane) {
        Lane& shown = lanes.lane(lanes.order()[lane]);
        RollColumns& roll = shown.roll;
        // A track Align lines up is drawn as the difference reads it: shifted, through its
        // filter, at its gain, and empty where its audio has not arrived (or is held no more).
        const SumPart feed = laneFeed(lane);
        const std::uint64_t laneStart = laneSources[lane].start;
        // Window positions from `position`, which may lie before the window.
        const auto readLane = [&](std::int64_t position, std::span<float> into) {
            if (!feed.aligned) {
                return readLaneWindow(lane, static_cast<std::uint64_t>(position), into);
            }
            std::ranges::fill(into, 0.0f);
            const Positions held =
                addAlignedPart(laneSources[lane], laneStart, feed, position, into);
            return held.first == 0 && held.end == into.size();
        };
        feedKey(feed, feedScratch);
        if (feedScratch != shown.rolledFeed) {
            // Columns rolled from another feed are not this one's: all reduced again.
            roll.clear();
            shown.rolledFeed = feedScratch;
        }
        if (rolling) {
            addColumns(roll.update(
                laneStart - window.grid.boundary(window.firstColumn), window.firstColumn,
                window.grid, [&](std::uint64_t from, std::span<float> destination) {
                    counted.work.samplesReduced += destination.size();
                    return readLane(static_cast<std::int64_t>(from - laneStart), destination);
                }));
            header.invalidLanes |= roll.holdsInvalid() ? laneBit(lane) : 0U;
            continue;
        }
        roll.clear();
        viewSamples.resize(drawCount);
        if (feed.aligned) {
            // Read as far beyond the window as its audio is held, empty where it is not, and
            // past the window's ends no neighbours there.
            std::ranges::fill(viewSamples, 0.0f);
            const Positions held =
                addAlignedPart(laneSources[lane], laneStart, feed, blockPosition, viewSamples);
            markUnheldMargins(viewSamples, held);
        } else {
            scratch.resize(std::max(scratch.size(), viewSamples.size()));
            (void)fillBlock(
                *laneSources[lane].source, laneSources[lane].channels, channel,
                static_cast<std::int64_t>(laneStart), static_cast<std::int64_t>(count),
                blockPosition, viewSamples, scratch,
                [&](std::int64_t from, std::span<float> destination) {
                    (void)readLaneWindow(lane, static_cast<std::uint64_t>(from), destination);
                    return true;
                },
                laneSources[lane].none);
        }
        header.invalidLanes |= holdsInvalid(shownPart(viewSamples, crop)) ? laneBit(lane) : 0U;
        addVisible(viewSamples);
    }
    header.invalidLanes |= sumLaneBit(header.invalidLanes);

    // The sum lane, its parts as previewed. Rolling, it keeps its columns too, through a reader
    // that adds the parts, for as long as the parts stay the same.
    const std::vector<SumPart>& parts = shownParts(previewFix);
    sumKey.assign({static_cast<std::int64_t>(count), static_cast<std::int64_t>(columns)});
    appendPartsKey(parts, sumKey);
    // Rolled columns are kept by the audio's own positions, which nothing rewrites: only other
    // parts make them stale, not a frame that left them out.
    if (sumKey != sumKept.key) {
        sumRoll.clear();
        sumKept.key = sumKey;
    }
    // Positions position + i of the window show a part's sample at position + i + offset, and
    // silence beyond the window. False if a part's capture does not hold its samples yet.
    // An aligned part is read as far beyond the window as its audio is held; where it holds
    // none, nothing is shown: not the other parts alone, which would read as a large difference.
    const auto readSumWindow = [&](std::size_t position, std::span<float> into) {
        std::ranges::fill(into, 0.0f);
        bool complete = true;
        Positions held{.first = 0, .end = into.size()};
        for (const SumPart& part : parts) {
            if (!part.aligned) {
                complete = addPart(part, position, into) && complete;
                continue;
            }
            const Positions has =
                addAlignedPart(laneSources[part.lane], laneSources[part.lane].start, part,
                               static_cast<std::int64_t>(position), into);
            held.first = std::max(held.first, has.first);
            held.end = std::max(held.first, std::min(held.end, has.end));
        }
        if (held.first > 0 || held.end < into.size()) {
            std::ranges::fill(into.first(held.first), 0.0f);
            std::ranges::fill(into.subspan(held.end), 0.0f);
            complete = false;
        }
        return complete;
    };
    // Positions from `position`, all past the window's ends: the sum of the parts' audio there
    // as each holds it, NaN wherever one holds none (the rule above readSumBlock).
    const auto addSumMargin = [&](std::int64_t position, std::span<float> into) {
        std::ranges::fill(into, 0.0f);
        for (const SumPart& part : parts) {
            const LaneSource& source = laneSources[part.lane];
            marginSamples.assign(into.size(), 0.0f);
            if (part.aligned) {
                const Positions held =
                    addAlignedPart(source, source.start, part, position, marginSamples);
                for (std::size_t i = 0; i < marginSamples.size(); ++i) {
                    if (i < held.first || i >= held.end) {
                        marginSamples[i] = std::numeric_limits<float>::quiet_NaN();
                    }
                }
            } else if (source.none || part.offset != 0) {
                // Holds none of this window, or (Fix preview) is shifted, so that the window's
                // last positions it shifts out of are silent: no neighbours past its ends either.
                std::ranges::fill(marginSamples, std::numeric_limits<float>::quiet_NaN());
            } else {
                marginScratch.resize(std::max(marginScratch.size(), into.size()));
                readViewHeldOrNaN(*source.source, source.channels, channel,
                                  static_cast<std::int64_t>(source.start) + position, marginSamples,
                                  marginScratch);
                for (float& sample : marginSamples) {
                    sample *= part.gain;
                }
            }
            for (std::size_t i = 0; i < into.size(); ++i) {
                into[i] += marginSamples[i];
            }
        }
    };
    if (rolling) {
        addColumns(sumRoll.update(
            start - window.grid.boundary(window.firstColumn), window.firstColumn, window.grid,
            [&](std::uint64_t from, std::span<float> destination) {
                // Within the window, the sum as drawn; past its ends (a column's neighbours), the
                // parts' audio there as held. Held only if every part holds all of it, so a
                // column that read a neighbour not held is reduced again once it is.
                counted.work.samplesReduced += destination.size();
                const std::int64_t position =
                    static_cast<std::int64_t>(from) - static_cast<std::int64_t>(start);
                const auto size = static_cast<std::int64_t>(destination.size());
                const std::int64_t inFirst = std::clamp<std::int64_t>(-position, 0, size);
                const std::int64_t inEnd = std::clamp<std::int64_t>(
                    static_cast<std::int64_t>(count) - position, inFirst, size);
                bool held = true;
                if (inFirst < inEnd) {
                    held = readSumWindow(
                        static_cast<std::size_t>(position + inFirst),
                        destination.subspan(static_cast<std::size_t>(inFirst),
                                            static_cast<std::size_t>(inEnd - inFirst)));
                }
                const std::span<float> before =
                    destination.first(static_cast<std::size_t>(inFirst));
                const std::span<float> after = destination.subspan(static_cast<std::size_t>(inEnd));
                addSumMargin(position, before);
                addSumMargin(position + inEnd, after);
                const auto finite = [](float sample) { return std::isfinite(sample); };
                return held && std::ranges::all_of(before, finite) &&
                       std::ranges::all_of(after, finite);
            }));
    } else {
        sumRoll.clear();
        sumSamples.resize(drawCount);
        // The window's part as the sum reads it, and its neighbours past the window's ends: each
        // part's audio there as held, none where any part holds none.
        const auto size = static_cast<std::int64_t>(drawCount);
        const std::int64_t inFirst = std::clamp<std::int64_t>(-blockPosition, 0, size);
        const std::int64_t inEnd = std::clamp<std::int64_t>(
            static_cast<std::int64_t>(count) - blockPosition, inFirst, size);
        const std::span<float> drawn = sumSamples;
        if (inFirst < inEnd) {
            readSumWindow(static_cast<std::size_t>(blockPosition + inFirst),
                          drawn.subspan(static_cast<std::size_t>(inFirst),
                                        static_cast<std::size_t>(inEnd - inFirst)));
        }
        addSumMargin(blockPosition, drawn.first(static_cast<std::size_t>(inFirst)));
        addSumMargin(blockPosition + inEnd, drawn.subspan(static_cast<std::size_t>(inEnd)));
        addVisible(sumSamples);
    }
    header.laneCount = static_cast<std::uint8_t>(lanes.order().size() + 1);
    header.pointCount = static_cast<std::uint32_t>(pointCount);
    body.reconstruct(header, header.laneCount, crop, factor,
                     [](std::size_t) { return std::span<const std::size_t>(); });
    appendTrailer(header);

    // Readouts measure this track's lane channel over the visible part, at most every 100 ms of
    // audio and whenever the zoom changes.
    const std::uint64_t ownEnd = engine.captureRing().endIndex();
    const ChannelView ownView = lanes.ownLaneView(frameSettings);
    const ReadoutView shown{.viewStart = window.viewStart, .viewEnd = window.viewEnd};
    if (readouts.due(ownEnd, ownView, shown, frameSettings, freeze.frozen())) {
        const auto [visibleFirst, visibleEnd] =
            meterRange(crop, static_cast<std::size_t>(sampleCount));
        readouts.store(readouts.measureWindow(
                           *laneSources[ownIndex].source, laneSources[ownIndex].channels, ownView,
                           start + visibleFirst, start + visibleEnd, sampleRate, frameSettings),
                       ownEnd, ownView, shown);
    }
    readouts.apply(header, frameSettings, freeze.frozen());

    encodeFrame(header, body.data, frame);
}

} // namespace orizon::engine::analysis
