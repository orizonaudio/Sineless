// The engine's work per frame, for one scenario (bench/Scenarios.h): the editor's analysis, with
// no editor, page or audio thread, on audio played in steps, so that two runs of one build do
// exactly the same work. Run under Valgrind's Cachegrind (scripts/engine-work.sh), it counts the
// instructions of the measured frames alone; run on its own, it times them.
//
//   analysis_bench --list
//   analysis_bench --scenario=NAME [--columns=2560] [--frames=300] [--json=PATH]
//                  [--block=N] [--step-us=N]
//
// The scenario's sweep or window is filled first, a frame a second, then settled for a second at
// 60 frames a second; then `frames` frames are measured, one per 1/60 s of audio, as a page asks
// for them; a stepped scenario also runs the analysis worker's steps between them, as the plugin
// does. Prints and writes: the frames that showed something new, the columns the engine drew
// (from the frames, not from --columns), the work counted per frame (AnalysisWork) and, run on
// its own, the worker's time per frame at the median and the 99th percentile.
//
// --block and --step-us, for exploring around a scenario and never passed by engine-work.sh: the
// host's block, in samples, and steps every that many microseconds (on any scenario).
#include "bench/Scenarios.h"
#include "bench/Signals.h"
#include "engine/AnalysisWorker.h"
#include "engine/Analyzer.h"
#include "engine/Engine.h"
#include "engine/InstanceRegistry.h"
#include "engine/Sweep.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if __has_include(<valgrind/cachegrind.h>)
#include <valgrind/cachegrind.h>
#include <valgrind/valgrind.h>
#define ORIZON_COUNT_START() CACHEGRIND_START_INSTRUMENTATION
#define ORIZON_COUNT_STOP() CACHEGRIND_STOP_INSTRUMENTATION
#define ORIZON_UNDER_VALGRIND() (RUNNING_ON_VALGRIND != 0)
#else
#define ORIZON_COUNT_START()
#define ORIZON_COUNT_STOP()
#define ORIZON_UNDER_VALGRIND() false
#endif

using namespace orizon;
using protocol::SettingId;

namespace {

struct Options
{
    std::string scenario;
    // A 1280-pixel-wide screen at twice its pixel density: a Retina Mac's, the heavier case.
    std::size_t columns = 2560;
    int frames = 300; // Five seconds at 60 frames a second.
    std::string json;
    bool list = false;
    int block = 0;            // The scenario's when 0.
    int stepMicroseconds = 0; // The scenario's when 0.
};

Options parse(std::span<char* const> arguments)
{
    Options options;
    for (const std::string_view argument : arguments.subspan(1)) {
        const auto equals = argument.find('=');
        const std::string_view key = argument.substr(0, equals);
        const std::string value(equals == std::string_view::npos ? std::string_view{}
                                                                 : argument.substr(equals + 1));
        if (key == "--scenario") {
            options.scenario = value;
        } else if (key == "--columns") {
            options.columns = std::stoul(value);
        } else if (key == "--frames") {
            options.frames = std::stoi(value);
        } else if (key == "--json") {
            options.json = value;
        } else if (key == "--list") {
            options.list = true;
        } else if (key == "--block") {
            options.block = std::stoi(value);
        } else if (key == "--step-us") {
            options.stepMicroseconds = std::stoi(value);
        }
    }
    return options;
}

// Every instance of the scenario, its tracks played in host blocks on one clock, as a host plays
// them; the instances beyond them are in the process, not shown and silent.
class Host
{
public:
    explicit Host(const bench::Scenario& scenario)
        : scenario(scenario), signals(static_cast<std::size_t>(scenario.tracks), scenario.rate,
                                      scenario.tempo, scenario.copies),
          block(static_cast<std::size_t>(scenario.block)), left(block), right(block)
    {
        const int instances = std::max(scenario.instances, scenario.tracks);
        for (int instance = 0; instance < instances; ++instance) {
            auto engine = std::make_shared<engine::Engine>();
            engine->prepare(scenario.rate);
            engine->setInputChannels(scenario.channels);
            if (scenario.named) {
                engine->setTrackInfo(
                    {.name = "Track " + std::to_string(instance + 1), .colour = {}, .index = {}});
            }
            registry.add(engine);
            engines.push_back(engine);
        }
    }

    engine::Engine& own() { return *engines.front(); }

    // Plays until host sample `end`, the last block ending there.
    void playTo(std::uint64_t end)
    {
        while (position < end) {
            play(static_cast<std::size_t>(std::min<std::uint64_t>(block, end - position)));
        }
    }

