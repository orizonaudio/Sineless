// The oscilloscope UI: builds the parts of the page (the controls, the screen's overlays, the
// drawing of the traces), hands them what the engine sends, and brings them up to date in one
// place (refresh). Controls show only engine-reported values and send requests.
import {
  ChannelView,
  TraceShape,
  ViewLayout,
} from "../../protocol/src/enums.ts";
import type { Frame } from "../../protocol/src/frame-decoder.ts";
import {
  minimumEditorWidth,
  screenBorder,
  screenMargin,
  screenRadius,
  statusBarHeight,
  toolbarHeight,
} from "../../protocol/src/limits.ts";
import type { SettingValue, TrackEntry } from "../../protocol/src/messages.ts";
import { settingNames } from "../../protocol/src/setting-values.ts";
import type { SettingName } from "../../protocol/src/settings.ts";
import type { Backend } from "./bridge/backend.ts";
import { element, rgba, token } from "./dom.ts";
import { RenderLoop } from "./render/render-loop.ts";
import {
  sumCancellation,
  type SumCancellation,
} from "./render/trace-geometry.ts";
import type { PageState, Sized } from "./page-state.ts";
import { DrawingState } from "./render/drawing-state.ts";
import { Controls } from "./controls/controls.ts";
import { Axis } from "./screen/axis.ts";
import { Cursors } from "./screen/cursors.ts";
import { Hover } from "./screen/hover.ts";
import { LaneLabels } from "./screen/lane-labels.ts";
import { readoutInterval, Status } from "./screen/status.ts";
import { TriggerMarker } from "./screen/trigger-marker.ts";
import { ViewInput } from "./screen/view-input.ts";
import type { Rgba, TraceStyle, TraceView } from "./render/trace-renderer.ts";
import { TraceViewTeller } from "./render/trace-view.ts";
import type { SettingsStore } from "./store/settings-store.ts";
import type { TimeBaseName } from "./view/grid-settings.ts";
import { Inputs } from "./view/inputs.ts";
import { LaneSets, viewColorTokens } from "./view/lane-sets.ts";
import { cssColour } from "./view/lanes.ts";
import { fullView, isZoomed, type ViewWindow } from "./view/zoom.ts";
import { shownOf, type Asked, type Shown } from "./view/shown.ts";
import { viewOrder, type ViewName } from "./view/screen-state.ts";

// The texts shown when the traces cannot be drawn, for the tests that read them.
export { graphicsMessages } from "./render/drawing-state.ts";

export interface DebugState {
  frameCount: number;
  lastFrame?: Frame;
}

export class OscilloscopeApp implements PageState {
  private readonly backend: Backend;
  readonly store: SettingsStore;
  private readonly debug: DebugState;
  private readonly screen = element("screen");
  private readonly gridCanvas = element("grid") as HTMLCanvasElement;
  private readonly traceCanvas = element("trace") as HTMLCanvasElement;
  // The page's own drawing of the traces, and the messages over the screen.
  private readonly drawing: DrawingState;
  // macOS and Windows: the editor draws the traces itself (snapshot.nativeTraces), and the page
  // sends it what only the page knows, at most once per animation frame and only when it changed.
  nativeTraces = false;
  // The diagnostic switch: every picture of the traces carries the frame barcode, from the
  // editor's snapshot (SINELESS_FRAME_BARCODE=1) or, in the browser preview, ?barcode.
  private frameBarcode = new URLSearchParams(window.location.search).has(
    "barcode",
  );
  // The screen's size and the pixel ratio the canvases were last sized for.
  sized: Sized | undefined;
  // How many times fonts finished loading, and whether the stylesheet's colours are in (0 until
  // they are): what is measured in the first and drawn in the second follows them.
  fonts = 0;
  palette = 0;
  // What the editor is told to draw the traces as this page would.
  private readonly traceViewTeller: TraceViewTeller;
  private readonly loop: RenderLoop;
  // What the frame on screen says (shown.ts): worked out again whenever the frame, the lane sets
  // or a setting changes, before anything reads it.
  shown: Shown;
  // The chips, whether the page waits, the Meter's sample, and the readout schedule.
  private readonly status: Status;
  // The hover readout and the highlighted trace.
  private readonly hover: Hover;
  // The grid, the axis labels and the trigger line.
  private readonly axis: Axis;
  private readonly laneLabels: LaneLabels;
  // The view window, and the pointer's zoom and pan.
  private readonly viewInput: ViewInput;
  private readonly triggerMarker: TriggerMarker;
  private readonly cursors: Cursors;
  inputChannels = 2; // The track's, from the snapshot.
  // The controls of the two bars and their popovers.
  private readonly controls: Controls;
  // What the readouts were last read for at once, off their schedule, and what the traces were
  // last drawn again from (refresh).
  private readonly passFrom = new Inputs();
  private readonly tracesFrom = new Inputs();
  // What the sum of the frame last asked about cancels: the label reads it on the readout
  // schedule and the hover on every pointer move, and a frame is a new object per message, so
  // each frame is worked out once.
  private cancellation:
    { frame: Frame; value: SumCancellation | undefined } | undefined;
  // Multi-track lanes by lane set, as they are named and coloured, and the lane labels.
  readonly laneSets = new LaneSets();
  // Every Sineless instance in the host, as the tracks message lists them, and which Multi shows:
  // the Views popover's Channels list in Multi, and its count in the Views field.
  tracks: readonly TrackEntry[] = [];

