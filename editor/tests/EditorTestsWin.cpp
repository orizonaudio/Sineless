#include "BareView.h"
#include "Branding.h"
#include "FitStates.h"
#include "ShowTracks.h"
#include "editor/DisplayScale.h"
#include "editor/Editor.h"
#include "editor/PointerHold.h"
#include "editor/Transport.h"
#include "editor/UiDispatcher.h"
#include "editor/WebView.h"
#include "engine/Engine.h"
#include "engine/InstanceRegistry.h"
#include "engine/Version.h"
#include "win/WebViewWinTesting.h"

// windows.h first: the other Windows headers depend on it.
// clang-format off
#define NOMINMAX
#include <windows.h>
// clang-format on
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The Windows counterpart of EditorTests.mm: the editor in a real top-level window, with
// WebView2, the embedded UI and the session over the native channel.

namespace orizon::editor {
namespace {

using namespace Steinberg;

// WebView2's first start in a fresh profile takes a few seconds.
constexpr std::chrono::seconds kPageTimeout{60};

bool pumpUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition() && std::chrono::steady_clock::now() < deadline) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return condition();
}

// Runs the enclosed code in the given DPI awareness, as a host opening its plugin window.
class ScopedDpiAwareness
{
public:
    explicit ScopedDpiAwareness(DPI_AWARENESS_CONTEXT context)
        : previous(SetThreadDpiAwarenessContext(context))
    {}
    ~ScopedDpiAwareness() { SetThreadDpiAwarenessContext(previous); }
    ScopedDpiAwareness(const ScopedDpiAwareness&) = delete;
    ScopedDpiAwareness& operator=(const ScopedDpiAwareness&) = delete;

private:
    DPI_AWARENESS_CONTEXT previous;
};

class EditorTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        // WebView2 runs in a single-threaded apartment, like a host's UI thread.
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &EditorTest::windowProcedure;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"OrizonEditorTest";
        RegisterClassExW(&windowClass);
    }

    // Stands in for the host's window and counts the keystrokes forwarded to it.
    static LRESULT CALLBACK windowProcedure(HWND handle, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_KEYDOWN) {
            ++hostKeyDowns;
            return 0;
        }
        return DefWindowProcW(handle, message, wParam, lParam);
    }

    static inline int hostKeyDowns = 0;

    // Shown, as a host's editor window is: the editor pauses the page while it is hidden.
    static HWND makeWindow()
    {
        HWND window = CreateWindowExW(0, L"OrizonEditorTest", L"Sineless test", WS_OVERLAPPEDWINDOW,
                                      CW_USEDEFAULT, CW_USEDEFAULT, EditorCore::kDefaultWidth,
                                      EditorCore::kDefaultHeight, nullptr, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return window;
    }

    // Sizes the window's client area to the editor, as a host does, then attaches the editor.
    static tresult attach(HWND window, Editor& editor)
    {
        RECT frame{0, 0, editor.getRect().getWidth(), editor.getRect().getHeight()};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window));
        SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        return editor.attached(window, kPlatformTypeHWND);
    }

    // The same for the editor with no plugin format around it.
    static void attach(HWND window, BareView& editor)
    {
        RECT frame{0, 0, editor.core.width(), editor.core.height()};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window));
        SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        editor.open(window);
    }

    IPtr<Editor>
    makeEditor(std::vector<std::string>& received,
               std::shared_ptr<engine::Engine> engine = std::make_shared<engine::Engine>())
    {
        return owned(new Editor(std::move(engine), [&received](std::string_view message) {
            received.emplace_back(message);
        }));
    }

    // The editor with no plugin format around it, for what is not the VST3 view's own.
    std::unique_ptr<BareView>
    makeBareView(std::vector<std::string>& received,
                 std::shared_ptr<engine::Engine> engine = std::make_shared<engine::Engine>())
    {
        return std::make_unique<BareView>(std::move(engine), [&received](std::string_view message) {
            received.emplace_back(message);
        });
    }

    // Evaluates `script` in the page and returns its result as a string ("" if none yet).
    static std::string evaluate(WebView& view, const std::string& script)
    {
        struct Result
        {
            bool done = false;
            std::string value;
        };
        auto result = std::make_shared<Result>();
        view.evaluate(script, [result](std::string value) {
            result->value = std::move(value);
            result->done = true;
        });
        pumpUntil([&] { return result->done; }, std::chrono::seconds(5));
        return result->value;
    }

    static bool hasSnapshot(WebView& view)
    {
        return evaluate(view, "String(window.orizonDebug?.snapshot?.type ?? '')") == "snapshot";
    }

    static bool saw(const std::vector<std::string>& messages, const std::string& type)
    {
        return std::ranges::any_of(messages, [&](const std::string& message) {
            return message.find(R"("type":")" + type + "\"") != std::string::npos;
        });
    }
};

TEST_F(EditorTest, SupportsOnlyHwnd)
{
    std::vector<std::string> received;
    auto editor = makeEditor(received);
    EXPECT_EQ(editor->isPlatformTypeSupported(kPlatformTypeHWND), kResultTrue);
    EXPECT_EQ(editor->isPlatformTypeSupported(kPlatformTypeNSView), kResultFalse);
}

// The page loads from the embedded UI over orizon:// and completes the session handshake.
TEST_F(EditorTest, LoadsThePageAndCompletesTheHandshake)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*editor->core.webView()); }, kPageTimeout))
        << "the page did not receive the session snapshot";
    EXPECT_TRUE(saw(received, "hello"));
    editor->close();
    EXPECT_EQ(editor->core.webView(), nullptr);
    DestroyWindow(window);
}

