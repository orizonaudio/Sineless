// What lies under the pointer: the hover readout beside it, with its line and band, and the
// overlaid trace highlighted, by the lane label under the pointer or by the hover's own trace.
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import { fitCutNames } from "../components/cut-name.ts";
import { laneNameNodes } from "../components/lane-name.ts";
import { element, screenPoint } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { traceLayering } from "../render/trace-geometry.ts";
import {
  hoverReadout,
  type HoverContext,
  type HoverTrace,
} from "../view/hover.ts";
import { Inputs } from "../view/inputs.ts";
import { viewLabelId } from "../view/lane-sets.ts";
import { readoutView, viewNames } from "../view/screen-state.ts";

// The hover readout keeps this far (CSS px) from the pointer.
const hoverOffset = 14;

type Page = Pick<PageState, "store" | "shown" | "view" | "sumCancellationOf">;

export class Hover {
  private readonly page: Page;
  private readonly refresh: () => void;
  // The pointer over the traces, as fractions of the screen, for the hover readout.
  private pointer: { x: number; y: number } | undefined;
  // One overlaid trace highlighted (FR-16.4), by its lane label's id, so it names the same trace in
  // every frame: the label under the pointer, else the trace the hover readout reads; never saved.
  private labelUnderPointer: number | undefined;
  private readoutTrace: number | undefined;
  highlight: number | undefined;
  // What the hover last followed at once, and what the highlight was worked out from.
  private readonly hoverFrom = new Inputs();
  private readonly highlightFrom = new Inputs();

  // `refresh` brings the page up to date after the pointer moves.
  constructor(page: Page, refresh: () => void) {
    this.page = page;
    this.refresh = refresh;
    // The hover readout follows the pointer over the traces while no button is held.
    // A lane label under it highlights its trace (FR-16.4); the pointer is on a label or on the
    // traces, never both.
    element("screen").addEventListener("pointermove", (event) => {
      const point = screenPoint(event);
      this.pointer =
        event.buttons === 0 && event.target instanceof HTMLCanvasElement
          ? { x: point.x, y: point.y }
          : undefined;
      const chip =
        event.buttons === 0 && event.target instanceof Element
          ? event.target.closest<HTMLElement>(".lane-label > span")
          : null;
      const trace = Number(chip?.dataset["trace"]);
      this.labelUnderPointer = Number.isFinite(trace) ? trace : undefined;
      this.refresh();
    });
    for (const type of ["pointerleave", "pointerdown", "wheel"] as const) {
      element("screen").addEventListener(
        type,
        () => {
          this.pointer = undefined;
          this.labelUnderPointer = undefined;
          this.refresh();
        },
        { passive: true },
      );
    }
  }

  // The lane labels were made again: the chip under the pointer is gone, and no leave event comes
  // from it (Pointer Events 3, 4.1.3), so its highlight ends here, until the pointer moves again.
  labelsRebuilt(): void {
    this.labelUnderPointer = undefined;
  }

  // The traces as the hover readout sees them, in lane order, named.
  private hoverContext(frame: Frame): HoverContext {
    let traces: HoverTrace[];
    let overlaid = 0;
    if (frame.lanes.length > 0) {
      const styles = this.page.shown.lanes;
      traces = frame.lanes.map((values, index) => ({
        name: styles[index]?.name ?? `Track ${String(index + 1)}`,
        instance: styles[index]?.instance ?? 0,
        values,
      }));
      overlaid = this.page.shown.ownLane;
    } else {
      const source = readoutView(frame);
      traces = [];
      for (const [view, values] of frame.views) {
        if (view === source) {
          overlaid = traces.length;
        }
        traces.push({ name: viewNames[view], values });
      }
    }
    return {
      frame,
      traces,
      overlaid,
      layout: this.page.shown.layout,
      view: this.page.view,
      a4: this.page.store.number("concertPitch"),
      cancellation: () => this.page.sumCancellationOf(frame),
    };
  }

