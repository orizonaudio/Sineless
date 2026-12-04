#pragma once

#include "analyzer/CommandInbox.h"
#include "analyzer/Pacing.h"
#include "analyzer/SweepPlacer.h"
#include "engine/CaptureRing.h"
#include "engine/Engine.h"
#include "engine/HoldBuffer.h"
#include "engine/Settings.h"
#include "engine/Timeline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace orizon::engine::analysis {

// In Trigger or Free a freeze holds the longest span, which the view can be panned back through.
// The lanes of other tracks hold up to this much more: their captures can run a little ahead of or
// behind this one's, and each must still cover the whole span with the view panned as far back as
// this track's hold allows. What the capture keeps cuts it short above 174.8 kHz with the smallest
// capture, and above 349.5 kHz with the largest: to 0.53 s at 192 and 384 kHz (see
// CaptureRing::capacityFor).
inline constexpr double kLaneMarginSeconds = 1.0;
// Align reads a compared track up to its reach from where this track's audio is, beside the late
// block the margin is there for (the paced edge stands up to twice pacingDelayCapSeconds behind
// the newest audio): both fit in it. At 384 kHz, where the capture leaves 0.53 s, they still do.
static_assert(protocol::kAlignReachSeconds + 2.0 * protocol::kPacingDelayCapSeconds <=
                  std::min(kLaneMarginSeconds, static_cast<double>(CaptureRing::readableLength(
                                                   CaptureRing::kMaximumCapacity)) /
                                                       CaptureRing::kHighestSampleRate -
                                                   HoldBuffer::kHoldSeconds),
              "an aligned read and a late block fit in what a lane's hold keeps beyond the span");

// Samples a freeze holds. In Beats mode, the newest audio the capture can spare (a margin for the
// audio thread, which writes on), so that a longer beat span chosen while frozen has its audio;
// in Trigger or Free, the longest span, and for another track's lane the margin above.
inline std::uint64_t frozenLength(const CaptureRing& ring, double sampleRate, bool synced,
                                  bool lane = false)
{
    const std::uint64_t readable = CaptureRing::readableLength(ring.capacity());
    if (synced) {
        return readable;
    }
    // Never more than the capture can spare while the audio thread writes on. That always covers
    // the hold up to the highest sample rate (see CaptureRing::capacityFor); a lane's margin may
    // be cut short.
    const double seconds = HoldBuffer::kHoldSeconds + (lane ? kLaneMarginSeconds : 0.0);
    return std::min<std::uint64_t>(static_cast<std::uint64_t>(std::llround(seconds * sampleRate)),
                                   readable);
}

// The display's freeze (DESIGN.md 6.3): whether it is frozen, by the page or by Auto-freeze at a
// transport stop, this track's audio as held then with the clock and rate that place it, and the
// wait for the paced playhead before a sweep goes live again.
class Freeze
{
public:
    Freeze(Engine& engine, CommandInbox& inbox, Pacing& pacing, SweepPlacer& placer);

    [[nodiscard]] bool frozen() const { return isFrozen; }
    // This track's audio as held at the freeze.
    [[nodiscard]] const HoldBuffer& hold() const { return holdBuffer; }
    // Tempo sync: the clock and capture end when frozen.
    [[nodiscard]] const MusicalStamp& stamp() const { return frozenStamp; }
    [[nodiscard]] std::uint64_t end() const { return frozenEnd; }
    // The rate the audio held on freeze was recorded at, which places it and gives its times: the
    // host may change the track's while frozen.
    [[nodiscard]] double rate() const { return frozenRate; }

    // Auto-freeze: a transport stop freezes the display, and playing again ends that freeze.
    void followTransport(const Settings& settings, Commands& command);
    // Waiting to resume: moves the paced edge on and unfreezes once it gets there.
    void resume(const Settings& settings, Commands& command);
    [[nodiscard]] bool resuming() const { return resumeAt.has_value(); }
    // Holds this track's audio at `sampleRate`, at least `minimumSamples` of it, up to `holdEnd`
    // (the newest if none), and freezes. False if the audio thread outran the copy: the next step
    // tries again.
    bool capture(double sampleRate, std::uint64_t minimumSamples = 0,
                 std::optional<std::uint64_t> holdEnd = std::nullopt);
    // The page asks for no freeze: live again.
    void release() { isFrozen = false; }

private:
    // Ends a freeze Auto-freeze made, as playing again does.
    void unfreezeAfterStop(Commands& command);

    Engine& engine;
    CommandInbox& inbox;
    Pacing& pacing;
    SweepPlacer& placer;
    HoldBuffer holdBuffer;
    bool isFrozen = false;
    // Auto-freeze: the transport state of the previous step, and whether the current freeze came
    // from a stop (only such a freeze ends when the transport plays again).
    std::optional<bool> lastPlaying;
    bool autoFrozen = false;
    // Auto-freeze in Beats, playing again: the capture index the paced playhead must reach before
    // the view goes live (the newest audio when play was seen), so no frame shows audio from the
    // stop placed on the clock that ran on meanwhile.
    std::optional<std::uint64_t> resumeAt;
    MusicalStamp frozenStamp;
    std::uint64_t frozenEnd = 0;
    double frozenRate = 0.0;
};

} // namespace orizon::engine::analysis