// The diagnostic switch is the host's environment, read as the editor opens: set, the page is told
// and draws the frame barcode; unset, neither.
TEST_F(EditorTest, DrawsTheFrameBarcodeOnlyWhenTheHostSetsTheSwitch)
{
    constexpr const char* kShown = "String(window.orizonDebug.snapshot.frameBarcode) + ' ' + "
                                   "document.documentElement.classList.contains('frame-barcode')";
    HWND window = makeWindow();
    std::vector<std::string> received;
    ASSERT_EQ(_putenv_s("SINELESS_FRAME_BARCODE", "1"), 0);
    auto editor = makeBareView(received);
    attach(window, *editor);
    ASSERT_EQ(_putenv_s("SINELESS_FRAME_BARCODE", ""), 0); // Empty removes it.
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*editor->core.webView()); }, kPageTimeout));
    EXPECT_EQ(evaluate(*editor->core.webView(), kShown), "true true");
    editor->close();

    auto unset = makeBareView(received);
    attach(window, *unset);
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*unset->core.webView()); }, kPageTimeout));
    EXPECT_EQ(evaluate(*unset->core.webView(), kShown), "undefined false");
    unset->close();
    DestroyWindow(window);
}

// The page runs only the script it was built with: a script put into it some other way (a host
// track name that ever reached markup, say) is refused.
TEST_F(EditorTest, RunsNoScriptThePageWasNotBuiltWith)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    EXPECT_EQ(evaluate(view, "(() => {"
                             "  const script = document.createElement('script');"
                             "  script.textContent = 'window.injected = true';"
                             "  document.head.append(script);"
                             "  return String(window.injected === true);"
                             "})()"),
              "false");
    editor->close();
    DestroyWindow(window);
}

// What the page may load lets in everything it was built with: its stylesheet applies, and every
// font it declares loads.
TEST_F(EditorTest, LoadsItsOwnStylesAndFonts)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    evaluate(view, "(document.styleSheets.length > 0 && document.fonts.size > 0"
                   "   ? Promise.all([...document.fonts].map((font) => font.load()))"
                   "   : Promise.reject()).then("
                   "  () => { window.fonts = 'loaded'; }, () => { window.fonts = 'failed'; });"
                   "''");
    EXPECT_TRUE(pumpUntil([&] { return evaluate(view, "String(window.fonts ?? '')") == "loaded"; },
                          kPageTimeout));
    editor->close();
    DestroyWindow(window);
}

// Behind the page, while it loads or reloads, the editor shows the page's own background colour,
// so nothing flashes another colour. The container's brush and WebView2's default background take
// the same colour.
TEST_F(EditorTest, ShowsThePageBackgroundBehindThePage)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    ASSERT_NE(container, nullptr);
    const auto brush = reinterpret_cast<HBRUSH>(GetClassLongPtrW(container, GCLP_HBRBACKGROUND));
    LOGBRUSH native{};
    ASSERT_EQ(GetObjectW(brush, sizeof(native), &native), static_cast<int>(sizeof(native)));
    const std::string expected = "rgb(" + std::to_string(GetRValue(native.lbColor)) + ", " +
                                 std::to_string(GetGValue(native.lbColor)) + ", " +
                                 std::to_string(GetBValue(native.lbColor)) + ")";
    EXPECT_EQ(evaluate(view, "getComputedStyle(document.body).backgroundColor"), expected);
    editor->close();
    DestroyWindow(window);
}

// Frames flow as the page asks for them, one per request, as the binary body of its fetch.
TEST_F(EditorTest, StreamsFramesOnePerRequest)
{
    auto engine = std::make_shared<engine::Engine>();
    engine->prepare(48000.0);
    engine->settings().set(protocol::SettingId::kTimeBase,
                           static_cast<double>(protocol::TimeBase::kFree));
    engine->settings().set(protocol::SettingId::kFreeSpan, 1.0); // Free: a frame per request.
    std::vector<float> tone(96000);
    for (std::size_t i = 0; i < tone.size(); ++i) {
        tone[i] = (i / 50) % 2 == 0 ? 0.5f : -0.5f;
    }
    std::array<const float*, 2> channels{tone.data(), tone.data()};
    engine->captureRing().write(channels.data(), 2, static_cast<int>(tone.size()));

    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received, engine);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    const auto frameCount = [&] {
        return std::stoi("0" + evaluate(view, "String(window.orizonDebug?.frameCount ?? 0)"));
    };
    ASSERT_TRUE(pumpUntil([&] { return frameCount() >= 1; }, kPageTimeout))
        << "the page asks for its first frame on start";
    for (int request = 0; request < 4; ++request) {
        const int before = frameCount();
        engine->captureRing().write(channels.data(), 2, 480); // New audio, as a host would.
        evaluate(view, "window.orizonDebug.requestFrame(); ''");
        ASSERT_TRUE(pumpUntil([&] { return frameCount() > before; }, std::chrono::seconds(5)))
            << "a frame per request";
    }
    EXPECT_EQ(evaluate(view, "String(window.orizonDebug.lastFrame.views.size)"), "2");
    editor->close();
    DestroyWindow(window);
}

TEST_F(EditorTest, ForwardsKeysToHostUnlessEditableElementHasFocus)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    // Presses a key in the page, waits for any forwarded key to arrive, and returns how many
    // the host has seen.
    const auto press = [&] {
        evaluate(view, "document.body.dispatchEvent("
                       "new KeyboardEvent('keydown', {keyCode: 65, bubbles: true})); ''");
        pumpUntil([] { return false; }, std::chrono::milliseconds(300));
        return hostKeyDowns;
    };
    hostKeyDowns = 0;

    EXPECT_EQ(press(), 1) << "key should reach the host while nothing is focused";

    evaluate(view, "const input = document.createElement('input');"
                   "input.id = 'keyTest'; document.body.append(input); input.focus(); ''");
    EXPECT_EQ(press(), 1) << "key should stay in the page while an input is focused";

    evaluate(view, "document.getElementById('keyTest').blur(); ''");
    EXPECT_EQ(press(), 2) << "key should reach the host again after blur";

    editor->close();
    DestroyWindow(window);
}