  constructor(backend: Backend, store: SettingsStore, debug: DebugState) {
    this.backend = backend;
    this.store = store;
    this.debug = debug;
    this.shown = shownOf(undefined, this.laneSets, this.asked());
    this.status = new Status(this);
    this.axis = new Axis(this);
    // Sizes the stylesheet shares with the engine: the minimum width, and the frame around the
    // screen, which the editor draws its native traces inside.
    for (const [name, pixels] of [
      ["--minimum-width", minimumEditorWidth],
      ["--toolbar-height", toolbarHeight],
      ["--status-bar-height", statusBarHeight],
      ["--screen-margin", screenMargin],
      ["--screen-border", screenBorder],
      ["--screen-radius", screenRadius],
    ] as const) {
      document.documentElement.style.setProperty(name, `${String(pixels)}px`);
    }
    // Resolved on first use: in development the stylesheet may apply after start-up.
    let colors: Map<ChannelView, Rgba> | undefined;
    const resolveColors = (): ReadonlyMap<ChannelView, Rgba> => {
      if (colors === undefined && token("--sl-left") !== "") {
        colors = new Map(
          viewOrder.map((name) => [
            ChannelView[name],
            rgba(token(viewColorTokens[name])),
          ]),
        );
      }
      return colors ?? new Map();
    };
    const style: TraceStyle = {
      colors: resolveColors,
      laneColors: () =>
        this.shown.lanes.map((lane) => rgba(cssColour(lane.colour))),
      ownLane: () => this.shown.ownLane,
      differenceColors: () => ({
        gained: rgba(token("--sl-gained")),
        lost: rgba(token("--sl-lost")),
      }),
      sweepColors: () => {
        return { cursor: rgba(token("--sl-ink")) };
      },
      screenColor: () => rgba(token("--sl-screen")),
      frameBarcode: () => this.frameBarcode,
      // Cancelling is a problem in the audio: the problem colour, faint behind the sum.
      cancellationColor: () => {
        const [r, g, b] = rgba(token("--sl-warn"));
        return [r, g, b, 0.16];
      },
      // Read at each draw: the ratio changes when the window moves to another display.
      get lineWidthPixels() {
        return 1.5 * window.devicePixelRatio;
      },
    };
    this.traceViewTeller = new TraceViewTeller(this, style, (message) => {
      backend.traceView(message);
    });
    const traceView = (): TraceView => ({
      verticalScaleDb: store.number("verticalScale"),
      layout: this.layout(),
      traceShape: this.traceShape,
      dim: this.waiting,
      view: this.view,
      ...this.hover.highlightIndex(),
    });
    this.drawing = new DrawingState(this.traceCanvas, style, traceView, () => {
      this.loop.invalidate();
    });
    this.loop = new RenderLoop(
      (callback) => requestAnimationFrame(callback),
      {
        draw: (frame, tickTime) => {
          this.drawing.draw(frame, tickTime);
          this.axis.sweep(frame);
        },
      },
      () => {
        backend.requestFrame();
      },
    );
    this.controls = new Controls(this, {
      request: (name, value) => {
        this.request(name, value);
      },
      showTracks: (ids) => {
        backend.showTracks(ids);
      },
      freeze: (frozen) => {
        backend.freeze(frozen);
      },
      arm: () => {
        backend.arm();
      },
      contact: () => {
        backend.contact();
      },
      resize: (width, height) => {
        backend.resize(width, height);
      },
      unpan: () => {
        this.viewInput.unpan();
      },
    });
    this.hover = new Hover(this, () => {
      this.refresh();
    });
    this.laneLabels = new LaneLabels(this, {
      request: (name, value) => {
        this.request(name, value);
      },
      preview: (on) => {
        backend.previewFix(on);
      },
      refresh: () => {
        this.refresh();
      },
      rebuilt: () => {
        this.hover.labelsRebuilt();
      },
    });
    this.triggerMarker = new TriggerMarker(this, (name, value) => {
      this.request(name, value);
    });
    this.cursors = new Cursors(this, () => {
      this.refresh();
    });
    this.viewInput = new ViewInput(this, {
      view: (start, end) => {
        backend.setView(start, end);
      },
      pan: (seconds) => {
        backend.pan(seconds);
      },
      changed: () => {
        if (this.shown.frame !== undefined) {
          this.axis.sweep(this.shown.frame);
        }
        this.refresh();
      },
    });
    this.listenToBackend();
    store.subscribe((name, value) => {
      this.reshow();
      this.controls.showSetting(name, value);
      this.followSetting(name);
      this.refresh();
    });
    for (const name of settingNames) {
      this.controls.showSetting(name, store.get(name));
      this.followSetting(name);
    }
    window.addEventListener("resize", () => {
      this.resize();
    });
    // The screen can change size with no window resize: at start-up its layout settles after the
    // first measurement, with the window already at its size. Seen after the frame's draw, so the
    // traces are drawn again at once: resizing the canvases cleared them. A window resize sizes
    // them earlier in the same rendering update, and this then finds nothing to do.
    new ResizeObserver(() => {
      const sized = this.sized;
      if (
        sized?.width === this.screen.clientWidth &&
        sized.height === this.screen.clientHeight &&
        sized.ratio === window.devicePixelRatio
      ) {
        return;
      }
      this.sizeScreen();
      this.loop.redrawNow();
    }).observe(this.screen);
    this.watchPixelRatio();
    // The page's fonts load when text is first laid out in them, after the labels were measured
    // in the fonts that stand in until then. A load announces itself (`loading`), and the set's
    // `ready` promise of that moment is fulfilled when it ends; the one of now covers a load
    // begun before this listener. Not `loadingdone`: WebKit sends none.
    const fontsIn = (): void => {
      this.fonts++;
      this.refresh();
    };
    void document.fonts.ready.then(fontsIn);
    document.fonts.addEventListener("loading", () => {
      void document.fonts.ready.then(fontsIn);
    });
    window.setInterval(() => {
      // Without frames too: the chips say when none arrive.
      if (this.status.due()) {
        this.refresh(true);
      }
    }, readoutInterval);
    this.resize();
  }

