import { describe, expect, test } from "vitest";

import {
  ChannelView,
  FrameMode,
  ViewLayout,
} from "../../protocol/src/enums.ts";
import { CompareLane } from "../../protocol/src/enums.ts";
import type { Frame, Match } from "../../protocol/src/frame-decoder.ts";
import {
  cancellationBridgedPoints,
  cancellationDb,
  cancellationQuietShare,
  cancellationWindowSeconds,
  maxLanes,
} from "../../protocol/src/limits.ts";
import {
  cancellationBands,
  cancellationLevels,
  columnPosition,
  differenceAreas,
  differenceParts,
  coverageAttachments,
  coverageSlot,
  coverageTargets,
  fullScale,
  traceLayering,
  playheadEdges,
  pointPosition,
  screenLaneOf,
  screenLanes,
  sumCancellation,
  traceInScreenLane,
  traceLanes,
  tracesPerPass,
} from "../src/render/trace-geometry.ts";

function frame(
  mode: FrameMode,
  views: [ChannelView, number[]][],
  startFraction = 0,
): Frame {
  const first = views[0]?.[1] ?? [];
  return {
    mode,
    triggered: true,
    frozen: false,
    freeRunning: false,
    pointCount: mode === FrameMode.minMax ? first.length / 2 : first.length,
    startFraction,
    peak: 0,
    rms: 0,
    truePeak: Number.NaN,
    dcOffset: Number.NaN,
    loudness: Number.NaN,
    correlation: Number.NaN,
    synced: false,
    limited: false,
    partial: false,
    noTempo: false,
    cursor: undefined,
    gridColumn: undefined,
    cycleStart: 0,
    cycleSeconds: 0,
    panReach: 0,
    invalidSamples: 0,
    invalidLanes: 0,
    sampleRate: 48000,
    spanSeconds: 0,
    readoutView: ChannelView.mid,
    triggerView: ChannelView.mid,
    triggerPosition: undefined,
    spanQuarterNotes: 0,
    barQuarterNotes: 0,
    viewStart: 0,
    viewEnd: 1,
    visibleSamples: 0,
    pointsPerSample: 1,
    views: new Map(
      views.map(([view, values]) => [view, new Float32Array(values)]),
    ),
    lanes: [],
    laneSet: 0,
    comparison: undefined,
  };
}

const ys = (vertices: Float32Array) =>
  vertices.filter((_, index) => index % 2 === 1);
const xs = (vertices: Float32Array) =>
  vertices.filter((_, index) => index % 2 === 0);

describe("trace placement", () => {
  test("places columns and raw points by the part of the span a frame covers", () => {
    const zoomed = {
      ...frame(FrameMode.raw, [[ChannelView.left, [0, 0, 0, 0, 0]]]),
      viewStart: 0.25,
      viewEnd: 0.5,
      visibleSamples: 4,
      startFraction: 0.5,
    };
    expect(columnPosition(zoomed, 0)).toBeCloseTo(0.25);
    expect(columnPosition(zoomed, 5)).toBeCloseTo(0.5);
    expect(pointPosition(zoomed, 0.5)).toBeCloseTo(0.25);
    expect(pointPosition(zoomed, 4.5)).toBeCloseTo(0.5);
  });

  test("places a reconstructed frame's samples on their samples, the wave between them", () => {
    // Eight points per sample: point 8k is sample k, point 8k + 4 halfway to the next.
    const deep = {
      ...frame(FrameMode.raw, [
        [ChannelView.left, new Array<number>(33).fill(0)],
      ]),
      viewStart: 0.25,
      viewEnd: 0.5,
      visibleSamples: 4,
      startFraction: 0.5,
      pointsPerSample: 8,
    };
    const sample = (k: number) => 0.25 + ((k - 0.5) / 4) * 0.25;
    for (let k = 0; k <= 4; k++) {
      expect(pointPosition(deep, 8 * k)).toBeCloseTo(sample(k), 12);
    }
    expect(pointPosition(deep, 12)).toBeCloseTo(sample(1.5), 12);
  });

  test("maps the vertical scale in dBFS to full scale", () => {
    expect(fullScale(0)).toBe(1);
    expect(fullScale(-6)).toBeCloseTo(0.501, 3);
  });
});

// Every layout, with and without a Compare frame, at every trace count a frame can carry.
const laneCases = (Object.keys(ViewLayout) as (keyof typeof ViewLayout)[])
  .flatMap((layout) => [false, true].map((compared) => ({ layout, compared })))
  .flatMap((entry) =>
    Array.from({ length: maxLanes }, (_, index) => ({
      ...entry,
      count: index + 1,
    })),
  );

describe("lanes", () => {
  test.each(laneCases)(
    "$layout, compared $compared, $count traces: the screen's lanes tile it and hold every trace",
    ({ layout, compared, count }) => {
      const screen = screenLanes(count, ViewLayout[layout], compared);
      // From the top down, edge to edge, none overlapping.
      let top = 1;
      for (const lane of screen) {
        expect(lane.center + lane.halfHeight).toBeCloseTo(top, 12);
        top = lane.center - lane.halfHeight;
      }
      expect(top).toBeCloseTo(-1, 12);
      const traces = traceLanes(count, ViewLayout[layout], compared);
      expect(traces).toHaveLength(count);
      for (const lane of traces) {
        expect(screen).toContainEqual(lane);
      }
    },
  );

  test.each(laneCases)(
    "$layout, compared $compared, $count traces: stacked traces each get a lane, overlaid tracks share one and Compare's lane is never on them",
    ({ layout, compared, count }) => {
      const screen = screenLanes(count, ViewLayout[layout], compared);
      const traces = traceLanes(count, ViewLayout[layout], compared);
      if (layout === "stacked") {
        expect(traces).toEqual(screen);
      } else if (compared && count > 1) {
        // The tracks overlaid in the upper half, Compare's lane alone in the lower half.
        expect(screen).toEqual([
          { center: 0.5, halfHeight: 0.5 },
          { center: -0.5, halfHeight: 0.5 },
        ]);
        for (const lane of traces.slice(0, -1)) {
          expect(lane).toEqual(screen[0]);
        }
        expect(traces.at(-1)).toEqual(screen[1]);
      } else {
        expect(screen).toEqual([{ center: 0, halfHeight: 1 }]);
      }
    },
  );

  test.each(laneCases)(
    "$layout, compared $compared, $count traces: a lane holding one trace reads it, a shared lane the trace the readouts read",
    ({ layout, compared, count }) => {
      const screen = screenLanes(count, ViewLayout[layout], compared);
      const traces = traceLanes(count, ViewLayout[layout], compared);
      // This track's lane, wherever it is among the tracks (never Compare's, which is last).
      const tracks = compared && count > 1 ? count - 1 : count;
      for (let read = 0; read < tracks; read++) {
        screen.forEach((lane, index) => {
          const holding = traces.flatMap((trace, at) =>
            trace.center === lane.center && trace.halfHeight === lane.halfHeight
              ? [at]
              : [],
          );
          expect(
            traceInScreenLane(count, ViewLayout[layout], compared, index, read),
          ).toBe(holding.length === 1 ? holding[0] : read);
        });
      }
    },
  );
});

// Display scales in use: macOS (1, 2), Windows (1.25, 1.5, 1.75, 3) and browser zoom.
describe.each([1, 1.25, 1.5, 1.75, 2, 3])("playhead at %sx", (pixelRatio) => {
  const widthPixels = Math.round(737 * pixelRatio);
  const positions = Array.from({ length: 2001 }, (_, step) => step / 2000);
  const placed = positions.map((position) => {
    const { left, right } = playheadEdges(position, widthPixels, pixelRatio);
    return {
      position,
      left: ((left + 1) / 2) * widthPixels,
      right: ((right + 1) / 2) * widthPixels,
    };
  });

  // A line straddling pixels is antialiased into a dimmer, wider one, by a different amount at
  // each subpixel position: as it sweeps, it flickers.
  test("covers whole device pixels at every position, so it does not flicker as it moves", () => {
    for (const { left, right } of placed) {
      expect(left).toBeCloseTo(Math.round(left), 6);
      expect(right).toBeCloseTo(Math.round(right), 6);
    }
  });

  // A CSS pixel in whole device pixels, as a 1px border is: thinner on a 2x screen would be
  // half as bright.
  test("keeps one width: a CSS pixel snapped down to whole device pixels, at least one", () => {
    const widths = new Set(
      placed.map(({ left, right }) => (right - left).toFixed(6)),
    );
    expect(widths.size).toBe(1);
    const width = Number([...widths][0]);
    expect(width).toBeGreaterThanOrEqual(1);
    expect(width).toBeLessThanOrEqual(Math.max(1, pixelRatio));
    expect(width).toBeGreaterThan(pixelRatio - 1);
  });

  // Zoomed or panned away, the playhead can be left of the screen: the dimmed previous cycle,
  // which starts at its left edge, then covers the whole screen.
  test.each([-1e-4, -0.5, -3])(
    "is left of the screen at position %s",
    (position) => {
      const { left } = playheadEdges(position, widthPixels, pixelRatio);
      expect(left).toBeLessThanOrEqual(-1);
    },
  );

  // At the screen's edges too: there the screen clips it, as it always has.
  test("stays centred on its position to the nearest device pixel", () => {
    let previous = -Infinity;
    for (const { position, left, right } of placed) {
      expect(
        Math.abs((left + right) / 2 - position * widthPixels),
      ).toBeLessThanOrEqual(0.5 + 1e-6);
      expect(left).toBeGreaterThanOrEqual(previous - 1e-6);
      previous = left;
    }
  });
});