// Stands in for the host's window: records the sizes the editor asks for, and grants them, by
// calling onSize as the VST3 contract has it or, like some hosts, without; or refuses them.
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
    static constexpr int kHeight = Editor::kChromeHeight + kTracks * Editor::kMinimumLaneHeight;

    std::shared_ptr<engine::Engine> own = std::make_shared<engine::Engine>();

private:
    std::vector<std::shared_ptr<engine::Engine>> group;
};

// What the page sends when the user drags its resize grip to a size in CSS pixels.
void dragGrip(WebView& view, int width, int height)
{
    view.evaluate("window.chrome.webview.postMessage(JSON.stringify({type: '" +
                      std::string(messageName(protocol::MessageType::kResize)) + "', width: " +
                      std::to_string(width) + ", height: " + std::to_string(height) + "})); ''",
                  [](const std::string&) {});
}

// The resize grip's size is in CSS pixels: the editor asks the host for it in window units, so
// the page gets the size the user dragged to whatever the display scaling, and the size is saved,
// whether the host grants it by calling onSize or without. Meaningful on a display scaled above
// 100 %; the scale is printed.
TEST_F(EditorTest, AsksTheHostForTheGripSizeInWindowUnits)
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
        WebView& view = *editor->webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
        const double scale = displayScale(window);
        std::cout << "display scale " << scale << "\n";
        const int requestsBefore = frame.requests;

        const int width = Editor::kDefaultWidth + 300;
        const int height = Editor::kDefaultHeight + 200;
        dragGrip(view, width, height);
        ASSERT_TRUE(pumpUntil([&] { return frame.requests > requestsBefore; }, kPageTimeout));
        EXPECT_EQ(frame.requested.getWidth(), static_cast<int>(std::ceil(width * scale - 1e-6)));
        EXPECT_EQ(frame.requested.getHeight(), static_cast<int>(std::ceil(height * scale - 1e-6)));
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

// A host that refuses the editor's request leaves the window and the page as they are, and
// nothing is saved. Meaningful on a display scaled above 100 %; the scale is printed.
TEST_F(EditorTest, ARefusedResizeChangesNothingAtAnyDisplayScale)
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
    WebView& view = *editor->webView();
    const double scale = displayScale(window);
    std::cout << "display scale " << scale << "\n";
    const auto units = [scale](double css) {
        return static_cast<int>(std::ceil(css * scale - 1e-6));
    };
    const ViewRect before = editor->getRect();
    ASSERT_TRUE(pumpUntil(
        [&] { return frame.requested.getHeight() == units(StackedTracks::kHeight); }, kPageTimeout))
        << "the editor asks for the room its lanes need";
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const int requestsBefore = frame.requests;
    std::cout << "requests before the grip's: " << requestsBefore << "\n";

    dragGrip(view, 1400, 900);
    ASSERT_TRUE(pumpUntil(
        [&] {
            return frame.requests > requestsBefore && frame.requested.getWidth() == units(1400);
        },
        kPageTimeout))
        << "the editor asks for the size dragged to";
    EXPECT_EQ(frame.requests, requestsBefore + 1) << "asked once";
    EXPECT_EQ(editor->getRect().getWidth(), before.getWidth());
    EXPECT_EQ(editor->getRect().getHeight(), before.getHeight());
    EXPECT_FALSE(tracks.own->editorSize()) << "nothing is saved";
    EXPECT_EQ(evaluate(view, "String(innerWidth)"), std::to_string(Editor::kDefaultWidth))
        << "the page keeps its width";

    EXPECT_EQ(editor->removed(), kResultOk);
    DestroyWindow(window);
}

// Stacked lanes grow the window at the display's scale and, once they go, it returns to the size
// chosen, whether the host grants each size by calling onSize or without; the room asked for is
// never the size saved, nor is the window at its own size, sent again in window units. Meaningful
// on a display scaled above 100 %; the scale is printed.
TEST_F(EditorTest, ReturnsToTheSizeChosenWhenTheLanesGoAtAnyDisplayScale)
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
        const double scale = displayScale(window);
        std::cout << "display scale " << scale << "\n";
        const auto units = [scale](double css) {
            return static_cast<int>(std::ceil(css * scale - 1e-6));
        };
        ASSERT_TRUE(pumpUntil(
            [&] { return editor->getRect().getHeight() == units(StackedTracks::kHeight); },
            kPageTimeout))
            << "grown for the lanes";
        ViewRect same = editor->getRect();
        editor->onSize(&same); // The host sends the size again.

        own->settings().set(protocol::SettingId::kViewLayout,
                            static_cast<double>(protocol::ViewLayout::kOverlaid));
        ASSERT_TRUE(
            pumpUntil([&] { return editor->getRect().getHeight() == units(500); }, kPageTimeout))
            << "back to the size chosen";
        EXPECT_EQ(editor->getRect().getWidth(), units(1200));
        EXPECT_EQ(own->editorSize(), (engine::EditorSize{.width = 1200, .height = 500}));

        EXPECT_EQ(editor->removed(), kResultOk);
        DestroyWindow(window);
    }
}

