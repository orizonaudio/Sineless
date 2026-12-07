// How deep the sum's shaded stretches cancel, through the real page: the figure on the sum's
// label after the summing gain, and the hover readout's row on the sum's lane (FR-15.5, FR-15.6,
// FR-16.1). Both say what the shading shows, so a figure stands beside the lane exactly when a
// stretch of it is shaded.
import { describe, expect, test, vi } from "vitest";
import { page, userEvent } from "vitest/browser";

import { FrameMode } from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import {
  gainFloorDb,
  minimumEditorHeight,
  minimumEditorWidth,
} from "../../../protocol/src/limits.ts";
import { sumCancellation } from "../../src/render/trace-geometry.ts";
import { formatGain } from "../../src/view/format.ts";
import { helpTexts } from "../../src/view/help.ts";
import {
  beforeApp,
  byId,
  choice,
  freezeLabel,
  press,
  setCompare,
  settle,
  showOnly,
  startApp,
} from "./harness.ts";

const depths = () => [
  ...byId("lane-labels").querySelectorAll<HTMLElement>(".deepest"),
];
const depth = () => depths()[0];
const previewFix = () =>
  byId("lane-labels").querySelector<HTMLElement>(".preview-fix");

// Multi with this track (the kick) and `others` shown, overlaid, and Compare's lane below them:
// the sum unless the difference is asked for.
async function compare(
  others: readonly string[],
  lane: "Sum" | "Diff" = "Sum",
): Promise<void> {
  await press(choice("time-base", "Trig"));
  await press(choice("display-mode", "Multi"));
  await showOnly(others);
  await setCompare(lane);
  await press(choice("layout", "Overlay"));
  await settle();
}

// The file's tests share one page, which an earlier one may have left frozen.
async function freeze(frozen: boolean): Promise<void> {
  const wanted = frozen ? "Frozen" : "Freeze";
  if (freezeLabel() !== wanted) {
    await userEvent.click(byId("freeze"));
  }
  await expect.poll(() => freezeLabel(), { timeout: 5000 }).toBe(wanted);
}

async function hover(on: boolean): Promise<void> {
  const toggle = byId("hover-toggle");
  if ((toggle.getAttribute("aria-pressed") === "true") !== on) {
    await userEvent.click(toggle);
  }
}

// Rests the pointer at (`x`, `y`), fractions of the trace.
function pointTo(x: number, y: number): void {
  const box = byId("trace").getBoundingClientRect();
  byId("trace").dispatchEvent(
    new PointerEvent("pointermove", {
      pointerId: 1,
      bubbles: true,
      buttons: 0,
      clientX: box.left + x * box.width,
      clientY: box.top + y * box.height,
    }),
  );
}

// The hover readout's value for the sum against the louder track, if it has that row.
function againstLouder(): HTMLElement | undefined {
  const row = [
    ...byId("hover-readout").querySelectorAll<HTMLElement>(".cursor-row"),
  ].find((line) => line.querySelector("span")?.textContent === "vs louder");
  return row?.querySelector<HTMLElement>("b") ?? undefined;
}

beforeApp(async () => {
  await startApp();
});

