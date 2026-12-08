#include "SampleRates.h"
#include "ShowTracks.h"
#include "editor/Session.h"
#include "engine/InstanceRegistry.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace orizon::editor {
namespace {

using protocol::FrameHeader;
using protocol::SettingId;

class RecordingTransport final : public Transport
{
public:
    void sendMessage(const nlohmann::json& message) override { messages.push_back(message); }
    void sendFrame(std::span<const std::byte> /*frame*/) override {}

    [[nodiscard]] std::vector<nlohmann::json> ofType(const std::string& type) const
    {
        std::vector<nlohmann::json> found;
        for (const auto& message : messages) {
            if (message["type"] == type) {
                found.push_back(message);
            }
        }
        return found;
    }

    std::vector<nlohmann::json> messages;
};

// The examples are shared with the TypeScript protocol tests, so field names cannot drift.
nlohmann::json example(const std::string& name)
{
    std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/messages.json");
    return nlohmann::json::parse(file).at(name);
}

class SessionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        engine.prepare(48000.0);
        // These tests use the Trigger time base; Beats is the default.
        engine.settings().set(protocol::SettingId::kTimeBase,
                              static_cast<double>(protocol::TimeBase::kTrigger));
        std::vector<float> tone(48000);
        for (std::size_t i = 0; i < tone.size(); ++i) {
            tone[i] = (i / 50) % 2 == 0 ? 0.5f : -0.5f;
        }
        std::array<const float*, 2> channels{tone.data(), tone.data()};
        engine.captureRing().write(channels.data(), 2, static_cast<int>(tone.size()));
    }

    std::uint32_t producedPointCount()
    {
        std::vector<std::byte> frame;
        if (!analyzer.produce(frame)) {
            return 0;
        }
        std::uint32_t points = 0;
        std::memcpy(&points, frame.data() + FrameHeader::kPointCountOffset, sizeof(points));
        return points;
    }

    engine::Engine engine;
    engine::Analyzer analyzer{engine};
    RecordingTransport transport;
    Session session{engine, analyzer, transport};
};

TEST_F(SessionTest, AnswersHelloWithAFullSnapshot)
{
    session.receive(example("hello"));
    ASSERT_TRUE(session.started());
    const auto snapshots = transport.ofType("snapshot");
    ASSERT_EQ(snapshots.size(), 1u);
    const auto& snapshot = snapshots[0];
    EXPECT_EQ(snapshot["protocolVersion"], protocol::kProtocolVersion);
    EXPECT_EQ(snapshot["sampleRate"], 48000.0);
    EXPECT_EQ(snapshot["inputChannels"], 2);
    EXPECT_EQ(snapshot["settings"].size(), protocol::kSettingCount);
    EXPECT_EQ(snapshot["settings"]["triggerMode"], "auto");
    EXPECT_EQ(snapshot["settings"]["channelViews"], nlohmann::json::array({"left", "right"}));
}

// A page whose editor draws the traces itself is told so; one told nothing (Windows, the showcase)
// draws them, and its snapshot carries neither field.
TEST_F(SessionTest, TellsThePageWhetherTheEditorDrawsTheTraces)
{
    session.receive(example("hello"));
    auto snapshot = transport.ofType("snapshot").back();
    EXPECT_FALSE(snapshot.contains("nativeTraces"));
    EXPECT_FALSE(snapshot.contains("nativeGraphicsLost"));

    Session native{engine, analyzer, transport};
    native.setNativeTraces(true);
    native.receive(example("hello"));
    snapshot = transport.ofType("snapshot").back();
    EXPECT_EQ(snapshot["nativeTraces"], true);
    EXPECT_EQ(snapshot["nativeGraphicsLost"], false);
}

// The diagnostic switch reaches the page in its snapshot, and only while it is on: a page told
// nothing draws no frame barcode.
TEST_F(SessionTest, TellsThePageWhenTheFrameBarcodeIsOn)
{
    session.receive(example("hello"));
    EXPECT_FALSE(transport.ofType("snapshot").back().contains("frameBarcode"));
    Session diagnosing{engine, analyzer, transport};
    diagnosing.setFrameBarcode(true);
    diagnosing.receive(example("hello"));
    EXPECT_EQ(transport.ofType("snapshot").back()["frameBarcode"], true);
}

