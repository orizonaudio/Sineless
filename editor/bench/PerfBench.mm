// Performance benchmark: the real editor page in a real WKWebView, showing tracks that play in
// real time, as in a host. Reports the CPU of this process (by thread) and of the WebKit
// processes it starts, resident memory, the frames the page receives and draws, and the page's
// time per frame. Where the editor draws the traces natively (macOS, AD-30), the figures are the
// layer's: frames/s and the CPU per frame count the frames it submits, the time between new
// frames and the share that came late the frames that reached the screen (PresentedCounts, from
// Metal's presented times). The page's lines count the copies it receives, which are fewer.
//
//   perf_bench [--lanes=7] [--mode=multi|single] [--compare] [--timebase=beats|free|trigger]
//              [--beatspan=fourBars] [--span=4] [--rate=48000] [--tempo=120]
//              [--layout=stacked|overlaid] [--shape=line|filled] [--width=1400] [--height=800]
//              [--warmup=3] [--duration=10] [--idle] [--jitter]
//              [--preview-fix] [--view=START,END]
//              [--soak-interval=SECONDS] [--reopen=COUNT] [--view-changes=COUNT]
//              [--late-picture=SECONDS]
//              [--min-fps=N] [--max-total=PERCENT] [--max-analysis=PERCENT]
//              [--max-memory-growth=MB] [--max-memory-rate=MB_PER_MINUTE]
//              [--max-view-latency=MS] [--max-late-frames=PERCENT] [--max-p99-frame=MS]
//              [--max-analysis-ms=MS] [--max-webkit-ms=MS] [--max-total-ms=MS]
//              [--scenario=NAME] [--json=PATH]
//
// --scenario plays one of the benchmarks' named scenarios (engine/bench/include/bench/
// Scenarios.h) in place of the options it sets; --json writes the measurements under its name
// (or "custom") in Bencher Metric Format. The time between new frames at percentiles and the
// share that came late is what a user sees as smooth or not, and the CPU each process spent per
// frame drawn is the cost, which frames/s alone hides once it reaches the display's pace (every
// n-th tick, AD-12). Where the page draws, it records when new frames were drawn and when the
// display ticked (ui/src/frame-times.ts); natively the layer's counts of the refreshes between
// presented frames give the same figures by the same definitions (presentedIntervals).
//
// Soak: with --soak-interval, the run is measured in intervals, one line each, and judged on the
// rate memory grows at (a least-squares slope over the intervals after the first, so a slow leak
// shows within minutes) and on the slowest and busiest intervals. Reopen: with --reopen, the editor
// is closed and opened COUNT times while the tracks play, then judged on memory growth and on
// threads left behind. Multi shows every track (--lanes), as when the user ticks each. Compare:
// --compare turns it on in Multi, over all of them; --jitter delays the other tracks by 0 to 3 ms,
// changing every 0.7 s, so their matches keep moving, as with real material; --preview-fix draws
// the sum as fixed. --view zooms in on that part of the span (0 to 1), as the page asks for when
// the user zooms. Any limit given makes the exit code 1 when it is broken, for automated checks.
#include "BareView.h"
#include "bench/Scenarios.h"
#include "bench/Signals.h"
#include "editor/PresentedCounts.h"
#include "engine/Engine.h"
#include "engine/FreeRunning.h"
#include "engine/InstanceRegistry.h"
#include "engine/Motion.h"
#include "engine/SettingJson.h"
#include "mac/TraceLayerMac.h"
#include "mac/WebViewMacTesting.h"

#import <Cocoa/Cocoa.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#import <WebKit/WebKit.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <libproc.h>
#include <limits>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <vector>

using namespace orizon;

