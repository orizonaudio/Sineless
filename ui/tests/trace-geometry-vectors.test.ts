// The geometry the macOS editor draws natively (lane boxes, the grid, Beats' musical lines,
// Compare's cancellation shading) must match the page's. These cases are computed from the page's
// helpers and kept in protocol/tests/data/trace-geometry.json, which the editor's C++ tests read;
// this test fails when the page's helpers no longer give them. After an intended change, write the
// file again with ORIZON_UPDATE_VECTORS=1 and review the diff.
import { readFileSync, writeFileSync } from "node:fs";
import { expect, test } from "vitest";

import {
  BeatDivision,
  FrameMode,
  GridDensity,
  GridType,
  ViewLayout,
} from "../../protocol/src/enums.ts";
import type { Frame } from "../../protocol/src/frame-decoder.ts";
import {
  dbFraction,
  levelLines,
  levelSteps,
  minimumLineGap,
} from "../src/view/axis-labels.ts";
import { gridColumns, gridLines } from "../src/view/grid.ts";
import type {
  BeatDivisionName,
  GridDensityName,
  GridTypeName,
} from "../src/view/grid-settings.ts";
import { beatSteps, musicalGrid } from "../src/view/musical-grid.ts";
import {
  gridCoarseLevelStride,
  gridCoarseLineGap,
  gridFineBeatLineGap,
  gridFineLevelSubdivisions,
  gridFineLineGap,
  gridLevelStepDb,
  gridLevelsBelowTop,
  gridMediumLineGap,
  cancellationBridgedPoints,
  cancellationQuietShare,
  cancellationWindowSeconds,
} from "../../protocol/src/limits.ts";
import { CompareLane } from "../../protocol/src/enums.ts";
import {
  cancellationBands,
  differenceAreas,
  traceLayering,
  screenLanes,
  traceLanes,
} from "../src/render/trace-geometry.ts";

const file = new URL(
  "../../protocol/tests/data/trace-geometry.json",
  import.meta.url,
);

const round = (value: number) => Math.round(value * 1e9) / 1e9;

function laneCases() {
  const cases = [];
  const rounded = (lane: { center: number; halfHeight: number }) => ({
    center: round(lane.center),
    halfHeight: round(lane.halfHeight),
  });
  for (const layout of ["overlaid", "stacked"] as const) {
    for (const compared of [false, true]) {
      for (let count = 1; count <= 16; count++) {
        cases.push({
          count,
          layout,
          compared,
          screen: screenLanes(count, ViewLayout[layout], compared).map(rounded),
          lanes: traceLanes(count, ViewLayout[layout], compared).map(rounded),
        });
      }
    }
  }
  return cases;
}

// What a highlight draws in front and dims, for every trace highlighted and none: a lane of one,
// two and more traces (the page's own tests cover every count up to a full frame).
function layeringCases() {
  const cases = [];
  for (const layout of ["overlaid", "stacked"] as const) {
    for (const compared of [false, true]) {
      for (const count of [1, 2, 3, 5]) {
        for (let trace = -1; trace <= count; trace++) {
          cases.push({
            count,
            layout,
            compared,
            trace,
            ...traceLayering(
              count,
              ViewLayout[layout],
              compared,
              trace < 0 ? undefined : trace,
            ),
          });
        }
      }
    }
  }
  return cases;
}

function levelStepCases() {
  return [0, 4, 7.9, 8, 10, 20, 40, 80, 200, 1000].map((halfLane) => ({
    halfLane,
    steps: levelSteps(halfLane, minimumLineGap),
  }));
}

const densities = Object.keys(GridDensity) as GridDensityName[];
const divisions = Object.keys(BeatDivision) as BeatDivisionName[];
const types = Object.keys(GridType) as GridTypeName[];