  // The overlaid trace highlighted (FR-16.4), by its label's id: the lane label under the pointer,
  // else the trace the hover readout reads; none where traceLayering highlights nothing (Stack,
  // Compare's lane, a lane of one) and none for a label with no track to name (Compare's, or a lane
  // whose set has not arrived, which the editor could not find either). The traces and the
  // editor's message follow it (refresh), live or frozen.
  showHighlight(): void {
    const frame = this.page.shown.frame;
    const labels = this.page.shown.labels;
    if (
      !this.highlightFrom.changed(
        this.labelUnderPointer,
        this.readoutTrace,
        labels,
        this.page.shown.layout,
        frame !== undefined,
        this.page.shown.compared,
      )
    ) {
      return;
    }
    const id =
      this.labelUnderPointer ??
      (this.readoutTrace === undefined
        ? undefined
        : labels[this.readoutTrace]?.id);
    const index = labels.findIndex((label) => label.id === id);
    const named = id !== undefined && (id >= 0 || id <= viewLabelId);
    this.highlight =
      frame !== undefined &&
      named &&
      traceLayering(
        labels.length,
        this.page.shown.layout,
        frame.comparison !== undefined,
        index,
      ).dimmed.includes(true)
        ? id
        : undefined;
  }

  // The highlighted trace's index in the last frame, as the page's renderer takes it.
  highlightIndex(): { highlight?: number } {
    const index = this.page.shown.labels.findIndex(
      (label) => label.id === this.highlight,
    );
    return this.highlight === undefined || index < 0
      ? {}
      : { highlight: index };
  }

  // Shows what lies under the pointer, beside it, with a line at the column or point read and a
  // band over the cycle measured; hidden while a help tooltip shows. Read again on the readout
  // schedule (`pass`), as live data changes under a resting pointer, and at once with the pointer
  // and the Hover switch.
  show(pass: boolean): void {
    const pointed = this.hoverFrom.changed(
      this.pointer,
      this.page.store.get("hoverReadout"),
    );
    if (!pass && !pointed) {
      return;
    }
    const node = element("hover-readout");
    const line = element("hover-line");
    const band = element("hover-cycle");
    const frame = this.page.shown.frame;
    const readout =
      this.page.store.get("hoverReadout") === "on" &&
      this.pointer !== undefined &&
      frame !== undefined &&
      element("help-tip").hidden
        ? hoverReadout(this.hoverContext(frame), this.pointer.x, this.pointer.y)
        : undefined;
    // Shown over the overlaid traces, the readout's trace is highlighted (FR-16.4).
    this.readoutTrace = readout?.trace;
    if (readout === undefined || this.pointer === undefined) {
      node.hidden = true;
      line.hidden = true;
      band.hidden = true;
      return;
    }
    // The marks cover the trace's lane only, in fractions of the screen as the readout gives
    // them: its size in whole pixels need not be the trace's.
    const percent = (fraction: number) => `${String(fraction * 100)}%`;
    const laneTop = percent(readout.top);
    const laneHeight = percent(readout.bottom - readout.top);
    line.style.left = percent(readout.x);
    line.style.top = laneTop;
    line.style.height = laneHeight;
    line.hidden = false;
    if (readout.cycle === undefined) {
      band.hidden = true;
    } else {
      band.style.left = percent(readout.cycle.start);
      band.style.width = percent(readout.cycle.end - readout.cycle.start);
      band.style.top = laneTop;
      band.style.height = laneHeight;
      band.hidden = false;
    }
    const title = document.createElement("strong");
    title.append(
      ...laneNameNodes(
        { name: readout.title, instance: readout.instance },
        false,
      ),
    );
    node.replaceChildren(
      title,
      ...readout.rows.map(({ label, value, warn }) => {
        const line = document.createElement("div");
        line.className = "cursor-row";
        const name = document.createElement("span");
        name.textContent = label;
        const shown = document.createElement("b");
        shown.textContent = value;
        shown.classList.toggle("cancels", warn === true);
        line.append(name, shown);
        return line;
      }),
    );
    node.hidden = false;
    fitCutNames(node);
    // Below and right of the pointer, flipped where the screen ends.
    const width = element("screen").clientWidth;
    const height = element("screen").clientHeight;
    const x = this.pointer.x * width;
    const y = this.pointer.y * height;
    const left =
      x + hoverOffset + node.offsetWidth <= width
        ? x + hoverOffset
        : x - hoverOffset - node.offsetWidth;
    const top =
      y + hoverOffset + node.offsetHeight <= height
        ? y + hoverOffset
        : y - hoverOffset - node.offsetHeight;
    // At whole pixels: the pointer comes in fractions of one, and text placed at a fraction snaps
    // to the pixel grid apart from its box, so it would step a pixel up and down as the hand moves.
    node.style.left = `${String(Math.round(Math.max(0, left)))}px`;
    node.style.top = `${String(Math.round(Math.max(0, top)))}px`;
  }
}
