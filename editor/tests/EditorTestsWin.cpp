#include "BareView.h"
#include "Branding.h"
#include "PageRules.h"
#include "WinPageTesting.h"
#include "editor/DisplayScale.h"
#include "editor/FrameBarcode.h"
#include "editor/PointerHold.h"
#include "editor/Transport.h"
#include "editor/UiDispatcher.h"
#include "editor/WebView.h"
#include "engine/Engine.h"
#include "engine/Version.h"
#include "protocol/Protocol.h"
#include "win/TraceLayerWin.h"
#include "win/WebViewWinTesting.h"

// windows.h comes with WinPageTesting.h, before the other Windows headers.
#include <WebView2.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <wrl.h>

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
    // The page draws the traces: these tests cover the page's own frame flow and drawing;
    // NativeTracesTest covers the traces drawn natively.
    static void SetUpTestSuite()
    {
        testing::EditorWindowTest::SetUpTestSuite();
        EditorCore::setNativeTraces(false);
    }

    static void TearDownTestSuite() { EditorCore::setNativeTraces(true); }

    // Sizes the window's client area to the editor, as a host does, then opens the editor in it.
    static void attach(HWND window, BareView& editor)
    {
        RECT frame{
            .left = 0, .top = 0, .right = editor.core.width(), .bottom = editor.core.height()};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window));
        SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        editor.open(window);
    }

    // The text of the editor's container: a notice, painted in the page's place.
    static std::wstring noticeText(HWND container)
    {
        std::array<wchar_t, 512> buffer{};
        return {buffer.data(), static_cast<std::size_t>(GetWindowTextW(
                                   container, buffer.data(), static_cast<int>(buffer.size())))};
    }

    // Hides the host's window (SW_HIDE: a host closing the editor) or minimises it, then shows it
    // again, each time until the view has seen it.
    static bool hideAndShow(HWND window, WebView& view, int hide)
    {
        ShowWindow(window, hide);
        if (!pumpUntil([&] { return !onScreenForTests(view); }, std::chrono::seconds(3))) {
            return false;
        }
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return pumpUntil([&] { return onScreenForTests(view); }, std::chrono::seconds(3));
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
// units, which WebView2 still draws sharp, at the display's scale), at the display's own scale,
// which is printed, and at 125 % given to the editor (EditorCore::setDisplayScaleForTests), so
// that the conversion is checked off 100 % on a display at 100 % too, as CI's is (96 dpi). A given
// scale needs a per-monitor-aware window: an unaware one has no scale of its own to be told.
TEST_F(EditorTest, LaysOutAtTheDefaultCssSizeAtAnyDisplayScale)
{
    struct Case
    {
        DPI_AWARENESS_CONTEXT context;
        double given = 0.0; // The display's own.
    };
    for (const Case& scaled :
         {Case{.context = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2},
          Case{.context = DPI_AWARENESS_CONTEXT_UNAWARE},
          Case{.context = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, .given = 1.25}}) {
        SCOPED_TRACE(scaled.given > 0.0 ? "given 125 %"
                     : scaled.context == DPI_AWARENESS_CONTEXT_UNAWARE
                         ? "the display's own, unaware"
                         : "the display's own, per-monitor aware");
        const testing::ScopedDisplayScale given(scaled.given);
        const ScopedDpiAwareness awareness(scaled.context);
        HWND window = makeWindow();
        std::vector<std::string> received;
        auto editor = makeBareView(received);
        attach(window, *editor);
        WebView& view = *editor->core.webView();
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
        const double scale = scaled.given > 0.0 ? scaled.given : displayScale(window);
        std::cout << "display scale " << scale << "\n";
        EXPECT_EQ(editor->core.scaleFactor(), scale);
        EXPECT_EQ(editor->core.width(),
                  static_cast<int>(std::ceil(EditorCore::kDefaultWidth * scale - 1e-6)));
        EXPECT_EQ(evaluate(view, "String(innerWidth)"), std::to_string(EditorCore::kDefaultWidth));
        double displayed = scale;
        if (scaled.context == DPI_AWARENESS_CONTEXT_UNAWARE) {
            const ScopedDpiAwareness perMonitor(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            displayed = GetDpiForSystem() / 96.0; // The display's scale, with one display.
        }
        EXPECT_EQ(std::stod("0" + evaluate(view, "String(devicePixelRatio)")), displayed);
        EXPECT_TRUE(AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), scaled.context))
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
    // A refused navigation is no failure to load: the page stays shown, with no notice.
    EXPECT_TRUE(pageVisibleForTests(view));
    EXPECT_EQ(noticeText(FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr)),
              L"");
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
    EXPECT_TRUE(pageVisibleForTests(view)) << "the page that came back is shown";
    EXPECT_EQ(noticeText(FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr)),
              L"");
    editor->close();
    DestroyWindow(window);
}

// What keeps the editor's page from loading in a setup the editor supports.
enum class LoadFailure : std::uint8_t
{
    kPageMissing,   // A broken build: the start address is answered "not found".
    kSchemeUnknown, // A WebView2 Runtime before 110, which cannot register the editor's scheme.
};

class PageCannotLoadTest : public EditorTest, public ::testing::WithParamInterface<LoadFailure>
{
protected:
    void SetUp() override
    {
        if (GetParam() == LoadFailure::kPageMissing) {
            setStartUrlForTests("orizon://ui/missing.html");
        } else {
            setSchemeRegistrationForTests(false);
        }
    }

    void TearDown() override
    {
        setStartUrlForTests("");
        setSchemeRegistrationForTests(true);
    }
};

// A page that cannot load leaves neither WebView2's own error page nor an empty window: the editor
// says what to do, in the page's place, as on macOS, and it stays so when the host hides and shows
// the editor's window.
TEST_P(PageCannotLoadTest, ExplainsWhenThePageCannotLoad)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    const std::wstring notice(kCouldNotLoadNotice.begin(), kCouldNotLoadNotice.end()); // ASCII.
    EXPECT_TRUE(pumpUntil([&] { return noticeText(container) == notice; }, kPageTimeout))
        << "shown: " << noticeText(container);
    EXPECT_FALSE(pageVisibleForTests(view)) << "WebView2 over the notice";
    for (const int hide : {SW_HIDE, SW_SHOWMINNOACTIVE}) {
        SCOPED_TRACE(hide == SW_HIDE ? "hidden" : "minimised");
        ASSERT_TRUE(hideAndShow(window, view, hide));
        EXPECT_FALSE(pageVisibleForTests(view)) << "WebView2 shown again over the notice";
        EXPECT_EQ(noticeText(container), notice);
    }
    editor->close();
    DestroyWindow(window);
}

