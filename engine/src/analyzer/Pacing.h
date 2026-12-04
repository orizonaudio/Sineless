#pragma once

#include "engine/BlockClock.h"
#include "engine/Engine.h"

#include <cstdint>
#include <functional>

namespace orizon::engine::analysis {

// This track's paced edge (AD-29), read at the analysis's clock: free-running windows, Auto's
// untriggered fallback and a live sweep's playhead end there, a delay behind the newest audio,
// so that they move evenly between the host's blocks.
class Pacing
{
public:
    explicit Pacing(const Engine& engine);

    // The clock the edge is read at: monotonicNanos, or a simulated clock in tests.
    void setClock(std::function<std::uint64_t()> clock);
    [[nodiscard]] std::uint64_t nanos() const { return clockNanos(); }

    // Shows the block clock the newest block's stamp, at this track's rate. At every step,
    // whichever path it takes, so that blocks seen only after a long freeze do not fold into one
    // late update.
    void observe(double sampleRate);
    // The paced edge now, never past `newest`, this track's newest sample.
    [[nodiscard]] std::uint64_t edge(std::uint64_t newest);
    // The newest sample, for a window or sweep too short to pace.
    [[nodiscard]] std::uint64_t showNewest(std::uint64_t newest);
    [[nodiscard]] bool paced() const { return pacedEdge.paced(); }
    // Whether this track's blocks have stopped arriving.
    [[nodiscard]] bool stalled() const { return pacedEdge.stalled(clockNanos()); }
    // Whether a track whose newest block arrived at `blockNanos` has stopped receiving blocks.
    [[nodiscard]] bool stopped(std::uint64_t blockNanos) const
    {
        return pacedEdge.stopped(blockNanos, clockNanos());
    }
    // Raises the delay to cover a lane whose audio is `samples` short of this track's playhead.
    void coverShortfall(double samples) { pacedEdge.coverShortfall(samples); }

    // Where this track's live sweep of `span` is placed to.
    [[nodiscard]] std::uint64_t sweepEdge(protocol::BeatSpan span);

private:
    const Engine& engine;
    PacedEdge pacedEdge;
    std::function<std::uint64_t()> clockNanos;
};

} // namespace orizon::engine::analysis
