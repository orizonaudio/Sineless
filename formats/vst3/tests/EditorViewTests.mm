#include "Editor.h"
#include "FitStates.h"
#include "MacPageTesting.h"
#include "ShowTracks.h"
#include "editor/EditorCore.h"
#include "editor/Transport.h"
#include "engine/Engine.h"
#include "engine/InstanceRegistry.h"
#include "pluginterfaces/gui/iplugview.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#include <chrono>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Stands in for the host's view hierarchy and records keystrokes forwarded to it.
@interface OrizonTestKeyRecorder : NSView {
    int keyDowns;
}
- (int)keyDownCount;
@end

@implementation OrizonTestKeyRecorder
- (BOOL)acceptsFirstResponder
{
    return YES;
}
- (void)keyDown:(NSEvent*)event
{
    (void)event;
    ++keyDowns;
}
- (int)keyDownCount
{
    return keyDowns;
}
@end

// The VST3 view (Editor, an IPlugView) in a real window with WKWebView: what the view and a VST3
// host agree on, which is the window type, the size constraint, the sizes the view asks its host
// for and the host grants or refuses, the size it opens at, and its close. What the editor does
// whatever the plugin format is tested on the bare core, in editor/tests/EditorTests.mm.

namespace orizon::vst3 {
namespace {

using namespace Steinberg;
using namespace orizon::editor;
using testing::evaluate;
using testing::hasSnapshot;
using testing::kPageTimeout;
using testing::pumpUntil;

class EditorTest : public ::testing::Test
{
protected:
    // The page draws the traces, as on Windows: the sizes are the same either way.
    static void SetUpTestSuite()
    {
        [NSApplication sharedApplication];
        EditorCore::setNativeTraces(false);
    }
    static void TearDownTestSuite() { EditorCore::setNativeTraces(true); }

    NSWindow* makeWindow(NSView* content)
    {
        NSWindow* window =
            [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, EditorCore::kDefaultWidth,
                                                             EditorCore::kDefaultHeight)
                                        styleMask:NSWindowStyleMaskTitled
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
        window.releasedWhenClosed = NO;
        window.contentView = content;
        return window;
    }

    IPtr<Editor>
    makeEditor(std::vector<std::string>& received,
               std::shared_ptr<engine::Engine> engine = std::make_shared<engine::Engine>())
    {
        return owned(new Editor(std::move(engine), [&received](std::string_view message) {
            received.emplace_back(message);
        }));
    }
};

// With the embedded fonts as WebKit renders them, everything fits, the wordmark included, at the
// minimum and the default size, in every state that changes the labels' widths.
TEST_F(EditorTest, FitsTheMinimumAndDefaultSizesInEveryState)
{
    auto engine = std::make_shared<engine::Engine>();
    NSView* parent = [[NSView alloc] init];
    NSWindow* window = makeWindow(parent);
    std::vector<std::string> received;
    auto editor = makeEditor(received, engine);
    ASSERT_EQ(editor->attached((__bridge void*)parent, kPlatformTypeNSView), kResultTrue);
    auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout));
    ViewRect minimum(0, 0, 0, 0);
    editor->checkSizeConstraint(&minimum);
    for (ViewRect size :
         {minimum, ViewRect(0, 0, EditorCore::kDefaultWidth, EditorCore::kDefaultHeight)}) {
        ASSERT_EQ(editor->onSize(&size), kResultTrue);
        ASSERT_TRUE(pumpUntil(
            [&] {
                return evaluate(webView, @"String(innerWidth)") == std::to_string(size.getWidth());
            },
            std::chrono::seconds(5)));
        EXPECT_EQ(evaluate(webView, @(fit::kWordmarkScript)), "shown")
            << "the wordmark at " << size.getWidth();
        for (const fit::State& state : fit::states()) {
            engine::Settings settings;
            for (const auto& [id, value] : state.settings) {
                ASSERT_TRUE(settings.set(id, value)) << state.name; // Not refused.
            }
            engine->settings().replace(settings);
            // A state sync or more.
            pumpUntil([] { return false; }, std::chrono::milliseconds(400));
            if (!state.script.empty()) {
                evaluate(webView,
                         [NSString stringWithUTF8String:std::string(state.script).c_str()]);
                pumpUntil([] { return false; }, std::chrono::milliseconds(200));
            }
            EXPECT_EQ(evaluate(webView, @(fit::kOverflowScript)), "")
                << state.name << " at " << size.getWidth();
            EXPECT_LE(std::stoi(evaluate(webView, @(fit::kChromeScript))),
                      EditorCore::kChromeHeight)
                << state.name << " at " << size.getWidth();
        }
    }
    EXPECT_EQ(editor->removed(), kResultOk);
    [window close];
}

