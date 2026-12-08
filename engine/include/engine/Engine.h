#pragma once

#include "engine/BlockClock.h"
#include "engine/CaptureRing.h"
#include "engine/MonotonicClock.h"
#include "engine/Settings.h"
#include "engine/State.h"
#include "engine/Timeline.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace orizon::engine {

// What the host tells an instance about its track, for labels in the multi-track view.
struct TrackInfo
{
    std::string name;
    std::optional<std::uint32_t> colour; // 0xRRGGBB
    std::optional<int> index;            // Position of the track in the host's mixer.

    bool operator==(const TrackInfo&) const = default;
};

// How the audio thread stamps a block with its arrival (AD-29).
struct BlockStamping
{
    // A format's glue, and a simulated host in real time: the time now. `paced` says the host
    // processes in real time (not offline or ahead of time).
    [[nodiscard]] static constexpr BlockStamping now(bool paced) noexcept
    {
        return {.time = Time::kNow, .nanos = 0, .paced = paced};
    }
    // A simulated host on its own clock.
    [[nodiscard]] static constexpr BlockStamping at(std::uint64_t nanos, bool paced) noexcept
    {
        return {.time = Time::kGiven, .nanos = nanos, .paced = paced};
    }
    // A simulated host whose blocks arrive at no time: none is stamped.
    [[nodiscard]] static constexpr BlockStamping none() noexcept
    {
        return {.time = Time::kNone, .nanos = 0, .paced = false};
    }

    enum class Time : std::uint8_t
    {
        kNow,
        kGiven,
        kNone
    };
    Time time = Time::kNow;
    std::uint64_t nanos = 0;
    bool paced = false;
};

// Everything one plugin instance shares between its audio thread and its editor.
// Each format's glue creates it (the VST3 processor, the Audio Unit); the editor reaches it
// through an in-process handle (EngineRegistry).
class Engine
{
public:
    Engine() = default;

    [[nodiscard]] CaptureRing& captureRing() { return ring; }
    [[nodiscard]] const CaptureRing& captureRing() const { return ring; }

    [[nodiscard]] Timeline& timeline() { return timelineState; }
    [[nodiscard]] const Timeline& timeline() const { return timelineState; }

    // Audio thread, once per block of a plugin's input, whatever the plugin format: records the
    // block (captureBlock), stamps its arrival if it had samples, and advances the musical clock
    // by the same number of samples, at the host's position that `readHost` returns (a
    // HostTimeline). The host is asked last, so that what its callbacks take never delays the
    // stamp. The capture and the clock stay in step because nothing else writes either.
    template <typename Sample, typename ReadHost>
    void recordBlock(const Sample* const* channels, int numChannels, std::uint64_t silentChannels,
                     int numSamples, BlockStamping stamping, double sampleRate,
                     ReadHost&& readHost) noexcept ORIZON_NONBLOCKING
    {
        captureBlock(ring, channels, numChannels, silentChannels, numSamples);
        if (numSamples > 0 && stamping.time != BlockStamping::Time::kNone) {
            stamp.publish({.index = ring.writeIndex(),
                           .nanos = stamping.time == BlockStamping::Time::kNow ? monotonicNanos()
                                                                               : stamping.nanos,
                           .paced = stamping.paced});
        }
        timelineState.advance(readHost(), numSamples, sampleRate);
    }

    // The right edge of each live frame produced in Trigger, Free or Beats: when it was produced
    // (monotonicNanos), the capture index it ended at, and the newest sample captured then. For
    // benchmarks, which report how evenly it moved (Motion.h). The analysis worker records; a
    // benchmark takes them. Keeps the newest kEdgeRecords.
    struct EdgeRecord
    {
        std::uint64_t nanos = 0;
        std::uint64_t edge = 0;
        std::uint64_t newest = 0;
    };
    static constexpr std::size_t kEdgeRecords = 8192;
    void recordEdge(const EdgeRecord& record)
    {
        const std::scoped_lock lock(edgeMutex);
        if (edgeLog.size() == kEdgeRecords) {
            edgeLog.erase(edgeLog.begin(), edgeLog.begin() + kEdgeRecords / 2);
        }
        edgeLog.push_back(record);
    }
    [[nodiscard]] std::vector<EdgeRecord> takeEdges()
    {
        const std::scoped_lock lock(edgeMutex);
        return std::exchange(edgeLog, {});
    }

    // When the newest block arrived, which paces free-running windows.
    [[nodiscard]] BlockStamp& blockStamp() { return stamp; }
    // Audio thread, after capturing a block that had samples: stamps it with the time now.
    // `paced` says the host processes in real time (not offline or ahead of time).
    void stampBlock(bool paced) noexcept ORIZON_NONBLOCKING
    {
        stamp.publish({.index = ring.writeIndex(), .nanos = monotonicNanos(), .paced = paced});
    }
    [[nodiscard]] const BlockStamp& blockStamp() const { return stamp; }