// The page lays out in CSS pixels at the editor's default size whatever the display scaling, in
// a DPI-aware host window (sized in physical pixels) and in an unaware one (sized in 96-dpi
// units, which WebView2 still draws sharp, at the display's scale). Meaningful on a display
// scaled above 100 %; the scale is printed.
TEST_F(EditorTest, LaysOutAtTheDefaultCssSizeAtAnyDisplayScale)
{
    for (const auto context :
         {DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, DPI_AWARENESS_CONTEXT_UNAWARE}) {
        const ScopedDpiAwareness awareness(context);
        HWND window = makeWindow();
        std::vector<std::string> received;
        auto editor = makeBareView(received);
        attach(window, *editor);
        WebView& view = *editor->core.webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
        const double scale = displayScale(window);
        std::cout << "display scale " << scale << "\n";
        EXPECT_EQ(editor->core.scaleFactor(), scale);
        EXPECT_EQ(editor->core.width(),
                  static_cast<int>(std::ceil(EditorCore::kDefaultWidth * scale - 1e-6)));
        EXPECT_EQ(evaluate(view, "String(innerWidth)"), std::to_string(EditorCore::kDefaultWidth));
        double displayed = scale;
        if (context == DPI_AWARENESS_CONTEXT_UNAWARE) {
            const ScopedDpiAwareness perMonitor(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            displayed = GetDpiForSystem() / 96.0; // The display's scale, with one display.
        }
        EXPECT_EQ(std::stod("0" + evaluate(view, "String(devicePixelRatio)")), displayed);
        EXPECT_TRUE(AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), context))
            << "the host's thread keeps its DPI awareness";
        editor->close();
        DestroyWindow(window);
    }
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
    WebView& view = *editor->webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const double scale = editor->scaleFactor();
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
    const ViewRect standard(0, 0, toWindowUnits(Editor::kDefaultWidth, scale),
                            toWindowUnits(Editor::kDefaultHeight, scale));
    const std::array sizes{
        Size{.name = "the minimum size", .window = minimum, .cssWidth = Editor::kMinimumWidth},
        Size{.name = "the default size", .window = standard, .cssWidth = Editor::kDefaultWidth},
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
            EXPECT_LE(std::stoi(evaluate(view, fit::kChromeScript)), Editor::kChromeHeight)
                << state.name << " at " << size.name;
        }
    }
    EXPECT_EQ(editor->removed(), kResultOk);
    DestroyWindow(window);
}

// Hosts hide the editor's window when it is closed or the host is minimised; WebView2 cannot
// tell by itself, and the page would keep drawing.
TEST_F(EditorTest, PausesThePageWhileHidden)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    evaluate(view,
             "window.testFrames = 0;"
             "(function count() { window.testFrames++; requestAnimationFrame(count); })(); ''");
    const auto frames = [&] {
        return std::stoi("0" + evaluate(view, "String(window.testFrames)"));
    };
    const auto state = [&] { return evaluate(view, "document.visibilityState"); };

    ShowWindow(window, SW_HIDE);
    ASSERT_TRUE(pumpUntil([&] { return state() == "hidden"; }, std::chrono::seconds(3)));
    const int whileHidden = frames();
    pumpUntil([] { return false; }, std::chrono::milliseconds(500));
    EXPECT_LE(frames() - whileHidden, 1) << "no drawing while hidden";

    ShowWindow(window, SW_SHOWNOACTIVATE);
    ASSERT_TRUE(pumpUntil([&] { return state() == "visible"; }, std::chrono::seconds(3)));
    const int shown = frames();
    EXPECT_TRUE(pumpUntil([&] { return frames() > shown + 10; }, std::chrono::seconds(3)))
        << "drawing again once shown";
    editor->close();
    DestroyWindow(window);
}

// When WebView2 cannot start (here: its browser is looked for in a folder that does not exist,
// as without the runtime), the editor says so instead of staying empty.
// (Not WEBVIEW2_BROWSER_EXECUTABLE_FOLDER: WebView2 ignores it in elevated processes, which CI
// runs.)
TEST_F(EditorTest, ExplainsWhenWebView2CannotStart)
{
    setBrowserFolderForTests(L"C:\\Sineless-no-such-folder");
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    ASSERT_NE(container, nullptr);
    std::wstring text;
    ASSERT_TRUE(pumpUntil(
        [&] {
            std::array<wchar_t, 512> buffer{};
            text.assign(buffer.data(),
                        static_cast<std::size_t>(GetWindowTextW(container, buffer.data(),
                                                                static_cast<int>(buffer.size()))));
            return !text.empty();
        },
        kPageTimeout))
        << "no message while WebView2 cannot start";
    EXPECT_NE(text.find(L"WebView2"), std::wstring::npos);
    editor->close();
    DestroyWindow(window);
    setBrowserFolderForTests({});
}

// The page stays on the embedded UI: a link elsewhere and a new window are refused.
TEST_F(EditorTest, StaysOnTheEmbeddedUi)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    evaluate(view,
             "window.open('https://example.com/'); location.href = 'https://example.com/'; ''");
    pumpUntil([] { return false; }, std::chrono::milliseconds(1500));
    EXPECT_EQ(evaluate(view, "location.href"), "orizon://ui/index.html");
    EXPECT_TRUE(hasSnapshot(view));
    editor->close();
    DestroyWindow(window);
}

// The About popover shows the version the host lists for the plugin, also when the editor cannot
// reach the engine, when a user is most likely to report it.
TEST_F(EditorTest, ShowsTheVersionTheHostIsGiven)
{
    for (const bool withEngine : {true, false}) {
        HWND window = makeWindow();
        std::vector<std::string> received;
        auto editor = withEngine ? makeBareView(received) : makeBareView(received, nullptr);
        attach(window, *editor);
        WebView& view = *editor->core.webView();
        EXPECT_TRUE(pumpUntil(
            [&] {
                return evaluate(view,
                                "document.getElementById('about-version')?.textContent ?? ''") ==
                       engine::kVersionString;
            },
            kPageTimeout))
            << (withEngine ? "with" : "without") << " an engine";
        editor->close();
        DestroyWindow(window);
    }
}

