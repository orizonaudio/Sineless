// The transport the page runs on: inside the plugin, the native channel (WKWebView on macOS,
// WebView2 on Windows); in a browser, the mock, started in the state the page's address asks for
// (mock-options.ts) and idle while the page is out of view. Kept apart from main.ts, which starts the page on import, so that a test can
// run the same choice.
import { mockOptionsFromQuery } from "./mock-options.ts";
import { MockTransport } from "./mock-transport.ts";
import { NativeTransport, type Transport } from "./transport.ts";

export function browserTransport(window: Window): Transport {
  // WebView2 delivers native messages as events, which are handed to the bridge like WKWebView's
  // calls.
  const webview = window.chrome?.webview;
  webview?.addEventListener("message", (event) => {
    if (typeof event.data === "string") {
      window.orizonBridge?.receive(event.data);
    }
  });
  const channel = window.webkit?.messageHandlers["orizon"] ?? webview;
  return channel !== undefined
    ? new NativeTransport({ channel, receiver: window })
    : new MockTransport({
        ...mockOptionsFromQuery(window.location.search),
        pauseOutOfView: true,
      });
}
