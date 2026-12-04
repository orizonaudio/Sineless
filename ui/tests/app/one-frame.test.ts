// One frame alone brings the page up to date. Where the editor draws the traces (macOS) it hands
// the page a frame only when the frame differs in something the page shows, and otherwise one per
// readout interval, so nothing on the page may wait for a second frame: the labels, the marker,
// the trigger line, the lanes and the controls that follow the frame all show it at once.
import { describe, expect, test } from "vitest";

import { timeLabels as axisTimeLabels } from "../../src/view/axis-labels.ts";
import { fullView } from "../../src/view/zoom.ts";
import {
  byId,
  frame as animationFrame,
  freezeLabel,
  settle,
  startApp,
  type Started,
} from "./harness.ts";

type Options = NonNullable<Parameters<typeof startApp>[0]>;
type Settings = Record<string, string | number | readonly string[]>;

function ask(app: Started, settings: Settings): void {
  for (const [name, value] of Object.entries(settings)) {
    app.transport.send({ type: "setSetting", name, value });
  }
}

// The page's requests for frames held, then `change`, then one frame let through and the next
// request held again: what the page shows afterwards, it shows from that frame.
async function afterOneFrame(
  app: Started,
  change: () => void,
  shows: () => void,
): Promise<void> {
  await settle();
  app.holdFrames(true);
  try {
    // The frame on its way when the hold began, and its draw.
    await new Promise((resolve) => setTimeout(resolve, 150));
    change();
    await new Promise((resolve) => setTimeout(resolve, 150));
    const frames = window.orizonDebug?.frameCount ?? 0;
    app.holdFrames(false);
    app.holdFrames(true);
    await expect.poll(() => window.orizonDebug?.frameCount).toBe(frames + 1);
    // Its draw, and one tick more.
    await animationFrame();
    await animationFrame();
    shows();
    expect(window.orizonDebug?.frameCount).toBe(frames + 1);
  } finally {
    app.holdFrames(false);
  }
}

const labelsOf = (selector: (label: HTMLElement) => boolean) =>
  [...byId("labels").querySelectorAll<HTMLElement>(".axis-label")]
    .filter(selector)
    .map((label) => label.firstChild?.textContent ?? "");
const timeLabels = () => labelsOf((label) => label.style.bottom !== "");
const levelLabels = () => labelsOf((label) => label.style.top !== "");
const laneNames = () =>
  [
    ...byId("lane-labels").querySelectorAll<HTMLElement>(".lane-label > span"),
  ].map((chip) => chip.textContent);
const levelCursorLines = () => byId("level-cursor-lines").children.length;
const marker = () => byId("trigger-marker");
const line = () => byId("trigger-line");
const row = (id: string) =>
  [...byId(id).querySelectorAll("button")]
    .filter((button) => !button.disabled)
    .map((button) => button.textContent);

// The time labels the latest frame asks for, as the axis writes them.
function frameTimeLabels(): string[] {
  const frame = window.orizonDebug?.lastFrame;
  expect(frame).toBeDefined();
  return frame === undefined
    ? []
    : axisTimeLabels(
        frame.spanSeconds,
        frame.freeRunning,
        fullView,
        frame.triggerPosition ?? Number.NaN,
      ).map((label) => label.text);
}