// About Us opens the vendor's site in the default browser, never in the editor. A build
// without the brand has no vendor's site: it offers none, and a request for one opens nothing.
TEST_F(EditorTest, AboutUsOpensTheVendorsPageOnlyInABrandedBuild)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    std::vector<std::string> opened;
    editor->core.setLinkOpener([&opened](std::string_view url) { opened.emplace_back(url); });
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const bool branded = SINELESS_BRANDED == 1;
    EXPECT_EQ(evaluate(view, "String(!(document.getElementById('contact-row')?.hidden ?? true))"),
              branded ? "true" : "false")
        << "About us offered";
    if (branded) {
        evaluate(view, "document.getElementById('about-details').click();"
                       "document.getElementById('contact').click(); ''");
    } else {
        evaluate(view, "window.chrome.webview.postMessage(JSON.stringify({type: 'contact'})); ''");
    }
    // Every message the page sent before this one has been handled, and the work the editor
    // posted for them has run: the dispatcher's queue is first in, first out.
    evaluate(view, "window.chrome.webview.postMessage(JSON.stringify({type: 'arm'})); ''");
    ASSERT_TRUE(pumpUntil([&] { return saw(received, "arm"); }, kPageTimeout));
    bool drained = false;
    auto dispatcher = UiDispatcher::create();
    dispatcher->post([&drained] { drained = true; });
    ASSERT_TRUE(pumpUntil([&] { return drained; }, std::chrono::seconds(5)));
    if (branded) {
        EXPECT_EQ(opened, std::vector<std::string>{branding::kContactUrl});
    } else {
        EXPECT_TRUE(opened.empty()) << opened.front();
    }
    EXPECT_EQ(evaluate(view, "location.href"), "orizon://ui/index.html");
    editor->close();
    DestroyWindow(window);
}

// A crashed renderer is reloaded, and the new page gets the session again.
TEST_F(EditorTest, ReloadsAfterTheRendererCrashes)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    const auto hellos = [&] {
        return std::ranges::count_if(received, [](const std::string& message) {
            return message.find(R"("type":"hello")") != std::string::npos;
        });
    };
    ASSERT_EQ(hellos(), 1);
    ASSERT_TRUE(terminateProcessForTests(view, false));
    EXPECT_TRUE(pumpUntil([&] { return hellos() == 2 && hasSnapshot(view); }, kPageTimeout))
        << "the page did not come back";
    editor->close();
    DestroyWindow(window);
}

// A renderer that keeps crashing is not reloaded forever: after three reloads in a minute the
// editor says so instead.
TEST_F(EditorTest, ExplainsWhenThePageKeepsFailing)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    const auto hellos = [&] {
        return std::ranges::count_if(received, [](const std::string& message) {
            return message.find(R"("type":"hello")") != std::string::npos;
        });
    };
    for (std::ptrdiff_t reload = 0; reload < 3; ++reload) {
        ASSERT_TRUE(
            pumpUntil([&] { return hellos() == reload + 1 && hasSnapshot(view); }, kPageTimeout))
            << "reload " << reload;
        ASSERT_TRUE(terminateProcessForTests(view, false));
    }
    ASSERT_TRUE(pumpUntil([&] { return hellos() == 4 && hasSnapshot(view); }, kPageTimeout));
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    ASSERT_TRUE(terminateProcessForTests(view, false));
    std::wstring text;
    EXPECT_TRUE(pumpUntil(
        [&] {
            std::array<wchar_t, 512> buffer{};
            text.assign(buffer.data(),
                        static_cast<std::size_t>(GetWindowTextW(container, buffer.data(),
                                                                static_cast<int>(buffer.size()))));
            return text.find(L"keeps failing") != std::wstring::npos;
        },
        std::chrono::seconds(10)));
    pumpUntil([] { return false; }, std::chrono::seconds(2));
    EXPECT_EQ(hellos(), 4) << "reloaded past the limit";
    editor->close();
    DestroyWindow(window);
}

// When WebView2's browser exits, every view of it is gone: the editor says so.
TEST_F(EditorTest, ExplainsWhenTheBrowserExits)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    ASSERT_TRUE(terminateProcessForTests(view, true));
    std::wstring text;
    EXPECT_TRUE(pumpUntil(
        [&] {
            std::array<wchar_t, 512> buffer{};
            text.assign(buffer.data(),
                        static_cast<std::size_t>(GetWindowTextW(container, buffer.data(),
                                                                static_cast<int>(buffer.size()))));
            return text.find(L"stopped") != std::wstring::npos;
        },
        std::chrono::seconds(20)));
    editor->close();
    DestroyWindow(window);
}

TEST_F(EditorTest, ExplainsWhenTheEngineIsUnavailable)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received, nullptr);
    attach(window, *editor);
    EXPECT_TRUE(pumpUntil(
        [&] {
            return evaluate(*editor->core.webView(),
                            "String(window.orizonDebug?.error?.code ?? '')") == "engineUnavailable";
        },
        kPageTimeout));
    editor->close();
    DestroyWindow(window);
}

// Opening and closing repeatedly, including closing before WebView2 is ready, leaves nothing
// behind and works every time.
TEST_F(EditorTest, RoundTripsMessagesAcrossOpenCloseCycles)
{
    constexpr int kCycles = 10;
    DWORD handlesAtStart = 0;
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        if (cycle == 2) { // After WebView2's one-time setup.
            GetProcessHandleCount(GetCurrentProcess(), &handlesAtStart);
        }
        HWND window = makeWindow();
        std::vector<std::string> received;
        auto editor = makeBareView(received);
        attach(window, *editor);
        if (cycle % 2 == 1) {
            editor->close(); // While WebView2 starts.
        } else {
            ASSERT_TRUE(
                pumpUntil([&] { return hasSnapshot(*editor->core.webView()); }, kPageTimeout))
                << "cycle " << cycle;
            editor->close();
        }
        DestroyWindow(window);
        pumpUntil([] { return false; }, std::chrono::milliseconds(50));
    }
    pumpUntil([] { return false; }, std::chrono::seconds(1)); // WebView2 winds down.
    DWORD handlesAtEnd = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesAtEnd);
    std::cout << "process handles " << handlesAtStart << " -> " << handlesAtEnd << "\n";
    // WebView2 still leaves handles to its exited processes for views closed before they have
    // finished starting, or while another starts: 2.5 to 3 per cycle here, where half the
    // editors close that early, as a user hardly can. Guards against more.
    EXPECT_LE(static_cast<int>(handlesAtEnd) - static_cast<int>(handlesAtStart), 4 * (kCycles - 2))
        << "handles left behind by " << kCycles - 2 << " open/close cycles";
}

