// Where a lane's levels fall on the screen. A lane (trace-geometry.ts) is given in clip space, +1
// at the screen's top and −1 at its bottom; everything the page places in a lane by a level (the
// level labels and lines, the level cursors, the trigger marker, the lane labels, the hover's
// marks) goes through here, so they all agree to the bit. The editor draws the native grid from
// the same arithmetic (gridLines in editor/src/TraceGeometry.cpp), in the same order of operations.
import type { Lane } from "../render/trace-geometry.ts";

// How far down the screen, as a fraction of its height, the level `fraction` of the lane's half
// height above its centre is: 1 is the lane's top, 0 its centre, −1 its bottom.
export function laneFraction(lane: Lane, fraction: number): number {
  return (1 - (lane.center + fraction * lane.halfHeight)) / 2;
}

// The same in pixels from the top of a screen `height` pixels tall.
export function laneY(lane: Lane, fraction: number, height: number): number {
  return laneFraction(lane, fraction) * height;
}

// The lane's centre and its half height in pixels, for what works in pixels from them (the
// trigger marker, a level cursor's drag).
export function laneCentre(lane: Lane, height: number): number {
  return ((1 - lane.center) / 2) * height;
}

export function laneHalf(lane: Lane, height: number): number {
  return (lane.halfHeight / 2) * height;
}
