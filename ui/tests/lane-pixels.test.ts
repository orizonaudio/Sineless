import { describe, expect, test } from "vitest";

import { ViewLayout } from "../../protocol/src/enums.ts";
import { maxShownTracks } from "../../protocol/src/limits.ts";
import { screenLanes, type Lane } from "../src/render/trace-geometry.ts";
import {
  laneCentre,
  laneFraction,
  laneHalf,
  laneY,
} from "../src/view/lane-pixels.ts";

// Every lane the screen lays out: each layout, with and without Compare's lane, for every count
// of traces Multi shows with Compare's.
const lanes: Lane[] = Object.values(ViewLayout).flatMap((layout) =>
  [false, true].flatMap((compared) =>
    Array.from({ length: maxShownTracks + 1 }, (_, index) =>
      screenLanes(index + 1, layout, compared),
    ).flat(),
  ),
);
// Whole heights and the fractional ones a scaled display gives.
const heights = [1, 240, 461, 600, 600.8, 1079.5];
const levels = [1, 0.5, 0.25, 0, -1 / 3, -1];

// The places a user reads levels at must not move by a rounding: a label, a cursor line and the
// marker at one level sit on one pixel row, and the editor's grid on the same.
describe("a lane's levels on the screen", () => {
  test("fall where each place worked them out itself, to the bit", () => {
    for (const lane of lanes) {
      for (const height of heights) {
        for (const level of levels) {
          expect(laneY(lane, level, height)).toBe(
            ((1 - (lane.center + level * lane.halfHeight)) / 2) * height,
          );
          expect(laneFraction(lane, level)).toBe(
            (1 - (lane.center + level * lane.halfHeight)) / 2,
          );
        }
        // The lane's top and bottom as the lane labels and the hover's marks wrote them.
        expect(laneY(lane, 1, height)).toBe(
          ((1 - (lane.center + lane.halfHeight)) / 2) * height,
        );
        expect(laneFraction(lane, -1)).toBe(
          (1 - (lane.center - lane.halfHeight)) / 2,
        );
        expect(laneCentre(lane, height)).toBe(((1 - lane.center) / 2) * height);
        expect(laneHalf(lane, height)).toBe((lane.halfHeight / 2) * height);
      }
    }
  });

  test("the top of the first lane is the screen's top, the bottom of the last its bottom, and a level is as far from the centre as its share of the half", () => {
    for (const height of heights) {
      for (const count of [1, 2, 5, 16]) {
        const stacked = screenLanes(count, ViewLayout.stacked, false);
        const [first] = stacked;
        const last = stacked.at(-1);
        if (first === undefined || last === undefined) {
          throw new Error("no lanes");
        }
        expect(laneY(first, 1, height)).toBeCloseTo(0, 9);
        expect(laneY(last, -1, height)).toBeCloseTo(height, 9);
        expect(
          laneCentre(first, height) - laneY(first, 0.5, height),
        ).toBeCloseTo(0.5 * laneHalf(first, height), 9);
      }
    }
  });
});
