#pragma once

// The benchmarks' scenarios, by a name that stays the same as long as the scenario does: results
// are kept and compared by it (scripts/engine-work.sh, and later the reference machines). Change
// what a name means only together with its name.

#include "protocol/Protocol.h"

#include <array>
#include <optional>
#include <string_view>

namespace orizon::bench {

struct Scenario
{
    std::string_view name;
    std::string_view description;
    protocol::DisplayMode mode = protocol::DisplayMode::kMulti;
    bool compare = false; // In Multi: the sum of the tracks, their matches and gains.
    int tracks = 1;
    int channels = 2;
    protocol::TimeBase timeBase = protocol::TimeBase::kBeats;
    protocol::BeatSpan beatSpan = protocol::BeatSpan::kOneBar; // In Beats.
    double span = 1.0;                                         // Seconds, in Trigger and Free.
    double rate = 48000.0;
    double tempo = 120.0;
    bool previewFix = false;
    bool jitter = false; // Other tracks 0 to 3 ms late, moving (bench::Signals).
    // Compare's last lane shows the difference, its tracks lined up with this one (Align).
    bool difference = false;
    // Every other track is this one after an effect: late, quieter and flipped (bench::Signals).
    bool copies = false;
    // The part of the span on screen.
    double viewStart = 0.0;
    double viewEnd = 1.0;
    bool frozenPan = false; // Frozen, panning back and forth through the held audio.
    // The Meter on: the engine then measures the true peak, DC offset, loudness and correlation
    // too, which it leaves out while nothing shows them (FR-7).
    bool meter = false;
    // Between frames, the analysis worker's steps (engine::AnalysisWorker, editor::FrameFlow):
    // the frame made at the page's request, then the sweeps kept current every 2 ms until the next
    // one, with the audio that arrives between them. Without, only the frames are made.
    bool steps = false;
    // The host's block, in samples. Stepped, the host plays whole blocks only, each once its end
    // has come; otherwise a frame's last block ends at the frame.
    int block = 512;
    // Instances of the plugin in the process, of which the first `tracks` are shown (and play):
    // 0 for `tracks`. Every editor reads every instance's track info at each step in Multi.
    int instances = 0;
    // Each instance reports a track name and no mixer position, as the Audio Unit's hosts do: the
    // instances are then told apart by name.
    bool named = false;
    // Judged by CI's engine-work check (every scenario today); one set to false is measured and
    // reported only, as for a scenario whose counts are not yet known to be steady.
    bool gated = true;
};

inline constexpr std::array kScenarios{
    Scenario{.name = "compare-15-worst",
             .description = "The worst case: Compare, 15 tracks, Preview fix, moving "
                            "matches, 16 bars at 60 BPM and 96 kHz",
             .mode = protocol::DisplayMode::kMulti,
             .compare = true,
             .tracks = 15,
             .beatSpan = protocol::BeatSpan::kSixteenBars,
             .rate = 96000.0,
             .tempo = 60.0,
             .previewFix = true,
             .jitter = true},
    Scenario{.name = "compare-15-worst-384k",
             .description = "The worst case at the highest supported rate: Compare, 15 tracks all "
                            "checked, Preview fix, moving matches, 16 bars at 60 BPM and 384 kHz",
             .mode = protocol::DisplayMode::kMulti,
             .compare = true,
             .tracks = 15,
             .beatSpan = protocol::BeatSpan::kSixteenBars,
             .rate = 384000.0,
             .tempo = 60.0,
             .previewFix = true,
             .jitter = true},
    Scenario{.name = "multi-15-sixteen-bars",
             .description = "Multi, 15 tracks, 16 bars at 60 BPM and 96 kHz",
             .tracks = 15,
             .beatSpan = protocol::BeatSpan::kSixteenBars,
             .rate = 96000.0,
             .tempo = 60.0},
    Scenario{.name = "multi-7-four-bars",
             .description = "Multi, 7 tracks, 4 bars at 120 BPM and 48 kHz",
             .tracks = 7,
             .beatSpan = protocol::BeatSpan::kFourBars},
    Scenario{.name = "compare-7-all-four-bars",
             .description = "Compare, 7 tracks, 4 bars at 120 BPM and 48 kHz",
             .mode = protocol::DisplayMode::kMulti,
             .compare = true,
             .tracks = 7,
             .beatSpan = protocol::BeatSpan::kFourBars},
    Scenario{.name = "difference-7-all-four-bars",
             .description = "Compare's difference, 7 tracks, each other a copy of this one, lined "
                            "up between samples; 4 bars at 120 BPM and 48 kHz",
             .mode = protocol::DisplayMode::kMulti,
             .compare = true,
             .tracks = 7,
             .beatSpan = protocol::BeatSpan::kFourBars,
             .difference = true,
             .copies = true},
    Scenario{.name = "difference-15-worst",
             .description = "The difference's worst case: 15 tracks, each a copy of "
                            "this one lined up between samples, 16 bars at 60 BPM and 96 kHz",
             .mode = protocol::DisplayMode::kMulti,
             .compare = true,
             .tracks = 15,
             .beatSpan = protocol::BeatSpan::kSixteenBars,
             .rate = 96000.0,
             .tempo = 60.0,
             .difference = true,
             .copies = true},
    Scenario{.name = "compare-15-roll",
             .description = "Compare, 15 tracks, rolling 4 s at 96 kHz",
             .mode = protocol::DisplayMode::kMulti,
             .compare = true,
             .tracks = 15,
             .timeBase = protocol::TimeBase::kFree,
             .span = 4.0,
             .rate = 96000.0},
    Scenario{.name = "single-one-bar",
             .description = "Single, all four views, 1 bar at 120 BPM and 48 kHz",
             .mode = protocol::DisplayMode::kSingle},
    Scenario{.name = "single-triggered",
             .description = "Single, all four views, triggered over 20 ms at 48 kHz",
             .mode = protocol::DisplayMode::kSingle,
             .timeBase = protocol::TimeBase::kTrigger,
             .span = 0.02},
    Scenario{
        .name = "multi-15-zoomed",
        .description = "Multi, 15 tracks, 16 bars at 60 BPM and 96 kHz, zoomed in 16 times",
        .tracks = 15,
        .beatSpan = protocol::BeatSpan::kSixteenBars,
        .rate = 96000.0,
        .tempo = 60.0,
        .viewStart = 0.5,
        .viewEnd = 0.5625,
    },
    // Zoomed in to kMinimumViewSamples, where the wave between the samples is reconstructed:
    // 32 of the 6,144,000 samples. Measured and reported until its counts are known.
    Scenario{
        .name = "multi-15-deepest-zoom",
        .description = "Multi, 15 tracks, 16 bars at 60 BPM and 96 kHz, zoomed in to 32 samples",
        .tracks = 15,
        .beatSpan = protocol::BeatSpan::kSixteenBars,
        .rate = 96000.0,
        .tempo = 60.0,
        .viewStart = 0.5,
        .viewEnd = 0.5 + (32.0 / 6144000.0),
        .gated = false,
    },
    Scenario{
        .name = "compare-15-deepest-zoom",
        .description = "Compare, 15 tracks, Preview fix, 16 bars at 60 BPM and "
                       "96 kHz, zoomed in to 32 samples",
        .mode = protocol::DisplayMode::kMulti,
        .compare = true,
        .tracks = 15,
        .beatSpan = protocol::BeatSpan::kSixteenBars,
        .rate = 96000.0,
        .tempo = 60.0,
        .previewFix = true,
        .viewStart = 0.5,
        .viewEnd = 0.5 + (32.0 / 6144000.0),
        .gated = false,
    },
    Scenario{
        .name = "compare-15-raw-crossing",
        .description = "Compare, 15 tracks, Preview fix, 16 bars at 60 BPM and "
                       "96 kHz, zoomed in to just under a sample a column: the largest raw frames",
        .mode = protocol::DisplayMode::kMulti,
        .compare = true,
        .tracks = 15,
        .beatSpan = protocol::BeatSpan::kSixteenBars,
        .rate = 96000.0,
        .tempo = 60.0,
        .previewFix = true,
        .viewStart = 0.5,
        .viewEnd = 0.5 + (2550.0 / 6144000.0),
        .gated = false,
    },
    Scenario{
        .name = "compare-15-frozen-pan",
        .description = "Compare, 15 tracks, frozen over 1 s at 96 kHz, panning",
        .mode = protocol::DisplayMode::kMulti,
        .compare = true,
        .tracks = 15,
        .timeBase = protocol::TimeBase::kTrigger,
        .span = 1.0,
        .rate = 96000.0,
        .frozenPan = true,
    },
    Scenario{
        .name = "single-mono-one-bar",
        .description = "Single on a mono track, 1 bar at 120 BPM and 48 kHz",
        .mode = protocol::DisplayMode::kSingle,
        .channels = 1,
    },
    // The Meter on: in a sweep and in a rolling window (its statistics kept per block as the
    // audio arrives), and frozen and panned (the blocks kept, the view's edges read).
    Scenario{
        .name = "single-one-bar-meter",
        .description = "Single, all four views, 1 bar at 120 BPM and 48 kHz, the Meter on",
        .mode = protocol::DisplayMode::kSingle,
        .meter = true,
    },
    Scenario{
        .name = "compare-15-frozen-pan-meter",
        .description = "Compare, 15 tracks, frozen over 1 s at 96 kHz, panning, the Meter on",
        .mode = protocol::DisplayMode::kMulti,
        .compare = true,
        .tracks = 15,
        .timeBase = protocol::TimeBase::kTrigger,
        .span = 1.0,
        .rate = 96000.0,
        .frozenPan = true,
        .meter = true,
    },
    Scenario{
        .name = "compare-15-roll-meter",
        .description = "Compare, 15 tracks, rolling 4 s at 96 kHz, the Meter on",
        .mode = protocol::DisplayMode::kMulti,
        .compare = true,
        .tracks = 15,
        .timeBase = protocol::TimeBase::kFree,
        .span = 4.0,
        .rate = 96000.0,
        .meter = true,
    },
    // The analysis worker's steps between frames. The first is the others' control: a block of
    // 10.7 ms brings new audio at one step in five. Blocks of 2 ms or less bring it at every step,
    // so each lane's sweep takes a change range at each of the eight steps, and at the frame when a
    // block ends since the last step (every other frame for 64 samples: a frame is 800). And a
    // large session: every step reads the track info of every instance in the process.
    Scenario{
        .name = "multi-7-four-bars-stepped",
        .description = "Multi, 7 tracks, 4 bars at 120 BPM and 48 kHz, the worker's steps "
                       "between frames, named tracks",
        .tracks = 7,
        .beatSpan = protocol::BeatSpan::kFourBars,
        .steps = true,
        .named = true,
    },
    Scenario{
        .name = "multi-7-four-bars-stepped-64",
        .description = "Multi, 7 tracks, 4 bars at 120 BPM and 48 kHz, the worker's steps "
                       "between frames, named tracks, host blocks of 64 samples",
        .tracks = 7,
        .beatSpan = protocol::BeatSpan::kFourBars,
        .steps = true,
        .block = 64,
        .named = true,
    },
    Scenario{
        .name = "multi-7-of-64-instances-stepped",
        .description = "Multi, 7 tracks shown of 64 instances, 4 bars at 120 BPM and 48 kHz, the "
                       "worker's steps between frames, named tracks",
        .tracks = 7,
        .beatSpan = protocol::BeatSpan::kFourBars,
        .steps = true,
        .instances = 64,
        .named = true,
    },
};

inline std::optional<Scenario> scenarioNamed(std::string_view name)
{
    for (const Scenario& scenario : kScenarios) {
        if (scenario.name == name) {
            return scenario;
        }
    }
    return std::nullopt;
}

} // namespace orizon::bench
