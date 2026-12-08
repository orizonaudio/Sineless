#include "EmbeddedAssets.h"
#include "PageRules.h"
#include "editor/OpenLink.h"
#include "editor/PointerHold.h"
#include "editor/WebView.h"

// windows.h first: the other Windows headers depend on it. Not the lean variant: WebView2.h needs
// its COM declarations.
// clang-format off
#define NOMINMAX
#include <windows.h>
// clang-format on
#include "TraceLayerWin.h"
#include "WebViewWinTesting.h"
#include "WinModule.h"

#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <deque>
#include <functional>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <string>
#include <utility>
#include <vector>
#include <wrl.h>

// The Windows counterpart of WebViewMac.mm, on WebView2. The page loads from orizon://ui, a
// custom scheme answered from the UI embedded in the binary, and fetches each display frame from
// orizon://ui/frame, a request held until a frame is ready. WebView2 starts asynchronously: until
// it is ready, messages for the page wait in a queue.
//
// WebView2 sits in a child window of ours inside the host's window. It paints the page's
// background colour from the start, and tells WebView2 when the editor is hidden, which
// WebView2 cannot see by itself (the page would keep drawing). The page is told the display
// scale instead of following the monitor's, so that it always lays out in the editor's CSS size.

namespace orizon::editor {
namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

// The page stays on the embedded UI: navigations elsewhere (a link, a file dropped on the
// editor) are cancelled, and messages from anywhere else are ignored.
constexpr std::wstring_view kUiOrigin = L"orizon://ui/";
// The key script's reports share the page's channel; control messages are JSON objects.
constexpr std::wstring_view kFocusPrefix = L"orizonFocus:";
constexpr std::wstring_view kKeyPrefix = L"orizonKey:";
constexpr std::wstring_view kHoldPrefix = L"orizonHold:";

// The editor's pointer hold for the page (ui/src/components/pointer-hold.ts): the page asks for it
// when a value is pressed and when the drag ends; the travel comes back through onTravel.
constexpr const wchar_t* kPointerHoldScript = LR"JS(
(() => {
  const post = (what) => window.chrome.webview.postMessage("orizonHold:" + what);
  window.orizonPointerHold = { start: () => post("start"), end: () => post("end"),
                               onTravel: undefined };
})();
)JS";

// The page's background, shown until the page draws.
constexpr COREWEBVIEW2_COLOR kBackground{
    .A = 255, .R = kPanelColour.red, .G = kPanelColour.green, .B = kPanelColour.blue};
constexpr const wchar_t* kContainerClass = L"OrizonSinelessWebViewHost";
constexpr UINT_PTR kVisibilityTimer = 1;
constexpr UINT kVisibilityInterval = 250; // ms
// While a value is dragged: reads the pointer and moves it back, as often as Windows allows.
constexpr UINT_PTR kHoldTimer = 2;

void paintFailure(HWND window);

// Hosts open DPI-unaware plugin windows to have Windows stretch them (Live's Auto-Scale, for
// example). WebView2 cannot put its window under an unaware one at most display scales
// (ERROR_INVALID_STATE: Windows forbids parenting across DPI awareness), so there it uses
// Window-to-Visual hosting, drawing into a visual of the window instead: it works at every
// scale, takes input as usual, and draws sharp. WebView2 reads the mode from an environment
// variable while it creates the environment; the variable is set for that call only, since
// the host may run other WebView2s. Unaware windows have a profile, and so a browser process,
// of their own, so the two modes never share one.
constexpr const wchar_t* kHostingModeVariable = L"COREWEBVIEW2_FORCED_HOSTING_MODE";
constexpr const wchar_t* kWindowToVisual = L"COREWEBVIEW2_HOSTING_MODE_WINDOW_TO_VISUAL";

bool isDpiUnaware(HWND window)
{
    return GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(window)) ==
           DPI_AWARENESS_UNAWARE;
}

// Sets one of this process's environment variables until the end of the scope.
class ScopedEnvironmentVariable
{
public:
    ScopedEnvironmentVariable(const wchar_t* variableName, const wchar_t* value)
        : name(variableName)
    {
        const DWORD length = GetEnvironmentVariableW(name, nullptr, 0);
        if (length > 0) {
            previous.resize(length);
            GetEnvironmentVariableW(name, previous.data(), length);
            previous.resize(length - 1); // Without the terminator.
            hadValue = true;
        }
        SetEnvironmentVariableW(name, value);
    }
    ~ScopedEnvironmentVariable()
    {
        SetEnvironmentVariableW(name, hadValue ? previous.c_str() : nullptr);
    }
    ScopedEnvironmentVariable(const ScopedEnvironmentVariable&) = delete;
    ScopedEnvironmentVariable& operator=(const ScopedEnvironmentVariable&) = delete;

private:
    const wchar_t* name;
    std::wstring previous;
    bool hadValue = false;
};

// Runs the enclosed calls in `window`'s DPI awareness, so that the windows they create match
// it: a host can open a DPI-unaware plugin window (stretched by Windows) from an aware thread.
class DpiContext
{
public:
    explicit DpiContext(HWND window)
        : previous(SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(window)))
    {}
    ~DpiContext()
    {
        if (previous != nullptr) {
            SetThreadDpiAwarenessContext(previous);
        }
    }
    DpiContext(const DpiContext&) = delete;
    DpiContext& operator=(const DpiContext&) = delete;

private:
    DPI_AWARENESS_CONTEXT previous;
};

std::wstring widen(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string narrow(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), size,
                        nullptr, nullptr);
    return utf8;
}

// Keystrokes go to the host unless the user is typing into the page. WebView2 runs in another
// process, so the host never sees the page's keys: shortcuts arrive as AcceleratorKeyPressed
// and are forwarded from there; other keys reach only the page, which reports them
// ("orizonKey:" + d(own) or u(p), r if repeated, ":" + virtual key) instead of handling them.
const std::wstring& keyScript()
{
    static const std::wstring kScript = widen("(() => {" + std::string(kIsEditableScript) + R"JS(
  const report = () => window.chrome.webview.postMessage(
      "orizonFocus:" + (isEditable(document.activeElement) ? "1" : "0"));
  document.addEventListener("focusin", report, true);
  document.addEventListener("focusout", () => setTimeout(report, 0), true);
  const forward = (event) => {
    if (isEditable(document.activeElement)) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    window.chrome.webview.postMessage("orizonKey:" + (event.type === "keydown" ? "d" : "u") +
        (event.repeat ? "r" : "") + ":" + event.keyCode);
  };
  window.addEventListener("keydown", forward, true);
  window.addEventListener("keyup", forward, true);
})();
)JS");
    return kScript;
}

