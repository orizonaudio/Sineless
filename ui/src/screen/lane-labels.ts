// The lane labels on the screen: each lane's name at its top, or a legend when overlaid; with
// Compare on, each compared track's readout after its name and Compare's own label with its
// figure and its switch (Preview fix or Align); the marks for samples that are not finite; and
// the note for a track compared with nothing.
import { CompareLane } from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import { summingMarginDb } from "../../../protocol/src/limits.ts";
import type { SettingValue } from "../../../protocol/src/messages.ts";
import type { SettingName } from "../../../protocol/src/settings.ts";
import { brand } from "@brand/brand.ts";
import { fitCutNames } from "../components/cut-name.ts";
import { laneNameNodes } from "../components/lane-name.ts";
import { element } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { screenLaneOf, screenLanes } from "../render/trace-geometry.ts";
import {
  formatCorrelation,
  formatGain,
  formatOffset,
  toDb,
} from "../view/format.ts";
import type { HelpTopic } from "../view/help.ts";
import { Inputs } from "../view/inputs.ts";
import { laneY } from "../view/lane-pixels.ts";
import { sumLaneId, type LabelStyle } from "../view/lane-sets.ts";
import { laneHoldsInvalid } from "../view/status.ts";

// Room taken by the amplitude labels at the left edge (CSS px), which the lane labels keep clear of.
const amplitudeLabelWidth = 56;

type Page = Pick<
  PageState,
  | "store"
  | "shown"
  | "screenHeight"
  | "tracks"
  | "compareMode"
  | "sumCancellationOf"
>;

// What the lane labels ask of the page: a setting, the fix previewed or not, the page brought up
// to date, and to be told when the labels were made again.
export interface LaneLabelsAsk {
  readonly request: (name: SettingName, value: SettingValue) => void;
  readonly preview: (on: boolean) => void;
  readonly refresh: () => void;
  readonly rebuilt: () => void;
}

export class LaneLabels {
  private readonly page: Page;
  private readonly request: LaneLabelsAsk["request"];
  private readonly preview: LaneLabelsAsk["preview"];
  private readonly refresh: LaneLabelsAsk["refresh"];
  private readonly rebuilt: LaneLabelsAsk["rebuilt"];
  // The Compare view: the fix preview, and the lane labels' readouts of each compared track (by
  // lane index) and of the sum, updated in place.
  private previewFix = false;
  private matchNodes: (HTMLElement | undefined)[] = [];
  // Each lane's name, marked while the lane shows samples that are not finite.
  private laneNameNodes: HTMLElement[] = [];
  private sumNode: HTMLElement | undefined;
  // After the sum's gain: how far under the louder track the sum falls at the deepest point of
  // its shaded stretches.
  private depthNode: HTMLElement | undefined;
  // What the lane labels were last built from.
  private readonly laneLabelsShown = new Inputs();

  constructor(page: Page, ask: LaneLabelsAsk) {
    this.page = page;
    this.request = ask.request;
    this.preview = ask.preview;
    this.refresh = ask.refresh;
    this.rebuilt = ask.rebuilt;
    // Buttons on the screen (the Compare view's check boxes and fix preview) take their own
    // clicks: the screen would otherwise claim the pointer for a zoom drag, or reset the zoom.
    const overlay = element("lane-labels");
    for (const type of ["pointerdown", "dblclick"] as const) {
      overlay.addEventListener(type, (event) => {
        if ((event.target as Element).closest("button") !== null) {
          event.stopPropagation();
        }
      });
    }
  }

  // Preview fix is the sum's: it ends when the sum leaves the screen, with Compare or for the
  // difference.
  endPreviewFix(): void {
    if (this.previewFix) {
      this.previewFix = false;
      this.preview(false);
    }
  }

  // Compare's readouts and the marks for samples that are not finite, read again in place from
  // the frame on screen.
  showReadouts(): void {
    const frame = this.page.shown.frame;
    if (frame !== undefined) {
      this.updateMatches(frame);
    }
  }

