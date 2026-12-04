// What a picture was last drawn from. A picture is one thing the page shows (the lane labels, the
// trigger marker, a row of controls); it is drawn again only when something it reads has changed,
// so drawing it may be asked for at any time.
//
// The values are plain ones (settings, what the frame says, the page's own state) and lists
// compared as the lists they are, never by their contents: what makes a list gives the same one
// back until what it was made from changes (lane-sets.ts, shown.ts). No tolerance: a value that
// may differ by a rounding and still count as the same is compared where it is used.
export class Inputs {
  private held: readonly unknown[] | undefined;

  // Whether any value differs from the ones held (always, the first time), as Object.is tells:
  // NaN is the same as NaN. Holds the new values when it answers true.
  changed(...values: readonly unknown[]): boolean {
    const held = this.held;
    if (
      held !== undefined &&
      held.length === values.length &&
      values.every((value, index) => Object.is(value, held[index]))
    ) {
      return false;
    }
    this.held = values;
    return true;
  }
}