// Runs the enclosed calls as a per-monitor-aware thread, where sizes and the pointer's position
// are in the screen's own pixels. A host calls the editor in whatever awareness the window being
// served has: under a DPI-unaware one (Live's Auto-Scale) the thread is given, and takes, the
// pointer's position in 96-dpi units, also from GetPhysicalCursorPos and SetPhysicalCursorPos.
// JUCE and VSTGUI also give the thread one awareness around these calls, their own window's.
class ScreenPixels
{
public:
    ScreenPixels()
        : previous(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
    {}
    ~ScreenPixels()
    {
        if (previous != nullptr) {
            SetThreadDpiAwarenessContext(previous);
        }
    }
    ScreenPixels(const ScreenPixels&) = delete;
    ScreenPixels& operator=(const ScreenPixels&) = delete;

private:
    DPI_AWARENESS_CONTEXT previous;
};

// The real pointer, in physical pixels of the screen, y down. WebView2 gives the editor's process
// no mouse events and Windows has no call that dissociates the pointer from the mouse, so a hold
// reads positions and moves the pointer back (the view's timer does), as iPlug2 does on Windows.
// Shown and hidden from the host's UI thread: its show count is the one that counts over the
// editor, since WebView2's input window is a child of ours or, under a DPI-unaware parent, ours.
class PointerControlWin final : public PointerControl
{
public:
    ScreenPoint position() override
    {
        const ScreenPixels pixels;
        POINT point{};
        GetCursorPos(&point);
        return {.x = static_cast<double>(point.x), .y = static_cast<double>(point.y)};
    }
    // GetAsyncKeyState reads the physical buttons, whichever is the primary one.
    bool primaryButtonDown() override
    {
        const auto held = [](int button) { return (GetAsyncKeyState(button) & 0x8000) != 0; };
        return primaryButtonHeld(GetSystemMetrics(SM_SWAPBUTTON) != 0, held(VK_LBUTTON),
                                 held(VK_RBUTTON));
    }
    double now() override
    {
        LARGE_INTEGER count{};
        LARGE_INTEGER frequency{};
        QueryPerformanceCounter(&count);
        QueryPerformanceFrequency(&frequency);
        return static_cast<double>(count.QuadPart) / static_cast<double>(frequency.QuadPart);
    }
    void hide() override { ShowCursor(FALSE); }
    void show() override { ShowCursor(TRUE); }
    // Nothing to call: the view's timer keeps the pointer in place during a hold.
    void freeze() override {}
    void unfreeze() override {}
    void warp(ScreenPoint point) override
    {
        const ScreenPixels pixels;
        SetCursorPos(static_cast<int>(std::lround(point.x)),
                     static_cast<int>(std::lround(point.y)));
    }
};

// A pointer in the page's CSS pixels, the unit a hold reports travel in, over one in physical
// pixels: the real one, or the tests'.
class ScaledPointer final : public PointerControl
{
public:
    void wrap(PointerControl& physical) { pointer = &physical; }
    // Physical pixels per CSS pixel.
    void setScale(double pixelsPerCssPixel) { scale = pixelsPerCssPixel; }

    ScreenPoint position() override
    {
        const ScreenPoint at = pointer->position();
        return {.x = at.x / scale, .y = at.y / scale};
    }
    bool primaryButtonDown() override { return pointer->primaryButtonDown(); }
    double now() override { return pointer->now(); }
    void hide() override { pointer->hide(); }
    void show() override { pointer->show(); }
    void freeze() override { pointer->freeze(); }
    void unfreeze() override { pointer->unfreeze(); }
    void warp(ScreenPoint point) override
    {
        pointer->warp({.x = std::round(point.x * scale), .y = std::round(point.y * scale)});
    }

private:
    PointerControl* pointer = nullptr;
    double scale = 1.0;
};

// For tests: the pointer, the Shift key and the scale that views created from now on hold with.
struct PointerForTests
{
    PointerControl* physical = nullptr;
    std::function<bool()> shiftDown;
    double scale = 0;
};

PointerForTests& pointerForTests()
{
    static PointerForTests pointer;
    return pointer;
}

// For tests: the address views load instead of the editor's page (empty: the page), and whether
// they register the editor's scheme (WebView2 Runtimes before 110 cannot).
std::string& startUrlForTests()
{
    static std::string url;
    return url;
}

bool& schemeRegistrationForTests()
{
    static bool registered = true;
    return registered;
}

// WebView2 keeps its profile in a user-data folder. The default sits next to the host's
// executable, which may not be writable, so it is set explicitly:
// %LOCALAPPDATA%\Orizon Audio\Sineless\WebView2-<kProfileVersion>.
// Processes share a profile's browser process, and WebView2 refuses (ERROR_INVALID_STATE) one
// whose environment options differ: two hosts running Sineless versions with different options
// would clash. kProfileVersion changes with the options, so that each such version has its own.
// WebView2 refuses (ERROR_INVALID_STATE) to add a view to a browser process whose views have
// another DPI awareness, and editors share a browser process through their profile folder:
// DPI-unaware host windows (Live's Auto-Scale, for example) get a folder of their own.
std::wstring& browserFolderForTests()
{
    static std::wstring folder;
    return folder;
}

// Increase whenever the environment options (scheme registration, arguments) change.
constexpr int kProfileVersion = 1;

// Where the profiles are kept for tests; empty: the user's local application data.
std::wstring& profilesFolderForTests()
{
    static std::wstring folder;
    return folder;
}

std::wstring profilesFolder()
{
    if (!profilesFolderForTests().empty()) {
        return profilesFolderForTests();
    }
    PWSTR localAppData = nullptr;
    std::wstring folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
        folder = std::wstring(localAppData) + L"\\Orizon Audio\\Sineless";
    }
    CoTaskMemFree(localAppData);
    return folder;
}

std::wstring userDataFolder(HWND parent)
{
    std::wstring folder = profilesFolder();
    if (folder.empty()) {
        return folder;
    }
    folder += L"\\WebView2-" + std::to_wstring(kProfileVersion);
    switch (GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(parent))) {
    case DPI_AWARENESS_UNAWARE:
        folder += L"-Unaware";
        break;
    case DPI_AWARENESS_SYSTEM_AWARE:
        folder += L"-SystemAware";
        break;
    default:
        break;
    }
    return folder;
}

class WebViewWin final : public WebView
{
public:
    WebViewWin(HWND parentWindow, int initialWidth, int initialHeight, MessageHandler messages,
               FrameRequestHandler frameRequests);
    ~WebViewWin() override;
    WebViewWin(const WebViewWin&) = delete;
    WebViewWin& operator=(const WebViewWin&) = delete;

