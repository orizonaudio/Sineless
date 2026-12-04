#include "engine/SweepImage.h"

#include "engine/ChannelViews.h"

#include <algorithm>
#include <cstddef>

namespace orizon::engine {

namespace {

// The most samples read from the source at once: bounds the working space however long the
// sweep.
constexpr std::uint64_t kChunkSamples = 16384;

} // namespace

SweepImage::SweepImage(int channels) : channelCount(channels) {}

bool SweepImage::update(const SampleSource& source, const SweepWindow& window, bool rebuild,
                        int inputChannels, std::uint64_t length, protocol::ChannelView view)
{
    clearPart();
    const std::int64_t end = window.start + static_cast<std::int64_t>(window.sampleCount);
    // An image already at the length asked for keeps it, even where that length is not similar
    // enough to the window's for an image to keep its own (a lane on this track's length).
    const bool atLength = length != 0 && count == length;
    // A one-channel image holds one view: another one is drawn afresh. So is an image of the
    // captured channels shown as another view (this track's lane), so that everything kept from
    // it (columns, levels, matches) is taken again from its changes, as from a one-channel one.
    const bool otherView = view != imageView;
    if (rebuild || otherView || (!atLength && !sweepLengthsSimilar(window.sampleCount, count))) {
        imageView = view;
        count = length != 0 ? length : window.sampleCount;
        samples.assign(static_cast<std::size_t>(count) * static_cast<std::size_t>(channelCount),
                       0.0f);
        placedEnd = 0;
        placedSinceBuild = 0;
        joinPositions.clear();
        changed.clear();
        markChanged(0, count);
    }
    if (count == 0) {
        return true;
    }
    // What the source holds of the window and is not on screen yet.
    const std::int64_t first = std::max({static_cast<std::int64_t>(placedEnd), window.start,
                                         static_cast<std::int64_t>(source.beginIndex())});
    if (first >= end) {
        return true;
    }
    // Source sample i shows at screen position (i - cycleStart) mod count, where the cycle start
    // is `start + rotation` (the image's length may differ a little from the window's); the new
    // samples fill one run of positions, wrapping at the right edge at most once. They are read
    // in chunks, so the working space stays small however long the sweep.
    const std::int64_t cycleStart = window.start + static_cast<std::int64_t>(window.rotation);
    const auto signedCount = static_cast<std::int64_t>(count);
    const auto total = static_cast<std::uint64_t>(end - first);
    for (std::uint64_t done = 0; done < total;) {
        const auto chunkFirst = static_cast<std::uint64_t>(first) + done;
        const std::uint64_t chunk = std::min({kChunkSamples, total - done, count});
        const std::int64_t fromCycle =
            (static_cast<std::int64_t>(chunkFirst) - cycleStart) % signedCount;
        const auto position =
            static_cast<std::uint64_t>(fromCycle < 0 ? fromCycle + signedCount : fromCycle);
        const std::uint64_t beforeWrap = std::min(chunk, count - position);
        scratch.resize(static_cast<std::size_t>(chunk));
        for (int channel = 0; channel < channelCount; ++channel) {
            bool read = false;
            if (channelCount == 1) {
                viewScratch.resize(scratch.size());
                read = readView(source, inputChannels, view, chunkFirst, scratch, viewScratch);
            } else {
                read = source.read(channel, chunkFirst, scratch);
            }
            if (!read) {
                count = 0; // Partly overwritten: rebuild on the next update.
                return false;
            }
            float* const block = samples.data() + static_cast<std::size_t>(channel) * count;
            std::copy_n(scratch.begin(), static_cast<std::ptrdiff_t>(beforeWrap), block + position);
            std::copy_n(scratch.begin() + static_cast<std::ptrdiff_t>(beforeWrap),
                        static_cast<std::ptrdiff_t>(chunk - beforeWrap), block);
        }
        markChanged(position, position + beforeWrap);
        markChanged(0, chunk - beforeWrap);
        done += chunk;
    }
    placedEnd = static_cast<std::uint64_t>(end);
    placedSinceBuild += total;
    // The joins: the run's start where it does not continue the newest pass, the run's end, and
    // none left inside the run.
    const auto positionOf = [&](std::int64_t index) {
        const std::int64_t fromCycle = (index - cycleStart) % signedCount;
        return static_cast<std::uint64_t>(fromCycle < 0 ? fromCycle + signedCount : fromCycle);
    };
    const std::uint64_t runStart = positionOf(first);
    const bool continues = !joinPositions.empty() && joinPositions.front() == runStart;
    std::erase_if(joinPositions, [&](std::uint64_t join) {
        return total >= count || (join + count - runStart) % count < total;
    });
    if (!continues && total < count) {
        joinPositions.push_back(runStart);
    }
    joinPositions.insert(joinPositions.begin(), positionOf(end));
    return true;
}

void SweepImage::clear()
{
    clearPart();
    count = 0;
    placedEnd = 0;
    placedSinceBuild = 0;
    joinPositions.clear();
    changed.clear();
    samples.clear();
    samples.shrink_to_fit();
    imageView.reset();
}

void SweepImage::showPart(const SweepImage& part, std::uint64_t first)
{
    clearPart();
    if (part.channelCount != channelCount || first >= count) {
        return;
    }
    partFirst = first;
    partCount = std::min(part.count, count - first);
    partWhole = part.complete();
    partSamples.resize(static_cast<std::size_t>(partCount) *
                       static_cast<std::size_t>(channelCount));
    for (int channel = 0; channel < channelCount; ++channel) {
        std::copy_n(part.samples.begin() + static_cast<std::ptrdiff_t>(channel * part.count),
                    static_cast<std::ptrdiff_t>(partCount),
                    partSamples.begin() + static_cast<std::ptrdiff_t>(channel * partCount));
    }
    markChanged(partFirst, partFirst + partCount);
}

void SweepImage::clearPart()
{
    if (partCount == 0) {
        return;
    }
    markChanged(partFirst, partFirst + partCount);
    partFirst = 0;
    partCount = 0;
    partWhole = false;
    partSamples.clear();
}

// Between two frames the analysis places audio at every step that finds some, and a long run is
// placed chunk by chunk: a range that starts within the last one, or where it ends, extends it, so
// a run of placements is one range (two when it passes the right edge), however many they were.
// Ranges that lie apart (the transport jumping) pile up only while no frame is taken; past a few,
// the whole screen counts as changed.
void SweepImage::markChanged(std::uint64_t first, std::uint64_t end)
{
    constexpr std::size_t kMaxRanges = 8;
    if (first >= end) {
        return;
    }
    if (!changed.empty() && first >= changed.back().first && first <= changed.back().end) {
        changed.back().end = std::max(changed.back().end, end);
        return;
    }
    if (changed.size() >= kMaxRanges) {
        changed.assign(1, {.first = 0, .end = count});
        return;
    }
    changed.push_back({.first = first, .end = end});
}

bool SweepImage::read(int channel, std::uint64_t start, std::span<float> destination) const
{
    if (channel < 0 || channel >= channelCount || start > count ||
        destination.size() > count - start) {
        return false;
    }
    const float* const block = samples.data() + static_cast<std::size_t>(channel) * count;
    std::copy_n(block + start, destination.size(), destination.begin());
    const std::uint64_t end = start + destination.size();
    const std::uint64_t first = std::max(start, partFirst);
    const std::uint64_t last = std::min(end, partFirst + partCount);
    if (first < last) {
        const float* const part =
            partSamples.data() + static_cast<std::size_t>(channel) * partCount;
        std::copy_n(part + (first - partFirst), last - first,
                    destination.begin() + static_cast<std::ptrdiff_t>(first - start));
    }
    return true;
}

} // namespace orizon::engine