namespace {

struct Options
{
    int lanes = 7;
    std::string mode = "multi";
    bool compare = false; // In Multi: the sum of the checked tracks, their matches and gains.
    std::string timeBase = "beats";
    std::string beatSpan = "fourBars";
    double span = 4.0;
    double rate = 48000.0; // The host's sample rate.
    double tempo = 120.0;  // Beats per minute.
    std::string layout = "stacked";
    std::string shape = "line"; // Each trace a line, or filled to zero.
    int channels = 2;
    int width = 1400;
    int height = 800;
    double warmup = 3.0;
    double duration = 10.0;
    bool idle = false; // No audio: the page open with nothing to draw.
    bool jitter = false;
    bool previewFix = false;
    // From a scenario: Compare's last lane shows the difference, and every other track is this
    // one after an effect (bench::Scenario).
    bool difference = false;
    bool copies = false;
    double soakInterval = 0.0;
    // Every so many seconds one native picture is committed late, as GPU work past the window
    // server's deadline: the pictures after it are shown a refresh later until the layer comes
    // back (DelayReturn). 0: none.
    double latePicture = 0.0;
    int reopen = 0;
    int viewChanges = 0;
    // Limits; negative means none.
    double minFps = -1.0;
    double maxTotal = -1.0;
    double maxAnalysis = -1.0;
    double maxMemoryGrowth = -1.0;
    double maxMemoryRate = -1.0;
    double maxViewLatency = -1.0;
    double maxLateFrames = -1.0; // Percent of the intervals between new frames.
    double maxP99Frame = -1.0;   // ms between new frames, at the 99th percentile.
    double maxAnalysisMs = -1.0; // CPU ms per drawn frame.
    double maxWebKitMs = -1.0;
    double maxTotalMs = -1.0;
    double viewStart = 0.0; // The part of the span on screen.
    double viewEnd = 1.0;
    std::string scenario; // Its name, when one was played.
    std::string json;
};

// The options a named scenario sets. False if perf_bench cannot play it: it has no panning of its
// own, and plays a Trigger scenario free-running, which is not the scenario its name means; it
// plays blocks of 10 ms, only the tracks shown and no track names, so not a scenario that sets its
// own host block, more instances than it shows, or names. (A stepped scenario's steps it plays:
// its analysis worker is the plugin's.)
bool applyScenario(const std::string& name, Options& options)
{
    const auto scenario = bench::scenarioNamed(name);
    if (!scenario || scenario->frozenPan || scenario->timeBase == protocol::TimeBase::kTrigger ||
        scenario->block != bench::Scenario{}.block || scenario->instances > scenario->tracks ||
        scenario->named) {
        return false;
    }
    const auto nameOf = [](const auto& names, auto value) {
        return std::string(names.at(static_cast<std::size_t>(value)));
    };
    options.scenario = name;
    options.mode = nameOf(protocol::kDisplayModeNames, scenario->mode);
    options.compare = scenario->compare;
    options.lanes = scenario->tracks;
    options.channels = scenario->channels;
    options.timeBase = nameOf(protocol::kTimeBaseNames, scenario->timeBase);
    options.beatSpan = nameOf(protocol::kBeatSpanNames, scenario->beatSpan);
    options.span = scenario->span;
    options.rate = scenario->rate;
    options.tempo = scenario->tempo;
    options.previewFix = scenario->previewFix;
    options.jitter = scenario->jitter;
    options.difference = scenario->difference;
    options.copies = scenario->copies;
    options.viewStart = scenario->viewStart;
    options.viewEnd = scenario->viewEnd;
    return true;
}

Options parse(std::span<const char* const> arguments)
{
    Options options;
    for (const char* const text : arguments.subspan(1)) {
        const std::string argument = text;
        const auto equals = argument.find('=');
        const std::string key = argument.substr(0, equals);
        const std::string value = equals == std::string::npos ? "" : argument.substr(equals + 1);
        if (key == "--lanes") {
            options.lanes = std::stoi(value);
        } else if (key == "--mode") {
            options.mode = value;
        } else if (key == "--timebase") {
            options.timeBase = value;
        } else if (key == "--beatspan") {
            options.beatSpan = value;
        } else if (key == "--span") {
            options.span = std::stod(value);
        } else if (key == "--rate") {
            options.rate = std::stod(value);
        } else if (key == "--tempo") {
            options.tempo = std::stod(value);
        } else if (key == "--layout") {
            options.layout = value;
        } else if (key == "--shape") {
            options.shape = value;
        } else if (key == "--width") {
            options.width = std::stoi(value);
        } else if (key == "--height") {
            options.height = std::stoi(value);
        } else if (key == "--warmup") {
            options.warmup = std::stod(value);
        } else if (key == "--duration") {
            options.duration = std::stod(value);
        } else if (key == "--idle") {
            options.idle = true;
        } else if (key == "--compare") {
            options.compare = true;
        } else if (key == "--jitter") {
            options.jitter = true;
        } else if (key == "--preview-fix") {
            options.previewFix = true;
        } else if (key == "--soak-interval") {
            options.soakInterval = std::stod(value);
        } else if (key == "--late-picture") {
            options.latePicture = std::stod(value);
        } else if (key == "--reopen") {
            options.reopen = std::stoi(value);
        } else if (key == "--min-fps") {
            options.minFps = std::stod(value);
        } else if (key == "--max-total") {
            options.maxTotal = std::stod(value);
        } else if (key == "--max-analysis") {
            options.maxAnalysis = std::stod(value);
        } else if (key == "--max-memory-growth") {
            options.maxMemoryGrowth = std::stod(value);
        } else if (key == "--max-late-frames") {
            options.maxLateFrames = std::stod(value);
        } else if (key == "--max-p99-frame") {
            options.maxP99Frame = std::stod(value);
        } else if (key == "--max-analysis-ms") {
            options.maxAnalysisMs = std::stod(value);
        } else if (key == "--max-webkit-ms") {
            options.maxWebKitMs = std::stod(value);
        } else if (key == "--max-total-ms") {
            options.maxTotalMs = std::stod(value);
        } else if (key == "--json") {
            options.json = value;
        } else if (key == "--scenario") {
            if (!applyScenario(value, options)) {
                throw std::invalid_argument("no scenario perf_bench can play is named " + value);
            }
        } else if (key == "--max-memory-rate") {
            options.maxMemoryRate = std::stod(value);
        } else if (key == "--view") {
            const auto comma = value.find(',');
            if (comma == std::string::npos) {
                throw std::invalid_argument("--view takes START,END");
            }
            options.viewStart = std::stod(value.substr(0, comma));
            options.viewEnd = std::stod(value.substr(comma + 1));
        } else if (key == "--view-changes") {
            options.viewChanges = std::stoi(value);
        } else if (key == "--max-view-latency") {
            options.maxViewLatency = std::stod(value);
        }
    }
    return options;
}

// Plays every track in real time: one block per engine every 10 ms, on one host clock at `rate`
// and `tempo`.
class Host
{
public:
    Host(std::vector<std::shared_ptr<engine::Engine>> engines, double rate, double tempo,
         bool jitter, int channels, bool copies)
        : engines(std::move(engines)), rate(rate), tempo(tempo), jitter(jitter), channels(channels),
          block(static_cast<int>(std::lround(rate / 100.0))),
          signals(this->engines.size(), rate, tempo, copies), thread([this] { run(); })
    {}
    ~Host()
    {
        stopping = true;
        thread.join();
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

private:
    void run()
    {
        pthread_setname_np("bench host");
        std::vector<float> left(static_cast<std::size_t>(block));
        std::vector<float> right(static_cast<std::size_t>(block));
        std::uint64_t sample = 0;
        auto next = std::chrono::steady_clock::now();
        while (!stopping) {
            for (std::size_t track = 0; track < engines.size(); ++track) {
                signals.fill(track, sample, jitter, left, right);
                std::array<const float*, 2> buffers{left.data(), right.data()};
                engine::Engine& engine = *engines[track];
                const double seconds = static_cast<double>(sample) / rate;
                // Stamped now, as a host processing in real time.
                engine.recordBlock(buffers.data(), channels, 0, block,
                                   engine::BlockStamping::now(true), rate, [&] {
                                       return engine::HostTimeline{.playing = true,
                                                                   .positionValid = true,
                                                                   .quarterNotes =
                                                                       seconds * tempo / 60.0,
                                                                   .tempoValid = true,
                                                                   .tempo = tempo,
                                                                   .timeSignatureValid = true,
                                                                   .numerator = 4,
                                                                   .denominator = 4,
                                                                   .secondsValid = true,
                                                                   .seconds = seconds};
                                   });
            }
            sample += static_cast<std::uint64_t>(block);
            next += std::chrono::microseconds(10000);
            std::this_thread::sleep_until(next);
        }
    }

    std::vector<std::shared_ptr<engine::Engine>> engines;
    double rate;
    double tempo;
    bool jitter;
    int channels;           // 1 or 2: the right channel plays only on a stereo track.
    int block;              // Samples per block: 10 ms.
    bench::Signals signals; // The material analysis_bench plays too.
    std::atomic<bool> stopping{false};
    std::thread thread;
};

void pump(double seconds)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        // Window server events too, so the window is shown and the page counts as visible. Each
        // turn drains its autorelease pool, as an app's run loop does.
        @autoreleasepool {
            NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
                                                   inMode:NSDefaultRunLoopMode
                                                  dequeue:YES];
            if (event != nil) {
                [NSApp sendEvent:event];
            }
        }
    }
}

