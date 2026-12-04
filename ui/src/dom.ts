// What every part of the page asks of the document: an element by its id, and a design token's
// value as the stylesheet resolves it.
import type { Rgba } from "./render/trace-renderer.ts";

export function element(id: string): HTMLElement {
  const found = document.getElementById(id);
  if (found === null) {
    throw new Error(`Missing element #${id}`);
  }
  return found;
}

export function token(name: string): string {
  return getComputedStyle(document.documentElement)
    .getPropertyValue(name)
    .trim();
}

export function rgba(color: string): Rgba {
  const hex = color.replace("#", "");
  const value = (offset: number) =>
    parseInt(hex.slice(offset, offset + 2), 16) / 255;
  return [value(0), value(2), value(4), 1];
}

// Where the pointer is on the screen, inside its border: as fractions of the trace, which fills
// the screen's padding box in fractional px, and in px from the trace's top. Elements drawn at a
// fraction of the screen (time cursors, hover, the selection) use the fractions; those drawn in
// px at clientHeight scale (level cursors, the trigger marker) use `top`, as clientHeight is a
// whole number while the screen need not be (Windows at 125% or 150%).
export function screenPoint(event: { clientX: number; clientY: number }): {
  x: number;
  y: number;
  top: number;
  width: number;
} {
  const box = element("trace").getBoundingClientRect();
  return {
    x: (event.clientX - box.left) / box.width,
    y: (event.clientY - box.top) / box.height,
    top: event.clientY - box.top,
    width: box.width,
  };
}
