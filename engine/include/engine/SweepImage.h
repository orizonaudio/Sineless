#pragma once

#include "engine/CaptureRing.h"
#include "engine/SampleSource.h"
#include "engine/Sweep.h"
#include "protocol/Protocol.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace orizon::engine {

// The screen of a tempo-synced sweep, sample by sample, as on a sweeping scope: each position
// keeps what was drawn there until the playhead passes it again. Only samples that arrived since
// the last update are placed, where the musical clock puts them now, so a jump of the host
// transport (stop and play, a loop, a relocation) leaves earlier drawing in place. A sweep longer
// than what the source holds starts from what it holds and fills in as the playhead goes round.
//
// Holds the captured channels or, with one channel, one view of them (a lane's channel): all a
// lane needs, at half the memory. Read through SampleSource in screen order: index 0 is the left
// edge. Used only by the analysis worker; it allocates when the sweep length grows.
class SweepImage final : public SampleSource
{
public:
    // `channels`: the captured channels (CaptureRing::kMaxChannels), or 1 for one view of them.
    explicit SweepImage(int channels = CaptureRing::kMaxChannels);

    // Places the samples of `window` from `source` that are not on screen yet, as far as the
    // source still holds them: all of them when the length changed (beyond what a tempo change
    // moves it, see sweepLengthsSimilar), `rebuild` is set, or the image is asked for another view
    // than it was placed for. A one-channel image holds `view` of `inputChannels` source
    // channels: the caller names the view as read (L for a mono track), so that a view that reads
    // the same samples keeps the image. An image of the captured channels holds every view, and
    // is placed again for another one all the same, so that its changes name the whole sweep to
    // whoever keeps columns or levels of the view shown (this track's lane; Single's sweep is
    // always asked for the same one). A rebuilt image holds `length`
    // samples, the window's own count unless given (it must be similar to it). False if the source
    // overwrote samples during the copy; the image is then rebuilt on the next update.
    bool update(const SampleSource& source, const SweepWindow& window, bool rebuild,
                int inputChannels = CaptureRing::kMaxChannels, std::uint64_t length = 0,
                protocol::ChannelView view = protocol::ChannelView::kMid);
    // Forgets the sweep and frees its memory.
    void clear();

    // Shows `part`, a sweep of the same channels, over positions [first, first + its length)
    // instead of the image's own samples, which are kept: for a span cropped from a frozen image
    // that is still filling in, rebuilt from the held audio, which may cover more of it. Until
    // clearPart() or the next update().
    void showPart(const SweepImage& part, std::uint64_t first);
    void clearPart();
    [[nodiscard]] bool hasPart() const { return partCount > 0; }
    // Whether the part shown was complete: a crop that shows only it is whole.
    [[nodiscard]] bool partComplete() const { return partCount > 0 && partWhole; }
    // Whether a part of `length` samples is shown from position `first`.
    [[nodiscard]] bool showsPart(std::uint64_t first, std::uint64_t length) const
    {
        return partCount > 0 && partFirst == first && partCount == length;
    }

    [[nodiscard]] std::uint64_t length() const { return count; }
    // One past the newest source sample placed: where the next update starts.
    [[nodiscard]] std::uint64_t placedTo() const { return placedEnd; }
    // The joins on screen, no wave drawn across them: the screen position after the newest sample
    // placed, where the newest pass meets the one before, and where a run of samples placed after a
    // transport jump (stop and play, a loop, a relocation) meets what was there. Each is the first
    // position after its join; one is dropped once samples are placed on both sides of it in one
    // run.
    [[nodiscard]] const std::vector<std::uint64_t>& joins() const { return joinPositions; }
    [[nodiscard]] int channels() const { return channelCount; }
    // The view a one-channel image holds, as last asked for; none while it holds nothing drawn.
    [[nodiscard]] std::optional<protocol::ChannelView> view() const { return imageView; }
    // Whether every position has been drawn since the image was (re)built: false while a sweep
    // longer than what the source held fills in over its first pass.
    [[nodiscard]] bool complete() const { return placedSinceBuild >= count; }

    // Screen positions [first, end) written since the last clearChanges(), so that only those
    // need reducing again: one range for a run of placements that follow each other (two when it
    // passes the right edge). Everything after a rebuild.
    struct Range
    {
        std::uint64_t first = 0;
        std::uint64_t end = 0;
    };
    [[nodiscard]] const std::vector<Range>& changes() const { return changed; }
    // The positions a part is shown over (showPart), if one is: its edges join it to the image's
    // own samples, of another layout.
    [[nodiscard]] std::optional<Range> shownPart() const
    {
        if (partCount == 0) {
            return std::nullopt;
        }
        return Range{.first = partFirst, .end = partFirst + partCount};
    }
    void clearChanges() { changed.clear(); }

    [[nodiscard]] std::uint64_t endIndex() const override { return count; }
    [[nodiscard]] std::uint64_t beginIndex() const override { return 0; }
    [[nodiscard]] bool read(int channel, std::uint64_t start,
                            std::span<float> destination) const override;

private:
    int channelCount;
    std::vector<float> samples; // `channelCount` blocks of `count` samples.
    std::uint64_t count = 0;
    std::uint64_t placedEnd = 0;              // One past the newest source sample placed.
    std::uint64_t placedSinceBuild = 0;       // Samples placed since the image was (re)built.
    std::vector<std::uint64_t> joinPositions; // The newest pass's end first, then jumps.
    std::vector<Range> changed;
    std::vector<float> partSamples; // The part shown, `channelCount` blocks of `partCount`.
    std::uint64_t partFirst = 0;
    std::uint64_t partCount = 0;
    bool partWhole = false;
    std::vector<float> scratch;     // One chunk of samples read from the source.
    std::vector<float> viewScratch; // The second channel, for a Mid or Side.
    // The view a one-channel image holds; none once cleared.
    std::optional<protocol::ChannelView> imageView;

    void markChanged(std::uint64_t first, std::uint64_t end);
};

} // namespace orizon::engine
