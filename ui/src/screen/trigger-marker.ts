// The trigger level marker on the screen's left edge, and its drag, which asks for a new level.
import { fullScale } from "../render/trace-geometry.ts";
import type { SettingValue } from "../../../protocol/src/messages.ts";
import type { SettingName } from "../../../protocol/src/settings.ts";
import { followDrag } from "../components/follow-drag.ts";
import { element, screenPoint } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { clampTo } from "../view/fields.ts";
import { Inputs } from "../view/inputs.ts";
import { viewColorTokens } from "../view/lane-sets.ts";
import { laneCentre, laneHalf } from "../view/lane-pixels.ts";
import { cssColour } from "../view/lanes.ts";
import { markerLane } from "../view/screen-state.ts";

type Page = Pick<PageState, "store" | "shown" | "screenHeight">;

export class TriggerMarker {
  private readonly page: Page;
  private readonly request: (name: SettingName, value: SettingValue) => void;
  // What the marker was last placed from.
  private readonly markerShown = new Inputs();

  constructor(
    page: Page,
    request: (name: SettingName, value: SettingValue) => void,
  ) {
    this.page = page;
    this.request = request;
    const marker = element("trigger-marker");
    marker.addEventListener("pointerdown", (event) => {
      event.stopPropagation();
      followDrag(marker, event, (moveEvent) => {
        const { center, halfHeight } = this.markerGeometry();
        const relative = (center - screenPoint(moveEvent).top) / halfHeight;
        const level =
          relative * fullScale(this.page.store.number("verticalScale"));
        this.request(
          "triggerLevel",
          Number(clampTo("triggerLevel", level).toFixed(3)),
        );
      });
    });
  }

  // The level marker sits in the lane of the trace the trigger reads (traceLanes): stacked, the
  // trigger source's; overlaid, the views' or tracks' shared lane, the upper half with Compare on.
  // In the multi-track view the own track triggers, so the marker sits in its lane.
  private markerGeometry(): { center: number; halfHeight: number } {
    // The lane of the view the trigger reads, which a Single frame always draws.
    const index = markerLane(
      this.page.shown.layout,
      this.page.shown.laned,
      this.page.shown.ownLane,
      this.page.shown.views,
      this.page.shown.triggerView,
    );
    const lane = this.page.shown.traceLanes[index] ?? {
      center: 0,
      halfHeight: 1,
    };
    const height = this.page.screenHeight;
    return {
      center: laneCentre(lane, height),
      halfHeight: laneHalf(lane, height),
    };
  }

  show(): void {
    const marker = element("trigger-marker");
    const hidden =
      this.page.shown.freeRunning ||
      this.page.store.get("timeBase") === "beats";
    const ownStyle = this.page.shown.ownStyle;
    // Everything the marker is placed from: whether it shows, its lane (markerGeometry), its
    // level against the scale, and its colour.
    if (
      !this.markerShown.changed(
        hidden,
        this.page.shown.triggerView,
        this.page.shown.layout,
        this.page.shown.laned,
        this.page.shown.ownLane,
        this.page.shown.views,
        this.page.shown.traceLanes,
        this.page.screenHeight,
        this.page.store.number("triggerLevel"),
        this.page.store.number("verticalScale"),
        ownStyle?.colour,
      )
    ) {
      return;
    }
    marker.hidden = hidden;
    if (hidden) {
      return;
    }
    const { center, halfHeight } = this.markerGeometry();
    const level =
      this.page.store.number("triggerLevel") /
      fullScale(this.page.store.number("verticalScale"));
    marker.style.top = `${String(center - Math.max(-1, Math.min(1, level)) * halfHeight)}px`;
    marker.style.setProperty(
      "--marker",
      ownStyle !== undefined
        ? cssColour(ownStyle.colour)
        : `var(${viewColorTokens[this.page.shown.triggerView]})`,
    );
  }
}
