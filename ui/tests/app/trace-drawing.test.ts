// The trace's shape as drawn by the GPU: smooth and anti-aliased at every slope and spacing,
// blended once, with gaps only where values are missing, and each point where hover and snap
// read it. Pixels are read back from a canvas of the test's own (trace-pixels.ts).
import { afterEach, describe, expect, test, vi } from "vitest";

import {
  ChannelView,
  CompareLane,
  FrameMode,
  TraceShape,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import {
  differenceSharedStrength,
  filledAreaLineHalf,
  highlightOthersAlpha,
  maxLanes,
  overlaidTraceAlpha,
  previousCycleAlpha,
  waitingAlpha,
} from "../../../protocol/src/limits.ts";
import {
  columnPosition,
  coverageAttachments,
  coverageTargets,
  traceLanes,
  pointPosition,
  type Lane,
} from "../../src/render/trace-geometry.ts";
import {
  TraceMemoryError,
  type Rgba,
} from "../../src/render/trace-renderer.ts";
import type { ViewWindow } from "../../src/view/zoom.ts";
import {
  columnCoverage,
  draw,
  drawOn,
  freshSurface,
  frameOf,
  releaseFreshSurfaces,
  screenColor,
  sharedSurface,
  traceFrame,
  type DrawOptions,
  type Drawing,
  type Surface,
} from "./trace-pixels.ts";

const width = 400;
const height = 200;

afterEach(releaseFreshSurfaces);
const fullScreen: ViewWindow = { start: 0, end: 1 };
const byte = 1 / 255;

// Point spacings in device pixels: whole, either side of a 3 px line's reach (2 px), fractional
// as raw frames are (2560 px over 1000 samples), wide, and a frame stretched while zooming out:
// one, two or many pieces of the trace over each pixel.
const spacings = [1, 1.9, 2.1, 2.56, 4, 40, 0.5];
// The line widths at pixel ratios 1, 1.25, 1.5 and 2.
const lineWidths = [1.5, 1.875, 2.25, 3];

const valueAt = (y: number, h = height) => (2 * y) / h - 1;
const reachOf = (lineWidth: number) => lineWidth / 2 + 0.5;

// A frame of `count` points `spacing` px apart, centred on the screen: its window is sized so.
function spaced(
  mode: FrameMode,
  count: number,
  spacing: number,
  value: (point: number, x: number) => number | readonly [number, number],
  canvasWidth = width,
  content: Parameters<typeof traceFrame>[2] = {},
): Frame {
  const frameWidth = (count * spacing) / canvasWidth;
  const viewStart = (1 - frameWidth) / 2;
  const centre = (point: number) =>
    canvasWidth * viewStart +
    (mode === FrameMode.minMax ? point + 0.5 : point) * spacing;
  const values: number[] = [];
  for (let point = 0; point < count; point++) {
    const v = value(point, centre(point));
    if (mode === FrameMode.minMax) {
      const [lo, hi] = typeof v === "number" ? [v, v] : v;
      values.push(lo, hi);
    } else {
      values.push(typeof v === "number" ? v : v[0]);
    }
  }
  return traceFrame(mode, values, {
    viewStart,
    viewEnd: viewStart + frameWidth,
    ...content,
  });
}

// A point's centre in device pixels, as hover and snap read it.
function centreX(
  drawing: Drawing,
  point: number,
  screen: ViewWindow = fullScreen,
): number {
  const position =
    drawing.frame.mode === FrameMode.minMax
      ? columnPosition(drawing.frame, point + 0.5)
      : pointPosition(drawing.frame, point);
  return (
    ((position - screen.start) / (screen.end - screen.start)) * drawing.width
  );
}

function maxAlpha(
  drawing: Drawing,
  columns: Iterable<number> = range(0, drawing.width),
): number {
  let most = 0;
  for (const x of columns) {
    for (let y = 0; y < drawing.height; y++) {
      most = Math.max(most, drawing.alpha(x, y));
    }
  }
  return most;
}

function range(from: number, to: number): number[] {
  const out: number[] = [];
  for (let x = Math.ceil(from); x < to; x++) {
    out.push(x);
  }
  return out;
}

// The pixel columns at least `margin` px inside the first and last point.
function interior(drawing: Drawing, margin: number): number[] {
  const first = centreX(drawing, 0);
  const last = centreX(drawing, drawing.frame.pointCount - 1);
  return range(
    Math.max(first + margin, 0),
    Math.min(last - margin, drawing.width),
  );
}

// Alpha-weighted centroid of a pixel row between two columns, in pixel coordinates.
function rowCentroid(
  drawing: Drawing,
  y: number,
  from = 0,
  to = drawing.width,
): number | undefined {
  let sum = 0;
  let weighted = 0;
  for (const x of range(from, to)) {
    const a = drawing.alpha(x, y);
    sum += a;
    weighted += a * (x + 0.5);
  }
  return sum > 0 ? weighted / sum : undefined;
}

describe("a steep min/max flank follows the line, with no steps", () => {
  // Cells 4 px wide, so a staircase would put each row's centroid up to 2 px off the line.
  const spacing = 4;
  const cases = [
    { name: "rising, spans meeting", rise: 5, span: 5 },
    { name: "falling, spans meeting", rise: -5, span: 5 },
    { name: "rising past each column's span", rise: 8, span: 2 },
    { name: "falling past each column's span", rise: -8, span: 2 },
  ];
  test.each(cases)("$name", ({ rise, span }) => {
    const count = 20;
    const start = rise > 0 ? 30 : height - 30;
    const frame = spaced(FrameMode.minMax, count, spacing, (point) => {
      const lo = start + rise * point - span / 2;
      return [valueAt(lo), valueAt(lo + span)];
    });
    const drawing = draw(frame);
    expect(drawing.error).toBe(0);
    // Between the second and the second-to-last column centres, away from the end caps.
    const centre = (point: number) => start + rise * point;
    const [low, high] = [centre(1), centre(count - 2)].sort((a, b) => a - b);
    for (let y = Math.ceil(low ?? 0); y < (high ?? 0); y++) {
      const row = y + 0.5;
      const ideal = centreX(drawing, 0) + ((row - start) / rise) * spacing;
      const found = rowCentroid(drawing, y);
      expect(found, `row ${String(y)} is drawn`).toBeDefined();
      expect(Math.abs((found ?? 0) - ideal), `row ${String(y)}`).toBeLessThan(
        0.5,
      );
    }
  });
});

describe("a trace is equally thick across the line at every slope", () => {
  const slopes = [0, 1, 4];
  const modes = [
    { name: "raw", mode: FrameMode.raw },
    { name: "min/max", mode: FrameMode.minMax },
  ];
  const cases = modes.flatMap(({ name, mode }) =>
    slopes.flatMap((slope) =>
      spacings.flatMap((spacing) =>
        lineWidths.map((lineWidth) => ({
          name,
          mode,
          slope,
          spacing,
          lineWidth,
        })),
      ),
    ),
  );
  // Tall enough that a slope of 4 still spans a few wide-spaced points.
  const tall = 800;
  test.each(cases)(
    "$name at slope $slope, $spacing px apart, $lineWidth px wide",
    ({ mode, slope, spacing, lineWidth }) => {
      const reach = (tall / 2 - 20) / Math.max(slope, 0.01);
      const span = Math.min(2 * reach, width * 0.9);
      const count = Math.max(2, Math.floor(span / spacing) + 1);
      const frame = spaced(mode, count, spacing, (_, x) =>
        valueAt(tall / 2 + slope * (x - width / 2), tall),
      );
      const drawing = draw(frame, { height: tall, lineWidthPixels: lineWidth });
      expect(drawing.error).toBe(0);
      const columns = interior(drawing, reachOf(lineWidth) + 1);
      expect(columns.length).toBeGreaterThan(0);
      for (const x of columns) {
        const across = columnCoverage(drawing, x) * Math.cos(Math.atan(slope));
        expect(
          Math.abs(across - lineWidth) / lineWidth,
          `column ${String(x)}`,
        ).toBeLessThan(0.15);
      }
    },
  );

  // Points far closer than a pixel, as a frame stretched far while zooming out: about 60 pieces
  // over each pixel, still one line's thickness.
  test("a frame stretched to points 0.06 px apart is as thick as the line", () => {
    const lineWidth = 3;
    const spacing = 0.06;
    const count = Math.floor((width * 0.8) / spacing);
    const frame = spaced(FrameMode.raw, count, spacing, () => 0);
    const drawing = draw(frame, { lineWidthPixels: lineWidth });
    expect(drawing.error).toBe(0);
    for (const x of interior(drawing, reachOf(lineWidth) + 1)) {
      expect(
        Math.abs(columnCoverage(drawing, x) - lineWidth) / lineWidth,
        `column ${String(x)}`,
      ).toBeLessThan(0.15);
    }
  });
});

test("edges are anti-aliased, with many alpha levels across a diagonal edge", () => {
  const frame = spaced(FrameMode.raw, 90, 4, (_, x) =>
    valueAt(height / 2 + 0.3 * (x - width / 2)),
  );
  const drawing = draw(frame);
  const levels = new Set<number>();
  for (let x = 0; x < width; x++) {
    for (let y = 0; y < height; y++) {
      const a = drawing.pixel(x, y)[3];
      if (a > 0 && a < 255) {
        levels.add(a);
      }
    }
  }
  expect(levels.size).toBeGreaterThanOrEqual(8);
});

// A translucent trace (a track left out of a comparison) is one layer, not its pieces layered over
// each other. A dimmed one (Waiting, the previous cycle) keeps its coverage, so it has no joins to
// blend.
describe("a faint trace blends once at its joins", () => {
  // A third of the points flat, where nothing overlaps, then a zigzag.
  const amplitude = 20;
  const cases = [FrameMode.raw, FrameMode.minMax].flatMap((mode) =>
    spacings.map((spacing) => ({ mode, spacing })),
  );
  test.each(cases)("mode $mode, $spacing px apart", ({ mode, spacing }) => {
    const count = Math.floor((width * 0.9) / spacing);
    const flat = Math.floor(count / 3);
    // On a pixel row's centre, so the flat run reaches the colour's full alpha.
    const level = (point: number) =>
      point < flat
        ? height / 2 + 0.5
        : height / 2 + (point % 2 === 0 ? amplitude : -amplitude);
    const frame = spaced(mode, count, spacing, (point) =>
      mode === FrameMode.minMax
        ? [valueAt(level(point) - 2), valueAt(level(point) + 2)]
        : valueAt(level(point)),
    );
    const drawing = draw(frame, { color: [1, 1, 1, 0.5] });
    // The flat run, from the first point to the last before the zigzag, away from both ends.
    const flatColumns = range(
      centreX(drawing, 0) + 3,
      centreX(drawing, flat - 1) - 3,
    );
    const single = maxAlpha(drawing, flatColumns);
    expect(single).toBeGreaterThan(0.3);
    expect(maxAlpha(drawing)).toBeLessThanOrEqual(single + byte);
  });
});

describe("lanes are drawn apart", () => {
  const colors: Rgba[] = [
    [1, 0, 0, 1],
    [0, 1, 0, 1],
    [0, 0, 1, 1],
  ];

  test("a lane never joins the previous lane's last value, and every lane draws", () => {
    const count = 60;
    const spacing = 4;
    const frameWidth = (count * spacing) / width;
    // Each lane at its own level, so none hides another.
    const levels = [-0.9, 0.9, -0.5];
    const frame = frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      lanes: levels.map((level) =>
        Array.from({ length: count * 2 }, () => level),
      ),
      viewStart: (1 - frameWidth) / 2,
      viewEnd: (1 + frameWidth) / 2,
    });
    const drawing = draw(frame, {
      laneColors: colors,
      layout: ViewLayout.overlaid,
    });
    expect(drawing.error).toBe(0);
    const yOf = (value: number) => ((value + 1) / 2) * height;
    levels.forEach((level, lane) => {
      const y = Math.floor(yOf(level));
      const drawn = range(0, width).some(
        (x) => (drawing.pixel(x, y)[lane] ?? 0) > 200 * overlaidTraceAlpha,
      );
      expect(drawn, `lane ${String(lane)}`).toBe(true);
    });
    const reach = reachOf(3);
    // Between the levels, where a join from one lane's last value to the next's first would run.
    for (
      let y = Math.ceil(yOf(-0.5) + reach + 1);
      y < yOf(0.9) - reach - 1;
      y++
    ) {
      for (let x = 0; x < width; x++) {
        expect(drawing.alpha(x, y), `${String(x)}, ${String(y)}`).toBe(0);
      }
    }
  });

  test("stacked lanes stay in their lanes", () => {
    const count = 200;
    const frame = frameOf({
      mode: FrameMode.raw,
      pointCount: count,
      lanes: colors.map((_, lane) =>
        Array.from(
          { length: count },
          (_value, point) => 0.8 * Math.sin(point / (5 + lane)),
        ),
      ),
    });
    const drawing = draw(frame, {
      laneColors: colors,
      layout: ViewLayout.stacked,
    });
    const reach = reachOf(3);
    const placed = traceLanes(colors.length, ViewLayout.stacked, false);
    for (let x = 0; x < width; x++) {
      for (let y = 0; y < height; y++) {
        const pixel = drawing.pixel(x, y);
        if (pixel[3] === 0) {
          continue;
        }
        const lane = [0, 1, 2].reduce((best, channel) =>
          (pixel[channel] ?? 0) > (pixel[best] ?? 0) ? channel : best,
        );
        const { center, halfHeight } = placed[lane] ?? {
          center: 0,
          halfHeight: 1,
        };
        const bottom = ((center - halfHeight + 1) / 2) * height;
        const top = ((center + halfHeight + 1) / 2) * height;
        expect(y + 0.5).toBeGreaterThan(bottom - reach);
        expect(y + 0.5).toBeLessThan(top + reach);
      }
    }
  });
});

