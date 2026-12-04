// In Beats the bar labels are the cycle's on screen: when the sweep starts a new cycle they name
// its bars and beats, with the traces of that cycle, where the page draws the traces and where
// the editor does.
import { describe, expect, test } from "vitest";

import { musicalGrid } from "../../src/view/musical-grid.ts";
import { byId, settle, startApp } from "./harness.ts";

const shownLabels = () =>
  [...byId("labels").querySelectorAll<HTMLElement>(".axis-label")]
    .filter((label) => label.style.bottom !== "")
    .map((label) => label.firstChild?.textContent ?? "");

// The labels of the cycle the latest frame is in, as the grid names them.
function cycleLabels(): string[] {
  const frame = window.orizonDebug?.lastFrame;
  return frame === undefined
    ? []
    : musicalGrid(
        frame.cycleStart,
        frame.spanQuarterNotes,
        frame.barQuarterNotes,
        undefined,
        undefined,
        {
          time: "medium",
          division: "regular",
          widthCss: byId("screen").clientWidth,
        },
      ).labels.map((label) => label.text);
}

describe.each([
  ["the page draws the traces", {}],
  ["the editor draws the traces", { nativeTraces: true }],
] as const)("where %s", (_, world) => {
  test("the bar labels are the new cycle's once the sweep starts it", async () => {
    const app = await startApp(world);
    for (const [name, value] of Object.entries({
      timeBase: "beats",
      beatSpan: "quarterBar",
    })) {
      app.transport.send({ type: "setSetting", name, value });
    }
    await settle();
    await expect.poll(() => shownLabels().length).toBeGreaterThan(0);
    const cycles = new Set<number>();
    // Three cycles in a row, each a beat long.
    for (let cycle = 0; cycle < 3; cycle++) {
      await expect
        .poll(
          () => {
            const start = window.orizonDebug?.lastFrame?.cycleStart;
            return start !== undefined && !cycles.has(start);
          },
          { timeout: 5000 },
        )
        .toBe(true);
      cycles.add(window.orizonDebug?.lastFrame?.cycleStart ?? Number.NaN);
      // Read together: the frame's cycle and the labels on screen, once its traces are drawn.
      await expect
        .poll(
          () => JSON.stringify(shownLabels()) === JSON.stringify(cycleLabels()),
        )
        .toBe(true);
    }
  });
});
