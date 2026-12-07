import { describe, expect, test } from "vitest";

import { ViewLayout } from "../../protocol/src/enums.ts";
import { screenLanes } from "../src/render/trace-geometry.ts";
import {
  laneCentre,
  laneFraction,
  laneHalf,
  laneY,
} from "../src/view/lane-pixels.ts";

// Whole heights and the fractional ones a scaled display gives.
const heights = [1, 240, 461, 600, 600.8, 1079.5];

// Where a level falls within a lane, for everything placed there: the labels, the cursor lines,
// the marker.
describe("a lane's levels on the screen", () => {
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
        expect(laneFraction(first, 1)).toBeCloseTo(0, 12);
        expect(laneFraction(last, -1)).toBeCloseTo(1, 12);
        expect(
          laneCentre(first, height) - laneY(first, 0.5, height),
        ).toBeCloseTo(0.5 * laneHalf(first, height), 9);
      }
    }
  });
});
