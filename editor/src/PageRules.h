#pragma once

#include "EmbeddedAssets.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string_view>

// What the editor's web view does with its page, the same on every platform: the page's addresses,
// how often a page that keeps dying is loaded again, what the editor says when it cannot show the
// page, and in which colours. The platform files (mac/WebViewMac.mm, win/WebViewWin.cpp) only make
// the calls; the rules are here, as plain C++ that the shared checks and tests reach.

namespace orizon::editor {

// The page the editor loads: the UI embedded in the binary, under its own scheme and host.
inline constexpr std::string_view kStartUrl = "orizon://ui/index.html";

// A page whose process keeps dying is not loaded again forever: at most this many times a minute,
// then the editor says to reopen it (kKeepsFailingNotice).
inline constexpr std::size_t kMaxReloadsPerMinute = 3;

// The reloads of the last minute.
class ReloadBudget
{
public:
    // Whether the page may be loaded again at `now`; if so, the reload is counted.
    bool spend(std::chrono::steady_clock::time_point now);

private:
    std::deque<std::chrono::steady_clock::time_point> reloads;
};

enum class PageRequestKind : std::uint8_t
{
    kFrame,    // The page's fetch of the next frame, held until one is ready.
    kAsset,    // A file of the embedded UI.
    kNotFound, // Anything else.
};

struct PageRequest
{
    PageRequestKind kind = PageRequestKind::kNotFound;
    const EmbeddedAsset* asset = nullptr; // For kAsset.
};

// What answers an address the page asks for. Only the editor's origin, orizon://ui (the host ends
// at "/", "?", "#" or the end): its path, without query or fragment, is "frame" for the next frame,
// empty for index.html, or an embedded file's path. The address is taken as the web view gives it,
// with nothing decoded: no file of the page has a name that needs escaping.
PageRequest routePageRequest(std::string_view url);

// The editor's own notices, shown in place of the page.
inline constexpr std::string_view kCouldNotLoadNotice =
    "The editor could not load its page.\nClose and reopen it; if that does not help, restart the "
    "host.";
inline constexpr std::string_view kKeepsFailingNotice =
    "The editor keeps failing.\nClose and reopen it; if that does not help, restart the host.";

struct PageColour
{
    std::uint8_t red = 0;
    std::uint8_t green = 0;
    std::uint8_t blue = 0;
};

// The page's panel colour (--sl-case in ui/src/tokens.css), behind the page and around a notice,
// so the editor shows no other colour while the page loads or instead of it.
inline constexpr PageColour kPanelColour{.red = 0x1c, .green = 0x1c, .blue = 0x20};
// The page's ink (--sl-ink), a notice's text colour.
inline constexpr PageColour kNoticeInk{.red = 0xf5, .green = 0xf5, .blue = 0xf7};

// Whether an element of the page takes typing (the host gets the keystrokes otherwise): JavaScript
// defining `isEditable`, which each platform's focus or key script embeds.
inline constexpr std::string_view kIsEditableScript = R"JS(
  const nonText = new Set(["button", "checkbox", "color", "file", "hidden", "image", "radio",
                           "range", "reset", "submit"]);
  const isEditable = (el) => !!el && (el.isContentEditable || el.tagName === "TEXTAREA" ||
      el.tagName === "SELECT" || (el.tagName === "INPUT" && !nonText.has(el.type)));
)JS";

} // namespace orizon::editor
