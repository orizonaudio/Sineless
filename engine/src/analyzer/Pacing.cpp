#include "analyzer/Pacing.h"

#include "engine/MonotonicClock.h"
#include "engine/Sweep.h"

#include <utility>

namespace orizon::engine::analysis {

Pacing::Pacing(const Engine& engine) : engine(engine), clockNanos(monotonicNanos) {}

void Pacing::setClock(std::function<std::uint64_t()> clock)
{
    clockNanos = std::move(clock);
}

void Pacing::observe(double sampleRate)
{
    pacedEdge.observe(engine.blockStamp().latest(), sampleRate);
}

std::uint64_t Pacing::edge(std::uint64_t newest)
{
    return pacedEdge.edge(clockNanos(), newest, protocol::kPacingDelayCapSeconds);
}

std::uint64_t Pacing::showNewest(std::uint64_t newest)
{
    return pacedEdge.showNewest(clockNanos(), newest);
}

// Where this track's live sweep is placed to: its paced edge, which moves evenly between blocks a
// delay behind the newest audio (the newest sample while pacing does not apply).
std::uint64_t Pacing::sweepEdge(protocol::BeatSpan span)
{
    observe(engine.sampleRate());
    const std::uint64_t newest = engine.captureRing().endIndex();
    // A sweep shorter than pacedSpanMinimumSeconds is new across its width every frame: shown at
    // the newest audio, as a short Seconds span is.
    const MusicalStamp stamp = engine.timeline().latest();
    const double seconds =
        beatSpanQuarterNotes(span, Timeline::barQuarterNotes(stamp)) * 60.0 / stamp.tempo;
    if (seconds < protocol::kPacedSpanMinimumSeconds) {
        return showNewest(newest);
    }
    return edge(newest);
}

} // namespace orizon::engine::analysis