    // Plays the whole blocks that have ended by host sample `end`, on the grid of blocks from
    // where it was first called; the rest of a block comes with it once it has ended.
    void playBlocksTo(std::uint64_t end)
    {
        while (position + block <= end) {
            play(block);
        }
    }

    [[nodiscard]] std::uint64_t now() const { return position; }

    engine::InstanceRegistry registry;

private:
    // One block of `count` samples, on every track.
    void play(std::size_t count)
    {
        const double seconds = static_cast<double>(position) / scenario.rate;
        for (std::size_t track = 0; std::cmp_less(track, scenario.tracks); ++track) {
            signals.fill(track, position, scenario.jitter, std::span(left).first(count),
                         std::span(right).first(count));
            const std::array<const float*, 2> channels{left.data(), right.data()};
            engine::Engine& engine = *engines[track];
            // No arrival stamped: the benchmark plays as fast as the analysis runs.
            engine.recordBlock(channels.data(), scenario.channels, 0, static_cast<int>(count),
                               engine::BlockStamping::none(), scenario.rate, [&] {
                                   return engine::HostTimeline{.playing = true,
                                                               .positionValid = true,
                                                               .quarterNotes =
                                                                   seconds * scenario.tempo / 60.0,
                                                               .tempoValid = true,
                                                               .tempo = scenario.tempo,
                                                               .timeSignatureValid = true,
                                                               .numerator = 4,
                                                               .denominator = 4,
                                                               .secondsValid = true,
                                                               .seconds = seconds};
                               });
        }
        position += count;
    }

    const bench::Scenario& scenario;
    bench::Signals signals;
    std::size_t block;
    std::vector<std::shared_ptr<engine::Engine>> engines;
    std::vector<float> left;
    std::vector<float> right;
    std::uint64_t position = 0;
};

void configure(engine::Engine& engine, const bench::Scenario& scenario)
{
    engine::SettingsStore& settings = engine.settings();
    settings.set(SettingId::kDisplayMode, static_cast<double>(scenario.mode));
    settings.set(
        SettingId::kCompare,
        static_cast<double>(scenario.compare ? protocol::Toggle::kOn : protocol::Toggle::kOff));
    settings.set(SettingId::kTimeBase, static_cast<double>(scenario.timeBase));
    settings.set(SettingId::kBeatSpan, static_cast<double>(scenario.beatSpan));
    settings.set(scenario.timeBase == protocol::TimeBase::kFree ? SettingId::kFreeSpan
                                                                : SettingId::kTriggerSpan,
                 scenario.span);
    settings.set(SettingId::kViewLayout, static_cast<double>(protocol::ViewLayout::kStacked));
    settings.set(SettingId::kCompareLane,
                 static_cast<double>(scenario.difference ? protocol::CompareLane::kDifference
                                                         : protocol::CompareLane::kSum));
    settings.set(SettingId::kChannelViews, 0b1111); // L, R, Mid and Side, in Single.
    settings.set(SettingId::kMeter, static_cast<double>(scenario.meter ? protocol::Toggle::kOn
                                                                       : protocol::Toggle::kOff));
}

// The seconds the scenario's sweep or window covers.
double spanSeconds(const bench::Scenario& scenario)
{
    if (scenario.timeBase != protocol::TimeBase::kBeats) {
        return scenario.span;
    }
    return engine::beatSpanQuarterNotes(scenario.beatSpan, 4.0) * 60.0 / scenario.tempo;
}

double percentile(std::vector<double> values, double fraction)
{
    if (values.empty()) {
        return 0.0;
    }
    std::ranges::sort(values);
    const auto index =
        static_cast<std::size_t>(std::lround(fraction * static_cast<double>(values.size() - 1)));
    return values[index];
}

std::uint32_t pointCountOf(const std::vector<std::byte>& frame)
{
    std::uint32_t count = 0;
    if (frame.size() >= protocol::FrameHeader::kSize) {
        std::memcpy(&count, frame.data() + protocol::FrameHeader::kPointCountOffset, sizeof count);
    }
    return count;
}

// The analysis worker's task without the page (editor::FrameFlow::step): a frame request is a
// credit for one frame, taken at once, as the request wakes the worker; each step makes the frame
// while it holds the credit, which stays until a frame shows something new, and otherwise keeps
// the sweeps current.
class Worker
{
public:
    explicit Worker(engine::Analyzer& analyzer) : analyzer(analyzer) {}

    void request()
    {
        credit = true;
        step();
    }