// Once native drawing stops for good, the page is told at once, and every later snapshot (a page
// reloaded after its process ended) says so too.
TEST_F(SessionTest, TellsThePageWhenNativeDrawingStopsForGood)
{
    session.setNativeTraces(true);
    session.nativeGraphicsLost();
    EXPECT_TRUE(transport.ofType("nativeGraphicsLost").empty()) << "no page yet";
    session.receive(example("hello"));
    EXPECT_EQ(transport.ofType("snapshot").back()["nativeGraphicsLost"], true);

    Session started{engine, analyzer, transport};
    started.setNativeTraces(true);
    started.receive(example("hello"));
    started.nativeGraphicsLost();
    EXPECT_EQ(transport.ofType("nativeGraphicsLost").size(), 1U);
    started.receive(example("hello"));
    EXPECT_EQ(transport.ofType("snapshot").back()["nativeGraphicsLost"], true);
}

TEST_F(SessionTest, HelloSetsTheTraceWidthInDevicePixels)
{
    engine.settings().set(SettingId::kTriggerSpan, 0.1); // 4800 samples: more than the columns.
    session.receive(example("hello"));                   // 640 CSS px at 2x.
    EXPECT_EQ(producedPointCount(), 1280u);
}

// A page loaded again in the same editor (after its process ended) says hello again and gets a
// frame, though no audio arrived since the last one and nothing else changed.
TEST_F(SessionTest, DrawsAFrameForAPageThatSaysHelloAgain)
{
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kFree));
    engine.settings().set(SettingId::kFreeSpan, 0.1);
    session.receive(example("hello"));
    ASSERT_GT(producedPointCount(), 0u);
    EXPECT_EQ(producedPointCount(), 0u) << "nothing new";
    session.receive(example("hello"));
    EXPECT_GT(producedPointCount(), 0u) << "the page loaded again";
}

TEST_F(SessionTest, RejectsAProtocolMismatch)
{
    auto hello = example("hello");
    hello["protocolVersion"] = protocol::kProtocolVersion + 1;
    session.receive(hello);
    EXPECT_FALSE(session.started());
    const auto errors = transport.ofType("error");
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0]["code"], "protocolMismatch");
    EXPECT_TRUE(transport.ofType("snapshot").empty());
}

// The error names the version the page sent, as it sent it: any number JSON can carry, however
// large or fractional, not one cast to an integer that cannot hold it.
TEST_F(SessionTest, NamesTheVersionAMismatchedPageSent)
{
    for (const auto& [sent, named] : std::vector<std::pair<nlohmann::json, std::string>>{
             {protocol::kProtocolVersion + 1, std::to_string(protocol::kProtocolVersion + 1)},
             {3.5, "3.5"},
             {1e19, "1e+19"}, // Just past what a 64-bit integer holds.
             {5e89, "5e+89"},
             {-1e300, "-1e+300"},
             {"4", "unknown"}}) {
        SCOPED_TRACE(sent.dump());
        transport.messages.clear();
        auto hello = example("hello");
        hello["protocolVersion"] = sent;
        session.receive(hello);
        const auto errors = transport.ofType("error");
        ASSERT_EQ(errors.size(), 1u);
        EXPECT_NE(errors[0]["message"].get<std::string>().find("protocol version " + named + ";"),
                  std::string::npos)
            << errors[0]["message"];
    }
}

TEST_F(SessionTest, IgnoresMessagesBeforeHello)
{
    session.receive(example("setSetting"));
    EXPECT_TRUE(transport.messages.empty());
    EXPECT_EQ(engine.settings().get().value(SettingId::kTriggerMode), 0.0);
}

TEST_F(SessionTest, AppliesValidSettingsAndEchoesThem)
{
    session.receive(example("hello"));
    session.receive(example("setSetting"));
    session.receive(example("setSettingFlags"));
    session.receive(example("setSettingNumber"));
    EXPECT_EQ(engine.settings().get().value(SettingId::kTriggerMode), 1.0);
    EXPECT_EQ(engine.settings().get().value(SettingId::kChannelViews), 0b1100);
    EXPECT_EQ(engine.settings().get().value(SettingId::kTriggerSpan), 0.5);
    const auto echoes = transport.ofType("stateChanged");
    ASSERT_EQ(echoes.size(), 3u);
    EXPECT_EQ(echoes[0]["name"], "triggerMode");
    EXPECT_EQ(echoes[0]["value"], "normal");
    EXPECT_EQ(echoes[1]["value"], nlohmann::json::array({"mid", "side"}));
}

