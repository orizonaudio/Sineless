#include "Editor.h"
#include "FitStates.h"
#include "ShowTracks.h"
#include "WinPageTesting.h"
#include "editor/DisplayScale.h"
#include "editor/EditorCore.h"
#include "editor/Transport.h"
#include "editor/WebView.h"
#include "engine/Engine.h"
#include "engine/InstanceRegistry.h"
#include "pluginterfaces/gui/iplugview.h"
#include "win/WebViewWinTesting.h"

#include <array>
#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The VST3 view (Editor, an IPlugView) in a real top-level window with WebView2: what the view and
// a VST3 host agree on, which is the window type, the size constraint, the sizes the view asks its
// host for and the host grants or refuses at any display scale, and its close. What the editor
// does whatever the plugin format is tested on the bare core, in editor/tests/EditorTestsWin.cpp.

namespace orizon::vst3 {
namespace {

using namespace Steinberg;
using namespace orizon::editor;
using testing::kPageTimeout;
using testing::pumpUntil;
using testing::ScopedDpiAwareness;

class EditorTest : public testing::EditorWindowTest
{
protected:
    // Sizes the window's client area to the editor, as a host does, then attaches the editor.
    static tresult attach(HWND window, Editor& editor)
    {
        RECT frame{.left = 0,
                   .top = 0,
                   .right = editor.getRect().getWidth(),
                   .bottom = editor.getRect().getHeight()};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window));
        SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        return editor.attached(window, kPlatformTypeHWND);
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

TEST_F(EditorTest, SupportsOnlyHwnd)
{
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    EXPECT_EQ(editor->isPlatformTypeSupported(kPlatformTypeHWND), kResultTrue);
    EXPECT_EQ(editor->isPlatformTypeSupported(kPlatformTypeNSView), kResultFalse);
}

// Stands in for the host's window: records the sizes the editor asks for, and grants them, by
// calling onSize as the VST3 contract has it or, like some hosts, without; or refuses them. Given
// a window, it also sizes the window's client area to each, as Live does: in the units of the
// thread that asks, before calling onSize with the size asked for.
class TestFrame final : public IPlugFrame
{
public:
    tresult PLUGIN_API queryInterface(const TUID queried, void** obj) override
    {
        if (FUnknownPrivate::iidEqual(queried, IPlugFrame::iid) ||
            FUnknownPrivate::iidEqual(queried, FUnknown::iid)) {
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
        awareness = GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext());
        if (refuses) {
            return kResultFalse;
        }
        if (window != nullptr) {
            RECT client{};
            RECT outer{};
            GetClientRect(window, &client);
            GetWindowRect(window, &outer);
            SetWindowPos(window, nullptr, 0, 0,
                         newSize->getWidth() + (outer.right - outer.left) - client.right,
                         newSize->getHeight() + (outer.bottom - outer.top) - client.bottom,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return callsOnSize ? view->onSize(newSize) : kResultTrue;
    }

    ViewRect requested;
    int requests = 0;
    bool callsOnSize = true;
    bool refuses = false;
    HWND window = nullptr;
    // The calling thread's DPI awareness at the last request: the units a Win32 host reads it in.
    DPI_AWARENESS awareness = DPI_AWARENESS_INVALID;
};

// Fifteen stacked tracks, the most Multi shows and more than the default height fits, registered
// while this lives; `own` is the editor's.
class StackedTracks
{
public:
    StackedTracks()
    {
        own->settings().set(protocol::SettingId::kDisplayMode,
                            static_cast<double>(protocol::DisplayMode::kMulti));
        own->settings().set(protocol::SettingId::kViewLayout,
                            static_cast<double>(protocol::ViewLayout::kStacked));
        group.push_back(own);
        for (int track = 1; track < kTracks; ++track) {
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

    static constexpr int kTracks = 15;
    // The height the lanes need, in CSS pixels (DESIGN.md 1.5).
    static constexpr int kHeight =
        EditorCore::kChromeHeight + kTracks * EditorCore::kMinimumLaneHeight;

    std::shared_ptr<engine::Engine> own = std::make_shared<engine::Engine>();

private:
    std::vector<std::shared_ptr<engine::Engine>> group;
};

// What the page sends when the user drags its resize grip to a size in CSS pixels.
std::string gripMessage(int width, int height)
{
    return R"({"type":")" + std::string(messageName(protocol::MessageType::kResize)) +
           R"(","width":)" + std::to_string(width) + R"(,"height":)" + std::to_string(height) + "}";
}

// The page sends it.
void dragGrip(WebView& view, int width, int height)
{
    view.evaluate("window.chrome.webview.postMessage('" + gripMessage(width, height) + "'); ''",
                  [](const std::string&) {});
}

// The size tests run at two display scales: the display's own, whatever it is where they run, and
// 125 % (the usual setting of a Windows laptop's display) given to the editor in place of the
// display's (EditorCore::setDisplayScaleForTests), so that every conversion between CSS pixels and
// window units is checked off 100 % on a display at 100 % too, where it would multiply by 1: CI's
// (GitHub's windows-2022 machines have one display, 1024 x 768 at 100 %, 96 dpi; measured on
// 8 December 2026). A given scale needs a per-monitor-aware window: an unaware one has no scale of
// its own to be told. How WebView2 draws at a real display's scale is checked by the display's own
// case on a scaled display (scripts\windows\Test-Scale.ps1).
class ScaledEditorTest : public EditorTest, public ::testing::WithParamInterface<double>
{
protected:
    const testing::ScopedDisplayScale given{GetParam()};

