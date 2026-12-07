// The hover readout: what lies under the pointer on the screen. It names the trace, gives the
// position (bar.beat.sixteenth and project time in Beats mode, time from the trigger point
// otherwise), the trace's peak level there, and the length of the cycle around the pointer from
// its rising crossings of its mean, with that cycle's frequency and nearest note. It also says where it
// read: the column or point under the pointer, and the cycle's extent, for the screen to mark.
import { FrameMode, ViewLayout } from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import {
  crossingHysteresis,
  periodTolerance,
  analysisGateDbfs,
} from "../../../protocol/src/limits.ts";
import {
  columnPosition,
  screenLaneAt,
  traceInScreenLane,
  traceLanes,
  pointPosition,
  type SumCancellation,
} from "../render/trace-geometry.ts";
import { noteName, type ReadoutRow } from "./cursors.ts";
import {
  formatClock,
  formatDbfs,
  formatGain,
  formatHertz,
  formatSeconds,
  toDb,
} from "./format.ts";
import { secondsAt } from "./axis-labels.ts";
import { laneFraction } from "./lane-pixels.ts";
import { musicalPosition } from "./musical-grid.ts";
import { toFrame, toScreen, type ViewWindow } from "./zoom.ts";

// An RMS level at the analysis gate: quieter signals have no cycles.
const gateLevel = 10 ** (analysisGateDbfs / 20);

export interface HoverTrace {
  readonly name: string;
  // A lane's number among its track's instances (view/lanes.ts); 0 or absent for none.
  readonly instance?: number;
  readonly values: Float32Array;
}

export interface HoverContext {
  readonly frame: Frame;
  // The traces in lane order as drawn; in an overlay, `overlaid` picks the one described.
  readonly traces: readonly HoverTrace[];
  readonly overlaid: number;
  readonly layout: ViewLayout;
  readonly view: ViewWindow;
  readonly a4: number;
  // What the frame's sum cancels (sumCancellation), asked for only when the trace read is the
  // sum's lane; absent where no caller has a sum to read (Single).
  readonly cancellation?: () => SumCancellation | undefined;
}

// A cycle needs this many min/max columns to be measured from them: each crossing is only known
// to within a column, so fewer would err by more than about 8%. Even then the length is rounded
// and the note given without cents.
const minimumColumnsPerCycle = 24;

// The trace under `y` (0 at the top of the screen, 1 at the bottom): the one in the screen lane
// there, or, in a lane the traces share, the overlaid trace, the one the readouts read
// (traceInScreenLane). `compared`: the frame is a Compare frame, whose lane has its own place.
export function traceAt(
  count: number,
  layout: ViewLayout,
  compared: boolean,
  y: number,
  overlaid: number,
): number {
  return traceInScreenLane(
    count,
    layout,
    compared,
    screenLaneAt(count, layout, compared, y),
    overlaid,
  );
}

// Span positions (0 to 1) where `values` rises through its mean level: only after first falling
// `crossingHysteresis` of the peak-to-peak range below it, so noise riding on a crossing does not
// count twice. None for a signal at or below
// the analysis gate. Min/max columns cross inside a column that spans the level, entered from
// below, or at the edge between a column wholly below it and one wholly above. Values that are
// not finite (from a broken signal upstream) are measured around, as the engine does.
export function risingCrossings(frame: Frame, values: Float32Array): number[] {
  const crossings: number[] = [];
  const count =
    frame.mode === FrameMode.minMax ? frame.pointCount * 2 : frame.pointCount;
  let lowest = Infinity;
  let highest = -Infinity;
  let total = 0;
  let squares = 0;
  let finite = 0;
  for (let index = 0; index < count; index++) {
    const value = values[index] ?? 0;
    if (!Number.isFinite(value)) {
      continue;
    }
    lowest = Math.min(lowest, value);
    highest = Math.max(highest, value);
    total += value;
    squares += value * value;
    finite++;
  }
  const range = highest - lowest;
  if (
    finite === 0 ||
    !(Math.sqrt(squares / finite) > gateLevel) ||
    !(range > 0)
  ) {
    return crossings;
  }
  const level = total / finite;
  const armLevel = level - crossingHysteresis * range;
  let armed = false;
  if (frame.mode === FrameMode.minMax) {
    for (let column = 0; column < frame.pointCount; column++) {
      const low = values[column * 2] ?? 0;
      const high = values[column * 2 + 1] ?? 0;
      if (!Number.isFinite(low) || !Number.isFinite(high)) {
        continue;
      }
      if (armed && high >= level) {
        crossings.push(
          columnPosition(frame, low >= level ? column : column + 0.5),
        );
        armed = false;
      } else if (low <= armLevel) {
        armed = true;
      }
    }
    return crossings;
  }
  for (let index = 0; index + 1 < frame.pointCount; index++) {
    const here = values[index] ?? 0;
    const next = values[index + 1] ?? 0;
    if (!Number.isFinite(here)) {
      continue;
    }
    if (here <= armLevel) {
      armed = true;
    }
    if (armed && Number.isFinite(next) && here < level && next >= level) {
      crossings.push(
        pointPosition(frame, index + (level - here) / (next - here)),
      );
      armed = false;
    }
  }
  return crossings;
}

