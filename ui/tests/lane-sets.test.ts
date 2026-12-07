import { describe, expect, test } from "vitest";

import { ChannelView, CompareLane } from "../../protocol/src/enums.ts";
import type { LaneLabel, TrackEntry } from "../../protocol/src/messages.ts";
import {
  LaneSets,
  sumLaneId,
  viewColorTokens,
  type LanedFrame,
} from "../src/view/lane-sets.ts";
import { fallbackPalette } from "../src/view/lanes.ts";
import { viewNames } from "../src/view/screen-state.ts";

const lane = (id: number, name = "", colour: number | null = null) =>
  ({ id, name, colour, own: id === 1, instance: 0 }) satisfies LaneLabel;
const track = (label: LaneLabel): TrackEntry => ({ ...label, shown: true });

function frame(
  lanes: number,
  laneSet: number,
  compareLane?: CompareLane,
  views: readonly ChannelView[] = [],
): LanedFrame {
  return {
    lanes: { length: lanes },
    laneSet,
    comparison: compareLane === undefined ? undefined : { lane: compareLane },
    views: new Set(views),
  };
}

const kick = lane(1, "Kick", 0xe0533d);
const bass = lane(2, "Bass", 0x4f8fe6);
const unnamed = lane(3);

describe("the lanes of a multi-track frame", () => {
  test("are those of the frame's own lane set, though a newer one has come", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    sets.describe(5, [kick, unnamed]);
    expect(sets.lanesOf(frame(2, 4)).map((each) => each.name)).toEqual([
      "Kick",
      "Bass",
    ]);
  });

  test("are the latest set's while the frame's own has not come", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    expect(sets.lanesOf(frame(2, 5)).map((each) => each.name)).toEqual([
      "Kick",
      "Bass",
    ]);
  });

  test("are named and coloured by position when no set fits the frame's count", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    const lanes = sets.lanesOf(frame(3, 4));
    expect(lanes.map((each) => each.name)).toEqual([
      "Track 1",
      "Track 2",
      "Track 3",
    ]);
    expect(lanes.map((each) => each.colour)).toEqual(
      fallbackPalette.slice(0, 3),
    );
    expect(lanes.some((each) => each.own)).toBe(false);
  });

  test.each([
    [CompareLane.sum, "Sum"],
    [CompareLane.difference, "Difference"],
  ])(
    "end with Compare's lane %i, named %s as the frame says",
    (compareLane, name) => {
      const sets = new LaneSets();
      sets.describe(4, [kick, bass]);
      const lanes = sets.lanesOf(frame(3, 4, compareLane));
      expect(lanes.map((each) => each.name)).toEqual(["Kick", "Bass", name]);
      expect(lanes.at(-1)?.id).toBe(sumLaneId);
    },
  );

  test("are none for a frame without lanes, and before any frame", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    expect(sets.lanesOf(frame(0, 0))).toEqual([]);
    expect(sets.lanesOf(undefined)).toEqual([]);
  });

  test("an unnamed, uncoloured track takes the name and colour of its place among the tracks, and of its new place when the list changes", () => {
    const sets = new LaneSets();
    sets.setTracks([kick, bass, unnamed].map(track));
    sets.describe(4, [kick, unnamed]);
    const [, before] = sets.lanesOf(frame(2, 4));
    expect(before?.name).toBe("Track 3");
    expect(before?.colour).toBe(fallbackPalette[2]);
    sets.setTracks([unnamed, kick, bass].map(track));
    const [, after] = sets.lanesOf(frame(2, 4));
    expect(after?.name).toBe("Track 1");
    expect(after?.colour).toBe(fallbackPalette[0]);
  });

  // A frame on its way when the lanes change still names its own lanes; the sets do not pile up
  // over a session, and a frame of a set no longer kept takes the latest.
  test("the set just replaced is kept for the frames still showing it, and old sets are forgotten", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    sets.describe(5, [kick, unnamed]);
    expect(sets.lanesOf(frame(2, 4)).map((each) => each.name)).toEqual([
      "Kick",
      "Bass",
    ]);
    const described = 50;
    for (let laneSet = 6; laneSet < 6 + described; laneSet++) {
      sets.describe(laneSet, [kick, unnamed]);
    }
    const kept = sets.sets().map(([laneSet]) => laneSet);
    expect(kept).not.toContain(4);
    expect(kept.length).toBeLessThan(described);
    expect(sets.lanesOf(frame(2, 4)).map((each) => each.name)).toEqual([
      "Kick",
      "Track 2",
    ]);
  });
});