    // The scale the editor converts with in `window` (null: before it has one); printed when it is
    // the display's own.
    [[nodiscard]] static double scaleOf(HWND window)
    {
        if (const double given = GetParam(); given > 0.0) {
            return given;
        }
        const double scale = displayScale(window);
        std::cout << "display scale " << scale << "\n";
        return scale;
    }

    // A size in CSS pixels in window units, at `scale`.
    [[nodiscard]] static int units(double css, double scale)
    {
        return static_cast<int>(std::ceil(css * scale - 1e-6));
    }
};

std::string scaleName(const ::testing::TestParamInfo<double>& info)
{
    return info.param > 0.0 ? "Given" + std::to_string(std::lround(info.param * 100))
                            : std::string("TheDisplays");
}

INSTANTIATE_TEST_SUITE_P(Scales, ScaledEditorTest, ::testing::Values(0.0, 1.25), scaleName);

// The resize grip's size is in CSS pixels: the editor asks the host for it in window units, so
// the page gets the size the user dragged to whatever the display scaling, and the size is saved,
// whether the host grants it by calling onSize or without.
TEST_P(ScaledEditorTest, AsksTheHostForTheGripSizeInWindowUnits)
{
    const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    for (const bool callsOnSize : {true, false}) {
        SCOPED_TRACE(callsOnSize ? "host calls onSize" : "host resizes without onSize");
        HWND window = makeWindow();
        TestFrame frame; // Outlives the editor, which keeps a pointer to it.
        frame.callsOnSize = callsOnSize;
        auto own = std::make_shared<engine::Engine>();
        std::vector<std::string> received;
        auto editor = makeEditor(received, own);
        editor->setFrame(&frame);
        ASSERT_EQ(attach(window, *editor), kResultTrue);
        WebView& view = *editor->core().webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
        const double scale = scaleOf(window);
        const int requestsBefore = frame.requests;

        const int width = EditorCore::kDefaultWidth + 300;
        const int height = EditorCore::kDefaultHeight + 200;
        dragGrip(view, width, height);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests > requestsBefore; }, kPageTimeout));
        EXPECT_EQ(frame.requested.getWidth(), units(width, scale));
        EXPECT_EQ(frame.requested.getHeight(), units(height, scale));
        EXPECT_EQ(editor->getRect().getWidth(), frame.requested.getWidth()) << "granted";
        EXPECT_EQ(editor->getRect().getHeight(), frame.requested.getHeight()) << "granted";
        EXPECT_TRUE(
            pumpUntil([&] { return evaluate(view, "String(innerWidth)") == std::to_string(width); },
                      kPageTimeout))
            << "the page has the width dragged to, in CSS pixels";
        EXPECT_EQ(own->editorSize(), (engine::EditorSize{.width = static_cast<double>(width),
                                                         .height = static_cast<double>(height)}))
            << "the size dragged to is the size saved";
        EXPECT_EQ(editor->removed(), kResultOk);
        DestroyWindow(window);
    }
}

// Lets a window be sized past the screen: by default Windows keeps a top-level window within it
// (WM_GETMINMAXINFO), and CI's screen is smaller than the sizes the grip test drags to.
WNDPROC boundedProcedure = nullptr;

