import { readFileSync } from "node:fs";

import { describe, expect, test } from "vitest";

import {
  chosenSizeHeader,
  defaultEditorHeight,
} from "../release-screenshot.ts";

describe("the README picture's size", () => {
  test("is read from the editor's header, which holds the default height", () => {
    const height = defaultEditorHeight(readFileSync(chosenSizeHeader, "utf8"));
    expect(Number.isInteger(height) && height > 0).toBe(true);
  });

  test("fails naming the header when the header no longer holds it", () => {
    expect(() =>
      defaultEditorHeight("static constexpr int kHeight = 580;"),
    ).toThrow(chosenSizeHeader);
  });
});