TEST_F(SessionTest, AnswersAnInvalidValueWithTheValueKept)
{
    session.receive(example("hello"));
    session.receive({{"type", "setSetting"}, {"name", "triggerSpan"}, {"value", 99.0}});
    const auto echoes = transport.ofType("stateChanged");
    ASSERT_EQ(echoes.size(), 1u);
    EXPECT_EQ(echoes[0]["value"], 1.0) << "the control snaps back to the stored value";
}

TEST_F(SessionTest, IgnoresUnknownSettingsAndMessageTypes)
{
    session.receive(example("hello"));
    transport.messages.clear();
    session.receive({{"type", "setSetting"}, {"name", "loudness"}, {"value", 1}});
    session.receive({{"type", "teleport"}});
    EXPECT_TRUE(transport.messages.empty());
}

TEST_F(SessionTest, ReportsHostStateChanges)
{
    session.receive(example("hello"));
    transport.messages.clear();
    engine::Settings restored = engine.settings().get();
    restored.set(SettingId::kTriggerLevel, 0.5);
    engine.settings().replace(restored);
    session.sync();
    const auto echoes = transport.ofType("stateChanged");
    ASSERT_EQ(echoes.size(), 1u) << "only the changed setting";
    EXPECT_EQ(echoes[0]["name"], "triggerLevel");
    session.sync();
    EXPECT_EQ(transport.ofType("stateChanged").size(), 1u) << "nothing new the second time";
}

// A project's rate, or the track's channels, can change with the editor open.
TEST_F(SessionTest, SendsTheSnapshotAgainWhenTheAudioFormatChanges)
{
    session.receive(example("hello"));
    transport.messages.clear();
    session.sync();
    EXPECT_TRUE(transport.ofType("snapshot").empty()) << "nothing changed";
    engine.prepare(96000.0);
    session.sync();
    ASSERT_EQ(transport.ofType("snapshot").size(), 1u);
    EXPECT_EQ(transport.ofType("snapshot")[0]["sampleRate"], 96000.0);
    engine.setInputChannels(1);
    session.sync();
    ASSERT_EQ(transport.ofType("snapshot").size(), 2u);
    EXPECT_EQ(transport.ofType("snapshot")[1]["inputChannels"], 1);
}

// The host changes the sample rate or the track's channels with no new audio, as when it has
// stopped processing: the page gets a frame for the new format, not only a snapshot, or it keeps
// the old rate's times (visibleSamples) or a stereo track's views on a mono one.
struct FormatCase
{
    double rate = 48000.0;
    int channels = 2;
};

class SessionFormat : public SessionTest, public ::testing::WithParamInterface<FormatCase>
{
};

TEST_P(SessionFormat, DrawsAFrameForANewFormatWithoutNewAudio)
{
    const FormatCase c = GetParam();
    constexpr double kSpan = 0.1;
    engine.settings().set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kFree));
    engine.settings().set(SettingId::kFreeSpan, kSpan);
    session.receive(example("hello"));
    std::vector<std::byte> frame;
    ASSERT_TRUE(analyzer.produce(frame));
    const auto stereoViews = std::to_integer<std::uint8_t>(frame.at(FrameHeader::kViewsOffset));
    ASSERT_FALSE(analyzer.produce(frame)) << "nothing new";

    transport.messages.clear();
    engine.prepare(c.rate);
    engine.setInputChannels(c.channels);
    session.sync();
    ASSERT_EQ(transport.ofType("snapshot").size(), 1u);
    ASSERT_TRUE(analyzer.produce(frame)) << "a frame for the new format";
    // The span in samples at the new rate, to within a column; the rates differ by 9 % or more.
    float visible = 0.0f;
    std::memcpy(&visible, frame.data() + FrameHeader::kVisibleSamplesOffset, sizeof(visible));
    EXPECT_NEAR(visible, kSpan * c.rate, 0.01 * kSpan * c.rate);
    const auto views = std::to_integer<std::uint8_t>(frame.at(FrameHeader::kViewsOffset));
    if (c.channels == 1) {
        EXPECT_NE(views, stereoViews) << "a mono track shows its one channel";
    } else {
        EXPECT_EQ(views, stereoViews);
    }
}