TEST_F(EditorTest, SupportsOnlyNSView)
{
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    EXPECT_EQ(editor->isPlatformTypeSupported(kPlatformTypeNSView), kResultTrue);
    EXPECT_EQ(editor->isPlatformTypeSupported(kPlatformTypeHWND), kResultFalse);
}

TEST_F(EditorTest, EnforcesMinimumSize)
{
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    ViewRect rect(0, 0, 100, 100);
    EXPECT_EQ(editor->checkSizeConstraint(&rect), kResultTrue);
    EXPECT_EQ(rect.getWidth(), EditorCore::kMinimumWidth);
    EXPECT_EQ(rect.getHeight(), EditorCore::kMinimumHeight);
}

// Stands in for the host's window: records the sizes the editor asks for, and grants them, by
// calling onSize as the VST3 contract has it or, like some hosts, without; or refuses them.
class TestFrame final : public IPlugFrame
{
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (FUnknownPrivate::iidEqual(iid, IPlugFrame::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override
    {
        requested = *newSize;
        ++requests;
        if (refuses) {
            return kResultFalse;
        }
        return callsOnSize ? view->onSize(newSize) : kResultTrue;
    }

    ViewRect requested;
    int requests = 0;
    bool callsOnSize = true;
    bool refuses = false;
};

// With stacked lanes on show, the minimum height grows so that every lane fits its label, and the
// editor asks the host for the room once per change.
TEST_F(EditorTest, GrowsTheMinimumHeightWithStackedLanes)
{
    for (const bool callsOnSize : {true, false}) {
        SCOPED_TRACE(callsOnSize ? "host calls onSize" : "host resizes without onSize");
        auto own = std::make_shared<engine::Engine>();
        own->settings().set(protocol::SettingId::kDisplayMode,
                            static_cast<double>(protocol::DisplayMode::kMulti));
        own->settings().set(protocol::SettingId::kViewLayout,
                            static_cast<double>(protocol::ViewLayout::kStacked));
        // Fifteen tracks, the most Multi shows: more than the default window's height fits.
        std::vector<std::shared_ptr<engine::Engine>> group{own};
        for (int track = 1; track < 15; ++track) {
            group.push_back(std::make_shared<engine::Engine>());
        }
        for (const auto& engine : group) {
            engine::InstanceRegistry::shared().add(engine);
        }
        engine::showEveryTrack(engine::InstanceRegistry::shared(), *own);
        TestFrame frame; // Outlives the editor, which keeps a pointer to it.
        frame.callsOnSize = callsOnSize;
        std::vector<std::string> received;
        auto editor = makeEditor(received, own);
        editor->setFrame(&frame);
        NSView* content = [[OrizonTestKeyRecorder alloc] initWithFrame:NSMakeRect(0, 0, 900, 500)];
        NSWindow* window = makeWindow(content);
        ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);

        const int wanted = EditorCore::kChromeHeight + 15 * EditorCore::kMinimumLaneHeight;
        ASSERT_TRUE(pumpUntil([&] { return frame.requests > 0; }, kPageTimeout))
            << "the editor asks for the height its fifteen lanes need";
        EXPECT_EQ(frame.requested.getHeight(), wanted);
        EXPECT_EQ(editor->getRect().getHeight(), wanted) << "granted";
        auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
        EXPECT_EQ(webView.frame.size.height, wanted) << "the page has the room";
        ViewRect rect(0, 0, 100, 100);
        EXPECT_EQ(editor->checkSizeConstraint(&rect), kResultTrue);
        EXPECT_EQ(rect.getHeight(), wanted);

        own->settings().set(protocol::SettingId::kViewLayout,
                            static_cast<double>(protocol::ViewLayout::kOverlaid));
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 2; }, kPageTimeout))
            << "overlaid lanes share the screen: the window returns to the size chosen";
        EXPECT_EQ(editor->core().minimumHeight(), EditorCore::kMinimumHeight);
        EXPECT_EQ(frame.requested.getHeight(), EditorCore::kDefaultHeight);
        EXPECT_EQ(editor->getRect().getHeight(), EditorCore::kDefaultHeight) << "granted";
        EXPECT_FALSE(own->editorSize() && own->editorSize()->height == wanted)
            << "the room for the lanes is never the size saved";
        auto reopened = makeEditor(received, own);
        EXPECT_EQ(reopened->getRect().getHeight(), EditorCore::kDefaultHeight)
            << "opens again at the size chosen, not the one the lanes forced";

        editor->removed();
        [window close];
        for (const auto& engine : group) {
            engine::InstanceRegistry::shared().remove(*engine);
        }
    }
}

