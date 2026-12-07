// Where traces sit on the screen: span positions of a frame's points, the lanes of stacked views,
// the vertical scale, and the cancellation shading of Compare frames as clip-space triangles
// (x, y pairs; 6 per quad). Pure functions, unit-tested without a GPU; the traces themselves are
// built by the renderer's shaders on the same rules.
import {
  CompareLane,
  FrameMode,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import {
  cancellationBridgedPoints,
  cancellationDb,
  cancellationQuietShare,
  cancellationWindowSeconds,
} from "../../../protocol/src/limits.ts";
import { fullView, type ViewWindow } from "../view/zoom.ts";

export interface TraceLayout {
  readonly layout: ViewLayout;
  // The part of the frame on screen; the whole frame when absent.
  readonly view?: ViewWindow;
}

// Span position (0 to 1) of a min/max column edge or a raw point. A frame covers the part
// viewStart to viewEnd of the span; one rendered for an older view is thereby stretched
// into place until a frame for the current view arrives.
export function columnPosition(frame: Frame, column: number): number {
  return (
    frame.viewStart +
    (column / frame.pointCount) * (frame.viewEnd - frame.viewStart)
  );
}

// Raw point k sits k / pointsPerSample samples after the first sample, which is startFraction
// of a sample before the covered part's start.
export function pointPosition(frame: Frame, index: number): number {
  if (frame.visibleSamples <= 0) {
    return (
      frame.viewStart +
      (index / frame.pointCount) * (frame.viewEnd - frame.viewStart)
    );
  }
  return (
    frame.viewStart +
    ((index / frame.pointsPerSample - frame.startFraction) /
      frame.visibleSamples) *
      (frame.viewEnd - frame.viewStart)
  );
}

function screenX(frameFraction: number, view: ViewWindow): number {
  return -1 + (2 * (frameFraction - view.start)) / (view.end - view.start);
}

// Vertical placement of one lane, in clip space.
export interface Lane {
  readonly center: number; // Clip space.
  readonly halfHeight: number;
}

// `count` equal lanes from the top of the screen.
function equalLanes(count: number): Lane[] {
  const halfHeight = 1 / count;
  return Array.from({ length: count }, (_, index) => ({
    center: 1 - halfHeight * (2 * index + 1),
    halfHeight,
  }));
}

// The one place that decides how a frame's `count` traces are laid out (FR-5, FR-14.2,
// FR-15.1). `compared`: the frame is a Compare frame, whose last trace is Compare's lane.
//
// The lanes on screen, from the top: stacked, one per trace; overlaid, one for all, and with a
// Compare frame a second, below it, for Compare's lane, which is never overlaid on the tracks
// (FR-15.1), so that the sum is not drawn over them nor the difference's parts under them.
export function screenLanes(
  count: number,
  layout: ViewLayout,
  compared: boolean,
): Lane[] {
  if (layout === ViewLayout.stacked) {
    return equalLanes(Math.max(count, 1));
  }
  return equalLanes(compared && count > 1 ? 2 : 1);
}

// Which of screenLanes' lanes the trace at `index` sits in.
export function screenLaneOf(
  count: number,
  layout: ViewLayout,
  compared: boolean,
  index: number,
): number {
  if (layout === ViewLayout.stacked) {
    return index;
  }
  return compared && count > 1 && index === count - 1 ? 1 : 0;
}

// The lane each of the `count` traces is drawn in, in the frame's order.
export function traceLanes(
  count: number,
  layout: ViewLayout,
  compared: boolean,
): Lane[] {
  const screen = screenLanes(count, layout, compared);
  return Array.from(
    { length: count },
    (_, index) =>
      screen[screenLaneOf(count, layout, compared, index)] ?? {
        center: 0,
        halfHeight: 1,
      },
  );
}

// The screen lane under `y` (0 at the top of the screen, 1 at the bottom); above or below the
// screen, the nearest.
export function screenLaneAt(
  count: number,
  layout: ViewLayout,
  compared: boolean,
  y: number,
): number {
  const screen = screenLanes(count, layout, compared);
  const clip = 1 - 2 * y;
  const found = screen.findIndex(
    (lane) => Math.abs(clip - lane.center) <= lane.halfHeight,
  );
  return found < 0 ? (clip > 0 ? 0 : screen.length - 1) : found;
}

// The trace that what is in screen lane `lane` reads (the hover, the cursors' snapping): the one
// trace a lane holds, or, in a lane the tracks share, `overlaid`, the trace the readouts read.
export function traceInScreenLane(
  count: number,
  layout: ViewLayout,
  compared: boolean,
  lane: number,
  overlaid: number,
): number {
  const held = Array.from({ length: count }, (_, index) => index).filter(
    (index) => screenLaneOf(count, layout, compared, index) === lane,
  );
  return held.length === 1
    ? (held[0] ?? overlaid)
    : Math.min(Math.max(overlaid, 0), Math.max(count - 1, 0));
}

// How the `count` traces are layered over the screen (FR-5, FR-16.4): the order, later over
// earlier; which are dimmed; which are translucent. A trace sharing its lane with another is drawn
// translucent (overlaidTraceAlpha), so the one behind shows through; one alone in its lane, as
// every stacked trace and Compare's lane are, has nothing behind it but the screen and is opaque.
// With `trace` highlighted, only overlaid and only in a lane it shares with another (so never
// Compare's lane, which holds Compare's alone), it is drawn last, in front and opaque, and the
// others of its lane are dimmed (highlightOthersAlpha); Compare's lane is left as is. Otherwise
// every trace in order, none dimmed.
export function traceLayering(
  count: number,
  layout: ViewLayout,
  compared: boolean,
  trace: number | undefined,
): { order: number[]; dimmed: boolean[]; translucent: boolean[] } {
  const indices = Array.from({ length: count }, (_, index) => index);
  const laneOf = indices.map((index) =>
    screenLaneOf(count, layout, compared, index),
  );
  const translucent = indices.map(
    (index) => laneOf.filter((lane) => lane === laneOf[index]).length > 1,
  );
  const plain = {
    order: indices,
    dimmed: indices.map(() => false),
    translucent,
  };
  if (
    layout !== ViewLayout.overlaid ||
    trace === undefined ||
    !Number.isInteger(trace) ||
    trace < 0 ||
    trace >= count ||
    translucent[trace] !== true
  ) {
    return plain;
  }
  return {
    order: [...indices.filter((index) => index !== trace), trace],
    dimmed: indices.map(
      (index) => index !== trace && laneOf[index] === laneOf[trace],
    ),
    translucent: translucent.map((shares, index) => shares && index !== trace),
  };
}

export function fullScale(verticalScaleDb: number): number {
  return 10 ** (verticalScaleDb / 20);
}

// Each trace's coverage goes to one channel of an offscreen target: four channels a target, and
// four targets, so this many traces are layered over the screen in one pass: every frame's, since
// it is at least maxLanes.
export const coverageAttachments = 4;
export const tracesPerPass = coverageAttachments * 4;

// The targets `traces` traces use, from the first.
export function coverageTargets(traces: number): number {
  return Math.ceil(traces / 4);
}

// Where the trace at `index` writes its coverage.
export function coverageSlot(index: number): {
  readonly attachment: number;
  readonly channel: number;
} {
  return { attachment: Math.floor(index / 4), channel: index % 4 };
}

// The playhead's edges in clip space, at a position 0 to 1 across a screen widthPixels device
// pixels wide. A line straddling pixels is antialiased dimmer and wider by an amount that changes
// with its subpixel position, so a moving one flickers: its edges sit on whole device pixels, and
// it is one CSS pixel wide snapped as CSS snaps a border (at least one device pixel, else rounded
// down). At the screen's edges it stays centred on its position, and the screen clips it.
export function playheadEdges(
  position: number,
  widthPixels: number,
  pixelRatio: number,
): { readonly left: number; readonly right: number } {
  const width = Math.max(1, Math.floor(pixelRatio));
  const left = Math.round(position * widthPixels - width / 2);
  const clip = (pixels: number) => -1 + (2 * pixels) / widthPixels;
  return { left: clip(left), right: clip(left + width) };
}

function pushQuad(
  out: number[],
  x0: number,
  y0: number,
  x1: number,
  y1: number,
  x2: number,
  y2: number,
  x3: number,
  y3: number,
): void {
  // Two triangles: (0, 1, 2) and (2, 1, 3).
  out.push(x0, y0, x1, y1, x2, y2, x2, y2, x1, y1, x3, y3);
}

// Compare frames hold the tracks shown and then their sum. Where the sum's level falls
// cancellationDb below the louder track's, they cancel strongly: these spans of the sum's lane, as
// quads. Every lane before the sum's is a track summed. The rule and
// its numbers are in protocol/src/limits.ts; the macOS editor draws the same shading.
const cancellationRatio = 10 ** (cancellationDb / 20);
const quietRatio = cancellationQuietShare;
const bridgedGap = cancellationBridgedPoints;

// Half the window in whole points of the frame, a window longer than the frame being the frame: a
// second holds the frame's rate of samples, each a column's share of a min/max frame (which shows
// more samples than it has columns) or pointsPerSample raw points.
function cancellationReach(frame: Frame): number {
  const pointsPerSecond =
    frame.mode === FrameMode.minMax
      ? (frame.sampleRate * frame.pointCount) / frame.visibleSamples
      : frame.sampleRate * frame.pointsPerSample;
  const reach = Math.floor((cancellationWindowSeconds / 2) * pointsPerSecond);
  return reach < frame.pointCount ? reach : frame.pointCount;
}

// At each point, the value within `reach` points either side that `first` puts before every other
// (the largest, or the smallest), in one pass: a queue of indices whose values fall back from its
// front in that order, so the front is the window's.
function windowed(
  values: Float32Array,
  reach: number,
  first: (value: number, other: number) => boolean,
): Float32Array {
  const out = new Float32Array(values.length);
  const window = new Int32Array(values.length);
  const at = (index: number) => values[index] ?? 0;
  let front = 0;
  let back = 0; // The queue is window[front, back).
  let next = 0; // The next point to enter the window.
  for (let point = 0; point < values.length; point++) {
    const to = Math.min(values.length - 1, point + reach);
    for (; next <= to; next++) {
      while (back > front && first(at(next), at(window[back - 1] ?? 0))) {
        back--;
      }
      window[back++] = next;
    }
    while ((window[front] ?? 0) + reach < point) {
      front++;
    }
    out[point] = at(window[front] ?? 0);
  }
  return out;
}

// The level cancellationBands compares at each point of a trace (editor/src/TraceGeometry.cpp,
// cancellationLevels): the peak the trace reaches in every window that holds the point. The
// largest finite peak within the reach either side (a peak that is not finite, from a broken signal
// upstream, counts as silence there), then the smallest of those within the reach either side: a
// dip counts only if it lasts a window, a peak however short it is, and nothing reaches past
// where the trace's audio starts or stops. NaN where the point's own peak is not finite. Each pass
// costs what the points cost, whatever the reach.
export function cancellationLevels(
  frame: Frame,
  values: Float32Array,
): Float32Array {
  const peaks = new Float32Array(frame.pointCount);
  const finite = new Float32Array(frame.pointCount);
  for (let point = 0; point < frame.pointCount; point++) {
    const peak =
      frame.mode === FrameMode.minMax
        ? Math.max(
            Math.abs(values[point * 2] ?? 0),
            Math.abs(values[point * 2 + 1] ?? 0),
          )
        : Math.abs(values[point] ?? 0);
    peaks[point] = peak;
    finite[point] = Number.isFinite(peak) ? peak : 0;
  }
  const reach = cancellationReach(frame);
  const largest = windowed(finite, reach, (value, other) => value >= other);
  const levels = windowed(largest, reach, (value, other) => value <= other);
  for (let point = 0; point < frame.pointCount; point++) {
    if (!Number.isFinite(peaks[point])) {
      levels[point] = Number.NaN;
    }
  }
  return levels;
}

// What Compare's sum cancels, point by point: the one answer the shading (cancellationBands), the
// sum's label and the hover readout all read, so a figure never disagrees with the shading.
export interface SumCancellation {
  // The sum's level over the louder track's (linear; the levels are cancellationLevels', peaks
  // over the shading's window, so 1 is the louder track alone and not "harmless": unrelated
  // tracks peak above it). NaN where a level is not finite or the louder track's is at or under
  // the quiet limit: nothing to judge there.
  readonly ratio: Float64Array;
  // Whether the shading marks the point, bridged gaps included.
  readonly shaded: readonly boolean[];
  // The least ratio among the points that cancel, those only bridged apart (a quiet or unmeasured
  // point inside a gap says nothing of how deep the stretch is); NaN when none cancels.
  readonly deepest: number;
}

// Undefined for a frame with no sum to judge: no comparison, the difference showing, or fewer
// than two tracks.
export function sumCancellation(frame: Frame): SumCancellation | undefined {
  const sum = frame.lanes.at(-1);
  const tracks = frame.lanes.slice(0, -1);
  // Whether the tracks are related is not asked: that says whether one shift or flip would fix
  // them, which Preview fix needs; whether their sum falls is a matter of the audio in that
  // stretch (a kick against a bass matches nowhere clearly, and cancels all the same).
  // The difference is not a sum: where it falls below a track, the tracks agree, which is the
  // point of it, not a problem to mark.
  if (
    frame.comparison === undefined ||
    frame.comparison.lane === CompareLane.difference ||
    !sum ||
    tracks.length < 2
  ) {
    return undefined;
  }
  const levelSum = cancellationLevels(frame, sum);
  const louder = new Float32Array(frame.pointCount);
  for (const track of tracks) {
    cancellationLevels(frame, track).forEach((level, point) => {
      louder[point] = Math.max(louder[point] ?? 0, level);
    });
  }
  // A point where a track or the sum is not finite is measured around, as the engine measures
  // the gains: it cancels nothing, and a short gap it leaves is bridged below.
  const measured = (point: number) =>
    Number.isFinite(louder[point]) && Number.isFinite(levelSum[point]);
  // Quiet stretches (more than about 26 dB below the loudest moment) cancel nothing audible.
  const audible =
    quietRatio *
    Math.max(0, ...louder.filter((level) => Number.isFinite(level)));
  const ratio = new Float64Array(frame.pointCount);
  const shaded: boolean[] = [];
  let deepest = Number.NaN;
  louder.forEach((level, point) => {
    const sumLevel = levelSum[point] ?? 0;
    const judged = measured(point) && level > audible;
    const share = judged ? sumLevel / level : Number.NaN;
    ratio[point] = share;
    const cancels = judged && sumLevel < cancellationRatio * level;
    shaded.push(cancels);
    if (cancels && (Number.isNaN(deepest) || share < deepest)) {
      deepest = share;
    }
  });
  // Short gaps inside a cancelling stretch belong to it: of columns, or of samples, whatever the
  // points drawn between them.
  const bridged = bridgedGap * frame.pointsPerSample;
  for (let point = 1; point < shaded.length; point++) {
    if (shaded[point] === true || shaded[point - 1] !== true) {
      continue;
    }
    const resume = shaded.indexOf(true, point);
    if (resume > point && resume - point <= bridged) {
      shaded.fill(true, point, resume);
    }
  }
  return { ratio, shaded, deepest };
}

export function cancellationBands(
  frame: Frame,
  layout: TraceLayout,
): Float32Array {
  const cancelling = sumCancellation(frame)?.shaded;
  if (cancelling === undefined) {
    return new Float32Array();
  }
  const count = frame.lanes.length;
  const lane = traceLanes(count, layout.layout, true)[count - 1] ?? {
    center: 0,
    halfHeight: 1,
  };
  const view = layout.view ?? fullView;
  const position = (point: number) =>
    frame.mode === FrameMode.minMax
      ? columnPosition(frame, point)
      : pointPosition(frame, point);
  const out: number[] = [];
  const bottom = lane.center - lane.halfHeight;
  const top = lane.center + lane.halfHeight;
  let start = -1;
  for (let point = 0; point <= cancelling.length; point++) {
    const here = cancelling[point] === true;
    if (here && start < 0) {
      start = point;
    } else if (!here && start >= 0) {
      const x0 = screenX(position(start), view);
      const x1 = screenX(position(point), view);
      pushQuad(out, x0, bottom, x1, bottom, x0, top, x1, top);
      start = -1;
    }
  }
  return new Float32Array(out);
}

// A Compare frame showing the difference holds this track's lane, the other checked tracks'
// lanes (lined up by Align when it is on) and the difference itself. Its lane is not drawn as a
// wave about zero: each wave is taken as the area between it and the zero line, and the lane is
// filled with what this track's area and the others' share, what only this track's covers (lost)
// and what only the others' covers (gained), so that the difference shows where the amplitude
// went. At every point the lost and gained heights add up to the difference there.
//
// Each part is a block of the trace renderer's own kind, a low and a high per point (NaN where
// the part is absent), drawn as the lanes' columns are: what is shared; what is lost above it and
// below it; what is gained above it and below it. A part absent beside a point where it is
// present ends on the shared edge there, at no height, so it tapers to its neighbour rather than
// stopping a point short. The macOS editor draws the same blocks (editor/src/TraceGeometry.cpp).
export const differenceParts = [
  "shared",
  "lostAbove",
  "lostBelow",
  "gainedAbove",
  "gainedBelow",
] as const;
export type DifferencePart = (typeof differenceParts)[number];

// The blocks, in differenceParts' order, each of pointCount (low, high) pairs; none for a frame
// that does not show a difference. Every lane before the difference's is a track compared; `own`
// is this track's lane.
export function differenceAreas(
  frame: Frame,
  own: number,
): readonly Float32Array[] | undefined {
  const difference = frame.lanes.at(-1);
  const mine = frame.lanes[own];
  const others = frame.lanes.slice(0, -1).filter((_, index) => index !== own);
  if (
    frame.comparison?.lane !== CompareLane.difference ||
    difference === undefined ||
    mine === undefined ||
    others.length === 0
  ) {
    return undefined;
  }
  const count = frame.pointCount;
  const all = new Float32Array(differenceParts.length * count * 2).fill(
    Number.NaN,
  );
  const blocks = differenceParts.map((_, part) =>
    all.subarray(part * count * 2, (part + 1) * count * 2),
  );
  const [shared, lostAbove, lostBelow, gainedAbove, gainedBelow] = blocks as [
    Float32Array,
    Float32Array,
    Float32Array,
    Float32Array,
    Float32Array,
  ];
  const columns = frame.mode === FrameMode.minMax;
  for (let point = 0; point < count; point++) {
    // How far each wave reaches from zero at this point: a column's lowest and highest sample,
    // or a raw point's value. The others' wave is their columns added (at least as far as their
    // sum reaches), or, point by point, this track's less the difference, exactly.
    let low: number;
    let high: number;
    let otherLow = 0;
    let otherHigh = 0;
    if (columns) {
      low = mine[point * 2] ?? 0;
      high = mine[point * 2 + 1] ?? 0;
      for (const other of others) {
        otherLow += other[point * 2] ?? 0;
        otherHigh += other[point * 2 + 1] ?? 0;
      }
    } else {
      low = mine[point] ?? 0;
      high = low;
      otherLow = low - (difference[point] ?? 0);
      otherHigh = otherLow;
    }
    if (![low, high, otherLow, otherHigh].every(Number.isFinite)) {
      continue;
    }
    low = Math.min(0, low);
    high = Math.max(0, high);
    otherLow = Math.min(0, otherLow);
    otherHigh = Math.max(0, otherHigh);
    const sharedLow = Math.max(low, otherLow);
    const sharedHigh = Math.min(high, otherHigh);
    shared[point * 2] = sharedLow;
    shared[point * 2 + 1] = sharedHigh;
    if (otherHigh !== high) {
      const above = otherHigh > high ? gainedAbove : lostAbove;
      above[point * 2] = sharedHigh;
      above[point * 2 + 1] = Math.max(high, otherHigh);
    }
    if (otherLow !== low) {
      const below = otherLow < low ? gainedBelow : lostBelow;
      below[point * 2] = Math.min(low, otherLow);
      below[point * 2 + 1] = sharedLow;
    }
  }
  // The tapers: a part absent at a point with a present neighbour ends on the shared edge.
  const taper = (block: Float32Array, edge: 0 | 1) => {
    const present = (point: number) =>
      point >= 0 &&
      point < count &&
      Number.isFinite(block[point * 2] ?? Number.NaN) &&
      block[point * 2] !== block[point * 2 + 1];
    for (let point = 0; point < count; point++) {
      const at = shared[point * 2 + edge] ?? Number.NaN;
      if (
        Number.isNaN(block[point * 2] ?? Number.NaN) &&
        Number.isFinite(at) &&
        (present(point - 1) || present(point + 1))
      ) {
        block[point * 2] = at;
        block[point * 2 + 1] = at;
      }
    }
  };
  taper(lostAbove, 1);
  taper(gainedAbove, 1);
  taper(lostBelow, 0);
  taper(gainedBelow, 0);
  return blocks;
}