std::vector<FormatCase> formatChanges()
{
    std::vector<FormatCase> cases;
    // A rate whose capture has another size empties it, leaving nothing to draw until audio
    // arrives; the others keep the audio shown.
    for (const double rate : engine::kSampleRates) {
        if (engine::CaptureRing::capacityFor(rate) != engine::CaptureRing::capacityFor(48000.0)) {
            continue;
        }
        for (const int channels : {1, 2}) {
            if (rate != 48000.0 || channels != 2) { // The format the fixture starts with.
                cases.push_back({.rate = rate, .channels = channels});
            }
        }
    }
    return cases;
}

INSTANTIATE_TEST_SUITE_P(EveryFormat, SessionFormat, ::testing::ValuesIn(formatChanges()),
                         [](const ::testing::TestParamInfo<FormatCase>& info) {
                             return std::to_string(static_cast<int>(info.param.rate)) + "Hz_" +
                                    (info.param.channels == 1 ? "Mono" : "Stereo");
                         });

// The multi-track view's lanes reach the page once, and again whenever they change.
TEST_F(SessionTest, ReportsTheMultiTrackLanes)
{
    engine.settings().set(protocol::SettingId::kTimeBase,
                          static_cast<double>(protocol::TimeBase::kBeats));
    engine.settings().set(protocol::SettingId::kBeatSpan,
                          static_cast<double>(protocol::BeatSpan::kEighthBar));
    engine.settings().set(protocol::SettingId::kDisplayMode,
                          static_cast<double>(protocol::DisplayMode::kMulti));
    engine.setTrackInfo({.name = "Kick", .colour = 0xe03030, .index = std::nullopt});
    // The host plays, reporting its tempo: a Beats sweep is placed by it.
    engine.timeline().advance(
        {.playing = true, .positionValid = true, .tempoValid = true, .tempo = 120.0}, 48000,
        48000.0);
    session.receive(example("hello"));
    ASSERT_GT(producedPointCount(), 0u);
    session.sync();
    auto lanes = transport.ofType("lanes");
    ASSERT_EQ(lanes.size(), 1u);
    EXPECT_EQ(lanes[0]["laneSet"], analyzer.laneSet().id);
    EXPECT_FALSE(lanes[0].contains("hidden")) << "every track shown has a lane";
    ASSERT_EQ(lanes[0]["lanes"].size(), 1u);
    EXPECT_EQ(lanes[0]["lanes"][0]["name"], "Kick");
    EXPECT_EQ(lanes[0]["lanes"][0]["colour"], 0xe03030);
    EXPECT_EQ(lanes[0]["lanes"][0]["own"], true);
    EXPECT_EQ(lanes[0]["lanes"][0]["id"], 0) << "an unregistered engine's own lane";
    EXPECT_FALSE(lanes[0]["lanes"][0].contains("compared")) << "Compare takes every lane";
    EXPECT_EQ(lanes[0]["lanes"][0]["instance"], 0) << "its track's only instance";

    session.sync();
    EXPECT_EQ(transport.ofType("lanes").size(), 1u) << "nothing new";
    engine.setTrackInfo({.name = "Kick 2", .colour = std::nullopt, .index = std::nullopt});
    producedPointCount();
    session.sync();
    lanes = transport.ofType("lanes");
    ASSERT_EQ(lanes.size(), 2u);
    EXPECT_EQ(lanes[1]["lanes"][0]["name"], "Kick 2");
    EXPECT_TRUE(lanes[1]["lanes"][0]["colour"].is_null());
}