describe("silence and lone values still draw; values that are not finite leave a gap", () => {
  test("a silent min/max frame draws a line at the centre", () => {
    const drawing = draw(spaced(FrameMode.minMax, 300, 1, () => 0));
    for (const x of interior(drawing, 3)) {
      expect(columnCoverage(drawing, x)).toBeCloseTo(3, 0);
    }
  });

  test("a raw frame of one point draws a dot", () => {
    const frame = traceFrame(FrameMode.raw, [0], {
      viewStart: 0.5,
      viewEnd: 0.6,
    });
    const drawing = draw(frame);
    expect(drawing.alpha(width / 2, height / 2)).toBeGreaterThan(0.5);
  });

  const level = 0.3;
  const bad = [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY];
  const where = ["min", "max", "both"] as const;
  const cases = spacings.flatMap((spacing) =>
    bad.flatMap((value) => [
      ...where.map((part) => ({
        mode: FrameMode.minMax,
        spacing,
        value,
        part,
      })),
      { mode: FrameMode.raw, spacing, value, part: "value" as const },
    ]),
  );
  test.each(cases)(
    "mode $mode, $value in its $part, $spacing px apart",
    ({ mode, spacing, value, part }) => {
      const count = Math.min(15, Math.floor((width * 0.9) / spacing));
      const middle = Math.floor(count / 2);
      const frame = spaced(mode, count, spacing, (point) => {
        if (point !== middle) {
          return level;
        }
        return part === "min"
          ? [value, level]
          : part === "max"
            ? [level, value]
            : [value, value];
      });
      const lineWidth = 3;
      const reach = reachOf(lineWidth);
      const drawing = draw(frame, { lineWidthPixels: lineWidth });
      expect(drawing.error).toBe(0);
      const y = ((level + 1) / 2) * height;
      for (let row = 0; row < height; row++) {
        for (let x = 0; x < width; x++) {
          if (drawing.alpha(x, row) > 0) {
            expect(
              Math.abs(row + 0.5 - y),
              `${String(x)}, ${String(row)}`,
            ).toBeLessThan(reach + 1);
          }
        }
      }
      if (spacing > reach) {
        const centre = centreX(drawing, middle);
        for (const x of range(
          centre - (spacing - reach) - 0.5,
          centre + (spacing - reach) - 0.5,
        )) {
          if (Math.abs(x + 0.5 - centre) < spacing - reach) {
            expect(columnCoverage(drawing, x), `column ${String(x)}`).toBe(0);
          }
        }
      }
    },
  );
});

describe("far off-scale values are drawn along the true line", () => {
  // At −40 dB a value of 1 sits 50 lane heights above the screen.
  const options: DrawOptions = { verticalScaleDb: -40 };
  const spacing = 40;
  const lineY = (value: number) => ((value / 0.01 + 1) / 2) * height;

  test.each([
    { name: "from the screen to 100 lane heights above", from: 0, to: 2 },
    { name: "from 50 lane heights above to 50 below", from: 1, to: -1 },
  ])("$name", ({ from, to }) => {
    const frame = spaced(FrameMode.raw, 4, spacing, (point) =>
      point % 2 === 0 ? from : to,
    );
    const drawing = draw(frame, options);
    expect(drawing.error).toBe(0);
    const [ya, yb] = [lineY(from), lineY(to)];
    const xa = centreX(drawing, 0);
    const reach = reachOf(3);
    let rows = 0;
    // The rows the first segment crosses, away from its points' own dots.
    for (let y = 0; y < height; y++) {
      const row = y + 0.5;
      if (row < Math.min(ya, yb) + 4 || row > Math.max(ya, yb) - 4) {
        continue;
      }
      const ideal = xa + ((row - ya) / (yb - ya)) * spacing;
      const found = rowCentroid(
        drawing,
        y,
        ideal - reach - 2,
        ideal + reach + 2,
      );
      rows += 1;
      expect(found, `row ${String(y)} is drawn`).toBeDefined();
      expect(Math.abs((found ?? 0) - ideal), `row ${String(y)}`).toBeLessThan(
        0.5,
      );
    }
    expect(rows).toBeGreaterThan(0);
  });

  test("adjacent points at +3e38 and −3e38 draw a stroke across the whole screen", () => {
    const frame = spaced(FrameMode.raw, 6, spacing, (point) =>
      point === 2 ? 3e38 : point === 3 ? -3e38 : 0,
    );
    const drawing = draw(frame);
    expect(drawing.error).toBe(0);
    const reach = reachOf(3);
    const middle = (centreX(drawing, 2) + centreX(drawing, 3)) / 2;
    for (let y = 0; y < height; y++) {
      const crossing = range(0, width).some(
        (x) => Math.abs(x + 0.5 - middle) < reach && drawing.alpha(x, y) > 0.9,
      );
      expect(crossing, `row ${String(y)}`).toBe(true);
    }
  });

  test.each([1e30, 3e38])(
    "a value of %f draws a stroke leaving the screen",
    (value) => {
      const count = 9;
      const middle = 4;
      const frame = spaced(FrameMode.raw, count, spacing, (point) =>
        point === middle ? value : 0,
      );
      const drawing = draw(frame);
      expect(drawing.error).toBe(0);
      const reach = reachOf(3);
      const before = centreX(drawing, middle - 1);
      const after = centreX(drawing, middle + 1);
      // Above the trace, only the two strokes up to it, rising from its neighbours.
      for (let y = Math.ceil(height / 2 + reach + 1); y < height; y++) {
        let drawn = 0;
        for (let x = 0; x < width; x++) {
          if (drawing.alpha(x, y) > 0) {
            drawn += 1;
            const near =
              Math.abs(x + 0.5 - before) < reach + 1 ||
              Math.abs(x + 0.5 - after) < reach + 1;
            expect(near, `${String(x)}, ${String(y)}`).toBe(true);
          }
        }
        expect(drawn, `row ${String(y)}`).toBeGreaterThan(0);
      }
    },
  );
});

describe("min/max bands far off-scale are filled correctly", () => {
  // At −40 dB a value of 2 sits 100 lane heights above the screen.
  const options: DrawOptions = { verticalScaleDb: -40 };
  const scale = 0.01;
  const reach = reachOf(3);
  // A value's height in device pixels, guarded as the renderer guards it.
  const pixels = (value: number) =>
    Math.min(Math.max((value / scale) * (height / 2), -1e15), 1e15) +
    height / 2;
  const count = (spacing: number) =>
    Math.min(41, Math.floor((width * 0.8) / spacing) | 1);

  // Every pixel between the interpolated lo and hi polylines, at least 1 px from them, is solid.
  function checkSolid(
    drawing: Drawing,
    bands: readonly (readonly [number, number])[],
    spacing: number,
  ): number {
    const first = centreX(drawing, 0);
    let checked = 0;
    for (const x of interior(drawing, 0.5)) {
      const t = (x + 0.5 - first) / spacing;
      const i = Math.min(Math.max(Math.floor(t), 0), bands.length - 2);
      const f = Math.min(Math.max(t - i, 0), 1);
      const [loA, hiA] = bands[i] ?? [0, 0];
      const [loB, hiB] = bands[i + 1] ?? [0, 0];
      const lo = pixels(loA) + (pixels(loB) - pixels(loA)) * f;
      const hi = pixels(hiA) + (pixels(hiB) - pixels(hiA)) * f;
      for (
        let y = Math.max(0, Math.ceil(lo + 0.5));
        y < height && y + 0.5 < hi - 1;
        y++
      ) {
        expect(
          drawing.alpha(x, y),
          `${String(x)}, ${String(y)}`,
        ).toBeGreaterThanOrEqual(1 - byte);
        checked += 1;
      }
    }
    return checked;
  }

  const spacingsHere = [1, 2.1, 4, 40];
  test.each(spacingsHere)(
    "lo and hi beyond opposite edges fill the screen, %f px apart",
    (spacing) => {
      const n = count(spacing);
      const bands = Array.from({ length: n }, () => [-2, 2] as const);
      const drawing = draw(
        spaced(FrameMode.minMax, n, spacing, () => [-2, 2]),
        options,
      );
      expect(drawing.error).toBe(0);
      for (const x of interior(drawing, 0.5)) {
        expect(
          columnCoverage(drawing, x),
          `column ${String(x)}`,
        ).toBeGreaterThanOrEqual(height * (1 - byte));
      }
      expect(checkSolid(drawing, bands, spacing)).toBeGreaterThan(0);
    },
  );

  const lone = spacingsHere.flatMap((spacing) =>
    [
      { name: "hi beyond the top", band: [0, 2] as const },
      { name: "lo beyond the bottom", band: [-2, 0] as const },
      { name: "hi at 3e38", band: [0, 3e38] as const },
    ].map((shape) => ({ ...shape, spacing })),
  );
  test.each(lone)(
    "one column with $name is solid within its envelope, $spacing px apart",
    ({ band, spacing }) => {
      const n = count(spacing);
      const middle = Math.floor(n / 2);
      const bands = Array.from({ length: n }, (_, point) =>
        point === middle ? band : ([0, 0] as const),
      );
      const drawing = draw(
        spaced(FrameMode.minMax, n, spacing, (point) => bands[point] ?? [0, 0]),
        options,
      );
      expect(drawing.error).toBe(0);
      expect(checkSolid(drawing, bands, spacing)).toBeGreaterThan(0);
      // An opaque white trace: every pixel is grey, never another colour.
      for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
          const [r, g, b, a] = drawing.pixel(x, y);
          expect([r, g, b], `${String(x)}, ${String(y)}`).toEqual([a, a, a]);
        }
      }
    },
  );

  test.each(spacingsHere)(
    "both beyond the top draw only the strokes to the neighbours, %f px apart",
    (spacing) => {
      const n = count(spacing);
      const middle = Math.floor(n / 2);
      const drawing = draw(
        spaced(FrameMode.minMax, n, spacing, (point) =>
          point === middle ? [1.5, 2] : [0, 0],
        ),
        options,
      );
      expect(drawing.error).toBe(0);
      const before = centreX(drawing, middle - 1);
      const after = centreX(drawing, middle + 1);
      // The strokes leave the screen within a third of a pixel of the neighbours' x.
      for (let y = Math.ceil(height / 2 + reach + 1); y < height; y++) {
        let drawn = 0;
        for (let x = 0; x < width; x++) {
          if (drawing.alpha(x, y) > 0) {
            drawn += 1;
            const near =
              Math.abs(x + 0.5 - before) < reach + 1.5 ||
              Math.abs(x + 0.5 - after) < reach + 1.5;
            expect(near, `${String(x)}, ${String(y)}`).toBe(true);
          }
        }
        expect(drawn, `row ${String(y)}`).toBeGreaterThan(0);
      }
    },
  );
});