// Compare's shading. The rule reads how much audio a point holds, so the frames here say it: the
// hand-written ones are of columns as long as the window, each judged alone as columns were before
// there was a window; the others are built from signals, and take every length from the limits
// (w, the window, and the bridged gap), so that either can change.
describe("cancellation bands", () => {
  const layout = { layout: ViewLayout.stacked };
  const w = cancellationWindowSeconds;
  const rate = 48000;
  // Each lane's match against this track: this track's own is zeros, never related.
  const own = { correlation: 0, related: false, offset: 0, inverted: false };
  // The last lane a sum, as Compare shows unless asked for the difference.
  const asSum = { lane: CompareLane.sum, nullDepth: Number.NaN };
  const alike = { correlation: 0.9, related: true, offset: 0, inverted: false };
  const apart = {
    correlation: 0.01,
    related: false,
    offset: 0,
    inverted: false,
  };
  const unmeasured = {
    correlation: Number.NaN,
    related: false,
    offset: Number.NaN,
    inverted: false,
  };
  const relatedMatches = [own, alike, alike];
  const unrelatedMatches = [own, apart, apart];
  const matchStates = [
    ["related", relatedMatches],
    ["unrelated", unrelatedMatches],
    ["not measured", [own, unmeasured, unmeasured]],
  ] as const;
  // Columns as long as the window: each is judged alone.
  const alone = (columns: number) => ({ visibleSamples: columns * rate * w });
  const compareFrame = (sum: number[]) => ({
    ...frame(FrameMode.minMax, [[ChannelView.left, [0, 0, 0, 0, 0, 0, 0, 0]]]),
    ...alone(4),
    views: new Map(),
    lanes: [
      new Float32Array([-0.5, 0.5, -0.5, 0.5, -0.5, 0.5, -0.5, 0.5]),
      new Float32Array([-0.4, 0.4, -0.4, 0.4, -0.4, 0.4, -0.4, 0.4]),
      new Float32Array(sum),
    ],
    comparison: {
      ...asSum,
      sumGain: -3,
      fixedGain: 3,
      matches: relatedMatches,
    },
  });

  type Signal = (seconds: number) => number;
  // A Compare frame of min/max columns of `samplesPerColumn` samples at `sampleRate`, over
  // `seconds`, of these tracks and their sum.
  const columnsOf = (
    tracks: readonly Signal[],
    seconds: number,
    samplesPerColumn: number,
    matches: readonly Match[] = unrelatedMatches,
    sampleRate = rate,
  ) => {
    const columns = Math.floor((seconds * sampleRate) / samplesPerColumn);
    const lanes = Array.from(
      { length: tracks.length + 1 },
      () => new Float32Array(columns * 2),
    );
    for (let column = 0; column < columns; column++) {
      const low = lanes.map(() => 0);
      const high = lanes.map(() => 0);
      for (let i = 0; i < samplesPerColumn; i++) {
        const t = (column * samplesPerColumn + i) / sampleRate;
        let sum = 0;
        tracks.forEach((track, lane) => {
          const value = track(t);
          sum += value;
          low[lane] = Math.min(low[lane] ?? 0, value);
          high[lane] = Math.max(high[lane] ?? 0, value);
        });
        low[tracks.length] = Math.min(low[tracks.length] ?? 0, sum);
        high[tracks.length] = Math.max(high[tracks.length] ?? 0, sum);
      }
      lanes.forEach((lane, index) => {
        lane[column * 2] = low[index] ?? 0;
        lane[column * 2 + 1] = high[index] ?? 0;
      });
    }
    return {
      ...frame(FrameMode.minMax, [[ChannelView.left, [0, 0]]]),
      sampleRate,
      pointCount: columns,
      visibleSamples: columns * samplesPerColumn,
      views: new Map(),
      lanes,
      comparison: { ...asSum, sumGain: 0, fixedGain: 0, matches },
    };
  };
  // The stretches shaded, in seconds from the frame's start, of a frame that shows `seconds`.
  const marksOf = (shown: Frame, seconds: number): [number, number][] => {
    const x = xs(cancellationBands(shown, layout));
    const marks: [number, number][] = [];
    for (let quad = 0; quad < x.length; quad += 6) {
      marks.push([
        (((x[quad] ?? 0) + 1) / 2) * seconds,
        (((x[quad + 1] ?? 0) + 1) / 2) * seconds,
      ]);
    }
    return marks;
  };
  const tone =
    (hertz: number, level = 1, phase = 0): Signal =>
    (t) =>
      level * Math.sin(2 * Math.PI * hertz * t + phase);
  // A tone of many cycles a window: beside a stretch, its sum with another cannot stay low for
  // longer than a cycle. And tones of a cycle or two a window, whose sum can for some milliseconds.
  const high = 40 / w;
  const low = 1.4 / w;
  // Column lengths, in samples at `sampleRate`: a few samples; a small part of the window; just
  // under and just over half the window, where a column begins to be judged alone; long.
  const columnKinds = (sampleRate: number) =>
    [
      ["a few samples a column", 4],
      ["columns a small part of the window", Math.round((sampleRate * w) / 25)],
      ["columns just under half the window", Math.floor((sampleRate * w) / 2)],
      [
        "columns just over half the window",
        Math.floor((sampleRate * w) / 2) + 1,
      ],
      ["columns of two windows", Math.round(sampleRate * 2 * w)],
    ] as const;
  // Two tracks that cancel from `from` for `length` seconds: the second is the first negated
  // there, and `beside` elsewhere.
  const cancelling =
    (first: Signal, beside: Signal, from: number, length: number) =>
    (t: number) => (t >= from && t < from + length ? -first(t) : beside(t));

  test.each(matchStates)(
    "shade tracks that cancel for part of the view, their match %s",
    (_, matches) => {
      // A kick against a bass is not the same sound twice, so it matches nowhere clearly; where
      // their sum falls is shaded all the same.
      const seconds = 12 * w;
      const first = tone(high);
      const shown = columnsOf(
        [first, cancelling(first, tone(2.37 * high, 0.8), 4 * w, 3 * w)],
        seconds,
        Math.round((rate * w) / 25),
        matches,
      );
      const marks = marksOf(shown, seconds);
      expect(marks).toHaveLength(1);
      expect(marks[0]?.[0]).toBeCloseTo(4 * w, 2);
      expect(marks[0]?.[1]).toBeCloseTo(7 * w, 2);
    },
  );

  // The sample rates hosts run at.
  const rates = [44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000];
  describe.each(rates)("at %i Hz", (sampleRate) => {
    test.each(columnKinds(sampleRate))(
      "mark a stretch that cancels for a window or longer, and no shorter one: %s",
      (_, samplesPerColumn) => {
        const column = samplesPerColumn / sampleRate;
        const short = column <= w / 20;
        // Longer than any window the columns give: two windows, or three columns.
        const long = Math.max(2 * w, 3 * column);
        const seconds = 6 * long;
        const from = 2 * long;
        const first = tone(high);
        const beside = tone(2.37 * high, 0.8);
        const marks = (length: number) =>
          marksOf(
            columnsOf(
              [first, cancelling(first, beside, from, length)],
              seconds,
              samplesPerColumn,
              relatedMatches,
              sampleRate,
            ),
            seconds,
          );
        // Beside tones of many cycles a window, the mark's ends are the stretch's: to a point,
        // and a cycle of what stands beside it.
        const near = column + 1 / high;
        const whole = marks(long);
        expect(whole).toHaveLength(1);
        expect(Math.abs((whole[0]?.[0] ?? 0) - from)).toBeLessThanOrEqual(near);
        expect(
          Math.abs((whole[0]?.[1] ?? 0) - (from + long)),
        ).toBeLessThanOrEqual(near);
        // Under half a window, no column length marks it.
        expect(marks(0.4 * w)).toHaveLength(0);
        if (short) {
          // Where points are short the window is itself: a little under it is not marked, a
          // little over it is.
          expect(marks(0.8 * w)).toHaveLength(0);
          const just = marks(1.2 * w);
          expect(just).toHaveLength(1);
          expect(Math.abs((just[0]?.[0] ?? 0) - from)).toBeLessThanOrEqual(
            near,
          );
          expect(
            Math.abs((just[0]?.[1] ?? 0) - (from + 1.2 * w)),
          ).toBeLessThanOrEqual(near);
        }
      },
    );
  });

  // A raw frame draws samples, not columns, so a view of it longer than the window exists only at
  // the lower rates: its window is counted in drawn points, several a sample in a wide editor.
  test.each(
    [44100, 48000].flatMap((sampleRate) =>
      [1, 2].map((pointsPerSample) => [sampleRate, pointsPerSample] as const),
    ),
  )(
    "mark a stretch of a window or longer in a raw view at %i Hz, %i points a sample, and no shorter one",
    (sampleRate, pointsPerSample) => {
      const seconds = 2.6 * w;
      const samples = Math.round(seconds * sampleRate);
      const from = 0.7 * w;
      const first = tone(high);
      const beside = tone(2.37 * high, 0.8);
      const marks = (length: number) => {
        const tracks = [first, cancelling(first, beside, from, length)];
        const held = (signal: Signal) =>
          Float32Array.from({ length: samples * pointsPerSample }, (_, i) =>
            signal(Math.floor(i / pointsPerSample) / sampleRate),
          );
        return marksOf(
          {
            ...frame(FrameMode.raw, [[ChannelView.left, [0]]]),
            sampleRate,
            pointCount: samples * pointsPerSample,
            visibleSamples: samples,
            pointsPerSample,
            views: new Map(),
            lanes: [
              ...tracks.map(held),
              held((t) => tracks.reduce((sum, track) => sum + track(t), 0)),
            ],
            comparison: {
              ...asSum,
              sumGain: 0,
              fixedGain: 0,
              matches: unrelatedMatches,
            },
          },
          seconds,
        );
      };
      // To a sample, and a cycle of what stands beside the stretch.
      const near = 1 / sampleRate + 1 / high;
      const whole = marks(1.2 * w);
      expect(whole).toHaveLength(1);
      expect(Math.abs((whole[0]?.[0] ?? 0) - from)).toBeLessThanOrEqual(near);
      expect(
        Math.abs((whole[0]?.[1] ?? 0) - (from + 1.2 * w)),
      ).toBeLessThanOrEqual(near);
      expect(marks(0.8 * w)).toHaveLength(0);
    },
  );

  // Beside low tones the sum can be low for some milliseconds right next to the stretch, by
  // their phase: the dip the rule sees is that much longer. The mark still holds the whole
  // stretch, and runs on by less than a window.
  const phases = [0, 1, 2, 3].map((k) => (k * Math.PI) / 4);
  const besideLowTones = (
    level: number,
    samplesPerColumn: number,
    phase: number,
  ) => {
    const seconds = 14 * w;
    const from = 5 * w;
    const length = 4 * w;
    const hit = tone(low);
    const shown = columnsOf(
      [
        (t) =>
          t >= from && t < from + length
            ? hit(t)
            : tone(1.1 * low, level, phase)(t),
        (t) =>
          t >= from && t < from + length
            ? -hit(t)
            : tone(1.65 * low, level, 2 * phase + 1)(t),
      ],
      seconds,
      samplesPerColumn,
    );
    const column = samplesPerColumn / rate;
    const over = marksOf(shown, seconds).filter(
      ([start, end]) => start < from + length && end > from,
    );
    expect(over).toHaveLength(1);
    const [start, end] = over[0] ?? [0, 0];
    expect(start).toBeLessThanOrEqual(from + column);
    expect(end).toBeGreaterThanOrEqual(from + length - column);
    const most = w + (cancellationBridgedPoints + 1) * column;
    expect(from - start).toBeLessThan(most);
    expect(end - (from + length)).toBeLessThan(most);
  };
  describe.each([
    ["a small part of the window", Math.round((rate * w) / 25)],
    ["just under half the window", Math.floor((rate * w) / 2)],
  ] as const)("on columns %s", (_, samplesPerColumn) => {
    test.each(phases)(
      "hold a stretch beside low tones as loud, and run on by less than a window (phase %f)",
      (phase) => {
        besideLowTones(0.8, samplesPerColumn, phase);
      },
    );
    test.each(phases)(
      "hold a stretch beside tones 10 dB quieter, and run on by less than a window (phase %f)",
      (phase) => {
        besideLowTones(0.316, samplesPerColumn, phase);
      },
    );

    test("start a mark with the sound and end it where the sound falls quiet", () => {
      // A decaying hit and its flipped copy, silence before and after: nothing is shaded before
      // the hit begins, nor once it has fallen under the quiet limit.
      const seconds = 12 * w;
      const from = 2 * w;
      const decay = 1.5 * w;
      const hit: Signal = (t) =>
        t >= from && t < from + 9 * w
          ? Math.exp(-(t - from) / decay) * tone(high)(t - from)
          : 0;
      const shown = columnsOf(
        [hit, (t) => -hit(t)],
        seconds,
        samplesPerColumn,
        relatedMatches,
      );
      const column = samplesPerColumn / rate;
      const marks = marksOf(shown, seconds);
      expect(marks).toHaveLength(1);
      const [start, end] = marks[0] ?? [0, 0];
      expect(Math.abs(start - from)).toBeLessThanOrEqual(column);
      const quiet = from + decay * Math.log(1 / cancellationQuietShare);
      // To a point either way, and the columns the window is rounded to.
      expect(Math.abs(end - quiet)).toBeLessThanOrEqual(3 * column + 1 / high);
    });
  });

  describe.each([
    ["a small part of the window", Math.round((rate * w) / 25)],
    ["of two windows", Math.round(rate * 2 * w)],
  ] as const)("on columns %s", (_, samplesPerColumn) => {
    const column = samplesPerColumn / rate;
    const long = Math.max(4 * w, 12 * column);
    const seconds = 4 * long;
    const from = long;
    const first = tone(high);
    // The tracks in step for `points` columns inside the stretch: a click on both that does not
    // cancel.
    const withBlip = (points: number) => {
      const blip = (Math.round((from + long / 2) / column) + 0) * column;
      return marksOf(
        columnsOf(
          [
            first,
            (t) =>
              t >= blip && t < blip + points * column
                ? first(t)
                : cancelling(first, tone(2.37 * high, 0.8), from, long)(t),
          ],
          seconds,
          samplesPerColumn,
          relatedMatches,
        ),
        seconds,
      );
    };
    test("bridge a short gap in a cancelling stretch", () => {
      expect(withBlip(cancellationBridgedPoints)).toHaveLength(1);
    });
    test("leave a longer gap in a cancelling stretch", () => {
      const marks = withBlip(cancellationBridgedPoints + 1);
      expect(marks).toHaveLength(2);
      expect((marks[1]?.[0] ?? 0) - (marks[0]?.[1] ?? 0)).toBeCloseTo(
        (cancellationBridgedPoints + 1) * column,
        6,
      );
    });
  });

  // Tracks that are only out of step: their sum crosses zero while they do not, but it is as loud
  // as either, and nothing cancels. Compared point by point they were striped at every crossing.
  describe.each([
    ["related", relatedMatches],
    ["unrelated", unrelatedMatches],
  ] as const)("tracks out of step, %s", (_, matches) => {
    test.each(columnKinds(rate))(
      "leave two low tones a quarter cycle apart unshaded: %s",
      (...[, samplesPerColumn]) => {
        const seconds = Math.max(16 * w, (samplesPerColumn / rate) * 12);
        for (const phase of phases) {
          const shown = columnsOf(
            [tone(low, 1, phase), tone(low, 1, phase + Math.PI / 2)],
            seconds,
            samplesPerColumn,
            matches,
          );
          expect(cancellationBands(shown, layout)).toHaveLength(0);
        }
      },
    );
    test.each(columnKinds(rate))(
      "leave a low wave with a second harmonic, a quarter cycle on, unshaded: %s",
      (...[, samplesPerColumn]) => {
        const seconds = Math.max(16 * w, (samplesPerColumn / rate) * 12);
        const wave =
          (phase: number): Signal =>
          (t) =>
            tone(0.78 / w, 1, phase)(t) +
            tone(1.56 / w, 0.6, 2 * phase + 0.5)(t);
        for (const phase of phases) {
          const shown = columnsOf(
            [wave(phase), wave(phase + Math.PI / 2)],
            seconds,
            samplesPerColumn,
            matches,
          );
          expect(cancellationBands(shown, layout)).toHaveLength(0);
        }
      },
    );
  });

  // Two unrelated noises: the peak of their sum over a point of a few samples falls 3 dB under
  // the louder one's by chance, which a window does not.
  describe.each([
    ["related", relatedMatches],
    ["unrelated", unrelatedMatches],
  ] as const)("unrelated noise, its match %s", (_, matches) => {
    const noises = (count: number) => {
      let seed = 11;
      const noise = () => {
        seed = (seed * 1103515245 + 12345) % 2147483648;
        return seed / 2147483648 - 0.5;
      };
      const a = Float32Array.from({ length: count }, noise);
      const b = Float32Array.from({ length: count }, noise);
      return [a, b] as const;
    };
    const covered = (shown: Frame) => {
      const x = xs(cancellationBands(shown, layout));
      let share = 0;
      for (let quad = 0; quad < x.length; quad += 6) {
        share += Math.abs((x[quad + 1] ?? 0) - (x[quad] ?? 0)) / 2;
      }
      return share;
    };
    test.each([2, 4, 6, 12, 20, 48, 200])(
      "stays unshaded at %i samples a column",
      (samplesPerColumn) => {
        const columns = 2000;
        const [a, b] = noises(columns * samplesPerColumn);
        const at = (values: Float32Array) => (t: number) =>
          values[Math.round(t * rate)] ?? 0;
        const shown = columnsOf(
          [at(a), at(b)],
          (columns * samplesPerColumn) / rate,
          samplesPerColumn,
          matches,
        );
        expect(covered(shown)).toBeLessThan(0.02);
      },
    );
    test.each([250, 500, 1000])(
      "stays unshaded in a raw frame of %i samples",
      (samples) => {
        const pointsPerSample = 4;
        const [a, b] = noises(samples);
        const held = (value: (sample: number) => number) =>
          Float32Array.from({ length: samples * pointsPerSample }, (_, i) =>
            value(Math.floor(i / pointsPerSample)),
          );
        const raw = {
          ...frame(FrameMode.raw, [[ChannelView.left, [0]]]),
          pointCount: samples * pointsPerSample,
          visibleSamples: samples,
          pointsPerSample,
          views: new Map(),
          lanes: [
            held((k) => a[k] ?? 0),
            held((k) => b[k] ?? 0),
            held((k) => (a[k] ?? 0) + (b[k] ?? 0)),
          ],
          comparison: { ...asSum, sumGain: 0, fixedGain: 0, matches },
        };
        expect(covered(raw)).toBeLessThan(0.02);
      },
    );
  });

  test("shade tracks that beat where their sum dips, related or not", () => {
    // Two steady tones a little apart in pitch: their sum swells and dips at the difference, three
    // times a second here, and is shaded in each dip.
    const seconds = 1;
    const shown = columnsOf([tone(220, 0.5), tone(223, 0.5)], seconds, 48);
    const marks = marksOf(shown, seconds);
    const dips = [1 / 6, 1 / 2, 5 / 6];
    for (const dip of dips) {
      expect(marks.some(([start, end]) => start < dip && end > dip)).toBe(true);
    }
    // Each mark within the third of the beat's period around a dip.
    for (const [start, end] of marks) {
      expect(
        dips.some((dip) => start > dip - 1 / 18 && end < dip + 1 / 18),
      ).toBe(true);
    }
  });

  // The difference of the compared tracks is small where they agree: that is what it is for,
  // not a cancellation to mark, so the same frame as a difference is not shaded.
  test("leave the difference unshaded", () => {
    const cancelling = compareFrame([0, 0, 0, 0, 0, 0, 0, 0]);
    expect(cancellationBands(cancelling, layout).length).toBeGreaterThan(0);
    const difference = {
      ...cancelling,
      comparison: {
        ...cancelling.comparison,
        lane: CompareLane.difference,
        nullDepth: -60,
      },
    };
    expect(cancellationBands(difference, layout)).toHaveLength(0);
  });

  // A view shorter than the window has no audio around it to judge by: it is judged as a whole,
  // by the largest peaks in view.
  describe("a view shorter than the window", () => {
    const samples = Math.round((rate * w) / 8);
    const pointsPerSample = 4;
    const rawOf = (tracks: readonly Signal[]) => {
      const held = (signal: Signal) =>
        Float32Array.from({ length: samples * pointsPerSample }, (_, i) =>
          signal(Math.floor(i / pointsPerSample) / rate),
        );
      return {
        ...frame(FrameMode.raw, [[ChannelView.left, [0]]]),
        pointCount: samples * pointsPerSample,
        visibleSamples: samples,
        pointsPerSample,
        views: new Map(),
        lanes: [
          ...tracks.map(held),
          held((t) => tracks.reduce((sum, track) => sum + track(t), 0)),
        ],
        comparison: {
          ...asSum,
          sumGain: 0,
          fixedGain: 0,
          matches: unrelatedMatches,
        },
      };
    };
    test("is shaded across where a track meets its flipped copy", () => {
      const raw = rawOf([tone(low), tone(low, -1)]);
      const x = xs(cancellationBands(raw, layout));
      expect(x.length).toBe(6);
      expect(Math.min(...x)).toBeCloseTo(-1 + 2 * pointPosition(raw, 0));
      expect(Math.max(...x)).toBeCloseTo(
        -1 + 2 * pointPosition(raw, raw.pointCount),
      );
    });
    test("is not shaded where the sum in view is as loud as the louder track", () => {
      const raw = rawOf([tone(high), tone(2.37 * high, 0.8)]);
      expect(cancellationBands(raw, layout)).toHaveLength(0);
    });
  });

  test("mark a stretch that runs to the view's edge", () => {
    const seconds = 12 * w;
    const from = seconds - 2 * w;
    const first = tone(high);
    const samplesPerColumn = Math.round((rate * w) / 25);
    const marks = marksOf(
      columnsOf(
        [first, cancelling(first, tone(2.37 * high, 0.8), from, 3 * w)],
        seconds,
        samplesPerColumn,
      ),
      seconds,
    );
    expect(marks).toHaveLength(1);
    expect(Math.abs((marks[0]?.[0] ?? 0) - from)).toBeLessThanOrEqual(
      samplesPerColumn / rate + 1 / high,
    );
    expect(marks[0]?.[1]).toBeCloseTo(seconds, 6);
  });

  // In a sweep the audio right of the playhead is the cycle before's, here one that cancelled
  // throughout. A mark is judged from the audio within a window of it, so beside low tones its
  // end can move while the playhead is near; a window past it, what is yet to be replaced
  // further on cannot move it.
  test("keep a mark where it is once the playhead is a window past it", () => {
    const seconds = 12 * w;
    const from = 3 * w;
    const samplesPerColumn = Math.round((rate * w) / 25);
    const first = tone(low);
    const second = cancelling(first, tone(2.37 * low, 0.8), from, 2 * w);
    const before = tone(1.7 * low, 0.9);
    const sweptTo = (playhead: number) => {
      const swept =
        (now: Signal, old: Signal): Signal =>
        (t) =>
          t < playhead ? now(t) : old(t);
      return marksOf(
        columnsOf(
          [swept(first, before), swept(second, (t) => -before(t))],
          seconds,
          samplesPerColumn,
        ),
        seconds,
      );
    };
    const [mark] = sweptTo(seconds);
    // A window past the mark's end, and the gap that would still be bridged.
    const settled =
      (mark?.[1] ?? 0) +
      w +
      ((cancellationBridgedPoints + 2) * samplesPerColumn) / rate;
    expect(settled).toBeLessThan(seconds);
    expect(sweptTo(settled)[0]).toEqual(mark);
    // With the playhead at its end, the mark runs on into the cycle before's cancelling.
    expect(sweptTo(mark?.[1] ?? 0)[0]?.[1]).toBeCloseTo(seconds, 6);
  });

  // A Compare frame of min/max columns with these peak levels per column, for the two tracks and
  // their sum, each column judged alone.
  const columnsFrame = (a: number[], b: number[], sum: number[]) => {
    const columns = (levels: number[]) =>
      new Float32Array(levels.flatMap((level) => [-level, level]));
    return {
      ...frame(FrameMode.minMax, [[ChannelView.left, a.flatMap(() => [0, 0])]]),
      ...alone(a.length),
      views: new Map(),
      lanes: [columns(a), columns(b), columns(sum)],
      comparison: {
        ...asSum,
        sumGain: -3,
        fixedGain: 3,
        matches: relatedMatches,
      },
    };
  };
  const quads = (bands: Float32Array) => bands.length / 12;

  test("shade two cancelling stretches far apart as two bands", () => {
    // Columns 0-1 and 10-11 cancel; the eight between do not, far more than a short gap.
    const loud = new Array<number>(12).fill(0.5);
    const sum = loud.map((_, column) =>
      column < 2 || column >= 10 ? 0.05 : 0.9,
    );
    const bands = cancellationBands(columnsFrame(loud, loud, sum), layout);
    expect(quads(bands)).toBe(2);
    // One stretch at the start, then none to the end: the band stops where cancelling does.
    const first = sum.map((level, column) => (column < 2 ? level : 0.9));
    const alone = cancellationBands(columnsFrame(loud, loud, first), layout);
    expect(quads(alone)).toBe(1);
    expect(Math.max(...xs(alone))).toBeCloseTo(-1 + (2 * 2) / 12);
  });

  test("measure a column by its larger excursion, either side of zero", () => {
    // The tracks swing to −0.5 but only to +0.1; the sum's ±0.08 is well under the larger.
    const asymmetric = new Float32Array([-0.5, 0.1, -0.5, 0.1]);
    const cancelling = {
      ...columnsFrame([0, 0], [0, 0], [0, 0]),
      lanes: [
        asymmetric,
        asymmetric,
        new Float32Array([-0.08, 0.08, -0.08, 0.08]),
      ],
    };
    expect(quads(cancellationBands(cancelling, layout))).toBe(1);
    // And the other way up: to +0.5, but only to −0.1.
    const upwards = new Float32Array([-0.1, 0.5, -0.1, 0.5]);
    expect(
      quads(
        cancellationBands(
          {
            ...cancelling,
            lanes: [upwards, upwards, cancelling.lanes[2] ?? upwards],
          },
          layout,
        ),
      ),
    ).toBe(1);
  });

  test("shade no quiet stretch at the start or end, whatever its sum", () => {
    // Columns 0-1 and 6-7 are some 46 dB below the loud middle, and their sum lower still.
    const tracks = [0.0025, 0.0025, 0.5, 0.5, 0.5, 0.5, 0.0025, 0.0025];
    const sum = [0.0001, 0.0001, 0.9, 0.9, 0.9, 0.9, 0.0001, 0.0001];
    expect(
      cancellationBands(columnsFrame(tracks, tracks, sum), layout),
    ).toHaveLength(0);
  });

  test("shade the part of the span on screen, zoomed in", () => {
    // Columns 1 and 2 cancel: the middle half of the span, which the view zooms to.
    const bands = cancellationBands(
      compareFrame([-0.9, 0.9, -0.1, 0.1, -0.1, 0.1, -0.9, 0.9]),
      { ...layout, view: { start: 0.25, end: 0.75 } },
    );
    expect(quads(bands)).toBe(1);
    expect(Math.min(...xs(bands))).toBeCloseTo(-1);
    expect(Math.max(...xs(bands))).toBeCloseTo(1);
  });

  test("shade raw points, zoomed in past the columns", () => {
    // Eight raw points of each track and of a sum that cancels throughout, the first point half
    // a sample after the span starts.
    const alternate = (level: number) =>
      new Float32Array(
        Array.from({ length: 8 }, (_, i) => (i % 2 ? -level : level)),
      );
    const raw = {
      ...frame(
        FrameMode.raw,
        [[ChannelView.left, new Array<number>(8).fill(0)]],
        0.5,
      ),
      views: new Map(),
      lanes: [alternate(0.5), alternate(-0.4), alternate(0.1)],
      comparison: {
        ...asSum,
        sumGain: -3,
        fixedGain: 3,
        matches: relatedMatches,
      },
    };
    const bands = cancellationBands(raw, layout);
    expect(quads(bands)).toBe(1);
    expect(Math.min(...xs(bands))).toBeCloseTo(-1 + 2 * pointPosition(raw, 0));
    expect(Math.max(...xs(bands))).toBeCloseTo(-1 + 2 * pointPosition(raw, 8));
  });

  test.each([1, 8, 16])(
    "bridge a gap of a sample not finite in a cancelling stretch at %i points per sample",
    (pointsPerSample) => {
      // Forty samples of two tracks and a sum that cancels, one sample of it not finite (a view
      // this short is judged as a whole, so a loud sample would unshade all of it), each sample's
      // value held across the points drawn between samples.
      const samples = 40;
      const points = (samples - 1) * pointsPerSample + 1;
      const held = (value: (sample: number) => number) =>
        new Float32Array(
          Array.from({ length: points }, (_, i) =>
            value(Math.floor(i / pointsPerSample)),
          ),
        );
      const sign = (k: number) => (k % 2 ? -1 : 1);
      const raw = {
        ...frame(FrameMode.raw, [
          [ChannelView.left, new Array<number>(points).fill(0)],
        ]),
        visibleSamples: samples - 1,
        pointsPerSample,
        views: new Map(),
        lanes: [
          held((k) => 0.5 * sign(k)),
          held((k) => -0.4 * sign(k)),
          held((k) => (k === 20 ? Number.NaN : 0.1 * sign(k))),
        ],
        comparison: {
          ...asSum,
          sumGain: -3,
          fixedGain: 3,
          matches: relatedMatches,
        },
      };
      expect(quads(cancellationBands(raw, layout))).toBe(1);
    },
  );

  test("shade where the sum falls 3 dB below the louder track", () => {
    // Columns 1 and 2 cancel (0.1 against 0.5); 0 and 3 do not.
    const bands = cancellationBands(
      compareFrame([-0.9, 0.9, -0.1, 0.1, -0.1, 0.1, -0.9, 0.9]),
      layout,
    );
    expect(bands).toHaveLength(12); // One quad: the two adjacent columns merge.
    const x = xs(bands);
    expect(Math.min(...x)).toBeCloseTo(-0.5); // Column 1 starts a quarter across.
    expect(Math.max(...x)).toBeCloseTo(0.5);
    const y = ys(bands);
    expect(Math.max(...y)).toBeCloseTo(-1 / 3); // In the bottom of three lanes.
    expect(Math.min(...y)).toBeCloseTo(-1);
  });

  // A sample that is not finite (from a broken signal upstream), in a track and so in the sum:
  // measured around, as the engine measures the gains, so the cancelling stretch still shows.
  test.each([Number.NaN, Infinity, -Infinity])(
    "shade around a column that is %s",
    (broken) => {
      const cancelling = compareFrame([
        -0.1,
        0.1,
        broken,
        broken,
        -0.1,
        0.1,
        -0.1,
        0.1,
      ]);
      const [first, second, sum] = cancelling.lanes;
      const spiked = new Float32Array(first ?? []);
      spiked[3] = broken;
      const bands = cancellationBands(
        {
          ...cancelling,
          lanes: [
            spiked,
            second ?? new Float32Array(),
            sum ?? new Float32Array(),
          ],
        },
        layout,
      );
      expect(bands).toHaveLength(12); // One quad across the lane.
      expect(Math.min(...xs(bands))).toBeCloseTo(-1);
      expect(Math.max(...xs(bands))).toBeCloseTo(1);
    },
  );

  test("ignore quiet stretches and bridge short gaps", () => {
    const quietFrame = compareFrame([
      -0.1, 0.1, -0.1, 0.1, -0.1, 0.1, -0.1, 0.1,
    ]);
    const quiet = {
      ...quietFrame,
      lanes: [
        new Float32Array([-0.5, 0.5, -0.01, 0.01, -0.5, 0.5, -0.5, 0.5]),
        new Float32Array([-0.4, 0.4, -0.01, 0.01, -0.4, 0.4, -0.4, 0.4]),
        quietFrame.lanes[2] ?? new Float32Array(),
      ],
    };
    // Column 1 is quiet, but bridges columns 0 and 2 into one stretch with column 3.
    const bands = cancellationBands(quiet, layout);
    expect(bands).toHaveLength(12);
    expect(Math.min(...xs(bands))).toBeCloseTo(-1);
    expect(Math.max(...xs(bands))).toBeCloseTo(1);
  });

  test("measure against the loudest of every track", () => {
    // The sum (0.6) is well below a loud third track (0.9).
    const sum = new Float32Array([-0.6, 0.6, -0.6, 0.6, -0.6, 0.6, -0.6, 0.6]);
    const loud = new Float32Array([-0.9, 0.9, -0.9, 0.9, -0.9, 0.9, -0.9, 0.9]);
    const plain = compareFrame([]);
    const [first, second] = plain.lanes;
    const threeTracks = {
      ...plain,
      lanes: [first ?? sum, loud, second ?? sum, sum],
    };
    const bands = cancellationBands(threeTracks, layout);
    expect(bands).toHaveLength(12);
    expect(Math.min(...ys(bands))).toBeCloseTo(-1); // In the bottom of four lanes.
    expect(Math.max(...ys(bands))).toBeCloseTo(-0.5);
  });

  test("shade nothing outside the Compare view", () => {
    const plain = compareFrame([0, 0, 0, 0, 0, 0, 0, 0]);
    expect(
      cancellationBands({ ...plain, comparison: undefined }, layout),
    ).toHaveLength(0);
  });

  // How deep the shaded stretches cancel: the figure on the sum's label, and the hover readout's
  // at the pointer. Both read sumCancellation, as the shading does.
  describe("the depth of the shading", () => {
    // The second track is the first times -k for `length` seconds from `from` and silent
    // elsewhere: there the sum is 1 - k of the louder track, and beside it the louder track alone.
    const reduced =
      (first: Signal, k: number, from: number, length: number): Signal =>
      (t) =>
        t >= from && t < from + length ? -k * first(t) : 0;
    // Half cancelled (6 dB under), nine tenths (20 dB under), and all of it (nothing left).
    const shares = [0.5, 0.9, 1];
    // Within a hundredth (0.09 dB), or exactly nothing.
    const reads = (ratio: number | undefined, expected: number) => {
      if (expected === 0) {
        expect(ratio).toBe(0);
      } else {
        expect(Math.abs((ratio ?? Number.NaN) / expected - 1)).toBeLessThan(
          0.01,
        );
      }
    };
    // Whether the points from `start` to `end` (seconds; `pointSeconds` a point) are all `shaded`,
    // and what the first of them reads.
    const stretch = (
      shown: Frame,
      pointSeconds: number,
      start: number,
      end: number,
    ) => {
      const found = sumCancellation(shown);
      const first = Math.ceil(start / pointSeconds);
      const last = Math.floor(end / pointSeconds) - 1;
      expect(last).toBeGreaterThanOrEqual(first);
      const points = Array.from(
        { length: last - first + 1 },
        (_, index) => first + index,
      );
      return {
        deepest: found?.deepest,
        ratios: points.map((point) => found?.ratio[point]),
        shaded: points.map((point) => found?.shaded[point]),
      };
    };

    describe.each(rates)("at %i Hz", (sampleRate) => {
      test.each(columnKinds(sampleRate))(
        "read how far under the louder track the sum is where it cancels: %s",
        (_, samplesPerColumn) => {
          const column = samplesPerColumn / sampleRate;
          // Read a window, or two columns, inside the stretch's ends: whole points of it.
          const margin = Math.max(w, 2 * column);
          const long = 2 * margin + Math.max(2 * w, 2 * column);
          const from = Math.ceil(long / column) * column;
          const seconds = 2 * from + long;
          const first = tone(high);
          for (const k of shares) {
            const shown = columnsOf(
              [first, reduced(first, k, from, long)],
              seconds,
              samplesPerColumn,
              unrelatedMatches,
              sampleRate,
            );
            const inside = stretch(
              shown,
              column,
              from + margin,
              from + long - margin,
            );
            for (const ratio of inside.ratios) {
              reads(ratio, 1 - k);
            }
            expect(inside.shaded).not.toContain(false);
            reads(inside.deepest, 1 - k);
            // Beside it the sum is the louder track alone: level with it, and not shaded.
            const beside = stretch(shown, column, 0, from - margin);
            for (const ratio of beside.ratios) {
              reads(ratio, 1);
            }
            expect(beside.shaded).not.toContain(true);
          }
        },
      );
    });

    test.each(
      [44100, 48000].flatMap((sampleRate) =>
        [1, 2].map((pointsPerSample) => [sampleRate, pointsPerSample] as const),
      ),
    )(
      "read it in a raw view at %i Hz, %i points a sample",
      (sampleRate, pointsPerSample) => {
        const seconds = 5.6 * w;
        const samples = Math.round(seconds * sampleRate);
        const from = 1.3 * w;
        const long = 3 * w;
        const first = tone(high);
        for (const k of shares) {
          const tracks = [first, reduced(first, k, from, long)];
          const held = (signal: Signal) =>
            Float32Array.from({ length: samples * pointsPerSample }, (_, i) =>
              signal(Math.floor(i / pointsPerSample) / sampleRate),
            );
          const shown = {
            ...frame(FrameMode.raw, [[ChannelView.left, [0]]]),
            sampleRate,
            pointCount: samples * pointsPerSample,
            visibleSamples: samples,
            pointsPerSample,
            views: new Map(),
            lanes: [
              ...tracks.map(held),
              held((t) => tracks.reduce((sum, track) => sum + track(t), 0)),
            ],
            comparison: {
              ...asSum,
              sumGain: 0,
              fixedGain: 0,
              matches: unrelatedMatches,
            },
          };
          const point = 1 / (sampleRate * pointsPerSample);
          const inside = stretch(shown, point, from + w, from + long - w);
          for (const ratio of inside.ratios) {
            reads(ratio, 1 - k);
          }
          expect(inside.shaded).not.toContain(false);
          reads(inside.deepest, 1 - k);
        }
      },
    );

    test("read tracks in step as over the louder one, with no depth to show", () => {
      const first = tone(high);
      const seconds = 6 * w;
      const samplesPerColumn = Math.round((rate * w) / 25);
      const shown = columnsOf([first, first], seconds, samplesPerColumn);
      const all = stretch(shown, samplesPerColumn / rate, 0, seconds);
      for (const ratio of all.ratios) {
        reads(ratio, 2);
      }
      expect(all.shaded).not.toContain(true);
      expect(all.deepest).toBeNaN();
    });

    // The label shows a depth exactly when the lane shows a shaded stretch, and the depth is
    // then past what the shading asks: a figure never stands beside an unshaded lane, nor a dash
    // beside a shaded one.
    let state = 2463534242;
    const noise: Signal = () => {
      state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
      return (state >>> 8) / (1 << 23) - 1;
    };
    const few = 4;
    const part = Math.round((rate * w) / 25);
    test.each([
      [
        "a stretch that cancels",
        () =>
          columnsOf(
            [
              tone(high),
              cancelling(tone(high), tone(2.37 * high, 0.8), 4 * w, 3 * w),
            ],
            12 * w,
            part,
          ),
      ],
      [
        "low tones out of step",
        () => columnsOf([tone(low), tone(low, 1, Math.PI / 2)], 12 * w, few),
      ],
      [
        "tones that beat",
        () => columnsOf([tone(high), tone(1.01 * high)], 12 * w, part),
      ],
      ["unrelated noise", () => columnsOf([noise, noise], 12 * w, few)],
      [
        "a view shorter than the window that cancels",
        () => columnsOf([tone(high), tone(high, 0.9, Math.PI)], 0.5 * w, few),
      ],
      [
        "a view shorter than the window that does not",
        () => columnsOf([tone(high), tone(2.37 * high, 0.8)], 0.5 * w, few),
      ],
    ] as const)(
      "give a depth exactly when something is shaded: %s",
      (_, make) => {
        const shown = make();
        const shadedSomewhere = cancellationBands(shown, layout).length > 0;
        const deepest = sumCancellation(shown)?.deepest ?? Number.NaN;
        expect(Number.isNaN(deepest)).toBe(!shadedSomewhere);
        if (shadedSomewhere) {
          expect(deepest).toBeLessThan(10 ** (cancellationDb / 20));
        }
      },
    );

    // Columns each judged alone, of these peaks: two tracks and their sum.
    const judgedAlone = (lanes: readonly (readonly number[])[]) => {
      const count = lanes[0]?.length ?? 0;
      return {
        ...compareFrame([]),
        ...alone(count),
        pointCount: count,
        lanes: lanes.map((peaks) =>
          Float32Array.from(peaks.flatMap((peak) => [-peak, peak])),
        ),
      };
    };

    test("take the depth from the points that cancel, not from a gap bridged between them", () => {
      // Columns 0, 1 and 4 cancel (to a fifth, a tenth and a fifth of the louder track). Between
      // them one column is not measured and one is loud: both are shaded with the stretch, and
      // neither says how deep it is.
      const found = sumCancellation(
        judgedAlone([
          [0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5],
          [0.4, 0.4, Number.NaN, 0.4, 0.4, 0.4, 0.4],
          [0.1, 0.05, Number.NaN, 0.9, 0.1, 0.9, 0.9],
        ]),
      );
      expect(found?.shaded).toEqual([
        true,
        true,
        true,
        true,
        true,
        false,
        false,
      ]);
      expect(found?.ratio[2]).toBeNaN();
      expect(found?.ratio[3]).toBeCloseTo(1.8, 5);
      expect(found?.deepest).toBeCloseTo(0.1, 5);
    });

    test("read nothing where the tracks are too quiet to judge", () => {
      const found = sumCancellation(
        judgedAlone([
          [0.5, 0.01, 0.5],
          [0.4, 0.01, 0.4],
          [0.9, 0, 0.9],
        ]),
      );
      expect(found?.ratio[1]).toBeNaN();
      expect(found?.shaded).toEqual([false, false, false]);
      expect(found?.deepest).toBeNaN();
    });

    test("read nothing where the sum is not finite, and the rest as it is", () => {
      const found = sumCancellation(
        judgedAlone([
          [0.5, 0.5, 0.5],
          [0.4, 0.4, 0.4],
          [0.9, Number.POSITIVE_INFINITY, 0.1],
        ]),
      );
      expect(found?.ratio[1]).toBeNaN();
      expect(found?.ratio[0]).toBeCloseTo(1.8, 5);
      expect(found?.deepest).toBeCloseTo(0.2, 5);
    });

    test("have nothing to say without a sum of two tracks or more", () => {
      const compared = compareFrame([0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1]);
      expect(sumCancellation(compared)).toBeDefined();
      expect(
        sumCancellation({ ...compared, comparison: undefined }),
      ).toBeUndefined();
      expect(
        sumCancellation({
          ...compared,
          comparison: { ...compared.comparison, lane: CompareLane.difference },
        }),
      ).toBeUndefined();
      expect(
        sumCancellation({ ...compared, lanes: compared.lanes.slice(1) }),
      ).toBeUndefined();
    });
  });
});

