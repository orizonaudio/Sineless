#include "analyzer/SingleView.h"

#include "engine/ChannelViews.h"

#include <algorithm>
#include <cmath>

namespace orizon::engine::analysis {

using protocol::ChannelView;
using protocol::FrameFlag;
using protocol::SettingId;

SingleView::SingleView(Engine& engine, Reads& counted, FrameBody& body, TrackReadouts& readouts,
                       const Freeze& freeze, SweepPlacer& placer, protocol::BeatSpan& placedSpan)
    : engine(engine), counted(counted), body(body), readouts(readouts), freeze(freeze),
      placer(placer), placedSpan(placedSpan)
{}

std::optional<SingleView::Shown> SingleView::placeSweep(std::uint64_t end, double sampleRate,
                                                        protocol::BeatSpan beatSpan)
{
    const CaptureRing& ring = engine.captureRing();
    const int channels = engine.inputChannels();
    Shown shown;
    if (freeze.frozen()) {
        const auto frozen = frozenSweep(freeze.stamp(), freeze.end(), sampleRate, beatSpan,
                                        imageWindow, image.length());
        if (!frozen) {
            return std::nullopt;
        }
        if (frozen->rebuild) {
            if (!image.update(freeze.hold(), frozen->window, true, channels)) {
                return std::nullopt;
            }
            imageWindow = frozen->window;
        } else {
            const auto count = static_cast<double>(image.length());
            // Every channel held, as the image holds: the view picks none.
            showHeldPart(image, freeze.hold(), freeze.stamp(), freeze.end(), sampleRate, beatSpan,
                         channels, ChannelView::kMid,
                         static_cast<std::uint64_t>(std::llround(frozen->start * count)),
                         static_cast<std::uint64_t>(std::llround(frozen->end * count)));
        }
        shown.window = frozen->window;
        shown.subStart = frozen->start;
        shown.subEnd = frozen->end;
    } else {
        const auto placeIn = [&](const SweepWindow& placed) {
            return image.update(ring, placed, false, channels);
        };
        const auto live =
            placer.windowTo(image, ring, engine.timeline(), end, engine.timeline().latest(),
                            sampleRate, beatSpan, true, placeIn);
        if (!live || !placeIn(*live)) {
            return std::nullopt;
        }
        imageWindow = live;
        placedSpan = beatSpan;
        shown.window = *live;
    }
    return shown;
}

void SingleView::advanceSweep(std::uint64_t end, protocol::BeatSpan beatSpan)
{
    const CaptureRing& ring = engine.captureRing();
    const auto placeIn = [&](const SweepWindow& placed) {
        return image.update(ring, placed, false, engine.inputChannels());
    };
    const auto sweep =
        placer.windowTo(image, ring, engine.timeline(), end, engine.timeline().latest(),
                        engine.sampleRate(), beatSpan, true, placeIn);
    if (sweep && placeIn(*sweep)) {
        imageWindow = sweep;
        placedSpan = beatSpan;
    }
}

void SingleView::clearSweep()
{
    if (image.length() > 0) {
        image.clear();
        imageWindow.reset();
    }
}

// Single mode's sweep, as the lanes' (see catchUpToHold): drawn up to where the freeze holds the
// audio, on the span it was drawn with.
void SingleView::catchUpToHold()
{
    if (image.length() == 0 || !imageWindow) {
        return;
    }
    // Through the positions not yet reached, as live: audio is placed where it was played.
    const auto placeIn = [&](const SweepWindow& placed) {
        return image.update(freeze.hold(), placed, false, engine.inputChannels(), image.length());
    };
    const auto held = placer.windowTo(image, freeze.hold(), engine.timeline(), freeze.end(),
                                      freeze.stamp(), freeze.rate(), placedSpan, false, placeIn);
    if (!held) {
        return;
    }
    if (placeIn(*held)) {
        imageWindow = held;
    }
}

bool SingleView::render(const SampleSource& source, const Settings& settings, double sampleRate,
                        const Window& window, std::uint64_t sampleCount, std::size_t columns,
                        protocol::ChannelView triggerView, std::vector<std::byte>& frame)
{
    const int inputChannels = engine.inputChannels();
    const double first = std::floor(window.start);
    const auto start = static_cast<std::uint64_t>(std::max(first, 0.0));

    const auto views = effectiveViews(
        static_cast<std::uint8_t>(settings.value(SettingId::kChannelViews)), inputChannels);

    // A window's neighbours come from the audio around it too, a sweep's from round its wrap.
    const auto [crop, factor] = viewCropOf(static_cast<double>(sampleCount), window.start - first,
                                           window.cropStart, window.cropEnd, columns, true);
    const double visibleSamples = crop.visibleSamples;