// The half-lanes at which a Level step's lines change, from the gaps: where its narrowest gap
// (the last line's to the one below) reaches the step's minimum; for Fine, where each 3 dB
// interval's narrowest 1 dB gap does.
function levelThresholds(): number[] {
  const gap = (upper: number, lower: number) =>
    dbFraction(upper) - dbFraction(lower);
  const bottom = gridLevelsBelowTop * gridLevelStepDb;
  const coarse = gridCoarseLevelStride * gridLevelStepDb;
  const minor = gridLevelStepDb / gridFineLevelSubdivisions;
  const thresholds = [
    gridMediumLineGap / gap(bottom - gridLevelStepDb, bottom),
    gridCoarseLineGap / gap(bottom - coarse, bottom),
    // The lowest line to the zero line.
    gridCoarseLineGap / dbFraction(bottom),
  ];
  for (let top = 0; top < bottom; top += gridLevelStepDb) {
    const lowest = top + gridLevelStepDb - minor;
    thresholds.push(gridFineLineGap / gap(lowest, lowest + minor));
  }
  return thresholds;
}

function levelLineCases() {
  const halfLanes = [
    ...[0, 4, 7.9, 8, 10, 20, 40, 80, 200, 1000],
    ...levelThresholds().flatMap((threshold) => [
      round(threshold - 0.5),
      round(threshold + 0.5),
    ]),
  ];
  return densities.flatMap((density) =>
    halfLanes.map((halfLane) => ({
      halfLane,
      density,
      lines: levelLines(halfLane, density),
    })),
  );
}

// Beats' lines at every Time step and Beat division. Fine is written at widths either side of its
// guard: where its finer step's lines stand gridFineBeatLineGap CSS pixels apart.
function musicalCases() {
  const cases = [];
  for (const [cycleStart, span, bar] of [
    [0, 1, 4],
    [8, 4, 4],
    [16, 16, 4],
    [36, 36, 4], // Nine bars: strong lines off the bar grid.
    [3, 3, 3],
    [64, 64, 4],
    [0, 0.25, 4],
    // Two bars of 7/8 from bar 3: beats on whole quarter notes, so the odd bar line between them
    // is not drawn, as before this grid's choices (pinned, not endorsed).
    [7, 7, 3.5],
    // Eight bars of 3/4: bars at Medium, whose coarser levels (4 and 16 bars) are bars' multiples.
    [0, 24, 3],
  ] as const) {
    for (const [start, end] of [
      [0, 1],
      [0.25, 0.75],
      [0.4, 0.41],
    ] as const) {
      const visibleSpan = (end - start) * span;
      for (const division of divisions) {
        for (const time of densities) {
          const finer = beatSteps(visibleSpan, bar, {
            time: "fine",
            division,
            widthCss: Number.POSITIVE_INFINITY,
          }).step;
          const edge = (gridFineBeatLineGap * visibleSpan) / finer;
          const widths =
            time === "fine" ? [round(edge * 0.99), round(edge * 1.01)] : [1000];
          for (const widthCss of widths) {
            cases.push({
              cycleStart,
              span,
              bar,
              viewStart: start,
              viewEnd: end,
              time,
              division,
              widthCss,
              lines: musicalGrid(
                cycleStart,
                span,
                bar,
                { start, end },
                undefined,
                { time, division, widthCss },
              ).lines.map((line) => ({
                position: round(line.position),
                strong: line.strong,
              })),
            });
          }
        }
      }
    }
  }
  return cases;
}

// The Time and Level steps each type is written at: Grid at each step and each against the
// other's extremes; None and Ticks, whose zero lines no step changes, at one.
const steps: Readonly<
  Record<GridTypeName, readonly (readonly [GridDensityName, GridDensityName])[]>
> = {
  grid: [
    ...densities.map((density) => [density, density] as const),
    ["coarse", "fine"],
    ["fine", "coarse"],
  ],
  ticks: [["medium", "medium"]],
  none: [["medium", "medium"]],
};

// The grid of every type.
function gridCases() {
  const cases = [];
  for (const [width, height] of [
    [1002, 451],
    [2004, 902],
    [640, 300],
  ] as const) {
    for (const ratio of [1, 2, 1.5]) {
      for (const laneCount of [1, 2, 3, 15]) {
        for (const type of types) {
          for (const [time, level] of steps[type]) {
            const options = { type, columns: gridColumns[time], level };
            cases.push({
              width,
              height,
              ratio,
              laneCount,
              ...options,
              time,
              lines: gridLines(width, height, laneCount, ratio, options),
            });
          }
        }
      }
    }
  }
  const musical = musicalGrid(16, 16, 4, { start: 0.1, end: 0.9 }).lines;
  cases.push({
    width: 1002,
    height: 451,
    ratio: 2,
    laneCount: 1,
    type: "grid",
    columns: gridColumns.medium,
    level: "medium",
    time: "medium",
    vertical: musical,
    lines: gridLines(1002, 451, 1, 2, { verticalLines: musical }),
  });
  return cases;
}

