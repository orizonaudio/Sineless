// What the macOS editor is told so that it draws the traces as this page would (AD-30): everything
// it reads besides the frame. Sent at most once per animation frame, and only when it changed.
import {
  ChannelView,
  TraceShape,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import type { TraceViewMessage } from "../../../protocol/src/messages.ts";
import { rgba, token } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { gridChoice } from "../view/grid-settings.ts";
import { Inputs } from "../view/inputs.ts";
import { viewLabelId } from "../view/lane-sets.ts";
import { cssColour, fallbackPalette, sumLaneColour } from "../view/lanes.ts";
import { viewOrder } from "../view/screen-state.ts";
import type { Rgba, TraceStyle } from "./trace-renderer.ts";

type Page = Pick<
  PageState,
  | "store"
  | "shown"
  | "laneSets"
  | "nativeTraces"
  | "sized"
  | "view"
  | "waiting"
  | "highlight"
  | "traceShape"
>;

export class TraceViewTeller {
  private readonly page: Page;
  private readonly style: TraceStyle;
  private readonly send: (message: TraceViewMessage) => void;
  private queued = false;
  private last = "";
  // What the editor was last told from.
  private from = new Inputs();

  constructor(
    page: Page,
    style: TraceStyle,
    send: (message: TraceViewMessage) => void,
  ) {
    this.page = page;
    this.style = style;
    this.send = send;
  }

  // What the editor reads besides the frame to draw the traces as this page would (message),
  // sent again when any of it has changed.
  show(): void {
    const { page } = this;
    if (
      this.from.changed(
        page.nativeTraces,
        page.view,
        page.shown.layout,
        page.traceShape,
        page.store.number("verticalScale"),
        page.waiting,
        page.highlight,
        page.sized,
        page.shown.emptyLanes,
        page.laneSets.revision,
        page.store.get("gridType"),
        page.store.get("gridDensity"),
        page.store.get("beatDivision"),
      )
    ) {
      this.queue();
    }
  }

  // Sends the trace view at the next animation frame if it changed. Native mode only.
  private queue(): void {
    if (!this.page.nativeTraces || this.queued) {
      return;
    }
    this.queued = true;
    requestAnimationFrame(() => {
      this.queued = false;
      const message = this.message();
      const text = JSON.stringify(message);
      if (text !== this.last) {
        this.last = text;
        this.send(message);
      }
      // In development the stylesheet may apply after start-up: until it has, the colours sent
      // are not the page's, and the next refresh sends them again.
      if (token("--sl-left") === "") {
        this.from = new Inputs();
      }
    });
  }

  // Everything the editor reads besides the frame to draw the traces as this page would.
  private message(): TraceViewMessage {
    const { page, style } = this;
    const colour = (value: number) => rgba(cssColour(value));
    const views = style.colors();
    const sweep = style.sweepColors();
    const white: Rgba = [1, 1, 1, 1];
    const layout = page.shown.layout;
    return {
      type: "traceView",
      viewStart: page.view.start,
      viewEnd: page.view.end,
      layout:
        (Object.keys(ViewLayout) as (keyof typeof ViewLayout)[]).find(
          (name) => ViewLayout[name] === layout,
        ) ?? "overlaid",
      traceShape:
        (Object.keys(TraceShape) as (keyof typeof TraceShape)[]).find(
          (name) => TraceShape[name] === page.traceShape,
        ) ?? "line",
      verticalScaleDb: page.store.number("verticalScale"),
      dim: page.waiting,
      highlight: this.highlightNamed(),
      lineWidth: style.lineWidthPixels,
      emptyFrameLanes: page.shown.emptyLanes,
      viewColours: viewOrder.map(
        (name) => views.get(ChannelView[name]) ?? white,
      ),
      laneSets: page.laneSets.sets().map(([laneSet, lanes]) => ({
        laneSet,
        lanes: lanes.map((lane) => ({
          id: lane.id,
          colour: colour(lane.colour),
          own: lane.own,
        })),
      })),
      fallbackColours: fallbackPalette.map(colour),
      sumColour: colour(sumLaneColour),
      screen: rgba(token("--sl-screen")),
      grid: rgba(token("--sl-grid")),
      axis: rgba(token("--sl-grid-strong")),
      cursor: sweep.cursor,
      cancellation: style.cancellationColor(),
      gained: style.differenceColors().gained,
      lost: style.differenceColors().lost,
      gridChoice: gridChoice((name) => page.store.get(name)),
    };
  }

  // The highlighted trace as the editor finds it in a frame: a view's name, or a lane's track id.
  private highlightNamed(): TraceViewMessage["highlight"] {
    const id = this.page.highlight;
    if (id === undefined) {
      return null;
    }
    if (id <= viewLabelId) {
      const view = viewOrder.find(
        (name) => ChannelView[name] === viewLabelId - id,
      );
      return view === undefined ? null : { view };
    }
    return { lane: id };
  }
}