  // Whether the lane labels show, in Single and in Multi: as Labels says. Compare's own lane
  // keeps its label whatever it says (show).
  private labelsShown(): boolean {
    return this.page.store.get("laneLabels") !== "off";
  }

  // Lane names: at the top of each stacked lane, or as a legend when overlaid, after the top
  // level label. Labels Off hides them, except with Compare on, whose controls they hold.
  show(): void {
    const container = element("lane-labels");
    const frame = this.page.shown.frame;
    const styles = this.page.shown.labels;
    const height = this.page.screenHeight;
    const comparing = frame?.comparison !== undefined;
    const shown = this.labelsShown();
    // Rebuilt only when what they show changes, so a click on a label is never lost to a redraw.
    if (
      !this.laneLabelsShown.changed(
        shown,
        styles,
        comparing,
        this.previewFix,
        frame?.comparison?.lane,
        this.page.store.get("align"),
        this.page.shown.layout,
        height,
        this.page.compareMode && frame !== undefined,
        this.page.tracks.length > 1,
      )
    ) {
      return;
    }
    this.rebuilt();
    // Labels Off: no track or view is named, nor marked for samples that are not finite (the
    // status chip reports them), and no match shows. Compare's own lane keeps its label, which
    // holds its figure and its switch.
    const labelled = (style: LabelStyle) => shown || style.id === sumLaneId;
    const button = (
      text: string,
      help: HelpTopic,
      onClick: (event: MouseEvent) => void,
    ) => {
      const node = document.createElement("button");
      node.textContent = text;
      node.dataset["help"] = help;
      node.addEventListener("click", onClick);
      return node;
    };
    // With Compare on, each other track's name is followed by how it lines up with this track;
    // the sum shows its gain and the fix preview.
    this.matchNodes = [];
    this.sumNode = undefined;
    this.depthNode = undefined;
    this.laneNameNodes = [];
    const name = (style: LabelStyle, index: number) => {
      const node = document.createElement("span");
      this.laneNameNodes[index] = node;
      node.style.setProperty("--swatch", style.swatch);
      node.dataset["trace"] = String(style.id);
      node.classList.toggle("own", style.own);
      if (style.id === sumLaneId) {
        // What the lane shows, which the frame says: the sum or the difference (Compare's
        // switch in the Views popover chooses), each with its figure; the sum with Preview fix,
        // the difference with Align.
        const difference = frame?.comparison?.lane === CompareLane.difference;
        const figure = document.createElement("span");
        figure.className = "lane-readout";
        figure.dataset["help"] = difference ? "nullDepth" : "sumGain";
        this.sumNode = figure;
        node.append(style.name, figure);
        if (difference) {
          // The difference's switch, where the sum has Preview fix: whether the checked tracks
          // are lined up with this one first.
          const on = this.page.store.get("align") === "on";
          const align = button("Align", "align", () => {
            this.request("align", on ? "off" : "on");
          });
          align.className = "align";
          align.setAttribute("aria-pressed", String(on));
          node.append(align);
        } else {
          // The depth of the sum's shading, its place held so that Preview fix does not move
          // as the figure comes and goes.
          const depth = document.createElement("span");
          depth.className = "lane-readout deepest";
          depth.dataset["help"] = "sumDepth";
          this.depthNode = depth;
          node.append(depth);
          const preview = button("Preview fix", "previewFix", () => {
            this.previewFix = !this.previewFix;
            this.preview(this.previewFix);
            this.refresh();
          });
          preview.className = "preview-fix";
          preview.setAttribute("aria-pressed", String(this.previewFix));
          node.append(preview);
        }
        return node;
      }
      node.append(...laneNameNodes(style, true));
      if (comparing && !style.own) {
        const match = document.createElement("span");
        match.className = "lane-readout";
        match.dataset["help"] =
          frame.comparison.lane === CompareLane.difference
            ? "matchDifference"
            : "match";
        this.matchNodes[index] = match;
        node.append(match);
      }
      return node;
    };
    const place = (node: HTMLElement, top: number) => {
      node.className = "lane-label";
      node.style.left = `${String(amplitudeLabelWidth + 10)}px`;
      node.style.top = `${String(top)}px`;
      return node;
    };
    // A label in each lane of the screen, at its top, naming the traces in it: stacked, one each;
    // overlaid, a legend of the views or tracks, and with Compare on, Compare's label in its own
    // lane below theirs.
    const layout = this.page.shown.layout;
    container.replaceChildren(
      ...screenLanes(styles.length, layout, comparing).flatMap((lane, at) => {
        const node = document.createElement("div");
        styles.forEach((style, index) => {
          if (
            labelled(style) &&
            screenLaneOf(styles.length, layout, comparing, index) === at
          ) {
            node.append(name(style, index));
          }
        });
        return node.childElementCount > 0
          ? [place(node, laneY(lane, 1, height) + 3)]
          : [];
      }),
    );
    // The Compare view without another track says why.
    if (this.page.compareMode && frame?.lanes.length === 1) {
      const note = document.createElement("div");
      note.className = "compare-note";
      // Other instances there may be, not shown: the Channels list is where they are ticked.
      note.textContent =
        this.page.tracks.length > 1
          ? "No other track to compare with. Tick one under Channels, in Views."
          : `No other track to compare with. Insert ${brand.name} on another track.`;
      container.append(note);
    }
    fitCutNames(container);
    this.updateMatches(frame);
  }

