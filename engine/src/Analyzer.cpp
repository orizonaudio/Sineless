#include "engine/Analyzer.h"

#include "analyzer/Impl.h"
#include "engine/ChannelViews.h"
#include "engine/FrameEncoder.h"
#include "engine/FreeRunning.h"
#include "engine/Reconstruction.h"
#include "engine/Reducer.h"
#include "engine/Sweep.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <utility>

namespace orizon::engine {

using analysis::addJoins;
using analysis::addPlayhead;
using analysis::addSeam;
using analysis::blockStart;
using analysis::Compare;
using analysis::continueRefresh;
using analysis::Crop;
using analysis::cropOf;
using analysis::fillBlock;
using analysis::flag;
using analysis::forEachInBlock;
using analysis::frozenLength;
using analysis::holdsInvalid;
using analysis::imageChannels;
using analysis::kLaneMarginSeconds;
using analysis::laneBit;
using analysis::Lanes;
using analysis::mergeRanges;
using analysis::meterRange;
using analysis::readWrapped;
using analysis::refreshStep;
using analysis::showHeldPart;
using analysis::shownPart;
using analysis::statsBlock;
using analysis::TrackReadouts;
using analysis::triggerPositionOf;
using analysis::viewCropOf;
using analysis::wrapped;
using protocol::ChannelView;
using protocol::FrameFlag;
using protocol::SettingId;

namespace {

TriggerParameters triggerParameters(const Settings& settings, double sampleRate)
{
    return {.level = settings.value(SettingId::kTriggerLevel),
            .hysteresis = settings.value(SettingId::kTriggerHysteresis),
            .slope = settings.enumValue<protocol::TriggerSlope>(SettingId::kTriggerSlope),
            .holdOffSamples = settings.value(SettingId::kTriggerHoldOff) * sampleRate,
            .position = settings.value(SettingId::kTriggerPosition),
            .followingSamples = static_cast<double>(kReconstructionReach)};
}

} // namespace

Analyzer::Impl::Impl(Engine& engine, const InstanceRegistry& registry)
    : engine(engine), readouts(engine, counted), pacing(engine), placer(counted.work),
      freeze(engine, inbox, pacing, placer),
      lanes(engine, registry, freeze, pacing, placer, placedSpan),
      compare(engine, lanes, freeze, counted, body, readouts, frameSettings),
      laneFrames(engine, counted, body, readouts, freeze, lanes, compare)
{}

bool Analyzer::Impl::produce(std::vector<std::byte>& frame)
{
    if (!produceFrame(frame)) {
        return false;
    }
    // Only Compare draws frames for its results alone; other frames are not kept to compare.
    if (!compare.comparing()) {
        lastSent.clear();
        return true;
    }
    if (resultsOnly && frame == lastSent) {
        return false; // The same frame again: a search or gains ended with the same values.
    }
    lastSent.assign(frame.begin(), frame.end());
    return true;
}

bool Analyzer::Impl::produceFrame(std::vector<std::byte>& frame)
{
    compare.beginStep();
    resultsOnly = false;
    // The block clock sees every stamp, whichever path returns below: a frame that does not change
    // (frozen in Multi and Beats) keeps the request open, so the worker asks again at each step and
    // never advances, and blocks seen only after a long freeze would fold into one late update.
    pacing.observe(engine.sampleRate());
    Commands command = inbox.take();
    const Settings settings = engine.settings().get();
    frameSettings = settings;
    freeze.followTransport(settings, command);
    const double liveRate = engine.sampleRate();
    if (command.armRequested) {
        trigger.arm();
    }
    const bool synced =
        settings.enumValue<protocol::TimeBase>(SettingId::kTimeBase) == protocol::TimeBase::kBeats;
    if (command.frozen && !freeze.frozen()) {
        // A live Beats sweep is held up to the paced playhead now, not to the newest audio,
        // which it had not reached (the newest when not paced, as the playhead then is).
        const bool multiNow = settings.enumValue<protocol::DisplayMode>(SettingId::kDisplayMode) !=
                              protocol::DisplayMode::kSingle;
        const std::optional<std::uint64_t> placed =
            synced && !multiNow ? std::optional(pacing.sweepEdge(
                                      settings.enumValue<protocol::BeatSpan>(SettingId::kBeatSpan)))
                                : std::nullopt;
        if (!freeze.capture(liveRate, frozenLength(engine.captureRing(), liveRate, synced),
                            placed)) {
            return false;
        }
        if (synced) {
            catchUpImageToHold();
        }
    }
    if (!command.frozen) {
        freeze.release();
    }
    // Frozen, what is shown is the audio held, placed and timed at the rate it was recorded at.
    const double sampleRate = freeze.frozen() ? freeze.rate() : liveRate;
    if (command.columns == 0) {
        return false;
    }
    // Multi draws lanes of the tracks shown, with Compare on or off.
    const bool multi = settings.enumValue<protocol::DisplayMode>(SettingId::kDisplayMode) !=
                       protocol::DisplayMode::kSingle;
    // A Beats sweep is placed by the host's tempo. Until the host has reported one (an instance
    // it has not played through), the clock's tempo is only a default: no sweep is drawn, and the
    // frame says why, again whenever the inputs change or the page asks for a redraw.
    if (synced && !(freeze.frozen() ? freeze.stamp() : engine.timeline().latest()).tempoKnown) {
        // Multi still selects the tracks shown and sends their set and the track list, so the
        // page has their names ready; it names lanes only once a frame carries
        // them, after the host reports a tempo (FR-9.1: nothing is placed until then).
        std::uint32_t laneSetId = 0;
        if (multi) {
            selectLanes(settings);
            laneSetId = lanes.laneSet().id;
        }
        // A track turned mono changes the channel the frame names, though no setting changed.
        const bool newFormat = !freeze.frozen() && formatsChanged(multi);
        if (sentNoTempo == freeze.frozen() && !newFormat &&
            !inputsChanged(settings, command, laneSetId)) {
            return false;
        }
        sentNoTempo = freeze.frozen();
        rememberInputs(settings, command, laneSetId);
        if (!freeze.frozen()) {
            lastLiveFormats = liveFormats;
        }
        // Shown in Beats: switched to Seconds, the newest span is shown at once, as after a sweep.
        lastShown = Window{.synced = true};
        const FrameHeaderValues header{
            .flags = static_cast<std::uint8_t>(static_cast<unsigned>(flag(FrameFlag::kSynced)) |
                                               flag(FrameFlag::kNoTempo) |
                                               (freeze.frozen() ? flag(FrameFlag::kFrozen) : 0U)),
            .laneSet = laneSetId,
            .sampleRate = static_cast<float>(sampleRate),
            // No readouts yet, but the channel they will measure, which the page names.
            .readoutView = multi ? lanes.ownLaneView(settings)
                                 : effectiveReadoutView(
                                       settings.enumValue<ChannelView>(SettingId::kReadoutSource),
                                       effectiveViews(static_cast<std::uint8_t>(
                                                          settings.value(SettingId::kChannelViews)),
                                                      engine.inputChannels())),
            .triggerView = triggerViewFor(settings, multi)};
        encodeFrame(header, {}, frame);
        return true;
    }
    sentNoTempo.reset();
    if (multi && synced) {
        return produceLanes(settings, command, frame);
    }
    if (multi) {
        selectLanes(settings);
    } else {
        lanes.clear(); // Frees the lanes' sweeps and holds outside the multi-track view.
        compare.setComparing(false);
    }

    const bool freeRunning =
        isFreeRunning(settings.enumValue<protocol::TimeBase>(SettingId::kTimeBase));
    // Each of Trigger and Free has a span of its own (Beats places its sweep from the beat span).
    const double spanSeconds =
        settings.value(freeRunning ? SettingId::kFreeSpan : SettingId::kTriggerSpan);
    // The capture is sized for the longest span at its rate, but a host that changes the rate
    // while processing leaves it as it was, and above the highest rate it grows no more: a longer
    // span shows what is kept, and says so. Live, that is all the capture can be read of. Frozen,
    // all that is held of what the capture could be read of then (the host may have prepared it
    // again since). Other tracks' lanes hold no more, placed by their own clocks, so a margin is
    // kept for the offset between tracks: what the capture spares beyond the longest span, up to
    // a lane's margin, or an eighth of what it keeps when it cannot hold that span.
    const auto readable = static_cast<double>(CaptureRing::readableLength(
        freeze.frozen() ? freeze.hold().heldCapacity() : engine.captureRing().capacity()));
    // In whole samples, as holds are: the longest span held whole is then never short of a margin
    // by a fraction of a sample.
    const double spare =
        readable - static_cast<double>(std::llround(HoldBuffer::kHoldSeconds * sampleRate));
    const double laneMargin = !multi        ? 0.0
                              : spare > 0.0 ? std::min(spare, kLaneMarginSeconds * sampleRate)
                                            : readable / 8.0;
    const double kept =
        freeze.frozen()
            ? std::min(static_cast<double>(freeze.hold().endIndex() - freeze.hold().beginIndex()),
                       readable - laneMargin)
            : readable;
    // Holds are whole samples: at a rate that is not, a held span a fraction of a sample short
    // of the span's length holds all of it.
    const bool spanLimited =
        !synced && static_cast<double>(std::llround(spanSeconds * sampleRate)) > kept;
    const double span = spanLimited ? kept : spanSeconds * sampleRate;
    // Live in Trigger or Free, a frame shows the newest audio: with no new audio on any track shown
    // and nothing else changed, it would be the last frame again, so none is drawn. The page asks
    // at display rate, also when the transport is stopped or the host has stopped processing.
    const bool liveSeconds = !synced && !freeze.frozen();
    // Where a free-running window, or Auto's untriggered fallback, ends: the paced edge, which
    // moves evenly between blocks, or the newest sample where pacing does not apply (short spans,
    // whose whole trace is new every frame anyway; before the block clock locks; offline).
    const std::uint64_t newest = engine.captureRing().endIndex();
    pacing.observe(liveRate);
    const bool paceable = liveSeconds && span >= protocol::kPacedSpanMinimumSeconds * sampleRate;
    std::uint64_t edge = newest;
    if (paceable) {
        edge = pacing.edge(newest);
    } else if (liveSeconds) {
        edge = pacing.showNewest(newest);
    }
    // A free-running window, or Auto drawing untriggered, is new when its edge moved; a triggered
    // window only with new audio, so no work is done between blocks.
    const bool followsEdge =
        freeRunning || (settings.enumValue<protocol::TriggerMode>(SettingId::kTriggerMode) ==
                            protocol::TriggerMode::kAuto &&
                        lastShown && !lastShown->triggered && !lastShown->synced);
    if (liveSeconds) {
        liveEnds.clear();
        liveEnds.push_back(followsEdge ? edge : newest);
        if (multi) {
            for (const std::uint64_t serial : lanes.order()) {
                liveEnds.push_back(lanes.lane(serial).engine->captureRing().endIndex());
            }
        }
    }
    const bool newAudio = !liveSeconds || liveEnds != lastLiveEnds;
    const bool newFormat = !freeze.frozen() && formatsChanged(multi);
    // Other lanes, or other tracks compared, change the frame too. A match still to search does
    // only when its search can run: live with the transport playing, searches are spaced by audio,
    // so without new audio none would, and the frame drawn would be the same; and not while
    // another runs. Gains not measured for what is shown do, to begin measuring them.
    const std::uint32_t laneSetId = multi ? lanes.laneSet().id : 0;
    const bool inputs = inputsChanged(settings, command, laneSetId) || newFormat;
    resultsOnly = !inputs && (freeze.frozen() || !newAudio);
    bool changed = inputs || (compare.comparing() && compare.wantsFrame(newAudio));
    // A search or gains running over frames go on whatever arrives, but change what is shown only
    // when one ends: until then they are stepped without drawing the same frame again.
    if (!changed && compare.comparing() && compare.working()) {
        changed = compare.stepSpreadWork(liveRate);
    }
    if (liveSeconds && !changed && !newAudio && lastShown && !lastShown->synced) {
        return false;
    }

    Window window{.span = span, .freeRunning = freeRunning, .limited = spanLimited};
    auto sampleCount = static_cast<std::uint64_t>(std::llround(span));
    bool freezeAfterRender = false;
    const SampleSource* source =
        freeze.frozen() ? static_cast<const SampleSource*>(&freeze.hold()) : &engine.captureRing();

    if (synced) {
        // Tempo-synced sweep. Live, the capture's new samples are placed. Frozen, the sweep stays
        // as it is: a shorter span is cropped from it, and a longer one rebuilt from the held
        // audio, stepping down if it does not fit.
        const CaptureRing& ring = engine.captureRing();
        // Live, the sweep and its playhead reach the paced edge, so they move evenly between
        // blocks and no audio newer than the playhead shows in the dimmed previous cycle.
        const std::uint64_t end =
            freeze.frozen()
                ? freeze.end()
                : pacing.sweepEdge(settings.enumValue<protocol::BeatSpan>(SettingId::kBeatSpan));
        if (!changed && end == lastEnd) {
            return false;
        }
        const auto beatSpan = settings.enumValue<protocol::BeatSpan>(SettingId::kBeatSpan);
        const int channels = engine.inputChannels();
        SweepWindow sweep;
        if (freeze.frozen()) {
            const auto frozen = frozenSweep(freeze.stamp(), freeze.end(), sampleRate, beatSpan,
                                            imageWindow, image.length());
            if (!frozen) {
                return false;
            }
            if (frozen->rebuild) {
                if (!image.update(freeze.hold(), frozen->window, true, channels)) {
                    return false;
                }
                imageWindow = frozen->window;
            } else {
                const auto count = static_cast<double>(image.length());
                // Every channel held, as the image holds: the view picks none.
                showHeldPart(image, freeze.hold(), freeze.stamp(), freeze.end(), sampleRate,
                             beatSpan, channels, ChannelView::kMid,
                             static_cast<std::uint64_t>(std::llround(frozen->start * count)),
                             static_cast<std::uint64_t>(std::llround(frozen->end * count)));
            }
            sweep = frozen->window;
            window.subStart = frozen->start;
            window.subEnd = frozen->end;
        } else {
            const auto placeIn = [&](const SweepWindow& placed) {
                return image.update(ring, placed, false, channels);
            };
            const auto live =
                placer.windowTo(image, ring, engine.timeline(), end, engine.timeline().latest(),
                                sampleRate, beatSpan, true, placeIn);
            if (!live || !placeIn(*live)) {
                return false;
            }
            imageWindow = live;
            placedSpan = beatSpan;
            sweep = *live;
        }
        source = &image;
        window.start = 0.0;
        window.span = static_cast<double>(image.length());
        window.freeRunning = false;
        window.synced = true;
        window.limited = sweep.limited;
        window.partial = !(image.complete() || image.partComplete());
        window.cursor = sweep.cursor;
        window.cycleStart = sweep.cycleStart;
        window.spanQuarterNotes = sweep.spanQuarterNotes;
        window.barQuarterNotes = sweep.barQuarterNotes;
        window.cycleSeconds = sweep.cycleSeconds;
        sampleCount = image.length();
        lastEnd = end;

    } else if (freeze.frozen()) {
        if (!changed) {
            return false;
        }
        // Keep the trigger point (triggered) or the right edge (free-running) of the last live
        // window where it was, so changing the scale while frozen zooms around it. A free-running
        // live window has no trigger point: Trigger chosen while frozen shows its span ending at
        // that window's right edge, as a live switch shows the newest span. A Beats sweep's
        // window is a place in the sweep, not in the capture: frozen from Beats, the view ends at
        // the newest audio held, as when frozen before any live frame. The trigger point stays
        // where the Position puts it, unless too little is held after it; an untriggered view
        // counts time from the Position, wherever that leaves it.
        const double position = settings.value(SettingId::kTriggerPosition);
        const auto held = static_cast<double>(freeze.hold().endIndex());
        const std::optional<Window> live =
            lastLive && !lastLive->synced ? lastLive : std::optional<Window>{};
        const double rightEdge = live && live->freeRunning ? live->edge
                                 : live                    ? live->start + live->span
                                                           : held;
        const bool fromEdge = !live || freeRunning || live->freeRunning;
        const double anchor = fromEdge ? rightEdge : live->zero;
        const double anchorOffset = fromEdge ? span : position * span;
        const double latestStart = held - span;
        // A view pans back through the newest frozenHoldSeconds held. The hold reaches a little
        // further (kSecondsFreezeSeconds), so the unpanned window, which may end a paced delay
        // before the newest audio, is never moved forward to fit.
        const auto heldStart = static_cast<double>(freeze.hold().beginIndex());
        const double earliestStart = std::max(
            heldStart,
            held - static_cast<double>(std::llround(protocol::kFrozenHoldSeconds * sampleRate)));
        const double unpanned = anchor - anchorOffset;
        const double lowest = std::max(heldStart, std::min(earliestStart, unpanned));
        const double highest = std::max(lowest, latestStart);
        // The pan counts back from where the span is placed, so all of its reach moves the view.
        window.placedStart = std::clamp(unpanned, lowest, highest);
        window.start =
            std::clamp(window.placedStart - command.panSeconds * sampleRate, lowest, highest);
        // The UI keeps its pan within this, so it never asks for more than is held.
        window.panReach = std::max(0.0, (window.placedStart - earliestStart) / sampleRate);
        window.triggered = live && live->triggered;
        window.zero = freeRunning        ? std::numeric_limits<double>::quiet_NaN()
                      : window.triggered ? anchor
                                         : window.placedStart + position * span;
    } else if (freeRunning) {
        const std::uint64_t end = edge;
        const auto spanSamples = static_cast<std::uint64_t>(std::llround(span));
        const auto visibleSamples = std::max<std::uint64_t>(
            1,
            static_cast<std::uint64_t>(std::llround((command.viewEnd - command.viewStart) * span)));
        window.edge = static_cast<double>(end);
        if (visibleSamples <= command.columns) {
            // Raw samples: the view of the whole span, as a triggered window crops it, read with
            // a sample beyond each edge so the trace reaches past the screen's edges. Only those
            // are read: the edge moves every frame, and the span may be seconds long.
            const std::uint64_t count = std::min(spanSamples, end);
            const auto wholeStart = static_cast<double>(end - count);
            const double from = wholeStart + command.viewStart * static_cast<double>(count);
            const double to = wholeStart + command.viewEnd * static_cast<double>(count);
            // The neighbours for the wave between the samples are read past these, from the
            // audio around the window, as for any window (cropOf): before the span's start, and
            // past the paced edge as far as the capture (or the hold) has the audio.
            const double first = std::max(wholeStart, std::floor(from) - 1.0);
            const std::uint64_t held = std::max(end, source->endIndex());
            const double last = std::min(static_cast<double>(held), std::ceil(to) + 2.0);
            sampleCount = static_cast<std::uint64_t>(std::max(0.0, last - first));
            window.start = first;
            if (sampleCount > 0) {
                window.cropStart = (from - first) / static_cast<double>(sampleCount);
                window.cropEnd = (to - first) / static_cast<double>(sampleCount);
            }
            window.visiblePart = true;
        } else {
            // Columns: the window covers only the visible part, on a grid of its own, so its
            // columns keep fixed sample boundaries and do not shimmer; readouts still cover the
            // whole span.
            const std::uint64_t hidden = std::min<std::uint64_t>(
                end, static_cast<std::uint64_t>(std::llround((1.0 - command.viewEnd) * span)));
            const FreeWindow shown = freeWindow(end - hidden, visibleSamples, command.columns);
            window.start = static_cast<double>(shown.start);
            window.visiblePart = true;
            window.onGrid = shown.onGrid;
            window.grid = {.spanSamples = visibleSamples, .columns = command.columns};
            window.firstColumn = shown.firstColumn;
            window.cropStart = 0.0;
            window.cropEnd = 1.0;
            sampleCount = shown.sampleCount;
        }
    } else {
        const CaptureRing& ring = engine.captureRing();
        const double timeout = kAutoTimeoutSeconds * sampleRate;
        const auto [first, end] =
            TriggerState::searchRegion(ring.beginIndex(), ring.endIndex(), span, timeout);
        triggerSamples.resize(static_cast<std::size_t>(end - first));
        scratch.resize(std::max(scratch.size(), triggerSamples.size()));
        const ChannelView triggerView = triggerViewFor(settings, multi);
        if (!counted.readSamples(ring, engine.inputChannels(), triggerView, first, triggerSamples,
                                 scratch)) {
            return false;
        }
        const TriggerDecision decision = trigger.decide(
            triggerSamples, first, span, timeout, triggerParameters(settings, sampleRate),
            settings.enumValue<protocol::TriggerMode>(SettingId::kTriggerMode));
        if (decision.action == TriggerDecision::Action::kHold && lastShown &&
            (lastShown->synced || lastShown->freeRunning)) {
            // Just switched from Beats, or from a free-running window: the last window was a
            // place in a sweep, or another kind of window. Show the newest span, untriggered,
            // then wait for a trigger from there.
            window.start = static_cast<double>(end) - span;
        } else if (decision.action == TriggerDecision::Action::kHold) {
            if (!changed || !lastShown) {
                return false;
            }
            // A held trace keeps its trigger point; a new Position applies from the next trigger.
            window.start = lastShown->start;
            window.triggered = lastShown->triggered;
            window.zero = lastShown->zero;
        } else {
            // Auto drawing untriggered shows the newest span, ending at the paced edge.
            window.start =
                decision.triggered ? decision.windowStart : static_cast<double>(edge) - span;
            window.triggered = decision.triggered;
            window.zero =
                decision.triggered ? decision.trigger : std::numeric_limits<double>::quiet_NaN();
            freezeAfterRender = decision.freeze;
        }
        // An untriggered window counts time from the Position, whatever it and the span are now.
        if (!window.triggered) {
            window.zero = window.start + settings.value(SettingId::kTriggerPosition) * span;
        }
        window.placedStart = window.start;
    }

    window.viewStart = command.viewStart;
    window.viewEnd = command.viewEnd;
    if (!window.visiblePart) {
        const double shown = window.subEnd - window.subStart;
        window.cropStart = window.subStart + command.viewStart * shown;
        window.cropEnd = window.subStart + command.viewEnd * shown;
    }
    if (multi
            ? !laneFrames.renderWindow(*source, window, sampleCount, sampleRate, settings, command,
                                       frame)
            : !render(*source, settings, sampleRate, window, sampleCount, command.columns, frame)) {
        return false;
    }
    if (!freeze.frozen()) {
        lastLive = window;
        lastLiveEnds = liveEnds;
        lastLiveFormats = liveFormats;
        // For benchmarks: where a moving frame's right edge stood (a sweep's playhead in Beats).
        if (window.freeRunning || window.synced) {
            engine.recordEdge({.nanos = pacing.nanos(),
                               .edge = window.synced ? lastEnd : edge,
                               .newest = engine.captureRing().endIndex()});
        }
    }
    lastShown = window;
    rememberInputs(settings, command, laneSetId);
    if (freezeAfterRender) {
        freeze.capture(sampleRate);
        lastInputs->frozen = freeze.frozen(); // The frame just sent already shows the held window.
    }
    return true;
}

bool Analyzer::Impl::render(const SampleSource& source, const Settings& settings, double sampleRate,
                            const Window& window, std::uint64_t sampleCount, std::size_t columns,
                            std::vector<std::byte>& frame)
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
    header.triggerView = triggerViewFor(settings, false);
    const bool rolling = window.freeRunning && window.onGrid && !window.synced &&
                         window.cropStart == 0.0 && window.cropEnd == 1.0;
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
        if (!TrackReadouts::metered(frameSettings)) {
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
    if (readouts.due(end, readoutView, shown, frameSettings, freeze.frozen())) {
        const auto [shownFirst, shownEnd] = meterRange(crop, static_cast<std::size_t>(sampleCount));
        if (synced && TrackReadouts::metered(frameSettings)) {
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
                                                  frameSettings),
                           end, readoutView, shown);
        }
    }
    readouts.apply(header, frameSettings, freeze.frozen());

    encodeFrame(header, body.data, frame);
    return true;
}

