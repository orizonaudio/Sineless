// A picture that is held still follows the controls at once. While Normal waits for a trigger no
// frame comes, maybe for good, and a frozen picture's frames may be few: what a control changes on
// the screen (the labels, the grid, the marker, the cursors, Compare's note and readouts) shows
// with the setting, as the host or the user changed it, not with whatever frame comes next.
import { describe, expect, test, vi } from "vitest";

import type { SettingValue } from "../../../protocol/src/messages.ts";
import { settingNames } from "../../../protocol/src/setting-values.ts";
import type { SettingName } from "../../../protocol/src/settings.ts";
import { mockTracks } from "../../src/bridge/mock-transport.ts";
import { TraceRenderer } from "../../src/render/trace-renderer.ts";
import { laneReadout } from "./compare-readout.ts";
import {
  beforeApp,
  byId,
  chips,
  settle,
  startApp,
  startBeforeFrames,
  type Started,
} from "./harness.ts";

type Settings = Partial<Record<SettingName, SettingValue>>;

// Trig, Normal (the engine sends a frame only when something triggers), with `settings` as a
// session restored with them would have them.
async function startTriggered(
  settings: Settings = {},
  options: Parameters<typeof startApp>[0] = {},
): Promise<Started> {
  const app = await startApp(options);
  for (const [name, value] of Object.entries({
    timeBase: "trigger",
    triggerMode: "normal",
    ...settings,
  })) {
    app.transport.send({ type: "setSetting", name, value });
  }
  await settle();
  return app;
}

// Nothing triggers any more: runs `held` once the page says it waits, with no frame coming.
async function whileWaiting(
  app: Started,
  held: () => Promise<void> | void,
): Promise<void> {
  await settle();
  app.holdFrames(true);
  try {
    await expect.poll(chips, { timeout: 3000 }).toContain("Waiting");
    await held();
  } finally {
    app.holdFrames(false);
  }
}

// The engine reporting a setting's new value, as after a host's automation or an undo: the page
// shows it in the same step.
function hostSets(app: Started, name: SettingName, value: SettingValue): void {
  app.deliver({ type: "stateChanged", name, value });
}

const note = () =>
  byId("lane-labels").querySelector(".compare-note")?.textContent ?? null;
const laneLabels = () => [
  ...byId("lane-labels").querySelectorAll<HTMLElement>(".lane-label"),
];
const lastChip = () =>
  [
    ...byId("lane-labels").querySelectorAll<HTMLElement>(".lane-label > span"),
  ].at(-1);

// The mock's other tracks, by the ids its tracks message gives them.
const bass = 2;
const hats = 3; // No name and no colour from the host.
const secondKick = 4;

describe.each(["stacked", "overlaid"])("held, %s", (viewLayout) => {
  // Multi showing this track and `others`.
  async function inMulti(
    others: readonly number[],
    settings: Settings = {},
    options: Parameters<typeof startApp>[0] = {},
  ): Promise<Started> {
    const app = await startTriggered(
      { displayMode: "multi", viewLayout, ...settings },
      options,
    );
    app.transport.send({ type: "showTracks", ids: others });
    await expect
      .poll(() => window.orizonDebug?.lastFrame?.lanes.length)
      .toBe(1 + others.length + (settings.compare === "on" ? 1 : 0));
    await expect.poll(() => laneLabels().length).toBeGreaterThan(0);
    return app;
  }

  test("Compare's note for a track shown alone comes with the switch and leaves with it", async () => {
    const app = await inMulti([]);
    await whileWaiting(app, () => {
      expect(note()).toBeNull();
      hostSets(app, "compare", "on");
      expect(note()).toContain("No other track to compare with");
      hostSets(app, "compare", "off");
      expect(note()).toBeNull();
    });
  });

  test("Labels Off hides the lane labels and On shows them again", async () => {
    const app = await inMulti([bass]);
    await whileWaiting(app, () => {
      const shown = laneLabels().map((label) => label.textContent);
      expect(shown.length).toBeGreaterThan(0);
      hostSets(app, "laneLabels", "off");
      expect(laneLabels()).toHaveLength(0);
      hostSets(app, "laneLabels", "on");
      expect(laneLabels().map((label) => label.textContent)).toEqual(shown);
    });
  });

  test("Align lights and dims on the difference's label as the host switches it", async () => {
    const app = await inMulti([bass], {
      compare: "on",
      compareLane: "difference",
    });
    const lit = () =>
      lastChip()?.querySelector(".align")?.getAttribute("aria-pressed");
    await expect.poll(lit).toBe("true");
    await whileWaiting(app, () => {
      hostSets(app, "align", "off");
      expect(lit()).toBe("false");
      hostSets(app, "align", "on");
      expect(lit()).toBe("true");
    });
  });

  // New labels come empty: their readouts are filled in the step that makes them, so a figure
  // never blanks under the pointer that just clicked beside it.
  test.each(["sum", "difference"])(
    "Compare's readouts hold their values through a rebuild of the labels, the %s",
    async (compareLane) => {
      const app = await inMulti(
        [bass, secondKick],
        { compare: "on", compareLane },
        { brokenSamples: 3 },
      );
      const control = compareLane === "sum" ? ".preview-fix" : ".align";
      const read = () => ({
        figure: lastChip()?.querySelector(".lane-readout")?.textContent,
        bass: laneReadout("Bass"),
        kick: laneReadout("Kick 2"),
        marked: byId("lane-labels").querySelectorAll(
          ".lane-label > span.invalid",
        ).length,
      });
      await expect.poll(() => lastChip()?.querySelector(control)).toBeTruthy();
      await expect.poll(() => read().figure).toBeTruthy();
      await expect.poll(() => read().marked).toBeGreaterThan(0);
      await whileWaiting(app, () => {
        const before = read();
        expect(before.bass).not.toBe("");
        expect(before.kick).not.toBe("");
        const old = lastChip();
        if (compareLane === "sum") {
          // A click, read in the same step as it lands. The sum's figure is the fix's gain from
          // then on: a value, whichever.
          lastChip()?.querySelector<HTMLElement>(control)?.click();
          expect(
            lastChip()?.querySelector(control)?.getAttribute("aria-pressed"),
          ).toBe("true");
          expect(read().figure).toBeTruthy();
          expect({ ...read(), figure: "" }).toEqual({ ...before, figure: "" });
        } else {
          hostSets(app, "align", "off");
          expect(read()).toEqual(before);
        }
        // The labels were made again, not kept.
        expect(lastChip()).not.toBe(old);
        const rebuilt = read();
        hostSets(app, "laneLabels", "off");
        hostSets(app, "laneLabels", "on");
        expect(read()).toEqual(rebuilt);
      });
    },
  );
});

