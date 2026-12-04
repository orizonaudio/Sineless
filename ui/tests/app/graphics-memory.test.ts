// The graphics memory the traces are drawn through refused, at start, when the window grows or
// when more traces are shown:
// the page says the graphics are unavailable instead of drawing nothing. A screen hidden to no
// size at all is not a failure.
import { afterEach, describe, expect, test, vi } from "vitest";

import { graphicsMessages } from "../../src/app.ts";
import { byId, choice, press, settle, startApp } from "./harness.ts";

const shown = () =>
  byId("message").hidden ? undefined : byId("message-title").textContent;
// The message says the memory was refused, not that WebGL2 is missing, and that audio passes.
const saysMemoryRefused = () => {
  const text = byId("message-text").textContent;
  expect(text).toBe(graphicsMessages.memory);
  expect(text).not.toBe("");
  expect(text).not.toBe(graphicsMessages.noWebGL2);
};

// The framebuffer the traces' coverage is drawn into reported incomplete from now on.
function refuseTraceMemory(): void {
  vi.spyOn(
    WebGL2RenderingContext.prototype,
    "checkFramebufferStatus",
  ).mockReturnValue(WebGL2RenderingContext.FRAMEBUFFER_INCOMPLETE_ATTACHMENT);
}

// The screen's own size changed, as a window drag or the page's layout changes it: the page
// sizes the canvases from what it observes, with no window resize event.
function resizeScreen(style: Partial<CSSStyleDeclaration>): void {
  Object.assign(byId("screen").style, style);
}

afterEach(() => {
  vi.restoreAllMocks();
});

describe("graphics memory for the traces", () => {
  test("refused at start, says the graphics are unavailable", async () => {
    refuseTraceMemory();
    await startApp();
    expect(shown()).toBe("Graphics unavailable");
    saysMemoryRefused();
  });

  test("refused when the window grows, says the graphics are unavailable", async () => {
    await startApp();
    await settle();
    expect(shown()).toBeUndefined();
    refuseTraceMemory();
    resizeScreen({ width: "1100px" });
    await expect.poll(shown).toBe("Graphics unavailable");
    saysMemoryRefused();
  });

  // Single's views and up to four lanes are drawn through the first coverage target; a fifth
  // lane needs a second, asked for when it appears.
  test("refused when more traces are shown than the targets made hold, says the graphics are unavailable", async () => {
    await startApp({ trackCount: 5 });
    await settle();
    expect(shown()).toBeUndefined();
    refuseTraceMemory();
    await press(choice("display-mode", "Multi"));
    await expect.poll(shown).toBe("Graphics unavailable");
    saysMemoryRefused();
  });

  test("a screen hidden to no size, then shown again, still draws with no message", async () => {
    await startApp();
    await settle();
    resizeScreen({ display: "none" });
    await expect.poll(() => (byId("trace") as HTMLCanvasElement).width).toBe(0);
    await settle();
    resizeScreen({ display: "" });
    await settle();
    expect(shown()).toBeUndefined();
  });
});
