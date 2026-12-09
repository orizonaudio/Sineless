import { describe, expect, test } from "vitest";

import {
  ChannelView,
  CompareLane,
  FrameMode,
  ViewLayout,
} from "../../protocol/src/enums.ts";
import type { Frame } from "../../protocol/src/frame-decoder.ts";
import {
  analysisGateDbfs,
  cancellationWindowSeconds,
  crossingHysteresis,
  periodTolerance,
  defaultTriggerPosition,
} from "../../protocol/src/limits.ts";
import { sumCancellation } from "../src/render/trace-geometry.ts";
import {
  cycleAt,
  cycleBounds,
  hoverReadout,
  levelAt,
  readPosition,
  risingCrossings,
  traceAt,
  type HoverReadout,
} from "../src/view/hover.ts";
import { noteName } from "../src/view/cursors.ts";
import { formatSeconds } from "../src/view/format.ts";
import { fullView, type ViewWindow } from "../src/view/zoom.ts";

// A readout's rows, each as "label value".
const lines = (readout: HoverReadout | undefined): string[] =>
  readout?.rows.map(({ label, value }) => `${label} ${value}`) ?? [];

const minus = "−";
const sampleRate = 48000;

// A raw frame of `values`, one sample per point, covering the whole span.
function rawFrame(values: Float32Array, extra: Partial<Frame> = {}): Frame {
  return {
    mode: FrameMode.raw,
    triggered: true,
    frozen: false,
    freeRunning: false,
    pointCount: values.length,
    startFraction: 0,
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
    sampleRate,
    spanSeconds: 0,
    readoutView: ChannelView.mid,
    triggerView: ChannelView.mid,
    triggerPosition: defaultTriggerPosition,
    spanQuarterNotes: 0,
    barQuarterNotes: 4,
    viewStart: 0,
    viewEnd: 1,
    visibleSamples: values.length,
    pointsPerSample: 1,
    views: new Map(),
    lanes: [],
    laneSet: 0,
    comparison: undefined,
    ...extra,
  };
}

// The hover context for one trace of `values` in `frame`, drawn over the whole screen.
function context(
  frame: Frame,
  values: Float32Array,
  extra: { view?: ViewWindow } = {},
) {
  return {
    frame,
    traces: [{ name: "Left", values }],
    overlaid: 0,
    layout: ViewLayout.overlaid,
    view: extra.view ?? fullView,
    a4: 440,
  };
}

// Min/max columns of a 0.5-amplitude sine with a cycle every `perCycle` columns.
function sineColumns(columns: number, perCycle: number): Float32Array {
  const values = new Float32Array(columns * 2);
  for (let column = 0; column < columns; column++) {
    const value = 0.5 * Math.sin((2 * Math.PI * (column + 0.5)) / perCycle);
    values[column * 2] = column % perCycle === 0 ? -0.01 : value;
    values[column * 2 + 1] = column % perCycle === 0 ? 0.01 : value;
  }
  return values;
}

// `cycles` periods of a 0.5-amplitude sine over `length` samples.
function sine(length: number, cycles: number): Float32Array {
  return Float32Array.from(
    { length },
    (_, index) => 0.5 * Math.sin((2 * Math.PI * cycles * index) / length),
  );
}