describe("the same lanes come back as the same array", () => {
  test("for frame after frame of one set, with or without Compare's lane", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    expect(sets.lanesOf(frame(2, 4))).toBe(sets.lanesOf(frame(2, 4)));
    const compared = sets.lanesOf(frame(3, 4, CompareLane.sum));
    expect(sets.lanesOf(frame(3, 4, CompareLane.sum))).toBe(compared);
    expect(sets.labelsOf(frame(3, 4, CompareLane.sum))).toBe(
      sets.labelsOf(frame(3, 4, CompareLane.sum)),
    );
  });

  test("for frames that fit no set, while their count stays", () => {
    const sets = new LaneSets();
    expect(sets.lanesOf(frame(3, 9))).toBe(sets.lanesOf(frame(3, 9)));
  });

  test("a frame with a lane more than the one before, where no set fits, has a lane more", () => {
    const sets = new LaneSets();
    expect(sets.lanesOf(frame(3, 9))).toHaveLength(3);
    expect(sets.lanesOf(frame(4, 9))).toHaveLength(4);
  });

  // The lanes sent again with one thing about a lane changed: a set is kept as it was only while
  // nothing it shows has changed, so the change shows. Typed by the lane's fields, so that a new
  // one is added here.
  const changes: {
    [Field in Exclude<keyof LaneLabel, "id">]: LaneLabel[Field];
  } = { name: "Sub", colour: 0x33aa55, own: true, instance: 2 };
  test.each(Object.entries(changes))(
    "the lanes sent again with a lane's %s changed show the change",
    (field, value) => {
      const sets = new LaneSets();
      const second = lane(2, "Bass");
      sets.describe(4, [kick, second]);
      expect(sets.lanesOf(frame(2, 4))[1]).not.toHaveProperty(field, value);
      sets.describe(4, [kick, { ...second, [field]: value }]);
      expect(sets.lanesOf(frame(2, 4))[1]).toHaveProperty(field, value);
      expect(sets.labelsOf(frame(2, 4))[1]).toHaveProperty(field, value);
    },
  );

  test.each([
    ["another lane set", () => frame(2, 5)],
    ["Compare's lane", () => frame(3, 4, CompareLane.sum)],
    ["the other Compare lane", () => frame(3, 4, CompareLane.difference)],
    [
      "the set described again with another track",
      (sets: LaneSets) => {
        sets.describe(4, [kick, unnamed]);
        return frame(2, 4);
      },
    ],
  ])("and a new array comes with %s", (_, change) => {
    const sets = new LaneSets();
    sets.setTracks([kick, bass, unnamed].map(track));
    sets.describe(4, [kick, bass]);
    sets.describe(5, [kick, unnamed]);
    sets.lanesOf(frame(3, 4, CompareLane.sum));
    const before = sets.lanesOf(frame(2, 4));
    const labels = sets.labelsOf(frame(2, 4));
    const next = change(sets);
    expect(sets.lanesOf(next)).not.toBe(before);
    expect(sets.labelsOf(next)).not.toBe(labels);
  });

  test("and a new array comes with a list of tracks that moves an unnamed track's place", () => {
    const sets = new LaneSets();
    sets.setTracks([kick, bass, unnamed].map(track));
    sets.describe(5, [kick, unnamed]);
    const before = sets.lanesOf(frame(2, 5));
    const labels = sets.labelsOf(frame(2, 5));
    sets.setTracks([unnamed, kick, bass].map(track));
    expect(sets.lanesOf(frame(2, 5))).not.toBe(before);
    expect(sets.labelsOf(frame(2, 5))).not.toBe(labels);
  });

  test("a newer lane set that names the same lanes gives the array of the one before", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    const before = sets.lanesOf(frame(3, 4, CompareLane.sum));
    const labels = sets.labelsOf(frame(3, 4, CompareLane.sum));
    sets.describe(5, [kick, bass]);
    expect(sets.lanesOf(frame(3, 5, CompareLane.sum))).toBe(before);
    expect(sets.labelsOf(frame(3, 5, CompareLane.sum))).toBe(labels);
  });

  // A click on a lane label must not be lost to labels made again for nothing: a change in the
  // host to a track this instance does not show sends a new list, and the lanes may come again
  // as they were.
  test("a new list of tracks, or the lanes sent again, that change nothing a set shows leave its array as it was", () => {
    const sets = new LaneSets();
    sets.setTracks([kick, bass, unnamed].map(track));
    sets.describe(4, [kick, bass]);
    sets.describe(5, [kick, unnamed]);
    const named = sets.lanesOf(frame(2, 4));
    const namedLabels = sets.labelsOf(frame(2, 4));
    const placed = sets.lanesOf(frame(2, 5));
    // The unnamed track keeps its place; another is hidden, and one joins at the end.
    sets.setTracks(
      [kick, { ...track(bass), shown: false }, unnamed, lane(9)].map((each) =>
        "shown" in each ? each : track(each),
      ),
    );
    sets.describe(5, [kick, unnamed]);
    expect(sets.lanesOf(frame(2, 5))).toBe(placed);
    expect(sets.lanesOf(frame(2, 4))).toBe(named);
    expect(sets.labelsOf(frame(2, 4))).toBe(namedLabels);
  });
});