// Each trace's coverage has a channel of its own until it is layered over the screen: two traces
// sharing one would draw as one, and a trace with none would vanish.
describe("the coverage channels of a frame's traces", () => {
  test("the most lanes a frame holds fit one pass", () => {
    expect(maxLanes).toBeLessThanOrEqual(tracesPerPass);
  });

  test.each(Array.from({ length: maxLanes }, (_, k) => k + 1))(
    "%i traces each get their own channel, in the targets cleared and read",
    (traces) => {
      const slots = Array.from({ length: traces }, (_, k) => coverageSlot(k));
      const used = new Set(
        slots.map(({ attachment, channel }) => attachment * 4 + channel),
      );
      expect(used.size).toBe(traces);
      for (const { channel } of slots) {
        expect(channel).toBeGreaterThanOrEqual(0);
        expect(channel).toBeLessThan(4);
      }
      // No target is cleared and read that no trace uses, and none used is left out.
      expect(coverageTargets(traces)).toBe(
        Math.max(...slots.map(({ attachment }) => attachment)) + 1,
      );
      expect(coverageTargets(traces)).toBeLessThanOrEqual(coverageAttachments);
    },
  );
});

// The levels Compare's shading compares, as the rule reads: at each point the smallest, over the
// points within the reach, of the largest finite peak within the reach of each of those; NaN where
// the point's own peak is not finite. The reach is half the window, in whole points.
function reachOf(frame: Frame): number {
  const pointsPerSecond =
    frame.mode === FrameMode.minMax
      ? (frame.sampleRate * frame.pointCount) / frame.visibleSamples
      : frame.sampleRate * frame.pointsPerSample;
  return Math.min(
    frame.pointCount,
    Math.floor((cancellationWindowSeconds / 2) * pointsPerSecond),
  );
}