INSTANTIATE_TEST_SUITE_P(Failures, PageCannotLoadTest,
                         ::testing::Values(LoadFailure::kPageMissing, LoadFailure::kSchemeUnknown),
                         [](const ::testing::TestParamInfo<LoadFailure>& info) {
                             return info.param == LoadFailure::kPageMissing ? "PageMissing"
                                                                            : "SchemeUnknown";
                         });

// A page that loads after a notice replaces it: when the renderer of a page that could not load
// ends and the page then loads, WebView2 shows it again, with no notice left over it. (The path a
// user can meet: a renderer that dies while the page loads, whose load is then reported failed.)
TEST_F(EditorTest, ShowsThePageThatLoadsAfterANotice)
{
    setStartUrlForTests("orizon://ui/missing.html");
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    const std::wstring notice(kCouldNotLoadNotice.begin(), kCouldNotLoadNotice.end()); // ASCII.
    const bool noticeShown =
        pumpUntil([&] { return noticeText(container) == notice; }, kPageTimeout);
    setStartUrlForTests(""); // The page is found from now on.
    ASSERT_TRUE(noticeShown);
    ASSERT_TRUE(terminateProcessForTests(view, false));
    EXPECT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    EXPECT_EQ(noticeText(container), L"");
    EXPECT_TRUE(pageVisibleForTests(view)) << "the page that loaded is hidden under the notice";
    editor->close();
    DestroyWindow(window);
}

// A frame held for the page belongs to that page: when its renderer dies, the page that comes back
// does not receive the dead page's last frame first.
TEST_F(EditorTest, DropsTheDeadPagesFrame)
{
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received, nullptr); // No engine: no frame arrives by itself.
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return saw(received, "hello"); }, kPageTimeout));
    // The page asks for its first frame as it says hello. An empty frame answers that request,
    // whether it has reached the editor yet or not, and the page takes it as superseded and asks
    // for no other: from then on no request is open.
    view.sendFrame({});
    ASSERT_TRUE(pumpUntil([&] { return !heldFrameForTests(view); }, std::chrono::seconds(10)));
    ICoreWebView2* core = coreForTests(view);
    ASSERT_NE(core, nullptr);
    std::optional<bool> heldAsTheReloadStarts;
    EventRegistrationToken token{};
    core->add_NavigationStarting(
        Microsoft::WRL::Callback<ICoreWebView2NavigationStartingEventHandler>(
            [&](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*) -> HRESULT {
                if (!heldAsTheReloadStarts) {
                    heldAsTheReloadStarts = heldFrameForTests(view);
                }
                return S_OK;
            })
            .Get(),
        &token);
    // A frame made while no request is open is held; the renderer ends before any request could
    // take it (no messages are handled in between).
    const std::array<std::byte, 4> frame{std::byte{0xde}, std::byte{0xad}, std::byte{0xbe},
                                         std::byte{0xef}};
    view.sendFrame(frame);
    ASSERT_TRUE(heldFrameForTests(view));
    ASSERT_TRUE(terminateProcessForTests(view, false));
    ASSERT_TRUE(pumpUntil([&] { return heldAsTheReloadStarts.has_value(); }, kPageTimeout))
        << "the page was not reloaded";
    EXPECT_EQ(heldAsTheReloadStarts, std::optional<bool>(false))
        << "the reloaded page would receive the dead page's frame";
    core->remove_NavigationStarting(token);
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
    // The notice stays what shows when the host hides and shows the editor's window: WebView2,
    // which holds the failed page, is not made visible over it again.
    EXPECT_FALSE(pageVisibleForTests(view)) << "WebView2 over the notice";
    for (const int hide : {SW_HIDE, SW_SHOWMINNOACTIVE}) {
        SCOPED_TRACE(hide == SW_HIDE ? "hidden" : "minimised");
        ASSERT_TRUE(hideAndShow(window, view, hide));
        EXPECT_FALSE(pageVisibleForTests(view)) << "WebView2 shown again over the notice";
        EXPECT_NE(noticeText(container).find(L"keeps failing"), std::wstring::npos);
    }
    editor->close();
    DestroyWindow(window);
}