  start(): void {
    this.backend.hello(this.screen.clientWidth, window.devicePixelRatio);
    this.backend.requestFrame();
  }

  // The screen's height in CSS px, which everything placed in a lane by pixels is scaled by: as
  // the canvases were last sized for (sizeScreen), so that it is read from the page once per
  // size and not at every look.
  get screenHeight(): number {
    return this.sized?.height ?? this.screen.clientHeight;
  }

  private layout(): ViewLayout {
    return this.store.get("viewLayout") === "stacked"
      ? ViewLayout.stacked
      : ViewLayout.overlaid;
  }

  get waiting(): boolean {
    return this.status.waiting;
  }

  get view(): ViewWindow {
    return this.viewInput.view;
  }

  get panSeconds(): number {
    return this.viewInput.panSeconds;
  }

  get highlight(): number | undefined {
    return this.hover.highlight;
  }

  get meter(): Status["meter"] {
    return this.status.meter;
  }

  get traceShape(): TraceShape {
    return this.store.get("traceShape") === "filled"
      ? TraceShape.filled
      : TraceShape.line;
  }

  // The views asked for, as Single's Channels list ticks them.
  get askedViews(): ViewName[] {
    const value = this.store.get("channelViews");
    const names = Array.isArray(value) ? value : [];
    return viewOrder.filter((name) => names.includes(name));
  }