    FrameHeaderValues header{
        .flags =
            static_cast<std::uint8_t>((window.triggered ? flag(FrameFlag::kTriggered) : 0U) |
                                      (freeze.frozen() ? flag(FrameFlag::kFrozen) : 0U) |
                                      (window.freeRunning ? flag(FrameFlag::kFreeRunning) : 0U) |
                                      (window.synced ? flag(FrameFlag::kSynced) : 0U) |
                                      (window.limited ? flag(FrameFlag::kLimited) : 0U) |
                                      (window.partial ? flag(FrameFlag::kPartial) : 0U)),
        .views = views,
        .startFraction = static_cast<float>(crop.startFraction - static_cast<double>(crop.lead)),
        .cursor = window.cursor,
        .cycleStart = window.cycleStart,
        .spanQuarterNotes = static_cast<float>(window.spanQuarterNotes),
        .barQuarterNotes = static_cast<float>(window.barQuarterNotes),
        .cycleSeconds = window.cycleSeconds,
        .viewStart = window.viewStart,
        .viewEnd = window.viewEnd,
        .visibleSamples = static_cast<float>(visibleSamples),
        .panReach = static_cast<float>(window.panReach),
        .sampleRate = static_cast<float>(sampleRate),
        .spanSeconds = window.synced ? 0.0f : static_cast<float>(window.span / sampleRate),
        .triggerPosition = triggerPositionOf(window)};
    body.data.clear();
    std::size_t pointCount = 0;
    // Each view keeps its columns from frame to frame where it can: a tempo-synced sweep reduces
    // again only the columns its newest samples landed in, a free-running window only the columns
    // that scrolled in. A triggered window is new every time.
    const bool synced = window.synced;
    // Readouts measure the readout source when it is drawn, else the first view drawn, whatever the
    // trigger reads; a mono track draws only L.
    const ChannelView readoutView =
        effectiveReadoutView(settings.enumValue<ChannelView>(SettingId::kReadoutSource), views);
    header.readoutView = readoutView;
    header.triggerView = triggerView;
    const bool rolling = window.freeRunning && window.onGrid && !window.synced &&
                         window.cropStart == 0.0 && window.cropEnd == 1.0;
    header.gridColumn = gridColumnOf(window, rolling, freeze.frozen());
    // A sweep's playhead joins the newest pass to the previous one: no curve across it. Columns
    // draw no wave across any join in the image: the playhead's, and a transport jump's.
    viewSeams.clear();
    if (synced) {
        addPlayhead(window.subStart + window.cursor * (window.subEnd - window.subStart),
                    sampleCount, crop, viewSeams);
        addJoins(image, crop, viewSeams);
    }
    const std::size_t visibleCount = crop.end - crop.first;
    const bool sameReduction = viewReduction.first == crop.first &&
                               viewReduction.channels == inputChannels &&
                               viewReduction.views == views;
    if (!rolling || viewReduction.channels != inputChannels) {
        for (RollColumns& roll : viewRolls) {
            roll.clear();
        }
    }
    for (std::size_t index = 0; index < protocol::kChannelViewCount; ++index) {
        if ((views & (1U << index)) == 0) {
            continue;
        }
        const auto view = static_cast<ChannelView>(index);
        // Reads for the view's columns: a sweep's or a free-running window's.
        const auto read = [&](std::uint64_t first, std::span<float> destination) {
            counted.work.samplesReduced += destination.size();
            readScratch.resize(std::max(readScratch.size(), destination.size()));
            return counted.readSamples(source, inputChannels, view, first, destination,
                                       readScratch);
        };
        if (synced) {
            ColumnReduction& reduction = viewReductions.at(index);
            const auto readVisible = [&](std::size_t first, std::span<float> destination) {
                return readWrapped(read, sampleCount,
                                   blockStart(crop) + static_cast<std::int64_t>(first),
                                   destination);
            };
            bool updated = true;
            if (!sameReduction || !reduction.fits(visibleCount, columns, crop.lead, crop.trail)) {
                // Tracking what is not finite in the views that show every broken channel:
                // Single has no lanes, and bit 0 says whether the part of a drawn trace on screen
                // holds such samples.
                reduction.reset(visibleCount, columns,
                                (invalidCheckViews(views) & (1U << index)) != 0, crop.lead,
                                crop.trail);
                updated = reduction.update(0, visibleCount, readVisible, viewSeams);
            } else {
                for (const SweepImage::Range& range : image.changes()) {
                    forEachInBlock(
                        static_cast<std::int64_t>(range.first),
                        static_cast<std::int64_t>(range.end), crop, visibleCount, sampleCount,
                        [&](std::size_t from, std::size_t to) {
                            updated = reduction.update(from, to, readVisible, viewSeams) && updated;
                        });
                }
            }
            if (!updated) {
                return false;
            }
            // Only what the screen shows: neighbours read for the wave are not flagged. Raw values
            // carry them; min/max columns track their own samples alone.
            header.invalidLanes |=
                (reduction.mode() == protocol::FrameMode::kRaw && crop.lead + crop.trail > 0
                     ? (invalidCheckViews(views) & (1U << index)) != 0 &&
                           holdsInvalid(shownPart(reduction.values(), crop))
                     : reduction.holdsInvalid())
                    ? 1U
                    : 0U;
            header.mode = reduction.mode();
            pointCount = header.mode == protocol::FrameMode::kMinMax ? columns : visibleCount;
            body.data.insert(body.data.end(), reduction.values().begin(), reduction.values().end());
            continue;
        }
        if (rolling) {
            const auto values =
                viewRolls.at(index).update(0, window.firstColumn, window.grid, read);
            header.invalidLanes |= viewRolls.at(index).holdsInvalid() ? 1U : 0U;
            header.mode = protocol::FrameMode::kMinMax;
            pointCount = columns;
            body.data.insert(body.data.end(), values.begin(), values.end());
            continue;
        }
        // The window's part of the crop, which must all be held, and its neighbours past the
        // window's ends as the source holds them.
        if (start < source.beginIndex() || start + sampleCount > source.endIndex()) {
            return false;
        }
        viewSamples.resize(crop.end - crop.first);
        scratch.resize(std::max(scratch.size(), viewSamples.size()));
        if (!fillBlock(source, inputChannels, view, static_cast<std::int64_t>(start),
                       static_cast<std::int64_t>(sampleCount),
                       static_cast<std::int64_t>(crop.first) -
                           static_cast<std::int64_t>(crop.offset),
                       viewSamples, scratch, [&](std::int64_t from, std::span<float> destination) {
                           readScratch.resize(std::max(readScratch.size(), destination.size()));
                           return counted.readSamples(source, inputChannels, view,
                                                      start + static_cast<std::uint64_t>(from),
                                                      destination, readScratch);
                       })) {
            return false;
        }
        const std::span<const float> visible = viewSamples;
        header.invalidLanes |= holdsInvalid(shownPart(visible, crop)) ? 1U : 0U;
        counted.work.samplesReduced += visible.size();
        header.mode = body.appendAfresh(visible, crop, columns);
        pointCount = header.mode == protocol::FrameMode::kMinMax ? columns : visible.size();
    }
    if (synced) {
        // The levels per block, kept in step with the sweep on every frame, and measured afresh
        // from the whole sweep when the readout view changes. With the Meter on, its statistics
        // too; off, they are not kept.
        const std::size_t block = statsBlock(sampleRate);
        const bool fresh = !sweepStats.fits(static_cast<std::size_t>(sampleCount), block) ||
                           sweepStatsChannels != inputChannels || sweepStatsView != readoutView;
        sweepStatsChannels = inputChannels;
        sweepStatsView = readoutView;
        if (!readouts.updateStats(sweepStats, image, readoutView, inputChannels, fresh, block)) {
            return false;
        }
        if (!TrackReadouts::metered(settings)) {
            sweepMeter.clear();
        } else if (!readouts.updateMeter(
                       sweepMeter, image, readoutView, inputChannels,
                       fresh || !sweepMeter.fits(static_cast<std::size_t>(sampleCount), block,
                                                 sampleRate, std::min(inputChannels, 2)),
                       block, sampleRate)) {
            return false;
        }
        image.clearChanges();
        viewReduction = {.first = crop.first, .channels = inputChannels, .views = views};
    } else {
        viewReduction = {};
    }
    if (rolling) {
        viewReduction.channels = inputChannels;
    }
    header.pointCount = static_cast<std::uint32_t>(pointCount);
    body.reconstruct(header, body.data.size(), crop, factor,
                     [&](std::size_t) { return std::span<const std::size_t>(viewSeams); });