describe("each point is drawn where hover and snap read it", () => {
  const cases = [
    { startFraction: 0, visibleSamples: 12, screen: fullScreen },
    { startFraction: 0.5, visibleSamples: 12, screen: fullScreen },
    { startFraction: 0.99, visibleSamples: 12, screen: fullScreen },
    { startFraction: 0.5, visibleSamples: 10, screen: fullScreen },
    {
      startFraction: 0.5,
      visibleSamples: 12,
      screen: { start: 0.1, end: 0.9 },
    },
  ];
  test.each(cases)(
    "raw, start fraction $startFraction, $visibleSamples visible, screen $screen.start to $screen.end",
    ({ startFraction, visibleSamples, screen }) => {
      // Every other point missing, so each present one is a dot of its own.
      const values = Array.from({ length: 12 }, (_, point) =>
        point % 2 === 0 ? 0.2 : Number.NaN,
      );
      const frame = traceFrame(FrameMode.raw, values, {
        startFraction,
        visibleSamples,
        viewStart: 0.05,
        viewEnd: 0.95,
      });
      const drawing = draw(frame, { view: screen });
      checkDots(drawing, screen, 12);
    },
  );

  test("min/max columns under a narrower screen", () => {
    const values = Array.from({ length: 12 }, (_, point) =>
      point % 2 === 0 ? [0.2, 0.2] : [Number.NaN, Number.NaN],
    ).flat();
    const screen = { start: 0.1, end: 0.9 };
    const frame = traceFrame(FrameMode.minMax, values, {
      viewStart: 0.05,
      viewEnd: 0.95,
    });
    checkDots(draw(frame, { view: screen }), screen, 12);
  });

  function checkDots(
    drawing: Drawing,
    screen: ViewWindow,
    count: number,
  ): void {
    const y = ((0.2 + 1) / 2) * height;
    let checked = 0;
    for (let point = 0; point < count; point += 2) {
      const x = centreX(drawing, point, screen);
      if (x < 10 || x > width - 10) {
        continue;
      }
      let sum = 0;
      let weighted = 0;
      for (let row = Math.floor(y - 8); row < y + 8; row++) {
        for (const column of range(x - 8, x + 8)) {
          const a = drawing.alpha(column, row);
          sum += a;
          weighted += a * (column + 0.5);
        }
      }
      expect(sum, `point ${String(point)} is drawn`).toBeGreaterThan(0);
      expect(
        Math.abs(weighted / sum - x),
        `point ${String(point)}`,
      ).toBeLessThan(0.25);
      checked += 1;
    }
    expect(checked).toBeGreaterThan(2);
  }

  test("the first and last points' round ends are drawn whole", () => {
    const lineWidth = 6;
    const frame = spaced(FrameMode.raw, 200, 1, () => 0);
    const drawing = draw(frame, { lineWidthPixels: lineWidth });
    const y = height / 2;
    const first = centreX(drawing, 0);
    const last = centreX(drawing, 199);
    expect(drawing.alpha(Math.floor(first - 2), y)).toBeGreaterThan(0.9);
    expect(drawing.alpha(Math.floor(last + 2), y)).toBeGreaterThan(0.9);
  });
});

describe("joins on pixel centres shade once", () => {
  // The trace on a pixel row's centre, so a 3 px line covers that row fully.
  const centre = height / 2 + 0.5;
  const count = 300;
  test.each([
    { name: "a flat raw trace", mode: FrameMode.raw, spikes: false },
    { name: "a flat min/max trace", mode: FrameMode.minMax, spikes: false },
    {
      name: "a min/max trace with bands around it every fourth column",
      mode: FrameMode.minMax,
      spikes: true,
    },
  ])("$name", ({ mode, spikes }) => {
    const values = Array.from({ length: count }, (_, point) => {
      const half = spikes && point % 4 === 0 ? 10 : 0;
      return mode === FrameMode.minMax
        ? [valueAt(centre - half), valueAt(centre + half)]
        : [valueAt(centre)];
    }).flat();
    // Cell edges at x.5, on pixel centres: min/max columns from x = 50.5, raw points at whole
    // pixels from x = 50, each cell half a pixel either side.
    const viewStart = (mode === FrameMode.minMax ? 50.5 : 50) / width;
    const frame = traceFrame(mode, values, {
      viewStart,
      viewEnd: viewStart + count / width,
    });
    const drawing = draw(frame, { color: [1, 1, 1, 0.5], lineWidthPixels: 3 });
    expect(drawing.error).toBe(0);
    for (const x of range(60, 340)) {
      expect(
        Math.abs(drawing.alpha(x, Math.floor(centre)) - 0.5),
        `column ${String(x)}`,
      ).toBeLessThanOrEqual(byte);
    }
  });

  // Points on pixel centres, closer than a pixel, across a canvas as wide as the widest editor at
  // scale 2, where a float's step in x is largest: the bands either side of each point meet, with
  // no pixel between them left out.
  test.each([0.5, 0.25])(
    "bands %s px apart meet on pixel centres",
    (spacing) => {
      const wide = 5528;
      const low = 40;
      const count = Math.floor((wide - 4) / spacing);
      const viewStart = 1.5 / wide;
      const frame = traceFrame(
        FrameMode.minMax,
        Array.from({ length: count }, () => [-0.6, 0.6]).flat(),
        {
          viewStart: viewStart - (0.5 * spacing) / wide,
          viewEnd: viewStart + ((count - 0.5) * spacing) / wide,
        },
      );
      const drawing = draw(frame, {
        width: wide,
        height: low,
        lineWidthPixels: 3,
      });
      expect(drawing.error).toBe(0);
      for (const x of range(4, wide - 4)) {
        expect(drawing.alpha(x, low / 2), `column ${String(x)}`).toBe(1);
      }
    },
  );
});

describe("long frames, and lanes that start mid-frame, draw whole", () => {
  const wide = 2100;
  const ramp = (count: number) => (point: number) =>
    -0.8 + (1.6 * point) / (count - 1);

  function checkRamp(drawing: Drawing, value: (x: number) => number): void {
    for (const x of interior(drawing, 3)) {
      let sum = 0;
      let weighted = 0;
      for (let y = 0; y < drawing.height; y++) {
        const a = drawing.alpha(x, y);
        sum += a;
        weighted += a * (y + 0.5);
      }
      expect(sum, `column ${String(x)}`).toBeGreaterThan(1.5);
      const ideal = ((value(x + 0.5) + 1) / 2) * drawing.height;
      expect(
        Math.abs(weighted / sum - ideal),
        `column ${String(x)}`,
      ).toBeLessThan(1);
    }
  }

  const cases = [
    ...[2047, 2048, 2049, 4096, 4097].map((count) => ({
      mode: FrameMode.raw,
      count,
    })),
    ...[1023, 1024, 1025, 2048, 2049].map((count) => ({
      mode: FrameMode.minMax,
      count,
    })),
  ];
  test.each(cases)("mode $mode, $count points", ({ mode, count }) => {
    const spacing = (wide * 0.95) / count;
    const shape = ramp(count);
    const frame = spaced(mode, count, spacing, (point) => shape(point), wide);
    const drawing = draw(frame, { width: wide });
    expect(drawing.error).toBe(0);
    const first = centreX(drawing, 0);
    checkRamp(drawing, (x) => shape((x - first) / spacing));
  });

  // The values' storage grows only when a frame needs more: a frame one point longer than the last
  // still needs its own room, the last point reading one point past its data.
  test.each([
    { mode: FrameMode.raw, counts: [300, 301, 302, 303, 300, 299] },
    { mode: FrameMode.minMax, counts: [150, 151, 152, 153, 150, 149] },
  ])(
    "mode $mode, a point longer or shorter each frame, draws each whole",
    ({ mode, counts }) => {
      const surface = freshSurface(width, height);
      for (const count of counts) {
        const spacing = (width * 0.9) / count;
        const shape = ramp(count);
        const frame = spaced(mode, count, spacing, (point) => shape(point));
        const drawing = drawOn(surface, frame);
        expect(drawing.error, `${String(count)} points`).toBe(0);
        const first = centreX(drawing, 0);
        checkRamp(drawing, (x) => shape((x - first) / spacing));
      }
    },
  );

  test("a second lane starting mid-frame", () => {
    const count = 1500;
    const shape = ramp(count);
    const frame = frameOf({
      mode: FrameMode.raw,
      pointCount: count,
      lanes: [0, 1].map(() =>
        Array.from({ length: count }, (_, p) => shape(p)),
      ),
      viewStart: 0,
      viewEnd: 1,
    });
    const drawing = draw(frame, {
      width: wide,
      layout: ViewLayout.stacked,
      laneColors: [
        [1, 0, 0, 1],
        [0, 1, 0, 1],
      ],
    });
    // The second lane, in the bottom half: its ramp runs through all its columns.
    for (let x = 4; x < wide - 4; x++) {
      const point = (x + 0.5) / (wide / count);
      const value = shape(point);
      const y = Math.floor(((value * 0.5 - 0.5 + 1) / 2) * height);
      const near = [y - 1, y, y + 1].some(
        (row) => drawing.pixel(x, row)[1] > 100,
      );
      expect(near, `column ${String(x)}`).toBe(true);
    }
    // The first lane, in the top half, ends at its own last value: nothing runs from there to
    // the second lane's first, which comes next in the frame's values.
    const lastRow = Math.floor(
      ((shape(count - 1) * 0.5 + 0.5 + 1) / 2) * height,
    );
    for (let x = wide - 4; x < wide; x++) {
      for (let y = 0; y < height; y++) {
        if (drawing.pixel(x, y)[0] > 100) {
          expect(
            Math.abs(y - lastRow),
            `${String(x)}, ${String(y)}`,
          ).toBeLessThanOrEqual(3);
        }
      }
    }
  });

  test("a short frame after a long one draws only its own data, and a long one after it all", () => {
    const long = 4097;
    const short = 100;
    const longFrame = () =>
      spaced(FrameMode.raw, long, (wide * 0.95) / long, ramp(long), wide);
    draw(longFrame(), { width: wide });
    const shortFrame = spaced(FrameMode.raw, short, 2, () => 0, wide);
    const drawing = draw(shortFrame, { width: wide });
    const first = centreX(drawing, 0);
    const last = centreX(drawing, short - 1);
    for (let x = 0; x < wide; x++) {
      if (x + 0.5 < first - 3 || x + 0.5 > last + 3) {
        expect(columnCoverage(drawing, x), `column ${String(x)}`).toBe(0);
      }
    }
    const again = draw(longFrame(), { width: wide });
    const spacing = (wide * 0.95) / long;
    const start = centreX(again, 0);
    checkRamp(again, (x) => ramp(long)((x - start) / spacing));
  });
});

describe("a min/max band's interior is solid", () => {
  const count = (spacing: number) =>
    Math.min(60, Math.floor((width * 0.9) / spacing));
  const shapes = [
    { name: "a constant band", half: () => 0.5 },
    {
      name: "an alternating span",
      half: (point: number) => (point % 2 === 0 ? 0.5 : 0.3),
    },
    {
      name: "an envelope narrowing then widening",
      half: (point: number, n: number) =>
        0.1 + (0.4 * Math.abs(point - n / 2)) / (n / 2),
    },
  ];
  const cases = shapes.flatMap((shape) =>
    [1, 2.1, 4, 40].map((spacing) => ({ ...shape, spacing })),
  );
  test.each(cases)("$name, $spacing px apart", ({ half, spacing }) => {
    const n = count(spacing);
    const frame = spaced(FrameMode.minMax, n, spacing, (point) => [
      -half(point, n),
      half(point, n),
    ]);
    const opaque = draw(frame);
    const first = centreX(opaque, 0);
    const halfAt = (x: number) => {
      const t = (x - first) / spacing;
      const i = Math.min(Math.max(Math.floor(t), 0), n - 2);
      const f = Math.min(Math.max(t - i, 0), 1);
      return half(i, n) * (1 - f) + half(i + 1, n) * f;
    };
    for (const x of interior(opaque, 0.5)) {
      const extent = (halfAt(x + 0.5) * height) / 2;
      for (
        let y = Math.ceil(height / 2 - extent + 1);
        y + 0.5 < height / 2 + extent - 1;
        y++
      ) {
        expect(
          opaque.alpha(x, y),
          `${String(x)}, ${String(y)}`,
        ).toBeGreaterThanOrEqual(1 - byte);
      }
    }
    const translucent = draw(frame, { color: [1, 1, 1, 0.5] });
    const middle = Math.max(
      ...interior(translucent, 0.5).map((x) =>
        translucent.alpha(x, height / 2),
      ),
    );
    expect(maxAlpha(translucent)).toBeLessThanOrEqual(middle + byte);
  });
});

// Traces are layered over each other in lane order, later over earlier, as the canvas blends one
// trace after another. Premultiplied, as the canvas holds its pixels (0 to 1).
type Pixel = readonly [number, number, number, number];
const transparent: Pixel = [0, 0, 0, 0];
function over(below: Pixel, color: Rgba): Pixel {
  const a = color[3];
  return [
    color[0] * a + below[0] * (1 - a),
    color[1] * a + below[1] * (1 - a),
    color[2] * a + below[2] * (1 - a),
    a + below[3] * (1 - a),
  ];
}
// A colour of its own for each lane, unlike its neighbours'.
const laneColor = (lane: number, alpha = 1): Rgba => [
  (lane % 4) / 3,
  (Math.floor(lane / 4) % 4) / 3,
  lane % 2 === 0 ? 1 : 0.25,
  alpha,
];
// A lane's colour as Overlay draws it: translucent, as a whole.
const overlaid = (color: Rgba): Rgba => [
  color[0],
  color[1],
  color[2],
  color[3] * overlaidTraceAlpha,
];
function expectPixel(
  drawing: Drawing,
  x: number,
  y: number,
  expected: Pixel,
  tolerance: number,
): void {
  const actual = drawing.pixel(x, y);
  expected.forEach((value, channel) => {
    expect(
      Math.abs((actual[channel] ?? 0) - value * 255),
      `${String(x)}, ${String(y)} channel ${String(channel)}: ${String(actual)}`,
    ).toBeLessThanOrEqual(tolerance);
  });
}
// Flat overlaid lanes, each at its own level, across the whole screen.
function flatLanes(levels: readonly number[]): Frame {
  const count = 100;
  return frameOf({
    mode: FrameMode.minMax,
    pointCount: count,
    viewStart: 0,
    viewEnd: 1,
    lanes: levels.map((level) =>
      Array.from({ length: count * 2 }, () => level),
    ),
  });
}
const rowOf = (value: number) => Math.floor(((value + 1) / 2) * height);
// The row of `value` in `lane`.
const laneRowOf = (lane: Lane | undefined, value: number) =>
  Math.floor(
    (((lane?.center ?? 0) + (lane?.halfHeight ?? 1) * value + 1) / 2) * height,
  );
