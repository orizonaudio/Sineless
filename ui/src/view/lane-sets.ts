// The lanes of Multi's frames as they are named and coloured, and the lane labels of any frame.
// The engine describes each lane set in a lanes message; a frame names the set it was made with.
// A few sets are kept, so a frame drawn just before or after a change finds its own.
//
// lanesOf and labelsOf give back the same array until what it holds changes (with the lane set,
// the list of tracks, Compare's lane, the count of lanes; in Single, the views drawn), so what
// follows them can tell a change by comparing the arrays themselves.
import { ChannelView, CompareLane } from "../../../protocol/src/enums.ts";
import type { LaneLabel, TrackEntry } from "../../../protocol/src/messages.ts";
import {
  cssColour,
  laneStyles,
  sumLaneColour,
  type LaneStyle,
} from "./lanes.ts";
import { viewNames, viewOrder, type ViewName } from "./screen-state.ts";

// The Compare view's sum lane: an id no track has.
export const sumLaneId = -100;
// A Single view's label, below any lane's id: this less the view's number.
export const viewLabelId = -200;
// A set is kept while it is within this many of the newest.
const keptSets = 3;

// Each view's colour token: its trace's, its label's and its row's in the Channels list.
export const viewColorTokens: Record<ViewName, string> = {
  left: "--sl-left",
  right: "--sl-right",
  mid: "--sl-mid",
  side: "--sl-side",
};

// A lane label: a track's lane, or a view of this track, with its swatch's colour as CSS.
export type LabelStyle = LaneStyle & { readonly swatch: string };

// What of a frame names its lanes.
export interface LanedFrame {
  readonly lanes: { readonly length: number };
  readonly laneSet: number;
  readonly comparison: { readonly lane: CompareLane } | undefined;
  readonly views: { has(view: ChannelView): boolean };
}

const noLanes: readonly LaneStyle[] = [];

function sameStyles(
  first: readonly LaneStyle[],
  second: readonly LaneStyle[],
): boolean {
  return (
    first.length === second.length &&
    first.every((lane, index) => {
      const other = second[index];
      return (
        other !== undefined &&
        lane.id === other.id &&
        lane.name === other.name &&
        lane.colour === other.colour &&
        lane.own === other.own &&
        lane.instance === other.instance
      );
    })
  );
}

export class LaneSets {
  // The sets as the lanes messages describe them, and as they are named and coloured.
  private readonly labelled = new Map<number, readonly LaneLabel[]>();
  private readonly styled = new Map<number, readonly LaneStyle[]>();
  private latest = 0;
  // Each track's place in the list of every instance, by id.
  private places = new Map<number, number>();
  private messages = 0;
  private changes = 0;
  private lanesMade:
    | {
        readonly from: readonly LaneStyle[];
        readonly compareLane: CompareLane | undefined;
        readonly count: number;
        readonly lanes: readonly LaneStyle[];
      }
    | undefined;
  private labelsMade:
    | {
        readonly lanes: readonly LaneStyle[] | undefined;
        readonly views: number;
        readonly labels: readonly LabelStyle[];
      }
    | undefined;

  // A new list of tracks: a lane with no host name or colour takes those of its place in it,
  // which the new list may have moved, so every kept set is named and coloured again.
  setTracks(tracks: readonly TrackEntry[]): void {
    this.places = new Map(tracks.map((track, index) => [track.id, index]));
    this.style();
  }

  // How many lanes messages have come, and how many times the kept sets have changed in what
  // they hold (a set added, dropped, or named or coloured anew): numbers to tell a change by.
  get described(): number {
    return this.messages;
  }

  get revision(): number {
    return this.changes;
  }

  // A lanes message: the set is kept, and those well behind it are dropped.
  describe(laneSet: number, lanes: readonly LaneLabel[]): void {
    this.messages++;
    this.labelled.set(laneSet, lanes);
    for (const old of [...this.labelled.keys()]) {
      if (old < laneSet - keptSets) {
        this.labelled.delete(old);
        this.styled.delete(old);
        this.changes++;
      }
    }
    this.style();
    this.latest = laneSet;
  }

  // A set that comes out as it was keeps its array: a new list of tracks or a lanes message that
  // changes nothing a set shows is no change to what follows it.
  private style(): void {
    for (const [laneSet, labels] of this.labelled) {
      const styles = laneStyles(labels, this.places);
      const before = this.styled.get(laneSet);
      if (before === undefined || !sameStyles(before, styles)) {
        this.styled.set(laneSet, styles);
        this.changes++;
      }
    }
  }

  // Every kept set, named and coloured, as the editor is told them.
  sets(): readonly (readonly [number, readonly LaneStyle[]])[] {
    return [...this.styled];
  }

  // The names and colours of a multi-track frame's lanes: its own lane set, or the latest.
  lanesOf(frame: LanedFrame | undefined): readonly LaneStyle[] {
    const count = frame?.lanes.length ?? 0;
    if (count === 0) {
      return noLanes;
    }
    const from =
      this.styled.get(frame?.laneSet ?? 0) ??
      this.styled.get(this.latest) ??
      noLanes;
    const compareLane = frame?.comparison?.lane;
    const made = this.lanesMade;
    if (
      made?.from === from &&
      made.compareLane === compareLane &&
      made.count === count
    ) {
      return made.lanes;
    }
    let styles = from;
    // A Compare frame's last lane is the sum of the compared tracks, or their difference, as the
    // frame says.
    if (compareLane !== undefined && styles.length > 0) {
      styles = [
        ...styles,
        {
          id: sumLaneId,
          name: compareLane === CompareLane.difference ? "Difference" : "Sum",
          colour: sumLaneColour,
          own: false,
          instance: 0,
        },
      ];
    }
    // A set that does not match the frame's lanes yet: fallback names and colours by position.
    const lanes =
      styles.length === count
        ? styles
        : laneStyles(
            Array.from({ length: count }, (_, index) => ({
              id: -1 - index,
              name: "",
              colour: null,
              own: false,
              instance: 0,
            })),
          );
    // The same lanes as last time, from another set: the array of last time.
    const kept =
      made !== undefined && sameStyles(made.lanes, lanes) ? made.lanes : lanes;
    this.lanesMade = { from, compareLane, count, lanes: kept };
    return kept;
  }

  // What the lane labels name: a multi-track frame's lanes, or a Single frame's views, each view
  // by its name in its trace's colour, in the order drawn (the frame's, not the setting's, so the
  // labels never disagree with the traces).
  labelsOf(frame: LanedFrame | undefined): readonly LabelStyle[] {
    const ofViews = frame !== undefined && frame.lanes.length === 0;
    const lanes = ofViews ? undefined : this.lanesOf(frame);
    let views = 0;
    if (ofViews) {
      for (const view of viewOrder) {
        if (frame.views.has(ChannelView[view])) {
          views |= 1 << ChannelView[view];
        }
      }
    }
    const made = this.labelsMade;
    if (made !== undefined && made.lanes === lanes && made.views === views) {
      return made.labels;
    }
    const labels: readonly LabelStyle[] =
      lanes === undefined
        ? viewOrder
            .filter((view) => (views & (1 << ChannelView[view])) !== 0)
            .map((view) => ({
              id: viewLabelId - ChannelView[view],
              name: viewNames[ChannelView[view]],
              colour: 0,
              swatch: `var(${viewColorTokens[view]})`,
              own: false,
              instance: 0,
            }))
        : lanes.map((lane) => ({ ...lane, swatch: cssColour(lane.colour) }));
    this.labelsMade = { lanes, views, labels };
    return labels;
  }
}