function levelsByLoop(frame: Frame, values: Float32Array): Float32Array {
  const minMax = frame.mode === FrameMode.minMax;
  const own = new Float32Array(frame.pointCount);
  for (let point = 0; point < frame.pointCount; point++) {
    own[point] = minMax
      ? Math.max(
          Math.abs(values[point * 2] ?? 0),
          Math.abs(values[point * 2 + 1] ?? 0),
        )
      : Math.abs(values[point] ?? 0);
  }
  const reach = reachOf(frame);
  const around = (point: number) => ({
    first: Math.max(0, point - reach),
    last: Math.min(own.length - 1, point + reach),
  });
  const largest = new Float32Array(own.length);
  for (let point = 0; point < own.length; point++) {
    let peak = 0;
    const { first, last } = around(point);
    for (let near = first; near <= last; near++) {
      const level = own[near] ?? 0;
      peak = Number.isFinite(level) ? Math.max(peak, level) : peak;
    }
    largest[point] = peak;
  }
  const out = new Float32Array(own.length);
  for (let point = 0; point < own.length; point++) {
    let level = Number.POSITIVE_INFINITY;
    const { first, last } = around(point);
    for (let near = first; near <= last; near++) {
      level = Math.min(level, largest[near] ?? 0);
    }
    out[point] = Number.isFinite(own[point]) ? level : Number.NaN;
  }
  return out;
}