// What the page sends when the user drags its resize grip; `fields` is the message's body.
void postResize(WKWebView* webView, const std::string& fields)
{
    evaluate(
        webView,
        [NSString stringWithFormat:@"window.webkit.messageHandlers.orizon.postMessage("
                                   @"JSON.stringify({type: '%s', %s})); ''",
                                   std::string(messageName(protocol::MessageType::kResize)).c_str(),
                                   fields.c_str()]);
}
void dragGrip(WKWebView* webView, int width, int height)
{
    postResize(webView, "width: " + std::to_string(width) + ", height: " + std::to_string(height));
}

// Dragging the editor's resize grip asks the host for that size, which works in hosts that offer
// no edge of their own to drag; never smaller than the editor's minimum, and nothing for a size
// that is not one.
TEST_F(EditorTest, AsksTheHostForTheSizeTheGripIsDraggedTo)
{
    for (const bool callsOnSize : {true, false}) {
        SCOPED_TRACE(callsOnSize ? "host calls onSize" : "host resizes without onSize");
        TestFrame frame; // Outlives the editor, which keeps a pointer to it.
        frame.callsOnSize = callsOnSize;
        std::vector<std::string> received;
        auto editor = makeEditor(received);
        editor->setFrame(&frame);
        NSView* content = [[OrizonTestKeyRecorder alloc]
            initWithFrame:NSMakeRect(0, 0, EditorCore::kDefaultWidth, EditorCore::kDefaultHeight)];
        NSWindow* window = makeWindow(content);
        ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
        auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout));

        const int larger = EditorCore::kDefaultWidth + 300;
        const int taller = EditorCore::kDefaultHeight + 200;
        dragGrip(webView, larger, taller);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout));
        EXPECT_EQ(frame.requested.getWidth(), larger);
        EXPECT_EQ(frame.requested.getHeight(), taller);
        EXPECT_EQ(editor->getRect().getWidth(), larger) << "granted";
        EXPECT_TRUE(pumpUntil([&] { return webView.frame.size.height == taller; }, kPageTimeout))
            << "the page has the room";

        dragGrip(webView, 300, 200);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 2; }, kPageTimeout));
        EXPECT_EQ(frame.requested.getWidth(), EditorCore::kMinimumWidth);
        EXPECT_EQ(frame.requested.getHeight(), editor->core().minimumHeight());

        for (const std::string fields : {"width: 'wide', height: 700", "width: 1200, height: null",
                                         "width: 1200", "height: 700", ""}) {
            postResize(webView, fields);
        }
        dragGrip(webView, larger, taller); // Handled after them: the page's order is kept.
        ASSERT_TRUE(pumpUntil([&] { return frame.requests >= 3; }, kPageTimeout));
        EXPECT_EQ(frame.requests, 3) << "no request for a size that is not one";
        EXPECT_EQ(frame.requested.getWidth(), larger);

        // Last: the page at the size granted is far larger than any display, and slow to draw.
        dragGrip(webView, 1000000, 1000000);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 4; }, kPageTimeout));
        EXPECT_GT(frame.requested.getWidth(), larger);
        EXPECT_LT(frame.requested.getWidth(), 1000000)
            << "a size within reason, not the absurd one";
        EXPECT_LT(frame.requested.getHeight(), 1000000);

        editor->removed();
        [window close];
    }
}