// As a user opens and closes the editor: each one loads before it closes. WebView2 leaves a
// handle behind for each view closed while visible; the editor hides it first.
TEST_F(EditorTest, LeavesNoHandlesBehindWhenClosedAfterLoading)
{
    constexpr int kCycles = 32;
    DWORD handlesAtStart = 0;
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        if (cycle == 2) { // After WebView2's one-time setup.
            GetProcessHandleCount(GetCurrentProcess(), &handlesAtStart);
        }
        HWND window = makeWindow();
        std::vector<std::string> received;
        auto editor = makeBareView(received);
        attach(window, *editor);
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*editor->core.webView()); }, kPageTimeout))
            << "cycle " << cycle;
        editor->close();
        DestroyWindow(window);
        pumpUntil([] { return false; }, std::chrono::milliseconds(50));
    }
    pumpUntil([] { return false; }, std::chrono::seconds(1)); // WebView2 winds down.
    DWORD handlesAtEnd = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesAtEnd);
    std::cout << "process handles " << handlesAtStart << " -> " << handlesAtEnd << "\n";
    // The count moves with WebView2's own processes, by up to about 12 either way without any
    // leak (-12 to +4 over ten runs in a Windows 11 VM, +7 once on CI): half a handle per cycle
    // stays above that noise, and below the one per cycle a handle left behind by each editor
    // would add.
    EXPECT_LE(static_cast<int>(handlesAtEnd) - static_cast<int>(handlesAtStart), (kCycles - 2) / 2)
        << "handles left behind by " << kCycles - 2 << " open/close cycles";
}

// The pointer as a view's hold sees it, in physical pixels, recording what the hold does to it;
// the real one is never touched, as the tests run in the developer's session.
class FakePointer final : public PointerControl
{
public:
    ScreenPoint position() override { return at; }
    bool primaryButtonDown() override { return buttonDown; }
    double now() override { return ++clock; } // Later at every call, as the view stamps moves.
    void hide() override { calls.emplace_back("hide"); }
    void show() override { calls.emplace_back("show"); }
    void freeze() override { calls.emplace_back("freeze"); }
    void unfreeze() override { calls.emplace_back("unfreeze"); }
    void warp(ScreenPoint point) override
    {
        warpedTo = point;
        calls.emplace_back("warp");
        if (canBeMoved) {
            at = point;
        }
    }
    [[nodiscard]] auto warps() const { return std::ranges::count(calls, std::string("warp")); }

    ScreenPoint at{.x = 500, .y = 400};
    bool buttonDown = true;
    // False for a device that reports absolute positions, such as a remote desktop's.
    bool canBeMoved = true;
    std::vector<std::string> calls;
    ScreenPoint warpedTo{};

private:
    double clock = 0;
};

// Why a test that compares units of the display skips at 100 %.
constexpr const char* kNeedsAScaledDisplay =
    "the display is at 100 %, where every DPI awareness reads the same pixels: this needs a "
    "display scaled above 100 % (scripts\\windows\\Test-Scale.ps1)";

const std::vector<std::string> kHeld{"hide", "freeze"};
const std::vector<std::string> kHeldAndLetGo{"hide", "freeze", "unfreeze", "show"};

// The pointer hold under both kinds of host window: a per-monitor-aware one, where WebView2 sits
// in a child window, and a DPI-unaware one, where it draws into a visual. The view measures the
// fake pointer's travel at 1.25 physical pixels per CSS pixel, whatever the display.
class PointerHoldTest : public EditorTest, public ::testing::WithParamInterface<bool>
{
protected:
    void SetUp() override { open(1.25); }

    void TearDown() override
    {
        if (editor && !closed) {
            editor->close();
        }
        DestroyWindow(window);
        awareness.reset();
    }

    // Opens the editor holding the fake pointer, with `scale` physical pixels per CSS pixel (0:
    // the scale the page draws at), and waits for the page.
    void open(double scale)
    {
        awareness.emplace(GetParam() ? DPI_AWARENESS_CONTEXT_UNAWARE
                                     : DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        window = makeWindow();
        setPointerControlForTests(&pointer, [this] { return shift; }, scale);
        editor = makeBareView(received);
        attach(window, *editor);
        setPointerControlForTests(nullptr, {}, 0);
        view = editor->core.webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*view); }, kPageTimeout));
        // What the page's drag field does when a value is pressed.
        evaluate(*view, "window.travels = []; window.orizonPointerHold.onTravel = "
                        "(travel, fine) => window.travels.push(`${travel} ${fine}`); ''");
    }

    void startHold() { evaluate(*view, "window.orizonPointerHold.start(); ''"); }
    void endHold() { evaluate(*view, "window.orizonPointerHold.end(); ''"); }
    std::string travels() { return evaluate(*view, "window.travels.join(', ')"); }

    bool waitFor(const std::function<bool()>& condition)
    {
        return pumpUntil(condition, std::chrono::seconds(5));
    }
    // Long enough for several of the view's checks of the pointer.
    static void letTheViewRun()
    {
        pumpUntil([] { return false; }, std::chrono::milliseconds(150));
    }

    // A hold ended while a WebView2 process died, with the button still down: the view's check of
    // the button is not what ends it. The process ended is not always this view's (once in four
    // runs under a DPI-unaware parent no failure reached the view within a minute), so one is
    // ended every few seconds until this view's hold ends.
    void endsWhenAProcessEnds(bool browser)
    {
        startHold();
        ASSERT_TRUE(waitFor([&] { return pointer.calls == kHeld; }));
        const auto deadline = std::chrono::steady_clock::now() + kPageTimeout;
        bool letGo = false;
        while (!letGo && std::chrono::steady_clock::now() < deadline) {
            ASSERT_TRUE(terminateProcessForTests(*view, browser));
            letGo = waitFor([&] { return pointer.calls == kHeldAndLetGo; });
        }
        EXPECT_TRUE(letGo);
        EXPECT_EQ(pointer.calls, kHeldAndLetGo);
    }

    FakePointer pointer; // Outlives the editor, whose view holds it.
    bool shift = false;
    bool closed = false;
    std::optional<ScopedDpiAwareness> awareness;
    HWND window = nullptr;
    std::vector<std::string> received;
    std::unique_ptr<BareView> editor;
    WebView* view = nullptr;
};