  // The Compare view's readouts in the lane labels: each compared track's offset and polarity
  // (or that it matches nowhere clearly) and correlation against this track, and the sum's gain
  // (with the fix, while it is previewed); beside the difference, what Align takes out of each
  // track (its delay, its gain and a flip) and how deep the difference nulls.
  private updateMatches(frame: Frame | undefined): void {
    this.laneNameNodes.forEach((node, index) => {
      node.classList.toggle(
        "invalid",
        frame !== undefined &&
          frame.lanes.length > 0 &&
          laneHoldsInvalid(frame, index),
      );
    });
    const comparison = frame?.comparison;
    this.matchNodes.forEach((node, index) => {
      const match = comparison?.matches[index];
      if (node === undefined || match === undefined || frame === undefined) {
        return;
      }
      // No correlation: they never sound together as they are. A track can still match at an
      // offset (a short hit and its late copy); otherwise nothing was measured.
      const measured = !Number.isNaN(match.correlation);
      if (!measured && !match.related) {
        node.textContent = "—";
        return;
      }
      const offsetMs = (match.offset / frame.sampleRate) * 1000;
      if (comparison?.lane === CompareLane.difference) {
        // What Align takes out: the delay, and a flip.
        const parts = [
          formatOffset(offsetMs),
          ...(match.inverted ? ["Ø"] : []),
        ];
        node.textContent = match.related ? parts.join(" · ") : "unrelated";
        return;
      }
      const alignment = match.related
        ? `${formatOffset(offsetMs)}${match.inverted ? " Ø" : ""}`
        : "unrelated";
      node.textContent = `${alignment} · ${formatCorrelation(match.correlation)}`;
    });
    if (this.sumNode !== undefined && comparison !== undefined) {
      if (comparison.lane === CompareLane.difference) {
        // How deep the difference nulls against this track: a level, neither good nor bad.
        this.sumNode.textContent = formatGain(comparison.nullDepth);
        this.sumNode.className = "lane-readout";
      } else {
        const gain = this.previewFix
          ? comparison.fixedGain
          : comparison.sumGain;
        this.sumNode.textContent = formatGain(gain);
        this.sumNode.className = `lane-readout ${gain < -summingMarginDb ? "cancels" : gain > summingMarginDb ? "reinforces" : ""}`;
      }
    }
    if (this.depthNode !== undefined) {
      // NaN, and so a dash, when nothing is shaded or there is no frame yet.
      const deepest =
        frame === undefined
          ? Number.NaN
          : (this.page.sumCancellationOf(frame)?.deepest ?? Number.NaN);
      this.depthNode.textContent = `deepest ${formatGain(toDb(deepest))}`;
      this.depthNode.classList.toggle("cancels", !Number.isNaN(deepest));
    }
  }
}