// Overlaid, a Compare frame of two tracks: the tracks share the upper half and the sum has the
// lower half to itself, with its shading (FR-15.1).
const [overlaidTracks, , overlaidSum] = traceLanes(
  3,
  ViewLayout.overlaid,
  true,
);
// The same pixels everywhere.
function expectSame(drawing: Drawing, reference: Drawing): void {
  expect(drawing.width).toBe(reference.width);
  for (let y = 0; y < drawing.height; y++) {
    for (let x = 0; x < drawing.width; x++) {
      expect(drawing.pixel(x, y), `${String(x)}, ${String(y)}`).toEqual(
        reference.pixel(x, y),
      );
    }
  }
}

describe("lanes layer in order, whatever their channel and target", () => {
  // Each count of targets in use, either side of each target's last channel, and the most lanes.
  const counts = [
    ...new Set([
      ...Array.from({ length: coverageAttachments }, (_, target) => [
        4 * target + 1,
        4 * target + 4,
      ]).flat(),
      maxLanes,
    ]),
  ].filter((count) => count <= maxLanes);
  const spread = (count: number) =>
    Array.from({ length: count }, (_, lane) =>
      count === 1 ? 0 : -0.9 + (1.8 * lane) / (count - 1),
    );

  test.each(counts)("%i lanes each draw in their own colour", (count) => {
    const levels = spread(count);
    const colors = levels.map((_, lane) => laneColor(lane));
    const drawing = draw(flatLanes(levels), {
      laneColors: colors,
      layout: ViewLayout.overlaid,
    });
    expect(drawing.error).toBe(0);
    levels.forEach((level, lane) => {
      // Overlaid, a lane alone has nothing behind it and is opaque.
      const color = colors[lane] ?? laneColor(lane);
      expectPixel(
        drawing,
        width / 2,
        rowOf(level),
        over(transparent, count === 1 ? color : overlaid(color)),
        2,
      );
    });
  });

  test.each(counts)(
    "%i translucent lanes over each other layer in lane order",
    (count) => {
      const colors = Array.from({ length: count }, (_, lane) =>
        laneColor(lane, 0.5),
      );
      const drawing = draw(flatLanes(colors.map(() => 0)), {
        laneColors: colors,
        layout: ViewLayout.overlaid,
      });
      expect(drawing.error).toBe(0);
      expectPixel(
        drawing,
        width / 2,
        rowOf(0),
        (count === 1 ? colors : colors.map(overlaid)).reduce(over, transparent),
        count,
      );
    },
  );

  // Every lane but these pairs opaque at a level of its own; each pair shares one, across the
  // last channel of a target and the first of the next.
  test("a lane in the next target lies over the lane before it", () => {
    const pairs = Array.from(
      { length: Math.min(coverageAttachments, maxLanes / 4) - 1 },
      (_, target) => [4 * target + 3, 4 * target + 4] as const,
    );
    const seconds = new Set(pairs.map(([, second]) => second));
    let slot = -1;
    const slots = Array.from({ length: maxLanes }, (_, lane) =>
      seconds.has(lane) ? slot : ++slot,
    );
    const levels = slots.map((at) => -0.9 + (1.8 * at) / slot);
    const paired = new Set(pairs.flat());
    const colors = levels.map((_, lane) =>
      laneColor(lane, paired.has(lane) ? 0.5 : 1),
    );
    const drawing = draw(flatLanes(levels), {
      laneColors: colors,
      layout: ViewLayout.overlaid,
    });
    for (const [first, second] of pairs) {
      expectPixel(
        drawing,
        width / 2,
        rowOf(levels[first] ?? 0),
        over(
          over(transparent, overlaid(colors[first] ?? laneColor(first))),
          overlaid(colors[second] ?? laneColor(second)),
        ),
        2,
      );
    }
  });

  // Two tracks that cancel in their sum, with the shading behind the sum lane; the traces
  // translucent over it, drawn twice, as the next frame is.
  test("translucent lanes over Compare's shading blend as before, frame after frame", () => {
    const own = { correlation: 0, related: false, offset: 0, inverted: false };
    const alike = {
      correlation: 0.9,
      related: true,
      offset: 0,
      inverted: false,
    };
    const count = 100;
    const band = (half: number) =>
      Array.from({ length: count * 2 }, (_, k) => (k % 2 === 0 ? -half : half));
    const frame = frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      viewStart: 0,
      viewEnd: 1,
      lanes: [band(0.5), band(0.4), band(0)],
      comparison: { sumGain: -3, fixedGain: 3, matches: [own, alike, alike] },
      synced: true,
      cursor: 0.75,
    });
    const colors = [0, 1, 2].map((lane) => laneColor(lane, 0.5));
    const options: DrawOptions = {
      laneColors: colors,
      layout: ViewLayout.overlaid,
    };
    const shade: Rgba = [1, 0, 0, 0.16];
    const shaded = over(transparent, shade);
    const [first, second] = colors.map(overlaid) as [Rgba, Rgba];
    // The sum, alone in its lane, opaque.
    const sum = colors[2] ?? laneColor(2);
    // The shading in the sum's lane alone, under the sum; the tracks over no shading, the later
    // over the earlier.
    const places: [number, Pixel][] = [
      [laneRowOf(overlaidSum, 1) - 4, shaded],
      [laneRowOf(overlaidSum, 0), over(shaded, sum)],
      [height - 4, transparent],
      [laneRowOf(overlaidTracks, 0.45), over(transparent, first)],
      [laneRowOf(overlaidTracks, 0), over(over(transparent, first), second)],
    ];
    const drawings = [draw(frame, options), draw(frame, options)];
    for (const drawing of drawings) {
      expect(drawing.error).toBe(0);
      for (const [y, expected] of places) {
        expectPixel(drawing, width / 2, y, expected, 3);
      }
    }
    // The playhead, drawn after the traces with the shading's program, the same both times; the
    // places above are left of it, in the current cycle.
    const [once, twice] = drawings as [Drawing, Drawing];
    const playhead = Math.round(width * 0.75);
    expect(once.alpha(playhead, height / 2)).toBeGreaterThan(0.9);
    expect(twice.pixel(playhead, height / 2)).toEqual(
      once.pixel(playhead, height / 2),
    );
  });

  // A difference is read off its lane's colours: this track reaches from -0.5 to 0.5 and the
  // other from -0.75 to 0.25, so between -0.5 and 0.25 both do (this track's colour, dulled), up
  // to 0.5 only this track does (lost) and down to -0.75 only the other does (gained). Nothing is
  // drawn as the difference's own wave, which lies elsewhere here so that it would show.
  // Stacked, the difference has the last lane; overlaid, the lower half, under the tracks' upper
  // half (FR-15.1): no track is drawn over its parts, which keep their own colours.
  test.each(Object.keys(ViewLayout) as (keyof typeof ViewLayout)[])(
    "%s, a difference's lane is filled with what is shared, lost and gained",
    (layout) => {
      const none = {
        correlation: 0,
        related: false,
        offset: 0,
        inverted: false,
      };
      const count = 100;
      const band = (low: number, high: number) =>
        Array.from({ length: count * 2 }, (_, k) => (k % 2 === 0 ? low : high));
      const frame = frameOf({
        mode: FrameMode.minMax,
        pointCount: count,
        viewStart: 0,
        viewEnd: 1,
        lanes: [band(-0.5, 0.5), band(-0.75, 0.25), band(0.85, 0.95)],
        comparison: {
          lane: CompareLane.difference,
          sumGain: Number.NaN,
          fixedGain: Number.NaN,
          matches: [none, none],
        },
      });
      const colors = [0, 1, 2].map((lane) => laneColor(lane));
      const drawing = draw(frame, {
        laneColors: colors,
        layout: ViewLayout[layout],
      });
      expect(drawing.error).toBe(0);
      const [tracks, , differenceLane] = traceLanes(
        3,
        ViewLayout[layout],
        true,
      );
      const lane = differenceLane ?? { center: 0, halfHeight: 1 };
      const row = (value: number) =>
        Math.floor(((lane.center + lane.halfHeight * value + 1) / 2) * height);
      // Opaque: this track's colour moved toward the screen's, with nothing showing through.
      const [r, g, b] = colors[0] as Rgba;
      const toward = (screen: number, colour: number) =>
        screen + differenceSharedStrength * (colour - screen);
      const shared: Pixel = [
        toward(screenColor[0], r),
        toward(screenColor[1], g),
        toward(screenColor[2], b),
        1,
      ];
      const places: [number, Pixel][] = [
        [0, shared],
        [0.375, [1, 0, 0, 1]],
        [-0.625, [0, 1, 0, 1]],
        [0.9, transparent],
        [-0.9, transparent],
      ];
      for (const [value, expected] of places) {
        expectPixel(drawing, width / 2, row(value), expected, 3);
      }
      // The tracks are drawn in their own lane: this track's where only it reaches, translucent
      // when overlaid, while the difference's parts stay opaque.
      const mine = colors[0] as Rgba;
      expectPixel(
        drawing,
        width / 2,
        laneRowOf(tracks, 0.375),
        over(
          transparent,
          ViewLayout[layout] === ViewLayout.overlaid ? overlaid(mine) : mine,
        ),
        3,
      );
    },
  );

  // Two tracks that all but agree (a compressor's tail, or what lining them up between samples
  // leaves) differ by far less than a pixel: drawn as a hairline at full strength, that would
  // outline the whole wave in red and green and read as a change. A gained or lost part covers
  // of a pixel what it is tall, so a tenth of a pixel is a tenth as strong, and two pixels full.
  test("a difference thinner than a pixel is drawn that much fainter", () => {
    const none = { correlation: 0, related: false, offset: 0, inverted: false };
    const count = 100;
    const band = (low: number, high: number) =>
      Array.from({ length: count * 2 }, (_, k) => (k % 2 === 0 ? low : high));
    const lane = traceLanes(3, ViewLayout.stacked, false)[2] ?? {
      center: 0,
      halfHeight: 1,
    };
    // A level's height in device pixels, in the difference's lane.
    const pixels = (lane.halfHeight * height) / 2;
    const greenest = (tallPixels: number) => {
      const more = tallPixels / pixels;
      const drawing = draw(
        frameOf({
          mode: FrameMode.minMax,
          pointCount: count,
          viewStart: 0,
          viewEnd: 1,
          lanes: [band(-0.5, 0.5), band(-0.5, 0.5 + more), band(0, more)],
          comparison: {
            lane: CompareLane.difference,
            sumGain: Number.NaN,
            fixedGain: Number.NaN,
            matches: [none, none],
          },
        }),
        {
          laneColors: [0, 1, 2].map((each) => laneColor(each)),
          layout: ViewLayout.stacked,
        },
      );
      expect(drawing.error).toBe(0);
      // The gained colour is pure green here: how green the greenest pixel of a column is.
      let most = 0;
      for (let y = 0; y < height; y++) {
        const [r, g] = drawing.pixel(width / 2, y);
        most = Math.max(most, g - r);
      }
      return most;
    };
    expect(greenest(0.1)).toBeLessThan(0.2 * 255);
    expect(greenest(2)).toBeGreaterThan(0.9 * 255);
  });

  // Zoomed in to samples, a track's wave is marked with a dot at each sample. A difference's
  // filled parts are areas, not waves through samples: no dots along their edges. Here both
  // tracks sit at 0.5, so the lane is filled from zero up, and a dot would reach below zero.
  test("a difference's filled lane marks no samples when zoomed in to them", () => {
    const none = { correlation: 0, related: false, offset: 0, inverted: false };
    const samples = 10;
    const pointsPerSample = 8;
    const count = samples * pointsPerSample + 1;
    const flat = (level: number) => Array.from({ length: count }, () => level);
    const lineWidthPixels = 3;
    const drawing = draw(
      frameOf({
        mode: FrameMode.raw,
        pointCount: count,
        viewStart: 0,
        viewEnd: 1,
        visibleSamples: samples,
        pointsPerSample,
        lanes: [flat(0.5), flat(0.5), flat(0)],
        comparison: {
          lane: CompareLane.difference,
          sumGain: Number.NaN,
          fixedGain: Number.NaN,
          matches: [none, none],
        },
      }),
      {
        laneColors: [0, 1, 2].map((lane) => laneColor(lane)),
        layout: ViewLayout.stacked,
        lineWidthPixels,
      },
    );
    expect(drawing.error).toBe(0);
    const [mine, , difference] = traceLanes(3, ViewLayout.stacked, false);
    const row = (lane: typeof mine, value: number) =>
      Math.floor(
        (((lane?.center ?? 0) + (lane?.halfHeight ?? 1) * value + 1) / 2) *
          height,
      );
    // Further from a line than its own reach, and within a dot's (a line width).
    const beside = reachOf(lineWidthPixels) + 0.5;
    for (let sample = 1; sample < samples; sample++) {
      const x = Math.round(centreX(drawing, sample * pointsPerSample));
      // This track's own lane, a wave: dotted at the sample, and not between samples.
      const above = row(mine, 0.5) + Math.round(beside);
      expect(drawing.alpha(x, above), "a wave's sample").toBeGreaterThan(0.5);
      expect(
        drawing.alpha(x + Math.round(width / samples / 2), above),
        "a wave between samples",
      ).toBeLessThan(0.1);
      // The filled lane: nothing below the zero line it is filled from.
      expect(
        drawing.alpha(x, row(difference, 0) - Math.round(beside)),
        "the filled lane's sample",
      ).toBeLessThan(0.1);
    }
  });

  // Zoomed in, the shading lies under the columns that cancel as the zoom shows them: the first
  // half of the span cancels, and seen alone it is shaded from edge to edge. A column holds a
  // millisecond, so the half outlasts the window the shading judges over.
  test("Compare's shading follows the zoom", () => {
    const own = { correlation: 0, related: false, offset: 0, inverted: false };
    const alike = {
      correlation: 0.9,
      related: true,
      offset: 0,
      inverted: false,
    };
    const count = 100;
    const band = (half: (point: number) => number) =>
      Array.from({ length: count * 2 }, (_, k) => {
        const reach = half(Math.floor(k / 2));
        return k % 2 === 0 ? -reach : reach;
      });
    const frame = frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      visibleSamples: count * 48,
      viewStart: 0,
      viewEnd: 1,
      lanes: [
        band(() => 0.5),
        band(() => 0.4),
        // Not cancelling in the second half, and clear of the lane's top.
        band((point) => (point < count / 2 ? 0 : 0.6)),
      ],
      comparison: { sumGain: -3, fixedGain: 3, matches: [own, alike, alike] },
    });
    const options: DrawOptions = {
      laneColors: [0, 1, 2].map((lane) => laneColor(lane)),
      layout: ViewLayout.overlaid,
    };
    const shaded = over(transparent, [1, 0, 0, 0.16]);
    // Above every trace in the sum's lane, where only the shading shows.
    const y = laneRowOf(overlaidSum, 1) - 4;
    const whole = draw(frame, options);
    expectPixel(whole, width / 4, y, shaded, 3);
    expectPixel(whole, (3 * width) / 4, y, transparent, 3);
    const zoomed = draw(frame, { ...options, view: { start: 0, end: 0.5 } });
    expectPixel(zoomed, width / 4, y, shaded, 3);
    expectPixel(zoomed, (3 * width) / 4, y, shaded, 3);
  });

  // The lanes of the frame before, in every channel of every target, must not show through
  // fewer lanes, nor through a target the new frame does not use.
  test.each(counts)(
    "%i lanes after a frame of the most lanes draw as a renderer made for them",
    (count) => {
      const before = spread(maxLanes).map((level) => level * 0.5 + 0.03);
      const colors = before.map((_, lane) => laneColor(lane));
      const surface = freshSurface(width, height);
      drawOn(surface, flatLanes(before), { laneColors: colors });
      const levels = spread(count);
      const after = flatLanes(levels);
      const laneColors = colors.slice(0, count);
      expectSame(
        drawOn(surface, after, { laneColors }),
        draw(after, { laneColors }),
      );
    },
  );

  // Compare switched from the sum to the difference: the last lane held the sum's wave and now
  // holds the difference's filled parts, whose own wave is not drawn. Nothing of the sum is
  // left in it, whichever channel and target the last lane has.
  test.each(counts.filter((count) => count >= 3))(
    "a difference after a sum of %i lanes draws as a renderer made for it",
    (count) => {
      const points = 100;
      const band = (half: number) =>
        Array.from({ length: points * 2 }, (_, k) =>
          k % 2 === 0 ? -half : half,
        );
      const none = {
        correlation: 0,
        related: false,
        offset: 0,
        inverted: false,
      };
      const tracks = Array.from({ length: count - 1 }, (_, lane) =>
        band(0.2 + 0.02 * lane),
      );
      const compared = (lane: CompareLane, last: number[]) =>
        frameOf({
          mode: FrameMode.minMax,
          pointCount: points,
          viewStart: 0,
          viewEnd: 1,
          lanes: [...tracks, last],
          comparison: {
            lane,
            sumGain: Number.NaN,
            fixedGain: Number.NaN,
            matches: tracks.map(() => none),
          },
        });
      const options: DrawOptions = {
        laneColors: Array.from({ length: count }, (_, lane) => laneColor(lane)),
        layout: ViewLayout.stacked,
      };
      const surface = freshSurface(width, height);
      // The sum reaches far beyond anything the difference's lane then holds.
      drawOn(surface, compared(CompareLane.sum, band(0.9)), options);
      const difference = compared(CompareLane.difference, band(0.1));
      expectSame(
        drawOn(surface, difference, options),
        draw(difference, options),
      );
    },
  );
});