TEST_P(PointerHoldTest, HidesAndHoldsThePointerWhenThePageAsks)
{
    startHold();
    ASSERT_TRUE(waitFor([&] { return travels() == "0 false"; })) << travels();
    EXPECT_EQ(pointer.calls, kHeld);
    endHold();
    ASSERT_TRUE(waitFor([&] { return pointer.calls.size() == 4; }));
    EXPECT_EQ(pointer.calls, kHeldAndLetGo) << "shown where it is: it never moved";
}

TEST_P(PointerHoldTest, FollowsThePointerAndPutsItBack)
{
    const ScreenPoint press = pointer.at;
    startHold();
    ASSERT_TRUE(waitFor([&] { return travels() == "0 false"; }));
    pointer.at.y -= 25; // 20 CSS pixels up.
    ASSERT_TRUE(waitFor([&] { return travels().ends_with("-20 false"); })) << travels();
    EXPECT_EQ(pointer.warpedTo.x, press.x) << "back at the very pixel it was pressed on";
    EXPECT_EQ(pointer.warpedTo.y, press.y);
    EXPECT_EQ(pointer.at.y, press.y);
    shift = true;
    pointer.at.y -= 25;
    ASSERT_TRUE(waitFor([&] { return travels().ends_with("-40 true"); })) << travels();
    endHold();
    ASSERT_TRUE(waitFor([&] { return !pointer.calls.empty() && pointer.calls.back() == "show"; }));
    EXPECT_EQ(pointer.calls[pointer.calls.size() - 2], "unfreeze");

    // The pointer is the user's again: the view neither moves it back nor reports it.
    const auto warps = pointer.warps();
    const std::string reported = travels();
    pointer.at.y -= 30;
    letTheViewRun();
    EXPECT_EQ(pointer.warps(), warps);
    EXPECT_EQ(travels(), reported);

    // The next hold counts from its own press.
    shift = false;
    evaluate(*view, "window.travels = []; ''");
    startHold();
    ASSERT_TRUE(waitFor([&] { return travels() == "0 false"; }));
    pointer.at.y -= 25;
    EXPECT_TRUE(waitFor([&] { return travels().ends_with("-20 false"); })) << travels();
}

TEST_P(PointerHoldTest, CountsMotionOnceWhereThePointerCannotBeMovedBack)
{
    const ScreenPoint press = pointer.at;
    pointer.canBeMoved = false;
    startHold();
    ASSERT_TRUE(waitFor([&] { return travels() == "0 false"; }));
    pointer.at.y -= 25;
    ASSERT_TRUE(waitFor([&] { return travels() == "0 false, -20 false"; })) << travels();
    letTheViewRun();
    EXPECT_EQ(travels(), "0 false, -20 false") << "the same motion is not counted at every check";
    endHold();
    ASSERT_TRUE(waitFor([&] { return !pointer.calls.empty() && pointer.calls.back() == "show"; }));
    EXPECT_EQ(pointer.calls[pointer.calls.size() - 3], "warp") << "asked back to the press";
    EXPECT_EQ(pointer.warpedTo.y, press.y);
}

TEST_P(PointerHoldTest, EndsWhenTheButtonIsFoundUpWithNoRelease)
{
    startHold();
    ASSERT_TRUE(waitFor([&] { return pointer.calls == kHeld; }));
    pointer.buttonDown = false;
    ASSERT_TRUE(waitFor([&] { return pointer.calls == kHeldAndLetGo; }));

    // The view let go of it: it is not moved back, and the page's late end changes nothing.
    pointer.at.y -= 30;
    letTheViewRun();
    endHold();
    letTheViewRun();
    EXPECT_EQ(pointer.calls, kHeldAndLetGo);

    pointer.buttonDown = true;
    startHold();
    ASSERT_TRUE(waitFor([&] { return pointer.calls.size() == 6; }));
    EXPECT_EQ(pointer.calls[4], "hide");
    EXPECT_EQ(pointer.calls[5], "freeze");
}

TEST_P(PointerHoldTest, HoldsNothingWhileTheButtonIsUp)
{
    pointer.buttonDown = false; // Released before the page's request arrived.
    startHold();
    pumpUntil([] { return false; }, std::chrono::milliseconds(300));
    pointer.at.y -= 30;
    letTheViewRun();
    EXPECT_TRUE(pointer.calls.empty());
    EXPECT_EQ(travels(), "");

    pointer.buttonDown = true;
    startHold();
    ASSERT_TRUE(waitFor([&] { return travels() == "0 false"; })) << travels();
    EXPECT_EQ(pointer.calls, kHeld);
}

TEST_P(PointerHoldTest, ShowsThePointerWhenClosedDuringAHold)
{
    startHold();
    ASSERT_TRUE(waitFor([&] { return pointer.calls == kHeld; }));
    editor->close();
    closed = true;
    EXPECT_EQ(pointer.calls, kHeldAndLetGo);
}

// A page process that dies mid-drag cannot end its hold: the view does, with the button still down.
TEST_P(PointerHoldTest, ShowsThePointerWhenThePageProcessEndsDuringAHold)
{
    endsWhenAProcessEnds(false);
}

TEST_P(PointerHoldTest, ShowsThePointerWhenTheBrowserExitsDuringAHold)
{
    endsWhenAProcessEnds(true);
}