    [[nodiscard]] SettingsStore& settings() { return settingsStore; }
    [[nodiscard]] const SettingsStore& settings() const { return settingsStore; }

    // Main input channel count (1 or 2), set by the format's glue when the host settles the
    // channels (VST3 bus negotiation, the Audio Unit's Initialize).
    void setInputChannels(int count) { inputChannelCount.store(count, std::memory_order_relaxed); }
    [[nodiscard]] int inputChannels() const
    {
        return inputChannelCount.load(std::memory_order_relaxed);
    }

    // Non-audio threads only.
    void setTrackInfo(TrackInfo info)
    {
        const std::scoped_lock lock(trackMutex);
        if (info != track) {
            track = std::move(info);
            trackVersion.fetch_add(1, std::memory_order_relaxed);
        }
    }
    [[nodiscard]] TrackInfo trackInfo() const
    {
        const std::scoped_lock lock(trackMutex);
        return track;
    }
    // Counts the changes of the track info, so that a reader that keeps what it made of it (the
    // multi-track view's lanes) knows when to read it again without copying it to compare. Read
    // before the info it is compared for: a change that lands between the two is then seen at
    // the next read.
    [[nodiscard]] std::uint64_t trackInfoVersion() const
    {
        return trackVersion.load(std::memory_order_relaxed);
    }

    // The other tracks this instance's multi-track view shows, by lane id (Member::serial); none
    // in a new instance, which shows its own track alone. Kept with the instance, not its editor,
    // so that closing and opening the editor keeps them; like zoom, they are not saved, so lane
    // ids, valid only while the plugin is loaded, are enough. Non-audio threads only.
    void setShown(std::vector<std::uint64_t> ids)
    {
        const std::scoped_lock lock(trackMutex);
        if (ids != shownIds) {
            shownIds = std::move(ids);
            shownChanges.fetch_add(1, std::memory_order_relaxed);
        }
    }
    [[nodiscard]] std::vector<std::uint64_t> shown() const
    {
        const std::scoped_lock lock(trackMutex);
        return shownIds;
    }
    // Forgets the shown tracks that are not among `live`, the instances there are: an instance
    // that went away leaves the selection, in one step with the editor's changes to it.
    void keepShown(const std::vector<std::uint64_t>& live)
    {
        const std::scoped_lock lock(trackMutex);
        if (std::erase_if(shownIds, [&](std::uint64_t id) {
                return std::ranges::find(live, id) == live.end();
            }) > 0) {
            shownChanges.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // Counts the changes of the shown tracks, as trackInfoVersion counts the track info's.
    [[nodiscard]] std::uint64_t shownVersion() const
    {
        return shownChanges.load(std::memory_order_relaxed);
    }

    // The editor's size as the user chose it (EditorCore's ChosenSize), or none: the default.
    // Saved with the project and read when the editor opens, so a state loaded while it is open
    // applies at the next open. Non-audio threads only.
    void setEditorSize(std::optional<EditorSize> size)
    {
        const std::scoped_lock lock(trackMutex);
        editorSizeValue = size;
    }
    [[nodiscard]] std::optional<EditorSize> editorSize() const
    {
        const std::scoped_lock lock(trackMutex);
        return editorSizeValue;
    }

    // Sets the sample rate and sizes the capture for it (CaptureRing::capacityFor), emptying the
    // capture if its size changes. Called where the host prepares processing (VST3 setupProcessing,
    // the Audio Unit's Initialize), before processing starts: it allocates, so never on the audio
    // thread, nor while it writes.
    void prepare(double rate)
    {
        ring.resize(CaptureRing::capacityFor(rate));
        setSampleRate(rate);
    }

    // The sample rate alone, read by the analysis worker; prepare() sets it with the capture.
    void setSampleRate(double rate) { sampleRateValue.store(rate, std::memory_order_relaxed); }
    [[nodiscard]] double sampleRate() const
    {
        return sampleRateValue.load(std::memory_order_relaxed);
    }

private:
    CaptureRing ring;
    std::atomic<double> sampleRateValue{48000.0};
    std::atomic<int> inputChannelCount{2};
    SettingsStore settingsStore;
    Timeline timelineState;
    BlockStamp stamp;
    std::mutex edgeMutex;
    std::vector<EdgeRecord> edgeLog;
    mutable std::mutex trackMutex;
    TrackInfo track;
    std::atomic<std::uint64_t> trackVersion{0};
    std::vector<std::uint64_t> shownIds;
    std::atomic<std::uint64_t> shownChanges{0};
    std::optional<EditorSize> editorSizeValue;
};

} // namespace orizon::engine