describe("hover readout", () => {
  test("picks the stacked lane under the pointer, or the overlaid trace", () => {
    expect(traceAt(3, ViewLayout.stacked, false, 0.1, 0)).toBe(0);
    expect(traceAt(3, ViewLayout.stacked, false, 0.5, 0)).toBe(1);
    expect(traceAt(3, ViewLayout.stacked, false, 0.9, 0)).toBe(2);
    expect(traceAt(3, ViewLayout.overlaid, false, 0.9, 1)).toBe(1);
  });

  // Overlaid with Compare on: the tracks' upper half reads this track, Compare's lower half reads
  // Compare's lane; a pointer past the screen's top or bottom reads the half it is nearest.
  test("reads this track in the tracks' half and Compare's lane in its own, past the edges too", () => {
    for (const [y, trace] of [
      [-0.2, 1],
      [0.25, 1],
      [0.75, 3],
      [1.2, 3],
    ] as const) {
      expect(
        traceAt(4, ViewLayout.overlaid, true, y, 1),
        `at ${String(y)}`,
      ).toBe(trace);
    }
  });

  test("finds cycles around a DC offset, and none in noise or silence", () => {
    const offset = sine(480, 4).map((value) => value + 0.3);
    expect(cycleAt(rawFrame(offset), offset, 0.4)).toBeCloseTo(0.25, 3);
    let seed = 7;
    const noise = Float32Array.from({ length: 4800 }, () => {
      seed = (seed * 1103515245 + 12345) % 2147483648;
      return seed / 2147483648 - 0.5;
    });
    const noiseFrame = rawFrame(noise);
    const found = [0.2, 0.4, 0.6, 0.8].filter(
      (position) => cycleAt(noiseFrame, noise, position) !== undefined,
    );
    expect(found.length).toBeLessThanOrEqual(1);
    const silence = new Float32Array(480);
    expect(risingCrossings(rawFrame(silence), silence)).toEqual([]);
  });

  test.each([Number.NaN, Infinity, -Infinity])(
    "measures around samples that are %s, as the engine does",
    (broken) => {
      const values = sine(480, 4);
      const clean = risingCrossings(rawFrame(values), values);
      const spiked = values.slice();
      // Away from the crossings, which a broken sample would hide.
      for (const index of [30, 150, 270]) {
        spiked[index] = broken;
      }
      // The level is the mean of the finite samples, a hair from the clean one's.
      const found = risingCrossings(rawFrame(spiked), spiked);
      expect(found).toHaveLength(clean.length);
      found.forEach((position, index) => {
        expect(position).toBeCloseTo(clean[index] ?? 0, 3);
      });
      const columns = new Float32Array(spiked.length * 2);
      spiked.forEach((value, index) => {
        columns[index * 2] = value;
        columns[index * 2 + 1] = value;
      });
      const minMax = rawFrame(columns, {
        mode: FrameMode.minMax,
        pointCount: spiked.length,
      });
      expect(risingCrossings(minMax, columns)).toHaveLength(clean.length);
    },
  );

  test("finds rising zero crossings only", () => {
    const values = sine(480, 4); // 120-sample cycles.
    const crossings = risingCrossings(rawFrame(values), values);
    expect(crossings).toHaveLength(3); // The one at the very start is not crossed into.
    expect(crossings[0]).toBeCloseTo(120 / 480, 2);
  });

  test("finds crossings inside min/max columns and at their edges", () => {
    // Eight columns: below, below, spanning (rising), above, above, below, above (an edge
    // crossing), spanning (falling).
    const values = Float32Array.from([
      -0.5, -0.4, -0.3, -0.2, -0.1, 0.2, 0.3, 0.4, 0.3, 0.5, -0.4, -0.2, 0.2,
      0.3, -0.2, 0.1,
    ]);
    const frame = rawFrame(new Float32Array(80), {
      mode: FrameMode.minMax,
      pointCount: 8,
    });
    const crossings = risingCrossings(frame, values);
    expect(crossings).toHaveLength(2);
    expect(crossings[0]).toBeCloseTo(2.5 / 8, 6); // Inside the third column.
    expect(crossings[1]).toBeCloseTo(6 / 8, 6); // The edge before the seventh.
  });

  test("measures the cycle around the pointer and the level under it", () => {
    const values = sine(480, 4);
    const frame = rawFrame(values);
    expect(cycleAt(frame, values, 0.4)).toBeCloseTo(0.25, 3);
    expect(cycleAt(frame, values, 0.1)).toBeUndefined(); // No rising crossing before it.
    expect(levelAt(frame, values, 30 / 480)).toBeCloseTo(0.5, 3); // A crest.
    const bounds = cycleBounds(frame, values, 0.4);
    expect(bounds?.start).toBeCloseTo(0.25, 3);
    expect(bounds?.end).toBeCloseTo(0.5, 3);
  });

  test("says which point or column it read", () => {
    const values = sine(480, 4);
    expect(readPosition(rawFrame(values), 150.4 / 480)).toBeCloseTo(
      150 / 480,
      6,
    );
    const columns = rawFrame(new Float32Array(480), {
      mode: FrameMode.minMax,
      pointCount: 96,
    });
    expect(readPosition(columns, 0.5)).toBeCloseTo(48.5 / 96, 6);
    expect(readPosition(columns, 1.5)).toBeUndefined();
  });

  test("reads the nearest point of a reconstructed frame, between samples too", () => {
    // Four points per sample over 10 samples: point 4k is sample k.
    const values = new Float32Array(
      Array.from({ length: 37 }, (_, i) => i / 4),
    );
    const frame = rawFrame(values, { visibleSamples: 9, pointsPerSample: 4 });
    expect(readPosition(frame, 2 / 9)).toBeCloseTo(2 / 9, 12);
    expect(levelAt(frame, values, 2 / 9)).toBe(2);
    expect(readPosition(frame, 2.26 / 9)).toBeCloseTo(2.25 / 9, 12);
    expect(levelAt(frame, values, 2.26 / 9)).toBe(2.25);
  });

  test("reads out the position from the trigger, level, cycle and note", () => {
    // 480 samples (10 ms at 48 kHz) of 4 cycles: 400 Hz.
    const values = sine(480, 4);
    const readout = hoverReadout(
      {
        frame: rawFrame(values),
        traces: [{ name: "Left", values }],
        overlaid: 0,
        layout: ViewLayout.overlaid,
        view: fullView,
        a4: 440,
      },
      150 / 480,
      0.5,
    );
    expect(readout?.title).toBe("Left");
    expect(lines(readout)).toEqual([
      "Time +2.13 ms",
      `Level ${minus}6.0 dBFS`,
      "Cycle 2.5 ms",
      "f ≈ 400.0 Hz",
      "Note G4 +35 ct",
    ]);
    expect(readout?.x).toBeCloseTo(150 / 480, 6);
    expect(readout?.cycle?.start).toBeCloseTo(0.25, 3);
    expect(readout?.cycle?.end).toBeCloseTo(0.5, 3);
    expect(readout?.top).toBe(0);
    expect(readout?.bottom).toBe(1);
  });

  test("marks the stacked lane under the pointer only", () => {
    const values = sine(480, 4);
    const readout = hoverReadout(
      {
        frame: rawFrame(values),
        traces: [
          { name: "Kick", values },
          { name: "Bass", values },
          { name: "Hats", values },
        ],
        overlaid: 0,
        layout: ViewLayout.stacked,
        view: fullView,
        a4: 440,
      },
      0.5,
      0.5,
    );
    expect(readout?.title).toBe("Bass");
    expect(readout?.top).toBeCloseTo(1 / 3, 6);
    expect(readout?.bottom).toBeCloseTo(2 / 3, 6);
  });

  // Overlay with Compare off keeps one lane, whatever the number of tracks: both halves read
  // the overlaid trace (this track), not a trace of their own.
  test("reads the overlaid trace in both halves of an overlaid screen without Compare", () => {
    const values = sine(480, 4);
    const at = (y: number) =>
      hoverReadout(
        {
          frame: rawFrame(values),
          traces: [
            { name: "Kick", values },
            { name: "Bass", values },
          ],
          overlaid: 1,
          layout: ViewLayout.overlaid,
          view: fullView,
          a4: 440,
        },
        0.5,
        y,
      );
    for (const y of [0.25, 0.75]) {
      const readout = at(y);
      expect(readout?.title).toBe("Bass");
      expect(readout?.top).toBe(0);
      expect(readout?.bottom).toBe(1);
    }
  });

  // Overlay with Compare on gives the tracks the upper half and Compare's lane the lower: the
  // dotted line and cycle band stay in the half under the pointer, not across the other.
  test("keeps the hover marks in the half under the pointer with Compare overlaid", () => {
    const values = sine(480, 4);
    const comparison = {
      lane: CompareLane.sum,
      matches: [],
    } as unknown as Frame["comparison"];
    const at = (y: number) =>
      hoverReadout(
        {
          frame: rawFrame(values, { comparison }),
          traces: [
            { name: "Kick", values },
            { name: "Bass", values },
            { name: "Sum", values },
          ],
          overlaid: 0,
          layout: ViewLayout.overlaid,
          view: fullView,
          a4: 440,
        },
        0.5,
        y,
      );
    const tracks = at(0.25);
    expect(tracks?.title).toBe("Kick");
    expect([tracks?.top, tracks?.bottom]).toEqual([0, 0.5]);
    const compare = at(0.75);
    expect(compare?.title).toBe("Sum");
    expect([compare?.top, compare?.bottom]).toEqual([0.5, 1]);
  });

  test("times the frame at the rate it carries, not the host's", () => {
    // The same 480 samples as above, held at 96 kHz: 5 ms of 4 cycles, 800 Hz.
    const values = sine(480, 4);
    const readout = hoverReadout(
      context(rawFrame(values, { sampleRate: 96000 }), values),
      150 / 480,
      0.5,
    );
    expect(lines(readout).slice(2, 4)).toEqual([
      "Cycle 1.25 ms",
      "f ≈ 800.0 Hz",
    ]);
  });

  test("marks the point and cycle as screen positions, clipped to the view", () => {
    const values = sine(480, 4);
    const context = {
      frame: rawFrame(values),
      traces: [{ name: "Left", values }],
      overlaid: 0,
      layout: ViewLayout.overlaid,
      view: { start: 0.3, end: 0.8 },
      a4: 440,
    };
    // Screen 0.025 is span 0.3125, sample 150: the cycle from 0.25 to 0.5 starts off screen.
    const readout = hoverReadout(context, 0.025, 0.5);
    expect(readout?.x).toBeCloseTo(0.025, 6);
    expect(readout?.cycle?.start).toBe(0);
    expect(readout?.cycle?.end).toBeCloseTo(0.4, 6);
  });

  test("rounds a cycle read from min/max columns and names it without cents", () => {
    // 96 columns over 10 ms, one 0.5-amplitude cycle every 32 columns: 300 Hz.
    const columns = 96;
    const values = new Float32Array(columns * 2);
    for (let column = 0; column < columns; column++) {
      const value = 0.5 * Math.sin((2 * Math.PI * (column + 0.5)) / 32);
      values[column * 2] = column % 32 === 0 ? -0.01 : value;
      values[column * 2 + 1] = column % 32 === 0 ? 0.01 : value;
    }
    const frame = rawFrame(new Float32Array(480), {
      mode: FrameMode.minMax,
      pointCount: columns,
    });
    const readout = hoverReadout(
      {
        frame,
        traces: [{ name: "Left", values }],
        overlaid: 0,
        layout: ViewLayout.overlaid,
        view: fullView,
        a4: 440,
      },
      0.5,
      0.5,
    );
    // Approximate from min/max columns, and marked so; the note with its cents (owner, FR-16.1).
    expect(lines(readout).slice(2)).toEqual([
      "Cycle ≈ 3.33 ms",
      "f ≈ 300.0 Hz",
      `Note ≈ ${noteName(1 / 0.003_333_333) ?? ""}`,
    ]);
    expect(lines(readout).at(-1)).toMatch(/ ct$/u);
  });

  test("names the musical position and project time in a synced sweep", () => {
    // One bar of 4/4 at 120 BPM (2 s) starting at bar 3, 4 s into the project.
    const values = new Float32Array(96000);
    const readout = hoverReadout(
      {
        frame: rawFrame(values, {
          synced: true,
          cycleStart: 8,
          cycleSeconds: 4,
          spanQuarterNotes: 4,
        }),
        traces: [{ name: "Kick", values }],
        overlaid: 0,
        layout: ViewLayout.overlaid,
        view: fullView,
        a4: 440,
      },
      0.625,
      0.5,
    );
    expect(lines(readout).slice(0, 2)).toEqual([
      "Position 3.3.3",
      "Time 0:05.250",
    ]);
  });

  // The position keeps one shape as the pointer moves: on a whole beat the sixteenth shows too.
  test("names a whole beat's sixteenth too", () => {
    const values = new Float32Array(96000);
    const position = (x: number) =>
      hoverReadout(
        {
          frame: rawFrame(values, {
            synced: true,
            cycleStart: 8,
            cycleSeconds: 4,
            spanQuarterNotes: 4,
          }),
          traces: [{ name: "Kick", values }],
          overlaid: 0,
          layout: ViewLayout.overlaid,
          view: fullView,
          a4: 440,
        },
        x,
        0.5,
      )?.rows.find(({ label }) => label === "Position")?.value;
    expect(position(0.5)).toBe("3.3.1");
    expect(position(0.5625)).toBe("3.3.2");
  });

  // A cycle outside the audible range has no frequency to name, and no note (FR-7).
  test.each([
    { sampleRate: 480, cycle: "250 ms" },
    { sampleRate: 9_600_000, cycle: "0.0125 ms" },
  ])(
    "reads the frequency of a cycle at $sampleRate Hz as a dash",
    ({ sampleRate }) => {
      // 480 samples of 4 cycles: 4 Hz at 480 Hz, 80 kHz at 9.6 MHz.
      const values = sine(480, 4);
      const rows = lines(
        hoverReadout(
          context(rawFrame(values, { sampleRate }), values),
          150 / 480,
          0.5,
        ),
      );
      expect(rows).toContain("f —");
      expect(rows).toContain("Note —");
      expect(
        rows.some((row) => row.startsWith("Cycle ") && row !== "Cycle —"),
      ).toBe(true);
    },
  );

  test("reads a frame that covers part of the span as the part it covers", () => {
    // The frozen view zoomed in: 480 samples of 4 cycles cover the span from 0.25 to 0.75.
    const values = sine(480, 4);
    const frame = rawFrame(values, { viewStart: 0.25, viewEnd: 0.75 });
    const crest = 0.25 + (30 / 480) * 0.5; // Sample 30, a crest.
    expect(levelAt(frame, values, crest)).toBeCloseTo(0.5, 3);
    expect(readPosition(frame, crest)).toBeCloseTo(crest, 6);
    // Its cycles last as long as unzoomed: 120 samples, 2.5 ms.
    const readout = hoverReadout(context(frame, values), 0.5, 0.5);
    expect(lines(readout)[2]).toBe("Cycle 2.5 ms");
    // Its time too: 10 ms over half the span, so the span is 20 ms, from the trigger.
    const seconds = (0.5 - defaultTriggerPosition) * (480 / 48000 / 0.5);
    expect(lines(readout)[0]).toBe(
      `Time ${seconds < 0 ? minus : "+"}${formatSeconds(Math.abs(seconds))}`,
    );
    // Min/max columns zoomed in alike: a cycle of 32 of them is still fine enough to measure.
    const columns = sineColumns(96, 32);
    const zoomedColumns = rawFrame(new Float32Array(480), {
      mode: FrameMode.minMax,
      pointCount: 96,
      viewStart: 0.25,
      viewEnd: 0.75,
    });
    expect(cycleAt(zoomedColumns, columns, 0.5)).toBeCloseTo(
      (32 / 96) * 0.5,
      3,
    );
  });

  test("reads the first and last points and columns, and nothing off the frame", () => {
    const values = sine(480, 4);
    const raw = rawFrame(values);
    expect(levelAt(raw, values, 0)).toBe(Math.abs(values[0] ?? NaN));
    expect(levelAt(raw, values, 479 / 480)).toBeCloseTo(
      Math.abs(values[479] ?? NaN),
      6,
    );
    expect(levelAt(raw, values, -0.2)).toBeUndefined();
    expect(levelAt(raw, values, 1.2)).toBeUndefined();
    expect(readPosition(raw, 0)).toBe(0);
    expect(readPosition(raw, -0.2)).toBeUndefined();
    expect(readPosition(raw, 1.2)).toBeUndefined();
    // Just past the last point, nearer a point the frame does not have: no reading, rather
    // than a level of nothing.
    expect(levelAt(raw, values, 479.6 / 480)).toBeUndefined();
    expect(readPosition(raw, 479.6 / 480)).toBeUndefined();
    const columns = rawFrame(new Float32Array(480), {
      mode: FrameMode.minMax,
      pointCount: 96,
    });
    // Each column's level is its larger magnitude: the first column's low, the last's high.
    const peaks = new Float32Array(192).fill(0.1);
    peaks[0] = -0.9;
    peaks[191] = 0.8;
    expect(levelAt(columns, peaks, 0)).toBeCloseTo(0.9, 6);
    expect(levelAt(columns, peaks, 0.999)).toBeCloseTo(0.8, 6);
    expect(readPosition(columns, 0)).toBeCloseTo(0.5 / 96, 6);
    expect(readPosition(columns, 0.999)).toBeCloseTo(95.5 / 96, 6);
    expect(levelAt(columns, peaks, -0.01)).toBeUndefined();
    expect(readPosition(columns, -0.01)).toBeUndefined();
    expect(levelAt(columns, peaks, 1)).toBeUndefined();
    expect(readPosition(columns, 1)).toBeUndefined();
  });

  test("shows nothing before there is anything to read", () => {
    const values = sine(480, 4);
    const empty = rawFrame(new Float32Array(0));
    expect(levelAt(empty, values, 0.5)).toBeUndefined();
    expect(readPosition(empty, 0.5)).toBeUndefined();
    expect(
      hoverReadout(
        { ...context(rawFrame(values), values), traces: [] },
        0.5,
        0.5,
      ),
    ).toBeUndefined();
    expect(
      hoverReadout(
        context(rawFrame(values, { sampleRate: 0 }), values),
        0.5,
        0.5,
      ),
    ).toBeUndefined();
  });

  test("names a trace even when the overlaid one is no longer drawn", () => {
    // A track removed while it was the one described: the last trace drawn is.
    expect(traceAt(2, ViewLayout.overlaid, false, 0.5, 5)).toBe(1);
    expect(traceAt(1, ViewLayout.stacked, false, 0.9, 3)).toBe(0);
  });

  test("measures cycles only above the analysis gate, as the engine does", () => {
    // RMS of a sine is its amplitude over √2.
    const gate = 10 ** (analysisGateDbfs / 20);
    const at = (rms: number) =>
      sine(480, 4).map((value) => (value / 0.5) * rms * Math.SQRT2);
    const above = at(gate * 2);
    const below = at(gate / 2);
    expect(cycleAt(rawFrame(above), above, 0.4)).toBeCloseTo(0.25, 3);
    expect(cycleAt(rawFrame(below), below, 0.4)).toBeUndefined();
  });

  test("counts a crossing once when noise inside the hysteresis rides on it", () => {
    // Amplitude 1: a range of 2. Ripple well inside the hysteresis band crosses the mean
    // several times around each rising crossing.
    const ripple = 0.4 * crossingHysteresis * 2;
    const values = Float32Array.from(
      { length: 480 },
      (_, index) =>
        Math.sin((2 * Math.PI * 4 * index) / 480) +
        ripple * Math.sin((2 * Math.PI * index) / 5),
    );
    const crossings = risingCrossings(rawFrame(values), values);
    expect(crossings).toHaveLength(3);
    expect(cycleAt(rawFrame(values), values, 0.4)).toBeCloseTo(0.25, 2);
  });

  test("measures a cycle beside one like it, and none where the signal does not repeat", () => {
    // Cycles of 120, 120, 120, 200 and 200 samples: rising crossings at 120, 240, 360 and 560.
    const periods = [120, 120, 120, 200, 200];
    const values = new Float32Array(periods.reduce((a, b) => a + b, 0));
    let index = 0;
    for (const period of periods) {
      for (let sample = 0; sample < period; sample++) {
        values[index++] = 0.5 * Math.sin((2 * Math.PI * sample) / period);
      }
    }
    const frame = rawFrame(values);
    const length = values.length;
    // From 240 to 360: like the cycle before it, though not the one after.
    expect(cycleAt(frame, values, 300 / length)).toBeCloseTo(120 / length, 2);
    // From 360 to 560: like neither the cycle before it nor any after it.
    expect(cycleAt(frame, values, 460 / length)).toBeUndefined();
  });

  test.each([
    [0.8, true],
    [1.25, false],
  ])(
    "counts cycles %s of the engine's tolerance apart as repeating: %s",
    (share, repeats) => {
      // Rising crossings at 120 and 240, then a cycle that differs from the one before by
      // `share` of the tolerance; the cycle measured has only that one beside it. Within a
      // fifth of the tolerance either way, whichever of the two lengths it is taken from.
      const longer = Math.round(120 / (1 - share * periodTolerance));
      const periods = [120, 120, longer, 120];
      const values = new Float32Array(periods.reduce((a, b) => a + b, 0));
      let index = 0;
      for (const period of periods) {
        for (let sample = 0; sample < period; sample++) {
          values[index++] = 0.5 * Math.sin((2 * Math.PI * sample) / period);
        }
      }
      const frame = rawFrame(values);
      const middle = (240 + longer / 2) / values.length;
      const cycle = cycleAt(frame, values, middle);
      if (repeats) {
        expect(cycle).toBeCloseTo(longer / values.length, 2);
      } else {
        expect(cycle).toBeUndefined();
      }
    },
  );

  test("leaves min/max columns too coarse for a cycle unmeasured", () => {
    // A cycle every 8 columns: each crossing is only known to within a column, an eighth of it.
    const values = sineColumns(96, 8);
    const frame = rawFrame(new Float32Array(480), {
      mode: FrameMode.minMax,
      pointCount: 96,
    });
    expect(cycleAt(frame, values, 0.5)).toBeUndefined();
    // The cycle's rows stay, dashes, so the readout keeps its shape as the pointer moves.
    expect(
      lines(hoverReadout(context(frame, values), 0.5, 0.5)).slice(2),
    ).toEqual(["Cycle —", "f —", "Note —"]);
  });

  test("shows no minus sign at the trigger point itself", () => {
    const values = sine(480, 4);
    const readout = hoverReadout(
      context(rawFrame(values), values),
      defaultTriggerPosition,
      0.5,
    );
    expect(lines(readout)[0]).not.toContain(minus);
  });

  // The time counts from where the frame says the trigger point is, wherever the Position put it.
  test.each([
    [0, 0.25, "+2.5 ms"],
    [0.5, 0.25, `${minus}2.5 ms`],
    [0.5, 0.75, "+2.5 ms"],
    [1, 0.75, `${minus}2.5 ms`],
  ])(
    "counts from a trigger point at %s: at %s it shows %s",
    (zero, x, time) => {
      // 480 samples at 48 kHz: a 10 ms span.
      const values = sine(480, 4);
      const frame = rawFrame(values, { triggerPosition: zero });
      expect(lines(hoverReadout(context(frame, values), x, 0.5))[0]).toBe(
        `Time ${time}`,
      );
    },
  );

  test("counts time back from the right edge in a free-running window", () => {
    // 480 samples at 48 kHz: the span is 10 ms, its end now.
    const values = sine(480, 4);
    const readout = hoverReadout(
      context(rawFrame(values, { freeRunning: true }), values),
      0.75,
      0.5,
    );
    expect(lines(readout)[0]).toBe(`Time ${minus}2.5 ms`);
  });
});