// A host calls the editor as a thread of whatever DPI awareness the window being served has, and
// not the same one for the page's request as for the view's timer. The pointer is read and placed
// in the screen's own pixels in each: read in two units, a click alone counted as travel and the
// pointer came back a quarter further from the screen's corner (Live's Auto-Scale at 125 %). The
// pointer is placed where it already is, so it moves only if the units differ. They differ only
// on a display scaled above 100 %: at 100 % the test says it checked nothing, and the run at each
// scale (scripts\windows\Test-Scale.ps1) and HOSTS.md's step 5 are where the check is made.
TEST(PointerControlWinTest, ReadsAndPlacesThePointerInScreenPixelsInAnyDpiAwareness)
{
    const auto readAs = [](DPI_AWARENESS_CONTEXT context) {
        const ScopedDpiAwareness awareness(context);
        return realPointerPositionForTests();
    };
    UINT systemDpi = 0;
    {
        const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        systemDpi = GetDpiForSystem();
    }
    std::cout << "system display scale " << systemDpi / 96.0 << "\n";
    if (systemDpi == USER_DEFAULT_SCREEN_DPI) {
        GTEST_SKIP() << kNeedsAScaledDisplay;
    }
    // Again if the pointer moved by itself meanwhile: someone may be using the mouse.
    for (int attempt = 0; attempt < 5; ++attempt) {
        const ScreenPoint aware = readAs(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (aware.x == 0 && aware.y == 0) {
            GTEST_SKIP() << "the pointer is at the screen's corner, where every unit agrees";
        }
        const ScreenPoint unaware = readAs(DPI_AWARENESS_CONTEXT_UNAWARE);
        {
            const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_UNAWARE);
            placeRealPointerForTests(aware);
        }
        const ScreenPoint placed = readAs(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const bool same = unaware.x == aware.x && unaware.y == aware.y && placed.x == aware.x &&
                          placed.y == aware.y;
        if (same || attempt == 4) {
            EXPECT_EQ(unaware.x, aware.x) << "read as a DPI-unaware thread";
            EXPECT_EQ(unaware.y, aware.y);
            EXPECT_EQ(placed.x, aware.x) << "placed where it was, as a DPI-unaware thread";
            EXPECT_EQ(placed.y, aware.y);
            break;
        }
    }
}

// A hold lasts while the button the user pressed the value with is down. With the buttons
// switched for the left hand that is the right button: read from the left one, the hold would
// never start and the drag would follow a moving pointer.
TEST(PointerControlWinTest, HoldsWhileTheButtonALeftHandedSetupPressesWithIsDown)
{
    const bool down = true;
    const bool up = false;
    // Switched for the left hand: the right button is the one.
    EXPECT_TRUE(primaryButtonHeld(true, up, down));
    EXPECT_FALSE(primaryButtonHeld(true, down, up)) << "the secondary button";
    // As Windows comes: the left one.
    EXPECT_TRUE(primaryButtonHeld(false, down, up));
    EXPECT_FALSE(primaryButtonHeld(false, up, down)) << "the secondary button";
}

const auto kParentName = [](const ::testing::TestParamInfo<bool>& info) {
    return info.param ? "DpiUnawareParent" : "PerMonitorAwareParent";
};

INSTANTIATE_TEST_SUITE_P(Parents, PointerHoldTest, ::testing::Bool(), kParentName);

// The scale a hold measures travel with when the tests give none: the one the page draws at.
// On the display's own scale it differs from 1 only above 100 %; at 100 % the test says it
// checked nothing.
class MeasuredPointerScaleTest : public PointerHoldTest
{
protected:
    void SetUp() override { open(0); }

    // A pointer moved 30 physical pixels up is reported as that many of the page's pixels.
    void expectTravelInThePagesPixels()
    {
        const double pageScale = std::stod(evaluate(*view, "String(devicePixelRatio)"));
        std::cout << "the page draws at " << pageScale << " physical pixels per CSS pixel\n";
        EXPECT_DOUBLE_EQ(pointerScaleForTests(*view), pageScale);

        startHold();
        ASSERT_TRUE(waitFor([&] { return travels() == "0 false"; }));
        pointer.at.y -= 30;
        // As the view reports it: in thousandths of a CSS pixel.
        const std::string expected =
            evaluate(*view, "String(" + std::to_string(std::llround(-30 / pageScale * 1000)) +
                                " / 1000) + ' false'");
        EXPECT_TRUE(waitFor([&] { return travels().ends_with(expected); }))
            << travels() << ", expected " << expected;
    }
};

TEST_P(MeasuredPointerScaleTest, MeasuresTravelAtTheScaleThePageDrawsAt)
{
    if (evaluate(*view, "String(devicePixelRatio)") == "1") {
        GTEST_SKIP() << kNeedsAScaledDisplay;
    }
    expectTravelInThePagesPixels();
}

INSTANTIATE_TEST_SUITE_P(Parents, MeasuredPointerScaleTest, ::testing::Bool(), kParentName);

// The same with the editor told its window is on a display at 150 %, so that the scale is not 1
// on a display at 100 % either. Under a per-monitor-aware window only: a DPI-unaware one has no
// scale of its own to be told.
class ScaledEditorPointerTest : public MeasuredPointerScaleTest
{
protected:
    void SetUp() override
    {
        EditorCore::setDisplayScaleForTests([](void*) { return 1.5; });
        MeasuredPointerScaleTest::SetUp();
    }

    void TearDown() override
    {
        MeasuredPointerScaleTest::TearDown();
        EditorCore::setDisplayScaleForTests({});
    }
};

TEST_P(ScaledEditorPointerTest, MeasuresTravelInThePagesPixelsOnAScaledDisplay)
{
    ASSERT_EQ(evaluate(*view, "String(devicePixelRatio)"), "1.5");
    expectTravelInThePagesPixels();
}

INSTANTIATE_TEST_SUITE_P(Parents, ScaledEditorPointerTest, ::testing::Values(false), kParentName);

} // namespace
} // namespace orizon::editor