// With stacked lanes on show, the grip cannot make the editor too short for every lane.
TEST_F(EditorTest, KeepsTheLanesHeightWhenTheGripIsDraggedIn)
{
    auto own = std::make_shared<engine::Engine>();
    own->settings().set(protocol::SettingId::kDisplayMode,
                        static_cast<double>(protocol::DisplayMode::kMulti));
    own->settings().set(protocol::SettingId::kViewLayout,
                        static_cast<double>(protocol::ViewLayout::kStacked));
    std::vector<std::shared_ptr<engine::Engine>> group{own};
    for (int track = 1; track < 15; ++track) {
        group.push_back(std::make_shared<engine::Engine>());
    }
    for (const auto& engine : group) {
        engine::InstanceRegistry::shared().add(engine);
    }
    engine::showEveryTrack(engine::InstanceRegistry::shared(), *own);
    TestFrame frame;
    std::vector<std::string> received;
    auto editor = makeEditor(received, own);
    editor->setFrame(&frame);
    NSView* content = [[OrizonTestKeyRecorder alloc]
        initWithFrame:NSMakeRect(0, 0, EditorCore::kDefaultWidth, EditorCore::kDefaultHeight)];
    NSWindow* window = makeWindow(content);
    ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
    auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
    const int wanted = EditorCore::kChromeHeight + 15 * EditorCore::kMinimumLaneHeight;
    ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout))
        << "the editor asks for the height its fifteen lanes need";
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout));

    dragGrip(webView, EditorCore::kMinimumWidth, EditorCore::kMinimumHeight);
    ASSERT_TRUE(pumpUntil([&] { return frame.requests == 2; }, kPageTimeout));
    EXPECT_EQ(frame.requested.getHeight(), wanted);

    editor->removed();
    [window close];
    for (const auto& engine : group) {
        engine::InstanceRegistry::shared().remove(*engine);
    }
}

// An instance showing `tracks` stacked tracks in Multi, its group registered while it lives.
class StackedTracks
{
public:
    explicit StackedTracks(int tracks)
    {
        own->settings().set(protocol::SettingId::kDisplayMode,
                            static_cast<double>(protocol::DisplayMode::kMulti));
        own->settings().set(protocol::SettingId::kViewLayout,
                            static_cast<double>(protocol::ViewLayout::kStacked));
        group.push_back(own);
        for (int track = 1; track < tracks; ++track) {
            group.push_back(std::make_shared<engine::Engine>());
        }
        for (const auto& engine : group) {
            engine::InstanceRegistry::shared().add(engine);
        }
        engine::showEveryTrack(engine::InstanceRegistry::shared(), *own);
    }
    ~StackedTracks()
    {
        for (const auto& engine : group) {
            engine::InstanceRegistry::shared().remove(*engine);
        }
    }
    StackedTracks(const StackedTracks&) = delete;
    StackedTracks& operator=(const StackedTracks&) = delete;

    void setLayout(protocol::ViewLayout layout) const
    {
        own->settings().set(protocol::SettingId::kViewLayout, static_cast<double>(layout));
    }

    std::shared_ptr<engine::Engine> own = std::make_shared<engine::Engine>();

private:
    std::vector<std::shared_ptr<engine::Engine>> group;
};

// Twelve stacked tracks need this height (DESIGN.md 1.5).
constexpr int kTwelveLanes = EditorCore::kChromeHeight + 12 * EditorCore::kMinimumLaneHeight;

// The user drags the host's window edge: the host checks the size, then gives it.
void dragHostEdge(Editor& editor, int width, int height)
{
    ViewRect size(0, 0, width, height);
    editor.checkSizeConstraint(&size);
    editor.onSize(&size);
}