    void setSize(int width, int height) override;
    void setScale(double scale) override;
    void postMessage(std::string_view message) override;
    void sendFrame(std::span<const std::byte> frame) override;
    bool drawTracesNatively(const NativeTraces& traces) override;
    void stopNativeTraces() override
    {
        traceLayer.reset();
        paintUnderThePage(false);
    }
    void setTraceView(const TraceView& view) override
    {
        if (traceLayer) {
            traceLayer->setTraceView(view);
        }
    }
    [[nodiscard]] void* nativeView() const override { return parent; }
    void evaluate(std::string_view script, std::function<void(std::string)> done) override;
    bool terminateProcessForTests(bool browser);
    void receivePageMessageForTests(std::string_view message);
    // Physical pixels per CSS pixel of the page, as a hold measures the pointer's travel.
    [[nodiscard]] double pointerScale() const;
    [[nodiscard]] TraceLayerWin* traceLayerForTests() const { return traceLayer.get(); }
    [[nodiscard]] bool heldFrameForTests() const { return hasHeldFrame; }
    [[nodiscard]] bool onScreenForTests() const { return isShown; }
    [[nodiscard]] bool pageVisibleForTests() const
    {
        BOOL visible = FALSE;
        return controller && SUCCEEDED(controller->get_IsVisible(&visible)) && visible != FALSE;
    }
    [[nodiscard]] ICoreWebView2* coreForTests() const { return core.Get(); }

private:
    // Lets WebView2's completion handlers, which may run after this object is gone, find it.
    struct Link
    {
        WebViewWin* owner = nullptr;
    };

    static LRESULT CALLBACK containerProcedure(HWND handle, UINT message, WPARAM wParam,
                                               LPARAM lParam);
    void updateVisibility();
    void startPointerHold();
    void holdTick();
    void endPointerHold();
    void reportTravel(double travel, bool fine, const std::function<void()>& done);
    // Shows why WebView2 could not start, painted by the container instead of the page.
    void showFailure(HRESULT result);
    void showMessage(const wchar_t* text);
    // A crashed renderer is reloaded; when the browser process exits, every view of it is closed,
    // and the editor has to be reopened.
    void processFailed(ICoreWebView2ProcessFailedEventArgs* args);
    // Loads the page afresh; a load that fails before any has succeeded shows a notice instead.
    void loadPage();
    void navigationCompleted(ICoreWebView2NavigationCompletedEventArgs* args);
    void pageLoaded();
    void environmentCreated(ICoreWebView2Environment* created);
    void controllerCreated(ICoreWebView2Controller* created);
    void resourceRequested(ICoreWebView2WebResourceRequestedEventArgs* args);
    void messageReceived(ICoreWebView2WebMessageReceivedEventArgs* args);
    void acceleratorKeyPressed(ICoreWebView2AcceleratorKeyPressedEventArgs* args);
    void forwardPageKey(std::wstring_view report);
    void requestFrame(ComPtr<ICoreWebView2WebResourceRequestedEventArgs> args);
    void answer(ICoreWebView2WebResourceRequestedEventArgs* args, const void* data,
                std::size_t size, const wchar_t* contentType, int status = 200);
    void answerFrame(const std::vector<std::byte>& frame);

    // The page's colour behind it, or nothing where the traces are drawn natively under it.
    [[nodiscard]] COREWEBVIEW2_COLOR background() const
    {
        return traceLayer ? COREWEBVIEW2_COLOR{.A = 0, .R = 0, .G = 0, .B = 0} : kBackground;
    }
    void setPageUp(bool up);
    void paintUnderThePage(bool under);

    HWND parent = nullptr;
    HWND container = nullptr;
    // The traces drawn natively below the page (AD-30), and whether this page has spoken yet.
    std::unique_ptr<TraceLayerWin> traceLayer;
    bool pageUp = false;
    int width = 0;
    int height = 0;
    double scale = 1.0;
    bool isShown = true;
    bool loaded = false;      // The page has loaded since it was last (re)started.
    bool noticeShown = false; // WebView2 stays hidden under it.
    MessageHandler onMessage;
    FrameRequestHandler onFrameRequest;
    std::shared_ptr<Link> link = std::make_shared<Link>();
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> core;
    EventRegistrationToken resourceToken{};
    EventRegistrationToken messageToken{};
    EventRegistrationToken acceleratorToken{};
    EventRegistrationToken navigationToken{};
    EventRegistrationToken navigationCompletedToken{};
    EventRegistrationToken newWindowToken{};
    EventRegistrationToken processFailedToken{};
    ReloadBudget reloads;
    bool isEditableFocused = false;
    std::deque<std::wstring> queuedMessages; // Until WebView2 is ready.
    // The page's open frame request, and a frame produced while none was open.
    ComPtr<ICoreWebView2WebResourceRequestedEventArgs> frameRequest;
    ComPtr<ICoreWebView2Deferral> frameDeferral;
    std::vector<std::byte> heldFrame;
    bool hasHeldFrame = false;
    // The pointer hold (AD-28): the pointer it holds, in CSS pixels, where it keeps it, and the
    // scale and Shift key the tests gave, if any.
    PointerControlWin realPointer;
    ScaledPointer pointer;
    std::function<bool()> shiftDown;
    double scaleForTests = 0;
    ScreenPoint anchor;
    std::unique_ptr<PointerHold> pointerHold;
};