LRESULT CALLBACK unboundedProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    const LRESULT result = CallWindowProcW(boundedProcedure, window, message, wParam, lParam);
    if (message == WM_GETMINMAXINFO) {
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMaxTrackSize = {.x = 32767, .y = 32767};
    }
    return result;
}

// Under the DPI-unaware window Live opens with Auto-Scale on, the window takes the size the grip
// was dragged to in its own units and the page fills it. Live sizes the window in the units of the
// thread that asks, and its thread is per-monitor aware when WebView2 hands over the grip's
// message; in a test process WebView2 calls back in the parent's awareness, so the message is
// handed in with the thread as Live's is. The awareness is checked at any display scale; the size
// is meaningful above 100 %, where the units differ (the window came out at 1/1.25 at 125 %), and
// the scale is printed.
TEST_F(EditorTest, TheGripSizesAnUnawareHostWindowInItsOwnUnits)
{
    TestFrame frame; // Outlives the editor, which keeps a pointer to it.
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    HWND window = nullptr;
    {
        // Live opens its window and the editor in the window's awareness.
        const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_UNAWARE);
        window = makeWindow();
        boundedProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&unboundedProcedure)));
        frame.window = window;
        editor->setFrame(&frame);
        ASSERT_EQ(attach(window, *editor), kResultTrue);
    }
    WebView& view = *editor->core().webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const int requestsBefore = frame.requests;

    const int width = EditorCore::kDefaultWidth + 300;
    const int height = EditorCore::kDefaultHeight + 200;
    {
        const ScopedDpiAwareness perMonitor(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ASSERT_TRUE(receivePageMessageForTests(view, gripMessage(width, height)));
    }
    ASSERT_GT(frame.requests, requestsBefore) << "the editor asks for the size dragged to";
    EXPECT_EQ(frame.awareness, DPI_AWARENESS_UNAWARE) << "asked in the window's units";
    RECT client{};
    {
        const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_UNAWARE);
        GetClientRect(window, &client);
    }
    RECT physical{};
    {
        const ScopedDpiAwareness perMonitor(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        GetClientRect(window, &physical);
    }
    std::cout << "display scale " << static_cast<double>(physical.right) / client.right << "\n";
    EXPECT_EQ(client.right, width) << "the window, in its own units";
    EXPECT_EQ(client.bottom, height) << "the window, in its own units";
    EXPECT_TRUE(
        pumpUntil([&] { return evaluate(view, "String(innerWidth)") == std::to_string(width); },
                  kPageTimeout))
        << "the page has the width dragged to";
    EXPECT_EQ(editor->removed(), kResultOk);
    DestroyWindow(window);
}

// A host that refuses the editor's request leaves the window and the page as they are, and
// nothing is saved.
TEST_P(ScaledEditorTest, ARefusedResizeChangesNothingAtAnyDisplayScale)
{
    const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const StackedTracks tracks;
    HWND window = makeWindow();
    TestFrame frame; // Outlives the editor, which keeps a pointer to it.
    frame.refuses = true;
    std::vector<std::string> received;
    auto editor = makeEditor(received, tracks.own);
    editor->setFrame(&frame);
    ASSERT_EQ(attach(window, *editor), kResultTrue);
    WebView& view = *editor->core().webView();
    const double scale = scaleOf(window);
    const ViewRect before = editor->getRect();
    ASSERT_TRUE(pumpUntil(
        [&] { return frame.requested.getHeight() == units(StackedTracks::kHeight, scale); },
        kPageTimeout))
        << "the editor asks for the room its lanes need";
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const int requestsBefore = frame.requests;
    std::cout << "requests before the grip's: " << requestsBefore << "\n";

    dragGrip(view, 1400, 900);
    ASSERT_TRUE(pumpUntil(
        [&] {
            return frame.requests > requestsBefore &&
                   frame.requested.getWidth() == units(1400, scale);
        },
        kPageTimeout))
        << "the editor asks for the size dragged to";
    EXPECT_EQ(frame.requests, requestsBefore + 1) << "asked once";
    EXPECT_EQ(editor->getRect().getWidth(), before.getWidth());
    EXPECT_EQ(editor->getRect().getHeight(), before.getHeight());
    EXPECT_FALSE(tracks.own->editorSize()) << "nothing is saved";
    EXPECT_EQ(evaluate(view, "String(innerWidth)"), std::to_string(EditorCore::kDefaultWidth))
        << "the page keeps its width";

    EXPECT_EQ(editor->removed(), kResultOk);
    DestroyWindow(window);
}