// The point of the frame at span position `position`: its min/max column, or the nearest raw
// point. Undefined off the frame.
export function pointAt(frame: Frame, position: number): number | undefined {
  const covered = frame.viewEnd - frame.viewStart;
  if (frame.pointCount === 0 || covered <= 0) {
    return undefined;
  }
  const along = (position - frame.viewStart) / covered;
  const point =
    frame.mode === FrameMode.minMax
      ? Math.floor(along * frame.pointCount)
      : Math.round(
          (frame.startFraction + along * frame.visibleSamples) *
            frame.pointsPerSample,
        );
  return point < 0 || point >= frame.pointCount ? undefined : point;
}

// The peak level of `values` at span position `position`: the column's larger magnitude, or the
// magnitude of the nearest raw point.
export function levelAt(
  frame: Frame,
  values: Float32Array,
  position: number,
): number | undefined {
  const point = pointAt(frame, position);
  if (point === undefined) {
    return undefined;
  }
  return frame.mode === FrameMode.minMax
    ? Math.max(
        Math.abs(values[point * 2] ?? 0),
        Math.abs(values[point * 2 + 1] ?? 0),
      )
    : Math.abs(values[point] ?? 0);
}

// The span position actually read for `position`: the centre of its min/max column, or the
// nearest raw point. Undefined off the frame.
export function readPosition(
  frame: Frame,
  position: number,
): number | undefined {
  const point = pointAt(frame, position);
  if (point === undefined) {
    return undefined;
  }
  return frame.mode === FrameMode.minMax
    ? columnPosition(frame, point + 0.5)
    : pointPosition(frame, point);
}

// The cycle around `position`, as fractions of the span: from the last rising crossing at or
// before it to the next one after it. Undefined when either is missing, or when min/max columns
// are too coarse to tell.
export function cycleBounds(
  frame: Frame,
  values: Float32Array,
  position: number,
): { start: number; end: number } | undefined {
  const crossings = risingCrossings(frame, values);
  const next = crossings.findIndex((crossing) => crossing > position);
  const after = crossings[next];
  const before = next > 0 ? crossings[next - 1] : undefined;
  if (after === undefined || before === undefined) {
    return undefined;
  }
  // A cycle is only a cycle if the signal repeats: next to another of about the same length.
  // A lone cycle, zoomed in on, has none to compare.
  const length = after - before;
  const neighbours = [
    next > 1 ? before - (crossings[next - 2] ?? before) : undefined,
    next + 1 < crossings.length
      ? (crossings[next + 1] ?? after) - after
      : undefined,
  ].filter((other) => other !== undefined);
  if (
    neighbours.length > 0 &&
    !neighbours.some(
      (other) => Math.abs(other - length) <= periodTolerance * length,
    )
  ) {
    return undefined;
  }
  if (frame.mode === FrameMode.minMax) {
    const columnWidth = (frame.viewEnd - frame.viewStart) / frame.pointCount;
    if (after - before < minimumColumnsPerCycle * columnWidth) {
      return undefined;
    }
  }
  return { start: before, end: after };
}

// The length of that cycle, as a fraction of the span.
export function cycleAt(
  frame: Frame,
  values: Float32Array,
  position: number,
): number | undefined {
  const bounds = cycleBounds(frame, values, position);
  return bounds === undefined ? undefined : bounds.end - bounds.start;
}

// What the hover readout shows: a title and lines, and where it read, as screen positions
// (0 to 1, clipped to the screen): the column or point, the cycle measured, if any, and the
// trace's lane from `top` to `bottom` (the whole screen unless lanes are stacked).
export interface HoverReadout {
  // The trace read, an index into the context's traces.
  readonly trace: number;
  readonly title: string;
  // The trace's number among its track's instances, which the title carries; 0 for none.
  readonly instance: number;
  // A label and a value per line, as the cursor readout's rows.
  readonly rows: ReadoutRow[];
  readonly x: number;
  readonly cycle: { start: number; end: number } | undefined;
  readonly top: number;
  readonly bottom: number;
}

const clip = (value: number) => Math.min(1, Math.max(0, value));

