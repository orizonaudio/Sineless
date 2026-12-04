import { expect, test } from "vitest";

import { Inputs } from "../src/view/inputs.ts";

// A picture drawn from its inputs is drawn when one changes, and left alone otherwise: drawn too
// often it flickers or loses a click, too seldom it goes stale.
test("the first look always says changed, so a picture is drawn once", () => {
  expect(new Inputs().changed(undefined)).toBe(true);
});

test("the same values again say unchanged, and any one of them changed says changed", () => {
  const list = ["Kick", "Bass"];
  const inputs = new Inputs();
  expect(inputs.changed(1, "stacked", list, undefined)).toBe(true);
  expect(inputs.changed(1, "stacked", list, undefined)).toBe(false);
  expect(inputs.changed(2, "stacked", list, undefined)).toBe(true);
  expect(inputs.changed(2, "overlaid", list, undefined)).toBe(true);
  expect(inputs.changed(2, "overlaid", list, false)).toBe(true);
  expect(inputs.changed(2, "overlaid", list, false)).toBe(false);
});

test("a list is the same only as itself: an equal copy is a change", () => {
  const list = ["Kick", "Bass"];
  const inputs = new Inputs();
  inputs.changed(list);
  expect(inputs.changed(list)).toBe(false);
  expect(inputs.changed([...list])).toBe(true);
});

test("no value, as NaN, stays no value: a part that reads none is not drawn again at every look", () => {
  const inputs = new Inputs();
  inputs.changed(Number.NaN);
  expect(inputs.changed(Number.NaN)).toBe(false);
  expect(inputs.changed(0)).toBe(true);
});

test("what changed is held, so the change is told once", () => {
  const inputs = new Inputs();
  inputs.changed("a");
  expect(inputs.changed("b")).toBe(true);
  expect(inputs.changed("b")).toBe(false);
  expect(inputs.changed("a")).toBe(true);
});
