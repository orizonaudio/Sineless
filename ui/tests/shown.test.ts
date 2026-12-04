import { describe, expect, test } from "vitest";

import {
  ChannelView,
  CompareLane,
  FrameMode,
  TimeBase,
  ViewLayout,
} from "../../protocol/src/enums.ts";
import type { Frame } from "../../protocol/src/frame-decoder.ts";
import { frameHeader } from "../../protocol/src/frame.ts";
import { screenLanes, traceLanes } from "../src/render/trace-geometry.ts";
import type { TimeBaseName } from "../src/view/grid-settings.ts";
import { LaneSets } from "../src/view/lane-sets.ts";
import {
  readoutView,
  viewOrder,
  type ViewName,
} from "../src/view/screen-state.ts";
import { shownOf, type Asked } from "../src/view/shown.ts";

const samples = new Float32Array(4);

function frameOf(extra: Partial<Frame> = {}): Frame {
  return {
    mode: FrameMode.raw,
    triggered: true,
    frozen: false,
    freeRunning: false,
    pointCount: samples.length,
    startFraction: 0,
    peak: 0,
    rms: 0,
    truePeak: Number.NaN,
    dcOffset: Number.NaN,
    loudness: Number.NaN,
    correlation: Number.NaN,
    synced: false,
    limited: false,
    partial: false,
    noTempo: false,
    cursor: undefined,
    cycleStart: 0,
    cycleSeconds: 0,
    panReach: 0,
    invalidSamples: 0,
    invalidLanes: 0,
    sampleRate: 48000,
    spanSeconds: 0.25,
    readoutView: ChannelView.left,
    triggerView: ChannelView.left,
    triggerPosition: 0.5,
    spanQuarterNotes: 0,
    barQuarterNotes: 4,
    viewStart: 0,
    viewEnd: 1,
    visibleSamples: 12000,
    pointsPerSample: 1,
    views: new Map(),
    lanes: [],
    laneSet: 0,
    comparison: undefined,
    ...extra,
  };
}

const viewsOf = (names: readonly ViewName[]) =>
  new Map(names.map((name) => [ChannelView[name], samples]));
const comparisonOf = (lane: CompareLane) => ({
  lane,
  sumGain: 0,
  fixedGain: 0,
  nullDepth: 0,
  matches: [],
});

function askedOf(extra: Partial<Asked> = {}): Asked {
  return {
    channelViews: ["left", "right"],
    triggerSource: "mid",
    timeBase: "trigger",
    triggerSpan: 1,
    freeSpan: 4,
    triggerPosition: 0.3,
    viewLayout: ViewLayout.stacked,
    ...extra,
  };
}

// A lane set for every count the cases draw, this track second where there are two or more.
function laneSetsOf(): LaneSets {
  const sets = new LaneSets();
  for (const count of [1, 3]) {
    sets.describe(
      10 + count,
      Array.from({ length: count }, (_, index) => ({
        id: index + 1,
        name: `Track ${String(index + 1)}`,
        colour: 0x102030 + index,
        own: index === Math.min(1, count - 1),
        instance: 0,
      })),
    );
  }
  return sets;
}

// The frames a session shows: none yet; Single's, of a stereo track's views and of a mono
// track's one; Multi's, with lanes, with Compare's lane of either kind; and Single's or Multi's
// with no tempo, which draw nothing.
const frames: readonly (readonly [string, Frame | undefined])[] = [
  ["no frame yet", undefined],
  [
    "a Single frame of Left and Side",
    frameOf({ views: viewsOf(["side", "left"]) }),
  ],
  [
    "a mono track's Single frame",
    frameOf({ views: viewsOf(["left"]), readoutView: ChannelView.left }),
  ],
  [
    "a Single frame with no tempo",
    frameOf({ synced: true, noTempo: true, triggerPosition: undefined }),
  ],
  ["a Multi frame of one lane", frameOf({ lanes: [samples], laneSet: 11 })],
  [
    "a Multi frame of three lanes",
    frameOf({ lanes: [samples, samples, samples], laneSet: 13 }),
  ],
  [
    "a Multi frame whose lane set has not come",
    frameOf({ lanes: [samples, samples], laneSet: 99 }),
  ],
  [
    "a Multi frame with no tempo",
    frameOf({
      laneSet: 13,
      synced: true,
      noTempo: true,
      triggerPosition: undefined,
    }),
  ],
  ...Object.values(CompareLane).map(
    (lane) =>
      [
        `a Compare frame, lane ${String(lane)}`,
        frameOf({
          lanes: [samples, samples, samples, samples],
          laneSet: 13,
          comparison: comparisonOf(lane),
        }),
      ] as const,
  ),
  [
    "a free-running frame of a limited span",
    frameOf({
      views: viewsOf(["left", "right"]),
      freeRunning: true,
      triggerPosition: undefined,
      spanSeconds: 2.4,
      frozen: true,
      panReach: 7,
    }),
  ],
  [
    "a frame that covers nothing",
    frameOf({ views: viewsOf(["left"]), viewStart: 0.5, viewEnd: 0.5 }),
  ],
];

