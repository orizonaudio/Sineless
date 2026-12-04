// The pictures the macOS editor's Metal renderer must match (AD-30): scenes drawn by the page's
// WebGL renderer in WebKit, stored with their frames and trace views in
// protocol/tests/data/trace-pictures.json, which the editor's MetalTraceRendererTests draw again
// and compare. Here the stored pictures are checked against the page's renderer as it is now, so a
// change to its picture fails until the file is written again: ORIZON_UPDATE_VECTORS=1
// npm run test:app, then review the diff and run the editor's tests.
import { afterEach, expect, inject, test } from "vitest";
import { commands, server } from "vitest/browser";

import {
  ChannelView,
  CompareLane,
  FrameMode,
  TraceShape,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import { decodeFrame } from "../../../protocol/src/frame-decoder.ts";
import {
  encodeFrame,
  type FrameContent,
} from "../../../protocol/src/frame-encoder.ts";
import {
  barcodeDataBits,
  barcodeTicksPerMillisecond,
} from "../../../protocol/src/limits.ts";
import {
  barcodeRowCells,
  barcodeStrip,
  decodeStrip,
} from "../../src/render/frame-barcode.ts";
import type { Rgba, TraceViewMessage } from "../../../protocol/src/messages.ts";
import {
  TraceRenderer,
  type Rgba as StyleRgba,
} from "../../src/render/trace-renderer.ts";

declare module "vitest" {
  export interface ProvidedContext {
    updateVectors: boolean;
  }
}

// Relative to the project root, as the browser commands take paths.
const file = "protocol/tests/data/trace-pictures.json";
// A level per channel either way: the two GPUs' float arithmetic rounds differently.
const tolerance = 1;

interface Scene {
  readonly name: string;
  readonly width: number; // Device pixels.
  readonly height: number;
  readonly ratio: number;
  readonly frame: FrameContent;
  readonly view: TraceViewMessage;
  // The diagnostic switch on: the animation frame's time the picture is drawn for, in ms.
  readonly barcodeTime?: number;
}

const colour = (r: number, g: number, b: number, a = 1): Rgba => [r, g, b, a];

const baseView: TraceViewMessage = {
  type: "traceView",
  viewStart: 0,
  viewEnd: 1,
  layout: "overlaid",
  traceShape: "line",
  verticalScaleDb: 0,
  dim: false,
  highlight: null,
  lineWidth: 1.5,
  emptyFrameLanes: 1,
  viewColours: [
    colour(0.36, 0.78, 1),
    colour(1, 0.55, 0.3),
    colour(0.6, 1, 0.5, 0.8),
    colour(0.9, 0.5, 1, 0.6),
  ],
  laneSets: [],
  fallbackColours: [colour(0.5, 0.5, 0.5)],
  sumColour: colour(0.95, 0.95, 0.95),
  // Transparent, as the page's trace canvas is: the picture is the traces alone.
  screen: colour(0, 0, 0, 0),
  grid: colour(0.3, 0.3, 0.3),
  axis: colour(0.5, 0.5, 0.5),
  cursor: colour(1, 1, 1),
  gained: colour(0.3, 0.85, 0.5),
  lost: colour(0.9, 0.3, 0.3),
  cancellation: colour(1, 0.45, 0.2, 0.16),
  gridChoice: {
    type: "grid",
    time: "medium",
    level: "medium",
    division: "regular",
  },
};

const baseFrame: FrameContent = {
  mode: FrameMode.minMax,
  triggered: false,
  frozen: false,
  freeRunning: false,
  pointCount: 0,
  startFraction: 0,
  peak: 0,
  rms: 0,
  sampleRate: 48000,
  views: new Map(),
};

// A min/max column pair per point: a sine's envelope with a ripple, so pieces slope both ways.
function columns(
  count: number,
  cycles: number,
  amplitude: number,
  phase = 0,
): number[] {
  return Array.from({ length: count }, (_, index) => {
    const t = (index / count) * cycles * 2 * Math.PI + phase;
    const centre = amplitude * Math.sin(t);
    const spread = 0.05 + 0.08 * Math.abs(Math.cos(3 * t));
    return [centre - spread, centre + spread];
  }).flat();
}

function samples(
  count: number,
  cycles: number,
  amplitude: number,
  phase = 0,
): number[] {
  return Array.from(
    { length: count },
    (_, index) =>
      amplitude * Math.sin((index / count) * cycles * 2 * Math.PI + phase),
  );
}

// Every mode, time base and channel layout the renderer branches on.
const scenes: Scene[] = [
  {
    name: "raw mono, a fractional start",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      mode: FrameMode.raw,
      pointCount: 40,
      startFraction: 0.37,
      visibleSamples: 38.6,
      views: new Map([[ChannelView.left, samples(40, 2, 0.8)]]),
    },
    view: baseView,
  },
  {
    name: "min/max stereo overlaid",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 240,
      views: new Map([
        [ChannelView.left, columns(240, 3, 0.7)],
        [ChannelView.right, columns(240, 3, 0.5, 1)],
      ]),
    },
    view: baseView,
  },
  {
    name: "min/max mid and side stacked at twice the scale",
    width: 480,
    height: 240,
    ratio: 2,
    frame: {
      ...baseFrame,
      pointCount: 480,
      views: new Map([
        [ChannelView.left, columns(480, 2, 0.9)],
        [ChannelView.right, columns(480, 2, 0.6, 2)],
        [ChannelView.mid, columns(480, 4, 0.5)],
        [ChannelView.side, columns(480, 5, 0.3, 1)],
      ]),
    },
    view: { ...baseView, layout: "stacked", lineWidth: 3 },
  },
  {
    name: "raw with missing points and values past the screen",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      mode: FrameMode.raw,
      pointCount: 30,
      views: new Map([
        [
          ChannelView.left,
          samples(30, 1.5, 0.9).map((value, index) =>
            index === 7 || index === 8
              ? Number.NaN
              : index === 15
                ? 1e30
                : index === 22
                  ? Number.POSITIVE_INFINITY
                  : index === 25
                    ? -3
                    : value,
          ),
        ],
      ]),
    },
    view: { ...baseView, verticalScaleDb: -12 },
  },
  {
    name: "a zoom stretching the frame's window into the page's",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 200,
      viewStart: 0.2,
      viewEnd: 0.6,
      views: new Map([[ChannelView.left, columns(200, 2, 0.6)]]),
    },
    view: { ...baseView, viewStart: 0.1, viewEnd: 0.7 },
  },
  // Zoomed to a few samples near the end of the longest sweep (2^23 samples): the view's start
  // in float32 would be off by a quarter sample; the samples marked with dots, the wave between
  // them reconstructed (8 points a sample).
  {
    name: "a deep view at the end of a long span, its samples dotted",
    width: 240,
    height: 120,
    ratio: 2,
    frame: {
      ...baseFrame,
      mode: FrameMode.raw,
      pointCount: 161,
      startFraction: 0.3,
      viewStart: 1 - 24 / 2 ** 23,
      viewEnd: 1 - 4 / 2 ** 23,
      visibleSamples: 20,
      pointsPerSample: 8,
      views: new Map([[ChannelView.left, samples(161, 3, 0.7, 0.4)]]),
    },
    view: {
      ...baseView,
      viewStart: 1 - 23.6 / 2 ** 23,
      viewEnd: 1 - 4.6 / 2 ** 23,
    },
  },
  // Reconstructed but too dense for dots: two points a sample, samples under three line widths
  // apart.
  {
    name: "a reconstructed view too dense to dot its samples",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      mode: FrameMode.raw,
      pointCount: 199,
      visibleSamples: 99,
      pointsPerSample: 2,
      views: new Map([[ChannelView.left, samples(199, 5, 0.7)]]),
    },
    view: baseView,
  },
  {
    name: "Waiting dims the traces",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 240,
      views: new Map([[ChannelView.left, columns(240, 2, 0.8)]]),
    },
    view: { ...baseView, dim: true, lineWidth: 2.5 },
  },
  {
    // The playhead on whole pixels: the page snaps it there, so both draw the same pixels.
    name: "a Beats sweep's playhead on a pixel boundary",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 240,
      synced: true,
      cursor: 100.5 / 240,
      cycleStart: 4,
      spanQuarterNotes: 4,
      barQuarterNotes: 4,
      views: new Map([[ChannelView.left, columns(240, 1, 0.7)]]),
    },
    view: baseView,
  },
  {
    // The page snaps the playhead to whole pixels and the editor does not: the columns it
    // touches are compared by their coverage instead.
    name: "a Beats sweep's playhead between pixels, zoomed",
    width: 480,
    height: 240,
    ratio: 2,
    frame: {
      ...baseFrame,
      pointCount: 480,
      synced: true,
      cursor: 0.4137,
      cycleStart: 0,
      spanQuarterNotes: 16,
      barQuarterNotes: 4,
      viewStart: 0.25,
      viewEnd: 0.75,
      views: new Map([[ChannelView.left, columns(480, 1, 0.7)]]),
    },
    view: { ...baseView, viewStart: 0.25, viewEnd: 0.75, lineWidth: 3 },
  },
  // Zoomed into one part of the cycle with the playhead in another: left of the view, all of it
  // is the previous cycle, dimmed, and no line; right of it, nothing is dimmed.
  ...[0.1, 0.9].map((cursor): Scene => ({
    name: `a Beats sweep's playhead ${cursor < 0.25 ? "left" : "right"} of the zoomed view`,
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 240,
      synced: true,
      cursor,
      cycleStart: 0,
      spanQuarterNotes: 16,
      barQuarterNotes: 4,
      viewStart: 0.25,
      viewEnd: 0.75,
      views: new Map([[ChannelView.left, columns(240, 1, 0.7)]]),
    },
    view: { ...baseView, viewStart: 0.25, viewEnd: 0.75 },
  })),
  {
    name: "five tracks stacked in their colours",
    width: 240,
    height: 200,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 240,
      laneSet: 3,
      lanes: Array.from({ length: 5 }, (_, lane) =>
        columns(240, lane + 1, 0.8, lane),
      ),
    },
    view: {
      ...baseView,
      layout: "stacked",
      laneSets: [
        {
          laneSet: 3,
          lanes: Array.from({ length: 5 }, (_, lane) => ({
            id: lane,
            colour: colour(0.2 + 0.15 * lane, 1 - 0.15 * lane, 0.5),
            own: lane === 0,
          })),
        },
      ],
    },
  },
  {
    // All four coverage targets.
    name: "sixteen tracks overlaid",
    width: 240,
    height: 120,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 120,
      laneSet: 9,
      lanes: Array.from({ length: 16 }, (_, lane) =>
        columns(120, 1 + lane / 4, 0.9 - lane * 0.05, lane * 0.4),
      ),
    },
    view: {
      ...baseView,
      laneSets: [
        {
          laneSet: 9,
          lanes: Array.from({ length: 16 }, (_, lane) => ({
            id: lane,
            colour: colour(lane / 15, 1 - lane / 15, 0.6, 0.7),
            own: lane === 0,
          })),
        },
      ],
    },
  },
  // Each trace kept within its lane, with the scale raised so that the loud ones reach far past
  // it: three stacked tracks, and overlaid with Compare the tracks' lane and the sum's or the
  // difference's below it (FR-15.1), on a height that does not divide evenly into lanes.
  {
    name: "tracks past their lanes, stacked",
    width: 240,
    height: 203,
    ratio: 1,
    frame: {
      ...baseFrame,
      pointCount: 240,
      laneSet: 4,
      lanes: [
        columns(240, 2, 0.1),
        columns(240, 3, 0.9),
        columns(240, 5, 0.6, 1),
      ],
    },
    view: {
      ...baseView,
      layout: "stacked",
      verticalScaleDb: -12,
      laneSets: [
        {
          laneSet: 4,
          lanes: [0, 1, 2].map((lane) => ({
            id: lane,
            colour: colour(0.3 + 0.3 * lane, 1 - 0.3 * lane, 0.5),
            own: lane === 0,
          })),
        },
      ],
    },
  },
  ...[CompareLane.sum, CompareLane.difference].map((lane): Scene => ({
    name: `Compare's ${lane === CompareLane.sum ? "sum" : "difference"} and the tracks past their lanes, overlaid`,
    width: 240,
    height: 203,
    ratio: 1,
    frame: (() => {
      const count = 240;
      const mine = columns(count, 3, 0.8);
      const other = columns(count, 2, 0.5, 1);
      return {
        ...baseFrame,
        pointCount: count,
        laneSet: 7,
        lanes: [
          mine,
          other,
          mine.map(
            (value, index) =>
              value + (lane === CompareLane.sum ? 1 : -1) * (other[index] ?? 0),
          ),
        ],
        comparison: {
          lane,
          sumGain: lane === CompareLane.sum ? 1 : Number.NaN,
          fixedGain: Number.NaN,
          matches: [
            { correlation: 1, related: false, offset: 0, inverted: false },
            { correlation: 0, related: false, offset: 0, inverted: false },
          ],
        },
      };
    })(),
    view: {
      ...baseView,
      verticalScaleDb: -12,
      laneSets: [
        {
          laneSet: 7,
          lanes: [
            { id: 1, colour: colour(0.4, 0.8, 1), own: true },
            { id: 2, colour: colour(1, 0.7, 0.3), own: false },
          ],
        },
      ],
    },
  })),
  // Waiting dims the shading with the traces, as everything drawn from the stale frame. In Beats,
  // the previous cycle right of the playhead dims them too, and not the screen under them. Beats
  // never waits for a trigger, so the two never meet. Overlaid, the sum and its shading have the
  // lower half to themselves, under the tracks overlaid (FR-15.1). The shading does not ask whether
  // the tracks are related (FR-15.6): the same frame with no track related to this one is shaded
  // alike.
  ...[
    { sweep: false, dim: false, layout: "stacked", related: true },
    { sweep: false, dim: true, layout: "stacked", related: true },
    { sweep: true, dim: false, layout: "stacked", related: true },
    { sweep: false, dim: false, layout: "overlaid", related: true },
    { sweep: false, dim: false, layout: "stacked", related: false },
  ].map(({ sweep, dim, layout, related }): Scene => ({
    // Two tracks cancelling in the middle third, a quieter third beside them, and the sum. A
    // column holds a millisecond, so the middle third outlasts the window many times over.
    name: `Compare shading where ${related ? "the" : "unrelated"} tracks cancel${dim ? ", while Waiting" : ""}${sweep ? ", a Beats playhead mid-screen" : ""}${layout === "overlaid" ? ", overlaid" : ""}`,
    width: 300,
    height: 200,
    ratio: 1,
    frame: (() => {
      const count = 300;
      const first = columns(count, 4, 0.6);
      const second = first.map((value, index) => {
        const column = Math.floor(index / 2);
        return column > count / 3 && column < (2 * count) / 3
          ? -value
          : value * 0.5;
      });
      const sum = first.map((value, index) => value + (second[index] ?? 0));
      return {
        ...baseFrame,
        ...(sweep
          ? {
              synced: true,
              cursor: 0.5,
              cycleStart: 0,
              spanQuarterNotes: 16,
              barQuarterNotes: 4,
            }
          : {}),
        pointCount: count,
        visibleSamples: (count * baseFrame.sampleRate) / 1000,
        laneSet: 5,
        lanes: [first, second, columns(count, 2, 0.4), sum],
        comparison: {
          sumGain: 1,
          fixedGain: 1,
          matches: [
            { correlation: 1, related, offset: 0, inverted: false },
            { correlation: -1, related, offset: 0, inverted: related },
            { correlation: 0, related: false, offset: 0, inverted: false },
          ],
        },
      };
    })(),
    view: {
      ...baseView,
      layout,
      dim,
      laneSets: [
        {
          laneSet: 5,
          lanes: [
            { id: 1, colour: colour(0.4, 0.8, 1), own: true },
            { id: 2, colour: colour(1, 0.7, 0.3), own: false },
            { id: 3, colour: colour(0.7, 1, 0.4), own: false },
          ],
        },
      ],
    },
  })),
  // A difference's lane, filled: what this track and the other both cover, what only this one
  // does (lost) and what only the other does (gained), with the other louder, then quieter, then
  // flipped. Zoomed out (columns) and zoomed in (points, the others' wave from the difference),
  // stacked and overlaid, and right of a Beats playhead, where it dims with the traces.
  ...[
    { raw: false, layout: "stacked", sweep: false },
    { raw: true, layout: "stacked", sweep: false },
    { raw: false, layout: "overlaid", sweep: false },
    { raw: false, layout: "stacked", sweep: true },
  ].map(({ raw, layout, sweep }): Scene => ({
    name: `a difference's lane filled, ${raw ? "raw points" : "columns"}, ${layout}${sweep ? ", a Beats playhead mid-screen" : ""}`,
    width: 300,
    height: 200,
    ratio: 1,
    frame: (() => {
      const count = raw ? 120 : 300;
      const perPoint = raw ? 1 : 2;
      const mine = raw ? samples(count, 3, 0.6) : columns(count, 3, 0.6);
      const other = mine.map((value, index) => {
        const point = Math.floor(index / perPoint);
        return (
          value *
          (point < count / 3 ? 1.4 : point < (2 * count) / 3 ? 0.6 : -0.8)
        );
      });
      const difference = mine.map(
        (value, index) => value - (other[index] ?? 0),
      );
      return {
        ...baseFrame,
        ...(raw ? { mode: FrameMode.raw } : {}),
        ...(sweep
          ? {
              synced: true,
              cursor: 0.5,
              cycleStart: 0,
              spanQuarterNotes: 16,
              barQuarterNotes: 4,
            }
          : {}),
        pointCount: count,
        laneSet: 6,
        lanes: [mine, other, difference],
        comparison: {
          lane: CompareLane.difference,
          sumGain: Number.NaN,
          fixedGain: Number.NaN,
          matches: [
            { correlation: 1, related: false, offset: 0, inverted: false },
            { correlation: 1, related: true, offset: 0, inverted: false },
          ],
        },
      };
    })(),
    view: {
      ...baseView,
      layout,
      laneSets: [
        {
          laneSet: 6,
          lanes: [
            { id: 1, colour: colour(0.5, 0.6, 1), own: true },
            { id: 2, colour: colour(0.7, 0.75, 1), own: false },
          ],
        },
      ],
    },
  })),
];