// Issue #383's example: twelve stacked tracks hold a chosen 1200 × 500 at 1200 × 564; the user
// drags the host's edge wider, at the lanes' minimum; leaving Stacked returns to 1400 × 500. A drag
// above the minimum is the user's height too.
TEST_F(EditorTest, ASidewaysDragAtTheLanesMinimumKeepsTheHeightChosen)
{
    for (const bool callsOnSize : {true, false}) {
        SCOPED_TRACE(callsOnSize ? "host calls onSize" : "host resizes without onSize");
        const StackedTracks tracks(12);
        tracks.own->setEditorSize(engine::EditorSize{.width = 1200, .height = 500});
        TestFrame frame;
        frame.callsOnSize = callsOnSize;
        std::vector<std::string> received;
        auto editor = makeEditor(received, tracks.own);
        editor->setFrame(&frame);
        NSView* content = [[OrizonTestKeyRecorder alloc] initWithFrame:NSMakeRect(0, 0, 1200, 500)];
        NSWindow* window = makeWindow(content);
        ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout));
        EXPECT_EQ(editor->getRect().getHeight(), kTwelveLanes) << "grown for the lanes";

        dragHostEdge(*editor, 1400, 400); // Held at the lanes' minimum.
        EXPECT_EQ(editor->getRect().getHeight(), kTwelveLanes);
        tracks.setLayout(protocol::ViewLayout::kOverlaid);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 2; }, kPageTimeout))
            << "the window returns to the size chosen when the lanes go";
        EXPECT_EQ(frame.requested.getWidth(), 1400);
        EXPECT_EQ(frame.requested.getHeight(), 500);
        ASSERT_TRUE(tracks.own->editorSize());
        EXPECT_EQ(tracks.own->editorSize()->width, 1400);
        EXPECT_EQ(tracks.own->editorSize()->height, 500);

        dragHostEdge(*editor, 1500, 700);
        EXPECT_EQ(tracks.own->editorSize()->width, 1500);
        EXPECT_EQ(tracks.own->editorSize()->height, 700);

        editor->removed();
        [window close];
    }
}

// A host may set the window to a size it remembers before the editor has opened, perhaps a height
// the lanes once forced: the size chosen stays, and the window returns to it, in a layout whose
// minimum is the editor's own (no change of minimum asks for anything) and in one with lanes.
TEST_F(EditorTest, TheHostsOwnPlacementAsTheEditorOpensIsNotTheSizeChosen)
{
    for (const bool stacked : {false, true}) {
        SCOPED_TRACE(stacked ? "twelve stacked lanes" : "overlaid");
        const StackedTracks tracks(12);
        if (!stacked) {
            tracks.setLayout(protocol::ViewLayout::kOverlaid);
        }
        tracks.own->setEditorSize(engine::EditorSize{.width = 1200, .height = 500});
        TestFrame frame;
        std::vector<std::string> received;
        auto editor = makeEditor(received, tracks.own);
        editor->setFrame(&frame);
        ViewRect remembered(0, 0, 1200, 800);
        editor->onSize(&remembered);
        NSView* content = [[OrizonTestKeyRecorder alloc] initWithFrame:NSMakeRect(0, 0, 1200, 800)];
        NSWindow* window = makeWindow(content);
        ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout))
            << "the editor asks for the size it should have";
        EXPECT_EQ(frame.requested.getWidth(), 1200);
        EXPECT_EQ(frame.requested.getHeight(), stacked ? kTwelveLanes : 500);
        ASSERT_TRUE(tracks.own->editorSize());
        EXPECT_EQ(tracks.own->editorSize()->height, 500);

        editor->removed();
        [window close];
    }
}

// A host that refuses the editor's request leaves the window as it is, and nothing is saved.
TEST_F(EditorTest, ARefusedResizeSavesNothing)
{
    const StackedTracks tracks(15); // More than the default height fits.
    TestFrame frame;
    frame.refuses = true;
    std::vector<std::string> received;
    auto editor = makeEditor(received, tracks.own);
    editor->setFrame(&frame);
    NSView* content = [[OrizonTestKeyRecorder alloc]
        initWithFrame:NSMakeRect(0, 0, EditorCore::kDefaultWidth, EditorCore::kDefaultHeight)];
    NSWindow* window = makeWindow(content);
    ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
    auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
    ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout)) << "for the lanes";
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout));
    dragGrip(webView, 1400, 900);
    ASSERT_TRUE(pumpUntil([&] { return frame.requests == 2; }, kPageTimeout));
    EXPECT_EQ(editor->getRect().getHeight(), EditorCore::kDefaultHeight);
    EXPECT_FALSE(tracks.own->editorSize());

    editor->removed();
    [window close];
}