// The tracks of the multi-track view (Lanes::select), and whether this frame compares them.
std::uint64_t Analyzer::Impl::selectLanes(const Settings& settings)
{
    const std::uint64_t own = lanes.select(settings);
    // Compare takes every track shown, this one as the reference; with no other there is nothing
    // to compare.
    compare.setComparing(compareShown(settings) && lanes.order().size() > 1);
    return own;
}

void Analyzer::Impl::setShown(const std::vector<std::uint64_t>& ids)
{
    lanes.setShown(ids);
}

ChannelView Analyzer::Impl::triggerViewFor(const Settings& settings, bool multi) const
{
    // The multi-track view shows each track's lane channel, and triggers on this track's.
    if (multi) {
        return lanes.ownLaneView(settings);
    }
    return effectiveTriggerSource(
        settings.enumValue<ChannelView>(SettingId::kTriggerSource),
        effectiveViews(static_cast<std::uint8_t>(settings.value(SettingId::kChannelViews)),
                       engine.inputChannels()));
}

// Live, the channel count and sample rate of this track and of each lane shown, against those
// of the last frame drawn live: a track turning mono, or a new sample rate with the same capture
// size, changes what a frame shows though no audio is new and no setting changed.
bool Analyzer::Impl::formatsChanged(bool multi)
{
    liveFormats.clear();
    const auto add = [&](const Engine& source) {
        liveFormats.push_back(static_cast<std::uint64_t>(source.inputChannels()));
        liveFormats.push_back(std::bit_cast<std::uint64_t>(source.sampleRate()));
    };
    add(engine);
    if (multi) {
        for (const std::uint64_t serial : lanes.order()) {
            add(*lanes.lane(serial).engine);
        }
    }
    return liveFormats != lastLiveFormats;
}

