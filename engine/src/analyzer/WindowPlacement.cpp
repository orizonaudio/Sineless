#include "analyzer/WindowPlacement.h"

#include "analyzer/Crop.h"
#include "engine/FreeRunning.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace orizon::engine::analysis {

using protocol::ChannelView;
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

WindowPlacement::WindowPlacement(Engine& engine, Reads& counted, const Freeze& freeze)
    : engine(engine), counted(counted), freeze(freeze)
{}

Window WindowPlacement::placeFrozen(Window window, const Settings& settings,
                                    const Commands& command, double sampleRate) const
{
    const double span = window.span;
    const bool freeRunning = window.freeRunning;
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
    return window;
}

WindowPlacement::Placed WindowPlacement::placeFreeRunning(Window window, const Commands& command,
                                                          std::uint64_t edge,
                                                          const SampleSource& source)
{
    const double span = window.span;
    std::uint64_t sampleCount = 0;
    const std::uint64_t end = edge;
    const auto spanSamples = static_cast<std::uint64_t>(std::llround(span));
    const auto visibleSamples = std::max<std::uint64_t>(
        1, static_cast<std::uint64_t>(std::llround((command.viewEnd - command.viewStart) * span)));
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
        const std::uint64_t held = std::max(end, source.endIndex());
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
    return {.window = window, .sampleCount = sampleCount};
}

std::optional<WindowPlacement::Triggered>
WindowPlacement::placeTriggered(Window window, const Settings& settings, double sampleRate,
                                std::uint64_t edge, ChannelView triggerView, bool changed)
{
    const double span = window.span;
    bool freezeAfter = false;
    const CaptureRing& ring = engine.captureRing();
    const double timeout = kAutoTimeoutSeconds * sampleRate;
    const auto [first, end] =
        TriggerState::searchRegion(ring.beginIndex(), ring.endIndex(), span, timeout);
    triggerSamples.resize(static_cast<std::size_t>(end - first));
    scratch.resize(std::max(scratch.size(), triggerSamples.size()));
    if (!counted.readSamples(ring, engine.inputChannels(), triggerView, first, triggerSamples,
                             scratch)) {
        return std::nullopt;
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
            return std::nullopt;
        }
        // A held trace keeps its trigger point; a new Position applies from the next trigger.
        window.start = lastShown->start;
        window.triggered = lastShown->triggered;
        window.zero = lastShown->zero;
    } else {
        // Auto drawing untriggered shows the newest span, ending at the paced edge.
        window.start = decision.triggered ? decision.windowStart : static_cast<double>(edge) - span;
        window.triggered = decision.triggered;
        window.zero =
            decision.triggered ? decision.trigger : std::numeric_limits<double>::quiet_NaN();
        freezeAfter = decision.freeze;
    }
    // An untriggered window counts time from the Position, whatever it and the span are now.
    if (!window.triggered) {
        window.zero = window.start + settings.value(SettingId::kTriggerPosition) * span;
    }
    window.placedStart = window.start;
    return Triggered{.window = window, .freezeAfter = freezeAfter};
}

} // namespace orizon::engine::analysis