// WebView2's window that takes the page's input, under the host's window.
HWND pageInputWindow(HWND window)
{
    HWND found = nullptr;
    EnumChildWindows(
        window,
        [](HWND child, LPARAM param) -> BOOL {
            std::array<wchar_t, 64> name{};
            GetClassNameW(child, name.data(), static_cast<int>(name.size()));
            if (std::wstring_view(name.data()) == L"Chrome_RenderWidgetHostHWND") {
                *reinterpret_cast<HWND*>(param) = child;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

// A page that stops answering for a while (a busy machine, or the host's own thread held up) is
// left to recover, as on macOS, which has no such signal: it is not reloaded, so it keeps its state
// (zoom, cursors, freeze), and no notice replaces it. WebView2 reports a renderer unresponsive
// once input has gone unanswered for 15 s, and again every few seconds while it stays so.
TEST_F(EditorTest, LeavesAHungPageToRecover)
{
    // WebView2's own input window exists only where it hosts the page in a window of its own: under
    // a DPI-aware host window, not an unaware one (WebViewWin.cpp, Window-to-Visual hosting).
    const ScopedDpiAwareness aware(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    ICoreWebView2* core = coreForTests(view);
    ASSERT_NE(core, nullptr);
    int unresponsive = 0;
    EventRegistrationToken token{};
    core->add_ProcessFailed(
        Microsoft::WRL::Callback<ICoreWebView2ProcessFailedEventHandler>(
            [&](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                args->get_ProcessFailedKind(&kind);
                if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE) {
                    ++unresponsive;
                }
                return S_OK;
            })
            .Get(),
        &token);
    // The page marks itself, then is busy for longer than WebView2 waits for an answer.
    evaluate(view, "window.marked = 'yes'; setTimeout(() => { const end = Date.now() + 30000; "
                   "while (Date.now() < end) {} }, 100); ''");
    HWND input = pageInputWindow(window);
    ASSERT_NE(input, nullptr);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (unresponsive == 0 && std::chrono::steady_clock::now() < deadline) {
        PostMessageW(input, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(200, 200));
        PostMessageW(input, WM_LBUTTONUP, 0, MAKELPARAM(200, 200));
        PostMessageW(input, WM_KEYDOWN, 'A', 1);
        PostMessageW(input, WM_KEYUP, 'A', 0xC0000001);
        pumpUntil([&] { return unresponsive > 0; }, std::chrono::seconds(2));
    }
    ASSERT_GT(unresponsive, 0) << "WebView2 did not report the page unresponsive";
    EXPECT_TRUE(
        pumpUntil([&] { return evaluate(view, "String(window.marked)") == "yes"; }, kPageTimeout))
        << "the page did not recover, or was replaced";
    EXPECT_TRUE(saw(received, "hello"));
    EXPECT_EQ(std::ranges::count_if(received,
                                    [](const std::string& message) {
                                        return message.find(R"("type":"hello")") !=
                                               std::string::npos;
                                    }),
              1)
        << "the page was reloaded";
    EXPECT_TRUE(pageVisibleForTests(view));
    EXPECT_EQ(noticeText(FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr)),
              L"");
    core->remove_ProcessFailed(token);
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
    // As after the reload limit (ExplainsWhenThePageKeepsFailing, which fails without the notice's
    // own hiding): the notice stays through a hide and show. Here the browser is gone, so WebView2
    // could not come back anyway; this guards the notice.
    for (const int hide : {SW_HIDE, SW_SHOWMINNOACTIVE}) {
        SCOPED_TRACE(hide == SW_HIDE ? "hidden" : "minimised");
        ASSERT_TRUE(hideAndShow(window, view, hide));
        EXPECT_FALSE(pageVisibleForTests(view)) << "WebView2 shown again over the notice";
        EXPECT_NE(noticeText(container).find(L"stopped"), std::wstring::npos);
    }
    editor->close();
    DestroyWindow(window);
}

// The tests' views keep their profiles in a folder of their own (EditorWindowTest), so that ending
// their browser, as the test above does, never stops an editor a host has open on the machine:
// here one opened in another folder, as the user's own profile is.
TEST_F(EditorTest, EndingTheTestsBrowserLeavesAHostsEditorRunning)
{
    const std::wstring hostsProfiles = testing::testProfilesFolder() + L" host";
    setProfilesFolderForTests(hostsProfiles);
    HWND hostWindow = makeWindow();
    std::vector<std::string> hostReceived;
    auto host = makeBareView(hostReceived);
    attach(hostWindow, *host);
    setProfilesFolderForTests(testing::testProfilesFolder());
    WebView& hostView = *host->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(hostView); }, kPageTimeout));

    HWND window = makeWindow();
    std::vector<std::string> received;
    auto editor = makeBareView(received);
    attach(window, *editor);
    WebView& view = *editor->core.webView();
    ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(view); }, kPageTimeout));
    HWND container = FindWindowExW(window, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    ASSERT_TRUE(terminateProcessForTests(view, true));
    ASSERT_TRUE(pumpUntil(
        [&] {
            std::array<wchar_t, 512> buffer{};
            GetWindowTextW(container, buffer.data(), static_cast<int>(buffer.size()));
            return std::wstring_view(buffer.data()).find(L"stopped") != std::wstring_view::npos;
        },
        std::chrono::seconds(20)))
        << "the test's browser exited";

    HWND hostContainer = FindWindowExW(hostWindow, nullptr, L"OrizonSinelessWebViewHost", nullptr);
    EXPECT_EQ(GetWindowTextLengthW(hostContainer), 0) << "the host's editor says nothing stopped";
    EXPECT_TRUE(hasSnapshot(hostView)) << "the host's editor still runs";
    editor->close();
    DestroyWindow(window);
    host->close();
    DestroyWindow(hostWindow);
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

std::vector<std::string> heldCalls()
{
    return {"hide", "freeze"};
}

std::vector<std::string> heldAndLetGoCalls()
{
    return {"hide", "freeze", "unfreeze", "show"};
}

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
        ASSERT_TRUE(waitFor([&] { return pointer.calls == heldCalls(); }));
        const auto deadline = std::chrono::steady_clock::now() + kPageTimeout;
        bool letGo = false;
        while (!letGo && std::chrono::steady_clock::now() < deadline) {
            ASSERT_TRUE(terminateProcessForTests(*view, browser));
            letGo = waitFor([&] { return pointer.calls == heldAndLetGoCalls(); });
        }
        EXPECT_TRUE(letGo);
        EXPECT_EQ(pointer.calls, heldAndLetGoCalls());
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
    EXPECT_EQ(pointer.calls, heldCalls());
    endHold();
    ASSERT_TRUE(waitFor([&] { return pointer.calls.size() == 4; }));
    EXPECT_EQ(pointer.calls, heldAndLetGoCalls()) << "shown where it is: it never moved";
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
    ASSERT_TRUE(waitFor([&] { return pointer.calls == heldCalls(); }));
    pointer.buttonDown = false;
    ASSERT_TRUE(waitFor([&] { return pointer.calls == heldAndLetGoCalls(); }));

    // The view let go of it: it is not moved back, and the page's late end changes nothing.
    pointer.at.y -= 30;
    letTheViewRun();
    endHold();
    letTheViewRun();
    EXPECT_EQ(pointer.calls, heldAndLetGoCalls());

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
    EXPECT_EQ(pointer.calls, heldCalls());
}