// ----- Every setting, on a held picture -----

const marker = () => byId("trigger-marker");
const levelLabels = () =>
  [...byId("labels").querySelectorAll<HTMLElement>(".axis-label")].filter(
    (label) => label.style.top !== "",
  );

// What a user sees of each picture, as text: two readings differ when the picture does.
const pictures = {
  levelLabels: () =>
    levelLabels()
      .map((label) => `${label.textContent} at ${label.style.top}`)
      .join(", "),
  gridLines: () => (byId("grid") as HTMLCanvasElement).toDataURL(),
  laneLabels: () =>
    laneLabels()
      .map((label) => `${label.textContent} at ${label.style.top}`)
      .join(", "),
  levelCursors: () =>
    [...byId("level-cursor-lines").querySelectorAll<HTMLElement>("div")]
      .map((line) => (line.hidden ? "hidden" : line.style.top))
      .join(", "),
  triggerMarker: () => (marker().hidden ? "hidden" : marker().style.top),
  triggerLine: () => (byId("trigger-line").hidden ? "hidden" : "shown"),
  cornerReadout: () =>
    byId("cursor-readout").hidden ? "hidden" : byId("cursor-readout").innerText,
} as const;
type Picture = keyof typeof pictures | "tracesDrawn";
// Each picture as a test names it.
const said: Record<Picture, string> = {
  levelLabels: "the level labels",
  gridLines: "the grid's lines",
  laneLabels: "the lane labels",
  levelCursors: "the level cursors",
  triggerMarker: "the trigger level marker",
  triggerLine: "the trigger line",
  cornerReadout: "the corner readout",
  tracesDrawn: "the traces, drawn again",
};

// For each setting of the protocol's table: a value other than the one shown, and the pictures
// that follow it at once on a held Single picture of Left and Right, overlaid, with the level
// and time cursors on. A setting with none changes what the engine sends, so its picture comes
// with the engine's next frame, or it changes a control alone. A new setting is classified here.
const follows: Record<SettingName, readonly [SettingValue, ...Picture[]]> = {
  triggerSpan: [0.05],
  freeSpan: [2],
  verticalScale: [
    -12,
    "levelLabels",
    "levelCursors",
    "triggerMarker",
    "tracesDrawn",
  ],
  channelViews: [["left"]],
  viewLayout: [
    "stacked",
    "levelLabels",
    "laneLabels",
    "levelCursors",
    "triggerMarker",
    "tracesDrawn",
  ],
  traceShape: ["filled", "tracesDrawn"],
  triggerMode: ["auto"],
  triggerSource: ["right"],
  readoutSource: ["right"],
  triggerSlope: ["falling"],
  triggerLevel: [-0.5, "triggerMarker"],
  triggerHysteresis: [0.1],
  triggerHoldOff: [0.01],
  triggerPosition: [0.25],
  timeBase: ["beats", "triggerMarker", "triggerLine"],
  beatSpan: ["twoBars"],
  autoFreeze: ["off"],
  displayMode: ["multi"],
  compare: ["on"],
  compareLane: ["difference"],
  align: ["off"],
  laneLabels: ["off", "laneLabels"],
  laneChannel: ["left"],
  hoverReadout: ["on"],
  meter: ["on", "cornerReadout"],
  concertPitch: [415, "cornerReadout"],
  gridType: ["none", "levelLabels", "gridLines"],
  gridDensity: ["fine", "gridLines"],
  beatDivision: ["triplets"],
};