WebViewWin::WebViewWin(HWND parentWindow, int initialWidth, int initialHeight,
                       MessageHandler messages, FrameRequestHandler frameRequests)
    : parent(parentWindow), width(initialWidth), height(initialHeight),
      onMessage(std::move(messages)), onFrameRequest(std::move(frameRequests))
{
    link->owner = this;
    pinThisModule();
    {
        const PointerForTests& forTests = pointerForTests();
        pointer.wrap(forTests.physical != nullptr ? *forTests.physical : realPointer);
        if (forTests.shiftDown) {
            shiftDown = forTests.shiftDown;
        } else {
            shiftDown = [] { return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0; };
        }
        scaleForTests = forTests.scale;
        pointerHold = std::make_unique<PointerHold>(
            pointer, [this](double travel, bool fine, const std::function<void()>& done) {
                reportTravel(travel, fine, done);
            });
    }
    {
        static const HBRUSH kBackgroundBrush =
            CreateSolidBrush(RGB(kBackground.R, kBackground.G, kBackground.B));
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &WebViewWin::containerProcedure;
        windowClass.hInstance = thisModule();
        windowClass.hbrBackground = kBackgroundBrush;
        windowClass.lpszClassName = kContainerClass;
        RegisterClassExW(&windowClass); // Fails harmlessly once the class exists.
        const DpiContext dpi(parent);
        container =
            CreateWindowExW(0, kContainerClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0,
                            width, height, parent, nullptr, windowClass.hInstance, nullptr);
        SetWindowLongPtrW(container, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetTimer(container, kVisibilityTimer, kVisibilityInterval, nullptr);
    }
    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    ComPtr<ICoreWebView2EnvironmentOptions4> schemeOptions;
    if (schemeRegistrationForTests() && SUCCEEDED(options.As(&schemeOptions))) {
        // orizon:// behaves like a secure origin of its own, as WKWebView's scheme handler does.
        std::array<const wchar_t*, 1> allowedOrigins{L"orizon://ui"};
        auto scheme = Microsoft::WRL::Make<CoreWebView2CustomSchemeRegistration>(L"orizon");
        scheme->put_TreatAsSecure(TRUE);
        scheme->put_HasAuthorityComponent(TRUE);
        scheme->SetAllowedOrigins(1, allowedOrigins.data());
        std::array<ICoreWebView2CustomSchemeRegistration*, 1> registrations{scheme.Get()};
        schemeOptions->SetCustomSchemeRegistrations(1, registrations.data());
    }
    std::wstring folder = userDataFolder(parent);
    if (!schemeRegistrationForTests() && !folder.empty()) {
        folder += L"-NoScheme"; // A browser process with the scheme would refuse these options.
    }
    std::optional<ScopedEnvironmentVariable> hostingMode;
    if (isDpiUnaware(parent)) {
        hostingMode.emplace(kHostingModeVariable, kWindowToVisual);
    }
    const HRESULT started = CreateCoreWebView2EnvironmentWithOptions(
        browserFolderForTests().empty() ? nullptr : browserFolderForTests().c_str(),
        folder.empty() ? nullptr : folder.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [link = link](HRESULT result, ICoreWebView2Environment* created) -> HRESULT {
                if (link->owner == nullptr) {
                    return S_OK;
                }
                if (SUCCEEDED(result)) {
                    link->owner->environmentCreated(created);
                } else {
                    link->owner->showFailure(result);
                }
                return S_OK;
            })
            .Get());
    hostingMode.reset();
    if (FAILED(started)) {
        showFailure(started); // No WebView2 Runtime installed, for example.
    }
}

WebViewWin::~WebViewWin()
{
    link->owner = nullptr;
    endPointerHold(); // Never leaves the pointer hidden.
    if (frameDeferral) {
        frameDeferral->Complete(); // Never leave the page's request hanging.
    }
    if (core) {
        core->remove_WebResourceRequested(resourceToken);
        core->remove_WebMessageReceived(messageToken);
        core->remove_NavigationStarting(navigationToken);
        core->remove_NavigationCompleted(navigationCompletedToken);
        core->remove_NewWindowRequested(newWindowToken);
        core->remove_ProcessFailed(processFailedToken);
    }
    traceLayer.reset(); // Its window is the container's child.
    if (controller) {
        controller->remove_AcceleratorKeyPressed(acceleratorToken);
        // Hidden first: WebView2 leaves a handle to an exited process of its own in ours for each
        // view closed while visible.
        controller->put_IsVisible(FALSE);
        controller->Close();
    }
    SetWindowLongPtrW(container, GWLP_USERDATA, 0);
    DestroyWindow(container); // Also stops its timer.
}

LRESULT CALLBACK WebViewWin::containerProcedure(HWND handle, UINT message, WPARAM wParam,
                                                LPARAM lParam)
{
    auto* self = reinterpret_cast<WebViewWin*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    if (self != nullptr && message == WM_TIMER && wParam == kVisibilityTimer) {
        self->updateVisibility();
        return 0;
    }
    if (self != nullptr && message == WM_TIMER && wParam == kHoldTimer) {
        self->holdTick();
        return 0;
    }
    if (message == WM_PAINT && GetWindowTextLengthW(handle) > 0) {
        paintFailure(handle);
        return 0;
    }
    return DefWindowProcW(handle, message, wParam, lParam);
}

void WebViewWin::showFailure(HRESULT result)
{
    std::array<wchar_t, 256> text{};
    if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
        result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
        std::swprintf(text.data(), text.size(),
                      L"This plugin needs the Microsoft Edge WebView2 Runtime.\n"
                      L"Install it from developer.microsoft.com/microsoft-edge/webview2/consumer,\n"
                      L"then reopen the editor.");
    } else {
        std::swprintf(text.data(), text.size(),
                      L"The editor could not start (WebView2 error 0x%08lX).\n"
                      L"Close and reopen it; if that does not help, restart the host.",
                      static_cast<unsigned long>(result));
    }
    showMessage(text.data());
}

// The traces drawn natively, in a window of their own below the page, which is transparent over
// it from the start. True always, as on macOS: a layer that cannot draw reports lost, and the
// page says so; it does not draw the traces itself instead.
bool WebViewWin::drawTracesNatively(const NativeTraces& traces)
{
    traceLayer = TraceLayerWin::create(container, *traces.pacing,
                                       {.requestFrame = traces.requestFrame,
                                        .takeFrame = traces.takeFrame,
                                        .lost = traces.lost,
                                        .frameBarcode = traces.frameBarcode});
    traceLayer->layout(width, height, scale);
    traceLayer->setOnScreen(isShown);
    paintUnderThePage(true);
    if (controller) {
        ComPtr<ICoreWebView2Controller2> colour;
        if (SUCCEEDED(controller.As(&colour))) {
            colour->put_DefaultBackgroundColor(background());
        }
    }
    return true;
}

// Whether the container paints its background under its child windows as well. Under an opaque
// page it need not, and is spared the work; a transparent page shows the container wherever it
// draws nothing, and the web view's own window covers the container, so a container that left its
// children's area out would paint nothing once the web view exists: what the editor grew by
// afterwards would stay black.
void WebViewWin::paintUnderThePage(bool under)
{
    const LONG_PTR style = GetWindowLongPtrW(container, GWL_STYLE);
    SetWindowLongPtrW(container, GWL_STYLE,
                      under ? style & ~static_cast<LONG_PTR>(WS_CLIPCHILDREN)
                            : style | WS_CLIPCHILDREN);
    InvalidateRect(container, nullptr, TRUE);
}

// The layer shows once the page is up and has sent its trace view, and hides with it.
void WebViewWin::setPageUp(bool up)
{
    pageUp = up;
    if (traceLayer) {
        traceLayer->setPageShown(up);
    }
}