// Compare's shading takes each point's level in passes whose cost follows the points (a raw frame
// at about a sample a column has four times more of them), the same as the loop over each point's
// windows, as the native editor does (TraceGeometryTests): where the reach is none, one point, a
// few, about half the frame and more than the frame, for raw points and for min/max columns, a
// trace not finite throughout, runs of equal levels, a level not finite leaving the window, rising
// and falling levels, and random levels.
describe("cancellation levels", () => {
  const half = cancellationWindowSeconds / 2;
  const pointsPerSample = 4;
  let state = 12345;
  const random = () => {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    return (state >>> 8) / (1 << 24);
  };
  const tracesOf = (count: number): [string, Float32Array][] => [
    [
      "random",
      Float32Array.from({ length: count }, () => {
        const draw = random();
        return draw < 0.05
          ? Number.NaN
          : draw < 0.07
            ? Number.POSITIVE_INFINITY
            : 2 * random() - 1;
      }),
    ],
    ["rising", Float32Array.from({ length: count }, (_, point) => point)],
    [
      "falling",
      Float32Array.from({ length: count }, (_, point) => point - count),
    ],
    [
      "runs",
      Float32Array.from(
        { length: count },
        (_, point) => Math.floor(point / 7) % 3,
      ),
    ],
    ["all NaN", new Float32Array(count).fill(Number.NaN)],
    [
      "not finite leaving",
      Float32Array.from({ length: count }, (_, point) =>
        point % 5 !== 0
          ? 0.5
          : point % 2 === 0
            ? Number.POSITIVE_INFINITY
            : Number.NaN,
      ),
    ],
  ];
  // A frame of `count` points whose time scale gives this reach: the sample rate of a raw frame,
  // the samples a min/max column holds.
  const rawWith = (count: number, reach: number) => ({
    ...frame(FrameMode.raw, []),
    pointCount: count,
    pointsPerSample,
    sampleRate: (reach + 0.5) / (half * pointsPerSample),
  });
  const columnsWith = (count: number, reach: number) => ({
    ...frame(FrameMode.minMax, []),
    pointCount: count,
    visibleSamples: (count * half * 48000) / (reach + 0.5),
  });
  const cases: [string, number, number, Float32Array][] = [];
  for (const [count, reaches] of [
    [1, [0, 1, 6]],
    [2, [0, 1, 7]],
    [7, [0, 1, 3, 12]],
    [64, [0, 1, 3, 32, 69]],
    [300, [0, 1, 3, 150, 305]],
    [12000, [3, 200]],
  ] as const) {
    for (const reach of reaches) {
      for (const [name, values] of tracesOf(count)) {
        cases.push([name, count, reach, values]);
      }
    }
  }

  test.each(cases)(
    "match the loop: %s, %i values, a reach of %i",
    (_, count, reach, values) => {
      const raw = rawWith(count, reach);
      expect(reachOf(raw)).toBe(Math.min(count, reach));
      expect(Array.from(cancellationLevels(raw, values))).toEqual(
        Array.from(levelsByLoop(raw, values)),
      );
      if (count % 2 === 0) {
        const columns = columnsWith(count / 2, reach);
        expect(reachOf(columns)).toBe(Math.min(count / 2, reach));
        expect(Array.from(cancellationLevels(columns, values))).toEqual(
          Array.from(levelsByLoop(columns, values)),
        );
      }
    },
  );
});