std::string evaluate(WKWebView* webView, NSString* script)
{
    __block std::string result;
    __block bool done = false;
    [webView evaluateJavaScript:script
              completionHandler:^(id value, NSError* error) {
                (void)error;
                if ([value isKindOfClass:[NSString class]]) {
                    result = [static_cast<NSString*>(value) UTF8String];
                }
                done = true;
              }];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done && std::chrono::steady_clock::now() < deadline) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, true);
    }
    return result;
}

// CPU seconds of each thread of this process, by name (unnamed threads are summed as "other").
std::map<std::string, double> threadTimes()
{
    std::map<std::string, double> times;
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
        return times;
    }
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        thread_extended_info_data_t info{};
        mach_msg_type_number_t infoCount = THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(threads[i], THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&info),
                        &infoCount) == KERN_SUCCESS) {
            std::string name = info.pth_name;
            if (i == 0) {
                name = "main";
            } else if (name.empty()) {
                name = "other";
            }
            times[name] += static_cast<double>(info.pth_user_time + info.pth_system_time) / 1e9;
        }
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads),
                  count * sizeof(thread_act_t));
    return times;
}

// CPU seconds of every WebKit process, by pid, with its name.
std::map<int, std::pair<std::string, double>> webKitTimes()
{
    std::map<int, std::pair<std::string, double>> times;
    std::vector<pid_t> pids(4096);
    const int bytes = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    if (bytes <= 0) {
        return times;
    }
    mach_timebase_info_data_t timebase{};
    mach_timebase_info(&timebase);
    pids.resize(static_cast<std::size_t>(bytes) / sizeof(pid_t));
    std::array<char, PROC_PIDPATHINFO_MAXSIZE> path{};
    for (const pid_t pid : pids) {
        if (proc_pidpath(pid, path.data(), static_cast<std::uint32_t>(path.size())) <= 0) {
            continue;
        }
        const std::string name = path.data();
        if (name.find("com.apple.WebKit") == std::string::npos) {
            continue;
        }
        rusage_info_v2 usage{};
        if (proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&usage)) != 0) {
            continue;
        }
        const auto ticks = static_cast<double>(usage.ri_user_time + usage.ri_system_time);
        times[pid] = {name.substr(name.rfind('/') + 1),
                      ticks * timebase.numer / timebase.denom / 1e9};
    }
    return times;
}

double processTime()
{
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
           static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
}

double residentMegabytes()
{
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return static_cast<double>(info.resident_size) / (1024.0 * 1024.0);
}

// A value the engine refuses ends the run: measuring another view under the name asked for would
// compare numbers that are not alike.
void set(engine::Engine& engine, protocol::SettingId id, const char* value)
{
    const auto parsed = engine::settingFromJson(id, nlohmann::json(value));
    if (!parsed || !engine.settings().set(id, *parsed)) {
        std::fprintf(stderr, "perf_bench: %s cannot be %s\n",
                     std::string(protocol::kSettings.at(static_cast<std::size_t>(id)).name).c_str(),
                     value);
        std::exit(2);
    }
}

// Cumulative counters at one moment; the difference of two is a measured interval.
struct Snapshot
{
    std::chrono::steady_clock::time_point wall;
    double process = 0.0;
    std::map<std::string, double> threads;
    std::map<int, std::pair<std::string, double>> webKit;
    nlohmann::json page;
    // Frames the native layer has submitted to the GPU, negative where the page draws the traces;
    // and of those, what reached the screen (Metal's presented times).
    double submitted = -1.0;
    double presented = 0.0;
    double dropped = 0.0;
    double withoutNewFrame = 0.0;
    double ticksPerFrame = 1.0;
    // Natively: the presented frames by the refreshes since the frame before, and the display's
    // period they were counted in (PresentedCounts).
    std::array<std::uint64_t, orizon::editor::PresentedCounts::kIntervalCounts> intervals{};
    double periodSeconds = 0.0;
    // Natively: from the callback that drew a picture to the screen, in seconds (the layer's
    // median over its last pictures); NaN when none was presented.
    double callbackToScreen = std::numeric_limits<double>::quiet_NaN();
    // Natively: callbacks that drew nothing to bring the pictures back to the shorter delay, and
    // how long the later state has to last before the next (DelayReturn).
    double returns = 0.0;
    double returnWait = 0.0;
    // Natively: the frames whose traces were drawn afresh and those drawn only where they changed,
    // the pixel columns of those parts, and the GPU's time over the pictures it finished.
    double tracesWhole = 0.0;
    double tracesInParts = 0.0;
    double partColumns = 0.0;
    double gpuSeconds = 0.0;
    double gpuPictures = 0.0;
    double drawnWidth = 0.0;
    double resident = 0.0;
};

struct Interval
{
    double seconds = 0.0;
    double process = 0.0; // Shares of one core.
    double webKit = 0.0;
    double total = 0.0;
    double analysis = 0.0;
    double framesPerSecond = 0.0; // Submitted natively, or received by the page (judged).
    // Natively: frames shown, refreshes that showed no new frame, and drawables dropped, per
    // second.
    double presentedPerSecond = 0.0;
    double withoutNewFramePerSecond = 0.0;
    double droppedPerSecond = 0.0;
    // Refreshes each frame is shown for by design (FramePacing's n), at the interval's end.
    double ticksPerFrame = 1.0;
    // Natively: from the callback that drew a picture to the screen, in seconds (the layer's
    // median over its last pictures); NaN when none was presented.
    double callbackToScreen = std::numeric_limits<double>::quiet_NaN();
    double returns = 0.0;
    double returnWait = 0.0;
    // Natively: the share of frames whose traces were drawn afresh, the pixel columns drawn again
    // in each of the others, the picture's width, and the GPU's time a picture, in seconds.
    double tracesWholeShare = 0.0;
    double partColumnsPerFrame = 0.0;
    double drawnWidth = 0.0;
    double gpuSecondsPerPicture = std::numeric_limits<double>::quiet_NaN();
    double pageFramesPerSecond = 0.0;
    bool native = false;
    double resident = 0.0; // MB at the end.
};

