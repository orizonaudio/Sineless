// The fields of a frame's header that the protocol marks as moving with every frame (frame.ts,
// everyFrame): where the editor draws the traces itself (macOS, AD-30) it hands the page a copy
// of a frame only as the page needs one, and a change in these fields alone is no reason to. That
// holds only while nothing the page shows follows them at once: its labels, lane labels, trigger
// marker, Freeze button and chips are the same after a frame that differs in one of them alone.
// A page that came to follow such a field per frame would lag the traces there, and fails here.
import { describe, expect, test } from "vitest";

import { frameHeader, type FieldLayout } from "../../../protocol/src/frame.ts";
import { MockTransport } from "../../src/bridge/mock-transport.ts";
import {
  byId,
  frame as animationFrame,
  inTimeBase,
  settle,
  spanFieldOf,
  startApp,
} from "./harness.ts";

// A back end whose frames the test can read and whose page it can hand a frame of its own.
class Reachable extends MockTransport {
  last: ArrayBuffer | undefined;
  give: (frame: ArrayBuffer) => void = () => undefined;
  override onFrame(handler: (frame: ArrayBuffer) => void): void {
    this.give = handler;
    super.onFrame((frame) => {
      this.last = frame.slice(0);
      handler(frame);
    });
  }
}

// What the page shows of a frame's structure, as its markup.
const structure = () => ({
  labels: byId("labels").innerHTML,
  laneLabels: byId("lane-labels").innerHTML,
  triggerMarker: byId("trigger-marker").outerHTML,
  freeze: byId("freeze").outerHTML,
  chips: byId("chips").innerHTML,
});

// The frame with another value in `field`, within what the field holds while a display runs
// (fractions, 0 to 1); undefined where the field holds no position (a negative one: no playhead
// outside a tempo-synced sweep), which is nothing that moves.
function moved(
  frame: ArrayBuffer,
  field: FieldLayout,
): ArrayBuffer | undefined {
  const out = frame.slice(0);
  const view = new DataView(out);
  const wide = field.type === "f64";
  if (!wide && field.type !== "f32") {
    throw new Error(`No way to move a field of type ${field.type}`);
  }
  const value = wide
    ? view.getFloat64(field.offset, true)
    : view.getFloat32(field.offset, true);
  if (!(value >= 0)) {
    return undefined;
  }
  const other = (value + 0.37) % 1;
  if (wide) {
    view.setFloat64(field.offset, other, true);
  } else {
    view.setFloat32(field.offset, other, true);
  }
  return out;
}

// Long enough for the page to draw a frame it was handed, with none coming from the back end:
// its draw loop holds a frame for a few display ticks at most.
async function drawn(): Promise<void> {
  for (let tick = 0; tick < 6; tick++) {
    await animationFrame("a tick for the page to draw in");
  }
}

const marked = frameHeader.fields.filter((field) => field.everyFrame);
const cases = marked.flatMap((field) =>
  Object.keys(spanFieldOf).map((timeBase) => ({
    field,
    name: field.name,
    timeBase,
  })),
);

describe("a field that moves with every frame", () => {
  test("is marked at all", () => {
    expect(marked.length).toBeGreaterThan(0);
  });

  test.for(cases)(
    "$name changes nothing the page follows at once, in $timeBase",
    async ({ field, timeBase }, context) => {
      const transport = new Reachable();
      const started = await startApp({}, transport);
      await inTimeBase(timeBase);
      await settle();
      started.holdFrames(true);
      await drawn();
      const frame = transport.last;
      if (frame === undefined) {
        throw new Error("The page was sent no frame");
      }
      // The page shows this frame, and no other comes.
      transport.give(frame.slice(0));
      await drawn();
      const before = structure();
      const other = moved(frame, field);
      if (other === undefined) {
        context.skip(`${field.name} holds no position in ${timeBase}`);
        return;
      }
      expect(new Uint8Array(other)).not.toEqual(new Uint8Array(frame));
      transport.give(other);
      expect(structure()).toEqual(before);
      await drawn();
      expect(structure()).toEqual(before);
    },
  );
});
