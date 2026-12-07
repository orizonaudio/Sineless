// The page in a browser, in a frame of a longer page, as the website's reference shows it: while
// the frame is scrolled out of view or hidden, the page draws nothing (its mock sends no frames),
// and it draws again as soon as it is back. Chromium keeps a same-origin frame's animation frames
// running out of view and hidden, and WebKit hidden, so without the pause the page would keep
// drawing for nobody.
import { afterEach, describe, expect, test, vi } from "vitest";

import html from "../../index.html?raw";

// The page's body without its entry script, which the frame replaces with the same start-up.
function pageBody(): string {
  const page = new DOMParser().parseFromString(html, "text/html");
  for (const script of page.body.querySelectorAll("script")) {
    script.remove();
  }
  return page.body.innerHTML;
}

// The page started as main.ts starts it, in a frame above a long page.
async function framed(): Promise<HTMLIFrameElement> {
  document.body.innerHTML =
    '<iframe id="frame" title="Sineless"></iframe><div id="below"></div>';
  const frame = document.getElementById("frame") as HTMLIFrameElement;
  Object.assign(frame.style, { width: "1040px", height: "580px", border: "0" });
  Object.assign((document.getElementById("below") as HTMLElement).style, {
    height: "3000px",
  });
  const loaded = new Promise((resolve) => {
    frame.addEventListener("load", resolve, { once: true });
  });
  frame.srcdoc = `<!doctype html><html><head><meta charset="utf-8"></head><body>${pageBody()}
<script type="module">
import "/ui/src/styles.css";
import { browserTransport } from "/ui/src/bridge/browser-transport.ts";
import { startSineless } from "/ui/src/start.ts";
startSineless(browserTransport(window));
</script></body></html>`;
  await loaded;
  return frame;
}

const framesDrawn = (frame: HTMLIFrameElement): number =>
  frame.contentWindow?.orizonDebug?.frameCount ?? 0;

const wait = (ms: number) =>
  new Promise((resolve) => {
    setTimeout(resolve, ms);
  });

// Frames the page draws over a second, after its observer has heard of the change.
async function drawnOverASecond(frame: HTMLIFrameElement): Promise<number> {
  await wait(300);
  const from = framesDrawn(frame);
  await wait(1000);
  return framesDrawn(frame) - from;
}

// Draws again within a second.
async function drawsAgain(frame: HTMLIFrameElement): Promise<void> {
  const from = framesDrawn(frame);
  await vi.waitFor(
    () => {
      expect(framesDrawn(frame)).toBeGreaterThan(from);
    },
    { timeout: 1000 },
  );
}

afterEach(() => {
  window.scrollTo(0, 0);
  document.body.innerHTML = "";
});

describe("the page in a frame, out of view", () => {
  test("draws nothing while scrolled out of view, and draws again when back", async () => {
    const frame = await framed();
    await vi.waitFor(() => {
      expect(framesDrawn(frame)).toBeGreaterThan(3);
    });
    window.scrollTo(0, 2500);
    // One frame may already be on its way as the page leaves the view.
    expect(await drawnOverASecond(frame)).toBeLessThanOrEqual(1);
    window.scrollTo(0, 0);
    await drawsAgain(frame);
  });

  test("draws nothing while its frame is hidden, and draws again when shown", async () => {
    const frame = await framed();
    await vi.waitFor(() => {
      expect(framesDrawn(frame)).toBeGreaterThan(3);
    });
    frame.style.display = "none";
    expect(await drawnOverASecond(frame)).toBeLessThanOrEqual(1);
    frame.style.display = "";
    await drawsAgain(frame);
  });
});