// A few instances on one host clock, the last one's editor open: every instance is in Multi and
// in Beats, playing at a known tempo, so that the first frame draws.
struct Instances
{
    std::shared_ptr<engine::Engine> add(const char* name)
    {
        auto instance = std::make_shared<engine::Engine>();
        instance->prepare(48000.0);
        instance->settings().set(SettingId::kTimeBase,
                                 static_cast<double>(protocol::TimeBase::kBeats));
        instance->settings().set(SettingId::kBeatSpan,
                                 static_cast<double>(protocol::BeatSpan::kEighthBar));
        instance->settings().set(SettingId::kDisplayMode,
                                 static_cast<double>(protocol::DisplayMode::kMulti));
        instance->setTrackInfo({.name = name, .colour = std::nullopt, .index = std::nullopt});
        const std::vector<float> level(48000, 0.5f);
        std::array<const float*, 2> channels{level.data(), level.data()};
        instance->captureRing().write(channels.data(), 2, static_cast<int>(level.size()));
        // The host plays, reporting its tempo: a Beats sweep is placed by it.
        instance->timeline().advance(
            {.playing = true, .positionValid = true, .tempoValid = true, .tempo = 120.0}, 48000,
            48000.0);
        registry.add(instance);
        return instance;
    }

    [[nodiscard]] std::uint64_t idOf(const std::shared_ptr<engine::Engine>& instance) const
    {
        for (const auto& member : registry.members()) {
            if (member.engine == instance) {
                return member.serial;
            }
        }
        return 0;
    }

    engine::InstanceRegistry registry;
};

// Two instances on one track, as before and after an effect, reach the page numbered in the order
// they were added, in the lanes and in the list of tracks: the page draws each lane's number and
// its shade of the track's colour from it.
TEST(SessionLanes, NumbersTheInstancesThatShareATrack)
{
    Instances instances;
    const auto before = instances.add("Bass");
    const auto own = instances.add("Bass");
    engine::showEveryTrack(instances.registry, *own);
    engine::Analyzer analyzer(*own, instances.registry);
    RecordingTransport transport;
    Session session{*own, analyzer, transport};
    session.receive(example("hello"));
    std::vector<std::byte> frame;
    ASSERT_TRUE(analyzer.produce(frame));
    session.sync();
    const auto lanes = transport.ofType("lanes");
    ASSERT_EQ(lanes.size(), 1u);
    ASSERT_EQ(lanes[0]["lanes"].size(), 2u);
    for (const auto& lane : lanes[0]["lanes"]) {
        EXPECT_EQ(lane["instance"], lane["own"] == true ? 2 : 1) << lane.dump();
    }
    const auto tracks = transport.ofType("tracks");
    ASSERT_EQ(tracks.size(), 1u);
    for (const auto& track : tracks[0]["tracks"]) {
        EXPECT_EQ(track["instance"], track["own"] == true ? 2 : 1) << track.dump();
    }
}

// The page lists every instance in the process to choose the tracks Multi shows: the list reaches
// it with the first Multi frame, says which are shown, and comes again when it changes and to a
// page that says hello again (the editor reopened), never when nothing changed.
TEST(SessionLanes, SendsTheTrackListWhenItChangesAndToAPageThatSaysHello)
{
    Instances instances;
    const auto own = instances.add("Kick");
    const auto bass = instances.add("Bass");
    engine::Analyzer analyzer(*own, instances.registry);
    RecordingTransport transport;
    Session session{*own, analyzer, transport};
    session.receive(example("hello"));
    std::vector<std::byte> frame;
    ASSERT_TRUE(analyzer.produce(frame));
    session.sync();
    auto tracks = transport.ofType("tracks");
    ASSERT_EQ(tracks.size(), 1u);
    ASSERT_EQ(tracks[0]["tracks"].size(), 2u);
    EXPECT_EQ(tracks[0]["tracks"][0]["name"], "Kick");
    EXPECT_EQ(tracks[0]["tracks"][0]["own"], true);
    EXPECT_EQ(tracks[0]["tracks"][0]["shown"], true) << "this track is always shown";
    EXPECT_EQ(tracks[0]["tracks"][1]["name"], "Bass");
    EXPECT_EQ(tracks[0]["tracks"][1]["id"], instances.idOf(bass));
    EXPECT_EQ(tracks[0]["tracks"][1]["shown"], false) << "listed, not shown until ticked";
    ASSERT_EQ(transport.ofType("lanes").back()["lanes"].size(), 1u);

    session.sync();
    EXPECT_EQ(transport.ofType("tracks").size(), 1u) << "nothing new";

    // Another instance comes: listed, and the lanes are as they were.
    const auto hat = instances.add("Hat");
    analyzer.redraw();
    ASSERT_TRUE(analyzer.produce(frame));
    session.sync();
    tracks = transport.ofType("tracks");
    ASSERT_EQ(tracks.size(), 2u);
    ASSERT_EQ(tracks[1]["tracks"].size(), 3u);
    EXPECT_EQ(tracks[1]["tracks"][2]["shown"], false);
    EXPECT_EQ(transport.ofType("lanes").size(), 1u) << "the lanes did not change";

    // The editor reopened: the page says hello again, and is told the list and the lanes again.
    session.receive(example("hello"));
    session.sync();
    EXPECT_EQ(transport.ofType("tracks").size(), 3u);
    EXPECT_EQ(transport.ofType("lanes").size(), 2u);
}

