#pragma once

#include "engine/Analyzer.h"
#include "engine/SampleSource.h"
#include "engine/Sweep.h"
#include "engine/SweepImage.h"
#include "engine/Timeline.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>

namespace orizon::engine::analysis {

// Frozen, positions [first, last) of `image` cropped for a shorter span: when the image is still
// filling in (rebuilt for a span longer than the hold, or begun partway through a cycle), that
// span rebuilt from the audio `held` up to `heldEnd`, which may cover more of it, is shown there
// instead, beside the image, which stays as it is for when the crop ends; otherwise nothing is.
// True if what is shown changed.
bool showHeldPart(SweepImage& image, const SampleSource& held, const MusicalStamp& clock,
                  std::uint64_t heldEnd, double sampleRate, protocol::BeatSpan span,
                  int inputChannels, protocol::ChannelView view, std::uint64_t first,
                  std::uint64_t last);

// Places a sweep's new audio by the position it was played at. Positions come from the timeline's
// records, made where the audio thread saw them, so audio placed a delay behind the newest is
// placed by the position it was played at, whatever this sweep was doing when it arrived (frozen,
// in Trigger or Free, in the other display mode): a transport jump (a loop, a relocation, stop and
// start) moves the sweep only when the playhead reaches it, and never moves audio played before it
// (FR-9.2). One function for every sweep: Single's and each lane's, live and catching up to a
// freeze.
class SweepPlacer
{
public:
    // `work` counts each placement of new audio (AnalysisWork::sweepUpdates).
    explicit SweepPlacer(AnalysisWork& work);

    // The window to place `image`'s audio up to `end` of `source` with, at `sampleRate` over
    // `span`; none if no sweep fits. Its audio since it was last placed (never from before what
    // the source holds: a fresh image would otherwise replay every record kept, for audio long
    // gone) is first placed part by part through `placeIn(window)`, up to each change of position
    // `timeline` recorded; `fallback` is the position before any record. The caller places the
    // window returned, as its image takes one. `live` counts that last placement too, as the
    // placements of a live sweep are counted; catching up to a freeze does not.
    template <typename PlaceIn>
    std::optional<SweepWindow> windowTo(const SweepImage& image, const SampleSource& source,
                                        const Timeline& timeline, std::uint64_t end,
                                        const MusicalStamp& fallback, double sampleRate,
                                        protocol::BeatSpan span, bool live, const PlaceIn& placeIn)
    {
        const auto placeBefore = [&](const MusicalStamp& previous, std::uint64_t until) {
            if (const auto before =
                    sweepWindow(previous, until, sampleRate, span, kMaxSweepSamples)) {
                ++work.sweepUpdates;
                (void)placeIn(*before);
            }
        };
        const auto window = sweepWindow(
            placeThroughChanges(timeline, std::max(image.placedTo(), source.beginIndex()), end,
                                fallback, placeBefore),
            end, sampleRate, span, kMaxSweepSamples);
        if (live) {
            ++work.sweepUpdates;
        }
        return window;
    }

    // The position to place a hold ending at `end` by: the one in effect there when a change was
    // recorded after it (a jump still ahead of the playhead), `fallback` (the newest) otherwise.
    MusicalStamp clockAt(const Timeline& timeline, std::uint64_t end, const MusicalStamp& fallback);

private:
    // The position to place a sweep's audio up to `to` by. Its audio from `from` (where it was
    // placed last) on is placed first part by part, by `placeBefore` up to each recorded change,
    // by the position it was played at (Timeline::positionsSince); `fallback` before any record.
    MusicalStamp
    placeThroughChanges(const Timeline& timeline, std::uint64_t from, std::uint64_t to,
                        const MusicalStamp& fallback,
                        const std::function<void(const MusicalStamp&, std::uint64_t)>& placeBefore);

    AnalysisWork& work;
    std::array<MusicalStamp, Timeline::kPositionChanges> positions; // placeThroughChanges' copy.
};

} // namespace orizon::engine::analysis