// Some of them again with each trace filled to zero (the Layout popover's Traces row): raw points
// crossing zero between samples, columns stacked and overlaid, a gap and values past the screen,
// dotted samples on the area's edge, every coverage target with a Beats playhead dimming them,
// traces past their lanes, and Compare's sum (filled, as a track) and difference (drawn as with
// lines, its parts never filled to zero).
const filledCopy = (name: string, change: Partial<Scene> = {}): Scene => {
  const scene = scenes.find((each) => each.name === name);
  if (scene === undefined) {
    throw new Error(`No scene ${name}`);
  }
  return {
    ...scene,
    ...change,
    name: `${change.name ?? scene.name}, filled`,
    view: { ...scene.view, ...change.view, traceShape: "filled" },
  };
};
const sixteen = scenes.find((each) => each.name === "sixteen tracks overlaid");
scenes.push(
  ...[
    "raw mono, a fractional start",
    "min/max stereo overlaid",
    "min/max mid and side stacked at twice the scale",
    "raw with missing points and values past the screen",
    "a deep view at the end of a long span, its samples dotted",
    "tracks past their lanes, stacked",
    "Compare's sum and the tracks past their lanes, overlaid",
    "Compare's difference and the tracks past their lanes, overlaid",
    "Compare shading where the tracks cancel",
    "Compare shading where the tracks cancel, overlaid",
    "a difference's lane filled, columns, stacked",
    "a difference's lane filled, columns, overlaid",
  ].map((name) => filledCopy(name)),
  filledCopy("sixteen tracks overlaid", {
    name: "sixteen tracks overlaid, a Beats playhead mid-screen",
    ...(sixteen === undefined
      ? {}
      : {
          frame: {
            ...sixteen.frame,
            synced: true,
            cursor: 0.5,
            cycleStart: 0,
            spanQuarterNotes: 16,
            barQuarterNotes: 4,
          },
        }),
  }),
);

