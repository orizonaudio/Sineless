// The time and level cursors: their lines on the screen, the buttons that show them, their drags
// with snapping to the trace, and the corner readout, which also holds the Meter.
import { ViewLayout } from "../../../protocol/src/enums.ts";
import { followDrag } from "../components/follow-drag.ts";
import { element, screenPoint } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import {
  fullScale,
  screenLaneAt,
  traceInScreenLane,
} from "../render/trace-geometry.ts";
import {
  cursorReadout,
  initialCursors,
  initialLevels,
  levelReadout,
  measure,
  meterReadout,
  type CursorPair,
  type LevelPair,
  type ReadoutRow,
} from "../view/cursors.ts";
import type { HelpTopic } from "../view/help.ts";
import { timeAt } from "../view/hover.ts";
import { Inputs } from "../view/inputs.ts";
import { laneCentre, laneHalf, laneY } from "../view/lane-pixels.ts";
import { readoutView } from "../view/screen-state.ts";
import {
  extremePositions,
  levelTargets,
  snap,
  zeroCrossings,
} from "../view/snap.ts";
import { toFrame, toScreen } from "../view/zoom.ts";

// Cursors snap to a target within this distance (CSS px) unless Option is held.
const snapRadius = 10;

type Page = Pick<
  PageState,
  "store" | "shown" | "screenHeight" | "view" | "meter"
>;

export class Cursors {
  private readonly page: Page;
  private readonly refresh: () => void;
  // Time and level cursors, while shown; temporary like the view.
  private time: CursorPair | undefined;
  private levels: LevelPair | undefined;
  // What the time cursors' lines, the level cursors' lines and the corner readout were last
  // brought up to date from.
  private readonly timeLinesShown = new Inputs();
  private readonly levelLinesShown = new Inputs();
  private readonly cornerFrom = new Inputs();

  // `refresh` brings the page up to date after a cursor is shown, hidden or dragged.
  constructor(page: Page, refresh: () => void) {
    this.page = page;
    this.refresh = refresh;
    element("time-cursors").addEventListener("click", () => {
      this.time =
        this.time === undefined ? initialCursors(this.page.view) : undefined;
      element("time-cursors").setAttribute(
        "aria-pressed",
        String(this.time !== undefined),
      );
      this.refresh();
    });
    element("level-cursors").addEventListener("click", () => {
      this.levels =
        this.levels === undefined
          ? initialLevels(fullScale(this.page.store.number("verticalScale")))
          : undefined;
      element("level-cursors").setAttribute(
        "aria-pressed",
        String(this.levels !== undefined),
      );
      this.refresh();
    });
    for (const [id, key] of [
      ["cursor-a", "a"],
      ["cursor-b", "b"],
    ] as const) {
      const line = element(id);
      line.addEventListener("pointerdown", (event) => {
        event.stopPropagation();
        followDrag(line, event, (moveEvent) => {
          const frame = this.page.shown.frame;
          if (this.time === undefined) {
            return;
          }
          const point = screenPoint(moveEvent);
          // The cursor snaps to the trace in the screen lane under the pointer: stacked, that
          // lane's; overlaid, the readout channel, or in Compare's own lane, Compare's.
          const values = this.snapValues(
            screenLaneAt(
              this.page.shown.traceCount,
              this.page.shown.layout,
              this.page.shown.compared,
              point.y,
            ),
          );
          const x = Math.min(1, Math.max(0, point.x));
          let position = toFrame(this.page.view, x);
          if (
            !moveEvent.altKey &&
            frame !== undefined &&
            values !== undefined
          ) {
            const radius =
              (snapRadius / point.width) *
              (this.page.view.end - this.page.view.start);
            position = snap(
              position,
              [
                ...zeroCrossings(frame, values),
                ...extremePositions(frame, values),
              ],
              radius,
            );
          }
          this.time = { ...this.time, [key]: position };
          this.refresh();
        });
      });
      // A double-click on a cursor must not reset the zoom.
      line.addEventListener("dblclick", (event) => {
        event.stopPropagation();
      });
    }
    const levelLines = element("level-cursor-lines");
    levelLines.addEventListener("pointerdown", (event) => {
      const line = (event.target as Element).closest<HTMLElement>(
        ".level-cursor",
      );
      if (line === null) {
        return;
      }
      event.stopPropagation();
      const laneIndex = Number(line.dataset["lane"]);
      const key = line.dataset["key"] === "first" ? "first" : "second";
      followDrag(line, event, (moveEvent) => {
        const lane = this.page.shown.screenLanes[laneIndex];
        if (this.levels === undefined || lane === undefined) {
          return;
        }
        // In px at clientHeight scale, as the line is drawn.
        const height = this.page.screenHeight;
        const center = laneCentre(lane, height);
        const halfHeight = laneHalf(lane, height);
        const scale = fullScale(this.page.store.number("verticalScale"));
        const relative = Math.max(
          -1,
          Math.min(1, (center - screenPoint(moveEvent).top) / halfHeight),
        );
        let level = relative * scale;
        const values = this.snapValues(laneIndex);
        if (!moveEvent.altKey && values !== undefined) {
          level = snap(
            level,
            levelTargets(values),
            (snapRadius / halfHeight) * scale,
          );
        }
        this.levels = { ...this.levels, [key]: level };
        this.refresh();
      });
    });
    levelLines.addEventListener("dblclick", (event) => {
      event.stopPropagation();
    });
  }