  // The settings that stand in where a frame says nothing, and the layout (shown.ts).
  private asked(): Asked {
    return {
      channelViews: this.askedViews,
      triggerSource: this.store.get("triggerSource") as ViewName,
      timeBase: this.timeBaseName(),
      triggerSpan: this.store.number("triggerSpan"),
      freeSpan: this.store.number("freeSpan"),
      triggerPosition: this.store.number("triggerPosition"),
      viewLayout: this.layout(),
    };
  }

  private reshow(frame = this.shown.frame): void {
    this.shown = shownOf(frame, this.laneSets, this.asked(), this.shown);
  }

  // What a setting does beside being shown on its control: Preview fix ends when the sum leaves
  // the screen, and a new span starts unzoomed. What the screen draws from it follows in
  // refresh().
  private followSetting(name: SettingName): void {
    if (
      name === "displayMode" ||
      name === "compare" ||
      name === "compareLane"
    ) {
      // Preview fix is the sum's; it resets when the sum leaves the screen, with Compare or for
      // the difference.
      const sumShown =
        this.compareMode && this.store.get("compareLane") !== "difference";
      if (!sumShown) {
        this.laneLabels.endPreviewFix();
      }
    }
    // Zoom is a temporary view of one span; a new span starts unzoomed.
    if (
      (name === "triggerSpan" ||
        name === "freeSpan" ||
        name === "timeBase" ||
        name === "beatSpan") &&
      isZoomed(this.view)
    ) {
      this.viewInput.setView(fullView);
    }
  }

  private request(name: SettingName, value: SettingValue): void {
    this.backend.setSetting(name, value);
  }

  // ----- Screen -----

  // Moving the window to a display of another pixel ratio changes no size, so no resize event
  // comes. A query for the current resolution stops matching then; it is asked again for each
  // new ratio.
  private watchPixelRatio(): void {
    window
      .matchMedia(`(resolution: ${String(window.devicePixelRatio)}dppx)`)
      .addEventListener(
        "change",
        () => {
          this.watchPixelRatio();
          this.resize();
        },
        { once: true },
      );
  }

  private resize(): void {
    this.controls.placePopovers();
    this.sizeScreen();
  }

  // What follows the screen's size: the canvases in device pixels, the engine's width, the level
  // cursors (placed in pixels from its height) and the picture. The size is read once, so both
  // canvases and the record take the same one.
  private sizeScreen(): void {
    const width = this.screen.clientWidth;
    const height = this.screen.clientHeight;
    const ratio = window.devicePixelRatio;
    this.sized = { width, height, ratio };
    for (const canvas of [this.gridCanvas, this.traceCanvas]) {
      canvas.width = Math.round(width * ratio);
      canvas.height = Math.round(height * ratio);
    }
    this.backend.setViewport(width, ratio);
    // What is placed in pixels follows the size; the cleared canvases are drawn again; and the
    // editor is told the line width, which is in device pixels: a move to a display of another
    // ratio changes it.
    this.refresh();
  }

  // Multi shows lanes of the tracks ticked, with or without Compare.
  get multiMode(): boolean {
    return this.store.get("displayMode") !== "single";
  }

  // Compare is on show: switched on, in Multi. It keeps its state in Single.
  get compareMode(): boolean {
    return this.multiMode && this.store.get("compare") === "on";
  }

  // What `frame`'s sum cancels (sumCancellation), worked out once per frame.
  sumCancellationOf(frame: Frame): SumCancellation | undefined {
    if (this.cancellation?.frame !== frame) {
      this.cancellation = { frame, value: sumCancellation(frame) };
    }
    return this.cancellation.value;
  }

  private timeBaseName(): TimeBaseName {
    return this.store.get("timeBase") as TimeBaseName;
  }

  // ----- Engine events -----