describe.each([
  ["the page draws the traces", {}],
  ["the editor draws the traces", { nativeTraces: true }],
] as const)("one frame alone, where %s", (_, world: Options) => {
  async function start(
    settings: Settings = {},
    options: Options = {},
  ): Promise<Started> {
    const app = await startApp({ ...world, ...options });
    ask(app, {
      timeBase: "trigger",
      displayMode: "single",
      viewLayout: "stacked",
      channelViews: ["left", "right"],
      ...settings,
    });
    await settle();
    return app;
  }

  test("a freeze shows on the Freeze button, and the thaw after it", async () => {
    const app = await start();
    expect(freezeLabel()).toBe("Freeze");
    await afterOneFrame(
      app,
      () => {
        byId("freeze").click();
      },
      () => {
        expect(freezeLabel()).toBe("Frozen");
        expect(byId("freeze").getAttribute("aria-pressed")).toBe("true");
      },
    );
    await afterOneFrame(
      app,
      () => {
        byId("freeze").click();
      },
      () => {
        expect(freezeLabel()).toBe("Freeze");
        expect(byId("freeze").getAttribute("aria-pressed")).toBe("false");
      },
    );
  });

  test.each(["live", "frozen"])(
    "Free counts the time labels back and hides the marker and the trigger line, %s",
    async (state) => {
      const app = await start();
      if (state === "frozen") {
        byId("freeze").click();
        await expect.poll(freezeLabel).toBe("Frozen");
      }
      expect(marker().hidden).toBe(false);
      await afterOneFrame(
        app,
        () => {
          ask(app, { timeBase: "free" });
        },
        () => {
          expect(window.orizonDebug?.lastFrame?.freeRunning).toBe(true);
          expect(timeLabels()).toEqual(frameTimeLabels());
          expect(timeLabels().every((text) => text.startsWith("−"))).toBe(true);
          expect(marker().hidden).toBe(true);
          expect(line().hidden).toBe(true);
        },
      );
    },
  );

  test.each(["live", "frozen"])(
    "a new Position moves the trigger line and the time labels' zero, %s",
    async (state) => {
      const app = await start({ triggerPosition: 0.5 });
      if (state === "frozen") {
        byId("freeze").click();
        await expect.poll(freezeLabel).toBe("Frozen");
      }
      await expect.poll(() => line().style.left).toBe("50%");
      const before = timeLabels();
      await afterOneFrame(
        app,
        () => {
          ask(app, { triggerPosition: 0.25 });
        },
        () => {
          expect(window.orizonDebug?.lastFrame?.triggerPosition).toBe(0.25);
          expect(line().style.left).toBe("25%");
          expect(timeLabels()).toEqual(frameTimeLabels());
          expect(timeLabels()).not.toEqual(before);
        },
      );
    },
  );

  test.each(["stacked", "overlaid"])(
    "Multi shows its lanes: the lane labels, the level labels and the level cursors, %s",
    async (viewLayout) => {
      const app = await start({ viewLayout });
      byId("level-cursors").click();
      const single = {
        names: laneNames(),
        levels: levelLabels(),
        lines: levelCursorLines(),
        grid: (byId("grid") as HTMLCanvasElement).toDataURL(),
      };
      await afterOneFrame(
        app,
        () => {
          ask(app, { displayMode: "multi" });
        },
        () => {
          const lanes = window.orizonDebug?.lastFrame?.lanes.length ?? 0;
          expect(lanes).toBeGreaterThan(2);
          expect(laneNames()).toHaveLength(lanes);
          expect(laneNames()).not.toEqual(single.names);
          if (viewLayout === "stacked") {
            expect(levelCursorLines()).toBe(2 * lanes);
            expect(levelLabels().length).toBeGreaterThan(single.levels.length);
            if (world.nativeTraces !== true) {
              expect((byId("grid") as HTMLCanvasElement).toDataURL()).not.toBe(
                single.grid,
              );
            }
          } else {
            expect(levelCursorLines()).toBe(single.lines);
          }
        },
      );
    },
  );

  test("a track turned mono shows Left alone: the labels, the Measure row and the Source row", async () => {
    const app = await start();
    await expect.poll(laneNames).toEqual(["Left", "Right"]);
    expect(row("readout-source")).toEqual(["L", "R"]);
    expect(row("source")).toEqual(["L", "R"]);
    await afterOneFrame(
      app,
      () => {
        app.transport.changeChannels(1);
      },
      () => {
        expect(laneNames()).toEqual(["Left"]);
        expect(row("readout-source")).toEqual(["L"]);
        expect(row("source")).toEqual(["L"]);
        expect(byId("views-shown").textContent).toBe("1 of 4");
      },
    );
  });

  test("a span longer than the capture keeps labels the time it shows", async () => {
    const app = await start({ triggerSpan: 0.1 }, { keptSeconds: 0.5 });
    const before = timeLabels();
    await afterOneFrame(
      app,
      () => {
        ask(app, { triggerSpan: 1 });
      },
      () => {
        expect(window.orizonDebug?.lastFrame?.spanSeconds).toBeCloseTo(0.5);
        expect(timeLabels()).toEqual(frameTimeLabels());
        expect(timeLabels()).not.toEqual(before);
      },
    );
  });

  // Beats on an instance the host has not played through yet: there is no tempo, so no time is
  // placed. The seconds of the time base before must not stay under a sweep that has none.
  test("Beats before the host has a tempo labels no times", async () => {
    const app = await start({}, { hostTempo: false });
    expect(timeLabels().length).toBeGreaterThan(0);
    await afterOneFrame(
      app,
      () => {
        ask(app, { timeBase: "beats" });
      },
      () => {
        expect(window.orizonDebug?.lastFrame?.noTempo).toBe(true);
        expect(timeLabels()).toEqual([]);
      },
    );
  });
});