// One overlaid trace highlighted (FR-16.4): drawn last, in front, the others of its lane dimmed.
// Tracks are found by their ids, which are not their places in the frame here. Sixteen tracks (every
// coverage target), and filled right of a Beats playhead; Single's views; Compare's sum with a
// track highlighted, its own lane left as is; and Compare's difference with this track highlighted,
// which moves the difference's own, undrawn wave out of the last slot, raw and in columns, in
// lines and filled, and with a third track highlighted in the middle.
const highlighted = (
  name: string,
  highlight: TraceViewMessage["highlight"],
  what: string,
  change: (scene: Scene) => Partial<Scene> = () => ({}),
): Scene => {
  const scene = scenes.find((each) => each.name === name);
  if (scene === undefined) {
    throw new Error(`No scene ${name}`);
  }
  const changed = change(scene);
  return {
    ...scene,
    ...changed,
    name: `${changed.name ?? scene.name}, ${what} highlighted`,
    view: { ...scene.view, ...changed.view, highlight },
  };
};
// The sixteen tracks' ids in reverse, so a track's id is not its place.
const reversedIds = (scene: Scene): Partial<Scene> => ({
  view: {
    ...scene.view,
    laneSets: scene.view.laneSets.map((set) => ({
      ...set,
      lanes: set.lanes.map((lane) => ({ ...lane, id: 100 - lane.id })),
    })),
  },
});
// A third track, between the other and Compare's lane, listed as id 2 (the others are 1 and 3).
const thirdTrack = (scene: Scene): Partial<Scene> => {
  const lanes = scene.frame.lanes ?? [];
  const other = lanes[1] ?? [];
  const comparison = scene.frame.comparison;
  return {
    name: `${scene.name}, three tracks`,
    frame: {
      ...scene.frame,
      lanes: [
        lanes[0] ?? [],
        other,
        Array.from(other, (value) => value * -0.5),
        lanes[2] ?? [],
      ],
      ...(comparison === undefined
        ? {}
        : {
            comparison: {
              ...comparison,
              matches: [...comparison.matches, ...comparison.matches.slice(1)],
            },
          }),
    },
    view: {
      ...scene.view,
      laneSets: scene.view.laneSets.map((set) => ({
        ...set,
        lanes: [
          {
            ...(set.lanes[0] ?? { colour: colour(1, 1, 1), own: true }),
            id: 1,
          },
          {
            ...(set.lanes[1] ?? { colour: colour(1, 1, 1), own: false }),
            id: 3,
          },
          { id: 2, colour: colour(1, 0.6, 0.8), own: false },
        ],
      })),
    },
  };
};
scenes.push(
  highlighted(
    "sixteen tracks overlaid",
    { lane: 95 },
    "the sixth",
    reversedIds,
  ),
  highlighted(
    "sixteen tracks overlaid, a Beats playhead mid-screen, filled",
    { lane: 100 },
    "the first",
    reversedIds,
  ),
  highlighted("min/max stereo overlaid", { view: "left" }, "the left view"),
  highlighted(
    "Compare's sum and the tracks past their lanes, overlaid",
    { lane: 0 },
    "this track",
  ),
  highlighted(
    "Compare's sum and the tracks past their lanes, overlaid, filled",
    { lane: 0 },
    "this track",
  ),
  ...[
    "a difference's lane filled, columns, overlaid",
    "a difference's lane filled, columns, overlaid, filled",
  ].flatMap((name) => [
    highlighted(name, { lane: 1 }, "this track"),
    highlighted(name, { lane: 2 }, "the middle track", thirdTrack),
  ]),
  highlighted(
    "a difference's lane filled, raw points, stacked",
    { lane: 1 },
    "this track",
    (scene) => ({
      name: "a difference's lane filled, raw points, overlaid",
      view: { ...scene.view, layout: "overlaid" },
    }),
  ),
);