// WebView2 is hidden while a notice is shown, also when the host shows the editor's window again
// (updateVisibility): the notice is painted underneath it, and the page it holds has failed.
void WebViewWin::showMessage(const wchar_t* text)
{
    noticeShown = true;
    if (controller) {
        controller->put_IsVisible(FALSE);
    }
    setPageUp(false); // The message shows in the layer's place too.
    SetWindowTextW(container, text);
    InvalidateRect(container, nullptr, TRUE);
}

void WebViewWin::processFailed(ICoreWebView2ProcessFailedEventArgs* args)
{
    COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
    args->get_ProcessFailedKind(&kind);
    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
        endPointerHold(); // The page that held it is gone.
        showMessage(L"The editor stopped: its WebView2 browser exited.\n"
                    L"Close and reopen the editor.");
        return;
    }
    // GPU and utility processes, and subframes, recover by themselves. A renderer reported
    // unresponsive is no failure either: WebView2 reports one every few seconds while a page leaves
    // input unanswered, also when the machine or the host's own thread is busy, and macOS has no
    // such signal. A page that stays hung stays so until the editor is reopened.
    if (kind != COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
        return;
    }
    // The page is gone, and what it left with it: its hold, its frame request, the frame held for
    // it, its focus. The next page sends its own trace view.
    loaded = false;
    endPointerHold();
    setPageUp(false);
    if (frameDeferral) {
        frameDeferral->Complete();
        frameRequest.Reset();
        frameDeferral.Reset();
    }
    heldFrame.clear();
    hasHeldFrame = false;
    isEditableFocused = false;
    if (!reloads.spend(std::chrono::steady_clock::now())) {
        showMessage(widen(kKeepsFailingNotice).c_str());
        return;
    }
    // The new page says hello and gets the session's state again.
    loadPage();
}

// Loaded afresh, not reloaded: a page that never finished loading has nothing to reload.
void WebViewWin::loadPage()
{
    loaded = false;
    core->Navigate(widen(startUrlForTests().empty() ? kStartUrl : startUrlForTests()).c_str());
}

// A load that fails before the page is up (a page missing from a broken build, or a WebView2
// Runtime too old to know the editor's scheme) would otherwise leave WebView2's own error page or
// an empty window: the editor says what to do instead, as on macOS. Once the page is up, nothing
// the guard refuses or a reload replaces is a failure to load.
void WebViewWin::navigationCompleted(ICoreWebView2NavigationCompletedEventArgs* args)
{
    BOOL success = FALSE;
    args->get_IsSuccess(&success);
    if (success != FALSE) {
        pageLoaded();
    } else if (!loaded) {
        showMessage(widen(kCouldNotLoadNotice).c_str());
    }
}

// The page is up: a notice it replaces goes, and WebView2 shows again where the host shows the
// editor.
void WebViewWin::pageLoaded()
{
    loaded = true;
    if (noticeShown) {
        noticeShown = false;
        SetWindowTextW(container, L"");
        InvalidateRect(container, nullptr, TRUE);
        controller->put_IsVisible(isShown ? TRUE : FALSE);
    }
}

// The container's text, centred in the system's message font at the window's DPI.
void paintFailure(HWND window)
{
    std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
    text.resize(static_cast<std::size_t>(
        GetWindowTextW(window, text.data(), static_cast<int>(text.size()))));
    PAINTSTRUCT paint;
    HDC context = BeginPaint(window, &paint);
    RECT bounds;
    GetClientRect(window, &bounds);
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0,
                               GetDpiForWindow(window));
    HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
    HGDIOBJ previousFont = SelectObject(context, font);
    SetTextColor(context, RGB(kNoticeInk.red, kNoticeInk.green, kNoticeInk.blue));
    SetBkMode(context, TRANSPARENT);
    RECT measured = bounds;
    DrawTextW(context, text.c_str(), -1, &measured, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    RECT centred = bounds;
    centred.top = (bounds.bottom - (measured.bottom - measured.top)) / 2;
    DrawTextW(context, text.c_str(), -1, &centred, DT_CENTER | DT_WORDBREAK);
    SelectObject(context, previousFont);
    DeleteObject(font);
    EndPaint(window, &paint);
}

// Hidden covers a closed or minimised host window too: hosts hide their plugin windows then.
void WebViewWin::updateVisibility()
{
    const bool shown =
        IsWindowVisible(container) != FALSE && IsIconic(GetAncestor(parent, GA_ROOT)) == FALSE;
    if (traceLayer) {
        traceLayer->setOnScreen(shown);
    }
    if (shown == isShown || !controller) {
        return;
    }
    isShown = shown;
    // Hidden pages pause requestAnimationFrame. Never over a notice.
    controller->put_IsVisible(isShown && !noticeShown ? TRUE : FALSE);
}

void WebViewWin::environmentCreated(ICoreWebView2Environment* created)
{
    environment = created;
    // WebView2 can leave the thread in another DPI awareness by the time it completes; the
    // host's own is restored first thing then.
    const DPI_AWARENESS_CONTEXT hostAwareness = GetThreadDpiAwarenessContext();
    const DpiContext dpi(parent);
    const auto completed = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [link = link, hostAwareness](HRESULT result, ICoreWebView2Controller* made) -> HRESULT {
            SetThreadDpiAwarenessContext(hostAwareness);
            if (SUCCEEDED(result) && link->owner != nullptr) {
                link->owner->controllerCreated(made);
            } else if (SUCCEEDED(result) && made != nullptr) {
                made->put_IsVisible(FALSE); // See ~WebViewWin.
                made->Close();              // The editor closed while WebView2 started.
            } else if (FAILED(result) && link->owner != nullptr) {
                link->owner->showFailure(result);
            }
            return S_OK;
        });
    // The page's background colour from the start: set only once the controller exists, it can
    // still leave a white flicker first (a known WebView2 issue). Older runtimes lack these
    // options; controllerCreated sets the colour then.
    ComPtr<ICoreWebView2Environment10> withOptions;
    ComPtr<ICoreWebView2ControllerOptions> options;
    ComPtr<ICoreWebView2ControllerOptions3> colour;
    if (SUCCEEDED(environment.As(&withOptions)) &&
        SUCCEEDED(withOptions->CreateCoreWebView2ControllerOptions(&options)) &&
        SUCCEEDED(options.As(&colour)) &&
        SUCCEEDED(colour->put_DefaultBackgroundColor(background()))) {
        withOptions->CreateCoreWebView2ControllerWithOptions(container, options.Get(),
                                                             completed.Get());
    } else {
        environment->CreateCoreWebView2Controller(container, completed.Get());
    }
}