  // The cursors' lines, where their frame positions and levels are on screen.
  showLines(): void {
    if (this.timeLinesShown.changed(this.time, this.page.view)) {
      for (const [id, position] of [
        ["cursor-a", this.time?.a],
        ["cursor-b", this.time?.b],
      ] as const) {
        const line = element(id);
        const x =
          position === undefined ? -1 : toScreen(this.page.view, position);
        line.hidden = x < 0 || x > 1;
        line.style.left = `${String(x * 100)}%`;
      }
    }
    this.placeLevelCursors();
  }

  // Level cursors are drawn in every lane. Their elements are only rebuilt when the number of
  // lanes changes, so that a drag in progress keeps its element.
  private placeLevelCursors(): void {
    const container = element("level-cursor-lines");
    const laneList = this.page.shown.screenLanes;
    const height = this.page.screenHeight;
    if (
      !this.levelLinesShown.changed(
        this.levels,
        laneList,
        this.page.store.number("verticalScale"),
        height,
      )
    ) {
      return;
    }
    const wanted = this.levels === undefined ? 0 : laneList.length * 2;
    if (container.children.length !== wanted) {
      const lines: HTMLElement[] = [];
      // None while the cursors are off: lines built then would never be placed.
      (wanted === 0 ? [] : laneList).forEach((_, lane) => {
        for (const key of ["first", "second"] as const) {
          const line = document.createElement("div");
          line.className = "level-cursor";
          line.dataset["lane"] = String(lane);
          line.dataset["key"] = key;
          line.dataset["help"] = "levelCursor" satisfies HelpTopic;
          const label = document.createElement("span");
          label.textContent = key === "first" ? "1" : "2";
          line.append(label);
          lines.push(line);
        }
      });
      container.replaceChildren(...lines);
    }
    const levels = this.levels;
    if (levels === undefined) {
      return;
    }
    const scale = fullScale(this.page.store.number("verticalScale"));
    for (const line of container.children as HTMLCollectionOf<HTMLElement>) {
      const lane = laneList[Number(line.dataset["lane"])] ?? laneList[0];
      const relative =
        levels[line.dataset["key"] === "first" ? "first" : "second"] / scale;
      line.hidden = lane === undefined || Math.abs(relative) > 1;
      if (lane !== undefined) {
        line.style.top = `${String(laneY(lane, relative, height))}px`;
      }
    }
  }

  // The trace cursors snap to in the screen lane `lane` (screenLanes): the lane's own trace, or in
  // a lane traces share (overlaid), the readout channel when shown, or the first view shown.
  private snapValues(lane?: number): Float32Array | undefined {
    const frame = this.page.shown.frame;
    if (frame === undefined) {
      return undefined;
    }
    if (frame.lanes.length > 0) {
      const own = this.page.shown.ownLane;
      // The lane's own trace, or in the lane the tracks share, this track's (traceInScreenLane).
      return frame.lanes[
        lane === undefined
          ? own
          : traceInScreenLane(
              frame.lanes.length,
              this.page.shown.layout,
              frame.comparison !== undefined,
              lane,
              own,
            )
      ];
    }
    const views = [...frame.views.values()];
    if (lane !== undefined && this.page.shown.layout === ViewLayout.stacked) {
      return views[lane];
    }
    // Overlaid, the channel the readouts measure, which the engine draws.
    return frame.views.get(readoutView(frame));
  }

  // The corner readout: a section for the Meter and one per kind of cursor. Its values are read
  // on the readout schedule (`pass`), and at once when a cursor, the Meter's switch or A4 changes.
  showReadout(pass: boolean): void {
    const measured = this.cornerFrom.changed(
      this.time,
      this.levels,
      this.page.store.get("meter"),
      this.page.store.number("concertPitch"),
    );
    if (!pass && !measured) {
      return;
    }
    const readout = element("cursor-readout");
    const frame = this.page.shown.frame;
    const spanSamples = this.page.shown.samplesSpan;
    // A titled section for the Meter, on top as its button comes first, then one per kind of
    // cursor, its rows a label and a value, as a popover's.
    const sections: { title: string; rows: ReadoutRow[] }[] = [];
    if (this.page.store.get("meter") === "on") {
      sections.push({
        title: "Meter",
        rows: meterReadout(this.page.meter.values, this.page.meter.source),
      });
    }
    if (this.time !== undefined && frame !== undefined && spanSamples > 0) {
      const { a, b } = this.time;
      sections.push({
        title: "Time cursors",
        rows: cursorReadout(
          measure(
            this.time,
            spanSamples / frame.sampleRate,
            frame.synced ? frame.spanQuarterNotes : undefined,
            frame.synced ? frame.barQuarterNotes : undefined,
          ),
          frame.sampleRate,
          this.page.store.number("concertPitch"),
          {
            a: timeAt(frame, a),
            b: timeAt(frame, b),
          },
        ),
      });
    }
    if (this.levels !== undefined) {
      sections.push({
        title: "Level cursors",
        rows: levelReadout(this.levels),
      });
    }
    readout.hidden = sections.length === 0;
    readout.replaceChildren(
      ...sections.flatMap(({ title, rows }, index) => {
        const heading = document.createElement("div");
        heading.className = "cursor-title";
        heading.textContent = title;
        const lines = rows.map(({ label, value }) => {
          const line = document.createElement("div");
          line.className = "cursor-row";
          const name = document.createElement("span");
          name.textContent = label;
          const shown = document.createElement("b");
          shown.textContent = value;
          line.append(name, shown);
          return line;
        });
        const parts = [heading, ...lines];
        if (index > 0) {
          const rule = document.createElement("hr");
          rule.className = "cursor-rule";
          parts.unshift(rule);
        }
        return parts;
      }),
    );
  }
}