// Some of them again with the frame barcode, by the branches the renderers take: no playhead, a
// Beats playhead at twice the ratio, Compare, a frame with nothing to draw, and a wide screen.
const withBarcode = (
  name: string,
  barcodeTime: number,
  change: Partial<Scene> = {},
): Scene => {
  const scene = scenes.find((each) => each.name === name);
  if (scene === undefined) {
    throw new Error(`No scene ${name}`);
  }
  return {
    ...scene,
    ...change,
    name: `${change.name ?? scene.name}, with the frame barcode`,
    barcodeTime,
  };
};
const unsynced = scenes[0]?.name ?? "";
scenes.push(
  withBarcode(unsynced, 1234.56),
  withBarcode("a Beats sweep's playhead between pixels, zoomed", 98_765.43),
  withBarcode("Compare shading where the tracks cancel", 3_600_000.25),
  withBarcode(unsynced, 77.5, {
    name: "a frame with nothing to draw",
    frame: { ...baseFrame, pointCount: 0, views: new Map() },
  }),
  withBarcode(unsynced, 16_384.75, { name: "a wide screen", width: 1000 }),
);

// The page's lane colours for a frame whose lane set the view holds (lane-sets.ts, lanesOf;
// app.ts, laneColors): the Sum last in Compare.
function laneStyle(
  frame: FrameContent,
  view: TraceViewMessage,
): { colours: StyleRgba[]; own: number; ids: number[] } {
  const set = view.laneSets.find((each) => each.laneSet === frame.laneSet);
  const comparing = frame.comparison !== undefined;
  const lanes = [
    ...(set?.lanes ?? []),
    ...(comparing ? [{ id: -1, colour: view.sumColour, own: false }] : []),
  ];
  return {
    colours: lanes.map((lane) => {
      const [r = 0, g = 0, b = 0, a = 1] = lane.colour;
      return [r, g, b, a];
    }),
    own: Math.max(
      0,
      lanes.findIndex((lane) => lane.own),
    ),
    // Compare's lane has no track id the page sends.
    ids: lanes.map((lane) => lane.id),
  };
}