TEST_P(PointerHoldTest, ShowsThePointerWhenClosedDuringAHold)
{
    startHold();
    ASSERT_TRUE(waitFor([&] { return pointer.calls == heldCalls(); }));
    editor->close();
    closed = true;
    EXPECT_EQ(pointer.calls, heldAndLetGoCalls());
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

// ----- The traces drawn natively (AD-30) -----

// The Windows counterpart of NativeTracesTests.mm: the editor with its trace layer below a
// transparent page.
class NativeTracesTest : public EditorTest
{
protected:
    static void SetUpTestSuite()
    {
        EditorTest::SetUpTestSuite();
        EditorCore::setNativeTraces(true);
    }

    void SetUp() override
    {
        engine = std::make_shared<engine::Engine>();
        engine->prepare(48000.0);
        engine->settings().set(protocol::SettingId::kTimeBase,
                               static_cast<double>(protocol::TimeBase::kFree));
        engine->settings().set(protocol::SettingId::kFreeSpan, 1.0); // Free: always moving.
        feed();
    }

    // A square wave, as a host would deliver it.
    void feed(std::size_t samples = 48000)
    {
        std::vector<float> tone(samples);
        for (std::size_t i = 0; i < tone.size(); ++i) {
            tone[i] = (i / 50) % 2 == 0 ? 0.5F : -0.5F;
        }
        const std::array<const float*, 2> channels{tone.data(), tone.data()};
        engine->captureRing().write(channels.data(), 2, static_cast<int>(tone.size()));
    }

    // Waits with audio coming meanwhile: with none, nothing new is drawn.
    bool pumpPlaying(const std::function<bool()>& condition, std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!condition() && std::chrono::steady_clock::now() < deadline) {
            feed(480);
            pumpUntil([] { return false; }, std::chrono::milliseconds(10));
        }
        return condition();
    }

    void open(DPI_AWARENESS_CONTEXT context = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2,
              bool native = true)
    {
        const ScopedDpiAwareness awareness(context);
        window = makeWindow();
        received.clear();
        editor = makeBareView(received, engine);
        attach(window, *editor);
        layer = traceLayerForTests(*editor->core.webView());
        ASSERT_EQ(layer != nullptr, native);
        ASSERT_TRUE(pumpUntil([&] { return hasSnapshot(*editor->core.webView()); }, kPageTimeout));
    }

    // The page's trace canvas and the layer's picture, each as left, top, width and height in
    // device pixels from the editor's corner: the same when the traces sit on the page's screen.
    // The browser lays the page out in device pixels, to a 64th, and snaps an edge at half a
    // pixel to the later one; the page reads its boxes back in CSS pixels in single precision,
    // which puts such an edge a hundred-thousandth to either side: the 128th added decides it
    // as the browser does.
    [[nodiscard]] std::string pagesScreen()
    {
        return evaluate(*editor->core.webView(),
                        "(() => { const r = document.getElementById('trace')"
                        ".getBoundingClientRect(); const s = (v) => Math.floor(v * "
                        "devicePixelRatio + 0.5 + 1 / 128); const l = s(r.left); const t = "
                        "s(r.top); return [l, t, s(r.right) - l, s(r.bottom) - t].join(' '); })()");
    }
    // What the screen shows across the screen's border, read from its own pixels on each side
    // that is on the display, from six pixels outside the picture to six inside: the editor's
    // background, then the border, then the traces' picture, with no pixel of the background
    // between the border and the picture and nothing but the background outside. "" when so,
    // else each side that differs, a letter a pixel (B: the background, L: the border or a blend
    // of it, P: anything else); `sides` counts the sides read. A window that ignores its
    // monitor's scale is magnified by the compositor, from a corner that need be no whole device
    // pixel: the border may be a pixel off there, so the order is what is checked; and at a size
    // that is no whole number of device pixels the magnification spreads the border over two
    // faint pixels, as it does with the page drawing the traces itself (compared in screenshots
    // at 125 %), so no side is read there.
    [[nodiscard]] std::string seenAtTheBorder(int& sides)
    {
        pumpPlaying([] { return false; }, std::chrono::milliseconds(150)); // Composed.
        const ScopedDpiAwareness physical(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const LayerBox box = layer->boxForTesting();
        HWND container = GetParent(layer->window());
        LOGBRUSH brush{};
        GetObjectW(reinterpret_cast<HBRUSH>(GetClassLongPtrW(container, GCLP_HBRBACKGROUND)),
                   sizeof(brush), &brush);
        const COLORREF background = brush.lbColor;
        const int left = static_cast<int>(std::lround(box.x / box.unitsPerPixel + box.offsetX));
        const int top = static_cast<int>(std::lround(box.y / box.unitsPerPixel + box.offsetY));
        const int right = left + box.pixelsWide;
        const int bottom = top + box.pixelsHigh;
        // What of the editor shows: its container, where the host's window does not cut it.
        RECT shown{};
        GetClientRect(window, &shown);
        RECT held{};
        GetClientRect(container, &held);
        shown.right = std::min(shown.right, held.right);
        shown.bottom = std::min(shown.bottom, held.bottom);
        sides = 0;
        const auto whole = [&](LONG pixels) {
            const double units = pixels * box.unitsPerPixel;
            return std::abs(units - std::round(units)) < 1e-6;
        };
        if (!whole(held.right) || !whole(held.bottom)) {
            return "";
        }
        HDC screen = GetDC(nullptr);
        // A device pixel of the editor as a letter, or a space where it is not on the display.
        const auto at = [&](int x, int y) {
            POINT point{.x = x, .y = y};
            if (x < 0 || y < 0 || x >= shown.right || y >= shown.bottom) {
                return ' ';
            }
            ClientToScreen(container, &point);
            // On a display, and not under its taskbar, which stays above every window.
            MONITORINFO display{};
            display.cbSize = sizeof(display);
            HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
            if (monitor == nullptr || GetMonitorInfoW(monitor, &display) == 0 ||
                PtInRect(&display.rcWork, point) == 0) {
                return ' ';
            }
            const COLORREF pixel = GetPixel(screen, point.x, point.y);
            if (pixel == CLR_INVALID) {
                return ' ';
            }
            const std::array<int, 3> over{GetRValue(pixel) - GetRValue(background),
                                          GetGValue(pixel) - GetGValue(background),
                                          GetBValue(pixel) - GetBValue(background)};
            const auto [least, most] = std::ranges::minmax(over);
            // The border is the lighter grey; a blend of it lies between the two.
            return std::abs(least) <= 3 && std::abs(most) <= 3 ? 'B'
                   : least > 3 && most <= 24                   ? 'L'
                                                               : 'P';
        };
        const auto run = [&](int x, int y, int stepX, int stepY) {
            std::string letters;
            for (int step = -6; step < 6; ++step) {
                letters += at(x + step * stepX, y + step * stepY);
            }
            return letters;
        };
        const int across = (left + right) / 2;
        const int down = (top + bottom) / 2;
        std::string seen;
        for (const auto& [name, letters] :
             {std::pair<const char*, std::string>{"left", run(left, down, 1, 0)},
              {"top", run(across, top, 0, 1)},
              {"right", run(right - 1, down, -1, 0)},
              {"bottom", run(across, bottom - 1, 0, -1)}}) {
            if (letters.find(' ') != std::string::npos) {
                continue;
            }
            ++sides;
            const std::size_t border = letters.find_first_not_of('B');
            const std::size_t picture = letters.find_first_not_of('L', border);
            if (border == 0 || border == std::string::npos || letters[border] != 'L' ||
                picture == std::string::npos || letters.find('B', picture) != std::string::npos) {
                seen += std::string(name) + " " + letters + "; ";
            }
        }
        ReleaseDC(nullptr, screen);
        return seen;
    }
    [[nodiscard]] std::string layersPicture() const
    {
        const LayerBox box = layer->boxForTesting();
        return std::to_string(std::lround(box.x / box.unitsPerPixel + box.offsetX)) + " " +
               std::to_string(std::lround(box.y / box.unitsPerPixel + box.offsetY)) + " " +
               std::to_string(box.pixelsWide) + " " + std::to_string(box.pixelsHigh);
    }
    // The picture drawn at the size the layer was last laid out to.
    [[nodiscard]] bool drawsAtItsSize()
    {
        return pumpPlaying(
            [&] {
                const auto stats = layer->statsForTesting();
                const LayerBox box = layer->boxForTesting();
                return std::cmp_equal(stats.drawnWidth, box.pixelsWide) &&
                       std::cmp_equal(stats.drawnHeight, box.pixelsHigh);
            },
            std::chrono::seconds(3));
    }
    // Through every size the host gives (in CSS pixels; `scale`: the host's units for each),
    // the traces stay on the page's screen and are drawn at its size: the minimum, larger, sizes
    // that are no whole number of device pixels at most scales, narrower than the minimum (the
    // page keeps its layout and is clipped), and back; shorter than the toolbar and status bar,
    // they hide.
    void staysOnThePagesScreen(double scale)
    {
        ASSERT_TRUE(draws()) << state();
        // The host's window follows, as a host's does, so that the editor shows whole where the
        // display has room for it.
        const auto sized = [&](int width, int height) {
            const int wide = static_cast<int>(std::lround(width * scale));
            const int high = static_cast<int>(std::lround(height * scale));
            RECT frame{.left = 0, .top = 0, .right = wide, .bottom = high};
            AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0,
                                     GetDpiForWindow(window));
            SetWindowPos(window, HWND_TOPMOST, 0, 0, frame.right - frame.left,
                         frame.bottom - frame.top, SWP_NOACTIVATE);
            editor->resize(wide, high);
        };
        int sidesRead = 0;
        for (const auto& [width, height] : std::vector<std::array<int, 2>>{
                 {EditorCore::kMinimumWidth, EditorCore::kMinimumHeight},
                 {1500, 900},
                 {1217, 683},
                 {1333, 777},
                 {900, 500},
                 {EditorCore::kDefaultWidth, EditorCore::kDefaultHeight}}) {
            SCOPED_TRACE(std::to_string(width) + " x " + std::to_string(height));
            sized(width, height);
            EXPECT_TRUE(pumpUntil([&] { return layersPicture() == pagesScreen(); },
                                  std::chrono::seconds(3)))
                << "the layer at " << layersPicture() << ", the page's screen at " << pagesScreen()
                << "; " << pagesLayout();
            EXPECT_TRUE(drawsAtItsSize()) << state();
            EXPECT_TRUE(IsWindowVisible(layer->window()) != FALSE);
            int sides = 0;
            EXPECT_EQ(seenAtTheBorder(sides), "") << pagesLayout();
            sidesRead += sides;
        }
        if (sidesRead == 0) {
            std::cout << "the screen's pixels could not be read: the border was not checked\n";
        } else {
            std::cout << "sides of the border read from the screen: " << sidesRead << "\n";
        }
        sized(EditorCore::kDefaultWidth, protocol::kToolbarHeight);
        EXPECT_TRUE(IsWindowVisible(layer->window()) == FALSE);
    }
    // The page's own numbers, for a failure's message: its viewport, scale, the screen's border
    // and the boxes around the screen.
    [[nodiscard]] std::string pagesLayout()
    {
        return evaluate(*editor->core.webView(),
                        "(() => { const q = (s) => { const r = document.querySelector(s)"
                        ".getBoundingClientRect(); return s + ' ' + [r.left, r.top, r.right, "
                        "r.bottom].join(' '); }; const c = getComputedStyle(document"
                        ".getElementById('screen')); return [innerWidth, innerHeight, "
                        "devicePixelRatio, c.borderTopWidth, q('#screen'), q('#trace'), "
                        "q('footer')].join(' | '); })()");
    }
    [[nodiscard]] bool saysToReopen()
    {
        return evaluate(*editor->core.webView(),
                        "String(!document.getElementById('message').hidden && "
                        "document.getElementById('message-text').textContent.includes("
                        "'reopen'))") == "true";
    }

    void close()
    {
        if (editor) {
            editor->close();
            editor = nullptr;
        }
        layer = nullptr;
        if (window != nullptr) {
            DestroyWindow(window);
            window = nullptr;
        }
    }

    void TearDown() override { close(); }

    [[nodiscard]] std::uint64_t drawn() const { return layer->statsForTesting().submitted; }
    // Pictures drawn since `before`: the layer is shown and called at each refresh.
    [[nodiscard]] bool draws(std::uint64_t more = 5,
                             std::chrono::milliseconds within = std::chrono::seconds(5))
    {
        const std::uint64_t before = drawn();
        return pumpPlaying([&] { return drawn() >= before + more; }, within);
    }
    // What the layer has done, for a failure's message.
    [[nodiscard]] std::string state() const
    {
        const auto stats = layer->statsForTesting();
        return "refreshes " + std::to_string(stats.callbacks) + ", pictures " +
               std::to_string(stats.submitted) + ", none free " +
               std::to_string(stats.refusedDrawables) + ", called " +
               std::to_string(static_cast<int>(stats.linkRunning)) + ", lost " +
               std::to_string(static_cast<int>(layer->lost())) + ", window shown " +
               std::to_string(static_cast<int>(IsWindowVisible(layer->window()) != FALSE)) +
               ", box " + std::to_string(layer->boxForTesting().pixelsWide) + "x" +
               std::to_string(layer->boxForTesting().pixelsHigh);
    }
    [[nodiscard]] int frameCount()
    {
        return std::stoi(
            "0" + evaluate(*editor->core.webView(), "String(window.orizonDebug?.frameCount ?? 0)"));
    }

    std::shared_ptr<engine::Engine> engine;
    HWND window = nullptr;
    std::vector<std::string> received;
    std::unique_ptr<BareView> editor;
    TraceLayerWin* layer = nullptr;
};