// Ticking tracks in the page shows them: their lanes follow, in the host's order, and the list
// says so. Ids that are not numbers, this track's own, repeated ones and ones of no instance are
// ignored; more than Multi shows are cut to the first.
TEST(SessionLanes, ShowsTheTracksThePageTicks)
{
    Instances instances;
    const auto own = instances.add("Kick");
    std::vector<std::shared_ptr<engine::Engine>> others;
    others.reserve(20);
    for (int index = 0; index < 20; ++index) {
        others.push_back(instances.add(("Track " + std::to_string(index + 2)).c_str()));
    }
    engine::Analyzer analyzer(*own, instances.registry);
    RecordingTransport transport;
    Session session{*own, analyzer, transport};
    session.receive(example("hello"));
    std::vector<std::byte> frame;
    ASSERT_TRUE(analyzer.produce(frame));
    session.sync();
    const auto lanesNow = [&] {
        analyzer.redraw();
        EXPECT_TRUE(analyzer.produce(frame));
        session.sync();
        std::vector<std::string> names;
        const auto sets = transport.ofType("lanes");
        for (const auto& lane : sets.back()["lanes"]) {
            names.push_back(lane["name"].get<std::string>());
        }
        return names;
    };

    session.receive({{"type", "showTracks"},
                     {"ids",
                      {instances.idOf(others[2]), "4", instances.idOf(own),
                       instances.idOf(others[0]), instances.idOf(others[2]), 99999, -3, 1.5}}});
    EXPECT_EQ(lanesNow(), (std::vector<std::string>{"Kick", "Track 2", "Track 4"}));
    const auto listed = transport.ofType("tracks").back()["tracks"];
    ASSERT_EQ(listed.size(), 21u);
    EXPECT_EQ(listed[1]["shown"], true);
    EXPECT_EQ(listed[2]["shown"], false);
    EXPECT_EQ(listed[3]["shown"], true);

    nlohmann::json every = nlohmann::json::array();
    for (const auto& other : others) {
        every.push_back(instances.idOf(other));
    }
    session.receive({{"type", "showTracks"}, {"ids", every}});
    EXPECT_EQ(lanesNow().size(), protocol::kMaxShownTracks) << "this track and fourteen others";

    session.receive({{"type", "showTracks"}, {"ids", nlohmann::json::array()}});
    EXPECT_EQ(lanesNow(), (std::vector<std::string>{"Kick"}));

    // Not a list: ignored, the tracks stay as they are.
    session.receive({{"type", "showTracks"}, {"ids", instances.idOf(others[0])}});
    session.receive({{"type", "showTracks"}});
    EXPECT_EQ(lanesNow(), (std::vector<std::string>{"Kick"}));
}

TEST_F(SessionTest, ForwardsViewCommandsToTheAnalyzer)
{
    session.receive(example("hello"));
    session.receive(example("viewport")); // 500 CSS px at 1.5x.
    EXPECT_EQ(producedPointCount(), 750u);

    session.receive(example("freeze"));
    std::vector<std::byte> frame;
    ASSERT_TRUE(analyzer.produce(frame));
    std::uint8_t flags = 0;
    std::memcpy(&flags, frame.data() + FrameHeader::kFlagsOffset, sizeof(flags));
    EXPECT_NE(flags & static_cast<std::uint8_t>(protocol::FrameFlag::kFrozen), 0);
}