describe("a held picture follows each setting at once", () => {
  let app: Started;
  let draws = 0;

  beforeApp(async () => {
    // A span short enough that the time cursors measure a pitch, and a trigger level off zero,
    // so that the marker moves with the scale.
    app = await startTriggered({
      viewLayout: "overlaid",
      channelViews: ["left", "right"],
      triggerSpan: 0.01,
      triggerLevel: 0.25,
    });
    for (const id of ["level-cursors", "time-cursors"]) {
      byId(id).click();
    }
    const draw = Object.getOwnPropertyDescriptor(
      TraceRenderer.prototype,
      "draw",
    )?.value as (this: TraceRenderer, ...rest: unknown[]) => void;
    vi.spyOn(TraceRenderer.prototype, "draw").mockImplementation(function (
      this: TraceRenderer,
      ...rest: unknown[]
    ) {
      draws++;
      draw.apply(this, rest);
    });
  });

  test.each(
    settingNames
      .filter((name) => follows[name].length > 1)
      .map(
        (name) =>
          [
            name,
            (follows[name].slice(1) as Picture[])
              .map((picture) => said[picture])
              .join(", "),
          ] as const,
      ),
  )("%s: %s", async (name) => {
    const [value, ...changed] = follows[name];
    const shown = (
      app.transport.lastSnapshot() as unknown as {
        settings: Record<SettingName, SettingValue>;
      }
    ).settings[name];
    await whileWaiting(app, async () => {
      // The dimmed picture of the wait is drawn; nothing draws after it.
      await new Promise((resolve) => setTimeout(resolve, 200));
      const drawn = draws;
      const before = Object.fromEntries(
        Object.entries(pictures).map(([picture, read]) => [picture, read()]),
      );
      hostSets(app, name, value);
      try {
        for (const picture of changed) {
          if (picture !== "tracesDrawn") {
            expect(pictures[picture](), said[picture]).not.toBe(
              before[picture],
            );
          }
        }
        if (changed.includes("tracesDrawn")) {
          await expect.poll(() => draws).toBeGreaterThan(drawn);
        }
      } finally {
        hostSets(app, name, shown);
      }
    });
  });

  // The view is the user's, not a setting. Zoomed with the frames held, the picture on screen is
  // drawn into the new view at once: the frame the engine makes for it may be long in coming.
  test("a zoom: the traces, drawn again", async () => {
    await whileWaiting(app, async () => {
      await new Promise((resolve) => setTimeout(resolve, 200));
      const drawn = draws;
      const trace = byId("trace");
      const box = trace.getBoundingClientRect();
      trace.dispatchEvent(
        new WheelEvent("wheel", {
          deltaY: -400,
          metaKey: true,
          clientX: box.left + box.width / 2,
          clientY: box.top + box.height / 2,
          bubbles: true,
          cancelable: true,
        }),
      );
      await expect.poll(() => draws).toBeGreaterThan(drawn);
    });
  });

  // Before the engine's first frame the screen is laid out for the views asked for.
  test("channelViews, before any frame: the lanes of the empty screen", async () => {
    const early = await startBeforeFrames();
    hostSets(early, "viewLayout", "stacked");
    hostSets(early, "channelViews", ["left", "right"]);
    const two = pictures.levelLabels();
    hostSets(early, "channelViews", ["left", "right", "mid"]);
    expect(pictures.levelLabels()).not.toBe(two);
    hostSets(early, "channelViews", ["left", "right"]);
    expect(pictures.levelLabels()).toBe(two);
  });

  // A track the host gives no colour takes its place's in the list of tracks: a new list that
  // moves it recolours its lane. With the frames held, the traces are drawn again with the
  // labels, in the new colour, not at whatever frame comes next.
  test("a new list of tracks that moves an uncoloured track: the traces, drawn again", async () => {
    const multi = await startTriggered({ displayMode: "multi" });
    multi.transport.send({ type: "showTracks", ids: [bass, hats] });
    await expect
      .poll(() => window.orizonDebug?.lastFrame?.lanes.length)
      .toBe(3);
    const tracks = mockTracks.map(({ id, name, colour, own }) => ({
      id,
      name,
      colour,
      own,
      instance: 0,
      shown: own || id === bass || id === hats,
    }));
    await whileWaiting(multi, async () => {
      await new Promise((resolve) => setTimeout(resolve, 200));
      const drawn = draws;
      multi.deliver({
        type: "tracks",
        tracks: [
          ...tracks.filter((track) => track.id === hats),
          ...tracks.filter((track) => track.id !== hats),
        ],
      });
      await expect.poll(() => draws).toBeGreaterThan(drawn);
    });
  });
});
