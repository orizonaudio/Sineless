#include "analyzer/SweepPlacer.h"

namespace orizon::engine::analysis {

SweepPlacer::SweepPlacer(AnalysisWork& work) : work(work) {}

// Positions come from the timeline's records, made where the audio thread saw them, so audio
// placed a delay behind the newest is placed by the position it was played at, whatever this
// sweep was doing when it arrived (frozen, in Trigger or Free, in the other display mode): a
// transport jump (a loop, a relocation, stop and start) moves the sweep only when the playhead
// reaches it, and never moves audio played before it (FR-9.2). Callers start no earlier than the
// source's oldest sample: a fresh image would otherwise replay every record kept, for audio long
// gone.
MusicalStamp SweepPlacer::placeThroughChanges(
    const Timeline& timeline, std::uint64_t from, std::uint64_t to, const MusicalStamp& fallback,
    const std::function<void(const MusicalStamp&, std::uint64_t)>& placeBefore)
{
    const std::size_t count = timeline.positionsSince(from, positions);
    if (count == 0) {
        return fallback;
    }
    std::size_t current = 0;
    for (std::size_t next = 1; next < count && positions[next].sampleIndex <= to; ++next) {
        if (positions[next].sampleIndex > from) {
            placeBefore(positions[current], positions[next].sampleIndex);
        }
        current = next;
    }
    return positions[current];
}

MusicalStamp SweepPlacer::clockAt(const Timeline& timeline, std::uint64_t end,
                                  const MusicalStamp& fallback)
{
    // The one in effect at `end` comes first, then each recorded after it. With none after, the
    // newest position places the hold as well (and as before, to the last rounding).
    return timeline.positionsSince(end, positions) >= 2 ? positions[0] : fallback;
}

// Frozen, positions [first, last) of `image` cropped for a shorter span: when the image is still
// filling in (rebuilt for a span longer than the hold, or begun partway through a cycle), that
// span rebuilt from the audio `held` up to `heldEnd`, which may cover more of it, is shown there
// instead, beside the image, which stays as it is for when the crop ends; otherwise nothing is.
// True if what is shown changed.
bool showHeldPart(SweepImage& image, const SampleSource& held, const MusicalStamp& clock,
                  std::uint64_t heldEnd, double sampleRate, protocol::BeatSpan span,
                  int inputChannels, protocol::ChannelView view, std::uint64_t first,
                  std::uint64_t last)
{
    const bool cropped = last > first && (first > 0 || last < image.length());
    if (!cropped || image.complete()) {
        const bool had = image.hasPart();
        image.clearPart();
        return had;
    }
    if (image.showsPart(first, last - first)) {
        return false;
    }
    const auto window = sweepWindow(clock, heldEnd, sampleRate, span, kMaxSweepSamples);
    SweepImage part(image.channels());
    if (!window || !part.update(held, *window, true, inputChannels, last - first, view)) {
        const bool had = image.hasPart();
        image.clearPart();
        return had;
    }
    image.showPart(part, first);
    return true;
}

} // namespace orizon::engine::analysis
