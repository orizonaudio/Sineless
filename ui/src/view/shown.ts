// What the frame on screen says, in one place: which mode it shows, the traces and lanes it draws,
// the channel its readouts measured and its trigger read, its times. The page shows what the frame
// carries, and where a frame says nothing (none has come yet, or it draws no views) the settings
// asked for stand in for it: here and nowhere else, by name (`Asked`).
//
// The questions that sound alike stay apart, each as the page asks it today:
// - `single`: the frame is a Single frame (it carries no lane set). False before any frame.
// - `laned`: the frame draws lanes. Not the same as `!single`: a Multi frame with no tempo draws
//   none.
// - which mode the settings ask for is not here at all: it is the displayMode setting's.
import {
  ChannelView,
  type CompareLane,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import {
  screenLanes,
  traceLanes,
  type Lane,
} from "../render/trace-geometry.ts";
import type { TimeBaseName } from "./grid-settings.ts";
import type { LabelStyle, LaneSets } from "./lane-sets.ts";
import type { LaneStyle } from "./lanes.ts";
import { readoutView, viewOrder, type ViewName } from "./screen-state.ts";

// The settings that stand in where a frame says nothing, and the layout, which no frame carries.
export interface Asked {
  // The views asked for, as Single's Channels list ticks them, in the views' order.
  readonly channelViews: readonly ViewName[];
  readonly triggerSource: ViewName;
  readonly timeBase: TimeBaseName;
  readonly triggerSpan: number;
  readonly freeSpan: number;
  readonly triggerPosition: number;
  readonly viewLayout: ViewLayout;
}

export interface Shown {
  // The latest frame, for what reads its samples (the hover, snapping, the readouts).
  readonly frame: Frame | undefined;
  readonly single: boolean;
  readonly laned: boolean;
  // Whether the frame is a Compare frame, whose lane has a place of its own (FR-15.1), and which
  // lane it carries.
  readonly compared: boolean;
  readonly compareLane: CompareLane | undefined;
  // The views the engine draws: those in the frame (a mono track's L alone, whatever was asked
  // for), or those asked for until a frame says; and the frame's own, as bits (none before one).
  readonly views: readonly ViewName[];
  readonly viewsMask: number;
  // The traces the frame draws, which the lanes are laid out for: its lanes, its views, or, with
  // neither, the lanes an empty frame takes.
  readonly traceCount: number;
  // The lanes for a frame that carries no views and no lanes (no tempo, before the first frame):
  // one per view asked for when stacked. The editor's native grid lays such a frame out the same.
  readonly emptyLanes: number;
  readonly layout: ViewLayout;
  // The lanes on the screen, which the grid, level labels and level cursors follow, and each
  // trace's lane.
  readonly screenLanes: readonly Lane[];
  readonly traceLanes: readonly Lane[];
  // The names and colours of a multi-track frame's lanes, and what the lane labels name.
  readonly lanes: readonly LaneStyle[];
  readonly labels: readonly LabelStyle[];
  // This track's lane among them: its index, 0 where there is none, and its style.
  readonly ownLane: number;
  readonly ownStyle: LaneStyle | undefined;
  // The channel the Meter, snapping and the overlaid hover read (DESIGN.md 1.2.1), as the frame
  // names it: in Single only, once a Single frame has come.
  readonly readChannel: ViewName | undefined;
  // The view the trigger reads: the one a Single frame names; before any Single frame, the
  // setting.
  readonly triggerView: ViewName;
  readonly freeRunning: boolean;
  readonly synced: boolean;
  readonly noTempo: boolean;
  readonly frozen: boolean;
  readonly panReach: number;
  readonly sampleRate: number;
  // The time the whole screen width shows in Trigger or Free, as the engine says: the span, or
  // what is kept of it when limited. The time base's span setting until such a frame comes.
  readonly spanSeconds: number;
  // The samples the whole span holds, as the frame's part of it says: 0 before any frame; not a
  // number a caller can use for a frame that covers nothing, which each caller checks for itself.
  readonly samplesSpan: number;
  // Where time zero sits across the span, as the engine placed it: the trigger point. The
  // Position setting until a frame comes; NaN while running free or in Beats.
  readonly triggerPoint: number;
}

function sameNames(
  first: readonly ViewName[],
  second: readonly ViewName[],
): boolean {
  return (
    first.length === second.length &&
    first.every((name, index) => name === second[index])
  );
}

// What `frame` says, with `asked` where it says nothing. `before` is the answer for the frame
// before: its arrays are given again while what they were made from is unchanged (the views
// drawn; the count of traces, the layout and Compare; the lanes), so that a frame which changes
// none of it does not look like a change to what compares them.
export function shownOf(
  frame: Frame | undefined,
  laneSets: LaneSets,
  asked: Asked,
  before?: Shown,
): Shown {
  const laneCount = frame?.lanes.length ?? 0;
  const viewCount = frame?.views.size ?? 0;
  const drawn =
    frame !== undefined && viewCount > 0
      ? viewOrder.filter((name) => frame.views.has(ChannelView[name]))
      : asked.channelViews;
  const views =
    before !== undefined && sameNames(before.views, drawn)
      ? before.views
      : drawn;
  let viewsMask = 0;
  for (const view of frame?.views.keys() ?? []) {
    viewsMask |= 1 << view;
  }
  const layout = asked.viewLayout;
  const emptyLanes =
    layout === ViewLayout.stacked ? Math.max(1, asked.channelViews.length) : 1;
  const traceCount =
    laneCount > 0
      ? laneCount
      : viewCount > 0
        ? Math.max(1, views.length)
        : emptyLanes;
  const compared = frame?.comparison !== undefined;
  const sameLanes =
    before?.traceCount === traceCount &&
    before.layout === layout &&
    before.compared === compared;
  const lanes = laneSets.lanesOf(frame);
  const own = lanes.findIndex((lane) => lane.own);
  const single = frame !== undefined && frame.laneSet === 0;
  return {
    frame,
    single,
    laned: laneCount > 0,
    compared,
    compareLane: frame?.comparison?.lane,
    views,
    viewsMask,
    traceCount,
    emptyLanes,
    layout,
    screenLanes: sameLanes
      ? before.screenLanes
      : screenLanes(traceCount, layout, compared),
    traceLanes: sameLanes
      ? before.traceLanes
      : traceLanes(traceCount, layout, compared),
    lanes,
    labels: laneSets.labelsOf(frame),
    ownLane: Math.max(0, own),
    ownStyle: lanes[own],
    readChannel: single ? viewOrder[readoutView(frame)] : undefined,
    triggerView: single ? viewOrder[frame.triggerView] : asked.triggerSource,
    freeRunning: frame?.freeRunning === true,
    synced: frame?.synced === true,
    noTempo: frame?.noTempo === true,
    frozen: frame?.frozen === true,
    panReach: frame?.panReach ?? 0,
    sampleRate: frame?.sampleRate ?? 0,
    spanSeconds:
      frame !== undefined && !frame.synced && frame.spanSeconds > 0
        ? frame.spanSeconds
        : asked.timeBase === "free"
          ? asked.freeSpan
          : asked.triggerSpan,
    samplesSpan:
      frame === undefined
        ? 0
        : frame.visibleSamples / (frame.viewEnd - frame.viewStart),
    triggerPoint:
      frame === undefined
        ? asked.triggerPosition
        : (frame.triggerPosition ?? Number.NaN),
  };
}
