import { describe, expect, test } from "vitest";

import {
  ChannelView,
  CompareLane,
  FrameMode,
  ViewLayout,
} from "../../protocol/src/enums.ts";
import type { Frame } from "../../protocol/src/frame-decoder.ts";
import { frameHeader } from "../../protocol/src/frame.ts";
import { LaneSets } from "../src/view/lane-sets.ts";
import type { ViewName } from "../src/view/screen-state.ts";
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
    gridColumn: undefined,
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

  test("a Multi frame with no tempo reads no channel and names no lanes, though it is not a Single frame", () => {
    const shown = shownOf(
      frameOf({ laneSet: 13, synced: true, noTempo: true }),
      laneSetsOf(),
      askedOf(),
    );
    expect(shown.readChannel).toBeUndefined();
    expect(shown.lanes).toEqual([]);
    expect(shown.labels).toEqual([]);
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

  test("a frame's views are drawn in the views' order, whatever order it holds them in", () => {
    const shown = shownOf(
      frameOf({ views: viewsOf(["side", "left"]) }),
      new LaneSets(),
      askedOf(),
    );
    expect(shown.views).toEqual(["left", "side"]);
    expect(shown.traceCount).toBe(2);
    expect(shown.labels.map((label) => label.name)).toEqual(["Left", "Side"]);
  });

  test("a Multi frame draws a lane for each track, named by its lane set, and Compare's lane after them", () => {
    const sets = laneSetsOf();
    const lanes = [samples, samples, samples];
    const multi = shownOf(frameOf({ lanes, laneSet: 13 }), sets, askedOf());
    expect(multi.traceCount).toBe(3);
    expect(multi.screenLanes).toHaveLength(3);
    expect(multi.lanes.map((lane) => lane.name)).toEqual([
      "Track 1",
      "Track 2",
      "Track 3",
    ]);
    const compare = shownOf(
      frameOf({
        lanes: [...lanes, samples],
        laneSet: 13,
        comparison: comparisonOf(CompareLane.sum),
      }),
      sets,
      askedOf(),
    );
    expect(compare.traceCount).toBe(4);
    expect(compare.labels.map((label) => label.name)).toEqual([
      "Track 1",
      "Track 2",
      "Track 3",
      "Sum",
    ]);
  });

  test("the Meter reads the channel a Single frame names, and the trigger the view it names", () => {
    const shown = shownOf(
      frameOf({
        views: viewsOf(["left", "right", "side"]),
        readoutView: ChannelView.right,
        triggerView: ChannelView.side,
      }),
      new LaneSets(),
      askedOf({ triggerSource: "mid" }),
    );
    expect(shown.readChannel).toBe("right");
    expect(shown.triggerView).toBe("side");
  });

  test("a Multi frame names no channel read, and its trigger's view is the source asked for", () => {
    const shown = shownOf(
      frameOf({
        lanes: [samples],
        laneSet: 11,
        readoutView: ChannelView.right,
        triggerView: ChannelView.side,
      }),
      laneSetsOf(),
      askedOf({ triggerSource: "mid" }),
    );
    expect(shown.readChannel).toBeUndefined();
    expect(shown.triggerView).toBe("mid");
  });

  test.each([
    ["trigger", 1],
    ["free", 4],
  ] as const)(
    "before any frame in %s, the span is that time base's setting",
    (timeBase, span) => {
      const asked = askedOf({ timeBase, triggerSpan: 1, freeSpan: 4 });
      expect(shownOf(undefined, new LaneSets(), asked).spanSeconds).toBe(span);
    },
  );

  test("a frame's span is the one it says, as when a limited span shows what is kept of it", () => {
    const shown = shownOf(
      frameOf({
        views: viewsOf(["left", "right"]),
        freeRunning: true,
        triggerPosition: undefined,
        spanSeconds: 2.4,
      }),
      new LaneSets(),
      askedOf({ timeBase: "free", freeSpan: 4 }),
    );
    expect(shown.spanSeconds).toBe(2.4);
  });

  test("the trigger point is where the frame places it, and none while running free or in Beats", () => {
    const at = (frame: Frame) =>
      shownOf(frame, new LaneSets(), askedOf({ triggerPosition: 0.3 }))
        .triggerPoint;
    expect(at(frameOf({ triggerPosition: 0.5 }))).toBe(0.5);
    expect(
      at(frameOf({ freeRunning: true, triggerPosition: undefined })),
    ).toBeNaN();
    expect(at(frameOf({ synced: true, triggerPosition: undefined }))).toBeNaN();
  });

  test("the samples a whole span holds are counted from the part of it the frame covers", () => {
    const half = frameOf({
      views: viewsOf(["left"]),
      visibleSamples: 12000,
      viewStart: 0.25,
      viewEnd: 0.75,
    });
    expect(shownOf(half, new LaneSets(), askedOf()).samplesSpan).toBe(24000);
    expect(shownOf(undefined, new LaneSets(), askedOf()).samplesSpan).toBe(0);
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
  const lists = ["views", "screenLanes", "traceLanes", "labels"] as const;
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
    // The views stay: a frame of lanes names none, and those asked for are the ones drawn before.
    [
      "lanes in place of views",
      frameOf({ lanes: [samples, samples, samples], laneSet: 13 }),
      askedOf(),
      ["screenLanes", "traceLanes", "labels"],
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

// Overlaid, Compare's lane has a lane of its own below the tracks': with as many traces as
// before, the screen is still laid out again.
test("Compare coming on among as many traces, overlaid, gives its lane a place of its own", () => {
  const sets = laneSetsOf();
  const asked = askedOf({ viewLayout: ViewLayout.overlaid });
  const lanes = [samples, samples, samples];
  const before = shownOf(frameOf({ lanes, laneSet: 13 }), sets, asked);
  const after = shownOf(
    frameOf({ lanes, laneSet: 13, comparison: comparisonOf(CompareLane.sum) }),
    sets,
    asked,
    before,
  );
  expect(before.screenLanes).toHaveLength(1);
  expect(after.screenLanes).toHaveLength(2);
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
  const after = shownOf(second, sets, askedOf());
  expect({ ...after, frame: undefined }).toEqual({
    ...before,
    frame: undefined,
  });
});