// Where the sum of a Compare frame's tracks cancels:
// - "third": over the middle third;
// - "gaps": over the middle half, broken by a gap as long as the page bridges and one a point
//   longer, which splits it (unless the sum beside it is low for a point, which a window of some
//   points takes with the stretch);
// - "quiet": over a stretch where the tracks are quieter than cancellationQuietShare of the
//   loudest, which is not shaded, and over the last sixth, which is;
// - "tail": from the middle to two points before the frame's end, a gap the page does not bridge,
//   as nothing cancels after it;
// - "alone": over the middle third, the tracks silent everywhere else: the shading neither starts
//   before the sound nor outlasts it;
// - "all": everywhere, and "most": over the first five sixths.
type CancellationShape =
  "third" | "gaps" | "quiet" | "tail" | "alone" | "all" | "most";

// A Compare frame of `points` columns or raw points: two tracks and their sum, cancelling as
// `shape` says; no track related to this one, which the shading does not ask.
// `reach`: how many points half the window reaches, by the frame's time scale: the samples a
// min/max column holds (none unless given: columns as long as the window, each judged alone), or a
// raw frame's sample rate (unless given, 48 kHz, whose window is longer than these frames, so that
// each is judged as a whole). `visibleSamples`: a raw window's own sample count, which a
// fractional zoom leaves different from its points; `missing`: a few of the first track's points
// not finite, as samples a host sent invalid are.
interface CompareOptions {
  readonly reach?: number;
  readonly visibleSamples?: number;
  readonly missing?: boolean;
  // A deep view's points between samples: gaps bridged are that many times longer in points.
  readonly pointsPerSample?: number;
}

const hostRate = 48000;

function compareFrame(
  points: number,
  mode: FrameMode,
  shape: CancellationShape = "third",
  options: CompareOptions = {},
): Frame {
  const perPoint = mode === FrameMode.minMax ? 2 : 1;
  const pointsPerSample = options.pointsPerSample ?? 1;
  const half = cancellationWindowSeconds / 2;
  // The time scale that gives the reach: half a point clear of where it would round otherwise.
  const sampleRate =
    mode === FrameMode.raw && options.reach !== undefined
      ? Math.fround((options.reach + 0.5) / (half * pointsPerSample))
      : hostRate;
  const visibleSamples =
    mode === FrameMode.minMax
      ? Math.fround((points * half * hostRate) / ((options.reach ?? 0) + 0.5))
      : (options.visibleSamples ?? points);
  const quiet = (point: number) =>
    shape === "quiet" && point > points / 4 && point < points / 2;
  const silent = (point: number) =>
    shape === "alone" && !(point > points / 3 && point < (2 * points) / 3);
  const track = (sign: number) =>
    Float32Array.from({ length: points * perPoint }, (_, index) => {
      const point = Math.floor(index / perPoint);
      const loud = 0.5 + 0.3 * Math.sin(point / 9);
      // Well under the quiet share of the loudest (0.8).
      const level = silent(point)
        ? 0
        : quiet(point)
          ? 0.4 * cancellationQuietShare
          : loud;
      return perPoint === 2 ? (index % 2 === 0 ? -level : level) : sign * level;
    });
  const bridged = cancellationBridgedPoints * pointsPerSample;
  const gaps = [
    { from: Math.floor(points * 0.35), length: bridged },
    { from: Math.floor(points * 0.6), length: bridged + 1 },
  ];
  const cancelling = (point: number): boolean => {
    switch (shape) {
      case "third":
      case "alone":
        return point > points / 3 && point < (2 * points) / 3;
      case "gaps":
        return (
          point > points / 4 &&
          point < (3 * points) / 4 &&
          !gaps.some(
            (gap) => point >= gap.from && point < gap.from + gap.length,
          )
        );
      case "quiet":
        return quiet(point) || point > (5 * points) / 6;
      case "tail":
        return point > points / 2 && point < points - 2;
      case "all":
        return true;
      case "most":
        return point < (5 * points) / 6;
    }
  };
  const first = track(1);
  if (options.missing === true) {
    // Outside the cancelling stretch: the shading there must not change.
    first.fill(Number.NaN, 4 * perPoint, 7 * perPoint);
  }
  const second = track(1);
  const sum = Float32Array.from(first, (value, index) =>
    cancelling(Math.floor(index / perPoint)) ? value * 0.2 : value * 1.6,
  );
  return {
    mode,
    pointCount: points,
    startFraction: 0.25,
    viewStart: 0.1,
    viewEnd: 0.9,
    sampleRate,
    visibleSamples,
    pointsPerSample,
    lanes: [first, second, sum],
    comparison: {
      matches: [
        { correlation: 1, related: false, offset: Number.NaN, inverted: false },
        {
          correlation: 0.1,
          related: false,
          offset: Number.NaN,
          inverted: false,
        },
      ],
    },
  } as unknown as Frame;
}

