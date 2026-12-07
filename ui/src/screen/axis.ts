// The grid under the traces, where the page draws it, the level and time labels, and the trigger
// line. Each is drawn again when something it reads has changed (show), as the other parts the
// refresh runs.
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import { element, token } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { amplitudeLabels, timeLabels } from "../view/axis-labels.ts";
import { drawGrid, gridColumns } from "../view/grid.ts";
import {
  drawsLabels,
  gridChoice,
  type GridChoice,
} from "../view/grid-settings.ts";
import { secondsFromSamples } from "../view/hover.ts";
import { Inputs } from "../view/inputs.ts";
import { musicalGrid } from "../view/musical-grid.ts";
import { toScreen } from "../view/zoom.ts";

type Page = Pick<
  PageState,
  "store" | "shown" | "view" | "nativeTraces" | "sized" | "fonts" | "palette"
>;

export class Axis {
  private readonly page: Page;
  // What the grid was last drawn from, and what the labels and the trigger line were last
  // placed from.
  private readonly gridFrom = new Inputs();
  private readonly labelsFrom = new Inputs();
  // The span in seconds the time labels were last placed for.
  private labelledSpan = 0;
  // The trigger point the time labels were last placed for.
  private labelledZero = Number.NaN;
  // The cycle of the sweep last drawn, and how many it has started: Beats' lines and labels are
  // laid out from the cycle, taken when its first frame is drawn (sweep).
  private readonly cycleShown = new Inputs();
  private cycles = 0;

  constructor(page: Page) {
    this.page = page;
  }

  // The grid, and the labels with the trigger line, each drawn again when something it reads has
  // changed. The grid: who draws it; the grid's settings; the lanes; Beats' layout; the size (a
  // sized canvas is a cleared one) and the colours. The labels and the line: the same but the
  // colours, and the time base's span and trigger point, whether the sweep runs free, the level
  // scale, and the fonts they are measured in.
  show(): void {
    const { page } = this;
    const { shown } = page;
    const grid = this.gridChoice();
    const lanes = shown.screenLanes.length;
    // What Beats' lines and labels are laid out from besides the grid's settings (musicalLayout).
    // The cycle's numbers are the frame's, but a new cycle counts from the draw of its first
    // frame, so that the grid changes with the traces and not a tick before them.
    const musical = [
      page.store.get("timeBase"),
      shown.synced,
      shown.noTempo,
      this.cycles,
      page.view,
      page.sized,
    ];
    if (
      this.gridFrom.changed(
        page.nativeTraces,
        grid.type,
        grid.time,
        grid.division,
        lanes,
        ...musical,
        page.palette,
      )
    ) {
      this.drawGrid();
    }
    const changed = this.labelsFrom.changed(
      shown.freeRunning,
      grid.type,
      grid.time,
      grid.division,
      page.store.number("verticalScale"),
      lanes,
      ...musical,
      page.fonts,
    );
    if (changed || this.spanMoved() || this.triggerPointMoved()) {
      this.placeLabels();
    }
  }

  private beatsMode(): boolean {
    return this.page.store.get("timeBase") === "beats";
  }

  // The grid the screen draws, the same in every time base.
  private gridChoice(): GridChoice {
    return gridChoice((name) => this.page.store.get(name));
  }

  // The musical grid of the last synced frame, when in Beats mode.
  private musicalLayout(): ReturnType<typeof musicalGrid> | undefined {
    const frame = this.page.shown.frame;
    if (!this.beatsMode() || frame?.synced !== true || frame.noTempo) {
      return undefined;
    }
    const grid = this.gridChoice();
    const covered = frame.viewEnd - frame.viewStart;
    const spanSeconds = covered > 0 ? secondsFromSamples(frame) : 0;
    return musicalGrid(
      frame.cycleStart,
      frame.spanQuarterNotes,
      frame.barQuarterNotes,
      this.page.view,
      frame.spanQuarterNotes > 0 && spanSeconds > 0
        ? {
            cycleSeconds: frame.cycleSeconds,
            secondsPerQuarter: spanSeconds / frame.spanQuarterNotes,
          }
        : undefined,
      {
        time: grid.time,
        division: grid.division,
        widthCss: element("screen").clientWidth,
      },
    );
  }

