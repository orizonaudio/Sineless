// The part of the span on screen and how the pointer changes it: ⌘ + scroll or a pinch zooms
// around the pointer, a horizontal swipe pans, a drag zooms to the selection, a double-click
// resets. Frozen and not zoomed, a swipe pans back through the audio the engine holds.
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import { followDrag } from "../components/follow-drag.ts";
import { streamGap, wheelUnit } from "../components/wheel-steps.ts";
import { element, screenPoint } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { isMac } from "../view/help.ts";
import { clampPan } from "../view/screen-state.ts";
import {
  fullView,
  isZoomed,
  minimumWidth,
  panBy,
  zoomAround,
  zoomTo,
  type ViewWindow,
} from "../view/zoom.ts";

// How fast ⌘ + scroll and pinch zoom, per wheel delta unit.
const wheelZoomRate = 0.01;
// The most one wheel event zooms by, in wheel delta units: about 1.3×, which is also what a lone
// mouse-wheel notch zooms by on every system. A trackpad's events are a few units each.
const maxWheelZoomDelta = 25;
// A drag shorter than this (CSS px) is a click, not a zoom selection.
const minimumSelectionPixels = 4;

// WebKit's trackpad pinch event; not in the standard DOM types.
interface GestureEvent extends UIEvent {
  readonly scale: number;
  readonly clientX: number;
}

type Page = Pick<PageState, "shown">;

// What the view asks of the engine, and of the page once the view has changed: to draw the grid
// and the axis for it and bring the rest up to date.
export interface ViewAsk {
  readonly view: (start: number, end: number) => void;
  readonly pan: (seconds: number) => void;
  readonly changed: () => void;
}

export class ViewInput {
  private readonly page: Page;
  private readonly send: ViewAsk;
  private readonly changed: () => void;
  // The part of the span on screen; temporary, never saved.
  view: ViewWindow = fullView;
  // How far back a frozen Seconds view is panned.
  panSeconds = 0;
  private lastZoomWheel = -Infinity; // When the last zooming wheel event came (ms).

  constructor(page: Page, ask: ViewAsk) {
    this.page = page;
    this.send = ask;
    this.changed = ask.changed;
    // View zoom: ⌘ + scroll or pinch zooms around the pointer, a horizontal
    // swipe pans, dragging zooms to the selection, double-click resets.
    const screenPosition = (clientX: number) => {
      return Math.min(1, Math.max(0, screenPoint({ clientX, clientY: 0 }).x));
    };
    element("screen").addEventListener(
      "wheel",
      (event) => {
        // In pixels, so lines and pages zoom and pan as far as pixels do.
        const unit = wheelUnit(event, element("screen").clientHeight);
        const deltaX = event.deltaX * unit;
        const deltaY = event.deltaY * unit;
        if (event.metaKey || event.ctrlKey) {
          // Trackpad pinches arrive as wheel events with ctrlKey set (on a Mac, where the zoom
          // key is ⌘). A mouse wheel's notch on its own zooms one fixed step on every system
          // (WebKit reports a few pixels per notch, Windows 100), as it steps a value field;
          // events in a stream (a trackpad, a pinch, a wheel spun fast) zoom by their distance.
          event.preventDefault();
          const pinch = isMac && event.ctrlKey && !event.metaKey;
          const alone = event.timeStamp - this.lastZoomWheel > streamGap;
          this.lastZoomWheel = event.timeStamp;
          const delta =
            alone && !pinch
              ? Math.sign(deltaY) * maxWheelZoomDelta
              : Math.max(
                  -maxWheelZoomDelta,
                  Math.min(maxWheelZoomDelta, deltaY),
                );
          const factor = Math.exp(-delta * wheelZoomRate);
          this.setView(
            zoomAround(
              this.view,
              screenPosition(event.clientX),
              factor,
              this.minimumViewWidth(),
            ),
          );
        } else if (Math.abs(deltaX) > Math.abs(deltaY)) {
          event.preventDefault();
          this.swipe(deltaX / element("screen").clientWidth);
        }
      },
      { passive: false },
    );
    // WebKit reports trackpad pinches as gesture events.
    let gestureScale = 1;
    let gestureAnchor = 0.5;
    element("screen").addEventListener("gesturestart", (event) => {
      event.preventDefault();
      gestureScale = 1;
      gestureAnchor = screenPosition((event as GestureEvent).clientX);
    });
    element("screen").addEventListener("gesturechange", (event) => {
      event.preventDefault();
      const scale = (event as GestureEvent).scale;
      this.setView(
        zoomAround(
          this.view,
          gestureAnchor,
          scale / gestureScale,
          this.minimumViewWidth(),
        ),
      );
      gestureScale = scale;
    });

    const selection = element("selection");
    element("screen").addEventListener("pointerdown", (event) => {
      if (event.button !== 0) {
        return;
      }
      const from = screenPosition(event.clientX);
      let to = from;
      const move = (moveEvent: PointerEvent) => {
        to = screenPosition(moveEvent.clientX);
        const dragged =
          Math.abs(to - from) * element("screen").clientWidth >=
          minimumSelectionPixels;
        selection.hidden = !dragged;
        selection.style.left = `${String(Math.min(from, to) * 100)}%`;
        selection.style.width = `${String(Math.abs(to - from) * 100)}%`;
      };
      followDrag(element("screen"), event, move, (released) => {
        if (released && !selection.hidden) {
          this.setView(zoomTo(this.view, from, to, this.minimumViewWidth()));
        }
        selection.hidden = true;
      });
    });
    element("screen").addEventListener("dblclick", () => {
      this.setView(fullView);
    });
  }

  // A freeze or a re-arm starts unpanned.
  unpan(): void {
    this.panSeconds = 0;
  }

  // A frame came. The engine may resume on its own (auto-freeze); a new freeze starts unpanned.
  followFrame(frame: Frame): void {
    if (!frame.frozen) {
      this.panSeconds = 0;
    } else if (!frame.synced) {
      // The reach shrinks when the span grows: the pan, and its chip, follow it.
      const pan = clampPan(this.panSeconds, frame.panReach);
      if (pan !== this.panSeconds) {
        this.panSeconds = pan;
        this.send.pan(pan);
      }
    }
  }

  // The narrowest view of the span the last frame showed, which the engine reports in samples.
  private minimumViewWidth(): number {
    const frame = this.page.shown.frame;
    if (frame === undefined || frame.viewEnd <= frame.viewStart) {
      return minimumWidth(0);
    }
    return minimumWidth(this.page.shown.samplesSpan);
  }

  // A horizontal swipe of `screenWidths`: pans the zoomed view, or, frozen and not zoomed, pans
  // back through the held data. A frozen sweep keeps its cycle.
  private swipe(screenWidths: number): void {
    if (isZoomed(this.view)) {
      this.setView(panBy(this.view, screenWidths));
    } else if (this.page.shown.frozen && !this.page.shown.synced) {
      // No further back than the engine says this frozen view reaches.
      const span = this.page.shown.spanSeconds;
      this.panSeconds = clampPan(
        this.panSeconds - screenWidths * span,
        this.page.shown.panReach,
      );
      this.send.pan(this.panSeconds);
    }
  }

  // A new view: the engine is asked for it, and the page follows it.
  setView(view: ViewWindow): void {
    this.view = view;
    // The engine renders the visible part at full resolution; until that frame arrives, the
    // last one is stretched into place.
    this.send.view(view.start, view.end);
    this.changed();
  }
}
