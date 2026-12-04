#include "analyzer/Freeze.h"

namespace orizon::engine::analysis {

using protocol::SettingId;

Freeze::Freeze(Engine& engine, CommandInbox& inbox, Pacing& pacing, SweepPlacer& placer)
    : engine(engine), inbox(inbox), pacing(pacing), placer(placer),
      holdBuffer(engine.captureRing().capacity())
{}

void Freeze::followTransport(const Settings& settings, Commands& command)
{
    const bool playing = engine.timeline().latest().playing;
    const bool enabled =
        settings.enumValue<protocol::Toggle>(SettingId::kAutoFreeze) == protocol::Toggle::kOn;
    if (!enabled || !command.frozen) {
        autoFrozen = false;
        resumeAt.reset(); // Unfrozen by hand, or Auto-freeze turned off, while waiting.
    }
    if (enabled && lastPlaying.has_value()) {
        if (*lastPlaying && !playing && !command.frozen) {
            inbox.setFrozen(true);
            command.frozen = true;
            autoFrozen = true;
        } else if (!*lastPlaying && playing && autoFrozen) {
            if (settings.enumValue<protocol::TimeBase>(SettingId::kTimeBase) ==
                protocol::TimeBase::kBeats) {
                // The paced playhead is still in audio from the stop: frozen until it reaches what
                // was played after (resume).
                resumeAt = engine.captureRing().endIndex();
            } else {
                unfreezeAfterStop(command);
            }
        } else if (*lastPlaying && !playing) {
            resumeAt.reset(); // Stopped again while waiting: still frozen, until the next play.
        }
    }
    lastPlaying = playing;
    resume(settings, command);
}

void Freeze::unfreezeAfterStop(Commands& command)
{
    inbox.setFrozen(false);
    command.frozen = false;
    command.panSeconds = 0.0;
    autoFrozen = false;
    resumeAt.reset();
}

void Freeze::resume(const Settings& settings, Commands& command)
{
    if (!resumeAt) {
        return;
    }
    const std::uint64_t until = *resumeAt;
    // The edge moves on while frozen only here: once it reaches audio played after the stop, or
    // is not paced (it is then the newest audio, past it), the view goes live.
    const std::uint64_t edge =
        pacing.sweepEdge(settings.enumValue<protocol::BeatSpan>(SettingId::kBeatSpan));
    if (!pacing.paced() || edge >= until) {
        unfreezeAfterStop(command);
    }
}

bool Freeze::capture(double sampleRate, std::uint64_t minimumSamples,
                     std::optional<std::uint64_t> holdEnd)
{
    holdBuffer.resize(
        engine.captureRing().capacity()); // The rate may have changed since it opened.
    frozenStamp = engine.timeline().latest();
    frozenRate = sampleRate;
    const auto length = std::max<std::uint64_t>(holdBuffer.holdLength(sampleRate), minimumSamples);
    if (!holdBuffer.capture(engine.captureRing(), static_cast<std::size_t>(length), holdEnd)) {
        return false; // The writer outran the copy; try again on the next step.
    }
    frozenEnd = holdBuffer.endIndex();
    frozenStamp = placer.clockAt(engine.timeline(), frozenEnd, frozenStamp);
    isFrozen = true;
    inbox.setFrozen(true); // Single mode freezes on its own; keep the command in step.
    return true;
}

} // namespace orizon::engine::analysis