describe("the coverage targets follow the canvas size", () => {
  // Every lane a diagonal across the whole screen, so every target holds some of the picture.
  const count = 60;
  const frame = frameOf({
    mode: FrameMode.minMax,
    pointCount: count,
    viewStart: 0,
    viewEnd: 1,
    lanes: Array.from({ length: maxLanes }, (_, lane) =>
      Array.from({ length: count }, (_, point) => {
        const value = -0.9 + (1.8 * point) / (count - 1) + lane * 0.01;
        return [value, value];
      }).flat(),
    ),
  });
  const laneColors = Array.from({ length: maxLanes }, (_, lane) =>
    laneColor(lane),
  );
  test("grown, then hidden to no size and shown again, it draws as a renderer made at that size", () => {
    const surface = freshSurface(300, 150);
    drawOn(surface, frame, { laneColors });
    surface.canvas.width = 450;
    surface.canvas.height = 225;
    expectSame(
      drawOn(surface, frame, { laneColors }),
      draw(frame, { width: 450, height: 225, laneColors }),
    );
    surface.canvas.width = 0;
    surface.canvas.height = 0;
    expect(drawOn(surface, frame, { laneColors }).error).toBe(0);
    surface.canvas.width = 300;
    surface.canvas.height = 150;
    expectSame(
      drawOn(surface, frame, { laneColors }),
      draw(frame, { width: 300, height: 150, laneColors }),
    );
  });

  // A window made only taller, or only wider: the targets follow either.
  test.each([
    { name: "taller", width: 300, height: 240 },
    { name: "wider", width: 420, height: 150 },
  ])("made only $name, it draws as a renderer made at that size", (size) => {
    const surface = freshSurface(300, 150);
    drawOn(surface, frame, { laneColors });
    surface.canvas.width = size.width;
    surface.canvas.height = size.height;
    expectSame(
      drawOn(surface, frame, { laneColors }),
      draw(frame, { ...size, laneColors }),
    );
  });

  // A renderer made afresh, as after the graphics context comes back, draws its first frame on
  // the screen, not into its coverage targets: a frame with no points but a playhead.
  test("a new renderer's first frame reaches the screen", () => {
    const surface = freshSurface(300, 150);
    const empty = frameOf({
      mode: FrameMode.minMax,
      pointCount: 0,
      synced: true,
      cursor: 0.5,
    });
    const drawing = drawOn(surface, empty);
    expect(drawing.alpha(150, 75)).toBeGreaterThan(0.5);
  });
});

// A window holds the coverage targets its traces have needed, not all four: Single's views and up
// to four lanes fit the first, and another is made only when a frame has more traces than the
// targets made so far hold.
describe("the coverage targets are made as the traces need them", () => {
  const size = { width: 120, height: 60 };
  const count = 30;
  // Each trace a ramp across the screen at a height of its own, so every target a frame uses
  // holds some of its picture.
  const ramp = (trace: number) =>
    Array.from({ length: count }, (_, point) => {
      const value = -0.9 + (1.6 * point) / (count - 1) + trace * 0.012;
      return [value, value];
    }).flat();
  const lanesFrame = (lanes: number) =>
    frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      viewStart: 0,
      viewEnd: 1,
      lanes: Array.from({ length: lanes }, (_, lane) => ramp(lane)),
    });
  // Single with every view shown.
  const viewsFrame = frameOf({
    mode: FrameMode.minMax,
    pointCount: count,
    viewStart: 0,
    viewEnd: 1,
    views: new Map(
      Object.values(ChannelView).map((view, index) => [view, ramp(index)]),
    ),
  });
  const laneColors = Array.from({ length: maxLanes }, (_, lane) =>
    laneColor(lane),
  );
  // The lane counts either side of each step in the targets needed: the first and the last trace
  // of each target.
  const counts = Array.from(
    { length: maxLanes },
    (_, index) => index + 1,
  ).filter(
    (lanes) =>
      lanes === 1 ||
      lanes === maxLanes ||
      coverageTargets(lanes) !== coverageTargets(lanes - 1) ||
      coverageTargets(lanes) !== coverageTargets(lanes + 1),
  );
  interface First {
    readonly name: string;
    readonly frame: Frame;
    readonly traces: number;
  }
  const firsts: First[] = [
    {
      name: "Single's views",
      frame: viewsFrame,
      traces: Object.values(ChannelView).length,
    },
    ...counts.map((lanes) => ({
      name: `${String(lanes)} lanes`,
      frame: lanesFrame(lanes),
      traces: lanes,
    })),
  ];
  const pairs = counts.flatMap((then) =>
    firsts.map((first) => ({ first, then, name: first.name })),
  );

  // The graphics refusing the memory for a coverage target from now on, until restored: by the
  // test, or after one that failed while refusing.
  afterEach(() => {
    vi.restoreAllMocks();
  });
  const refuseMemory = () =>
    vi
      .spyOn(WebGL2RenderingContext.prototype, "checkFramebufferStatus")
      .mockReturnValue(
        WebGL2RenderingContext.FRAMEBUFFER_INCOMPLETE_ATTACHMENT,
      );
  // The first pixel that differs, if any.
  function difference(
    drawing: Drawing,
    reference: Drawing,
  ): string | undefined {
    for (let y = 0; y < drawing.height; y++) {
      for (let x = 0; x < drawing.width; x++) {
        const [here, there] = [drawing.pixel(x, y), reference.pixel(x, y)];
        if (here.some((channel, index) => channel !== there[index])) {
          return `${String(x)}, ${String(y)}: ${here.join()} for ${there.join()}`;
        }
      }
    }
    return undefined;
  }
  // One renderer for every case, of a size no other test draws at. Before each sequence its
  // window is resized and back with one lane drawn in between, which leaves it the first target
  // alone, as a window just opened has.
  const other = { width: size.width + 10, height: size.height + 10 };
  function reopened(): Surface {
    const kept = sharedSurface(size.width, size.height);
    Object.assign(kept.canvas, other);
    drawOn(kept, lanesFrame(1), { laneColors });
    Object.assign(kept.canvas, size);
    return kept;
  }
  // What the renderer draws of a frame as the first it shows at its size.
  const pictures = new Map<number, Drawing>();
  function shownFirst(lanes: number): Drawing {
    let picture = pictures.get(lanes);
    if (picture === undefined) {
      picture = drawOn(reopened(), lanesFrame(lanes), { laneColors });
      pictures.set(lanes, picture);
    }
    return picture;
  }

  test.each(pairs)(
    "after $name, $then lanes ask for memory only for targets not yet made, and draw as when shown first",
    ({ first, then }) => {
      const expected = shownFirst(then);
      const kept = reopened();
      const next = lanesFrame(then);
      drawOn(kept, first.frame, { laneColors });
      const refused = refuseMemory();
      const drawNext = () => drawOn(kept, next, { laneColors });
      if (coverageTargets(then) > coverageTargets(first.traces)) {
        expect(drawNext).toThrow(TraceMemoryError);
      } else {
        expect(drawNext).not.toThrow();
      }
      refused.mockRestore();
      const drawing = drawNext();
      expect(drawing.error).toBe(0);
      expect(difference(drawing, expected)).toBeUndefined();
    },
  );

  // A window resized keeps only the targets the frame it then shows needs.
  test("after every lane at one size and one lane at another, every lane asks for memory again, and draws as on a new renderer", () => {
    const kept = freshSurface(size.width, size.height);
    const every = lanesFrame(maxLanes);
    drawOn(kept, every, { laneColors });
    Object.assign(kept.canvas, other);
    drawOn(kept, lanesFrame(1), { laneColors });
    const refused = refuseMemory();
    expect(() => drawOn(kept, every, { laneColors })).toThrow(TraceMemoryError);
    refused.mockRestore();
    const drawing = drawOn(kept, every, { laneColors });
    expect(drawing.error).toBe(0);
    expect(
      difference(
        drawing,
        drawOn(freshSurface(other.width, other.height), every, { laneColors }),
      ),
    ).toBeUndefined();
  });
});