void WebViewWin::controllerCreated(ICoreWebView2Controller* created)
{
    const DpiContext dpi(parent);
    controller = created;
    controller->get_CoreWebView2(&core);
    ComPtr<ICoreWebView2Controller2> colour;
    if (SUCCEEDED(controller.As(&colour))) {
        colour->put_DefaultBackgroundColor(background());
    }
    ComPtr<ICoreWebView2Controller3> scaling;
    if (SUCCEEDED(controller.As(&scaling))) {
        scaling->put_ShouldDetectMonitorScaleChanges(FALSE);
    }
    ComPtr<ICoreWebView2Controller4> drops;
    if (SUCCEEDED(controller.As(&drops))) {
        drops->put_AllowExternalDrop(FALSE); // A file dropped on the editor would replace the UI.
    }
    setScale(scale);
    setSize(width, height);
    isShown = true;
    updateVisibility();

    ComPtr<ICoreWebView2Settings> settings;
    core->get_Settings(&settings);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE); // Ctrl + scroll zooms the trace, not the page.
    ComPtr<ICoreWebView2Settings4> autofill;
    if (SUCCEEDED(settings.As(&autofill))) {
        autofill->put_IsGeneralAutofillEnabled(FALSE); // The value fields are plain inputs.
        autofill->put_IsPasswordAutosaveEnabled(FALSE);
    }
    ComPtr<ICoreWebView2Settings5> pinch;
    if (SUCCEEDED(settings.As(&pinch))) {
        pinch->put_IsPinchZoomEnabled(FALSE); // A touch pinch would scale the whole page.
    }
    ComPtr<ICoreWebView2Settings6> swipe;
    if (SUCCEEDED(settings.As(&swipe))) {
        swipe->put_IsSwipeNavigationEnabled(FALSE);
    }
#ifdef NDEBUG
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_AreDevToolsEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> keySettings;
    if (SUCCEEDED(settings.As(&keySettings))) {
        keySettings->put_AreBrowserAcceleratorKeysEnabled(FALSE); // No F5 reload, Ctrl+F find.
    }
#endif

    controller->add_AcceleratorKeyPressed(
        Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
            [this](ICoreWebView2Controller*,
                   ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                acceleratorKeyPressed(args);
                return S_OK;
            })
            .Get(),
        &acceleratorToken);
    core->AddScriptToExecuteOnDocumentCreated(keyScript().c_str(), nullptr);
    core->AddScriptToExecuteOnDocumentCreated(kPointerHoldScript, nullptr);
    core->AddWebResourceRequestedFilter(L"orizon://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    core->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                resourceRequested(args);
                return S_OK;
            })
            .Get(),
        &resourceToken);
    core->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                messageReceived(args);
                return S_OK;
            })
            .Get(),
        &messageToken);
    core->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                LPWSTR uri = nullptr;
                args->get_Uri(&uri);
                if (uri == nullptr || !std::wstring_view(uri).starts_with(kUiOrigin)) {
                    args->put_Cancel(TRUE);
                }
                CoTaskMemFree(uri);
                return S_OK;
            })
            .Get(),
        &navigationToken);
    core->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                navigationCompleted(args);
                return S_OK;
            })
            .Get(),
        &navigationCompletedToken);
    core->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                args->put_Handled(TRUE); // No windows of its own.
                return S_OK;
            })
            .Get(),
        &newWindowToken);
    core->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                processFailed(args);
                return S_OK;
            })
            .Get(),
        &processFailedToken);
    loadPage();

    for (const std::wstring& message : queuedMessages) {
        core->PostWebMessageAsString(message.c_str());
    }
    queuedMessages.clear();
}

void WebViewWin::setSize(int newWidth, int newHeight)
{
    width = newWidth;
    height = newHeight;
    const DpiContext dpi(parent);
    SetWindowPos(container, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    if (controller) {
        controller->put_Bounds(RECT{.left = 0, .top = 0, .right = width, .bottom = height});
    }
    if (traceLayer) {
        traceLayer->layout(width, height, scale);
    }
}

void WebViewWin::setScale(double newScale)
{
    scale = newScale;
    ComPtr<ICoreWebView2Controller3> scaling;
    if (controller && SUCCEEDED(controller.As(&scaling))) {
        scaling->put_RasterizationScale(scale);
    }
    if (traceLayer) {
        traceLayer->layout(width, height, scale);
    }
}

void WebViewWin::postMessage(std::string_view message)
{
    std::wstring text = widen(message);
    if (!core) {
        queuedMessages.push_back(std::move(text));
        return;
    }
    core->PostWebMessageAsString(text.c_str());
}

void WebViewWin::resourceRequested(ICoreWebView2WebResourceRequestedEventArgs* args)
{
    ComPtr<ICoreWebView2WebResourceRequest> request;
    args->get_Request(&request);
    LPWSTR uri = nullptr;
    request->get_Uri(&uri);
    const std::wstring url = uri != nullptr ? uri : L"";
    CoTaskMemFree(uri);

    const PageRequest page = routePageRequest(narrow(url));
    if (page.kind == PageRequestKind::kFrame) {
        requestFrame(args);
        return;
    }
    const EmbeddedAsset* asset = page.asset;
    if (asset == nullptr) {
        answer(args, nullptr, 0, L"text/plain", 404);
        return;
    }
    answer(args, asset->data, asset->size, widen(asset->mimeType).c_str());
}

void WebViewWin::answer(ICoreWebView2WebResourceRequestedEventArgs* args, const void* data,
                        std::size_t size, const wchar_t* contentType, int status)
{
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(static_cast<const BYTE*>(data), static_cast<UINT>(size)));
    const std::wstring headers = std::wstring(L"Content-Type: ") + contentType +
                                 L"\r\nCache-Control: no-store\r\nContent-Security-Policy: " +
                                 widen(kContentSecurityPolicy);
    ComPtr<ICoreWebView2WebResourceResponse> response;
    environment->CreateWebResourceResponse(
        stream.Get(), status, status == 200 ? L"OK" : L"Not Found", headers.c_str(), &response);
    args->put_Response(response.Get());
}

// Frames travel as the binary body of the page's fetch: no text encoding on either side.
void WebViewWin::sendFrame(std::span<const std::byte> frame)
{
    std::vector<std::byte> bytes(frame.begin(), frame.end());
    if (!frameRequest) {
        heldFrame = std::move(bytes);
        hasHeldFrame = true;
        return;
    }
    answerFrame(bytes);
}

void WebViewWin::requestFrame(ComPtr<ICoreWebView2WebResourceRequestedEventArgs> args)
{
    if (frameRequest) {
        answerFrame({}); // Superseded; the page asks for one frame at a time.
    }
    frameRequest = std::move(args);
    frameRequest->GetDeferral(&frameDeferral);
    if (hasHeldFrame) {
        answerFrame(heldFrame);
        heldFrame.clear();
        hasHeldFrame = false;
    }
    if (onFrameRequest) {
        onFrameRequest(*this);
    }
}