// The trace the view highlights, found in the frame as the editor finds it (TraceView.cpp,
// highlightedTrace): a view among the frame's views, or a lane by its track's id.
function highlightedTrace(
  frame: FrameContent,
  view: TraceViewMessage,
  ids: readonly number[],
): number | undefined {
  const { highlight } = view;
  if (highlight === null) {
    return undefined;
  }
  const found =
    "view" in highlight
      ? [...frame.views.keys()].indexOf(
          ChannelView[highlight.view as keyof typeof ChannelView],
        )
      : ids.indexOf(highlight.lane);
  return found < 0 ? undefined : found;
}

const rgba = (value: Rgba): StyleRgba => [
  value[0] ?? 0,
  value[1] ?? 0,
  value[2] ?? 0,
  value[3] ?? 1,
];

const realRatio = window.devicePixelRatio;
afterEach(() => {
  Object.defineProperty(window, "devicePixelRatio", {
    value: realRatio,
    configurable: true,
  });
});

// The page's picture of a scene, premultiplied RGBA rows from the bottom, as WebGL reads them.
function drawScene(scene: Scene): Uint8Array {
  // The playhead's width follows the ratio.
  Object.defineProperty(window, "devicePixelRatio", {
    value: scene.ratio,
    configurable: true,
  });
  const canvas = document.createElement("canvas");
  canvas.width = scene.width;
  canvas.height = scene.height;
  const { view } = scene;
  const lanes = laneStyle(scene.frame, view);
  const highlight = highlightedTrace(scene.frame, view, lanes.ids);
  const renderer = new TraceRenderer(
    canvas,
    {
      colors: () =>
        new Map(
          Object.values(ChannelView).map((channel) => [
            channel,
            rgba(view.viewColours[channel] ?? [1, 1, 1, 1]),
          ]),
        ),
      laneColors: () => lanes.colours,
      ownLane: () => lanes.own,
      differenceColors: () => ({
        gained: rgba(view.gained),
        lost: rgba(view.lost),
      }),
      sweepColors: () => ({
        cursor: rgba(view.cursor),
      }),
      screenColor: () => rgba(view.screen),
      cancellationColor: () => rgba(view.cancellation),
      lineWidthPixels: view.lineWidth,
      frameBarcode: () => scene.barcodeTime !== undefined,
    },
    () => ({
      verticalScaleDb: view.verticalScaleDb,
      layout:
        view.layout === "stacked" ? ViewLayout.stacked : ViewLayout.overlaid,
      traceShape:
        view.traceShape === "filled" ? TraceShape.filled : TraceShape.line,
      dim: view.dim,
      view: { start: view.viewStart, end: view.viewEnd },
      ...(highlight === undefined ? {} : { highlight }),
    }),
  );
  renderer.draw(decodeFrame(encodeFrame(scene.frame)), scene.barcodeTime);
  const gl = canvas.getContext("webgl2");
  if (gl === null) {
    throw new Error("No WebGL2 context");
  }
  const pixels = new Uint8Array(scene.width * scene.height * 4);
  gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  gl.readPixels(
    0,
    0,
    scene.width,
    scene.height,
    gl.RGBA,
    gl.UNSIGNED_BYTE,
    pixels,
  );
  gl.getExtension("WEBGL_lose_context")?.loseContext();
  return pixels;
}