describe("the depth of the sum's shading", () => {
  // The mock's second kick is the kick flipped, 1.3 ms late and at 0.8 of its level: their sum
  // stays well under the kick, 8 dB at its deepest, and Preview fix lines them up so that
  // nothing cancels.
  test("stands on the sum's label where the tracks cancel, and follows Preview fix", async () => {
    await freeze(false);
    await compare(["Kick 2"]);
    await expect.poll(() => depth()?.textContent).toBe("deepest −8.0 dB");
    // In the colour that marks a problem, as the shading is.
    expect(depth()?.classList.contains("cancels")).toBe(true);

    await userEvent.click(previewFix() as HTMLElement);
    await settle();
    await expect.poll(() => depth()?.textContent).toBe("deepest —");
    expect(depth()?.classList.contains("cancels")).toBe(false);

    await userEvent.click(previewFix() as HTMLElement);
    await settle();
    await expect.poll(() => depth()?.textContent).toBe("deepest −8.0 dB");
  });

  // With Help on, the pointer resting on the figure brings up what it means: the help written
  // for the depth, not none, and not the screen's or the summing gain's.
  test("explains itself when the pointer rests on it with Help on", async () => {
    await freeze(false);
    await compare(["Kick 2"]);
    await expect.poll(() => depth()?.textContent).toMatch(/dB$/u);
    const help = byId("help");
    const wasOn = help.getAttribute("aria-pressed") === "true";
    if (!wasOn) {
      await userEvent.click(help);
    }
    try {
      const figure = depth() as HTMLElement;
      const box = figure.getBoundingClientRect();
      figure.dispatchEvent(
        new PointerEvent("pointermove", {
          pointerId: 1,
          bubbles: true,
          buttons: 0,
          clientX: box.left + box.width / 2,
          clientY: box.top + box.height / 2,
        }),
      );
      // The tip waits for the pointer to rest, and timers run late in a busy browser.
      await vi.waitFor(
        () => {
          expect(byId("help-tip").hidden).toBe(false);
          expect(byId("help-tip").textContent).toContain(
            helpTexts.sumDepth.lead,
          );
        },
        { timeout: 5000 },
      );
    } finally {
      if (!wasOn) {
        await userEvent.click(help);
      }
    }
  });

  // The hi-hats share nothing with the kick: no stretch of their sum is shaded.
  test("is a dash where nothing is shaded", async () => {
    await freeze(false);
    await compare(["Track 3"]);
    await expect.poll(() => depth()?.textContent).toBe("deepest —");
    expect(depth()?.classList.contains("cancels")).toBe(false);
  });

  // The figure's room is the same with a value as with a dash, and the longest figure there is
  // (the deepest that does not yet read as minus infinity) fits in it, so Preview fix, after it,
  // does not move with it at each refresh.
  test("takes the same room with a figure as with a dash, and the longest fits", async () => {
    await freeze(false);
    await compare(["Kick 2"]);
    await expect.poll(() => depth()?.textContent).toMatch(/dB$/u);
    const figure = depth()?.getBoundingClientRect().width ?? 0;
    expect(figure).toBeGreaterThan(0);
    await showOnly(["Track 3"]);
    await settle();
    await expect.poll(() => depth()?.textContent).toBe("deepest —");
    expect(depth()?.getBoundingClientRect().width).toBeCloseTo(figure, 0);
    // Written in for the measure: the page writes its own figure again at its next refresh.
    const node = depth() as HTMLElement;
    node.textContent = `deepest ${formatGain(gainFloorDb + 0.1)}`;
    expect(node.textContent).toMatch(/\d{3}\.\d dB$/u);
    expect(node.scrollWidth).toBeLessThanOrEqual(node.clientWidth);
    expect(node.getBoundingClientRect().width).toBeCloseTo(figure, 0);
  });

  // Nothing in the window is cut off at its smallest size: the sum's label, with the room its
  // figure holds, stays on the screen.
  test("leaves the sum's label on the screen in the smallest window", async () => {
    const { innerWidth, innerHeight } = window;
    await freeze(false);
    await compare(["Kick 2"]);
    await page.viewport(minimumEditorWidth, minimumEditorHeight);
    try {
      await settle();
      await expect.poll(() => depth()?.textContent).toMatch(/dB$/u);
      const label = depth()?.closest(".lane-label");
      expect(label).toBeDefined();
      const screen = byId("screen").getBoundingClientRect();
      for (const chip of label?.children ?? []) {
        const box = chip.getBoundingClientRect();
        expect(box.width).toBeGreaterThan(0);
        expect(box.left).toBeGreaterThanOrEqual(screen.left);
        expect(box.right).toBeLessThanOrEqual(screen.right);
        expect(box.bottom).toBeLessThanOrEqual(screen.bottom);
      }
    } finally {
      await page.viewport(innerWidth, innerHeight);
    }
  });

  // The shading is the sum's, and so is its depth: one figure on the sum's label, none on the
  // difference's, none outside Multi.
  test("shows once, and only with the sum", async () => {
    await freeze(false);
    await compare(["Kick 2"]);
    await expect.poll(() => depths()).toHaveLength(1);
    await setCompare("Diff");
    await settle();
    await expect.poll(() => depths()).toHaveLength(0);
    await setCompare("Sum");
    await settle();
    await expect.poll(() => depths()).toHaveLength(1);
    await press(choice("display-mode", "Single"));
    await settle();
    await expect.poll(() => depths()).toHaveLength(0);
  });

  // Frozen, the frame is held: the label goes on reading it, and the pointer reads the same frame.
  // At the deepest point of the shading the readout's row says what the label says, in the
  // shading's colour; outside the shading it is not marked; a track's lane has no such row.
  test("reads the same under the pointer, frozen, in the sum's lane alone", async () => {
    await freeze(false);
    await compare(["Kick 2"]);
    await expect.poll(() => depth()?.textContent).toBe("deepest −8.0 dB");
    await freeze(true);
    await settle();
    expect(depth()?.textContent).toBe("deepest −8.0 dB");

    await hover(true);
    const held = window.orizonDebug?.lastFrame as Frame;
    expect(held.mode).toBe(FrameMode.minMax);
    const found = sumCancellation(held);
    expect(found).toBeDefined();
    const middleOf = (column: number) => (column + 0.5) / held.pointCount;
    const deepest =
      found?.ratio.findIndex(
        (ratio, column) =>
          found.shaded[column] === true && ratio === found.deepest,
      ) ?? -1;
    const unshaded =
      found?.shaded.findIndex(
        (shaded, column) => !shaded && Number.isFinite(found.ratio[column]),
      ) ?? -1;
    expect(deepest).toBeGreaterThanOrEqual(0);
    expect(unshaded).toBeGreaterThanOrEqual(0);

    // The sum's lane is the lower half of the screen, the tracks' the upper.
    pointTo(middleOf(deepest), 0.75);
    expect(byId("hover-readout").textContent).toContain("Sum");
    expect(againstLouder()?.textContent).toBe("−8.0 dB");
    expect(againstLouder()?.classList.contains("cancels")).toBe(true);

    pointTo(middleOf(unshaded), 0.75);
    expect(againstLouder()?.textContent).toMatch(/dB$/u);
    expect(againstLouder()?.classList.contains("cancels")).toBe(false);

    pointTo(middleOf(deepest), 0.25);
    expect(byId("hover-readout").textContent).toContain("Kick");
    expect(againstLouder()).toBeUndefined();

    await hover(false);
    await freeze(false);
  });
});