// The grip dragged down as far as the lanes let it, from a size chosen above their minimum: the
// size chosen comes down to the minimum, and stays there when the lanes go.
TEST_F(EditorTest, AGripDragDownToTheLanesMinimumLowersTheHeightChosen)
{
    const StackedTracks tracks(12);
    tracks.own->setEditorSize(engine::EditorSize{.width = 1200, .height = 700});
    TestFrame frame;
    std::vector<std::string> received;
    auto editor = makeEditor(received, tracks.own);
    editor->setFrame(&frame);
    NSView* content = [[OrizonTestKeyRecorder alloc] initWithFrame:NSMakeRect(0, 0, 1200, 700)];
    NSWindow* window = makeWindow(content);
    ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
    auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout));
    ASSERT_TRUE(
        pumpUntil([&] { return editor->core().minimumHeight() == kTwelveLanes; }, kPageTimeout));
    dragGrip(webView, 1200, 300);
    ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout));
    EXPECT_EQ(editor->getRect().getHeight(), kTwelveLanes);
    ASSERT_TRUE(tracks.own->editorSize());
    EXPECT_EQ(tracks.own->editorSize()->height, kTwelveLanes);

    tracks.setLayout(protocol::ViewLayout::kOverlaid);
    ASSERT_TRUE(
        pumpUntil([&] { return editor->core().minimumHeight() == EditorCore::kMinimumHeight; },
                  kPageTimeout));
    pumpUntil([] { return false; }, std::chrono::milliseconds(300)); // A sync or two.
    EXPECT_EQ(frame.requests, 1) << "the window is at the size chosen already";

    editor->removed();
    [window close];
}

// Gives editors `source` for the display scale while it lives (macOS always reports 1).
class ScopedDisplayScale
{
public:
    explicit ScopedDisplayScale(EditorCore::ScaleSource source)
    {
        EditorCore::setDisplayScaleForTests(std::move(source));
    }
    ~ScopedDisplayScale() { EditorCore::setDisplayScaleForTests({}); }
    ScopedDisplayScale(const ScopedDisplayScale&) = delete;
    ScopedDisplayScale& operator=(const ScopedDisplayScale&) = delete;
};

// The window moves to a display scaled 150 % while open (Windows): the editor asks for the same
// size in the new units, and a size the host sends late in the old display's units, as Live does,
// is the window as it was, not the user's resize, so the size saved stays.
TEST_F(EditorTest, ADisplayChangeWhileOpenNeverChangesTheSizeSaved)
{
    for (const bool callsOnSize : {true, false}) {
        SCOPED_TRACE(callsOnSize ? "host calls onSize" : "host resizes without onSize");
        double displayed = 1.0;
        const ScopedDisplayScale scale([&displayed](void* /*window*/) { return displayed; });
        auto engine = std::make_shared<engine::Engine>();
        engine->setEditorSize(engine::EditorSize{.width = 1200, .height = 500});
        TestFrame frame;
        frame.callsOnSize = callsOnSize;
        std::vector<std::string> received;
        auto editor = makeEditor(received, engine);
        editor->setFrame(&frame);
        NSView* content = [[OrizonTestKeyRecorder alloc] initWithFrame:NSMakeRect(0, 0, 1200, 500)];
        NSWindow* window = makeWindow(content);
        ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
        ASSERT_TRUE(pumpUntil([&] { return editor->core().windowOpened(); }, kPageTimeout));

        displayed = 1.5;
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout))
            << "the same size in the new display's units";
        EXPECT_EQ(frame.requested.getWidth(), 1800);
        EXPECT_EQ(frame.requested.getHeight(), 750);
        ViewRect late(0, 0, 1200, 500);
        editor->onSize(&late);
        EXPECT_EQ(engine->editorSize(), (engine::EditorSize{.width = 1200, .height = 500}));

        editor->removed();
        [window close];
    }
}