  private drawGrid(): void {
    // In native mode the editor draws the grid with the traces.
    if (this.page.nativeTraces) {
      return;
    }
    const grid = this.gridChoice();
    drawGrid(
      element("grid") as HTMLCanvasElement,
      this.page.shown.screenLanes.length,
      { grid: token("--sl-grid"), axis: token("--sl-grid-strong") },
      {
        type: grid.type,
        level: grid.level,
        columns: gridColumns[grid.time],
        verticalLines: this.musicalLayout()?.lines,
      },
    );
  }

  // A frame was drawn: when it starts a new cycle of a tempo-synced sweep, the grid and the bar
  // labels are the new cycle's from here. The playhead itself is drawn with the traces.
  sweep(frame: Frame): void {
    if (!frame.synced || frame.cursor === undefined) {
      return;
    }
    if (
      this.cycleShown.changed(
        frame.cycleStart,
        frame.spanQuarterNotes,
        frame.barQuarterNotes,
        // To the millisecond: the clock's own rounding must not start a cycle.
        frame.cycleSeconds.toFixed(3),
      )
    ) {
      this.cycles++;
      this.show();
    }
  }

  // Whether the span moved since the labels were placed: a limited span labels the axis anew; a
  // change below what the labels show does not.
  private spanMoved(): boolean {
    return (
      Math.abs(this.page.shown.spanSeconds - this.labelledSpan) >
      1e-3 * this.labelledSpan
    );
  }

  // Whether the trigger point moved since the labels were placed: by more than float rounding,
  // which would otherwise place them again on every frame.
  private triggerPointMoved(): boolean {
    const zero = this.page.shown.triggerPoint;
    return (
      Number.isNaN(zero) !== Number.isNaN(this.labelledZero) ||
      Math.abs(zero - this.labelledZero) > 1e-6
    );
  }

  // Leaves out the level labels that reach into the band the time labels take at the bottom, the
  // screen's full width, so that the first time label can sit at its line on the left edge. With no
  // time labels there is no band. All boxes are read before any label is removed: one layout.
  private dropLevelsInTimeBand(
    levels: readonly HTMLElement[],
    times: readonly HTMLElement[],
  ): void {
    if (times.length === 0) {
      return;
    }
    const bandTop = Math.min(
      ...times.map((node) => node.getBoundingClientRect().top),
    );
    const inBand = levels.filter(
      (node) => node.getBoundingClientRect().bottom > bandTop,
    );
    for (const node of inBand) {
      node.remove();
    }
  }

  private placeLabels(): void {
    const container = element("labels");
    const height = element("screen").clientHeight;
    const width = element("screen").clientWidth;
    const span = this.page.shown.spanSeconds;
    const zero = this.page.shown.triggerPoint;
    this.labelledSpan = span;
    this.labelledZero = zero;
    const free = this.page.shown.freeRunning;
    const grid = this.gridChoice();
    // None places no label; the trigger line below stays in every type.
    const labelled = drawsLabels(grid.type);
    const levels: HTMLElement[] = [];
    for (const label of labelled
      ? amplitudeLabels(
          this.page.store.number("verticalScale"),
          this.page.shown.screenLanes.length,
          height,
          grid.level,
        )
      : []) {
      const node = document.createElement("div");
      node.className = "axis-label";
      node.textContent = label.text;
      // Clear of the trigger level marker, which sits on the left edge.
      node.style.left = "13px";
      node.style.top = `${String(Math.min(height - 14, Math.max(2, label.position * height - 6)))}px`;
      levels.push(node);
    }
    // Beats without the host's tempo: no positions to label.
    const untimed = this.beatsMode() && this.page.shown.noTempo;
    const times: HTMLElement[] = [];
    for (const label of labelled
      ? (this.musicalLayout()?.labels ??
        (untimed ? [] : timeLabels(span, free, this.page.view, zero)))
      : []) {
      const node = document.createElement("div");
      node.className = "axis-label";
      node.textContent = label.text;
      if (label.detail !== undefined) {
        const detail = document.createElement("span");
        detail.className = "axis-detail";
        detail.textContent = label.detail;
        node.append(detail);
      }
      node.style.left = `${String(label.position * width + 4)}px`;
      node.style.bottom = "3px";
      times.push(node);
    }
    container.replaceChildren(...levels, ...times);
    this.dropLevelsInTimeBand(levels, times);
    const triggerLine = element("trigger-line");
    const triggerX = toScreen(this.page.view, zero);
    triggerLine.style.left = `${String(triggerX * 100)}%`;
    triggerLine.hidden =
      free ||
      this.beatsMode() ||
      !Number.isFinite(triggerX) ||
      triggerX < 0 ||
      triggerX > 1;
  }
}