// Stacked lanes grow the window at the display's scale and, once they go, it returns to the size
// chosen, whether the host grants each size by calling onSize or without; the room asked for is
// never the size saved, nor is the window at its own size, sent again in window units.
TEST_P(ScaledEditorTest, ReturnsToTheSizeChosenWhenTheLanesGoAtAnyDisplayScale)
{
    const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    for (const bool callsOnSize : {true, false}) {
        SCOPED_TRACE(callsOnSize ? "host calls onSize" : "host resizes without onSize");
        const StackedTracks tracks;
        const auto& own = tracks.own;
        own->setEditorSize(engine::EditorSize{.width = 1200, .height = 500});
        HWND window = makeWindow();
        TestFrame frame; // Outlives the editor, which keeps a pointer to it.
        frame.callsOnSize = callsOnSize;
        std::vector<std::string> received;
        auto editor = makeEditor(received, own);
        editor->setFrame(&frame);
        ASSERT_EQ(attach(window, *editor), kResultTrue);
        const double scale = scaleOf(window);
        ASSERT_TRUE(pumpUntil(
            [&] { return editor->getRect().getHeight() == units(StackedTracks::kHeight, scale); },
            kPageTimeout))
            << "grown for the lanes";
        ViewRect same = editor->getRect();
        editor->onSize(&same); // The host sends the size again.

        own->settings().set(protocol::SettingId::kViewLayout,
                            static_cast<double>(protocol::ViewLayout::kOverlaid));
        ASSERT_TRUE(pumpUntil([&] { return editor->getRect().getHeight() == units(500, scale); },
                              kPageTimeout))
            << "back to the size chosen";
        EXPECT_EQ(editor->getRect().getWidth(), units(1200, scale));
        EXPECT_EQ(own->editorSize(), (engine::EditorSize{.width = 1200, .height = 500}));

        EXPECT_EQ(editor->removed(), kResultOk);
        DestroyWindow(window);
    }
}

// The editor opens again at the size it was left at, saved with the instance in CSS pixels: in
// window units at the display's scale, before the host's window is known and once in it, where the
// page has that size. Another instance keeps its own, and a size saved below the minimum opens at
// the minimum, not cropped.
TEST_P(ScaledEditorTest, OpensAtTheSizeItWasLeftAt)
{
    const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto own = std::make_shared<engine::Engine>();
    TestFrame frame; // Outlives the editors, which keep a pointer to it.
    std::vector<std::string> received;
    {
        HWND window = makeWindow();
        auto editor = makeEditor(received, own);
        editor->setFrame(&frame);
        ASSERT_EQ(attach(window, *editor), kResultTrue);
        WebView& view = *editor->core().webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
        const int requestsBefore = frame.requests;
        dragGrip(view, 1300, 800);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests > requestsBefore; }, kPageTimeout));
        EXPECT_EQ(editor->removed(), kResultOk);
        DestroyWindow(window);
    }
    ASSERT_EQ(own->editorSize(), (engine::EditorSize{.width = 1300, .height = 800}));

    const double before = scaleOf(nullptr);
    auto reopened = makeEditor(received, own);
    EXPECT_EQ(reopened->getRect().getWidth(), units(1300, before));
    EXPECT_EQ(reopened->getRect().getHeight(), units(800, before));
    HWND window = makeWindow();
    ASSERT_EQ(attach(window, *reopened), kResultTrue);
    const double scale = scaleOf(window);
    EXPECT_EQ(reopened->getRect().getWidth(), units(1300, scale));
    EXPECT_EQ(reopened->getRect().getHeight(), units(800, scale));
    WebView& view = *reopened->core().webView();
    EXPECT_TRUE(
        pumpUntil([&] { return evaluate(view, "String(innerWidth)") == "1300"; }, kPageTimeout))
        << "the page has the width it was left at, in CSS pixels";
    EXPECT_EQ(evaluate(view, "String(innerHeight)"), "800");
    EXPECT_EQ(reopened->removed(), kResultOk);
    DestroyWindow(window);

    auto another = makeEditor(received);
    EXPECT_EQ(another->getRect().getWidth(), units(EditorCore::kDefaultWidth, before))
        << "another instance's own";
    EXPECT_EQ(another->getRect().getHeight(), units(EditorCore::kDefaultHeight, before));

    own->setEditorSize(engine::EditorSize{.width = 300, .height = 200});
    auto again = makeEditor(received, own);
    EXPECT_EQ(again->getRect().getWidth(), units(EditorCore::kMinimumWidth, before));
    EXPECT_EQ(again->getRect().getHeight(), units(EditorCore::kMinimumHeight, before));
}