    void step()
    {
        if (!credit) {
            analyzer.advance();
            ++steps;
            return;
        }
        if (analyzer.produce(frame)) {
            credit = false;
            ++shown;
            columns = pointCountOf(frame);
        }
    }

    std::vector<std::byte> frame;
    std::uint64_t steps = 0; // Between frames: the calls to advance().
    int shown = 0;           // Frames that showed something new.
    std::uint32_t columns = 0;

private:
    engine::Analyzer& analyzer;
    bool credit = false;
};

int run(const bench::Scenario& scenario, const Options& options)
{
    Host host(scenario);
    configure(host.own(), scenario);
    engine::Analyzer analyzer(host.own(), host.registry);
    analyzer.setColumns(options.columns);
    analyzer.setView(scenario.viewStart, scenario.viewEnd);
    // This track's Multi shows every track of the scenario, which Compare then takes; the other
    // instances in the process are not shown.
    std::vector<std::uint64_t> others;
    const std::vector<engine::Member> members = host.registry.members();
    for (const engine::Member& member : members) {
        if (member.engine.get() != &host.own() &&
            std::cmp_less(others.size() + 1, scenario.tracks)) {
            others.push_back(member.serial);
        }
    }
    analyzer.setShown(others);
    if (scenario.compare) {
        analyzer.setPreviewFix(scenario.previewFix);
    }

    Worker worker(analyzer);
    std::vector<std::byte>& frame = worker.frame;
    const std::chrono::duration<double> step =
        options.stepMicroseconds > 0
            ? std::chrono::duration<double>(std::chrono::microseconds(options.stepMicroseconds))
            : std::chrono::duration<double>(engine::AnalysisWorker::kDefaultInterval);
    const double stepSeconds = scenario.steps ? step.count() : 0.0;
    const auto sampleAt = [&](double seconds) {
        return static_cast<std::uint64_t>(std::llround(seconds * scenario.rate));
    };
    // Fill: a frame a second, which places the audio as frames at 60 a second would. A sweep
    // longer than kMaxSweepSamples steps down to one that fits (see sweepWindow), so no more than
    // that is shown, and filling more would only lengthen the run.
    const double shownSeconds = std::min(
        spanSeconds(scenario), static_cast<double>(engine::kMaxSweepSamples) / scenario.rate);
    const auto fillSeconds = static_cast<int>(std::ceil(shownSeconds + 1.0));
    for (int second = 1; second <= fillSeconds; ++second) {
        host.playTo(sampleAt(second));
        (void)analyzer.produce(frame);
    }
    // The page's frame `index`, at 60 frames a second from host sample `from`, and, stepped, the
    // worker's steps since the one before; the worker's time for them, in ms. Frozen and panning,
    // `pan` moves the view before the frame.
    const double frameSeconds = 1.0 / 60.0;
    const auto timed = [](auto work) {
        const auto began = std::chrono::steady_clock::now();
        work();
        const auto ended = std::chrono::steady_clock::now();
        return std::chrono::duration<double, std::milli>(ended - began).count();
    };
    const auto frameAt = [&](std::uint64_t from, int index, bool pan) {
        const double due = index * frameSeconds;
        double spent = 0.0;
        if (stepSeconds > 0.0) {
            const double previous = (index - 1) * frameSeconds;
            for (int count = 1; previous + (count * stepSeconds) < due; ++count) {
                host.playBlocksTo(from + sampleAt(previous + (count * stepSeconds)));
                spent += timed([&] { worker.step(); });
            }
            host.playBlocksTo(from + sampleAt(due));
        } else {
            host.playTo(from + sampleAt(due));
        }
        if (pan) {
            // Back and forth over the first second of what the frozen view can pan through, in 1.5
            // s.
            const double phase = std::fmod(due / 1.5, 1.0);
            analyzer.setPan(1.0 - std::abs((2.0 * phase) - 1.0));
        }
        return spent + timed([&] { worker.request(); });
    };
    // Settle at 60 frames a second, then freeze if the scenario pans.
    const std::uint64_t settled = host.now();
    for (int index = 1; index <= 60; ++index) {
        (void)frameAt(settled, index, false);
    }
    if (scenario.frozenPan) {
        analyzer.setFrozen(true);
        for (int index = 0; index < 64 && analyzer.produce(frame); ++index) {
        }
    }

    const engine::AnalysisWork before = analyzer.work();
    const std::uint64_t stepsBefore = worker.steps;
    const int shownBefore = worker.shown;
    std::vector<double> milliseconds;
    milliseconds.reserve(static_cast<std::size_t>(options.frames));
    const std::uint64_t start = host.now();
    ORIZON_COUNT_START();
    for (int index = 1; index <= options.frames; ++index) {
        milliseconds.push_back(frameAt(start, index, scenario.frozenPan));
    }
    ORIZON_COUNT_STOP();
    const engine::AnalysisWork& after = analyzer.work();
    const int shown = worker.shown - shownBefore;
    const std::uint32_t columns = worker.columns;
    const std::uint64_t steps = worker.steps - stepsBefore;

    const double frames = options.frames;
    const auto perFrame = [&](std::uint64_t from, std::uint64_t to) {
        return static_cast<double>(to - from) / frames;
    };
    const double read = perFrame(before.samplesRead, after.samplesRead);
    const double reduced = perFrame(before.samplesReduced, after.samplesReduced);
    const double summed = perFrame(before.samplesSummed, after.samplesSummed);
    const double searched = perFrame(before.samplesSearched, after.samplesSearched);
    const double searches = perFrame(before.matchSearches, after.matchSearches);
    const double updates = perFrame(before.sweepUpdates, after.sweepUpdates);
    const auto named = std::ranges::count_if(
        members, [](const engine::Member& member) { return !member.track.name.empty(); });
    const bool measuredTime = !ORIZON_UNDER_VALGRIND();
    const double median = percentile(milliseconds, 0.5);
    const double slow = percentile(milliseconds, 0.99);

    std::printf("scenario: %s (%s)\n", std::string(scenario.name).c_str(),
                std::string(scenario.description).c_str());
    std::printf("frames: %d measured, %d showed something new, %u columns\n", options.frames, shown,
                columns);
    std::printf("per frame: %.0f samples read, %.0f reduced, %.0f summed, %.0f searched in "
                "%.3f match searches\n",
                read, reduced, summed, searched, searches);
    std::printf("steps between frames: %.2f a frame (host blocks of %d samples), %.1f sweep "
                "updates a frame\n",
                perFrame(0, steps), scenario.block, updates);
    std::printf("instances: %zu in the process (%td named), %zu shown\n", members.size(), named,
                others.size() + 1);
    if (measuredTime) {
        std::printf("worker's time per frame: %.3f ms median, %.3f ms at the 99th percentile\n",
                    median, slow);
    }
    if (!options.json.empty()) {
        // Totals over the measured frames, as whole numbers, so that two runs compare exactly.
        nlohmann::json run = {
            {"scenario", scenario.name},
            {"gated", scenario.gated},
            {"frames", options.frames},
            {"shown", shown},
            {"columns", columns},
            {"samplesRead", after.samplesRead - before.samplesRead},
            {"samplesReduced", after.samplesReduced - before.samplesReduced},
            {"samplesSummed", after.samplesSummed - before.samplesSummed},
            {"samplesSearched", after.samplesSearched - before.samplesSearched},
            {"matchSearches", after.matchSearches - before.matchSearches},
            {"steps", steps},
            {"sweepUpdates", after.sweepUpdates - before.sweepUpdates},
        };
        if (measuredTime) {
            run["msPerFrameMedian"] = median;
            run["msPerFrameP99"] = slow;
        }
        std::ofstream out(options.json);
        out << run.dump() << '\n';
        if (!out) {
            std::fprintf(stderr, "Could not write %s\n", options.json.c_str());
            return 1;
        }
    }
    if (shown == 0) {
        std::fprintf(stderr, "No frame showed anything: the scenario measures nothing.\n");
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
try {
    const Options options = parse(std::span(argv, static_cast<std::size_t>(argc)));
    if (options.list) {
        for (const bench::Scenario& scenario : bench::kScenarios) {
            std::printf("%s%s\n", std::string(scenario.name).c_str(),
                        scenario.gated ? "" : " (reported only)");
        }
        return 0;
    }
    const auto scenario = bench::scenarioNamed(options.scenario);
    if (!scenario) {
        std::fprintf(stderr, "Unknown scenario \"%s\"; --list names them.\n",
                     options.scenario.c_str());
        return 2;
    }
    // The options for exploring around a scenario.
    bench::Scenario chosen = *scenario;
    if (options.block > 0) {
        chosen.block = options.block;
    }
    if (options.stepMicroseconds > 0) {
        chosen.steps = true;
    }
    return run(chosen, options);
} catch (const std::exception& error) {
    std::fprintf(stderr, "analysis_bench: %s\n", error.what());
    return 2;
}