void WebViewWin::answerFrame(const std::vector<std::byte>& frame)
{
    answer(frameRequest.Get(), frame.data(), frame.size(), L"application/octet-stream");
    frameDeferral->Complete();
    frameRequest.Reset();
    frameDeferral.Reset();
}

// Handled in the host window's DPI awareness, as the host's own calls into the editor are: WebView2
// calls back in an awareness of its own (per-monitor under Live's DPI-unaware Auto-Scale window),
// and a host reads the sizes it is asked for, the grip's included, in the calling thread's units.
void WebViewWin::messageReceived(ICoreWebView2WebMessageReceivedEventArgs* args)
{
    const DpiContext dpi(parent);
    LPWSTR source = nullptr;
    const bool isFromUi = SUCCEEDED(args->get_Source(&source)) && source != nullptr &&
                          std::wstring_view(source).starts_with(kUiOrigin);
    CoTaskMemFree(source);
    if (!isFromUi) {
        return;
    }
    if (!pageUp) {
        setPageUp(true); // A page that speaks has loaded.
    }
    LPWSTR text = nullptr;
    if (FAILED(args->TryGetWebMessageAsString(&text)) || text == nullptr) {
        return;
    }
    const std::wstring body = text;
    CoTaskMemFree(text);
    if (body.starts_with(kFocusPrefix)) {
        isEditableFocused = body.substr(kFocusPrefix.size()) == L"1";
        return;
    }
    if (body.starts_with(kKeyPrefix)) {
        forwardPageKey(std::wstring_view(body).substr(kKeyPrefix.size()));
        return;
    }
    if (body.starts_with(kHoldPrefix)) {
        const std::wstring_view request = std::wstring_view(body).substr(kHoldPrefix.size());
        if (request == L"start") {
            startPointerHold();
        } else if (request == L"end") {
            endPointerHold();
        }
        return;
    }
    if (onMessage) {
        onMessage(*this, narrow(body));
    }
}

// Posted, not sent, so that the key passes through the host's message loop and its
// shortcut handling, as a key typed into its own window would.
void WebViewWin::acceleratorKeyPressed(ICoreWebView2AcceleratorKeyPressedEventArgs* args)
{
    if (isEditableFocused) {
        return;
    }
    COREWEBVIEW2_KEY_EVENT_KIND kind{};
    UINT key = 0;
    INT keyData = 0;
    args->get_KeyEventKind(&kind);
    args->get_VirtualKey(&key);
    args->get_KeyEventLParam(&keyData);
    UINT message = WM_KEYDOWN;
    switch (kind) {
    case COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN:
        message = WM_KEYDOWN;
        break;
    case COREWEBVIEW2_KEY_EVENT_KIND_KEY_UP:
        message = WM_KEYUP;
        break;
    case COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN:
        message = WM_SYSKEYDOWN;
        break;
    case COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_UP:
        message = WM_SYSKEYUP;
        break;
    }
    args->put_Handled(TRUE); // Neither the page nor the browser acts on it.
    PostMessageW(parent, message, key, static_cast<LPARAM>(keyData));
}

// A key the page reported, rebuilt as the window message the host would have received.
void WebViewWin::forwardPageKey(std::wstring_view report)
{
    const std::size_t separator = report.find(L':');
    if (separator == std::wstring_view::npos || separator == 0) {
        return;
    }
    const bool isDown = report[0] == L'd';
    const bool isRepeat = report.substr(0, separator).find(L'r') != std::wstring_view::npos;
    const auto key = static_cast<UINT>(std::wcstoul(report.data() + separator + 1, nullptr, 10));
    if (key == 0 || key > 0xFF) {
        return;
    }
    // Repeat count 1, the scan code, then the previous and the transition state.
    auto keyData = static_cast<LPARAM>(1 | (MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16));
    if (!isDown) {
        keyData |= LPARAM{3} << 30;
    } else if (isRepeat) {
        keyData |= LPARAM{1} << 30;
    }
    PostMessageW(parent, isDown ? WM_KEYDOWN : WM_KEYUP, key, keyData);
}

// The container's width in physical pixels over the page's in CSS pixels: a DPI-unaware host
// window reports its size in 96-dpi units to a thread in its own awareness.
double WebViewWin::pointerScale() const
{
    if (scaleForTests > 0) {
        return scaleForTests;
    }
    const ScreenPixels pixels;
    RECT client{};
    GetClientRect(container, &client);
    return static_cast<double>(client.right) * scale / width;
}

// The page asked for the hold: a value was pressed. The press is where the pointer is now: no
// mouse event reaches this process.
void WebViewWin::startPointerHold()
{
    if (pointerHold->holding()) {
        return;
    }
    pointer.setScale(pointerScale());
    const ScreenPoint press = pointer.position();
    pointerHold->pressed(press);
    pointerHold->start();
    if (!pointerHold->holding()) {
        return; // The button is already up.
    }
    anchor = press;
    SetTimer(container, kHoldTimer, USER_TIMER_MINIMUM, nullptr);
}

// The button first: where it reads up (released with no word from the page, or on the secure
// desktop, where the pointer cannot be read either) the hold ends before a position is used. Then
// the pointer's motion since the last tick, and the pointer back where it is kept. The position is
// read again after the move, as iPlug2 does: where the move is not honoured (an absolute device),
// the next tick measures from where the pointer is, so no motion counts twice.
void WebViewWin::holdTick()
{
    if (pointerHold->holding()) {
        pointerHold->poll();
    }
    if (!pointerHold->holding()) {
        KillTimer(container, kHoldTimer);
        return;
    }
    const ScreenPoint at = pointer.position();
    const double motion = at.y - anchor.y;
    if (at.x != anchor.x || at.y != anchor.y) {
        pointer.warp(anchor);
        anchor = pointer.position();
    }
    pointerHold->moved(motion, shiftDown(), pointer.now());
}

// The page says so after every drag, also one whose hold never started or has ended.
void WebViewWin::endPointerHold()
{
    if (!pointerHold->holding()) {
        return;
    }
    KillTimer(container, kHoldTimer);
    pointerHold->end();
}