describe("the lane labels", () => {
  test("of a multi-track frame are its lanes, each with its colour as a swatch", () => {
    const sets = new LaneSets();
    sets.describe(4, [kick, bass]);
    expect(sets.labelsOf(frame(2, 4))).toEqual([
      { ...kick, swatch: "#e0533d" },
      { ...bass, swatch: "#4f8fe6" },
    ]);
  });

  test("of a Single frame are the views it draws, in the views' order, whatever order it holds them in", () => {
    const sets = new LaneSets();
    const labels = sets.labelsOf(
      frame(0, 0, undefined, [ChannelView.side, ChannelView.left]),
    );
    expect(labels.map((label) => label.name)).toEqual([
      viewNames[ChannelView.left],
      viewNames[ChannelView.side],
    ]);
    // A label is found by its id when the pointer is on it: each view's is its own, and none
    // is a track's id (0 or more) or Compare's lane's.
    const ids = labels.map((label) => label.id);
    expect(new Set(ids).size).toBe(ids.length);
    expect(ids.every((id) => id < 0 && id !== sumLaneId)).toBe(true);
    // The swatch is the colour the view's trace is drawn in.
    expect(labels.map((label) => label.swatch)).toEqual([
      `var(${viewColorTokens.left})`,
      `var(${viewColorTokens.side})`,
    ]);
  });

  test("of a Single frame are the same array while it draws the same views, and another when a view joins", () => {
    const sets = new LaneSets();
    const two = [ChannelView.left, ChannelView.right];
    const labels = sets.labelsOf(frame(0, 0, undefined, two));
    expect(sets.labelsOf(frame(0, 0, undefined, [...two].reverse()))).toBe(
      labels,
    );
    expect(
      sets.labelsOf(frame(0, 0, undefined, [...two, ChannelView.mid])),
    ).not.toBe(labels);
  });

  test("are none for a frame that draws nothing, and before any frame", () => {
    const sets = new LaneSets();
    expect(sets.labelsOf(frame(0, 0))).toEqual([]);
    expect(sets.labelsOf(undefined)).toEqual([]);
  });
});