// A difference's lane is filled, not traced: each wave is the area between it and the zero line,
// and the lane holds what this track's area and the other's share, what only this track covers
// (lost) and what only the other covers (gained).
describe("difference areas", () => {
  const none = { correlation: 0, related: false, offset: 0, inverted: false };
  const differenceOf = (
    mode: FrameMode,
    mine: number[],
    other: number[],
    lane: CompareLane = CompareLane.difference,
  ) => ({
    ...frame(mode, [[ChannelView.left, mine]]),
    views: new Map(),
    lanes: [
      new Float32Array(mine),
      new Float32Array(other),
      new Float32Array(mine.map((value, index) => value - (other[index] ?? 0))),
    ],
    comparison: {
      lane,
      sumGain: Number.NaN,
      fixedGain: Number.NaN,
      nullDepth: 0,
      matches: [none, none],
    },
  });
  // A part's (low, high) at a point, or undefined where it is absent.
  const at = (
    areas: readonly Float32Array[],
    part: (typeof differenceParts)[number],
    point: number,
  ) => {
    const block = areas[differenceParts.indexOf(part)];
    const low = block?.[point * 2] ?? Number.NaN;
    const high = block?.[point * 2 + 1] ?? Number.NaN;
    return Number.isNaN(low) ? undefined : [low, high];
  };

  // Zoomed in, a point at a time: this track at 0.5, 0.5, 0.5 and -0.5 against the other at
  // 0.75 (louder), 0.25 (quieter), 0.5 (the same) and 0.25 (on the other side of zero).
  const mine = [0.5, 0.5, 0.5, -0.5];
  const other = [0.75, 0.25, 0.5, 0.25];
  const raw = differenceAreas(differenceOf(FrameMode.raw, mine, other), 0);

  test("fill what both cover, from zero to the nearer of the two", () => {
    expect(raw).toBeDefined();
    const areas = raw ?? [];
    expect(at(areas, "shared", 0)).toEqual([0, 0.5]);
    expect(at(areas, "shared", 1)).toEqual([0, 0.25]);
    expect(at(areas, "shared", 2)).toEqual([0, 0.5]);
    // On opposite sides they share nothing: the zero line.
    expect(at(areas, "shared", 3)).toEqual([0, 0]);
  });

  test("mark as gained what only the other covers, and as lost what only this track does", () => {
    const areas = raw ?? [];
    expect(at(areas, "gainedAbove", 0)).toEqual([0.5, 0.75]);
    expect(at(areas, "lostAbove", 1)).toEqual([0.25, 0.5]);
    // Each on its own side of zero: all of this track's is lost, all of the other's gained.
    expect(at(areas, "lostBelow", 3)).toEqual([-0.5, 0]);
    expect(at(areas, "gainedAbove", 3)).toEqual([0, 0.25]);
  });

  // The lane shows the same difference as its wave did, only placed where it happens.
  test("make the gained and lost heights add up to the difference at every point", () => {
    const areas = raw ?? [];
    const height = (part: (typeof differenceParts)[number], point: number) => {
      const reach = at(areas, part, point);
      return reach === undefined ? 0 : (reach[1] ?? 0) - (reach[0] ?? 0);
    };
    mine.forEach((value, point) => {
      const marked = differenceParts
        .filter((part) => part !== "shared")
        .reduce((total, part) => total + height(part, point), 0);
      expect(marked).toBeCloseTo(Math.abs(value - (other[point] ?? 0)), 6);
    });
  });

  // A part that stops between two points would leave a gap a point wide at every crossing.
  test("end a part on the shared edge beside the point where it is last present", () => {
    const areas = raw ?? [];
    // Gained above at point 0 only: at point 1 it ends on what is shared there, at no height.
    expect(at(areas, "gainedAbove", 1)).toEqual([0.25, 0.25]);
    // Where the tracks agree, with no neighbour that differs above, nothing is there.
    const agree = differenceAreas(
      differenceOf(FrameMode.raw, [0.5, 0.5, 0.5], [0.5, 0.5, 0.5]),
      0,
    );
    expect(at(agree ?? [], "gainedAbove", 1)).toBeUndefined();
    expect(at(agree ?? [], "lostAbove", 1)).toBeUndefined();
  });

  // Zoomed out, a column holds each track's lowest and highest sample: the other reaching
  // further above and less far below.
  test("compare a column's reach above and below zero", () => {
    const areas =
      differenceAreas(
        differenceOf(FrameMode.minMax, [-0.5, 0.5], [-0.25, 0.75]),
        0,
      ) ?? [];
    expect(at(areas, "shared", 0)).toEqual([-0.25, 0.5]);
    expect(at(areas, "gainedAbove", 0)).toEqual([0.5, 0.75]);
    expect(at(areas, "lostBelow", 0)).toEqual([-0.5, -0.25]);
  });

  test("leave a point with a value that is not finite empty", () => {
    const areas =
      differenceAreas(
        differenceOf(FrameMode.raw, [0.5, Number.NaN, 0.5], [0.25, 0.25, 0.25]),
        0,
      ) ?? [];
    expect(at(areas, "shared", 1)).toBeUndefined();
    expect(at(areas, "lostAbove", 1)).toBeUndefined();
    expect(at(areas, "shared", 2)).toEqual([0, 0.25]);
  });

  // Audio with an infinite sample reaches the page as a column's lowest or highest value: no
  // area is drawn out to it, of this track's or of the other's.
  test.each([
    ["this track's highest", [-0.5, Infinity, -0.5, 0.5], [-0.25, 0.25]],
    ["this track's lowest", [-Infinity, 0.5, -0.5, 0.5], [-0.25, 0.25]],
    ["the other's highest", [-0.5, 0.5, -0.5, 0.5], [-0.25, Infinity]],
  ])(
    "leave a column empty when %s sample is not finite",
    (_, own, otherFirst) => {
      const areas =
        differenceAreas(
          differenceOf(FrameMode.minMax, own, [...otherFirst, -0.25, 0.25]),
          0,
        ) ?? [];
      for (const part of differenceParts) {
        expect(at(areas, part, 0), part).toBeUndefined();
      }
      expect(at(areas, "shared", 1)).toEqual([-0.25, 0.25]);
      expect(at(areas, "lostAbove", 1)).toEqual([0.25, 0.5]);
    },
  );

  // The sum's lane is a wave like the others.
  test("are none for a sum", () => {
    expect(
      differenceAreas(
        differenceOf(FrameMode.raw, mine, other, CompareLane.sum),
        0,
      ),
    ).toBeUndefined();
  });
});