// In thousandths, as a whole number: the host may have set a locale whose decimal mark is a comma.
void WebViewWin::reportTravel(double travel, bool fine, const std::function<void()>& done)
{
    const std::wstring script = L"window.orizonPointerHold?.onTravel?.(" +
                                std::to_wstring(std::llround(travel * 1000)) + L" / 1000, " +
                                (fine ? L"true" : L"false") + L")";
    const HRESULT sent = core->ExecuteScript(
        script.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>([done](HRESULT /*result*/,
                                                                    LPCWSTR /*json*/) -> HRESULT {
            done();
            return S_OK;
        }).Get());
    if (FAILED(sent)) {
        done();
    }
}

// A message from the page, as WebView2 hands one to the view's handler.
class PageMessageForTests final : public Microsoft::WRL::RuntimeClass<
                                      Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                      ICoreWebView2WebMessageReceivedEventArgs>
{
public:
    explicit PageMessageForTests(std::wstring message) : message(std::move(message)) {}

    HRESULT STDMETHODCALLTYPE get_Source(LPWSTR* source) override
    {
        return copy(widen(kStartUrl), source);
    }
    HRESULT STDMETHODCALLTYPE get_WebMessageAsJson(LPWSTR* /*json*/) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TryGetWebMessageAsString(LPWSTR* text) override
    {
        return copy(message, text);
    }

private:
    static HRESULT copy(std::wstring_view from, LPWSTR* to)
    {
        *to = static_cast<LPWSTR>(CoTaskMemAlloc((from.size() + 1) * sizeof(wchar_t)));
        if (*to == nullptr) {
            return E_OUTOFMEMORY;
        }
        std::wmemcpy(*to, from.data(), from.size());
        (*to)[from.size()] = L'\0';
        return S_OK;
    }

    std::wstring message;
};

void WebViewWin::receivePageMessageForTests(std::string_view message)
{
    const auto args = Microsoft::WRL::Make<PageMessageForTests>(widen(message));
    messageReceived(args.Get());
}

bool WebViewWin::terminateProcessForTests(bool browser)
{
    if (!core) {
        return false;
    }
    UINT32 id = 0;
    if (browser) {
        core->get_BrowserProcessId(&id);
    } else {
        ComPtr<ICoreWebView2Environment8> processes;
        ComPtr<ICoreWebView2ProcessInfoCollection> infos;
        UINT32 count = 0;
        if (FAILED(environment.As(&processes)) || FAILED(processes->GetProcessInfos(&infos)) ||
            FAILED(infos->get_Count(&count))) {
            return false;
        }
        for (UINT32 index = 0; index < count && id == 0; ++index) {
            ComPtr<ICoreWebView2ProcessInfo> info;
            COREWEBVIEW2_PROCESS_KIND kind{};
            if (SUCCEEDED(infos->GetValueAtIndex(index, &info)) &&
                SUCCEEDED(info->get_Kind(&kind)) && kind == COREWEBVIEW2_PROCESS_KIND_RENDERER) {
                INT32 processId = 0;
                info->get_ProcessId(&processId);
                id = static_cast<UINT32>(processId);
            }
        }
    }
    HANDLE process = id != 0 ? OpenProcess(PROCESS_TERMINATE, FALSE, id) : nullptr;
    const bool ended = process != nullptr && TerminateProcess(process, 1) != FALSE;
    if (process != nullptr) {
        CloseHandle(process);
    }
    return ended;
}

// ExecuteScript reports the result as JSON; only a string result is passed on.
void WebViewWin::evaluate(std::string_view script, std::function<void(std::string)> done)
{
    if (!core) {
        done("");
        return;
    }
    core->ExecuteScript(
        widen(script).c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>([done = std::move(done)](
                                                                 HRESULT result,
                                                                 LPCWSTR json) -> HRESULT {
            std::string value;
            if (SUCCEEDED(result) && json != nullptr) {
                const auto parsed = nlohmann::json::parse(narrow(json), nullptr, false);
                if (parsed.is_string()) {
                    value = parsed.get<std::string>();
                }
            }
            done(value);
            return S_OK;
        }).Get());
}

} // namespace

void setStartUrlForTests(std::string url)
{
    startUrlForTests() = std::move(url);
}

void setSchemeRegistrationForTests(bool registered)
{
    schemeRegistrationForTests() = registered;
}

void setBrowserFolderForTests(std::wstring folder)
{
    browserFolderForTests() = std::move(folder);
}

void setProfilesFolderForTests(std::wstring folder)
{
    profilesFolderForTests() = std::move(folder);
}

void setPointerControlForTests(PointerControl* physical, std::function<bool()> shiftDown,
                               double scale)
{
    pointerForTests() = {.physical = physical, .shiftDown = std::move(shiftDown), .scale = scale};
}

bool primaryButtonHeld(bool buttonsSwapped, bool leftHeld, bool rightHeld)
{
    return buttonsSwapped ? rightHeld : leftHeld;
}

ScreenPoint realPointerPositionForTests()
{
    return PointerControlWin().position();
}

void placeRealPointerForTests(ScreenPoint point)
{
    PointerControlWin().warp(point);
}

TraceLayerWin* traceLayerForTests(WebView& view)
{
    auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr ? windows->traceLayerForTests() : nullptr;
}

double pointerScaleForTests(WebView& view)
{
    const auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr ? windows->pointerScale() : 0;
}

bool receivePageMessageForTests(WebView& view, std::string_view message)
{
    auto* windows = dynamic_cast<WebViewWin*>(&view);
    if (windows == nullptr) {
        return false;
    }
    windows->receivePageMessageForTests(message);
    return true;
}

bool onScreenForTests(WebView& view)
{
    const auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr && windows->onScreenForTests();
}

bool pageVisibleForTests(WebView& view)
{
    const auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr && windows->pageVisibleForTests();
}

bool heldFrameForTests(WebView& view)
{
    const auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr && windows->heldFrameForTests();
}

ICoreWebView2* coreForTests(WebView& view)
{
    const auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr ? windows->coreForTests() : nullptr;
}

bool terminateProcessForTests(WebView& view, bool browser)
{
    auto* windows = dynamic_cast<WebViewWin*>(&view);
    return windows != nullptr && windows->terminateProcessForTests(browser);
}

std::unique_ptr<WebView> WebView::create(void* parent, int width, int height,
                                         MessageHandler onMessage,
                                         FrameRequestHandler onFrameRequest, Cursors /*cursors*/,
                                         PointerHiding /*pointerHiding*/)
{
    return std::make_unique<WebViewWin>(static_cast<HWND>(parent), width, height,
                                        std::move(onMessage), std::move(onFrameRequest));
}

// As JUCE and iPlug2 do. ShellExecuteW wants COM initialised; the host's UI thread, which WebView2
// needs in a single-threaded apartment, already is. It may wait until the browser has started.
void openInBrowser(std::string_view url)
{
    ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace orizon::editor