// The editor draws the traces in a window of its own below a transparent page, at the page's
// screen, and the page knows it: it draws no traces itself.
TEST_F(NativeTracesTest, DrawsTheTracesBelowATransparentPage)
{
    open();
    WebView& view = *editor->core.webView();
    EXPECT_EQ(evaluate(view, "String(document.documentElement.classList.contains("
                             "'native-traces'))"),
              "true");
    EXPECT_EQ(evaluate(view, "String(window.orizonDebug.snapshot.nativeTraces)"), "true");
    ASSERT_TRUE(draws()) << state();
    EXPECT_TRUE(IsWindowVisible(layer->window()) != FALSE);
    EXPECT_FALSE(layer->lost());
    // Below everything else in the editor's container, and taking no input: the page above has
    // every click.
    HWND container = GetParent(layer->window());
    EXPECT_EQ(GetWindow(GetWindow(container, GW_CHILD), GW_HWNDLAST), layer->window());
    EXPECT_TRUE(IsWindowEnabled(layer->window()) == FALSE);
    // On the page's screen, in device pixels, and drawn at its size.
    EXPECT_EQ(layersPicture(), pagesScreen());
    EXPECT_TRUE(drawsAtItsSize()) << state();
}

// What reaches the screen: with the diagnostic switch on, the native picture's barcode strip is
// read from the screen's own pixels, where the page says its screen is. A page that stayed opaque
// over the layer, or a picture put at the wrong place or scale, shows none there.
TEST_F(NativeTracesTest, ShowsTheNativePictureOnTheScreenUnderEitherKindOfHostWindow)
{
    for (const DPI_AWARENESS_CONTEXT context :
         {DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, DPI_AWARENESS_CONTEXT_UNAWARE}) {
        SCOPED_TRACE(context == DPI_AWARENESS_CONTEXT_UNAWARE ? "a DPI-unaware host window"
                                                              : "a per-monitor-aware host window");
        ASSERT_EQ(_putenv_s("SINELESS_FRAME_BARCODE", "1"), 0);
        open(context);
        ASSERT_EQ(_putenv_s("SINELESS_FRAME_BARCODE", ""), 0);
        SetWindowPos(window, HWND_TOPMOST, 40, 40, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
        ASSERT_TRUE(draws(30)) << state();
        // Where the strip is on the screen, in physical pixels: the layer's picture starts at the
        // layer window's corner plus the picture's offset inside it.
        const ScopedDpiAwareness physical(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const LayerBox box = layer->boxForTesting();
        RECT placed{};
        GetWindowRect(layer->window(), &placed);
        const BarcodeStrip strip = barcodeStrip(box.pixelsWide, box.pixelsHigh, box.pixelRatio);
        const double left = static_cast<double>(placed.left) + box.offsetX + strip.left;
        const double top = static_cast<double>(placed.top) + box.offsetY + strip.top;
        // The number on the strip now is one of the pictures the layer drew around now.
        bool found = false;
        std::string seen;
        for (int attempt = 0; attempt < 20 && !found; ++attempt) {
            const std::uint64_t before = layer->statsForTesting().barcode.value_or({}).picture;
            HDC screen = GetDC(nullptr);
            std::array<bool, kBarcodeRowCells> cells{};
            seen.clear();
            for (std::size_t index = 0; index < kBarcodeRowCells; ++index) {
                const COLORREF pixel =
                    GetPixel(screen,
                             static_cast<int>(std::lround(
                                 left + (static_cast<double>(index) + 0.5) * strip.cell)),
                             static_cast<int>(std::lround(top + 0.5 * strip.cell)));
                if (pixel == CLR_INVALID) {
                    ReleaseDC(nullptr, screen);
                    close();
                    GTEST_SKIP() << "the screen's pixels cannot be read here";
                }
                cells[index] = GetRValue(pixel) > 127;
                seen += cells[index] ? '1' : '0';
            }
            ReleaseDC(nullptr, screen);
            pumpUntil([] { return false; }, std::chrono::milliseconds(20));
            const std::uint64_t after = layer->statsForTesting().barcode.value_or({}).picture;
            for (std::uint64_t picture = before > 4 ? before - 4 : 0;
                 picture <= after + 1 && !found; ++picture) {
                found = cells == barcodeRow(picture);
            }
        }
        EXPECT_TRUE(found) << "the strip read from the screen is no picture's number: " << seen;
        close();
    }
}

// Around the screen, where the page is transparent too, the editor shows the page's colour.
TEST_F(NativeTracesTest, ShowsThePageColourAroundTheTraces)
{
    open();
    WebView& view = *editor->core.webView();
    // What the editor's own window paints wherever the page above it is transparent.
    HWND container = GetParent(layer->window());
    LOGBRUSH brush{};
    ASSERT_NE(GetObjectW(reinterpret_cast<HBRUSH>(GetClassLongPtrW(container, GCLP_HBRBACKGROUND)),
                         sizeof(brush), &brush),
              0);
    const std::string expected = "rgb(" + std::to_string(GetRValue(brush.lbColor)) + ", " +
                                 std::to_string(GetGValue(brush.lbColor)) + ", " +
                                 std::to_string(GetBValue(brush.lbColor)) + ")";
    EXPECT_EQ(evaluate(view, "(() => { const e = document.createElement('div'); "
                             "e.style.backgroundColor = 'var(--sl-case)'; "
                             "document.body.append(e); "
                             "const c = getComputedStyle(e).backgroundColor; e.remove(); "
                             "return c; })()"),
              expected);
    EXPECT_EQ(evaluate(view, "getComputedStyle(document.body).backgroundColor"),
              "rgba(0, 0, 0, 0)");
}

// Through every size the host gives, the traces stay on the page's screen and are drawn at its
// size: the minimum, larger, narrower than the minimum (the page keeps its layout and is clipped),
// and back; shorter than the toolbar and status bar, they hide. On a display at any scale: the
// editor is told each in turn, so the page and the layer round the screen's edges to the same
// device pixels at all of them.
class ScaledNativeTracesTest : public NativeTracesTest, public ::testing::WithParamInterface<int>
{
protected:
    void SetUp() override
    {
        NativeTracesTest::SetUp();
        const double scale = GetParam() / 100.0;
        EditorCore::setDisplayScaleForTests([scale](void*) { return scale; });
    }

    void TearDown() override
    {
        NativeTracesTest::TearDown();
        EditorCore::setDisplayScaleForTests({});
    }
};

TEST_P(ScaledNativeTracesTest, StaysOnThePagesScreenThroughEverySize)
{
    open();
    const double scale = GetParam() / 100.0;
    ASSERT_EQ(evaluate(*editor->core.webView(), "String(devicePixelRatio)"),
              evaluate(*editor->core.webView(), "String(" + std::to_string(scale) + ")"));
    staysOnThePagesScreen(scale);
}

INSTANTIATE_TEST_SUITE_P(Scales, ScaledNativeTracesTest,
                         ::testing::Values(100, 125, 150, 175, 200, 250),
                         [](const ::testing::TestParamInfo<int>& info) {
                             return "At" + std::to_string(info.param) + "Percent";
                         });

// The same in a host window that ignores its monitor's scale (Live with Auto-Scale on), at the
// scale the display has: its sizes are in CSS pixels, which the compositor magnifies.
TEST_F(NativeTracesTest, StaysOnThePagesScreenInAHostWindowThatIgnoresItsScale)
{
    open(DPI_AWARENESS_CONTEXT_UNAWARE);
    const ScopedDpiAwareness awareness(DPI_AWARENESS_CONTEXT_UNAWARE);
    staysOnThePagesScreen(1.0);
}

// Drawn natively, the analyzer places its frames and sweeps by the display clock, which steps by
// whole refreshes (AD-30): by the host's time instead, the traces would move unevenly.
TEST_F(NativeTracesTest, PlacesTheFramesByTheDisplayClock)
{
    open();
    ASSERT_TRUE(draws()) << state();
    const engine::FramePacing* clock = editor->core.displayClock();
    ASSERT_NE(clock, nullptr);
    const auto before = clock->clockReads();
    const std::uint64_t pictures = drawn();
    EXPECT_TRUE(pumpPlaying([&] { return drawn() > pictures + 3 && clock->clockReads() > before; },
                            std::chrono::seconds(5)))
        << state();
}

// The diagnostic switch is the host's environment, read as the editor opens: set, the page is told
// and the layer numbers every picture; unset, neither.
TEST_F(NativeTracesTest, NumbersItsPicturesOnlyWhenTheHostSetsTheSwitch)
{
    ASSERT_EQ(_putenv_s("SINELESS_FRAME_BARCODE", "1"), 0);
    open();
    ASSERT_EQ(_putenv_s("SINELESS_FRAME_BARCODE", ""), 0);
    ASSERT_TRUE(draws()) << state();
    EXPECT_EQ(evaluate(*editor->core.webView(), "String(window.orizonDebug.snapshot.frameBarcode)"),
              "true");
    EXPECT_TRUE(layer->statsForTesting().barcode);
    close();

    open();
    ASSERT_TRUE(draws()) << state();
    EXPECT_EQ(evaluate(*editor->core.webView(), "String(window.orizonDebug.snapshot.frameBarcode)"),
              "undefined");
    EXPECT_FALSE(layer->statsForTesting().barcode);
}

// The page draws none of the frames: it is handed a copy as its readouts need one, not one for
// every frame the layer draws.
TEST_F(NativeTracesTest, GivesThePageFewerCopiesThanTheFramesDrawn)
{
    open();
    ASSERT_TRUE(draws()) << state();
    const std::uint64_t drawnBefore = drawn();
    const int copiesBefore = frameCount();
    ASSERT_TRUE(draws(60, std::chrono::seconds(10))) << state();
    const std::uint64_t pictures = drawn() - drawnBefore;
    const int copies = frameCount() - copiesBefore;
    EXPECT_LT(static_cast<std::uint64_t>(copies) * 2, pictures)
        << copies << " copies of " << pictures << " frames drawn";
    EXPECT_GE(copies, 2) << "the page's readouts stay live";
}

// While the page reloads after its process ended, the traces hide; the reloaded page's trace view
// shows them again.
TEST_F(NativeTracesTest, HidesTheTracesWhileThePageReloads)
{
    open();
    ASSERT_TRUE(draws()) << state();
    ASSERT_TRUE(terminateProcessForTests(*editor->core.webView(), false));
    EXPECT_TRUE(pumpUntil([&] { return IsWindowVisible(layer->window()) == FALSE; },
                          std::chrono::seconds(5)));
    EXPECT_TRUE(pumpUntil(
        [&] {
            return hasSnapshot(*editor->core.webView()) &&
                   IsWindowVisible(layer->window()) != FALSE;
        },
        kPageTimeout));
    EXPECT_TRUE(draws()) << state();
}

// Hosts hide the editor's window when it is closed, and minimising the host hides it too: the
// layer then stops waking at each refresh and drawing for an editor nobody sees, and starts again
// once it is shown.
TEST_F(NativeTracesTest, StopsDrawingWhileTheHostWindowIsHiddenOrMinimised)
{
    open();
    ASSERT_TRUE(draws()) << state();
    for (const int hide : {SW_HIDE, SW_SHOWMINNOACTIVE}) {
        SCOPED_TRACE(hide == SW_HIDE ? "hidden" : "minimised");
        ShowWindow(window, hide);
        EXPECT_TRUE(pumpPlaying([&] { return !layer->statsForTesting().linkRunning; },
                                std::chrono::seconds(3)))
            << state();
        const std::uint64_t whileHidden = drawn();
        pumpPlaying([] { return false; }, std::chrono::milliseconds(500));
        // One picture may have been under way as it stopped.
        EXPECT_LE(drawn() - whileHidden, 1U) << "no pictures while hidden: " << state();

        ShowWindow(window, SW_SHOWNOACTIVATE);
        EXPECT_TRUE(draws()) << "drawing again once shown: " << state();
    }
}

// A page that keeps dying is not reloaded again: the editor's notice says so, and the last traces
// drawn do not stay behind it.
TEST_F(NativeTracesTest, HidesTheTracesBehindTheNoticeThatThePageKeepsFailing)
{
    open();
    WebView& view = *editor->core.webView();
    const auto hellos = [&] {
        return std::ranges::count_if(received, [](const std::string& message) {
            return message.find(R"("type":"hello")") != std::string::npos;
        });
    };
    for (std::ptrdiff_t reload = 0; reload < 3; ++reload) {
        ASSERT_TRUE(pumpPlaying(
            [&] {
                return hellos() == reload + 1 && hasSnapshot(view) &&
                       IsWindowVisible(layer->window()) != FALSE;
            },
            kPageTimeout))
            << "reload " << reload;
        ASSERT_TRUE(terminateProcessForTests(view, false));
    }
    ASSERT_TRUE(pumpPlaying(
        [&] {
            return hellos() == 4 && hasSnapshot(view) && IsWindowVisible(layer->window()) != FALSE;
        },
        kPageTimeout));
    HWND container = GetParent(layer->window());
    ASSERT_TRUE(terminateProcessForTests(view, false));
    ASSERT_TRUE(pumpUntil(
        [&] {
            std::array<wchar_t, 512> buffer{};
            const std::wstring text(
                buffer.data(), static_cast<std::size_t>(GetWindowTextW(
                                   container, buffer.data(), static_cast<int>(buffer.size()))));
            return text.find(L"keeps failing") != std::wstring::npos;
        },
        std::chrono::seconds(10)))
        << "the notice is shown";
    EXPECT_TRUE(IsWindowVisible(layer->window()) == FALSE);
    // Nor do they come back when the host hides and shows the editor's window.
    for (const int hide : {SW_HIDE, SW_SHOWMINNOACTIVE}) {
        SCOPED_TRACE(hide == SW_HIDE ? "hidden" : "minimised");
        ASSERT_TRUE(hideAndShow(window, view, hide));
        EXPECT_TRUE(IsWindowVisible(layer->window()) == FALSE);
        EXPECT_FALSE(pageVisibleForTests(view));
    }
}

// Once native drawing stops for good (its graphics device gone and not made again), the page says
// what to do, and its own fetch makes the frames again, so its readouts stay live.
TEST_F(NativeTracesTest, SaysWhatToDoWhenNativeDrawingStops)
{
    open();
    ASSERT_TRUE(draws()) << state();
    layer->failDeviceCreationForTesting(true);
    layer->removeDeviceForTesting();
    ASSERT_TRUE(
        pumpPlaying([&] { return saysToReopen(); },
                    std::chrono::milliseconds(
                        std::lround(TraceLayerWin::kFailureSecondsBeforeLost * 1000.0) + 5000)))
        << state();
    const int before = frameCount();
    EXPECT_TRUE(pumpPlaying([&] { return frameCount() > before + 3; }, std::chrono::seconds(5)))
        << "the page's own frames";
}

// Turned off (the showcase), the page draws the traces itself.
TEST_F(NativeTracesTest, LeavesTheTracesToThePageWhenTurnedOff)
{
    EditorCore::setNativeTraces(false);
    open(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, false);
    EditorCore::setNativeTraces(true);
    WebView& view = *editor->core.webView();
    EXPECT_EQ(evaluate(view, "String(document.documentElement.classList.contains("
                             "'native-traces'))"),
              "false");
    EXPECT_EQ(evaluate(view, "String(window.orizonDebug.snapshot.nativeTraces)"), "undefined");
}

// A layer that cannot start says so through the page: what to do, with the page's own frames
// keeping its readouts live.
TEST_F(NativeTracesTest, SaysWhatToDoWhenNativeDrawingCannotStart)
{
    TraceLayerWin::failStartForTesting(true);
    open();
    TraceLayerWin::failStartForTesting(false);
    EXPECT_TRUE(layer->lost());
    EXPECT_TRUE(pumpUntil([&] { return saysToReopen(); }, std::chrono::seconds(10)))
        << "no message to reopen";
    const int before = frameCount();
    EXPECT_TRUE(pumpPlaying([&] { return frameCount() > before + 3; }, std::chrono::seconds(5)))
        << "the page's own frames";
}

// A graphics device removed while the editor is open (a driver update, a reset) is made again:
// the traces go on and nothing is reported.
TEST_F(NativeTracesTest, GoesOnAfterItsGraphicsDeviceIsRemoved)
{
    open();
    ASSERT_TRUE(draws()) << state();
    layer->removeDeviceForTesting();
    EXPECT_TRUE(draws(30)) << state();
    EXPECT_FALSE(layer->lost());
    EXPECT_EQ(
        evaluate(*editor->core.webView(), "String(document.getElementById('message').hidden)"),
        "true");
}

// Opened and closed again and again, as a user does while working: each time the traces are drawn
// natively, and nothing is left behind. A layer that left its threads, its events or its graphics
// device would add handles at every close, and the host's memory would grow with them. Drawn on
// the software device: a hardware driver may keep handles of its own (TraceLayerTestsWin.cpp).
TEST_F(NativeTracesTest, OpensAndClosesLeavingNothingBehind)
{
    constexpr int kCycles = 24;
    DWORD handlesAtStart = 0;
    TraceLayerWin::useSoftwareDevicesForTesting(true);
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        if (cycle == 2) { // After WebView2's and the graphics driver's one-time setup.
            GetProcessHandleCount(GetCurrentProcess(), &handlesAtStart);
        }
        open();
        ASSERT_TRUE(draws()) << "cycle " << cycle << ": " << state();
        close();
        pumpUntil([] { return false; }, std::chrono::milliseconds(50));
    }
    TraceLayerWin::useSoftwareDevicesForTesting(false);
    pumpUntil([] { return false; }, std::chrono::seconds(1)); // WebView2 winds down.
    DWORD handlesAtEnd = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesAtEnd);
    std::cout << "process handles with native traces " << handlesAtStart << " -> " << handlesAtEnd
              << "\n";
    // As LeavesNoHandlesBehindWhenClosedAfterLoading judges it: half a handle a cycle is above
    // the count's own noise and below the several a layer left behind would add.
    EXPECT_LE(static_cast<int>(handlesAtEnd) - static_cast<int>(handlesAtStart), (kCycles - 2) / 2)
        << "handles left behind by " << kCycles - 2 << " open/close cycles";
}

} // namespace
} // namespace orizon::editor