  private listenToBackend(): void {
    this.backend.on("frame", (frame) => {
      this.reshow(frame);
      this.status.frameArrived();
      this.debug.lastFrame = frame;
      this.debug.frameCount++;
      this.viewInput.followFrame(frame);
      this.loop.submit(frame);
      this.refresh(this.status.due());
    });
    this.backend.on("error", (message) => {
      this.drawing.showError(message);
    });
    this.backend.on("tracks", (message) => {
      this.tracks = message.tracks;
      this.laneSets.setTracks(message.tracks);
      this.reshow();
      this.controls.updateTrackList();
      this.controls.updateGroupSummary();
      this.refresh();
    });
    this.backend.on("lanes", (message) => {
      this.laneSets.describe(message.laneSet, message.lanes);
      this.reshow();
      this.refresh();
    });
    this.backend.on("snapshot", (message) => {
      if (message.nativeTraces === true) {
        this.nativeTraces = true;
      }
      document.documentElement.classList.toggle(
        "native-traces",
        this.nativeTraces,
      );
      if (message.frameBarcode === true) {
        this.frameBarcode = true;
      }
      // The strip takes the corner the cursor readout uses.
      document.documentElement.classList.toggle(
        "frame-barcode",
        this.frameBarcode,
      );
      this.drawing.engineAnswered();
      // The track's channels decide what the Channels list, the Measure row and the Source row
      // offer, and are no setting: they come here.
      this.inputChannels = message.inputChannels;
      this.controls.updateViewList();
      if (this.drawing.chooseRenderer(this.nativeTraces)) {
        this.loop.invalidate();
      }
      this.drawing.nativeDrawing(message.nativeGraphicsLost === true);
      this.refresh();
    });
    // What the editor says of itself: shown as it says it, never worked out by the page.
    this.backend.on("about", (message) => {
      element("about-version").textContent = message.version;
      element("contact-row").hidden = !message.contact;
    });
    this.backend.on("nativeGraphicsLost", () => {
      this.drawing.nativeDrawing(true);
    });
  }

  // Brings everything the page shows up to date with what it is drawn from, in one fixed order,
  // each part after those whose results it reads: the grid, the axis labels and the trigger
  // line; the controls that follow the frame; the chips and the Meter's sample, which decide
  // whether the page waits; the lane labels; Compare's figures; the hover, which names the trace
  // it reads; the highlight; the trigger marker; the cursors' lines; the corner readout; the
  // traces drawn again; what the editor is told.
  //
  // Each part does nothing unless something it reads has changed, so this is called at the end of
  // whatever may have changed anything. The parts that sample the audio (the chips, the Meter,
  // Compare's figures, the hover, the cursors' times) are read again on the readout schedule
  // (`scheduled`), or at once when the view, the lanes or the display changed; the hover also
  // with the pointer, and the corner readout with the cursors, the Meter's switch and A4.
  private refresh(scheduled = false): void {
    // In development the stylesheet may apply after start-up; its colours are in from then on.
    if (this.palette === 0 && token("--sl-grid") !== "") {
      this.palette = 1;
    }
    const atOnce = this.passFrom.changed(
      this.view,
      this.laneSets.described,
      this.store.get("displayMode"),
      this.store.get("compare"),
    );
    const pass = scheduled || atOnce;
    this.axis.show();
    this.controls.showFrameControls();
    if (pass) {
      this.status.sample();
    }
    this.laneLabels.show();
    if (pass) {
      this.laneLabels.showReadouts();
    }
    this.hover.show(pass);
    this.hover.showHighlight();
    this.triggerMarker.show();
    this.cursors.showLines();
    this.cursors.showReadout(pass);
    this.showTraces();
    this.traceViewTeller.show();
  }

  // The traces drawn again from the frame on screen, when what the page's renderer reads besides
  // the frame has changed: the scale, the layout, the style, whether the page waits, the view,
  // the highlight, the lanes' colours, the canvases' size, the barcode switch.
  private showTraces(): void {
    if (
      this.tracesFrom.changed(
        this.store.number("verticalScale"),
        this.layout(),
        this.traceShape,
        this.waiting,
        this.view,
        this.highlight,
        this.shown.lanes,
        this.shown.labels,
        this.sized,
        this.frameBarcode,
      )
    ) {
      this.loop.invalidate();
    }
  }
}