// The host's window is on a display scaled 150 % when the editor attaches, made before at the
// scale of none: a size the host sends late in those units, once the window has opened, is not the
// user's resize either.
TEST_F(EditorTest, ADisplayChangeAsTheEditorAttachesNeverChangesTheSizeSaved)
{
    const ScopedDisplayScale scale([](void* window) { return window == nullptr ? 1.0 : 1.5; });
    auto engine = std::make_shared<engine::Engine>();
    engine->setEditorSize(engine::EditorSize{.width = 1200, .height = 500});
    TestFrame frame;
    std::vector<std::string> received;
    auto editor = makeEditor(received, engine);
    editor->setFrame(&frame);
    NSView* content = [[OrizonTestKeyRecorder alloc] initWithFrame:NSMakeRect(0, 0, 1800, 750)];
    NSWindow* window = makeWindow(content);
    ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
    EXPECT_EQ(editor->getRect().getWidth(), 1800) << "the size in the window's units";
    ASSERT_TRUE(pumpUntil([&] { return editor->core().windowOpened(); }, kPageTimeout));
    ViewRect late(0, 0, 1200, 500);
    editor->onSize(&late);
    EXPECT_EQ(engine->editorSize(), (engine::EditorSize{.width = 1200, .height = 500}));

    editor->removed();
    [window close];
}

// The editor opens again at the size it was left at, saved with the instance.
TEST_F(EditorTest, OpensAtTheSizeItWasLeftAt)
{
    auto engine = std::make_shared<engine::Engine>();
    TestFrame frame;
    std::vector<std::string> received;
    {
        auto editor = makeEditor(received, engine);
        editor->setFrame(&frame);
        NSView* content = [[OrizonTestKeyRecorder alloc]
            initWithFrame:NSMakeRect(0, 0, EditorCore::kDefaultWidth, EditorCore::kDefaultHeight)];
        NSWindow* window = makeWindow(content);
        ASSERT_EQ(editor->attached((__bridge void*)content, kPlatformTypeNSView), kResultTrue);
        auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout));
        dragGrip(webView, 1300, 800);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests == 1; }, kPageTimeout));
        editor->removed();
        [window close];
    }
    auto reopened = makeEditor(received, engine);
    EXPECT_EQ(reopened->getRect().getWidth(), 1300);
    EXPECT_EQ(reopened->getRect().getHeight(), 800);

    auto another = makeEditor(received);
    EXPECT_EQ(another->getRect().getWidth(), EditorCore::kDefaultWidth) << "another instance's own";

    // A size saved smaller than the minimum: it opens again at the minimum, not cropped.
    engine->setEditorSize(engine::EditorSize{.width = 300, .height = 200});
    auto again = makeEditor(received, engine);
    EXPECT_EQ(again->getRect().getWidth(), EditorCore::kMinimumWidth);
    EXPECT_EQ(again->getRect().getHeight(), EditorCore::kMinimumHeight);
}

// A host removes the view each time its plugin window closes and attaches it again when the
// window opens, keeping the view meanwhile. Removed, the view has closed the editor (the page's
// web view is out of the host's window, the analysis worker and its buffers are gone), and
// attached again it opens again.
TEST_F(EditorTest, ClosesTheEditorWhenTheHostRemovesTheView)
{
    NSView* parent = [[NSView alloc] init];
    NSWindow* window = makeWindow(parent);
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    ASSERT_EQ(editor->attached((__bridge void*)parent, kPlatformTypeNSView), kResultTrue);
    EXPECT_TRUE(editor->core().workerRunning());
    ASSERT_NE(editor->core().webView(), nullptr);
    auto* shown = (__bridge WKWebView*)editor->core().webView()->nativeView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(shown); }, kPageTimeout));
    EXPECT_GT(parent.subviews.count, 0U) << "the web view, in the host's window";

    EXPECT_EQ(editor->removed(), kResultOk);
    EXPECT_FALSE(editor->core().workerRunning());
    EXPECT_FALSE(editor->core().analyzerAllocated());
    EXPECT_EQ(editor->core().webView(), nullptr);
    EXPECT_EQ(parent.subviews.count, 0U) << "nothing of the editor's left in the host's window";

    ASSERT_EQ(editor->attached((__bridge void*)parent, kPlatformTypeNSView), kResultTrue);
    EXPECT_TRUE(editor->core().workerRunning());
    ASSERT_NE(editor->core().webView(), nullptr);
    auto* webView = (__bridge WKWebView*)editor->core().webView()->nativeView();
    EXPECT_TRUE(pumpUntil([&] { return hasSnapshot(webView); }, kPageTimeout))
        << "the page loads again";
    EXPECT_EQ(editor->removed(), kResultOk);
    [window close];
}

} // namespace
} // namespace orizon::vst3
