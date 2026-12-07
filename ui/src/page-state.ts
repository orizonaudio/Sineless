// What the parts of the page read of the page as a whole. Each value has one owner, which writes
// it; the others read it here. A part is handed the page as the few of these it reads.
import type { TraceShape } from "../../protocol/src/enums.ts";
import type { Frame } from "../../protocol/src/frame-decoder.ts";
import type { SumCancellation } from "./render/trace-geometry.ts";
import type { TrackEntry } from "../../protocol/src/messages.ts";
import type { SettingsStore } from "./store/settings-store.ts";
import type { MeterValues } from "./view/cursors.ts";
import type { LaneSets } from "./view/lane-sets.ts";
import type { ViewName } from "./view/screen-state.ts";
import type { Shown } from "./view/shown.ts";
import type { ViewWindow } from "./view/zoom.ts";

// The screen's size and the pixel ratio the canvases were last sized for.
export interface Sized {
  readonly width: number;
  readonly height: number;
  readonly ratio: number;
}

export interface PageState {
  // The settings, as the engine reported them.
  readonly store: SettingsStore;
  // What the frame on screen says (shown.ts).
  readonly shown: Shown;
  // Multi's lane sets, as they are named and coloured.
  readonly laneSets: LaneSets;
  // Every Sineless instance in the host, as the tracks message lists them.
  readonly tracks: readonly TrackEntry[];
  // The track's channels, from the snapshot: 1 on a mono track.
  readonly inputChannels: number;
  // The views asked for, as Single's Channels list ticks them.
  readonly askedViews: readonly ViewName[];
  // Multi is asked for: lanes of the tracks ticked, with or without Compare.
  readonly multiMode: boolean;
  // Compare is on show: switched on, in Multi. It keeps its state in Single.
  readonly compareMode: boolean;
  // Whether the editor draws the traces itself (macOS), as its snapshot said.
  readonly nativeTraces: boolean;
  readonly sized: Sized | undefined;
  // Raised each time fonts finish loading: text measured before is measured again.
  readonly fonts: number;
  // Raised when the colour tokens may have changed: once, when the stylesheet first applies.
  readonly palette: number;
  // The screen's height in CSS px, as the canvases were last sized for: what is placed in a lane
  // by pixels is scaled by it.
  readonly screenHeight: number;
  // The part of the span on screen, which zooming and panning change.
  readonly view: ViewWindow;
  // Whether the page waits for a trigger, which dims the traces.
  readonly waiting: boolean;
  // The Meter's values and source, as last sampled on the readout schedule.
  readonly meter: { readonly values: MeterValues; readonly source: string };
  // How far back a frozen Seconds view is panned, in seconds.
  readonly panSeconds: number;
  // The overlaid trace highlighted, by its lane label's id.
  readonly highlight: number | undefined;
  // The style the traces are drawn in, as the setting says.
  readonly traceShape: TraceShape;
  // What a frame's sum cancels (sumCancellation in trace-geometry.ts), worked out once per frame:
  // the sum's label asks on the readout schedule and the hover readout at every pointer move.
  sumCancellationOf(frame: Frame): SumCancellation | undefined;
}
