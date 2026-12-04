#include "analyzer/LaneFrames.h"

#include "engine/ChannelViews.h"
#include "engine/Timeline.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace orizon::engine::analysis {

using protocol::ChannelView;
using protocol::FrameFlag;

LaneFrames::LaneFrames(Engine& engine, Reads& counted, FrameBody& body, TrackReadouts& readouts,
                       const Freeze& freeze, Lanes& lanes, Compare& compare)
    : engine(engine), counted(counted), body(body), readouts(readouts), freeze(freeze),
      lanes(lanes), compare(compare)
{}

void LaneFrames::drawSweep(const Settings& settings, const Commands& command,
                           const SweepWindow& window, double subStart, double subEnd,
                           std::uint32_t laneSetId, std::vector<std::byte>& frame)
{
    const std::uint64_t ownSerial = lanes.ownSerial();
    const Lane& own = lanes.lane(ownSerial);
    const ChannelView channel = Lanes::laneChannel(settings);
    // Lanes share the own track's window and length (see sharedLength). A lane whose sweep is
    // further off (its own tempo or span differs, or frozen, it was held at another rate) is drawn
    // silent until it matches.
    const std::uint64_t count = own.image.length();
    const double shownPart = subEnd - subStart;
    const std::size_t columns = command.columns;
    // Neighbours past the sweep's ends come from round its wrap.
    const auto [crop, factor] =
        viewCropOf(static_cast<double>(count), 0.0, subStart + command.viewStart * shownPart,
                   subStart + command.viewEnd * shownPart, columns, true);
    // The rate of the own lane's audio: frozen, the one it was held at.
    const double sampleRate =
        freeze.frozen() && own.hold.held() ? own.hold.sampleRate() : engine.sampleRate();
    const std::size_t block = statsBlock(sampleRate);
    body.data.clear();
    FrameHeaderValues header{
        .flags = static_cast<std::uint8_t>(flag(FrameFlag::kSynced) |
                                           (freeze.frozen() ? flag(FrameFlag::kFrozen) : 0U) |
                                           (window.limited ? flag(FrameFlag::kLimited) : 0U)),
        .laneCount = static_cast<std::uint8_t>(lanes.order().size()),
        .startFraction = static_cast<float>(crop.startFraction - static_cast<double>(crop.lead)),
        .cursor = window.cursor,
        .cycleStart = window.cycleStart,
        .spanQuarterNotes = static_cast<float>(window.spanQuarterNotes),
        .barQuarterNotes = static_cast<float>(window.barQuarterNotes),
        .cycleSeconds = window.cycleSeconds,
        .viewStart = command.viewStart,
        .viewEnd = command.viewEnd,
        .visibleSamples = static_cast<float>(crop.visibleSamples),
        .laneSet = laneSetId,
        .sampleRate = static_cast<float>(sampleRate)};
    // This track's lane names what its readouts measure and what the trigger would read.
    header.readoutView = lanes.ownLaneView(settings);
    header.triggerView = header.readoutView;
    // Each lane keeps its columns from frame to frame; only those holding samples placed since
    // the last frame are reduced again.
    const std::size_t visibleCount = crop.end - crop.first;
    // Each lane's image holds its own joins (the newest pass's end, a transport jump's).
    lanesSeams.resize(lanes.order().size());
    std::size_t pointCount = 0;
    bool partial = false;
    compare.sweep.changes.clear();
    ++compare.sweep.number;
    // The playhead, which an aligned lane and the difference are empty around (blankUnheld). An
    // aligned lane is drawn from where this track's audio changed too: that moves the playhead.
    compare.sweep.playhead = static_cast<std::size_t>(
        std::llround((subStart + window.cursor * shownPart) * static_cast<double>(count)));
    compare.sweep.ownChanges.assign(own.image.changes().begin(), own.image.changes().end());
    // Lanes drawn from another feed than last frame (aligned, or no longer) are drawn again over
    // the next frames, sharing a frame's budget with each other and the sums.
    compare.sweep.feedShares = 0;
    Reach feedReach;
    for (std::size_t laneIndex = 0; laneIndex < lanes.order().size(); ++laneIndex) {
        Lane& lane = lanes.lane(lanes.order()[laneIndex]);
        const SumPart feed = compare.laneFeed(laneIndex);
        Compare::feedKey(feed, feedScratch);
        if (feedScratch != lane.reducedFeed) {
            lane.reducedFeed = feedScratch;
            lane.feedRefresh = {.cursor = 0, .remaining = visibleCount};
        }
        compare.sweep.feedShares += lane.feedRefresh.remaining > 0 ? 1 : 0;
        onePart.assign(1, feed);
        const Reach reach = feed.aligned ? Compare::reachOf(onePart) : Reach{};
        feedReach = {.before = std::max(feedReach.before, reach.before),
                     .after = std::max(feedReach.after, reach.after)};
    }
    // What this frame's new audio reaches of each track lined up between samples, filtered once
    // for everything drawn and measured from it: with the whole blocks of levels and the whole
    // columns (and their neighbours) read around a change.
    const std::size_t slack =
        std::max(block, columns > 0 ? (visibleCount / columns) + 1 : 0) + kColumnReach;
    for (std::size_t laneIndex = 0; laneIndex < lanes.order().size(); ++laneIndex) {
        compare.lineUpChanges(laneIndex, static_cast<std::size_t>(count), feedReach, slack);
    }
    if (!compare.comparing()) {
        compare.sweep.sumShares = 0;
    }
    for (std::size_t laneIndex = 0; laneIndex < lanes.order().size(); ++laneIndex) {
        const std::uint64_t serial = lanes.order()[laneIndex];
        Lane& lane = lanes.lane(serial);
        ColumnReduction& reduction = lane.reduction;
        const SumPart feed = compare.laneFeed(laneIndex);
        // The lane channel, read from the image (another track's holds it alone; this track's
        // may hold both captured channels); aligned, through its alignment, as the difference
        // reads it.
        const auto read = [&](std::size_t first, std::span<float> destination) {
            counted.work.samplesReduced += destination.size();
            const std::int64_t position = blockStart(crop) + static_cast<std::int64_t>(first);
            if (feed.aligned) {
                onePart.assign(1, feed);
                compare.readSumBlock(onePart, static_cast<std::size_t>(count), position,
                                     destination);
                return true;
            }
            laneScratch.resize(std::max(laneScratch.size(), destination.size()));
            return readWrapped(
                [&](std::uint64_t from, std::span<float> part) {
                    return counted.readSamples(
                        lane.image, imageChannels(lane.image, lane.engine->inputChannels()),
                        channel, from, part, laneScratch);
                },
                count, position, destination);
        };
        // Each lane's image joins its newest pass to the one before at its own newest sample, which
        // can lie a block from this track's playhead, and has its own transport jumps: no wave
        // across any of them. Aligned, they lie where the shift puts them.
        laneSeams.clear();
        addJoins(lane.image, crop, laneSeams, feed.aligned ? feed.offset : 0);
        lanesSeams[laneIndex].assign(laneSeams.begin(), laneSeams.end());
        bool updated = false;
        if (lane.image.length() == count) {
            if (!reduction.fits(visibleCount, columns, crop.lead, crop.trail) ||
                lane.reducedFirst != crop.first) {
                reduction.reset(visibleCount, columns, false, crop.lead, crop.trail);
                lane.reducedFirst = crop.first;
                updated = reduction.update(0, visibleCount, read, laneSeams);
                lane.feedRefresh = {};
            } else {
                updated = true;
                onePart.assign(1, feed);
                const Reach reach = feed.aligned ? Compare::reachOf(onePart) : Reach{};
                const auto redo = [&](const SweepImage::Range& range) {
                    forEachInBlock(static_cast<std::int64_t>(range.first) -
                                       static_cast<std::int64_t>(reach.before),
                                   static_cast<std::int64_t>(range.end + reach.after), crop,
                                   visibleCount, count, [&](std::size_t from, std::size_t to) {
                                       updated =
                                           reduction.update(from, to, read, laneSeams) && updated;
                                   });
                };
                // Aligned, also where this track's audio changed, which moves the playhead the
                // lane is empty around: the two mostly cover the same positions, drawn once.
                feedChanges.assign(lane.image.changes().begin(), lane.image.changes().end());
                if (feed.aligned) {
                    feedChanges.insert(feedChanges.end(), compare.sweep.ownChanges.begin(),
                                       compare.sweep.ownChanges.end());
                    mergeRanges(feedChanges);
                }
                std::ranges::for_each(feedChanges, redo);
                continueRefresh(lane.feedRefresh, visibleCount,
                                refreshStep(feed.taps ? 4 : 1,
                                            compare.sweep.feedShares + compare.sweep.sumShares),
                                [&](std::size_t from, std::size_t to) {
                                    updated =
                                        reduction.update(from, to, read, laneSeams) && updated;
                                });
            }
            // The lane's levels per block, for summing gains; this track's, the Meter's statistics.
            readouts.updateStats(lane.stats, lane.image, channel,
                                 imageChannels(lane.image, lane.engine->inputChannels()),
                                 !lane.stats.fits(static_cast<std::size_t>(count), block), block);
            if (&lane != &own) {
                // Another track's lane has no Meter.
            } else if (!TrackReadouts::metered(settings)) {
                lane.meter.clear();
            } else {
                const int captured = imageChannels(lane.image, lane.engine->inputChannels());
                const int channels = std::min(captured, 2);
                (void)readouts.updateMeter(
                    lane.meter, lane.image, channel, captured,
                    !lane.meter.fits(static_cast<std::size_t>(count), block, sampleRate, channels),
                    block, sampleRate);
            }
            header.invalidLanes |= holdsInvalid(lane.stats, crop.first + crop.lead - crop.offset,
                                                crop.end - crop.trail - crop.offset)
                                       ? laneBit(laneIndex)
                                       : 0U;
            partial = partial || !(lane.image.complete() || lane.image.partComplete());
            if (compare.comparing()) {
                compare.sweep.changes.insert(compare.sweep.changes.end(),
                                             lane.image.changes().begin(),
                                             lane.image.changes().end());
            }
            lane.image.clearChanges();
        } else if (lane.stats.fits(static_cast<std::size_t>(count), block)) {
            // Emptied, as by a channel chosen while frozen that its hold lacks: its levels go, and
            // the sums that held them are summed again.
            lane.stats = {};
            if (compare.comparing()) {
                compare.sweep.changes.push_back({.first = 0, .end = count});
            }
        }
        if (!updated) {
            // Not on this sweep's length (yet): silent, and updated afresh once it is.
            reduction.reset(visibleCount, columns, false, crop.lead, crop.trail);
            reduction.invalidate();
            lane.feedRefresh = {};
        }
        header.mode = reduction.mode();
        pointCount = header.mode == protocol::FrameMode::kMinMax ? columns : visibleCount;
        body.data.insert(body.data.end(), reduction.values().begin(), reduction.values().end());
    }
    header.pointCount = static_cast<std::uint32_t>(pointCount);
    mergeRanges(compare.sweep.changes);

    if (partial) {
        header.flags = static_cast<std::uint8_t>(header.flags | flag(FrameFlag::kPartial));
    }
    if (compare.comparing()) {
        header.invalidLanes |= compare.sumLaneBit(header.invalidLanes);
        compare.appendComparison(header, crop, count, columns, command.previewFix,
                                 compare.sweep.playhead, sampleRate);
    }
    // Each lane's joins, and the sum's (appendComparison).
    body.reconstruct(header, header.laneCount, crop, factor, [&](std::size_t block) {
        return block < lanesSeams.size() ? std::span<const std::size_t>(lanesSeams[block])
                                         : compare.sumSeams();
    });

    // Readouts measure the own track's lane channel over the visible part, at most every 100 ms
    // of audio and whenever the zoom changes: from the Meter's statistics per block while it is
    // on, else from the lane's levels per block, which the summing gains read too.
    const std::uint64_t ownEnd = own.engine->captureRing().endIndex();
    const ChannelView ownView = lanes.ownLaneView(settings);
    const ReadoutView zoom{.viewStart = command.viewStart, .viewEnd = command.viewEnd};
    const int ownCaptured = imageChannels(own.image, own.engine->inputChannels());
    const auto [first, last] = meterRange(crop, static_cast<std::size_t>(count));
    if (!readouts.due(ownEnd, ownView, zoom, settings, freeze.frozen())) {
        // Measured within the last 100 ms of audio, on this view.
    } else if (!TrackReadouts::metered(settings)) {
        // The own lane's levels, read through the lanes they are kept in.
        BlockStats& stats = lanes.lane(ownSerial).stats;
        if (stats.fits(static_cast<std::size_t>(count), block)) {
            readouts.store(
                TrackReadouts::levelsOf(stats, first, last,
                                        readouts.statsReader(own.image, ownCaptured, ownView)),
                ownEnd, ownView, zoom);
        }
    } else if (MeterBlocks& meter = lanes.lane(ownSerial).meter; meter.fits(
                   static_cast<std::size_t>(count), block, sampleRate, std::min(ownCaptured, 2))) {
        const std::span<const std::size_t> meterJoins = readouts.sortedJoins(own.image);
        readouts.store(meter.measure(first, last, meterJoins,
                                     readouts.meterReader(own.image, ownCaptured, ownView, 0)),
                       ownEnd, ownView, zoom);
    }
    readouts.apply(header, settings, freeze.frozen());

    encodeFrame(header, body.data, frame);
}