// The trace's shape (each point's vertical line from min to max, and between two present points
// the lines joining their maxes and their mins and the band between them) worked out here from
// the frame's own values, and every pixel's coverage held to it: a part's quad that stops short
// of its reach, a band past its points or short of them, or a line left out beside a missing
// point shows as pixels that differ.
describe("every pixel's coverage follows its distance to the trace", () => {
  interface Point {
    readonly x: number;
    readonly lo: number;
    readonly hi: number;
  }
  function points(drawing: Drawing): (Point | undefined)[] {
    const values = drawing.frame.views.values().next().value;
    const minMax = drawing.frame.mode === FrameMode.minMax;
    return Array.from({ length: drawing.frame.pointCount }, (_, i) => {
      const lo = values?.[minMax ? 2 * i : i] ?? Number.NaN;
      const hi = values?.[minMax ? 2 * i + 1 : i] ?? Number.NaN;
      return Number.isFinite(lo) && Number.isFinite(hi)
        ? {
            x: centreX(drawing, i),
            lo: ((lo + 1) / 2) * drawing.height,
            hi: ((hi + 1) / 2) * drawing.height,
          }
        : undefined;
    });
  }
  function toSegment(
    px: number,
    py: number,
    ax: number,
    ay: number,
    bx: number,
    by: number,
  ): number {
    const dx = bx - ax;
    const dy = by - ay;
    const dd = dx * dx + dy * dy;
    const t =
      dd > 0
        ? Math.min(1, Math.max(0, ((px - ax) * dx + (py - ay) * dy) / dd))
        : 0;
    return Math.hypot(px - ax - t * dx, py - ay - t * dy);
  }
  function expectedCoverage(
    shape: readonly (Point | undefined)[],
    px: number,
    py: number,
    lineHalf: number,
  ): number {
    // Only points whose lines come within reach of the pixel: beyond it, coverage is 0.
    const reach = lineHalf + 1;
    let d = Infinity;
    shape.forEach((here, i) => {
      if (
        here === undefined ||
        here.x - px > reach ||
        (shape[i + 1]?.x ?? here.x) - px < -reach
      ) {
        return;
      }
      d = Math.min(d, toSegment(px, py, here.x, here.lo, here.x, here.hi));
      const next = shape[i + 1];
      if (next === undefined) {
        return;
      }
      d = Math.min(
        d,
        toSegment(px, py, here.x, here.hi, next.x, next.hi),
        toSegment(px, py, here.x, here.lo, next.x, next.lo),
      );
      const f = (px - here.x) / (next.x - here.x);
      if (
        f >= 0 &&
        f <= 1 &&
        py >= here.lo + (next.lo - here.lo) * f &&
        py <= here.hi + (next.hi - here.hi) * f
      ) {
        d = 0;
      }
    });
    return Math.min(1, Math.max(0, lineHalf + 0.5 - d));
  }
  function expectFollows(drawing: Drawing, lineWidth: number): void {
    expect(drawing.error).toBe(0);
    const shape = points(drawing);
    let worst = { off: 0, at: "" };
    for (let y = 0; y < drawing.height; y++) {
      for (let x = 0; x < drawing.width; x++) {
        const off = Math.abs(
          drawing.alpha(x, y) -
            expectedCoverage(shape, x + 0.5, y + 0.5, lineWidth / 2),
        );
        if (off > worst.off) {
          worst = { off, at: `${String(x)}, ${String(y)}` };
        }
      }
    }
    expect(worst.off, worst.at).toBeLessThanOrEqual(2 * byte);
  }

  // Values within the scale, so every line is drawn whole.
  const shapes: {
    readonly name: string;
    readonly value: (point: number) => readonly [number, number];
  }[] = [
    {
      name: "a zigzag",
      value: (i) => (i % 2 === 0 ? [-0.6, -0.5] : [0.5, 0.6]),
    },
    {
      name: "a steep ramp",
      value: (i) => [-0.8 + 0.37 * (i % 5), -0.75 + 0.37 * (i % 5)],
    },
    {
      name: "a band whose span alternates",
      value: (i) => (i % 2 === 0 ? [-0.1, 0.1] : [-0.5, 0.5]),
    },
    {
      name: "a lone point, and points beside a missing one either side",
      value: (i) =>
        i % 4 === 1
          ? [Number.NaN, Number.NaN]
          : [0.1 * (i % 3) - 0.2, 0.1 * (i % 3)],
    },
  ];
  const modes = [FrameMode.raw, FrameMode.minMax];
  const cases = modes.flatMap((mode) =>
    shapes.flatMap((shape) =>
      spacings.flatMap((spacing) =>
        lineWidths.map((lineWidth) => ({ mode, ...shape, spacing, lineWidth })),
      ),
    ),
  );
  test.each(cases)(
    "$name, mode $mode, $spacing px apart, line $lineWidth px",
    ({ mode, value, spacing, lineWidth }) => {
      const count = Math.min(200, Math.floor((width - 40) / spacing));
      const frame = spaced(mode, count, spacing, (point) => {
        const [lo, hi] = value(point);
        return mode === FrameMode.minMax ? [lo, hi] : (lo + hi) / 2;
      });
      expectFollows(draw(frame, { lineWidthPixels: lineWidth }), lineWidth);
    },
  );

  // Raw points zoomed in far apart: a band reaches its points and no further, a run's last point
  // ends in a round cap.
  test.each(
    modes.flatMap((mode) => [300, 1000].map((spacing) => ({ mode, spacing }))),
  )(
    "mode $mode, $spacing px apart, beside a missing point",
    ({ mode, spacing }) => {
      const wide = 2200;
      const frame = spaced(
        mode,
        2,
        spacing,
        (point) => (point === 0 ? [-0.3, 0.2] : [0.1, 0.4]),
        wide,
      );
      expectFollows(
        draw(frame, { width: wide, height: 100, lineWidthPixels: 1.5 }),
        1.5,
      );
    },
  );
});

// Each trace is kept within its lane, widened by what a value at the lane's edge draws past it:
// with the vertical scale raised to read a quiet track, a loud one's band would otherwise paint
// solid over the lanes beside it (Stack, and Overlay's two lanes with Compare, FR-15.1). The cut
// is a pixel's overlap with the lane widened by its line's half width and a pixel, so a wave at
// the edge keeps its whole line and nothing reaches past half a pixel beyond that.
describe("a trace stays within its lane", () => {
  const none = { correlation: 0, related: false, offset: 0, inverted: false };
  const lineWidthPixels = 3;
  // A trace's half width: its line's, or a filled trace's edge (filledAreaLineHalf).
  const halfOf = (shape: TraceShape) =>
    shape === TraceShape.filled ? filledAreaLineHalf : lineWidthPixels / 2;
  const shapes = [
    { shape: TraceShape.line, shapeName: "line" },
    { shape: TraceShape.filled, shapeName: "filled" },
  ];
  // Lane edges on whole pixels and between them (203 px into three lanes).
  const heights = [200, 203];
  const red: Rgba = [1, 0, 0, 1];
  const quiet: Rgba[] = [
    [0, 1, 0, 1],
    [0, 0, 1, 1],
  ];
  const layouts = [
    { name: "stacked", layout: ViewLayout.stacked, compared: false },
    {
      name: "overlaid with Compare",
      layout: ViewLayout.overlaid,
      compared: true,
    },
  ];
  const cases = shapes.flatMap((shape) =>
    layouts.flatMap((layout) =>
      [FrameMode.raw, FrameMode.minMax].flatMap((mode) =>
        heights.flatMap((h) =>
          [0, 2].map((loud) => ({
            ...shape,
            ...layout,
            mode,
            modeName: mode === FrameMode.raw ? "raw" : "min/max",
            h,
            loud,
          })),
        ),
      ),
    ),
  );
  // Three lanes (with Compare: two tracks and the sum), the one at `loud` a full-scale sine 20 dB
  // over the scale, the others silent; a loud track's sum is as loud, in its own lane and colour
  // (a silent sum of a loud track would be shaded as cancelling, in the shading's red).
  function frameFor(mode: FrameMode, loud: number, compared: boolean): Frame {
    const count = 400;
    const wave = (point: number) => Math.sin(point / 7);
    const sounds = (lane: number) =>
      lane === loud || (compared && lane === 2 && loud !== 2);
    return frameOf({
      mode,
      pointCount: count,
      viewStart: 0,
      viewEnd: 1,
      lanes: [0, 1, 2].map((lane) =>
        Array.from(
          { length: mode === FrameMode.minMax ? count * 2 : count },
          (_, k) =>
            !sounds(lane)
              ? 0
              : mode === FrameMode.minMax
                ? (k % 2 === 0 ? -1 : 1) * Math.abs(wave(Math.floor(k / 2)))
                : wave(k),
        ),
      ),
      ...(compared
        ? {
            comparison: {
              lane: CompareLane.sum,
              sumGain: 1,
              fixedGain: Number.NaN,
              matches: [none, none],
            },
          }
        : {}),
    });
  }

  test.each(cases)(
    "$shapeName, $name, $modeName, lane $loud past its lane, $h px: nothing beyond its margin",
    ({ shape, layout, compared, mode, h, loud }) => {
      // The lane's edge widened by the trace's half width and a pixel (trace-renderer.ts).
      const margin = halfOf(shape) + 1;
      const drawing = draw(frameFor(mode, loud, compared), {
        height: h,
        layout,
        traceShape: shape,
        lineWidthPixels,
        verticalScaleDb: -20,
        laneColors: [0, 1, 2].map((lane) =>
          lane === loud ? red : (quiet[lane % 2] ?? red),
        ),
      });
      expect(drawing.error).toBe(0);
      const lane = traceLanes(3, layout, compared)[loud] ?? {
        center: 0,
        halfHeight: 1,
      };
      const bottom = ((lane.center - lane.halfHeight + 1) / 2) * h;
      const top = ((lane.center + lane.halfHeight + 1) / 2) * h;
      // Only the loud trace is red: where its band spills, red shows.
      let beyond = 0;
      for (let y = 0; y < h; y++) {
        const centre = y + 0.5;
        if (centre > bottom - margin - 0.5 && centre < top + margin + 0.5) {
          continue;
        }
        beyond++;
        for (let x = 0; x < width; x += 3) {
          expect(
            drawing.pixel(x, y)[0],
            `${String(x)}, ${String(y)} (lane ${String(bottom)}…${String(top)})`,
          ).toBe(0);
        }
      }
      // The lane is not the whole screen: there are rows past it to check.
      expect(beyond).toBeGreaterThan(h / 4);
    },
  );

  // A full-scale value lies on the lane's edge: its line, and at a deep zoom its sample's dot, are
  // drawn whole, each pixel past the edge covered as by the same line on a lane of its own.
  test.each(
    [FrameMode.minMax, FrameMode.raw]
      .flatMap((mode) =>
        heights.map((h) => ({
          mode,
          modeName:
            mode === FrameMode.raw ? "raw, its samples dotted" : "min/max",
          h,
        })),
      )
      .flatMap((each) => shapes.map((shape) => ({ ...each, ...shape }))),
  )(
    "$shapeName, $modeName, $h px: a wave on the lane's edge keeps its whole line",
    ({ shape, mode, h }) => {
      const samples = 8;
      const pointsPerSample = 16;
      const count =
        mode === FrameMode.raw ? samples * pointsPerSample + 1 : 100;
      const level = (lane: number) => (lane === 1 ? 1 : 0);
      const frame = frameOf({
        mode,
        pointCount: count,
        viewStart: 0,
        viewEnd: 1,
        ...(mode === FrameMode.raw
          ? { visibleSamples: samples, pointsPerSample }
          : {}),
        lanes: [0, 1, 2].map((lane) =>
          Array.from(
            { length: mode === FrameMode.minMax ? count * 2 : count },
            () => level(lane),
          ),
        ),
      });
      const drawing = draw(frame, {
        height: h,
        layout: ViewLayout.stacked,
        traceShape: shape,
        lineWidthPixels,
        laneColors: [quiet[0] ?? red, red, quiet[1] ?? red],
      });
      expect(drawing.error).toBe(0);
      const lane = traceLanes(3, ViewLayout.stacked, false)[1] ?? {
        center: 0,
        halfHeight: 1,
      };
      const edge = ((lane.center + lane.halfHeight + 1) / 2) * h;
      const half = halfOf(shape);
      // Coverage of a line at `edge` at a pixel centre `d` past it; a filled trace covers all of
      // its lane below.
      const covered = (d: number) =>
        shape === TraceShape.filled && d < 0
          ? 1
          : Math.min(Math.max(half + 0.5 - Math.abs(d), 0), 1);
      const columns =
        mode === FrameMode.raw
          ? Array.from({ length: samples - 1 }, (_, sample) => ({
              x: Math.floor(centreX(drawing, (sample + 1) * pointsPerSample)),
            }))
          : [{ x: Math.floor(width / 2) }];
      for (const { x } of columns) {
        // At a dot the sample is at x's centre only to within half a pixel: take the line between
        // samples for the exact profile, and at the sample that the dot reaches past the line.
        const between =
          mode === FrameMode.raw ? x + Math.floor(width / samples / 2) : x;
        for (let y = Math.floor(edge); y < Math.ceil(edge + half + 1); y++) {
          const d = y + 0.5 - edge;
          expect(
            Math.abs(drawing.pixel(between, y)[0] - covered(d) * 255),
            `${String(between)}, ${String(y)}, ${String(d)} past the edge`,
          ).toBeLessThanOrEqual(3);
        }
        if (mode === FrameMode.raw) {
          // The dot (a line width across) reaches a full pixel past the line's own reach.
          const y = Math.floor(edge + half + 1);
          expect(
            drawing.pixel(x, y)[0],
            `the dot at ${String(x)}`,
          ).toBeGreaterThan(covered(y + 0.5 - edge) * 255 + 64);
        }
      }
    },
  );

  test("a difference's parts stay in their lane", () => {
    const count = 200;
    const band = (scale: number) =>
      Array.from(
        { length: count * 2 },
        (_, k) =>
          (k % 2 === 0 ? -1 : 1) *
          scale *
          Math.abs(Math.sin(Math.floor(k / 2) / 9)),
      );
    const frame = frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      viewStart: 0,
      viewEnd: 1,
      lanes: [band(1), band(0.1), band(0.9)],
      comparison: {
        lane: CompareLane.difference,
        sumGain: Number.NaN,
        fixedGain: Number.NaN,
        matches: [none, none],
      },
    });
    // The tracks in green and blue, so red is only the difference's lost part.
    const drawing = draw(frame, {
      layout: ViewLayout.stacked,
      lineWidthPixels,
      verticalScaleDb: -20,
      laneColors: [quiet[0] ?? red, quiet[1] ?? red, red],
    });
    expect(drawing.error).toBe(0);
    const lane = traceLanes(3, ViewLayout.stacked, true)[2] ?? {
      center: 0,
      halfHeight: 1,
    };
    const top = ((lane.center + lane.halfHeight + 1) / 2) * height;
    // The areas' soft edge, filledAreaLineHalf, and a pixel.
    const areaMargin = 0.5 + 1;
    for (let y = Math.ceil(top + areaMargin + 0.5); y < height; y++) {
      for (let x = 0; x < width; x += 3) {
        expect(drawing.pixel(x, y)[0], `${String(x)}, ${String(y)}`).toBe(0);
      }
    }
  });
});

