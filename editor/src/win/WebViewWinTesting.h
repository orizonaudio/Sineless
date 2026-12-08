#pragma once

#include <functional>
#include <string>
#include <string_view>

struct ICoreWebView2;

namespace orizon::editor {

class PointerControl;
struct ScreenPoint;
class TraceLayerWin;
class WebView;

// For tests: the folder WebView2 looks for its browser in, instead of the installed runtime; empty
// for the installed one. It is passed as the browserExecutableFolder argument, which WebView2
// honours in elevated processes too, where it ignores its WEBVIEW2_* environment variables.
void setBrowserFolderForTests(std::wstring folder);

// For tests: the address views created from now on load instead of the editor's page (empty: the
// page).
void setStartUrlForTests(std::string url);

// For tests: whether views created from now on register the editor's scheme, as WebView2 Runtimes
// from 110 do; unregistered, they keep a profile of their own.
void setSchemeRegistrationForTests(bool registered);

// For tests: the folder views created from now on keep their WebView2 profiles in, in place of the
// user's (%LOCALAPPDATA%\Orizon Audio\Sineless); empty for the user's. A profile has one browser
// process, shared by every view that uses it, so tests in a folder of their own never end the
// browser of an editor open in a host, nor leave their data in the installed plugin's profile.
void setProfilesFolderForTests(std::wstring folder);

// For tests: ends the view's renderer process, or its whole browser, as a crash would. False if
// the view has not started or the process could not be found.
bool terminateProcessForTests(WebView& view, bool browser);

// For tests: hands the view `message` from the page, as WebView2's callback does, on the calling
// thread in whatever DPI awareness the test has set: WebView2 calls back in its own, which in a
// test process is not the one a host's thread has (Live's per-monitor one under its DPI-unaware
// Auto-Scale window). False if `view` is not a WebView2 view.
bool receivePageMessageForTests(WebView& view, std::string_view message);

// For tests: the pointer that views created from now on hold, in physical pixels, instead of the
// real one (nullptr); what they read the Shift key from (empty: the keyboard); and the physical
// pixels per CSS pixel they measure its travel with (0: the scale the page draws at).
void setPointerControlForTests(PointerControl* physical, std::function<bool()> shiftDown,
                               double scale);

// Whether the button the user presses a value with is held, from the two physical buttons: with
// Windows' "switch primary and secondary buttons" on, a left-handed setup, it is the right one.
// Declared here for the tests; the real pointer reads the three from the system.
bool primaryButtonHeld(bool buttonsSwapped, bool leftHeld, bool rightHeld);

// For tests: where the real pointer is, as a hold reads it, and the real pointer placed, as a hold
// places it: in physical pixels of the screen.
ScreenPoint realPointerPositionForTests();
void placeRealPointerForTests(ScreenPoint point);

// For tests: the physical pixels per CSS pixel a hold in this view would measure travel with now.
double pointerScaleForTests(WebView& view);

// For tests: the layer the view draws the traces natively with; null where it does not.
TraceLayerWin* traceLayerForTests(WebView& view);

// For tests: whether the view takes the host's window to be shown, as its visibility timer last
// saw it (not hidden, not minimised).
bool onScreenForTests(WebView& view);

// For tests: whether WebView2 is visible (false before it has started).
bool pageVisibleForTests(WebView& view);

// For tests: whether the view holds a frame for the page's next request (one sent while none was
// open).
bool heldFrameForTests(WebView& view);

// For tests: the view's WebView2 (null before it has started), for a test's own event handlers.
ICoreWebView2* coreForTests(WebView& view);

} // namespace orizon::editor
