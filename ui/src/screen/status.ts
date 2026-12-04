// The status bar's chips, whether the page waits for a trigger, and the Meter's sample of the
// frame: read on the readout schedule, one reading per readoutInterval, whether frames or the idle
// timer prompt it.
import { readoutIntervalSeconds } from "../../../protocol/src/limits.ts";
import { element } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { meterValuesOf, type MeterValues } from "../view/cursors.ts";
import { Inputs } from "../view/inputs.ts";
import { meterSource } from "../view/screen-state.ts";
import { shownChipCount, statusChips, type Chip } from "../view/status.ts";
import { isZoomed, zoomFactor } from "../view/zoom.ts";

export const readoutInterval = readoutIntervalSeconds * 1000; // ms, as the engine measures them.

type Page = Pick<PageState, "store" | "shown" | "view" | "panSeconds">;

export class Status {
  private readonly page: Page;
  // Whether the page waits for a trigger, which dims the traces.
  waiting = false;
  // What the Meter shows: the frame's readouts as last taken on the readout schedule, so a
  // cursor drag between two refreshes redraws the corner without refreshing them, and its Source,
  // naming the channel the levels were measured on, from the same frame.
  meter: { values: MeterValues; source: string } = {
    values: {
      peak: Number.NaN,
      truePeak: Number.NaN,
      rms: Number.NaN,
      dcOffset: Number.NaN,
      loudness: Number.NaN,
      correlation: Number.NaN,
    },
    source: meterSource(undefined),
  };
  private lastFrameTime = 0;
  // Readouts refresh on a fixed schedule of one per readoutInterval, as frames are drawn (see
  // RenderLoop), whether frames or the idle timer prompt them.
  private nextReadoutTime = -Infinity;
  private readonly chipsShown = new Inputs();

  constructor(page: Page) {
    this.page = page;
  }

  // A frame came: it ends the wait, so the traces are no longer dimmed, by the page or by an
  // editor drawing them.
  frameArrived(): void {
    this.lastFrameTime = performance.now();
    this.waiting = false;
  }

  // Whether the readouts are due on their schedule, which this then moves on: one reading per
  // readoutInterval, as frames arrive or, without frames, as the idle timer asks.
  due(): boolean {
    const now = performance.now();
    if (now < this.nextReadoutTime - 1) {
      return false;
    }
    // On schedule; more than a whole interval late, restarted from now.
    this.nextReadoutTime =
      now - this.nextReadoutTime < readoutInterval
        ? this.nextReadoutTime + readoutInterval
        : now + readoutInterval;
    return true;
  }

  // The chips, whether the page waits for a trigger, and the Meter's sample of the frame.
  sample(): void {
    const now = performance.now();
    const sinceFrame = (now - this.lastFrameTime) / 1000;
    const mode = this.page.store.get("triggerMode") as string;
    const { chips, waiting } = statusChips(
      this.page.shown.frame,
      mode,
      sinceFrame,
      this.page.panSeconds,
    );
    this.waiting = waiting;
    if (isZoomed(this.page.view)) {
      chips.push({
        text: `Zoom \u00d7${zoomFactor(this.page.view).toFixed(1)}`,
      });
    }
    if (this.chipsShown.changed(JSON.stringify(chips))) {
      this.showChips(chips);
    }
    const frame = this.page.shown.frame;
    if (frame !== undefined) {
      // Taken on the readout schedule whether or not the Meter shows, so it shows the levels at
      // once; the engine measures its other rows from the frame after it is switched on.
      this.meter = {
        values: meterValuesOf(frame),
        source: meterSource(frame),
      };
    }
  }

  // The state chips, in the status bar's fixed width. Those that don't fit fold, from the last,
  // into one "+n" chip that lists them on hover or focus; the first always stays shown. Widths
  // are read once per change of the chips, and the fold is worked out from them.
  private showChips(chips: readonly Chip[]): void {
    const host = element("chips");
    const node = (chip: Chip) => {
      const span = document.createElement("span");
      span.className = `chip ${chip.kind ?? ""}`.trim();
      span.textContent = chip.text;
      return span;
    };
    const nodes = chips.map(node);
    const more = document.createElement("button");
    more.className = "chip-more";
    more.textContent = "+9";
    host.replaceChildren(...nodes, more);
    const gap = parseFloat(getComputedStyle(host).columnGap) || 0;
    const widths = nodes.map((chip) => chip.getBoundingClientRect().width);
    const moreWidth = more.getBoundingClientRect().width;
    const shown = shownChipCount(widths, gap, moreWidth, host.clientWidth);
    if (shown === nodes.length) {
      more.remove();
      return;
    }
    const folded = chips.slice(shown);
    const list = document.createElement("span");
    list.className = "chip-list";
    list.replaceChildren(...folded.map(node));
    more.replaceChildren(`+${String(folded.length)}`, list);
    more.setAttribute(
      "aria-label",
      `${String(folded.length)} more: ${folded.map((chip) => chip.text).join(", ")}`,
    );
    host.replaceChildren(...nodes.slice(0, shown), more);
  }
}
