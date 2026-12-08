#pragma once

// For tests that load the editor's page in WebView2, in a real top-level window (the editor's and
// the VST3 view's): pump the thread's messages until a condition holds, stand in for the host's
// window, and ask the page for its state. The Windows counterpart of MacPageTesting.h.

#include "editor/EditorCore.h"
#include "editor/WebView.h"
#include "win/WebViewWinTesting.h"

// windows.h first: the other Windows headers depend on it.
// clang-format off
#define NOMINMAX
#include <windows.h>
// clang-format on
#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace orizon::testing {

// WebView2's first start in a fresh profile takes a few seconds.
inline constexpr std::chrono::seconds kPageTimeout{60};

inline bool pumpUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout)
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

// Where the tests keep their WebView2 profiles: a folder of their own in the user's temporary
// folder, kept between runs so that WebView2 starts there as fast as in a used profile.
inline std::wstring testProfilesFolder()
{
    std::array<wchar_t, MAX_PATH + 1> temporary{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(temporary.size()), temporary.data());
    return std::wstring(temporary.data(), length) + L"Sineless tests";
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

// Gives editors `scale` in place of the display's while it lives
// (EditorCore::setDisplayScaleForTests); 0 leaves them the display's own.
class ScopedDisplayScale
{
public:
    explicit ScopedDisplayScale(double scale)
    {
        if (scale > 0.0) {
            editor::EditorCore::setDisplayScaleForTests(
                [scale](void* /*window*/) { return scale; });
        }
    }
    ~ScopedDisplayScale() { editor::EditorCore::setDisplayScaleForTests({}); }
    ScopedDisplayScale(const ScopedDisplayScale&) = delete;
    ScopedDisplayScale& operator=(const ScopedDisplayScale&) = delete;
};

// A test with a host's window to open the editor in.
class EditorWindowTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        // WebView2 runs in a single-threaded apartment, like a host's UI thread.
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // Never the user's profiles: some tests end their browser, which a host's editors share.
        editor::setProfilesFolderForTests(testProfilesFolder());
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &EditorWindowTest::windowProcedure;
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
        HWND window = CreateWindowExW(
            0, L"OrizonEditorTest", L"Sineless test", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
            CW_USEDEFAULT, editor::EditorCore::kDefaultWidth, editor::EditorCore::kDefaultHeight,
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return window;
    }

    // Evaluates `script` in the page and returns its result as a string ("" if none yet).
    static std::string evaluate(editor::WebView& view, const std::string& script)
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

    static bool hasSnapshot(editor::WebView& view)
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

} // namespace orizon::testing