// The multi-track view in Trigger or Free: every lane shows this track's window (its
// trigger, free-running or frozen window), placed in each other track's capture through the musical
// clock that all instances share with the host.
bool LaneFrames::renderWindow(const SampleSource& ownSource, const Window& window,
                              std::uint64_t sampleCount, double sampleRate,
                              const Settings& settings, const Commands& command,
                              std::vector<std::byte>& frame)
{
    const std::size_t columns = command.columns;
    const double first = std::floor(window.start);
    const auto start = static_cast<std::uint64_t>(std::max(first, 0.0));
    const MusicalStamp ownClock = freeze.frozen() ? freeze.stamp() : engine.timeline().latest();
    const double startQuarterNotes = Timeline::quarterNotesAt(ownClock, start, sampleRate);
    // Each lane's neighbours past the window's ends come from the audio around it.
    const auto [crop, factor] = viewCropOf(static_cast<double>(sampleCount), window.start - first,
                                           window.cropStart, window.cropEnd, columns, true);
    viewSamples.resize(crop.end - crop.first);
    scratch.resize(std::max(scratch.size(), viewSamples.size()));

    FrameHeaderValues header{
        .flags =
            static_cast<std::uint8_t>((window.triggered ? flag(FrameFlag::kTriggered) : 0U) |
                                      (freeze.frozen() ? flag(FrameFlag::kFrozen) : 0U) |
                                      (window.freeRunning ? flag(FrameFlag::kFreeRunning) : 0U) |
                                      (window.limited ? flag(FrameFlag::kLimited) : 0U)),
        .laneCount = static_cast<std::uint8_t>(lanes.order().size()),
        .startFraction = static_cast<float>(crop.startFraction - static_cast<double>(crop.lead)),
        .viewStart = window.viewStart,
        .viewEnd = window.viewEnd,
        .visibleSamples = static_cast<float>(crop.visibleSamples),
        .laneSet = lanes.laneSet().id,
        .panReach = static_cast<float>(window.panReach),
        .sampleRate = static_cast<float>(sampleRate),
        .spanSeconds = static_cast<float>(window.span / sampleRate),
        .triggerPosition = triggerPositionOf(window)};
    header.readoutView = lanes.ownLaneView(settings);
    header.triggerView = header.readoutView;
    // Where each lane's part of the window starts in its own capture (or hold), and how many
    // channels it is read with: this track's capture or hold, and a live capture, hold them all;
    // another track's hold holds the lane channel alone.
    const auto sourceOf = [&](std::uint64_t serial) -> LaneSource {
        const Lane& lane = lanes.lane(serial);
        if (serial == lanes.ownSerial()) {
            return {.source = &ownSource, .start = start, .channels = engine.inputChannels()};
        }
        const MusicalStamp clock =
            freeze.frozen() ? lane.hold.clock() : lane.engine->timeline().latest();
        const SampleSource* source = freeze.frozen() ? static_cast<const SampleSource*>(&lane.hold)
                                                     : &lane.engine->captureRing();
        const int channels = freeze.frozen() ? lane.hold.channels() : lane.engine->inputChannels();
        // Frozen, a lane held at another rate than this track's audio (first held after the host
        // changed it) holds none of this window's samples, and one held in another channel than
        // the one now chosen none of this channel: it is drawn silent from the end of its hold,
        // as a Beats lane on another sweep length is.
        if (freeze.frozen() &&
            (lane.hold.sampleRate() != sampleRate ||
             !lane.hold.shows(Lanes::laneView(lane, Lanes::laneChannel(settings))))) {
            return {.source = source,
                    .start = lane.hold.endIndex(),
                    .channels = channels,
                    .none = true};
        }
        return {
            .source = source,
            .start = static_cast<std::uint64_t>(std::max(
                std::round(Timeline::sampleIndexAt(clock, startQuarterNotes, sampleRate)), 0.0)),
            .channels = channels};
    };
    // A free-running window falls into columns on a grid fixed to sample indices: each lane keeps
    // its columns, on the same grid from where its part of the window starts, and reduces only
    // the new ones.
    const bool rolling =
        window.freeRunning && window.onGrid && window.cropStart == 0.0 && window.cropEnd == 1.0;
    // Where a lane's grid starts, from where its part of the window starts (wrapping arithmetic:
    // the lane's columns are read from this plus the grid's boundaries).
    const auto gridOrigin = [&](std::uint64_t laneStart) {
        return laneStart - window.grid.boundary(window.firstColumn);
    };
    // Columns rolled from another channel are not this one's: all reduced again.
    const ChannelView channel = Lanes::laneChannel(settings);
    if (std::exchange(rolledLaneChannel, channel) != channel) {
        for (const auto& [serial, lane] : lanes) {
            lane->roll.clear();
        }
        compare.clearSumRoll();
    }
    if (compare.comparing()) {
        compare.laneSources.clear();
        for (const std::uint64_t serial : lanes.order()) {
            compare.laneSources.push_back(sourceOf(serial));
        }
        compare.renderCompare(header, window, start, sampleCount, crop, factor, rolling, sampleRate,
                              command, frame);
        return true;
    }
    body.data.clear();
    std::size_t pointCount = 0;
    for (std::size_t index = 0; index < lanes.order().size(); ++index) {
        const std::uint64_t serial = lanes.order()[index];
        Lane& lane = lanes.lane(serial);
        const LaneSource laneSource = sourceOf(serial);
        const SampleSource* const source = laneSource.source;
        const std::uint64_t laneStart = laneSource.start;
        const int channels = laneSource.channels;
        if (!lane.rolledFeed.empty()) {
            // Rolled through an alignment, while compared: as recorded now, all of them again.
            lane.roll.clear();
            lane.rolledFeed.clear();
        }
        if (rolling) {
            const auto values = lane.roll.update(
                gridOrigin(laneStart), window.firstColumn, window.grid,
                [&](std::uint64_t first, std::span<float> destination) {
                    counted.work.samplesReduced += destination.size();
                    readScratch.resize(std::max(readScratch.size(), destination.size()));
                    return counted.readSamples(*source, channels, channel, first, destination,
                                               readScratch);
                });
            header.mode = protocol::FrameMode::kMinMax;
            pointCount = columns;
            body.data.insert(body.data.end(), values.begin(), values.end());
            header.invalidLanes |= lane.roll.holdsInvalid() ? laneBit(index) : 0U;
            continue;
        }
        lane.roll.clear();
        // What the lane holds of the window, silence where it does not (yet, or any more); past
        // the window's ends, its neighbours as held, none where it holds nothing.
        (void)fillBlock(
            *source, channels, channel, static_cast<std::int64_t>(laneStart),
            static_cast<std::int64_t>(sampleCount),
            static_cast<std::int64_t>(crop.first) - static_cast<std::int64_t>(crop.offset),
            viewSamples, scratch,
            [&](std::int64_t from, std::span<float> destination) {
                readScratch.resize(std::max(readScratch.size(), destination.size()));
                (void)counted.readSamplesHeld(*source, channels, channel,
                                              laneStart + static_cast<std::uint64_t>(from),
                                              destination, readScratch);
                return true;
            },
            laneSource.none);
        const std::span<const float> visible = viewSamples;
        header.invalidLanes |= holdsInvalid(shownPart(visible, crop)) ? laneBit(index) : 0U;
        counted.work.samplesReduced += visible.size();
        header.mode = body.appendAfresh(visible, crop, columns);
        pointCount = header.mode == protocol::FrameMode::kMinMax ? columns : visible.size();
    }
    header.pointCount = static_cast<std::uint32_t>(pointCount);
    body.reconstruct(header, lanes.order().size(), crop, factor,
                     [](std::size_t) { return std::span<const std::size_t>(); });

    // Readouts measure this track's lane channel over the visible part, at most every 100 ms of
    // audio and whenever the zoom changes.
    const std::uint64_t ownEnd = engine.captureRing().endIndex();
    const ChannelView ownView = lanes.ownLaneView(settings);
    const ReadoutView shown{.viewStart = window.viewStart, .viewEnd = window.viewEnd};
    if (readouts.due(ownEnd, ownView, shown, settings, freeze.frozen())) {
        const auto [shownFirst, shownEnd] = meterRange(crop, static_cast<std::size_t>(sampleCount));
        readouts.store(readouts.measureWindow(ownSource, engine.inputChannels(), ownView,
                                              start + shownFirst, start + shownEnd, sampleRate,
                                              settings),
                       ownEnd, ownView, shown);
    }
    readouts.apply(header, settings, freeze.frozen());

    encodeFrame(header, body.data, frame);
    return true;
}

} // namespace orizon::engine::analysis