function base64(bytes: Uint8Array): string {
  let text = "";
  for (let at = 0; at < bytes.length; at += 0x8000) {
    text += String.fromCharCode(...bytes.subarray(at, at + 0x8000));
  }
  return btoa(text);
}

function unbase64(text: string): Uint8Array {
  return Uint8Array.from(atob(text), (character) => character.charCodeAt(0));
}

async function gzip(bytes: Uint8Array, format: "compress" | "decompress") {
  const stream = new Blob([bytes as BlobPart])
    .stream()
    .pipeThrough(
      format === "compress"
        ? new CompressionStream("gzip")
        : new DecompressionStream("gzip"),
    );
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

interface StoredScene {
  readonly name: string;
  readonly width: number;
  readonly height: number;
  readonly ratio: number;
  readonly frame: string;
  readonly traceView: TraceViewMessage;
  readonly pixels: string;
  // The strip's values, where the scene has one: its first picture, drawn for barcodeTime.
  readonly barcode?: { readonly picture: number; readonly drawnFor: number };
}

// The stored scene's barcode field, where it has one.
function withBarcodeOf(scene: Scene): {
  barcode?: { picture: number; drawnFor: number };
} {
  const barcode = barcodeOf(scene);
  return barcode === undefined ? {} : { barcode };
}

// What a fresh renderer's strip carries for a scene: picture 0, drawn for its time.
function barcodeOf(
  scene: Scene,
): { picture: number; drawnFor: number } | undefined {
  return scene.barcodeTime === undefined
    ? undefined
    : {
        picture: 0,
        drawnFor:
          Math.round(scene.barcodeTime * barcodeTicksPerMillisecond) %
          2 ** barcodeDataBits,
      };
}

// WebKit draws as WKWebView does, which the macOS editor replaces.
test.runIf(server.browser === "webkit")(
  "the stored pictures are the page's renderer's",
  async () => {
    const drawn = scenes.map((scene) => ({
      scene,
      pixels: drawScene(scene),
    }));
    if (inject("updateVectors")) {
      const stored: StoredScene[] = await Promise.all(
        drawn.map(async ({ scene, pixels }) => ({
          name: scene.name,
          width: scene.width,
          height: scene.height,
          ratio: scene.ratio,
          frame: base64(new Uint8Array(encodeFrame(scene.frame))),
          traceView: scene.view,
          pixels: base64(await gzip(pixels, "compress")),
          ...withBarcodeOf(scene),
        })),
      );
      await commands.writeFile(
        file,
        `${JSON.stringify(
          {
            about:
              "Pictures the macOS editor's Metal renderer must match: each scene's frame (base64) and trace view drawn by the page's WebGL renderer in WebKit, as premultiplied RGBA rows from the bottom, gzipped and base64. Written by ui/tests/app/trace-pictures.test.ts with ORIZON_UPDATE_VECTORS=1; read by editor/tests/MetalTraceRendererTests.mm.",
            scenes: stored,
          },
          null,
          2,
        )}\n`,
      );
      return;
    }
    const stored = (
      JSON.parse(await commands.readFile(file)) as { scenes: StoredScene[] }
    ).scenes;
    expect(stored.map((scene) => scene.name)).toEqual(
      scenes.map((scene) => scene.name),
    );
    for (const [index, { scene, pixels }] of drawn.entries()) {
      const expected = await gzip(
        unbase64(stored[index]?.pixels ?? ""),
        "decompress",
      );
      expect(expected.length, scene.name).toBe(pixels.length);
      let worst = 0;
      for (let at = 0; at < pixels.length; at++) {
        worst = Math.max(
          worst,
          Math.abs((pixels[at] ?? 0) - (expected[at] ?? 0)),
        );
      }
      expect(worst, scene.name).toBeLessThanOrEqual(tolerance);
      // The strip reads back, with the recording's reader, as the values stored for the editor.
      const barcode = barcodeOf(scene);
      if (barcode !== undefined) {
        const strip = barcodeStrip(scene.width, scene.height, scene.ratio);
        const row = (index: number) =>
          Array.from({ length: barcodeRowCells }, (_, cell) => {
            const x = Math.floor(strip.left + (cell + 0.5) * strip.cell);
            const y =
              scene.height -
              1 -
              Math.floor(strip.top + (index + 0.5) * strip.cell);
            const at = (y * scene.width + x) * 4;
            return (
              ((pixels[at] ?? 0) +
                (pixels[at + 1] ?? 0) +
                (pixels[at + 2] ?? 0)) /
              765
            );
          });
        expect(decodeStrip(row(0), row(1)), scene.name).toEqual(barcode);
        expect(stored[index]?.barcode, scene.name).toEqual(barcode);
      }
    }
  },
);