// Whether anything that decides a frame, other than new audio, differs from the last frame's, and
// recording them once a frame is made: one value for every mode and time base (FrameInputs), so
// that a new input is never missed in one of them.
analysis::FrameInputs Analyzer::Impl::inputsOf(const Settings& settings, const Commands& command,
                                               std::uint32_t laneSetId) const
{
    return {.settings = settings,
            .columns = command.columns,
            .panSeconds = command.panSeconds,
            .frozen = freeze.frozen(),
            .viewStart = command.viewStart,
            .viewEnd = command.viewEnd,
            .laneSet = laneSetId,
            .previewFix = command.previewFix,
            .redraws = command.redraws};
}

void Analyzer::Impl::rememberInputs(const Settings& settings, const Commands& command,
                                    std::uint32_t laneSetId)
{
    lastInputs = inputsOf(settings, command, laneSetId);
}

bool Analyzer::Impl::inputsChanged(const Settings& settings, const Commands& command,
                                   std::uint32_t laneSetId) const
{
    return lastInputs != inputsOf(settings, command, laneSetId);
}

void Analyzer::Impl::advance()
{
    // The block clock sees every block's stamp it can, also between frames.
    pacing.observe(engine.sampleRate());
    const Settings settings = engine.settings().get();
    if (freeze.resuming()) {
        // Unfreezes through setFrozen, whose command the next frame takes.
        Commands untaken;
        freeze.resume(settings, untaken);
    }
    const bool synced =
        settings.enumValue<protocol::TimeBase>(SettingId::kTimeBase) == protocol::TimeBase::kBeats;
    if (freeze.frozen() || !synced) {
        return; // Frozen sweeps stay as they are; windows are placed when a frame is made.
    }
    const auto beatSpan = settings.enumValue<protocol::BeatSpan>(SettingId::kBeatSpan);
    const bool multi = settings.enumValue<protocol::DisplayMode>(SettingId::kDisplayMode) !=
                       protocol::DisplayMode::kSingle;
    if (multi) {
        selectLanes(settings);
    }
    // Between frames, the sweeps are placed only as audio arrives, so none leaves the capture
    // unplaced. The paced edge moves on every step, and each frame places them up to it.
    std::uint64_t captured = engine.captureRing().endIndex();
    if (multi) {
        captured = 0;
        for (const auto& [serial, lane] : lanes) {
            captured += lane->engine->captureRing().endIndex();
        }
    }
    if (std::exchange(advancedCaptured, captured) == captured) {
        return;
    }
    if (multi) {
        lanesPlaced =
            lanes.place(settings, beatSpan, !lastInputs || settings != lastInputs->settings) ||
            lanesPlaced;
        return;
    }
    const CaptureRing& ring = engine.captureRing();
    const std::uint64_t end = pacing.sweepEdge(beatSpan);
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

// The multi-track view in Beats mode: one lane per track shown, each the track's lane
// channel as a persistent sweep on its own musical clock, so that lanes line up on bar lines. While
// frozen the lanes are not updated, so all of them hold the same moment.
bool Analyzer::Impl::produceLanes(const Settings& settings, const Commands& command,
                                  std::vector<std::byte>& frame)
{
    const std::uint64_t ownSerial = selectLanes(settings);
    const std::uint32_t laneSetId = lanes.laneSet().id;

    if (image.length() > 0) {
        image.clear(); // Single mode's sweep is not needed here; free its memory.
        imageWindow.reset();
    }
    const auto beatSpan = settings.enumValue<protocol::BeatSpan>(SettingId::kBeatSpan);
    const Lane& own = lanes.lane(ownSerial);
    const ChannelView channel = Lanes::laneChannel(settings);

    // Live, each lane follows its own capture and clock, and only new audio is placed. Frozen,
    // the lanes stay as they are; the own lane decides, as in Single mode, whether a span is
    // cropped from them or rebuilt from each lane's held audio.
    bool fresh = false;
    std::optional<SweepWindow> shown;
    double subStart = 0.0;
    double subEnd = 1.0;
    const bool placedBefore = std::exchange(lanesPlaced, false);
    if (!freeze.frozen()) {
        fresh = lanes.place(settings, beatSpan, !lastInputs || settings != lastInputs->settings) ||
                placedBefore;
        shown = own.window;
    } else if (own.hold.held()) {
        // A channel chosen while frozen: each lane is drawn again from its hold, this track's
        // first, where the hold shows it, over the window it was drawn with; another track's
        // lane held in another channel is empty, and drawn again if that channel comes back.
        std::vector<std::uint64_t> byOwn{ownSerial};
        std::ranges::copy_if(lanes.order(), std::back_inserter(byOwn),
                             [&](std::uint64_t serial) { return serial != ownSerial; });
        const std::uint64_t ownLength = own.image.length();
        for (const std::uint64_t serial : byOwn) {
            Lane& lane = lanes.lane(serial);
            const ChannelView view = Lanes::laneView(lane, channel);
            // A lane that stays, as a mono track's, is drawn again too when this track's was
            // redrawn at another length, as after a tempo change too small to resize the sweep.
            const bool resized = serial != ownSerial && own.image.length() != ownLength &&
                                 lane.image.length() > 0 && lane.window &&
                                 lane.image.length() != lanes.sharedLength(serial, *lane.window);
            if (!lane.window || (lane.image.view() == view && !resized)) {
                continue;
            }
            if (!lane.hold.held() || !lane.hold.shows(view)) {
                // Emptied once: an empty image holds no view, and stays empty.
                if (lane.image.length() > 0) {
                    lane.image.clear();
                    fresh = true;
                }
            } else {
                (void)lane.image.update(lane.hold, *lane.window, true, lane.hold.channels(),
                                        lanes.sharedLength(serial, *lane.window), view);
                fresh = true;
            }
        }
        const auto frozen =
            frozenSweep(own.hold.clock(), own.hold.endIndex(), own.hold.sampleRate(), beatSpan,
                        own.window, own.image.length());
        if (frozen && frozen->rebuild) {
            std::vector<std::uint64_t> order{ownSerial};
            std::ranges::copy_if(lanes.order(), std::back_inserter(order),
                                 [&](std::uint64_t serial) { return serial != ownSerial; });
            for (const std::uint64_t serial : order) {
                Lane& lane = lanes.lane(serial);
                const LaneHold& laneHold = lane.hold;
                const auto held =
                    laneHold.held() ? sweepWindow(laneHold.clock(), laneHold.endIndex(),
                                                  laneHold.sampleRate(), beatSpan, kMaxSweepSamples)
                                    : std::nullopt;
                const ChannelView view = Lanes::laneView(lane, channel);
                if (held && !laneHold.shows(view)) {
                    // Held in another channel: empty until the display resumes, on this span.
                    lane.image.clear();
                    lane.window = held;
                    fresh = true;
                } else if (held && lane.image.update(laneHold, *held, true, laneHold.channels(),
                                                     lanes.sharedLength(serial, *held), view)) {
                    lane.window = held;
                    fresh = true;
                }
            }
            shown = own.window;
        } else if (frozen) {
            shown = frozen->window;
            subStart = frozen->start;
            subEnd = frozen->end;
            fresh = lanes.showFrozenParts(beatSpan, subStart, subEnd, settings);
        }
    } else {
        shown = own.window;
    }
    if (!shown) {
        return false;
    }

    // Checked whatever else changed, so that the formats drawn are always the ones remembered.
    const bool newFormat = !freeze.frozen() && formatsChanged(true);
    const bool inputs = fresh || newFormat || inputsChanged(settings, command, laneSetId);
    resultsOnly = !inputs;
    bool changed = inputs || (compare.comparing() && compare.searchWaiting());
    // A search running over frames is stepped without drawing until it ends (see produce); sums
    // still being recomputed go on in the frames drawn between searches.
    if (!changed && compare.comparing()) {
        changed = compare.searching() ? compare.stepSpreadWork(engine.sampleRate())
                                      : compare.sumsRefreshing();
    }
    if (!changed) {
        return false;
    }

    laneFrames.drawSweep(settings, command, *shown, subStart, subEnd, laneSetId, frame);
    // A Beats sweep was shown: a later Seconds frame has no window of its own to go on, and a
    // later freeze no live one. A freeze made in Trigger or Free keeps its window, as in Single
    // mode.
    lastShown = Window{.synced = true};
    if (!freeze.frozen()) {
        lastLive = lastShown;
    }
    if (!freeze.frozen()) {
        lastLiveFormats = liveFormats;
        // For benchmarks: where this track's playhead stood.
        engine.recordEdge(
            {.nanos = pacing.nanos(), .edge = own.end, .newest = engine.captureRing().endIndex()});
    }
    rememberInputs(settings, command, laneSetId);
    return true;
}

// Single mode's sweep, as the lanes' (see catchUpToHold): drawn up to where the freeze holds the
// audio, on the span it was drawn with.
void Analyzer::Impl::catchUpImageToHold()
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

Analyzer::Analyzer(Engine& engine, const InstanceRegistry& registry)
    : impl(std::make_unique<Impl>(engine, registry))
{}

Analyzer::~Analyzer() = default;

void Analyzer::setColumns(std::size_t columns)
{
    impl->inbox.setColumns(columns);
}

void Analyzer::setFrozen(bool frozen)
{
    impl->inbox.setFrozen(frozen);
}

void Analyzer::setPan(double seconds)
{
    impl->inbox.setPan(seconds);
}

void Analyzer::arm()
{
    impl->inbox.arm();
}

void Analyzer::setView(double start, double end)
{
    impl->inbox.setView(start, end);
}

void Analyzer::setShown(const std::vector<std::uint64_t>& ids)
{
    impl->setShown(ids);
}

void Analyzer::setPreviewFix(bool on)
{
    impl->inbox.setPreviewFix(on);
}

void Analyzer::redraw()
{
    impl->inbox.redraw();
}

void Analyzer::setClock(Clock clock)
{
    impl->setClock(std::move(clock));
}

bool Analyzer::produce(std::vector<std::byte>& frame)
{
    return impl->produce(frame);
}

void Analyzer::advance()
{
    impl->advance();
}

LaneSet Analyzer::laneSet() const
{
    return impl->laneSet();
}

TrackList Analyzer::trackList() const
{
    return impl->trackList();
}

const AnalysisWork& Analyzer::work() const
{
    return impl->work();
}

} // namespace orizon::engine