int threadCount()
{
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
        return 0;
    }
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads),
                  count * sizeof(thread_act_t));
    return static_cast<int>(count);
}

// Threads of this process by name ("main", "other" for unnamed ones), counted.
std::map<std::string, int> threadNames()
{
    std::map<std::string, int> names;
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
        return names;
    }
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        thread_extended_info_data_t info{};
        mach_msg_type_number_t infoCount = THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(threads[i], THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&info),
                        &infoCount) == KERN_SUCCESS) {
            const std::string name = info.pth_name;
            ++names[i == 0 ? "main" : name.empty() ? "other" : name];
        }
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads),
                  count * sizeof(thread_act_t));
    return names;
}

int analysisThreads()
{
    int count = 0;
    for (const auto& [name, time] : threadTimes()) {
        (void)time;
        count += name == "Sineless analysis" ? 1 : 0;
    }
    return count;
}

int run(const Options& options)
{
    int failures = 0;
    const auto judge = [&](const char* what, double value, double limit, bool atLeast) {
        if (limit < 0.0) {
            return;
        }
        const bool ok = atLeast ? value >= limit : value <= limit;
        std::printf("limit: %s %.1f %s %.1f: %s\n", what, value, atLeast ? ">=" : "<=", limit,
                    ok ? "ok" : "FAILED");
        failures += ok ? 0 : 1;
    };
    @autoreleasepool {
        // A sleeping display makes compositing nearly free; keep it awake, so runs compare.
        IOPMAssertionID displayAwake = 0;
        IOPMAssertionDeclareUserActivity(CFSTR("Sineless benchmark"), kIOPMUserActiveLocal,
                                         &displayAwake);
        IOPMAssertionID noSleep = 0;
        IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep,
                                    kIOPMAssertionLevelOn, CFSTR("Sineless benchmark"), &noSleep);
        [NSApplication sharedApplication];
        // A foreground app with a visible window, or WebKit throttles the page's draw clock.
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];

        std::vector<std::shared_ptr<engine::Engine>> engines;
        const int tracks = options.mode == "single" ? 1 : options.lanes;
        for (int i = 0; i < tracks; ++i) {
            auto engine = std::make_shared<engine::Engine>();
            engine->prepare(options.rate);
            engine->setInputChannels(options.channels);
            engine->setTrackInfo(
                {.name = "Track " + std::to_string(i + 1), .colour = std::nullopt, .index = i});
            engine::InstanceRegistry::shared().add(engine);
            engines.push_back(engine);
        }
        engine::Engine& own = *engines.front();
        // This track's Multi shows every track, as when the user ticks each in the Views popover.
        std::vector<std::uint64_t> others;
        for (const auto& member : engine::InstanceRegistry::shared().members()) {
            if (member.engine != engines.front()) {
                others.push_back(member.serial);
            }
        }
        own.setShown(std::move(others));
        using protocol::SettingId;
        set(own, SettingId::kDisplayMode, options.mode.c_str());
        set(own, SettingId::kCompare, options.compare ? "on" : "off");
        set(own, SettingId::kCompareLane, options.difference ? "difference" : "sum");
        set(own, SettingId::kTimeBase, options.timeBase.c_str());
        set(own, SettingId::kBeatSpan, options.beatSpan.c_str());
        set(own, SettingId::kViewLayout, options.layout.c_str());
        set(own, SettingId::kTraceShape, options.shape.c_str());
        own.settings().set(options.timeBase == "free" ? SettingId::kFreeSpan
                                                      : SettingId::kTriggerSpan,
                           options.span);
        if (options.mode == "single") {
            own.settings().set(SettingId::kChannelViews, 15.0); // L, R, M and S.
        }
        const std::unique_ptr<Host> host =
            options.idle ? nullptr
                         : std::make_unique<Host>(engines, options.rate, options.tempo,
                                                  options.jitter, options.channels, options.copies);

        const auto before = webKitTimes();
        NSWindow* window =
            [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, options.width, options.height)
                                        styleMask:NSWindowStyleMaskTitled
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
        window.releasedWhenClosed = NO;
        NSView* content =
            [[NSView alloc] initWithFrame:NSMakeRect(0, 0, options.width, options.height)];
        window.contentView = content;
        window.level = NSFloatingWindowLevel;
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];

        auto editor = std::make_unique<editor::BareView>(engines.front());
        editor->resize(options.width, options.height);
        // A host opens and closes editors from event handlers, whose autorelease pools drain.
        const auto open = [&] {
            @autoreleasepool {
                editor->open((__bridge void*)content);
            }
        };
        open();
        const bool zoomed = options.viewStart != 0.0 || options.viewEnd != 1.0;
        if (options.previewFix || zoomed) {
            // Once the page is up, send what its Preview fix button and zoom would.
            const double settle = std::min(1.0, options.warmup);
            pump(settle);
            auto* webView = (__bridge WKWebView*)editor->core.webView()->nativeView();
            const auto post = [&](const nlohmann::json& message) {
                const std::string script = "window.webkit.messageHandlers.orizon.postMessage(" +
                                           nlohmann::json(message.dump()).dump() + "); ''";
                evaluate(webView, @(script.c_str()));
            };
            if (options.previewFix) {
                post({{"type", "previewFix"}, {"on", true}});
            }
            if (zoomed) {
                post({{"type", "view"}, {"start", options.viewStart}, {"end", options.viewEnd}});
            }
            pump(options.warmup - settle);
        } else {
            pump(options.warmup);
        }

        dispatch_source_t late = nil;
        if (options.latePicture > 0.0) {
            // 0.9 of a refresh: past the window server's deadline for the refresh the picture was
            // drawn for (about 0.65 of one after the callback), and in time for the next.
            editor::BareView* shown = editor.get();
            const double hold =
                0.9 / std::max(30.0, static_cast<double>(window.screen.maximumFramesPerSecond));
            late =
                dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
            const auto every = static_cast<std::int64_t>(options.latePicture * 1e9);
            dispatch_source_set_timer(late, dispatch_time(DISPATCH_TIME_NOW, every),
                                      static_cast<std::uint64_t>(every), 0);
            dispatch_source_set_event_handler(late, ^{
              // No web view while the editor is closed (--reopen).
              auto* view = shown->core.webView();
              if (auto* layer =
                      view != nullptr ? orizon::editor::traceLayerForTests(*view) : nullptr) {
                  layer->holdCommitForTesting(hold);
              }
            });
            dispatch_resume(late);
        }
        // Stopped before the editor goes.
        struct Cancel
        {
            dispatch_source_t source;
            ~Cancel()
            {
                if (source != nil) {
                    dispatch_source_cancel(source);
                }
            }
        } const cancelLate{late};

        const std::string perfScript = "JSON.stringify(window.orizonDebug?.perf ?? "
                                       "{frameCount: window.orizonDebug?.frameCount ?? 0})";
        const auto take = [&] {
            auto* webView = (__bridge WKWebView*)editor->core.webView()->nativeView();
            const std::string text = evaluate(webView, @(perfScript.c_str()));
            Snapshot snapshot;
            snapshot.page = nlohmann::json::parse(text.empty() ? "{}" : text, nullptr, false);
            if (const auto* layer = orizon::editor::traceLayerForTests(*editor->core.webView())) {
                const auto stats = layer->statsForTesting();
                snapshot.submitted = static_cast<double>(stats.submitted);
                snapshot.presented = static_cast<double>(stats.shown.presented);
                snapshot.dropped = static_cast<double>(stats.shown.dropped);
                snapshot.withoutNewFrame =
                    static_cast<double>(stats.shown.refreshesWithoutNewFrame);
                snapshot.ticksPerFrame = static_cast<double>(stats.ticksPerFrame);
                snapshot.intervals = stats.shown.intervals;
                snapshot.periodSeconds = stats.shown.periodSeconds;
                snapshot.callbackToScreen = stats.callbackToScreenSeconds;
                snapshot.returns = static_cast<double>(stats.returns);
                snapshot.returnWait = stats.returnWaitSeconds;
                snapshot.tracesWhole = static_cast<double>(stats.traces.whole);
                snapshot.tracesInParts = static_cast<double>(stats.traces.parts);
                snapshot.partColumns = static_cast<double>(stats.traces.partColumns);
                snapshot.gpuSeconds = stats.gpuSeconds;
                snapshot.gpuPictures = static_cast<double>(stats.gpuPictures);
                snapshot.drawnWidth = static_cast<double>(stats.drawnWidth);
            }
            snapshot.threads = threadTimes();
            snapshot.process = processTime();
            snapshot.webKit = webKitTimes();
            snapshot.resident = residentMegabytes();
            snapshot.wall = std::chrono::steady_clock::now();
            return snapshot;
        };
        const auto between = [&](const Snapshot& from, const Snapshot& to) {
            Interval interval;
            interval.seconds = std::chrono::duration<double>(to.wall - from.wall).count();
            const double seconds = std::max(interval.seconds, 1e-9);
            interval.process = (to.process - from.process) / seconds;
            for (const auto& [pid, entry] : to.webKit) {
                if (before.contains(pid)) {
                    continue; // Another app's WebKit process.
                }
                const auto found = from.webKit.find(pid);
                interval.webKit +=
                    (entry.second - (found == from.webKit.end() ? 0.0 : found->second.second)) /
                    seconds;
            }
            interval.total = interval.process + interval.webKit;
            const auto analysis = [](const Snapshot& snapshot) {
                const auto found = snapshot.threads.find("Sineless analysis");
                return found == snapshot.threads.end() ? 0.0 : found->second;
            };
            interval.analysis = (analysis(to) - analysis(from)) / seconds;
            const auto frames = [](const Snapshot& snapshot) {
                return snapshot.page.value("framesReceived",
                                           snapshot.page.value("frameCount", 0.0));
            };
            interval.pageFramesPerSecond = (frames(to) - frames(from)) / seconds;
            interval.native = to.submitted >= 0.0 && from.submitted >= 0.0;
            interval.framesPerSecond = interval.native ? (to.submitted - from.submitted) / seconds
                                                       : interval.pageFramesPerSecond;
            interval.presentedPerSecond = (to.presented - from.presented) / seconds;
            interval.withoutNewFramePerSecond =
                (to.withoutNewFrame - from.withoutNewFrame) / seconds;
            interval.droppedPerSecond = (to.dropped - from.dropped) / seconds;
            interval.resident = to.resident;
            interval.ticksPerFrame = to.ticksPerFrame;
            interval.callbackToScreen = to.callbackToScreen;
            interval.returns = to.returns - from.returns;
            interval.returnWait = to.returnWait;
            const double whole = to.tracesWhole - from.tracesWhole;
            const double inParts = to.tracesInParts - from.tracesInParts;
            interval.tracesWholeShare = whole + inParts > 0.0 ? whole / (whole + inParts) : 0.0;
            interval.partColumnsPerFrame =
                inParts > 0.0 ? (to.partColumns - from.partColumns) / inParts : 0.0;
            interval.drawnWidth = to.drawnWidth;
            if (to.gpuPictures > from.gpuPictures) {
                interval.gpuSecondsPerPicture =
                    (to.gpuSeconds - from.gpuSeconds) / (to.gpuPictures - from.gpuPictures);
            }
            return interval;
        };

        std::printf(
            "config: %s%s, %d track(s), %s, %s, %s, %s, %dx%d, %.0f Hz, %.0f BPM, Debug=%d\n",
            options.mode.c_str(), options.compare ? " with Compare" : "", tracks,
            options.timeBase.c_str(),
            options.timeBase == "beats" ? options.beatSpan.c_str()
                                        : (std::to_string(options.span) + " s").c_str(),
            options.layout.c_str(), options.shape.c_str(), options.width, options.height,
            options.rate, options.tempo,
#ifdef NDEBUG
            0
#else
            1
#endif
        );

        if (options.reopen > 0) {
            // Close and open the editor repeatedly while the tracks play; everything it started
            // must end with it.
            NSPointerArray* closed = [NSPointerArray weakObjectsPointerArray];
            const auto close = [&] {
                @autoreleasepool {
                    [closed addPointer:editor->core.webView()->nativeView()];
                    editor->close();
                }
            };
            // A few cycles first fill WebKit's one-off caches; growth is measured after them.
            for (int cycle = 0; cycle < 10; ++cycle) {
                close();
                pump(0.05);
                open();
                pump(0.25);
            }
            pump(2.0);
            const double residentBefore = residentMegabytes();
            const int threadsBefore = threadCount();
            const auto namesBefore = threadNames();
            for (int cycle = 0; cycle < options.reopen; ++cycle) {
                close();
                pump(0.05);
                open();
                pump(0.25);
            }
            close();
            pump(3.0); // Let WebKit wind down.
            int alive = 0;
            for (NSUInteger index = 0; index < closed.count; ++index) {
                alive += [closed pointerAtIndex:index] != nullptr ? 1 : 0;
            }
            std::printf("reopen: %d of %lu closed web views still alive\n", alive,
                        static_cast<unsigned long>(closed.count));
            const double growth = residentMegabytes() - residentBefore;
            const int threadsLeft = threadCount() - threadsBefore;
            std::printf("reopen: %d cycles; memory %+.1f MB, threads %+d, analysis threads %d "
                        "(closed)\n",
                        options.reopen, growth, threadsLeft, analysisThreads());
            for (const auto& [name, count] : threadNames()) {
                const auto found = namesBefore.find(name);
                const int added = count - (found == namesBefore.end() ? 0 : found->second);
                if (added != 0) {
                    std::printf("  threads %+d: %s\n", added, name.c_str());
                }
            }
            judge("memory growth (MB)", growth, options.maxMemoryGrowth, false);
            judge("analysis threads left", analysisThreads(), 0.0, false);
            judge("closed web views alive", alive, 1.0, false);
            open();
            pump(3.0);
            const Snapshot from = take();
            pump(3.0);
            const Interval after = between(from, take());
            std::printf("reopened: %.1f frames/s, %.1f%% of a core in total\n",
                        after.framesPerSecond, 100.0 * after.total);
            judge("frames/s after reopening", after.framesPerSecond, options.minFps, true);
        } else if (options.viewChanges > 0) {
            // Zoom in and back out again and again, as with Ctrl/Cmd + wheel and a double-click:
            // each change makes every column stale, so every lane's whole span is reduced
            // again. Timed in the page, from the change to the first frame of the new view.
            auto* webView = (__bridge WKWebView*)editor->core.webView()->nativeView();
            std::vector<double> latencies;
            for (int change = 0; change < options.viewChanges; ++change) {
                const std::string event =
                    change % 2 == 0
                        ? "new WheelEvent('wheel', {deltaY: -25, ctrlKey: true, clientX: x, "
                          "clientY: y, bubbles: true, cancelable: true})"
                        : "new MouseEvent('dblclick', {clientX: x, clientY: y, bubbles: true})";
                const std::string script = R"JS(
(() => {
  const screen = document.getElementById("screen");
  const last = window.orizonDebug.lastFrame;
  const from = last === undefined ? [] : [last.viewStart, last.viewEnd];
  const box = screen.getBoundingClientRect();
  const x = box.left + box.width * 0.37;
  const y = box.top + box.height / 2;
  window.benchViewLatency = undefined;
  const started = performance.now();
  screen.dispatchEvent()JS" + event + R"JS();
  const check = () => {
    const frame = window.orizonDebug.lastFrame;
    if (frame !== undefined && (frame.viewStart !== from[0] || frame.viewEnd !== from[1])) {
      window.benchViewLatency = performance.now() - started;
    } else if (performance.now() - started < 5000) {
      setTimeout(check, 1);
    }
  };
  check();
  return "";
})()
)JS";
                evaluate(webView, @(script.c_str()));
                double latency = -1.0;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
                while (latency < 0.0 && std::chrono::steady_clock::now() < deadline) {
                    pump(0.01);
                    const std::string text =
                        evaluate(webView, @"String(window.benchViewLatency ?? '')");
                    if (!text.empty()) {
                        latency = std::stod(text);
                    }
                }
                if (latency >= 0.0) {
                    latencies.push_back(latency);
                }
                pump(0.3);
            }
            std::ranges::sort(latencies);
            const double median = latencies.empty() ? -1.0 : latencies[latencies.size() / 2];
            const double slowest = latencies.empty() ? -1.0 : latencies.back();
            std::printf("view changes: %zu of %d answered; first frame of the new view after "
                        "%.1f ms median, %.1f ms at most\n",
                        latencies.size(), options.viewChanges, median, slowest);
            judge("view change latency (ms, slowest)", slowest, options.maxViewLatency, false);
        } else if (options.soakInterval > 0.0) {
            // Measured interval by interval; the first is the reference for drift.
            std::printf("%8s %8s %8s %8s %9s %9s\n", "minute", "total%", "webkit%", "analysis%",
                        "frames/s", "memoryMB");
            std::vector<Interval> intervals;
            Snapshot last = take();
            const auto end =
                std::chrono::steady_clock::now() + std::chrono::duration<double>(options.duration);
            while (std::chrono::steady_clock::now() < end) {
                pump(options.soakInterval);
                const Snapshot now = take();
                intervals.push_back(between(last, now));
                last = now;
                const Interval& interval = intervals.back();
                const double minutes =
                    static_cast<double>(intervals.size()) * options.soakInterval / 60.0;
                std::printf("%8.1f %8.1f %8.1f %8.1f %9.1f %9.0f", minutes, 100.0 * interval.total,
                            100.0 * interval.webKit, 100.0 * interval.analysis,
                            interval.framesPerSecond, interval.resident);
                if (interval.native) {
                    // Where the pictures stand: at the shorter delay or a refresh later, the
                    // refreshes that showed no new one, and what the layer did about it.
                    std::printf("  %5.1f ms to screen, %.0f without a new frame, %.0f returns, "
                                "wait %.0f s",
                                interval.callbackToScreen * 1000.0,
                                interval.withoutNewFramePerSecond * interval.seconds,
                                interval.returns, interval.returnWait);
                }
                std::printf("\n");
                std::fflush(stdout);
            }
            if (!intervals.empty()) {
                const Interval& first = intervals.front();
                const Interval& final = intervals.back();
                double slowest = first.framesPerSecond;
                double busiest = first.total;
                for (const Interval& interval : intervals) {
                    slowest = std::min(slowest, interval.framesPerSecond);
                    busiest = std::max(busiest, interval.total);
                }
                const double growth = final.resident - first.resident;
                // Least-squares slope of memory over the intervals after the first, per minute.
                double rate = 0.0;
                if (intervals.size() > 2) {
                    double sumX = 0.0;
                    double sumY = 0.0;
                    double sumXY = 0.0;
                    double sumXX = 0.0;
                    const auto count = static_cast<double>(intervals.size() - 1);
                    for (std::size_t index = 1; index < intervals.size(); ++index) {
                        const double minute =
                            static_cast<double>(index) * options.soakInterval / 60.0;
                        sumX += minute;
                        sumY += intervals[index].resident;
                        sumXY += minute * intervals[index].resident;
                        sumXX += minute * minute;
                    }
                    rate = (count * sumXY - sumX * sumY) / (count * sumXX - sumX * sumX);
                }
                std::printf("soak: memory %+.1f MB (%+.2f MB/minute), CPU %.1f%% -> %.1f%% "
                            "(busiest %.1f%%), slowest %.1f frames/s\n",
                            growth, rate, 100.0 * first.total, 100.0 * final.total, 100.0 * busiest,
                            slowest);
                judge("memory growth (MB)", growth, options.maxMemoryGrowth, false);
                judge("memory growth rate (MB/minute)", rate, options.maxMemoryRate, false);
                judge("slowest frames/s", slowest, options.minFps, true);
                judge("busiest total CPU (%)", 100.0 * busiest, options.maxTotal, false);
            }
        } else {
            auto* webView = (__bridge WKWebView*)editor->core.webView()->nativeView();
            evaluate(webView, @"window.orizonDebug?.frameTimes?.start(); ''");
            (void)engines.front()->takeEdges();
            const Snapshot from = take();
            pump(options.duration);
            const Snapshot to = take();
            // How evenly the right edge (Seconds) or the playhead (Beats) moved from frame to
            // frame, as the analyzer produced the frames: what a user sees as smooth or stuttering.
            std::vector<engine::EdgeDraw> edges;
            for (const engine::Engine::EdgeRecord& record : engines.front()->takeEdges()) {
                edges.push_back({.seconds = static_cast<double>(record.nanos) / 1e9,
                                 .edge = static_cast<double>(record.edge),
                                 .newest = static_cast<double>(record.newest)});
            }
            const engine::Motion motion =
                edges.size() > 1
                    ? engine::measureMotion(edges, engines.front()->sampleRate())
                    : engine::Motion{.advanceErrorP99 = NAN, .advanceErrorMax = NAN, .lagMax = NAN};
            const Interval interval = between(from, to);
            const nlohmann::json times = nlohmann::json::parse(
                evaluate(webView,
                         @"JSON.stringify(window.orizonDebug?.frameTimes?.summary() ?? {})"),
                nullptr, false);
            // The columns the engine drew (its frame says), at the page's pixel density.
            const nlohmann::json view = nlohmann::json::parse(
                evaluate(webView,
                         @"JSON.stringify({columns: window.orizonDebug?.lastFrame?.pointCount "
                         @"?? null, scale: window.devicePixelRatio})"),
                nullptr, false);
            std::printf("plugin process: %.1f%% of a core, %.0f MB resident\n",
                        100.0 * interval.process, interval.resident);
            for (const auto& [name, end] : to.threads) {
                const auto found = from.threads.find(name);
                const double used =
                    (end - (found == from.threads.end() ? 0.0 : found->second)) / interval.seconds;
                if (used >= 0.005) {
                    std::printf("  thread %-18s %5.1f%%\n", name.c_str(), 100.0 * used);
                }
            }
            for (const auto& [pid, entry] : to.webKit) {
                if (before.contains(pid)) {
                    continue;
                }
                const auto found = from.webKit.find(pid);
                const double used =
                    (entry.second - (found == from.webKit.end() ? 0.0 : found->second.second)) /
                    interval.seconds;
                std::printf("  %-36s %5.1f%%\n", entry.first.c_str(), 100.0 * used);
            }
            std::printf("webkit processes: %.1f%% of a core\n", 100.0 * interval.webKit);
            std::printf("total: %.1f%% of a core\n", 100.0 * interval.total);
            const auto delta = [&](const char* key) {
                return to.page.value(key, 0.0) - from.page.value(key, 0.0);
            };
            const double received = interval.pageFramesPerSecond * interval.seconds;
            const double drawn = delta("framesDrawn");
            if (interval.native) {
                // At n refreshes a frame (AD-12, above 95 Hz), n - 1 refreshes a frame show no
                // new frame by design: the figure is read against it.
                std::printf("native: %.1f frames/s submitted; on screen %.1f frames/s, %.1f "
                            "refreshes/s without a new frame (%.1f by design), %.1f dropped/s\n",
                            interval.framesPerSecond, interval.presentedPerSecond,
                            interval.withoutNewFramePerSecond,
                            interval.presentedPerSecond * (interval.ticksPerFrame - 1.0),
                            interval.droppedPerSecond);
                // What AD-30 states as the layer's delay: two refreshes, or three after a picture
                // that missed the window server's deadline.
                if (std::isnan(interval.callbackToScreen)) {
                    std::printf("native: — from callback to screen (no picture presented)\n");
                } else {
                    std::printf("native: %.1f ms from callback to screen (median of the last "
                                "pictures)\n",
                                interval.callbackToScreen * 1000.0);
                }
                std::printf("native: %.0f returns to the shorter delay; the next waits %.0f s\n",
                            interval.returns, interval.returnWait);
                // What a frame costs the GPU, and how much of the picture's traces it drew again
                // (AD-30): a sweep or a roll draws a strip, a triggered view everything.
                std::printf("native: traces drawn afresh in %.1f%% of frames, in the others %.0f "
                            "of %.0f pixel columns; GPU %.2f ms a picture\n",
                            100.0 * interval.tracesWholeShare, interval.partColumnsPerFrame,
                            interval.drawnWidth, interval.gpuSecondsPerPicture * 1000.0);
            }
            std::printf("page: %.1f frames/s received, %.1f drawn, %.0f KB/frame\n",
                        interval.pageFramesPerSecond, drawn / interval.seconds,
                        received > 0 ? delta("bytesReceived") / received / 1024.0 : 0.0);
            std::printf("page: receive %.2f ms/frame, draw %.2f ms/frame (max %.1f ms overall)\n",
                        received > 0 ? delta("receiveMs") / received : 0.0,
                        drawn > 0 ? delta("drawMs") / drawn : 0.0, to.page.value("maxDrawMs", 0.0));
            // CPU per frame drawn, in ms: the cost of a frame, whatever the frame rate. Natively
            // the frames are those the layer submitted, as frames/s counts them: the page takes a
            // copy of some, and draws none.
            const double costFrames =
                interval.native ? interval.framesPerSecond * interval.seconds : drawn;
            const auto perFrame = [&](double coreShare) {
                return costFrames > 0 ? coreShare * interval.seconds * 1000.0 / costFrames
                                      : std::nan("");
            };
            const auto threadShare = [&](const std::string& name) {
                const auto end = to.threads.find(name);
                const auto start = from.threads.find(name);
                return end == to.threads.end()
                           ? 0.0
                           : (end->second - (start == from.threads.end() ? 0.0 : start->second)) /
                                 interval.seconds;
            };
            const double analysisMs = perFrame(interval.analysis);
            const double mainMs = perFrame(threadShare("main"));
            const double webKitMs = perFrame(interval.webKit);
            const double totalMs = perFrame(interval.total);
            const auto number = [](const nlohmann::json& object, const char* key) {
                const auto found = object.find(key);
                return found != object.end() && found->is_number() ? found->get<double>()
                                                                   : std::nan("");
            };
            const nlohmann::json none = nlohmann::json::object();
            const nlohmann::json& ticks = times.is_object() ? times.value("ticks", none) : none;
            // The time between new frames: natively the layer's presented frames over the run,
            // else the page's draws.
            nlohmann::json frames = times.is_object() ? times.value("frames", none) : none;
            if (interval.native) {
                std::array<std::uint64_t, orizon::editor::PresentedCounts::kIntervalCounts> run{};
                for (std::size_t index = 0; index < run.size(); ++index) {
                    run[index] = to.intervals[index] - from.intervals[index];
                }
                const orizon::editor::PresentedIntervals shown = orizon::editor::presentedIntervals(
                    run, static_cast<int>(to.ticksPerFrame), to.periodSeconds);
                // A figure not measured (NaN) is left out, as the page leaves it; the worst
                // second is the page's alone.
                frames = nlohmann::json::object();
                const auto put = [&](const char* key, double value) {
                    if (std::isfinite(value)) {
                        frames[key] = value;
                    }
                };
                put("median", shown.medianMs);
                put("p95", shown.p95Ms);
                put("p99", shown.p99Ms);
                put("max", shown.maxMs);
                put("lateShare", shown.lateShare);
            }
            std::printf("view: scale %.0f, %.0f columns\n", number(view, "scale"),
                        number(view, "columns"));
            std::printf("cpu per frame: analysis %.2f ms, main thread %.2f ms, webkit %.2f ms, "
                        "total %.2f ms\n",
                        analysisMs, mainMs, webKitMs, totalMs);
            if (interval.native) {
                std::printf("frames: %.1f ms median, %.1f p95, %.1f p99, %.1f max between new "
                            "frames on screen; %.1f%% late\n",
                            number(frames, "median"), number(frames, "p95"), number(frames, "p99"),
                            number(frames, "max"), 100.0 * number(frames, "lateShare"));
            } else {
                std::printf("frames: %.1f ms median, %.1f p95, %.1f p99, %.1f max between new "
                            "frames; %.1f%% late (worst second %.0f)\n",
                            number(frames, "median"), number(frames, "p95"), number(frames, "p99"),
                            number(frames, "max"), 100.0 * number(frames, "lateShare"),
                            number(frames, "worstSecondLate"));
            }
            std::printf("ticks: %.1f ms median, %.1f p99, %.1f max; %.1f%% late\n",
                        number(ticks, "median"), number(ticks, "p99"), number(ticks, "max"),
                        100.0 * number(ticks, "lateShare"));
            std::printf("edge motion: %.2f ms p99, %.2f ms max from steady per frame; %.1f ms "
                        "behind the newest audio at most\n",
                        motion.advanceErrorP99, motion.advanceErrorMax, motion.lagMax);
            judge("frames/s", interval.framesPerSecond, options.minFps, true);
            judge("total CPU (%)", 100.0 * interval.total, options.maxTotal, false);
            judge("analysis thread (%)", 100.0 * interval.analysis, options.maxAnalysis, false);
            judge("late frames (%)", 100.0 * number(frames, "lateShare"), options.maxLateFrames,
                  false);
            judge("frame interval p99 (ms)", number(frames, "p99"), options.maxP99Frame, false);
            judge("analysis per frame (ms)", analysisMs, options.maxAnalysisMs, false);
            judge("webkit per frame (ms)", webKitMs, options.maxWebKitMs, false);
            judge("total per frame (ms)", totalMs, options.maxTotalMs, false);
            if (!options.json.empty()) {
                // Bencher Metric Format: scenario, measure, value. NaN (not measured) is left out.
                nlohmann::json measures = nlohmann::json::object();
                const auto add = [&](const char* name, double value) {
                    if (std::isfinite(value)) {
                        measures[name] = {{"value", value}};
                    }
                };
                add("frames-per-second", interval.framesPerSecond);
                add("frame-interval-median-ms", number(frames, "median"));
                add("frame-interval-p95-ms", number(frames, "p95"));
                add("frame-interval-p99-ms", number(frames, "p99"));
                add("frame-interval-max-ms", number(frames, "max"));
                add("late-frames-percent", 100.0 * number(frames, "lateShare"));
                add("late-frames-worst-second", number(frames, "worstSecondLate"));
                add("tick-interval-median-ms", number(ticks, "median"));
                add("tick-interval-p99-ms", number(ticks, "p99"));
                add("late-ticks-percent", 100.0 * number(ticks, "lateShare"));
                add("analysis-ms-per-frame", analysisMs);
                add("main-ms-per-frame", mainMs);
                add("webkit-ms-per-frame", webKitMs);
                add("total-ms-per-frame", totalMs);
                add("resident-mb", interval.resident);
                add("display-scale", number(view, "scale"));
                add("columns", number(view, "columns"));
                add("edge-advance-error-p99-ms", motion.advanceErrorP99);
                add("edge-advance-error-max-ms", motion.advanceErrorMax);
                add("edge-lag-max-ms", motion.lagMax);
                const nlohmann::json results = {
                    {options.scenario.empty() ? "custom" : options.scenario, measures}};
                std::ofstream(options.json) << results.dump(2) << '\n';
            }
        }

        editor->close();
        [window close];
        IOPMAssertionRelease(noSleep);
        IOPMAssertionRelease(displayAwake);
    }
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, const char* argv[])
{
    try {
        return run(parse(std::span(argv, static_cast<std::size_t>(argc))));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "perf_bench: %s\n", error.what());
        return 1;
    }
}
