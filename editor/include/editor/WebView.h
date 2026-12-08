#pragma once

#include "editor/TraceView.h"
#include "engine/FramePacing.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace orizon::editor {

// Native webview that hosts the UI inside the host's editor window.
class WebView
{
public:
    // Called on the UI thread for every message the page sends over the native channel.
    using MessageHandler = std::function<void(WebView& view, std::string_view message)>;
    // Called on the UI thread when the page asks for the next display frame.
    using FrameRequestHandler = std::function<void(WebView& view)>;

    // Who shows the page's mouse cursors. WebKit does, except in an Audio Unit's view hosted out of
    // process (in Logic, AUHostingService), which shows none WebKit sets: there the view gives
    // AppKit the page's cursor itself. Only the Audio Unit asks for that; macOS only.
    enum class Cursors : std::uint8_t
    {
        kShownByWebKit,
        kShownByView,
    };

    // How the pointer hold hides the pointer: with the public calls alone, or with the window
    // server's cursor-in-background setting turned on for each hold, as Logic needs (AD-28). Only
    // the Audio Unit asks for it, in Apple's hosts; macOS only.
    enum class PointerHiding : std::uint8_t
    {
        kPublic,
        kWithBackgroundCursor,
    };

    // `parent` is the host's NSView or HWND. The page is loaded from the embedded UI.
    static std::unique_ptr<WebView> create(void* parent, int width, int height,
                                           MessageHandler onMessage,
                                           FrameRequestHandler onFrameRequest = {},
                                           Cursors cursors = Cursors::kShownByWebKit,
                                           PointerHiding pointerHiding = PointerHiding::kPublic);

    WebView() = default;
    virtual ~WebView() = default;
    WebView(const WebView&) = delete;
    WebView& operator=(const WebView&) = delete;

    // In the host's window units, like the editor's rect.
    virtual void setSize(int width, int height) = 0;
    // Host window units per CSS pixel (see displayScale); the page lays out in CSS pixels.
    virtual void setScale(double scale) = 0;

    // Native-to-page delivery: messages over the native channel, and display frames as the
    // binary answer to the page's frame request (kept for the next request if none is open).
    virtual void postMessage(std::string_view message) = 0;
    virtual void sendFrame(std::span<const std::byte> frame) = 0;

    // The platform view (NSView*, or the host's HWND on Windows), for tests.
    [[nodiscard]] virtual void* nativeView() const = 0;

    // Runs `script` in the page and calls `done` on the UI thread with its result if that is a
    // string, otherwise with "". For tests.
    virtual void evaluate(std::string_view script, std::function<void(std::string)> done) = 0;

    // macOS and Windows: the traces drawn natively under a transparent page (AD-30), from the
    // frames the display asks for, on a thread of its own.
    struct NativeTraces
    {
        engine::FramePacing* pacing = nullptr;
        // The display thread: the next shown refresh wants a frame, asked for `lateNanos` after it
        // was due (the request's timer firing late).
        std::function<void(std::uint64_t lateNanos)> requestFrame;
        // The display thread: the newest frame made for the display, swapped into `into`.
        std::function<bool(std::vector<std::byte>& into)> takeFrame;
        // The UI thread, at most once: native drawing stopped for good.
        std::function<void()> lost;
        // The diagnostic switch: each picture carries the frame barcode.
        bool frameBarcode = false;
    };
    // Starts drawing the traces natively; false where the platform does not (Windows). The
    // pacing and the hooks' targets must outlive stopNativeTraces.
    virtual bool drawTracesNatively(const NativeTraces& /*traces*/) { return false; }
    // Stops it: no hook is called once this returns.
    virtual void stopNativeTraces() {}
    // The page's newest trace view, while the traces are drawn natively.
    virtual void setTraceView(const TraceView& /*view*/) {}
};

} // namespace orizon::editor
