// The hover readout under a pointer at rest follows the audio: its level is read again as frames
// come, with no pointer event to prompt it.
import { expect, test } from "vitest";

import { byId, settle, startApp } from "./harness.ts";

test("the hover readout's level changes under a resting pointer as frames come", async () => {
  const app = await startApp();
  for (const [name, value] of Object.entries({
    timeBase: "free",
    // Short enough that each column is a part of a cycle, whose level moves as the wave rolls by.
    freeSpan: 0.1,
    viewLayout: "overlaid",
    hoverReadout: "on",
  })) {
    app.transport.send({ type: "setSetting", name, value });
  }
  await settle();
  // The pointer comes over the traces once, and stays.
  const trace = byId("trace").getBoundingClientRect();
  byId("trace").dispatchEvent(
    new PointerEvent("pointermove", {
      bubbles: true,
      buttons: 0,
      clientX: trace.left + trace.width / 2,
      clientY: trace.top + trace.height / 2,
    }),
  );
  const readout = byId("hover-readout");
  expect(readout.hidden).toBe(false);
  const first = readout.innerText;
  expect(first).not.toBe("");
  await expect.poll(() => readout.innerText, { timeout: 5000 }).not.toBe(first);
});