function cancellationCases() {
  const cases = [];
  for (const mode of [FrameMode.minMax, FrameMode.raw]) {
    // Short frames, a long one (its gaps hundreds of points in, as real frames' are), a raw
    // window whose samples differ from its points, and a track with missing points; then frames
    // whose time scale gives the window a reach of some points: a stretch longer than the window
    // and one shorter, gaps inside a stretch, a quiet stretch, a stretch alone in silence; and
    // raw frames at a host's rate, where half the window is a whole number of points: shorter than
    // the window (all cancelling, and not) and longer.
    for (const [layout, shape, points, options] of [
      ["overlaid", "third", 48, { reach: 0 }],
      ["stacked", "third", 48, { reach: 0 }],
      ["stacked", "gaps", 48, { reach: 0 }],
      ["overlaid", "quiet", 48, { reach: 0 }],
      ["stacked", "gaps", 300, { reach: 0 }],
      ["overlaid", "third", 48, { reach: 0, visibleSamples: 38.6 }],
      ["overlaid", "third", 48, { reach: 0, missing: true }],
      [
        "stacked",
        "gaps",
        400,
        { reach: 0, pointsPerSample: 8, visibleSamples: 50 },
      ],
      ["stacked", "tail", 48, { reach: 0 }],
      [
        "stacked",
        "tail",
        400,
        { reach: 0, pointsPerSample: 8, visibleSamples: 50 },
      ],
      ["stacked", "third", 48, { reach: 5 }],
      ["stacked", "third", 24, { reach: 5 }],
      ["overlaid", "gaps", 300, { reach: 5 }],
      [
        "stacked",
        "gaps",
        400,
        { reach: 16, pointsPerSample: 8, visibleSamples: 50 },
      ],
      ["overlaid", "quiet", 96, { reach: 5 }],
      ["stacked", "alone", 96, { reach: 5 }],
      ["stacked", "tail", 96, { reach: 5 }],
      ["overlaid", "third", 96, { reach: 5, missing: true }],
      ["stacked", "third", 48, { reach: 60 }],
      ["stacked", "all", 48, { reach: 60 }],
      ["overlaid", "third", 48, {}],
      ["overlaid", "all", 48, { pointsPerSample: 8, visibleSamples: 5.6 }],
      ["stacked", "all", 48, { missing: true }],
      ["stacked", "most", 1500, {}],
    ] as const) {
      const raw = mode === FrameMode.raw;
      if (!raw && ("pointsPerSample" in options || !("reach" in options))) {
        continue; // Only raw frames carry points between samples, or a rate of their own.
      }
      if (!raw && "visibleSamples" in options) {
        continue; // A min/max frame's samples are its time scale.
      }
      const frame = compareFrame(points, mode, shape, options);
      const view = { start: 0.2, end: 0.8 };
      cases.push({
        mode: mode === FrameMode.minMax ? "minMax" : "raw",
        layout,
        pointCount: frame.pointCount,
        startFraction: frame.startFraction,
        frameViewStart: frame.viewStart,
        frameViewEnd: frame.viewEnd,
        sampleRate: frame.sampleRate,
        visibleSamples: frame.visibleSamples,
        pointsPerSample: frame.pointsPerSample,
        lanes: frame.lanes.map((values) => Array.from(values)),
        viewStart: view.start,
        viewEnd: view.end,
        bands: Array.from(
          cancellationBands(frame, { layout: ViewLayout[layout], view }),
          round,
        ),
      });
    }
  }
  return cases;
}