// Zoomed out, a column of the picture holds its lowest and its highest sample, and its level is
// the louder of the two. A kick's first swing is as often downward as upward.
describe("the hover's level in a zoomed-out view", () => {
  // 96 columns, quiet but for the one read, whose downward swing is the louder.
  const columns = 96;
  const frame = rawFrame(new Float32Array(480), {
    mode: FrameMode.minMax,
    pointCount: columns,
  });
  test.each([1, 2, 47, 94])(
    "is a downward swing's when that is the louder, in column %i of the view",
    (column) => {
      const peaks = new Float32Array(columns * 2).fill(0.1);
      peaks[column * 2] = -0.9;
      const x = (column + 0.5) / columns;
      expect(levelAt(frame, peaks, x)).toBeCloseTo(0.9, 6);
      expect(lines(hoverReadout(context(frame, peaks), x, 0.5))).toContain(
        `Level ${minus}0.9 dBFS`,
      );
    },
  );
});

// With Compare on Sum, the readout on the sum's lane also says how far the sum is under or over
// the louder track at the pointer: the depth of the shading there.
describe("the hover readout on Compare's sum", () => {
  const w = cancellationWindowSeconds;
  // Ten windows of a kick-like tone and a second track: silent, then half the first flipped
  // (the sum 6 dB under it), silent, the first again in step (the sum 6 dB over it), silent;
  // over the last window and a half both all but silent.
  const seconds = 10 * w;
  const samples = Math.round(seconds * sampleRate);
  const first = (t: number) =>
    (t < 8.5 * w ? 0.5 : 0.005) * Math.sin((2 * Math.PI * 40 * t) / w);
  const second = (t: number) =>
    t >= 2 * w && t < 5 * w
      ? -0.5 * first(t)
      : t >= 6 * w && t < 8 * w
        ? first(t)
        : 0;
  const sum = (t: number) => first(t) + second(t);
  const comparing = (lane: CompareLane) =>
    ({ lane, matches: [] }) as unknown as Frame["comparison"];
  // The three lanes as raw points, or as min/max columns of a millisecond.
  const frames = {
    raw: () => {
      const held = (signal: (t: number) => number) =>
        Float32Array.from({ length: samples }, (_, i) =>
          signal(i / sampleRate),
        );
      const lanes = [held(first), held(second), held(sum)];
      return rawFrame(lanes[0] ?? new Float32Array(), {
        lanes,
        comparison: comparing(CompareLane.sum),
      });
    },
    minMax: () => {
      const perColumn = sampleRate / 1000;
      const columns = samples / perColumn;
      const held = (signal: (t: number) => number) => {
        const values = new Float32Array(columns * 2);
        for (let column = 0; column < columns; column++) {
          let low = Infinity;
          let high = -Infinity;
          for (let i = 0; i < perColumn; i++) {
            const value = signal((column * perColumn + i) / sampleRate);
            low = Math.min(low, value);
            high = Math.max(high, value);
          }
          values[column * 2] = low;
          values[column * 2 + 1] = high;
        }
        return values;
      };
      const lanes = [held(first), held(second), held(sum)];
      return rawFrame(lanes[0] ?? new Float32Array(), {
        mode: FrameMode.minMax,
        pointCount: columns,
        visibleSamples: samples,
        lanes,
        comparison: comparing(CompareLane.sum),
      });
    },
  } as const;
  // The readout at `x`, in the tracks' half (`y` 0.25) or the sum's (0.75), as the app asks for
  // it: the tracks overlaid, the sum's lane below them.
  const at = (frame: Frame, x: number, y: number) =>
    hoverReadout(
      {
        frame,
        traces: [
          { name: "Kick", values: frame.lanes[0] ?? new Float32Array() },
          { name: "Bass", values: frame.lanes[1] ?? new Float32Array() },
          { name: "Sum", values: frame.lanes[2] ?? new Float32Array() },
        ],
        overlaid: 0,
        layout: ViewLayout.overlaid,
        view: fullView,
        a4: 440,
        cancellation: () => sumCancellation(frame),
      },
      x,
      y,
    );
  const row = (readout: HoverReadout | undefined) =>
    readout?.rows.find(({ label }) => label === "vs louder");

  describe.each([
    ["raw", frames.raw],
    ["min/max", frames.minMax],
  ] as const)("in a %s frame", (_, make) => {
    test.each([
      ["inside a stretch that cancels by half", 0.35, `${minus}6.0 dB`, true],
      ["where the tracks are in step", 0.7, "+6.0 dB", undefined],
      ["where only one track sounds", 0.1, "0.0 dB", undefined],
      ["where both are too quiet to judge", 0.94, "—", undefined],
    ] as const)(
      "reads the sum against the louder track %s",
      (_, x, value, warn) => {
        const readout = at(make(), x, 0.75);
        expect(readout?.title).toBe("Sum");
        expect(row(readout)?.value).toBe(value);
        // Yellow inside the shading, as the lane is there.
        expect(row(readout)?.warn).toBe(warn);
      },
    );

    test("puts the row after the level it goes with", () => {
      const labels = at(make(), 0.35, 0.75)?.rows.map(({ label }) => label);
      expect(labels?.slice(0, 3)).toEqual(["Time", "Level", "vs louder"]);
    });

    test("has no such row on a track's lane", () => {
      const readout = at(make(), 0.35, 0.25);
      expect(readout?.title).toBe("Kick");
      expect(row(readout)).toBeUndefined();
    });

    test("has no such row while the difference shows", () => {
      const frame = {
        ...make(),
        comparison: comparing(CompareLane.difference),
      };
      const readout = at(frame, 0.35, 0.75);
      expect(readout?.title).toBe("Sum");
      expect(row(readout)).toBeUndefined();
    });
  });
  // The lane's shading runs across a short gap between two cancelling stretches, and the row
  // keeps the shading's colour there, whatever it reads: the pointer is in the yellow.
  test("keeps the shading's colour across a gap the shading bridges", () => {
    // Five columns, each as long as the shading's window and so judged alone: two tracks at 0.5
    // and 0.4, and a sum that cancels in the first and third columns and is loud in the second.
    const peaks = [
      [0.5, 0.5, 0.5, 0.5, 0.5],
      [0.4, 0.4, 0.4, 0.4, 0.4],
      [0.1, 0.9, 0.1, 0.9, 0.9],
    ];
    const lanes = peaks.map((lane) =>
      Float32Array.from(lane.flatMap((peak) => [-peak, peak])),
    );
    const frame = rawFrame(lanes[0] ?? new Float32Array(), {
      mode: FrameMode.minMax,
      pointCount: 5,
      visibleSamples: 5 * sampleRate * w,
      lanes,
      comparison: comparing(CompareLane.sum),
    });
    // The second column: over the louder track, and inside the shading.
    const bridged = row(at(frame, 0.3, 0.75));
    expect(bridged?.value).toBe("+5.1 dB");
    expect(bridged?.warn).toBe(true);
    // The fourth: as loud, and past the shading's end.
    const beside = row(at(frame, 0.7, 0.75));
    expect(beside?.value).toBe("+5.1 dB");
    expect(beside?.warn).toBeUndefined();
  });
  // A track beside its own flipped copy, which is ordinary: nothing is left of the sum, or only
  // what float rounding leaves. The row then says the sum is gone, as the summing gain does,
  // and does not give that residue a depth; a null that is deep but real still reads as one.
  test.each([
    ["nothing", 0, `${minus}∞ dB`],
    ["what float rounding leaves", 5e-9, `${minus}∞ dB`],
    ["a millionth of the track", 5e-7, `${minus}120.0 dB`],
  ])("reads a sum of which %s is left", (_, left, value) => {
    // Columns as long as the shading's window: a track and its flipped copy at 0.5.
    const lanes = [0.5, 0.5, left].map((peak) =>
      Float32Array.from([-peak, peak, -peak, peak, -peak, peak]),
    );
    const frame = rawFrame(lanes[0] ?? new Float32Array(), {
      mode: FrameMode.minMax,
      pointCount: 3,
      visibleSamples: 3 * sampleRate * w,
      lanes,
      comparison: comparing(CompareLane.sum),
    });
    const read = row(at(frame, 0.5, 0.75));
    expect(read?.value).toBe(value);
    expect(read?.warn).toBe(true);
  });
});