    // Readouts cover the visible part, at most every 100 ms of audio and whenever the zoom
    // changes: a sweep's from its statistics per block, a window's from its samples.
    const std::uint64_t end = engine.captureRing().endIndex();
    const ReadoutView shown{.viewStart = window.viewStart, .viewEnd = window.viewEnd};
    if (readouts.due(end, readoutView, shown, settings, freeze.frozen())) {
        const auto [shownFirst, shownEnd] = meterRange(crop, static_cast<std::size_t>(sampleCount));
        if (synced && TrackReadouts::metered(settings)) {
            const std::span<const std::size_t> meterJoins = readouts.sortedJoins(image);
            readouts.store(
                sweepMeter.measure(shownFirst, shownEnd, meterJoins,
                                   readouts.meterReader(image, inputChannels, readoutView, 0)),
                end, readoutView, shown);
        } else if (synced) {
            readouts.store(
                TrackReadouts::levelsOf(sweepStats, shownFirst, shownEnd,
                                        readouts.statsReader(image, inputChannels, readoutView)),
                end, readoutView, shown);
        } else {
            readouts.store(readouts.measureWindow(source, inputChannels, readoutView,
                                                  start + shownFirst, start + shownEnd, sampleRate,
                                                  settings),
                           end, readoutView, shown);
        }
    }
    readouts.apply(header, settings, freeze.frozen());

    encodeFrame(header, body.data, frame);
    return true;
}

} // namespace orizon::engine::analysis