// A Compare frame showing the difference: this track, one or two other tracks and the difference.
// Along the frame the other track is this one louder (gained), then quieter (lost), then the
// same for a few points (nothing either way), then flipped (each on its own side of zero).
// `own`: this track's lane, not always the first; `missing`: a few points not finite.
interface DifferenceOptions {
  readonly others?: 1 | 2;
  readonly own?: number;
  readonly missing?: boolean;
}

function differenceFrame(
  points: number,
  mode: FrameMode,
  options: DifferenceOptions = {},
): { frame: Frame; own: number } {
  const columns = mode === FrameMode.minMax;
  const perPoint = columns ? 2 : 1;
  const others = options.others ?? 1;
  const own = options.own ?? 0;
  const value = (point: number) => 0.6 * Math.sin(point / 7);
  const gain = (point: number) =>
    point < points / 3
      ? 1.4
      : point < points / 2
        ? 0.6
        : point < points / 2 + 4
          ? 1
          : -0.8;
  // A column reaches a little either side of its value, so some columns lie across zero.
  const block = (scale: (point: number) => number) =>
    Float32Array.from({ length: points * perPoint }, (_, index) => {
      const point = Math.floor(index / perPoint);
      const centre = scale(point) * value(point);
      return columns ? centre + (index % 2 === 0 ? -0.1 : 0.1) : centre;
    });
  const mine = block(() => 1);
  if (options.missing === true) {
    mine.fill(Number.NaN, 5 * perPoint, 8 * perPoint);
  }
  const copies = Array.from({ length: others }, () =>
    block((point) => gain(point) / others),
  );
  const difference = Float32Array.from(mine, (sample, index) =>
    copies.reduce((left, copy) => left - (copy[index] ?? 0), sample),
  );
  const tracks = [...copies];
  tracks.splice(own, 0, mine);
  return {
    frame: {
      mode,
      pointCount: points,
      startFraction: 0.25,
      viewStart: 0.1,
      viewEnd: 0.9,
      visibleSamples: points,
      pointsPerSample: 1,
      lanes: [...tracks, difference],
      comparison: { lane: CompareLane.difference, matches: [] },
    } as unknown as Frame,
    own,
  };
}

function differenceCases() {
  const cases = [];
  for (const mode of [FrameMode.minMax, FrameMode.raw]) {
    for (const options of [
      {},
      { others: 2 },
      { own: 1 },
      { missing: true },
    ] as const) {
      const { frame, own } = differenceFrame(60, mode, options);
      const areas = differenceAreas(frame, own) ?? [];
      cases.push({
        mode: mode === FrameMode.minMax ? "minMax" : "raw",
        pointCount: frame.pointCount,
        lanes: frame.lanes.map((values) => Array.from(values)),
        own,
        // The five blocks one after another; a part absent at a point is null (JSON has no NaN).
        areas: areas.flatMap((part) => Array.from(part)),
      });
    }
  }
  return cases;
}

const vectors = {
  description:
    "Geometry the macOS editor draws natively, computed from the page's helpers (ui/tests/trace-geometry-vectors.test.ts) and read by the editor's C++ tests. Write again with ORIZON_UPDATE_VECTORS=1.",
  lanes: laneCases(),
  levelSteps: levelStepCases(),
  levelLines: levelLineCases(),
  musical: musicalCases(),
  grid: gridCases(),
  cancellation: cancellationCases(),
  difference: differenceCases(),
  layering: layeringCases(),
};

test("the page's geometry still gives the shared cases", () => {
  if (process.env["ORIZON_UPDATE_VECTORS"] === "1") {
    writeFileSync(file, `${JSON.stringify(vectors, null, 2)}\n`);
  }
  const kept: unknown = JSON.parse(readFileSync(file, "utf8"));
  expect(JSON.parse(JSON.stringify(vectors))).toEqual(kept);
});