// A page that misbehaves and asks for a trace area far wider than any display gets no more
// columns than the cap, so the analyser's buffers stay bounded; the widest display there is gets
// every column it has.
TEST_F(SessionTest, CapsTheTraceWidthAPageCanAskFor)
{
    session.receive(example("hello"));
    nlohmann::json viewport = example("viewport");
    viewport["viewWidth"] = 7680; // An 8K display,
    viewport["pixelRatio"] = 2;   // at twice its density.
    session.receive(viewport);
    EXPECT_EQ(producedPointCount(), 15360u) << "the widest display, whole";

    viewport["viewWidth"] = 1e9;
    session.receive(viewport);
    EXPECT_EQ(producedPointCount(), Session::kMaxColumns) << "far wider than any display";
}

TEST_F(SessionTest, ForwardsTheViewToTheAnalyzer)
{
    engine.settings().set(SettingId::kTriggerSpan, 0.1);
    session.receive(example("hello"));
    session.receive(example("view")); // A quarter of the span.
    std::vector<std::byte> frame;
    ASSERT_TRUE(analyzer.produce(frame));
    float visibleSamples = 0.0f;
    std::memcpy(&visibleSamples, frame.data() + FrameHeader::kVisibleSamplesOffset,
                sizeof(visibleSamples));
    EXPECT_EQ(visibleSamples, 1200.0f);
}

TEST_F(SessionTest, CanBeRestartedWithAnotherHello)
{
    session.receive(example("hello"));
    session.receive(example("hello"));
    EXPECT_EQ(transport.ofType("snapshot").size(), 2u);
}

// Fault injection: a page that never loads, or never finishes its handshake, never says hello.

// Changes the host makes while no page listens: a setting (setState), the sample rate, the track's
// channels and, in the multi-track view, the lanes.
void changeEverythingTheSessionReports(engine::Engine& engine, engine::Analyzer& analyzer)
{
    engine::Settings restored = engine.settings().get();
    restored.set(SettingId::kTriggerLevel, 0.5);
    restored.set(SettingId::kDisplayMode, static_cast<double>(protocol::DisplayMode::kMulti));
    restored.set(SettingId::kTimeBase, static_cast<double>(protocol::TimeBase::kBeats));
    restored.set(SettingId::kBeatSpan, static_cast<double>(protocol::BeatSpan::kEighthBar));
    engine.settings().replace(restored);
    engine.prepare(96000.0);
    engine.setInputChannels(1);
    engine.setTrackInfo({.name = "Kick", .colour = std::nullopt, .index = std::nullopt});
    analyzer.setColumns(640);
    std::vector<std::byte> frame;
    EXPECT_TRUE(analyzer.produce(frame)); // Builds the lane set.
    EXPECT_NE(analyzer.laneSet().id, 0u);
}

// Nothing is sent or queued for a page that never said hello, however long the editor stays open
// and whatever the host changes meanwhile; a page that loads late gets the state as it is then,
// once, with no backlog of changes.
TEST_F(SessionTest, SendsNothingUntilThePageSaysHello)
{
    for (int tick = 0; tick < 100; ++tick) {
        session.sync();
        if (tick == 50) {
            changeEverythingTheSessionReports(engine, analyzer);
        }
    }
    EXPECT_FALSE(session.started());
    EXPECT_TRUE(transport.messages.empty());

    session.receive(example("hello"));
    ASSERT_TRUE(session.started());
    const auto snapshots = transport.ofType("snapshot");
    ASSERT_EQ(snapshots.size(), 1u);
    EXPECT_EQ(snapshots[0]["sampleRate"], 96000.0);
    EXPECT_EQ(snapshots[0]["inputChannels"], 1);
    EXPECT_EQ(snapshots[0]["settings"]["triggerLevel"], 0.5);
    EXPECT_EQ(snapshots[0]["settings"]["displayMode"], "multi");
    EXPECT_TRUE(transport.ofType("stateChanged").empty()) << "the snapshot already holds them";
    EXPECT_EQ(transport.ofType("lanes").size(), 1u);
    EXPECT_EQ(transport.messages.size(), 2u);
}

