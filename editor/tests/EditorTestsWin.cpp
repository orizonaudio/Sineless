#include "BareView.h"
#include "Branding.h"
#include "WinPageTesting.h"
#include "editor/DisplayScale.h"
#include "editor/PointerHold.h"
#include "editor/Transport.h"
#include "editor/UiDispatcher.h"
#include "editor/WebView.h"
#include "engine/Engine.h"
#include "engine/Version.h"
#include "win/WebViewWinTesting.h"

// windows.h comes with WinPageTesting.h, before the other Windows headers.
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

using testing::kPageTimeout;
using testing::pumpUntil;
using testing::ScopedDpiAwareness;

// The editor with no plugin format around it: the VST3 view's own tests are in
// formats/vst3/tests/EditorViewTestsWin.cpp.
class EditorTest : public testing::EditorWindowTest
{
protected:
    // Sizes the window's client area to the editor, as a host does, then opens the editor in it.
    static void attach(HWND window, BareView& editor)
    {
        RECT frame{0, 0, editor.core.width(), editor.core.height()};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window));
        SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        editor.open(window);
    }

    std::unique_ptr<BareView>
    makeBareView(std::vector<std::string>& received,
                 std::shared_ptr<engine::Engine> engine = std::make_shared<engine::Engine>())
    {
        return std::make_unique<BareView>(std::move(engine), [&received](std::string_view message) {
            received.emplace_back(message);
        });
    }
};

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

// The page's messages are handled in the host window's DPI awareness, as the host's own calls
// into the editor are, whatever awareness the thread has when WebView2 calls back: Live's is
// per-monitor aware under the DPI-unaware window it opens with Auto-Scale on, and a host reads
// the sizes the editor asks for in the calling thread's units, so a grip drag handled in another
// awareness gets the window resized wrong. In a test process WebView2 calls back in the parent's
// awareness, so the message is handed in with the thread as Live's is. Checked at any display
// scale: it reads the awareness, not a size.
TEST_F(EditorTest, HandlesPageMessagesInTheHostWindowsDpiAwareness)
{
    for (const auto context :
         {DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, DPI_AWARENESS_CONTEXT_UNAWARE}) {
        const bool unaware = context == DPI_AWARENESS_CONTEXT_UNAWARE;
        SCOPED_TRACE(unaware ? "DPI-unaware parent" : "per-monitor-aware parent");
        std::optional<DPI_AWARENESS> during;
        auto editor = std::make_unique<BareView>(
            std::make_shared<engine::Engine>(), [&during](std::string_view) {
                during = GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext());
            });
        HWND window = nullptr;
        {
            // The host opens its window and the editor in the window's awareness.
            const ScopedDpiAwareness awareness(context);
            window = makeWindow();
            attach(window, *editor);
        }
        WebView& view = *editor->core.webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
        during.reset();
        {
            const ScopedDpiAwareness perMonitor(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            const std::string resize = R"({"type":")" +
                                       std::string(messageName(protocol::MessageType::kResize)) +
                                       R"(","width":1040,"height":580})";
            ASSERT_TRUE(receivePageMessageForTests(view, resize));
            EXPECT_EQ(GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()),
                      DPI_AWARENESS_PER_MONITOR_AWARE)
                << "the host's thread keeps its DPI awareness";
        }
        ASSERT_TRUE(during) << "the message reaches the editor";
        EXPECT_EQ(*during, unaware ? DPI_AWARENESS_UNAWARE : DPI_AWARENESS_PER_MONITOR_AWARE)
            << "handled in the window's awareness";
        editor->close();
        DestroyWindow(window);
    }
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