// The time the whole span shows, from the part of it the frame holds: that part's samples, over
// the rate, over its share of the span, in that order. Not a time for a frame that covers nothing
// or has no rate: each caller says what it shows then.
export function secondsFromSamples(frame: {
  readonly visibleSamples: number;
  readonly sampleRate: number;
  readonly viewStart: number;
  readonly viewEnd: number;
}): number {
  return (
    frame.visibleSamples / frame.sampleRate / (frame.viewEnd - frame.viewStart)
  );
}

// The time at `position` (a fraction of the frame): the host's clock in a tempo-synced sweep;
// otherwise from the newest audio at the right edge (Free) or from the trigger (Trig).
export function timeAt(frame: Frame, position: number): string {
  const covered = frame.viewEnd - frame.viewStart;
  const spanSeconds =
    covered > 0 && frame.sampleRate > 0
      ? secondsFromSamples(frame)
      : Number.NaN;
  if (frame.synced && frame.spanQuarterNotes > 0) {
    return formatClock(frame.cycleSeconds + position * spanSeconds);
  }
  const seconds = secondsAt(
    position,
    spanSeconds,
    frame.freeRunning,
    frame.triggerPosition ?? Number.NaN,
  );
  const text = formatSeconds(Math.abs(seconds));
  return seconds < 0 ? `−${text}` : `+${text}`;
}

// The readout at screen position (`x`, `y`), both 0 to 1 from the top left.
export function hoverReadout(
  context: HoverContext,
  x: number,
  y: number,
): HoverReadout | undefined {
  const { frame, traces } = context;
  const { sampleRate } = frame; // The rate of the audio shown.
  const covered = frame.viewEnd - frame.viewStart;
  if (traces.length === 0 || covered <= 0 || sampleRate <= 0) {
    return undefined;
  }
  const compared = frame.comparison !== undefined;
  const index = traceAt(
    traces.length,
    context.layout,
    compared,
    y,
    context.overlaid,
  );
  const trace = traces[index];
  const lane = traceLanes(traces.length, context.layout, compared)[index];
  if (trace === undefined || lane === undefined) {
    return undefined;
  }
  const position = toFrame(context.view, x);
  const spanSeconds = secondsFromSamples(frame);
  const rows: ReadoutRow[] = [];

  if (frame.synced && frame.spanQuarterNotes > 0) {
    const quarterNotes = frame.cycleStart + position * frame.spanQuarterNotes;
    rows.push({
      label: "Position",
      value: musicalPosition(quarterNotes, frame.barQuarterNotes, true),
    });
  }
  rows.push({
    label: "Time",
    value: timeAt(frame, position),
  });

  const level = levelAt(frame, trace.values, position);
  if (level !== undefined) {
    rows.push({ label: "Level", value: `${formatDbfs(level)} dBFS` });
  }

  // On Compare's sum: its level against the louder track's at the point Level reads, from the
  // levels the shading compares (over its window, so not Level's instant), in the shading's
  // colour inside a shaded stretch, a bridged gap included, whatever it reads there.
  const cancellation =
    index === traces.length - 1 ? context.cancellation?.() : undefined;
  if (cancellation !== undefined) {
    const point = pointAt(frame, position);
    const ratio =
      point === undefined
        ? Number.NaN
        : (cancellation.ratio[point] ?? Number.NaN);
    rows.push({
      label: "vs louder",
      value: formatGain(toDb(ratio)),
      ...(point !== undefined && cancellation.shaded[point] === true
        ? { warn: true as const }
        : {}),
    });
  }

  // The cycle around the pointer; its rows stay, a dash each, where none is found, so the readout
  // keeps its shape as the pointer moves.
  const bounds = cycleBounds(frame, trace.values, position);
  if (bounds === undefined) {
    for (const label of ["Cycle", "f", "Note"]) {
      rows.push({ label, value: "—" });
    }
  } else {
    // From min/max columns the cycle is approximate, and marked so.
    const coarse = frame.mode === FrameMode.minMax;
    const seconds = (bounds.end - bounds.start) * spanSeconds;
    const about = coarse ? "≈ " : "";
    rows.push({ label: "Cycle", value: `${about}${formatSeconds(seconds)}` });
    const hertz = 1 / seconds;
    rows.push({ label: "f", value: formatHertz(hertz) });
    // With its cents, as the time cursors' note.
    const note = noteName(hertz, context.a4);
    rows.push({
      label: "Note",
      value: note === undefined ? "—" : `${about}${note}`,
    });
  }
  const read = readPosition(frame, position);
  return {
    trace: index,
    title: trace.name,
    instance: trace.instance ?? 0,
    rows,
    x: clip(toScreen(context.view, read ?? position)),
    cycle:
      bounds === undefined
        ? undefined
        : {
            start: clip(toScreen(context.view, bounds.start)),
            end: clip(toScreen(context.view, bounds.end)),
          },
    top: laneFraction(lane, 1),
    bottom: laneFraction(lane, -1),
  };
}