describe("highlighting one overlaid trace", () => {
  const counts = Array.from({ length: 16 }, (_, index) => index + 1);
  const identity = (count: number) =>
    Array.from({ length: count }, (_, index) => index);
  const cases = (["overlaid", "stacked"] as const).flatMap((layout) =>
    [false, true].flatMap((compared) =>
      counts.map((count) => ({ layout, compared, count })),
    ),
  );
  // Which traces share their screen lane with another: overlaid, they are drawn translucent.
  const sharingALane = (layout: ViewLayout, compared: boolean, count: number) =>
    identity(count).map(
      (index) =>
        identity(count).filter(
          (other) =>
            screenLaneOf(count, layout, compared, other) ===
            screenLaneOf(count, layout, compared, index),
        ).length > 1,
    );

  test.each(cases)(
    "with nothing highlighted, $layout, compared $compared, $count traces draw in order, none dimmed",
    ({ layout, compared, count }) => {
      expect(
        traceLayering(count, ViewLayout[layout], compared, undefined),
      ).toEqual({
        order: identity(count),
        dimmed: identity(count).map(() => false),
        translucent: sharingALane(ViewLayout[layout], compared, count),
      });
    },
  );

  test.each(cases)(
    "a highlighted trace, $layout, compared $compared, $count traces: in front with the others of its lane dimmed, only where it shares a lane",
    ({ layout, compared, count }) => {
      const viewLayout = ViewLayout[layout];
      for (const trace of [...identity(count), -1, count, Number.NaN]) {
        const result = traceLayering(count, viewLayout, compared, trace);
        const inRange = Number.isInteger(trace) && trace >= 0 && trace < count;
        const lane = inRange
          ? screenLaneOf(count, viewLayout, compared, trace)
          : -1;
        const sharing = identity(count).filter(
          (index) => screenLaneOf(count, viewLayout, compared, index) === lane,
        );
        const shared = layout === "overlaid" && sharing.length > 1;
        if (!shared) {
          expect(result).toEqual({
            order: identity(count),
            dimmed: identity(count).map(() => false),
            translucent: sharingALane(viewLayout, compared, count),
          });
          continue;
        }
        // Drawn last, in front; every other trace once, in its own order.
        expect(result.order.at(-1)).toBe(trace);
        expect(result.order.slice(0, -1)).toEqual(
          identity(count).filter((index) => index !== trace),
        );
        expect(result.dimmed).toEqual(
          identity(count).map(
            (index) => index !== trace && sharing.includes(index),
          ),
        );
        // Opaque in front; the others as they would be without it.
        expect(result.translucent).toEqual(
          sharingALane(viewLayout, compared, count).map(
            (shares, index) => shares && index !== trace,
          ),
        );
      }
    },
  );

  // Translucency lets a trace behind another show through; a trace alone in its lane has none
  // behind it, so it is drawn at full strength, as a stacked one is.
  test.each(
    [false, true].flatMap((compared) =>
      counts.map((count) => ({ compared, count })),
    ),
  )(
    "overlaid, compared $compared, $count traces: a trace alone in its lane is opaque",
    ({ compared, count }) => {
      const { translucent } = traceLayering(
        count,
        ViewLayout.overlaid,
        compared,
        undefined,
      );
      expect(translucent.includes(true)).toBe(count > (compared ? 2 : 1));
      if (compared && count > 1) {
        expect(translucent.at(-1)).toBe(false);
      }
      expect(
        traceLayering(count, ViewLayout.stacked, compared, undefined)
          .translucent,
      ).not.toContain(true);
    },
  );

  test("Compare's lane is never highlighted, nor dimmed while a track is", () => {
    for (const count of counts.filter((each) => each > 2)) {
      expect(
        traceLayering(count, ViewLayout.overlaid, true, count - 1).dimmed,
      ).not.toContain(true);
      expect(
        traceLayering(count, ViewLayout.overlaid, true, 0).dimmed.at(-1),
      ).toBe(false);
    }
  });
});