const settings = Object.values(ViewLayout).flatMap((viewLayout) =>
  (Object.keys(TimeBase) as TimeBaseName[]).flatMap((timeBase) =>
    (
      [["left", "right"], ["left", "right", "mid", "side"], ["side"]] as const
    ).map((channelViews) => askedOf({ viewLayout, timeBase, channelViews })),
  ),
);

// Each answer as the page worked it out before there was one place for it.
describe.each(frames)("%s", (_, frame) => {
  test.each(
    settings.map(
      (asked) =>
        [
          `${asked.viewLayout === ViewLayout.stacked ? "stacked" : "overlaid"}, ${asked.timeBase}, ${asked.channelViews.join("+")} asked for`,
          asked,
        ] as const,
    ),
  )("%s", (_asked, asked) => {
    const laneSets = laneSetsOf();
    const shown = shownOf(frame, laneSets, asked);
    // The views drawn: the frame's, or those asked for until a frame draws some.
    const frameViews = frame?.views;
    const drawn =
      frameViews !== undefined && frameViews.size > 0
        ? viewOrder.filter((name) => frameViews.has(ChannelView[name]))
        : asked.channelViews;
    expect(shown.views).toEqual(drawn);
    let mask = 0;
    for (const view of frame?.views.keys() ?? []) {
      mask |= 1 << view;
    }
    expect(shown.viewsMask).toBe(mask);
    // The lanes of a frame that draws nothing, and the traces the lanes are laid out for.
    const empty =
      asked.viewLayout === ViewLayout.stacked
        ? Math.max(1, asked.channelViews.length)
        : 1;
    expect(shown.emptyLanes).toBe(empty);
    const lanes = frame?.lanes.length ?? 0;
    const views = frame?.views.size ?? 0;
    const count =
      lanes > 0 ? lanes : views > 0 ? Math.max(1, drawn.length) : empty;
    expect(shown.traceCount).toBe(count);
    const compared = frame?.comparison !== undefined;
    expect(shown.compared).toBe(compared);
    expect(shown.compareLane).toBe(frame?.comparison?.lane);
    expect(shown.layout).toBe(asked.viewLayout);
    expect(shown.screenLanes).toEqual(
      screenLanes(count, asked.viewLayout, compared),
    );
    expect(shown.traceLanes).toEqual(
      traceLanes(count, asked.viewLayout, compared),
    );
    // Which kind of frame it is.
    expect(shown.single).toBe(frame !== undefined && frame.laneSet === 0);
    expect(shown.laned).toBe((frame?.lanes.length ?? 0) > 0);
    // The lanes and labels, and this track's among them.
    expect(shown.lanes).toBe(laneSets.lanesOf(frame));
    expect(shown.labels).toBe(laneSets.labelsOf(frame));
    expect(shown.ownLane).toBe(
      Math.max(
        0,
        laneSets.lanesOf(frame).findIndex((style) => style.own),
      ),
    );
    expect(shown.ownStyle).toBe(
      laneSets.lanesOf(frame).find((style) => style.own),
    );
    // The channel read and the view the trigger reads.
    expect(shown.readChannel).toBe(
      frame === undefined || frame.laneSet !== 0
        ? undefined
        : viewOrder[readoutView(frame)],
    );
    expect(shown.triggerView).toBe(
      frame !== undefined && frame.laneSet === 0
        ? viewOrder[frame.triggerView]
        : asked.triggerSource,
    );
    // The frame's states and times.
    expect(shown.frame).toBe(frame);
    expect(shown.freeRunning).toBe(frame?.freeRunning === true);
    expect(shown.synced).toBe(frame?.synced === true);
    expect(shown.noTempo).toBe(frame?.noTempo === true);
    expect(shown.frozen).toBe(frame?.frozen === true);
    expect(shown.panReach).toBe(frame?.panReach ?? 0);
    expect(shown.sampleRate).toBe(frame?.sampleRate ?? 0);
    expect(shown.spanSeconds).toBe(
      frame !== undefined && !frame.synced && frame.spanSeconds > 0
        ? frame.spanSeconds
        : asked.timeBase === "free"
          ? asked.freeSpan
          : asked.triggerSpan,
    );
    expect(shown.samplesSpan).toBe(
      frame === undefined
        ? 0
        : frame.visibleSamples / (frame.viewEnd - frame.viewStart),
    );
    expect(shown.triggerPoint).toBe(
      frame === undefined
        ? asked.triggerPosition
        : (frame.triggerPosition ?? Number.NaN),
    );
  });
});

