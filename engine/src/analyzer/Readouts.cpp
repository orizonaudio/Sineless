#include "analyzer/Readouts.h"

#include "engine/ChannelViews.h"
#include "engine/HoldBuffer.h"

#include <algorithm>
#include <cmath>

namespace orizon::engine::analysis {

using protocol::ChannelView;
using protocol::SettingId;

namespace {

// The seconds of audio before a window's visible part the Meter's filters settle on.
constexpr double kMeterSettleSeconds =
    static_cast<double>(MeterBlocks::kSettleBlocks) * kStatsBlockSeconds;

// The seconds of this track's audio the Meter's blocks keep in Trigger and Free: what a freeze
// there holds (HoldBuffer::kHoldSeconds). It is the same quantity, the audio a view can show or
// be panned back to: a live window ends at most a paced delay before the newest audio and is at
// most frozenHoldSeconds long, and a freeze then holds what the blocks already cover, so freezing
// measures nothing again. The capture holds it at every supported rate, as the hold relies on
// (CaptureRing::capacityFor); the blocks go by whole blocks, so they keep up to one more.
constexpr double kMeterKeepSeconds = HoldBuffer::kHoldSeconds;

} // namespace

// Samples per block of levels: kStatsBlockSeconds of audio.
std::size_t statsBlock(double sampleRate)
{
    return std::max<std::size_t>(
        1, static_cast<std::size_t>(std::lround(kStatsBlockSeconds * sampleRate)));
}

// The samples of a block read with `crop` that the Meter measures: those whose positions lie in the
// visible part [visibleFrom, visibleTo), so that two views side by side count each sample once.
// Positions from the window's first sample, within [0, count).
std::pair<std::size_t, std::size_t> meterRange(const Crop& crop, std::size_t count)
{
    const double from =
        static_cast<double>(crop.first) - static_cast<double>(crop.offset) + crop.startFraction;
    const double to = from + crop.visibleSamples;
    const auto clamp = [count](double position) {
        return static_cast<std::size_t>(
            std::clamp(std::ceil(position), 0.0, static_cast<double>(count)));
    };
    const std::size_t first = clamp(from);
    return {first, std::max(first, clamp(to))};
}

TrackReadouts::TrackReadouts(const Engine& engine, Reads& counted)
    : engine(engine), counted(counted)
{}

std::span<const std::size_t> TrackReadouts::sortedJoins(const SweepImage& image)
{
    meterJoins.assign(image.joins().begin(), image.joins().end());
    std::ranges::sort(meterJoins);
    return meterJoins;
}

// Readouts are shown at most every 100 ms, so live they are measured no more often than every
// 100 ms of audio, unless the settings, the view to measure (`view`, which a track turned mono
// changes) or the zoom (`shown`) changed. Frozen frames come only when something changed (such as a
// pan), so they always measure. `end` is this track's capture end.
bool TrackReadouts::due(std::uint64_t end, ChannelView view, const ReadoutView& shown,
                        const Settings& settings, bool frozen) const
{
    const auto interval =
        static_cast<std::uint64_t>(protocol::kReadoutIntervalSeconds * engine.sampleRate());
    return frozen || !readoutCache.valid || readoutCache.view != view ||
           readoutCache.settings != settings || readoutCache.frozen != frozen ||
           readoutCache.shown != shown || end < readoutCache.end ||
           end - readoutCache.end >= interval;
}

void TrackReadouts::store(const std::optional<Readouts>& values, std::uint64_t end,
                          ChannelView view, const ReadoutView& shown)
{
    if (!values) {
        return;
    }
    readoutCache.shown = shown;
    readoutCache.values = *values;
    readoutCache.end = end;
    readoutCache.view = view;
    readoutCache.valid = true;
}

void TrackReadouts::apply(FrameHeaderValues& header, const Settings& settings, bool frozen)
{
    if (!readoutCache.valid) {
        return;
    }
    readoutCache.settings = settings;
    readoutCache.frozen = frozen;
    header.readoutView = readoutCache.view;
    header.invalidSamples = readoutCache.values.invalid;
    header.peak = readoutCache.values.peak;
    header.rms = readoutCache.values.rms;
    header.truePeak = readoutCache.values.truePeak;
    header.dcOffset = readoutCache.values.dcOffset;
    header.loudness = readoutCache.values.loudness;
    header.correlation = readoutCache.values.correlation;
}

bool TrackReadouts::updateStats(BlockStats& stats, const SweepImage& sweep, ChannelView view,
                                int channels, bool fresh, std::size_t block)
{
    const BlockStats::Reader read = statsReader(sweep, channels, view);
    const auto length = static_cast<std::size_t>(sweep.length());
    if (fresh) {
        stats.reset(length, block);
        return stats.update(0, length, read);
    }
    bool measured = true;
    for (const SweepImage::Range& range : sweep.changes()) {
        measured = stats.update(static_cast<std::size_t>(range.first),
                                static_cast<std::size_t>(range.end), read) &&
                   measured;
    }
    return measured;
}

BlockStats::Reader TrackReadouts::statsReader(const SampleSource& source, int channels,
                                              ChannelView view)
{
    return [this, &source, channels, view](std::size_t first, std::span<float> destination) {
        readScratch.resize(std::max(readScratch.size(), destination.size()));
        return counted.readSamples(source, channels, view, first, destination, readScratch);
    };
}

// The Peak, RMS and invalid count of samples [first, end) of a span, from its levels per block and
// the samples of the blocks at the edges: what the engine measures of the Meter while it is off.
// No value for an empty part; nothing if a read fails.
std::optional<Readouts> TrackReadouts::levelsOf(BlockStats& stats, std::size_t first,
                                                std::size_t end, const BlockStats::Reader& read)
{
    Readouts readouts;
    if (first >= end) {
        return readouts;
    }
    const auto levels = stats.measure(first, end, read);
    if (!levels) {
        return std::nullopt;
    }
    readouts.invalid = levels->invalid;
    const std::size_t finite = end - first - levels->invalid;
    if (finite > 0) {
        readouts.peak = levels->peak;
        readouts.rms =
            static_cast<float>(std::sqrt(levels->sumSquares / static_cast<double>(finite)));
    }
    return readouts;
}

// Whether the Meter shows: the engine then measures its true peak, DC offset, loudness and
// correlation, which nothing else reads; else its levels alone, for the Invalid samples chip and
// for the Meter as it is switched on (FR-7).
bool TrackReadouts::metered(const Settings& settings)
{
    return settings.enumValue<protocol::Toggle>(SettingId::kMeter) == protocol::Toggle::kOn;
}

bool TrackReadouts::updateMeter(MeterBlocks& meter, const SweepImage& sweep, ChannelView view,
                                int channels, bool fresh, std::size_t block, double sampleRate)
{
    const MeterBlocks::Reader read = meterReader(sweep, channels, view, 0);
    const auto length = static_cast<std::size_t>(sweep.length());
    meterJoins.assign(sweep.joins().begin(), sweep.joins().end());
    std::ranges::sort(meterJoins);
    if (fresh) {
        meter.reset(length, block, sampleRate, std::min(channels, 2), 0,
                    static_cast<std::ptrdiff_t>(length));
        return meter.update(0, length, meterJoins, read);
    }
    bool measured = true;
    for (const SweepImage::Range& range : sweep.changes()) {
        measured = meter.update(static_cast<std::size_t>(range.first),
                                static_cast<std::size_t>(range.end), meterJoins, read) &&
                   measured;
    }
    return measured;
}

MeterBlocks::Reader TrackReadouts::meterReader(const SampleSource& source, int channels,
                                               ChannelView view, std::int64_t origin)
{
    return [this, &source, channels, view, origin](std::ptrdiff_t first, std::span<float> into,
                                                   std::span<float> left, std::span<float> right) {
        const std::int64_t at = origin + first;
        if (at < 0) {
            return false;
        }
        const auto from = static_cast<std::uint64_t>(at);
        readScratch.resize(std::max({readScratch.size(), into.size(), left.size()}));
        // Each as asked for: the readout channel alone while the levels alone are measured, Left
        // and Right alone where only the K-weighting is.
        return (into.empty() ||
                counted.readSamples(source, channels, view, from, into, readScratch)) &&
               (left.empty() || counted.readSamples(source, channels, ChannelView::kLeft, from,
                                                    left, readScratch)) &&
               (right.empty() || counted.readSamples(source, channels, ChannelView::kRight, from,
                                                     right, readScratch));
    };
}

std::optional<Readouts> TrackReadouts::measureWindow(const SampleSource& source, int channels,
                                                     ChannelView view, std::uint64_t first,
                                                     std::uint64_t end, double sampleRate,
                                                     const Settings& settings)
{
    const std::uint64_t newest = source.endIndex();
    if (first >= end) {
        return Readouts{};
    }
    if (end > newest) {
        return std::nullopt;
    }
    const auto count = static_cast<std::size_t>(end - first);
    if (!metered(settings)) {
        // The Meter is off: the visible part's levels, from its own samples.
        streamMeter.clear();
        spotMeter.clear();
        meterView.resize(count);
        readScratch.resize(std::max(readScratch.size(), count));
        if (!counted.readSamples(source, channels, view, first, meterView, readScratch)) {
            return std::nullopt;
        }
        const BlockStats::Block levels = measureBlock(meterView);
        Readouts readouts;
        readouts.invalid = levels.invalid;
        if (count > levels.invalid) {
            readouts.peak = levels.peak;
            readouts.rms = static_cast<float>(
                std::sqrt(levels.sumSquares / static_cast<double>(count - levels.invalid)));
        }
        return readouts;
    }
    // The Meter is on: its statistics per block of this track's audio, which follow it, so that a
    // readout measures the audio since the last one and the samples at the view's edges.
    const std::size_t block = statsBlock(sampleRate);
    const int measuredChannels = channels > 1 ? 2 : 1;
    const std::uint64_t held = source.beginIndex();
    const auto settle = static_cast<std::uint64_t>(std::llround(kMeterSettleSeconds * sampleRate));
    const auto keep = static_cast<std::uint64_t>(std::llround(kMeterKeepSeconds * sampleRate));
    const auto slack =
        static_cast<std::uint64_t>(std::llround(protocol::kPacingDelayCapSeconds * sampleRate));
    const std::uint64_t reach = newest - first;
    if (reach > keep + slack) {
        // A trace held from before what the blocks keep (Normal's, while no trigger comes): from
        // statistics of its own, over it alone, the filters settled on the audio before it.
        const std::uint64_t readable = first > held ? std::min(first - held, settle) : 0;
        const std::uint64_t after = std::min<std::uint64_t>(newest - end, TruePeak::kAfter + 1);
        const MeterBlocks::Reader read =
            meterReader(source, channels, view, static_cast<std::int64_t>(first));
        spotMeter.reset(count, block, sampleRate, measuredChannels,
                        -static_cast<std::ptrdiff_t>(readable),
                        static_cast<std::ptrdiff_t>(count + after));
        if (!spotMeter.prime(static_cast<std::size_t>(readable), read) ||
            !spotMeter.update(0, count, {}, read)) {
            return std::nullopt;
        }
        return spotMeter.measure(0, count, {}, read);
    }
    // The oldest audio kept: what a view can show or be panned back to, and the start of a window
    // placed a moment ago, since when the audio thread wrote on.
    const std::uint64_t wanted = std::max(keep, reach);
    const std::uint64_t oldest = std::max(held, newest > wanted ? newest - wanted : 0);
    const auto readableBefore = [&](std::uint64_t origin, std::uint64_t most) {
        return -static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(origin - held, most));
    };
    bool followed = false;
    if (streamMeter.fits(streamMeter.sampleCount(), block, sampleRate, measuredChannels) &&
        streamView == view && streamChannels == channels &&
        oldest < streamOrigin + streamMeter.sampleCount()) {
        // Whole blocks before the oldest audio kept go; one more where the first would start
        // before what the source holds, whose samples could not be read.
        std::uint64_t dropped = oldest > streamOrigin ? (oldest - streamOrigin) / block : 0;
        if (streamOrigin + (dropped * block) < held) {
            ++dropped;
        }
        const std::uint64_t origin = streamOrigin + (dropped * block);
        if (origin <= first && origin < streamOrigin + streamMeter.sampleCount()) {
            const auto readableEnd = static_cast<std::ptrdiff_t>(newest - origin);
            followed = streamMeter.follow(
                static_cast<std::size_t>(dropped), static_cast<std::size_t>(newest - origin),
                readableBefore(origin, TruePeak::kBefore), readableEnd,
                meterReader(source, channels, view, static_cast<std::int64_t>(origin)));
            streamOrigin = origin;
        }
    }
    if (!followed) {
        // Built afresh from the oldest audio kept, the filters settled on the audio before it.
        const auto length = static_cast<std::size_t>(newest - oldest);
        const std::ptrdiff_t before = readableBefore(oldest, settle);
        const MeterBlocks::Reader read =
            meterReader(source, channels, view, static_cast<std::int64_t>(oldest));
        streamMeter.reset(length, block, sampleRate, measuredChannels, before,
                          static_cast<std::ptrdiff_t>(length));
        streamOrigin = oldest;
        streamView = view;
        streamChannels = channels;
        if (!streamMeter.prime(static_cast<std::size_t>(-before), read) ||
            !streamMeter.update(0, length, {}, read)) {
            streamMeter.clear();
            return std::nullopt;
        }
    }
    return streamMeter.measure(
        static_cast<std::size_t>(first - streamOrigin),
        static_cast<std::size_t>(end - streamOrigin), {},
        meterReader(source, channels, view, static_cast<std::int64_t>(streamOrigin)));
}

} // namespace orizon::engine::analysis