// A page that speaks another protocol version stays unstarted: after its one error, the host's
// changes and its own requests send nothing more.
TEST_F(SessionTest, SendsNothingMoreAfterARejectedHello)
{
    auto hello = example("hello");
    hello["protocolVersion"] = protocol::kProtocolVersion + 1;
    session.receive(hello);
    ASSERT_EQ(transport.messages.size(), 1u);
    changeEverythingTheSessionReports(engine, analyzer);
    session.sync();
    session.receive(example("setSetting"));
    EXPECT_FALSE(session.started());
    EXPECT_EQ(transport.messages.size(), 1u);
    EXPECT_EQ(engine.settings().get().value(SettingId::kTriggerMode), 0.0);
}

// What a frame shows that the page's messages can change.
struct FrameFacts
{
    std::uint32_t pointCount = 0;
    std::uint8_t flags = 0;
    double viewStart = 0.0;
    double viewEnd = 0.0;
    float visibleSamples = 0.0f;

    bool operator==(const FrameFacts&) const = default;
};

FrameFacts produceFacts(engine::Analyzer& analyzer)
{
    std::vector<std::byte> frame;
    EXPECT_TRUE(analyzer.produce(frame));
    FrameFacts facts;
    if (frame.size() < FrameHeader::kSize) {
        return facts;
    }
    std::memcpy(&facts.pointCount, frame.data() + FrameHeader::kPointCountOffset,
                sizeof(facts.pointCount));
    std::memcpy(&facts.flags, frame.data() + FrameHeader::kFlagsOffset, sizeof(facts.flags));
    std::memcpy(&facts.viewStart, frame.data() + FrameHeader::kViewStartOffset,
                sizeof(facts.viewStart));
    std::memcpy(&facts.viewEnd, frame.data() + FrameHeader::kViewEndOffset, sizeof(facts.viewEnd));
    std::memcpy(&facts.visibleSamples, frame.data() + FrameHeader::kVisibleSamplesOffset,
                sizeof(facts.visibleSamples));
    return facts;
}

// Every message but hello: each shared example, and a bare message of every protocol type.
struct EarlyMessage
{
    std::string name;
    nlohmann::json message;
};

std::vector<EarlyMessage> earlyMessages()
{
    std::vector<EarlyMessage> messages;
    std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/messages.json");
    const nlohmann::json examples = nlohmann::json::parse(file);
    for (const auto& [name, message] : examples.items()) {
        if (message.is_object() && message.value("type", "") != "hello") {
            messages.push_back({.name = name, .message = message});
        }
    }
    for (const std::string_view type : protocol::kMessageTypeNames) {
        if (type != "hello") {
            messages.push_back(
                {.name = "bare_" + std::string(type), .message = {{"type", std::string(type)}}});
        }
    }
    return messages;
}

// NOLINTNEXTLINE(readability-identifier-naming): the name GoogleTest looks for.
void PrintTo(const EarlyMessage& early, std::ostream* out)
{
    *out << early.message.dump();
}

class MessageBeforeHello : public SessionTest, public ::testing::WithParamInterface<EarlyMessage>
{
};

// A page that sends before its hello (or whose hello was lost) changes nothing and gets no answer:
// the settings, and what the analyzer draws, stay as an untouched session would have them.
TEST_P(MessageBeforeHello, ChangesNothing)
{
    engine.settings().set(SettingId::kTriggerSpan, 0.1);
    engine::Analyzer untouched{engine};
    analyzer.setColumns(640);
    untouched.setColumns(640);
    const engine::Settings before = engine.settings().get();
    session.receive(GetParam().message);
    EXPECT_FALSE(session.started());
    EXPECT_TRUE(transport.messages.empty());
    EXPECT_EQ(engine.settings().get(), before);
    EXPECT_EQ(produceFacts(analyzer), produceFacts(untouched));
}

INSTANTIATE_TEST_SUITE_P(PageNeverLoads, MessageBeforeHello, ::testing::ValuesIn(earlyMessages()),
                         [](const ::testing::TestParamInfo<EarlyMessage>& info) {
                             return info.param.name;
                         });

} // namespace
} // namespace orizon::editor