describe("what a user sees of it", () => {
  test("a mono track draws Left alone whatever was asked for", () => {
    const shown = shownOf(
      frameOf({ views: viewsOf(["left"]) }),
      new LaneSets(),
      askedOf({ channelViews: ["left", "right", "mid", "side"] }),
    );
    expect(shown.views).toEqual(["left"]);
    expect(shown.traceCount).toBe(1);
    expect(shown.labels.map((label) => label.name)).toEqual(["Left"]);
  });

  test("a Multi frame with no tempo reads no channel and draws no lanes, though it is not a Single frame", () => {
    const shown = shownOf(
      frameOf({ laneSet: 13, synced: true, noTempo: true }),
      laneSetsOf(),
      askedOf(),
    );
    expect(shown.readChannel).toBeUndefined();
    expect(shown.single).toBe(false);
    expect(shown.laned).toBe(false);
  });

  test("before any frame the views are those asked for, the trigger reads the source asked for, and the trigger point is the Position", () => {
    const shown = shownOf(
      undefined,
      new LaneSets(),
      askedOf({ channelViews: ["left", "mid"], triggerSource: "mid" }),
    );
    expect(shown.views).toEqual(["left", "mid"]);
    expect(shown.triggerView).toBe("mid");
    expect(shown.triggerPoint).toBe(0.3);
    expect(shown.readChannel).toBeUndefined();
  });

  test("a frame that draws no views is laid out for the views asked for, stacked, and in one lane overlaid", () => {
    const frame = frameOf({ synced: true, noTempo: true });
    const three: Partial<Asked> = { channelViews: ["left", "right", "mid"] };
    expect(
      shownOf(frame, new LaneSets(), askedOf(three)).screenLanes,
    ).toHaveLength(3);
    expect(
      shownOf(
        frame,
        new LaneSets(),
        askedOf({ ...three, viewLayout: ViewLayout.overlaid }),
      ).screenLanes,
    ).toHaveLength(1);
  });

  test("this track's lane is found among a Multi frame's, and is the first where the set names none", () => {
    const sets = laneSetsOf();
    const frame = frameOf({ lanes: [samples, samples, samples], laneSet: 13 });
    expect(shownOf(frame, sets, askedOf()).ownLane).toBe(1);
    expect(shownOf(frame, sets, askedOf()).ownStyle?.name).toBe("Track 2");
    const unknown = frameOf({ lanes: [samples, samples], laneSet: 99 });
    expect(shownOf(unknown, sets, askedOf()).ownLane).toBe(0);
    expect(shownOf(unknown, sets, askedOf()).ownStyle).toBeUndefined();
  });
});

// A frame that changes nothing the lists are made from gets the lists of the frame before, so
// what compares them sees no change; one that changes it gets new ones.
describe("the lists of the frame before", () => {
  const lists = [
    "views",
    "screenLanes",
    "traceLanes",
    "lanes",
    "labels",
  ] as const;
  const first = frameOf({ views: viewsOf(["left", "right"]) });

  test("are given again for a frame that draws the same", () => {
    const sets = laneSetsOf();
    const before = shownOf(first, sets, askedOf());
    const after = shownOf(
      frameOf({ views: viewsOf(["right", "left"]), peak: 0.5 }),
      sets,
      askedOf(),
      before,
    );
    for (const list of lists) {
      expect(after[list], list).toBe(before[list]);
    }
  });

  test("are given again for Multi frames of one lane set", () => {
    const sets = laneSetsOf();
    const lanes = [samples, samples, samples];
    const before = shownOf(frameOf({ lanes, laneSet: 13 }), sets, askedOf());
    const after = shownOf(
      frameOf({ lanes, laneSet: 13, rms: 0.1 }),
      sets,
      askedOf(),
      before,
    );
    for (const list of lists) {
      expect(after[list], list).toBe(before[list]);
    }
  });

  test.each([
    [
      "a view more drawn",
      frameOf({ views: viewsOf(["left", "right", "mid"]) }),
      askedOf(),
      ["views", "screenLanes", "traceLanes", "labels"],
    ],
    [
      "the other layout",
      first,
      askedOf({ viewLayout: ViewLayout.overlaid }),
      ["screenLanes", "traceLanes"],
    ],
    [
      "lanes in place of views",
      frameOf({ lanes: [samples, samples, samples], laneSet: 13 }),
      askedOf(),
      ["screenLanes", "traceLanes", "lanes", "labels"],
    ],
  ] as const)("are new ones with %s", (_, frame, asked, changed) => {
    const sets = laneSetsOf();
    const before = shownOf(first, sets, askedOf());
    const after = shownOf(frame, sets, asked, before);
    for (const list of lists) {
      if ((changed as readonly string[]).includes(list)) {
        expect(after[list], list).not.toBe(before[list]);
      } else {
        expect(after[list], list).toBe(before[list]);
      }
    }
  });
});

// The two header fields that move with every frame (protocol/src/frame.ts) reach nothing here
// but the frame itself: what follows this answer must not follow them.
test.each(
  frameHeader.fields
    .filter((field) => field.everyFrame)
    .map((field) => field.name),
)("a frame that differs in %s alone says the same", (field) => {
  expect(field in frameOf()).toBe(true);
  const sets = laneSetsOf();
  const first = frameOf({
    views: viewsOf(["left", "right"]),
    synced: true,
    cursor: 0.25,
    startFraction: 0.25,
  });
  const second = { ...first, [field]: 0.75 };
  const before = shownOf(first, sets, askedOf());
  const after = shownOf(second, sets, askedOf(), before);
  expect({ ...after, frame: undefined }).toEqual({
    ...before,
    frame: undefined,
  });
});