// In Overlay every trace is drawn translucent, as a whole, so where two overlap the one behind
// shows through; a lone overlaid trace too, and Compare's sum in its own lane below the tracks
// (the layout is Overlay). In Stack nothing lies behind a trace but the screen: it is opaque.
describe("overlaid traces sharing a lane are translucent, others opaque", () => {
  const red: Rgba = [1, 0, 0, 1];
  const green: Rgba = [0, 1, 0, 1];
  const atAlpha = (color: Rgba, alpha: number): Rgba => [
    color[0],
    color[1],
    color[2],
    color[3] * alpha,
  ];
  const layouts = (Object.keys(ViewLayout) as (keyof typeof ViewLayout)[]).map(
    (name) => ({
      name,
      layout: ViewLayout[name],
    }),
  );

  // Nothing lies behind a trace alone in its lane, overlaid or stacked.
  test.each(layouts)("$name: one trace's line is opaque", ({ layout }) => {
    const drawing = draw(flatLanes([0.2]), { laneColors: [red], layout });
    expect(drawing.error).toBe(0);
    expectPixel(drawing, width / 2, rowOf(0.2), over(transparent, red), 3);
  });

  test("overlaid, two traces on one line: the earlier shows through the later", () => {
    const drawing = draw(flatLanes([0.2, 0.2]), {
      laneColors: [red, green],
      layout: ViewLayout.overlaid,
    });
    expect(drawing.error).toBe(0);
    expectPixel(
      drawing,
      width / 2,
      rowOf(0.2),
      over(
        over(transparent, atAlpha(red, overlaidTraceAlpha)),
        atAlpha(green, overlaidTraceAlpha),
      ),
      3,
    );
  });

  test("overlaid with Compare, the sum alone in its own lane is opaque, the tracks above translucent", () => {
    const none = { correlation: 0, related: false, offset: 0, inverted: false };
    const count = 100;
    const flat = (level: number) =>
      Array.from({ length: count * 2 }, () => level);
    const drawing = draw(
      frameOf({
        mode: FrameMode.minMax,
        pointCount: count,
        viewStart: 0,
        viewEnd: 1,
        lanes: [flat(0.3), flat(-0.3), flat(0.5)],
        comparison: {
          lane: CompareLane.sum,
          sumGain: 1,
          fixedGain: Number.NaN,
          matches: [none, none],
        },
      }),
      {
        laneColors: [green, green, red],
        layout: ViewLayout.overlaid,
      },
    );
    expect(drawing.error).toBe(0);
    const [track, , sum] = traceLanes(3, ViewLayout.overlaid, true);
    expectPixel(
      drawing,
      width / 2,
      laneRowOf(sum, 0.5),
      over(transparent, red),
      3,
    );
    expectPixel(
      drawing,
      width / 2,
      laneRowOf(track, 0.3),
      over(transparent, atAlpha(green, overlaidTraceAlpha)),
      3,
    );
  });
});

// Filled: each trace is the area between its wave and the zero line, with an edge as soft as the
// difference lane's (filledAreaLineHalf) and no line along it.
describe("a filled trace", () => {
  const filled: DrawOptions = { traceShape: TraceShape.filled };
  const red: Rgba = [1, 0, 0, 1];
  const yPixel = (value: number, h = height) => ((value + 1) / 2) * h;
  // A flat trace across the screen: min/max bands from `low` to `high`, or raw points at `low`.
  const flatFrame = (mode: FrameMode, low: number, high: number): Frame =>
    traceFrame(
      mode,
      mode === FrameMode.minMax
        ? Array.from({ length: 200 }, (_, k) => (k % 2 === 0 ? low : high))
        : Array.from({ length: 100 }, () => low),
      { viewStart: 0, viewEnd: 1 },
    );
  const sides = [
    { mode: FrameMode.minMax, name: "min/max above zero", low: 0.3, high: 0.6 },
    {
      mode: FrameMode.minMax,
      name: "min/max below zero",
      low: -0.6,
      high: -0.3,
    },
    {
      mode: FrameMode.minMax,
      name: "min/max across zero",
      low: -0.4,
      high: 0.5,
    },
    { mode: FrameMode.raw, name: "raw above zero", low: 0.5, high: 0.5 },
    { mode: FrameMode.raw, name: "raw below zero", low: -0.5, high: -0.5 },
  ];

  test.each(sides)(
    "$name: fills between the wave and zero, and nothing beyond either",
    ({ mode, low, high }) => {
      const drawing = draw(flatFrame(mode, low, high), filled);
      expect(drawing.error).toBe(0);
      const x = width / 2;
      const far = Math.abs(high) > Math.abs(low) ? high : low;
      // Halfway between zero and the wave's far side, and between zero and its near side.
      expect(drawing.alpha(x, Math.floor(yPixel(far / 2)))).toBeGreaterThan(
        0.99,
      );
      const near = Math.sign(far) * Math.min(Math.abs(low), Math.abs(high));
      if (Math.sign(low) === Math.sign(high)) {
        expect(drawing.alpha(x, Math.floor(yPixel(near / 2)))).toBeGreaterThan(
          0.99,
        );
      }
      // Two pixels past the wave, and past zero on the far side (when the wave does not cross).
      const outward = Math.sign(far);
      expect(drawing.alpha(x, Math.floor(yPixel(far) + outward * 2.5))).toBe(0);
      if (Math.sign(low) === Math.sign(high)) {
        expect(drawing.alpha(x, Math.floor(yPixel(0) - outward * 2.5))).toBe(0);
      }
    },
  );

  // Clamped to zero at each pixel, not at each point: points at +0.8 and −0.8 clamped first would
  // fill a diamond from −0.4 to 0.4 about the crossing, where the wave is 0.
  test("a raw wave crossing zero between two samples fills only up to the wave", () => {
    const spacing = 40;
    const frame = spaced(FrameMode.raw, 9, spacing, (point) =>
      point % 2 === 0 ? 0.8 : -0.8,
    );
    const drawing = draw(frame, filled);
    expect(drawing.error).toBe(0);
    const zero = yPixel(0);
    for (let point = 1; point < 7; point++) {
      const crossing = Math.round(
        (centreX(drawing, point) + centreX(drawing, point + 1)) / 2,
      );
      for (let y = 0; y < height; y++) {
        if (Math.abs(y + 0.5 - zero) > 8) {
          expect(
            drawing.alpha(crossing, y),
            `${String(crossing)}, ${String(y)}`,
          ).toBe(0);
        }
      }
      // Halfway from the sample to the crossing, between the wave and zero, it is filled.
      const quarter = Math.round(
        (3 * centreX(drawing, point) + centreX(drawing, point + 1)) / 4,
      );
      const wave = point % 2 === 0 ? 0.4 : -0.4;
      expect(
        drawing.alpha(quarter, Math.floor(yPixel(wave / 2))),
      ).toBeGreaterThan(0.99);
    }
  });

  test("its edges are soft: many coverage levels across a sloped edge, and none hard at zero", () => {
    const frame = spaced(FrameMode.raw, 90, 4, (_, x) =>
      valueAt(height * 0.75 + 0.3 * (x - width / 2)),
    );
    const drawing = draw(frame, filled);
    const levels = new Set<number>();
    for (let x = 0; x < width; x++) {
      for (let y = Math.ceil(yPixel(0) + 2); y < height; y++) {
        const a = drawing.pixel(x, y)[3];
        if (a > 0 && a < 255) {
          levels.add(a);
        }
      }
    }
    expect(levels.size).toBeGreaterThanOrEqual(8);
    // Zero lies on a pixel boundary here: the pixel just outside it is half covered.
    const band = draw(flatFrame(FrameMode.minMax, 0.3, 0.6), filled);
    const outside = band.alpha(width / 2, Math.floor(yPixel(0)) - 1);
    expect(outside).toBeGreaterThan(0.2);
    expect(outside).toBeLessThan(0.8);
  });

  test("a silent trace draws a line along zero as thin as the filled edge", () => {
    const drawing = draw(flatFrame(FrameMode.minMax, 0, 0), filled);
    const thickness = columnCoverage(drawing, width / 2);
    expect(thickness).toBeGreaterThan(2 * filledAreaLineHalf - 0.2);
    expect(thickness).toBeLessThan(2 * filledAreaLineHalf + 0.2);
  });

  test("beside a gap the area ends in an edge from zero to the wave, and the gap stays empty", () => {
    const count = 100;
    const frame = spaced(FrameMode.raw, count, 4, (point) =>
      point >= 40 && point < 60 ? Number.NaN : 0.5,
    );
    const drawing = draw(frame, filled);
    expect(drawing.error).toBe(0);
    // The edge is as soft as the area's, centred on the point: the column on it is half covered
    // from zero up to the wave (a line would cover it only near the wave), the one inside whole.
    const last = Math.floor(centreX(drawing, 39));
    const first = Math.floor(centreX(drawing, 60));
    for (const [x, inside] of [
      [last, last - 1],
      [first, first + 1],
    ] as const) {
      for (const value of [0.1, 0.25, 0.4]) {
        const y = Math.floor(yPixel(value));
        expect(
          drawing.alpha(x, y),
          `on the edge at ${String(value)}`,
        ).toBeGreaterThan(0.4);
        expect(
          drawing.alpha(inside, y),
          `inside at ${String(value)}`,
        ).toBeGreaterThan(0.99);
      }
    }
    const middle = Math.floor(centreX(drawing, 50));
    for (let y = 0; y < height; y++) {
      expect(drawing.alpha(middle, y)).toBe(0);
    }
  });

  // Zoomed in to the samples, each is marked with a dot on the area's edge (FR-1.3's dots).
  test("zoomed in, the area is filled and a dot marks each sample on its edge", () => {
    const samples = 10;
    const pointsPerSample = 8;
    const count = samples * pointsPerSample + 1;
    const lineWidthPixels = 3;
    const drawing = draw(
      traceFrame(
        FrameMode.raw,
        Array.from({ length: count }, () => 0.5),
        { viewStart: 0, viewEnd: 1, visibleSamples: samples, pointsPerSample },
      ),
      { ...filled, lineWidthPixels },
    );
    expect(drawing.error).toBe(0);
    // Past the edge's own reach, within a dot's (a line width).
    const above = Math.floor(yPixel(0.5) + filledAreaLineHalf + 1.5);
    for (let sample = 1; sample < samples; sample++) {
      const x = Math.round(centreX(drawing, sample * pointsPerSample));
      const between = x + Math.round(width / samples / 2);
      expect(drawing.alpha(x, Math.floor(yPixel(0.25)))).toBeGreaterThan(0.99);
      expect(drawing.alpha(between, Math.floor(yPixel(0.25)))).toBeGreaterThan(
        0.99,
      );
      expect(drawing.alpha(x, above), "at the sample").toBeGreaterThan(0.5);
      expect(drawing.alpha(between, above), "between samples").toBeLessThan(
        0.1,
      );
    }
  });

  test.each(
    (Object.keys(ViewLayout) as (keyof typeof ViewLayout)[]).map((name) => ({
      name,
      layout: ViewLayout[name],
      alpha: ViewLayout[name] === ViewLayout.overlaid ? overlaidTraceAlpha : 1,
    })),
  )(
    "$name: of two filled traces, one each side of the zero line, each is translucent overlaid and opaque stacked",
    ({ layout, alpha }) => {
      const drawing = draw(flatLanes([0.4, -0.4]), {
        ...filled,
        laneColors: [red, red],
        layout,
      });
      const lanes = traceLanes(2, layout, false);
      expectPixel(
        drawing,
        width / 2,
        laneRowOf(lanes[0], 0.2),
        over(transparent, [red[0], red[1], red[2], red[3] * alpha]),
        3,
      );
    },
  );

  test("overlaid, two filled traces: the earlier shows through the later", () => {
    const green: Rgba = [0, 1, 0, 1];
    const drawing = draw(flatLanes([0.4, 0.6]), {
      ...filled,
      laneColors: [red, green],
      layout: ViewLayout.overlaid,
    });
    expectPixel(
      drawing,
      width / 2,
      rowOf(0.2),
      over(over(transparent, overlaid(red)), overlaid(green)),
      3,
    );
    // Above the first, the second alone.
    expectPixel(
      drawing,
      width / 2,
      rowOf(0.5),
      over(transparent, overlaid(green)),
      3,
    );
  });

  // Columns a fraction of a pixel apart, their bands overlapping: still one layer. A second
  // view, below the zero line, shares the lane, so the first is translucent.
  test("overlaid, a filled trace's own overlapping pieces are no denser", () => {
    const band = (point: number) =>
      [
        0.5 + 0.2 * Math.sin(point / 13),
        0.6 + 0.2 * Math.sin(point / 13),
      ] as const;
    const points = Array.from({ length: 600 }, (_, point) => band(point));
    const frame = spaced(FrameMode.minMax, 600, 0.5, band, width, {
      views: new Map([
        [ChannelView.left, points.flat()],
        [ChannelView.right, points.flatMap(([low, high]) => [-high, -low])],
      ]),
    });
    const drawing = draw(frame, {
      ...filled,
      layout: ViewLayout.overlaid,
      laneColors: [red, red],
    });
    for (const x of interior(drawing, 4)) {
      for (let y = Math.ceil(yPixel(0) + 2); y < yPixel(0.25); y++) {
        expect(
          Math.abs(drawing.alpha(x, y) - overlaidTraceAlpha),
          `${String(x)}, ${String(y)}`,
        ).toBeLessThanOrEqual(1.5 / 255);
      }
    }
  });

  test.each(Object.keys(ViewLayout) as (keyof typeof ViewLayout)[])(
    "%s: the difference's lane is drawn the same as with lines",
    (name) => {
      const none = {
        correlation: 0,
        related: false,
        offset: 0,
        inverted: false,
      };
      const count = 100;
      const band = (low: number, high: number) =>
        Array.from({ length: count * 2 }, (_, k) => (k % 2 === 0 ? low : high));
      const frame = frameOf({
        mode: FrameMode.minMax,
        pointCount: count,
        viewStart: 0,
        viewEnd: 1,
        lanes: [band(-0.5, 0.5), band(-0.75, 0.25), band(0.85, 0.95)],
        comparison: {
          lane: CompareLane.difference,
          sumGain: Number.NaN,
          fixedGain: Number.NaN,
          matches: [none, none],
        },
      });
      const options: DrawOptions = {
        laneColors: [0, 1, 2].map((lane) => laneColor(lane)),
        layout: ViewLayout[name],
      };
      const lines = draw(frame, options);
      const lineRows = Array.from({ length: height }, (_, y) =>
        Array.from({ length: width }, (_, x) => lines.pixel(x, y).join()),
      );
      const fills = draw(frame, { ...options, ...filled });
      const lane = traceLanes(3, ViewLayout[name], true)[2] ?? {
        center: 0,
        halfHeight: 1,
      };
      const bottom = Math.ceil(
        ((lane.center - lane.halfHeight + 1) / 2) * height,
      );
      const top = Math.floor(
        ((lane.center + lane.halfHeight + 1) / 2) * height,
      );
      for (let y = bottom + 3; y < top - 3; y++) {
        for (let x = 0; x < width; x += 5) {
          expect(fills.pixel(x, y).join(), `${String(x)}, ${String(y)}`).toBe(
            lineRows[y]?.[x],
          );
        }
      }
    },
  );

  test("Compare's sum is filled like a track", () => {
    const none = { correlation: 0, related: false, offset: 0, inverted: false };
    const count = 100;
    const band = (low: number, high: number) =>
      Array.from({ length: count * 2 }, (_, k) => (k % 2 === 0 ? low : high));
    const drawing = draw(
      frameOf({
        mode: FrameMode.minMax,
        pointCount: count,
        viewStart: 0,
        viewEnd: 1,
        lanes: [band(0.2, 0.3), band(0.2, 0.3), band(0.4, 0.6)],
        comparison: {
          lane: CompareLane.sum,
          sumGain: 1,
          fixedGain: Number.NaN,
          matches: [none, none],
        },
      }),
      {
        ...filled,
        laneColors: [0, 1, 2].map((lane) => laneColor(lane)),
        layout: ViewLayout.stacked,
      },
    );
    const sum = traceLanes(3, ViewLayout.stacked, true)[2];
    expectPixel(
      drawing,
      width / 2,
      laneRowOf(sum, 0.2),
      over(transparent, laneColor(2)),
      3,
    );
  });

  test("Waiting dims a filled overlaid trace on top of its translucency", () => {
    // A second trace below the zero line shares the lane, so the first is translucent.
    const drawing = draw(flatLanes([0.5, -0.5]), {
      ...filled,
      laneColors: [red, red],
      layout: ViewLayout.overlaid,
      dim: true,
    });
    const a = overlaidTraceAlpha;
    const dimmed = (channel: number) =>
      (screenColor[channel] ?? 0) +
      waitingAlpha * ((red[channel] ?? 0) - (screenColor[channel] ?? 0));
    expectPixel(
      drawing,
      width / 2,
      rowOf(0.25),
      [dimmed(0) * a, dimmed(1) * a, dimmed(2) * a, a],
      3,
    );
  });
});