// With the embedded fonts as Windows renders them, everything fits, the wordmark included, at the
// minimum and the default size, in every state that changes the labels' widths.
TEST_F(EditorTest, FitsTheMinimumAndDefaultSizesInEveryState)
{
    const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto engine = std::make_shared<engine::Engine>();
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeEditor(received, engine);
    ASSERT_EQ(attach(window, *editor), kResultTrue);
    WebView& view = *editor->core().webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const double scale = editor->core().scaleFactor();
    std::cout << "display scale " << scale << "\n";
    // The host gives a size in window units, and the page is as wide in CSS pixels: the two
    // differ on a display scaled above 100 %.
    struct Size
    {
        std::string_view name;
        ViewRect window;
        int cssWidth;
    };
    ViewRect minimum(0, 0, 0, 0);
    editor->checkSizeConstraint(&minimum);
    const ViewRect standard(0, 0, toWindowUnits(EditorCore::kDefaultWidth, scale),
                            toWindowUnits(EditorCore::kDefaultHeight, scale));
    const std::array sizes{
        Size{.name = "the minimum size", .window = minimum, .cssWidth = EditorCore::kMinimumWidth},
        Size{.name = "the default size", .window = standard, .cssWidth = EditorCore::kDefaultWidth},
    };
    for (Size size : sizes) {
        ASSERT_EQ(editor->onSize(&size.window), kResultTrue);
        ASSERT_TRUE(pumpUntil(
            [&] { return evaluate(view, "String(innerWidth)") == std::to_string(size.cssWidth); },
            std::chrono::seconds(5)))
            << size.name;
        EXPECT_EQ(evaluate(view, fit::kWordmarkScript), "shown") << "the wordmark at " << size.name;
        for (const fit::State& state : fit::states()) {
            engine::Settings settings;
            for (const auto& [id, value] : state.settings) {
                ASSERT_TRUE(settings.set(id, value)) << state.name; // Not refused.
            }
            engine->settings().replace(settings);
            // A state sync or more.
            pumpUntil([] { return false; }, std::chrono::milliseconds(400));
            if (!state.script.empty()) {
                evaluate(view, std::string(state.script));
                pumpUntil([] { return false; }, std::chrono::milliseconds(200));
            }
            EXPECT_EQ(evaluate(view, fit::kOverflowScript), "")
                << state.name << " at " << size.name;
            EXPECT_LE(std::stoi(evaluate(view, fit::kChromeScript)), EditorCore::kChromeHeight)
                << state.name << " at " << size.name;
        }
    }
    EXPECT_EQ(editor->removed(), kResultOk);
    DestroyWindow(window);
}

// A host removes the view each time its plugin window closes and attaches it again when the
// window opens, keeping the view meanwhile. Removed, the view has closed the editor (the page's
// web view is out of the host's window, the analysis worker and its buffers are gone), and
// attached again it opens again.
TEST_F(EditorTest, ClosesTheEditorWhenTheHostRemovesTheView)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    ASSERT_EQ(attach(window, *editor), kResultTrue);
    EXPECT_TRUE(editor->core().workerRunning());
    ASSERT_NE(editor->core().webView(), nullptr);
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*editor->core().webView()); }, kPageTimeout));
    EXPECT_NE(GetWindow(window, GW_CHILD), nullptr) << "the web view, in the host's window";

    EXPECT_EQ(editor->removed(), kResultOk);
    EXPECT_FALSE(editor->core().workerRunning());
    EXPECT_FALSE(editor->core().analyzerAllocated());
    EXPECT_EQ(editor->core().webView(), nullptr);
    EXPECT_EQ(GetWindow(window, GW_CHILD), nullptr)
        << "nothing of the editor's left in the host's window";

    ASSERT_EQ(attach(window, *editor), kResultTrue);
    EXPECT_TRUE(editor->core().workerRunning());
    ASSERT_NE(editor->core().webView(), nullptr);
    EXPECT_TRUE(pumpUntil([&] { return hasSnapshot(*editor->core().webView()); }, kPageTimeout))
        << "the page loads again";
    EXPECT_EQ(editor->removed(), kResultOk);
    DestroyWindow(window);
}

} // namespace
} // namespace orizon::vst3
