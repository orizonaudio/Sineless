// macOS native traces, the page's side: while the snapshot says the editor draws the traces, the
// page tells it what only the page knows (traceView), and shows what to do once native drawing has
// stopped for good. In WebGL mode (no nativeTraces) the page sends nothing new.
import { afterEach, describe, expect, test, vi } from "vitest";
import { page, userEvent } from "vitest/browser";

import {
  ChannelView,
  GridType,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import {
  defaultEditorWidth,
  minimumEditorHeight,
  minimumEditorWidth,
  screenBorder,
  screenMargin,
  statusBarHeight,
  toolbarHeight,
} from "../../../protocol/src/limits.ts";
import type { TraceViewMessage } from "../../../protocol/src/messages.ts";
import { graphicsMessages } from "../../src/app.ts";
import type { ControlMessage } from "../../src/bridge/transport.ts";
import { fallbackPalette } from "../../src/view/lanes.ts";
import {
  byId,
  chips,
  choice,
  inTimeBase,
  press,
  settle,
  startApp,
} from "./harness.ts";
import { zoomToNarrowest } from "./zoom-in.ts";

type Started = Awaited<ReturnType<typeof startApp>>;

const traceViews = (sent: readonly ControlMessage[]) =>
  sent.filter(
    (message) => message.type === "traceView",
  ) as unknown as TraceViewMessage[];

function snapshot(started: Started, extra: Record<string, unknown>): void {
  started.deliver({ ...started.transport.lastSnapshot(), ...extra });
}

// The editor says so in the first snapshot, before the page draws anything.
async function startNative(): Promise<Started> {
  const started = await startApp({ nativeTraces: true });
  await settle();
  return started;
}

const shownText = () =>
  byId("message").hidden ? undefined : byId("message-text").textContent;

// A design token's colour as the page reads it (a hex value), and a sent colour's red, green and
// blue, rounded to the byte the token was given in.
function tokenRgb(name: string): number[] {
  const hex = getComputedStyle(document.documentElement)
    .getPropertyValue(name)
    .trim()
    .replace("#", "");
  return [0, 2, 4].map((offset) => parseInt(hex.slice(offset, offset + 2), 16));
}
const rgbOf = (colour: readonly number[] | undefined): number[] =>
  (colour ?? []).slice(0, 3).map((channel) => Math.round(channel * 255));

// The page's watches on its pixel ratio, each told as the browser would when the window moves to
// a display of another ratio.
const ratioWatchers: (() => void)[] = [];
// On the global object the ratio is the window's own property: put back as it was, not deleted.
const ownRatio = Object.getOwnPropertyDescriptor(window, "devicePixelRatio");
function watchRatio(): void {
  const matchMedia = window.matchMedia.bind(window);
  vi.spyOn(window, "matchMedia").mockImplementation((query) => {
    const list = matchMedia(query);
    if (query.includes("resolution")) {
      vi.spyOn(list, "addEventListener").mockImplementation(
        (type, listener) => {
          if (type === "change" && typeof listener === "function") {
            ratioWatchers.push(() => {
              listener(new Event("change"));
            });
          }
        },
      );
    }
    return list;
  });
}

afterEach(async () => {
  vi.restoreAllMocks();
  ratioWatchers.length = 0;
  if (ownRatio === undefined) {
    Reflect.deleteProperty(window, "devicePixelRatio");
  } else {
    Object.defineProperty(window, "devicePixelRatio", ownRatio);
  }
  await page.viewport(1200, 720);
});

describe("native traces: the page under the editor's traces", () => {
  test("creates no WebGL context in native mode, as in WebGL mode it does", async () => {
    const getContext = vi.spyOn(HTMLCanvasElement.prototype, "getContext");
    await startNative();
    expect(
      getContext.mock.calls.filter(([kind]) => kind === "webgl2"),
    ).toHaveLength(0);
    getContext.mockClear();
    await startApp();
    await settle();
    expect(
      getContext.mock.calls.filter(([kind]) => kind === "webgl2"),
    ).not.toHaveLength(0);
  });

  // The editor's traces show through the page; the canvases stay laid out and take the pointer,
  // so hover, cursors, the trigger marker and drag-to-zoom work as before.
  test("is transparent over the screen and keeps its canvases laid out and hit-testable", async () => {
    await startNative();
    const transparent = "rgba(0, 0, 0, 0)";
    for (const element of [
      document.documentElement,
      document.body,
      byId("screen"),
    ]) {
      expect(getComputedStyle(element).backgroundColor).toBe(transparent);
    }
    for (const id of ["trace", "grid"]) {
      const canvas = byId(id);
      expect(getComputedStyle(canvas).opacity).toBe("0");
      expect(getComputedStyle(canvas).visibility).toBe("visible");
      expect(canvas.getBoundingClientRect().width).toBeGreaterThan(0);
    }
    const box = byId("trace").getBoundingClientRect();
    const hit = document.elementFromPoint(
      box.left + box.width / 2,
      box.top + box.height / 2,
    );
    expect(byId("screen").contains(hit)).toBe(true);
  });

  test("shows the hover readout over the editor's traces", async () => {
    await startNative();
    await press(byId("hover-toggle"));
    await userEvent.hover(byId("screen"), { position: { x: 300, y: 80 } });
    await expect.poll(() => byId("hover-readout").hidden).toBe(false);
    expect(byId("hover-readout").textContent).not.toBe("");
  });

  // The editor works the screen's rectangle out from the window's size and the insets in
  // limits.ts (editor/src/TraceView.cpp, ScreenRect); the page lays its screen out from the same
  // numbers, so the traces drawn natively sit exactly in it.
  test.each([
    { width: minimumEditorWidth, height: minimumEditorHeight },
    { width: defaultEditorWidth, height: 580 },
    { width: 1500, height: 900 },
    // Narrower than the minimum: the page keeps its minimum width and is clipped.
    { width: 900, height: 500 },
  ])(
    "lays the screen out where the editor draws, at $width × $height",
    async ({ width, height }) => {
      await page.viewport(width, height);
      await startNative();
      await settle();
      const inset = screenMargin + screenBorder;
      const box = byId("trace").getBoundingClientRect();
      expect(box.left).toBe(inset);
      expect(box.top).toBe(toolbarHeight + screenBorder);
      expect(box.width).toBe(Math.max(width, minimumEditorWidth) - 2 * inset);
      expect(box.height).toBe(
        height - toolbarHeight - statusBarHeight - 2 * screenBorder,
      );
    },
  );
});

describe("native traces: what the page sends", () => {
  test("in WebGL mode the page sends no traceView", async () => {
    const started = await startApp();
    await settle(6);
    expect(traceViews(started.sent)).toHaveLength(0);
  });

  test("once native, it sends the page's view, layout, scale and colours", async () => {
    const started = await startNative();
    const view = traceViews(started.sent).at(-1);
    expect(view).toBeDefined();
    expect(view?.viewStart).toBe(0);
    expect(view?.viewEnd).toBe(1);
    expect(Object.keys(ViewLayout)).toContain(view?.layout);
    // In device pixels: it follows the ratio (the pixel-ratio case below), whatever its width.
    expect(view?.lineWidth).toBeGreaterThan(0);
    expect(view?.viewColours).toHaveLength(4);
    for (const colour of [
      ...(view?.viewColours ?? []),
      view?.screen,
      view?.grid,
      view?.axis,
      view?.cursor,
      view?.cancellation,
      view?.gained,
      view?.lost,
      view?.sumColour,
    ]) {
      expect(colour).toHaveLength(4);
      for (const channel of colour ?? []) {
        expect(channel).toBeGreaterThanOrEqual(0);
        expect(channel).toBeLessThanOrEqual(1);
      }
    }
    // Each colour is the page's own, where the editor looks for it: the views in ChannelView's
    // order, which the editor indexes them by.
    for (const name of Object.keys(
      ChannelView,
    ) as (keyof typeof ChannelView)[]) {
      expect(rgbOf(view?.viewColours[ChannelView[name]]), name).toEqual(
        tokenRgb(`--sl-${name}`),
      );
    }
    expect(rgbOf(view?.screen)).toEqual(tokenRgb("--sl-screen"));
    expect(rgbOf(view?.grid)).toEqual(tokenRgb("--sl-grid"));
    expect(rgbOf(view?.axis)).toEqual(tokenRgb("--sl-grid-strong"));
    expect(rgbOf(view?.cursor)).toEqual(tokenRgb("--sl-ink"));
    expect(rgbOf(view?.cancellation)).toEqual(tokenRgb("--sl-warn"));
    // A difference's filled lane: what only the others cover, and what only this track does.
    expect(rgbOf(view?.gained)).toEqual(tokenRgb("--sl-gained"));
    expect(rgbOf(view?.lost)).toEqual(tokenRgb("--sl-lost"));
  });

  test("frames alone send nothing new", async () => {
    const started = await startNative();
    const before = traceViews(started.sent).length;
    await settle(10);
    expect(traceViews(started.sent)).toHaveLength(before);
  });

  // Each field that changes while native sends a new traceView describing it.
  test.each([
    {
      field: "the view window, on a zoom",
      act: async () => {
        await zoomToNarrowest();
      },
      check: (view: TraceViewMessage) => {
        expect(view.viewEnd - view.viewStart).toBeLessThan(1);
      },
    },
    {
      field: "the layout",
      act: async () => {
        const overlaid =
          choice("layout", "Overlay").getAttribute("aria-pressed") === "true";
        await press(choice("layout", overlaid ? "Stack" : "Overlay"));
      },
      check: (view: TraceViewMessage, before: TraceViewMessage) => {
        expect(view.layout).not.toBe(before.layout);
      },
    },
    {
      field: "the trace style",
      act: async () => {
        const filled =
          choice("trace-shape-choice", "Filled").getAttribute(
            "aria-pressed",
          ) === "true";
        await press(choice("trace-shape-choice", filled ? "Line" : "Filled"));
      },
      // The editor draws the style whose button is lit, not merely another one.
      check: (view: TraceViewMessage, before: TraceViewMessage) => {
        expect(view.traceShape).not.toBe(before.traceShape);
        const filled =
          choice("trace-shape-choice", "Filled").getAttribute(
            "aria-pressed",
          ) === "true";
        expect(view.traceShape).toBe(filled ? "filled" : "line");
      },
    },
    {
      field: "a new lane set",
      act: async (started: Started) => {
        started.deliver({
          type: "lanes",
          laneSet: 41,
          lanes: [
            {
              id: 9,
              name: "Kick",
              colour: 0x336699,
              own: true,
              instance: 0,
            },
          ],
        });
        await settle();
      },
      check: (view: TraceViewMessage) => {
        const set = view.laneSets.find((entry) => entry.laneSet === 41);
        expect(set?.lanes.map((lane) => lane.id)).toEqual([9]);
        expect(set?.lanes[0]?.colour).toEqual([
          0x33 / 255,
          0x66 / 255,
          0x99 / 255,
          1,
        ]);
      },
    },
    {
      field: "the vertical scale",
      act: async (started: Started) => {
        started.deliver({
          type: "stateChanged",
          name: "verticalScale",
          value: -12,
        });
        await settle();
      },
      check: (view: TraceViewMessage) => {
        expect(view.verticalScaleDb).toBe(-12);
      },
    },
    // The grid the page would draw: a Density sets both steps.
    {
      field: "the grid's time and level steps, from one Density",
      act: async (started: Started) => {
        started.deliver({
          type: "stateChanged",
          name: "gridDensity",
          value: "fine",
        });
        await settle();
      },
      check: (view: TraceViewMessage) => {
        expect(view.gridChoice.time).toBe("fine");
        expect(view.gridChoice.level).toBe("fine");
      },
    },
    // Each type away from the default, and the Beat division.
    ...(
      [
        ...Object.keys(GridType)
          .filter((type) => type !== "grid")
          .map((type) => ["gridType", "type", type] as const),
        ["beatDivision", "division", "triplets"],
      ] as const
    ).map(([name, part, value]) => ({
      field: `the grid's ${part}, ${value}`,
      act: async (started: Started) => {
        started.deliver({ type: "stateChanged", name, value });
        await settle();
      },
      check: (view: TraceViewMessage) => {
        expect(view.gridChoice[part]).toBe(value);
      },
    })),
    {
      field: "the grid, kept on a switch of time base",
      act: async (started: Started) => {
        started.deliver({
          type: "stateChanged",
          name: "gridDensity",
          value: "coarse",
        });
        await settle();
        await inTimeBase("Trig");
      },
      check: (view: TraceViewMessage, before: TraceViewMessage) => {
        expect(before.gridChoice.time).toBe("medium");
        expect(view.gridChoice.time).toBe("coarse");
        expect(view.gridChoice.level).toBe("coarse");
      },
    },
    {
      // No size changes, so no resize event comes: the page's watch on the ratio must send it.
      field: "the line width, on a move to a display of another pixel ratio",
      act: async () => {
        const ratio = window.devicePixelRatio * 2;
        Object.defineProperty(window, "devicePixelRatio", {
          configurable: true,
          get: () => ratio,
        });
        for (const changed of ratioWatchers.splice(0)) {
          changed();
        }
        await settle();
      },
      check: (view: TraceViewMessage, before: TraceViewMessage) => {
        expect(view.lineWidth).toBeCloseTo(before.lineWidth * 2);
      },
    },
  ])("$field sends a new traceView", async ({ act, check }) => {
    watchRatio();
    const started = await startNative();
    const before = traceViews(started.sent);
    await act(started);
    await settle();
    const sent = traceViews(started.sent);
    expect(sent.length).toBeGreaterThan(before.length);
    const last = sent.at(-1);
    const first = before.at(-1);
    expect(last).toBeDefined();
    expect(first).toBeDefined();
    if (last !== undefined && first !== undefined) {
      check(last, first);
    }
  });
});

// A lane with no colour from the host takes the palette's colour for its place in the list of
// tracks, in the labels and in the traces alike: when a new list moves the places, the editor is
// told the new colours.
test("a new list of tracks that moves two uncoloured lanes sends their new colours", async () => {
  const started = await startNative();
  const track = (id: number, own = false) => ({
    id,
    name: "",
    colour: null,
    own,
    instance: 0,
    shown: true,
  });
  const lane = ({
    id,
    name,
    colour,
    own,
    instance,
  }: ReturnType<typeof track>) => ({
    id,
    name,
    colour,
    own,
    instance,
  });
  const coloursOf = () =>
    traceViews(started.sent)
      .at(-1)
      ?.laneSets.find((entry) => entry.laneSet === 41)
      ?.lanes.map((each) => rgbOf(each.colour));
  const palette = (place: number) => {
    const colour = fallbackPalette[place] ?? 0;
    return [(colour >> 16) & 0xff, (colour >> 8) & 0xff, colour & 0xff];
  };
  started.deliver({
    type: "tracks",
    tracks: [track(1, true), track(7), track(8)],
  });
  started.deliver({
    type: "lanes",
    laneSet: 41,
    lanes: [lane(track(7)), lane(track(8))],
  });
  await expect.poll(coloursOf).toEqual([palette(1), palette(2)]);
  // The host's tracks reordered: the two lanes change places in the list.
  started.deliver({
    type: "tracks",
    tracks: [track(8), track(1, true), track(7)],
  });
  await expect.poll(coloursOf).toEqual([palette(2), palette(0)]);
});

// While Normal mode waits for a trigger, no frame comes to carry it: the page alone tells the
// editor to draw the last trace dimmed, and to draw it at full strength again once frames resume.
// A frame with no views and no lanes (No tempo, until the host plays) is laid out in one lane per
// view shown, stacked; the editor's grid takes that count from the page. It follows the settings,
// not the last frame: a mono track's frames carry L alone while L and R are shown.
test("tells the editor the lanes of a frame that carries none, from the views shown", async () => {
  const started = await startApp({ nativeTraces: true, inputChannels: 1 });
  await settle();
  await expect.poll(() => window.orizonDebug?.lastFrame?.views.size).toBe(1);
  const latest = () => traceViews(started.sent).at(-1);
  expect(choice("layout", "Stack").getAttribute("aria-pressed")).toBe("true");
  expect(latest()?.emptyFrameLanes).toBe(2);
  // As the engine confirms a change of the views shown.
  started.deliver({
    type: "stateChanged",
    name: "channelViews",
    value: ["left", "right", "mid"],
  });
  await expect.poll(() => latest()?.emptyFrameLanes).toBe(3);
  await press(choice("layout", "Overlay"));
  await expect.poll(() => latest()?.emptyFrameLanes).toBe(1);
});

test("waiting for a trigger tells the editor to dim the traces, and the next frame to stop", async () => {
  const started = await startNative();
  // The trigger applies in Seconds.
  await inTimeBase("Trig");
  await press(choice("mode", "Normal"));
  await settle();
  started.holdFrames(true);
  await expect.poll(chips, { timeout: 3000 }).toContain("Waiting");
  await expect
    .poll(() => traceViews(started.sent).at(-1)?.dim, { timeout: 3000 })
    .toBe(true);
  // A triggered frame ends the wait, with nothing else changed.
  started.holdFrames(false);
  await expect
    .poll(() => traceViews(started.sent).at(-1)?.dim, { timeout: 3000 })
    .toBe(false);
  await press(choice("mode", "Auto"));
});

describe("native traces: native graphics lost", () => {
  test("a snapshot saying so shows what to do", async () => {
    const started = await startApp();
    snapshot(started, { nativeTraces: true, nativeGraphicsLost: true });
    await settle();
    expect(shownText()).toBe(graphicsMessages.lost);
  });

  test("the message saying so shows what to do, and nothing clears it", async () => {
    const started = await startNative();
    expect(shownText()).toBeUndefined();
    started.deliver({ type: "nativeGraphicsLost" });
    await settle();
    expect(shownText()).toBe(graphicsMessages.lost);
    snapshot(started, { nativeTraces: true, nativeGraphicsLost: false });
    await settle();
    expect(shownText()).toBe(graphicsMessages.lost);
  });

  test("an engine error outranks it, and the lost text returns when the error clears", async () => {
    const started = await startNative();
    started.deliver({ type: "nativeGraphicsLost" });
    started.deliver({ type: "error", code: "protocolMismatch", message: "" });
    await settle();
    expect(shownText()).not.toBe(graphicsMessages.lost);
    snapshot(started, { nativeTraces: true });
    await settle();
    expect(shownText()).toBe(graphicsMessages.lost);
  });

  test("native drawing lost during an engine error leaves the error shown", async () => {
    const started = await startNative();
    started.deliver({ type: "error", code: "protocolMismatch", message: "" });
    await settle();
    const error = shownText();
    expect(error).toBeDefined();
    expect(error).not.toBe(graphicsMessages.lost);
    started.deliver({ type: "nativeGraphicsLost" });
    await settle();
    expect(shownText()).toBe(error);
  });

  test("a snapshot without the field leaves the page's own messages alone", async () => {
    const started = await startApp();
    await settle();
    expect(shownText()).toBeUndefined();
    snapshot(started, {});
    await settle();
    expect(shownText()).toBeUndefined();
  });
});