// One overlaid trace highlighted (FR-16.4): layered last, in front, at full strength; every other
// trace in its lane in its colour moved toward the screen's by highlightOthersAlpha, keeping its
// coverage, and the other dimming on top. Two flat tracks at their own levels, and both at one
// level where they overlap, and a third that is Compare's.
describe("one overlaid trace highlighted", () => {
  const colors = [laneColor(1), laneColor(6)];
  // A colour moved `keep` of the way from the screen's to its own, its alpha kept.
  const toward = (color: Rgba, keep: number): Rgba => [
    screenColor[0] + keep * (color[0] - screenColor[0]),
    screenColor[1] + keep * (color[1] - screenColor[1]),
    screenColor[2] + keep * (color[2] - screenColor[2]),
    color[3],
  ];
  const first = colors[0] ?? laneColor(1);
  const second = colors[1] ?? laneColor(6);
  const shapes = (["line", "filled"] as const).map((name) => ({
    name,
    traceShape: TraceShape[name],
  }));
  // A row inside the trace at `level`: on its line, or halfway into its area.
  const inside = (traceShape: TraceShape, level: number) =>
    rowOf(traceShape === TraceShape.filled ? level / 2 : level);

  test.each(shapes)(
    "$name: the highlighted trace is opaque, the other dimmed toward the screen",
    ({ traceShape }) => {
      // Levels far apart, so each pixel read is one trace's; filled, from the zero line out.
      const drawing = draw(flatLanes([0.6, -0.6]), {
        laneColors: colors,
        layout: ViewLayout.overlaid,
        traceShape,
        highlight: 0,
      });
      expectPixel(
        drawing,
        width / 2,
        inside(traceShape, 0.6),
        over(transparent, first),
        2,
      );
      expectPixel(
        drawing,
        width / 2,
        inside(traceShape, -0.6),
        over(transparent, overlaid(toward(second, highlightOthersAlpha))),
        2,
      );
    },
  );

  test.each(shapes)(
    "$name: where they overlap, the highlighted trace hides a later one",
    ({ traceShape }) => {
      const drawing = draw(flatLanes([0.5, 0.5]), {
        laneColors: colors,
        layout: ViewLayout.overlaid,
        traceShape,
        highlight: 0,
      });
      expectPixel(
        drawing,
        width / 2,
        inside(traceShape, 0.5),
        over(
          over(transparent, overlaid(toward(second, highlightOthersAlpha))),
          first,
        ),
        2,
      );
    },
  );

  test.each(shapes)(
    "$name: stacked, a highlight changes nothing",
    ({ traceShape }) => {
      const frame = flatLanes([0.5, -0.5]);
      const options = {
        laneColors: colors,
        layout: ViewLayout.stacked,
        traceShape,
      };
      expectSame(
        draw(frame, { ...options, highlight: 0 }),
        draw(frame, options),
      );
    },
  );

  test("waiting, and right of a Beats playhead, the other dimming applies on top", () => {
    const waiting = draw(flatLanes([0.6, -0.6]), {
      laneColors: colors,
      layout: ViewLayout.overlaid,
      dim: true,
      highlight: 1,
    });
    expectPixel(
      waiting,
      width / 2,
      rowOf(0.6),
      over(
        transparent,
        overlaid(toward(first, highlightOthersAlpha * waitingAlpha)),
      ),
      2,
    );
    expectPixel(
      waiting,
      width / 2,
      rowOf(-0.6),
      over(transparent, toward(second, waitingAlpha)),
      2,
    );
    const count = 100;
    const swept = frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      viewStart: 0,
      viewEnd: 1,
      synced: true,
      cursor: 0.5,
      cycleStart: 0,
      spanQuarterNotes: 16,
      barQuarterNotes: 4,
      lanes: [0.6, -0.6].map((level) =>
        Array.from({ length: count * 2 }, () => level),
      ),
    });
    const previous = draw(swept, {
      laneColors: colors,
      layout: ViewLayout.overlaid,
      highlight: 1,
    });
    const right = Math.floor(width * 0.8);
    expectPixel(
      previous,
      right,
      rowOf(0.6),
      over(
        transparent,
        overlaid(toward(first, highlightOthersAlpha * previousCycleAlpha)),
      ),
      2,
    );
    expectPixel(
      previous,
      right,
      rowOf(-0.6),
      over(transparent, toward(second, previousCycleAlpha)),
      2,
    );
  });

  // Compare's lane holds Compare's alone: highlighting a track leaves it as it is, and it cannot
  // be highlighted itself.
  test.each([
    { name: "sum", lane: CompareLane.sum },
    { name: "difference", lane: CompareLane.difference },
  ])("Compare's $name lane is left as it is", ({ lane }) => {
    const count = 100;
    const level = (value: number) =>
      Array.from({ length: count * 2 }, () => value);
    const frame = frameOf({
      mode: FrameMode.minMax,
      pointCount: count,
      viewStart: 0,
      viewEnd: 1,
      lanes: [
        level(0.5),
        level(-0.3),
        level(lane === CompareLane.sum ? 0.2 : 0.8),
      ],
      comparison: {
        lane,
        sumGain: lane === CompareLane.sum ? 1 : Number.NaN,
        fixedGain: Number.NaN,
        matches: [
          { correlation: 1, related: false, offset: 0, inverted: false },
          { correlation: 1, related: true, offset: 0, inverted: false },
        ],
      },
    });
    const options = {
      laneColors: [...colors, laneColor(11)],
      layout: ViewLayout.overlaid,
    };
    const plain = draw(frame, options);
    // Compare's lane's rows, counted from the bottom, short of the tracks' clip margin above it.
    const top = rowOf(
      (overlaidSum?.center ?? 0) + (overlaidSum?.halfHeight ?? 1),
    );
    for (const highlight of [0, 1, 2]) {
      const drawing = draw(frame, { ...options, highlight });
      for (let y = 0; y < top - 4; y++) {
        for (let x = 0; x < width; x += 7) {
          expect(
            drawing.pixel(x, y),
            `${String(highlight)}: ${String(x)}, ${String(y)}`,
          ).toEqual(plain.pixel(x, y));
        }
      }
    }
    // Compare's lane itself highlighted: nothing is.
    expectSame(draw(frame, { ...options, highlight: 2 }), plain);
  });
});
