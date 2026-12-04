// The controls of the two bars and their popovers: built once, each showing what the engine
// reports and asking it for a change. Those that follow a setting are shown when the setting
// comes; those that follow the frame (the Measure and Source rows, the Views summary, Freeze) or
// the engine's lists are shown when asked.
import { ChannelView } from "../../../protocol/src/enums.ts";
import { maxShownTracks } from "../../../protocol/src/limits.ts";
import type { SettingValue } from "../../../protocol/src/messages.ts";
import { valueNames } from "../../../protocol/src/setting-values.ts";
import type { SettingName } from "../../../protocol/src/settings.ts";
import { brand } from "@brand/brand.ts";
import { CheckList } from "../components/check-list.ts";
import { fitCutNames } from "../components/cut-name.ts";
import { DragField } from "../components/drag-field.ts";
import { HelpTips } from "../components/help-tips.ts";
import { laneNameNodes } from "../components/lane-name.ts";
import { attachResizeGrip } from "../components/resize-grip.ts";
import { Segmented } from "../components/segmented.ts";
import { StackedSummary } from "../components/stacked-summary.ts";
import { element } from "../dom.ts";
import type { PageState } from "../page-state.ts";
import { choiceLabels } from "../view/choice-labels.ts";
import { clampTo, numberFields, type NumberField } from "../view/fields.ts";
import { parseQuantity } from "../view/format.ts";
import {
  drawsLabels,
  gridChoice,
  gridSettingName,
  isGridSetting,
  type GridSettingKind,
  type TimeBaseName,
} from "../view/grid-settings.ts";
import { type HelpTopic, triggerModeHelp } from "../view/help.ts";
import { Inputs } from "../view/inputs.ts";
import { viewColorTokens } from "../view/lane-sets.ts";
import { cssColour, laneStyles } from "../view/lanes.ts";
import { beatSpanLabels, parseBeatSpan } from "../view/musical-grid.ts";
import {
  viewNames,
  viewOrder,
  viewToggleState,
  type ViewName,
} from "../view/screen-state.ts";
import { triggerModeNames } from "../view/status.ts";

const viewHelp: Record<ViewName, HelpTopic> = {
  left: "viewLeft",
  right: "viewRight",
  mid: "viewMid",
  side: "viewSide",
};
const viewLabels: Record<ViewName, string> = {
  left: "L",
  right: "R",
  mid: "M",
  side: "S",
};
// The views a row offers before a frame says what is read, and on a mono track.
const noViews: readonly ViewName[] = [];
const leftAlone: readonly ViewName[] = ["left"];

// Toolbar fields that open a popover: the field's container, its button and the popover.
const popovers = [
  ["mode-group", "mode-details", "mode-popover"],
  ["time-base-group", "time-base-details", "time-base-popover"],
  ["layout-group", "layout-details", "layout-popover"],
  ["views-group", "views-details", "views-popover"],
  ["trigger-group", "trigger-details", "trigger-popover"],
  ["about-group", "about-details", "about-popover"],
  ["grid-group", "grid-details", "grid-popover"],
] as const;
// The settings chosen in a toolbar field's popover, whose button names the value.
type ChoiceSetting = "displayMode" | "timeBase" | "viewLayout";
interface ChoiceSummary {
  readonly summary: StackedSummary;
  readonly details: HTMLElement;
  readonly word: string;
  readonly labels: Readonly<Record<string, string>>;
}
// The status bar's popovers, which CSS places above their buttons; the others open under their
// field.
const placedByStyle = new Set<string>(["about-popover", "grid-popover"]);

// A typed value that must be a whole number of its bare unit (`scale`: 0.01 for percent): that
// value, divided rather than multiplied back so 57% is 0.57 exactly; undefined if not whole.
function wholeOf(value: number | undefined, scale = 1): number | undefined {
  if (value === undefined) {
    return undefined;
  }
  const units = value / scale;
  const whole = Math.round(units);
  return Math.abs(units - whole) < 1e-9
    ? whole / Math.round(1 / scale)
    : undefined;
}

type Page = Pick<
  PageState,
  "store" | "shown" | "tracks" | "inputChannels" | "askedViews" | "multiMode"
>;

// What the controls ask of the engine and of the page.
export interface ControlsAsk {
  readonly request: (name: SettingName, value: SettingValue) => void;
  readonly showTracks: (ids: readonly number[]) => void;
  readonly freeze: (frozen: boolean) => void;
  readonly arm: () => void;
  readonly contact: () => void;
  readonly resize: (width: number, height: number) => void;
  // A freeze or a re-arm starts unpanned.
  readonly unpan: () => void;
}

export class Controls {
  private readonly page: Page;
  private readonly ask: ControlsAsk;
  private readonly fields = new Map<SettingName, DragField>();
  private readonly segmented = new Map<SettingName, Segmented>();
  // The fields whose button names the value chosen in their popover.
  private readonly choiceSummaries = new Map<ChoiceSetting, ChoiceSummary>();
  private triggerSummary: StackedSummary | undefined;
  // The readouts' channel, the Views popover's Measure row: lit as the frame measured it, not as the
  // setting asks.
  private readoutChoices: Segmented | undefined;
  // What the Measure row last showed: the view lit and the views enabled.
  private readonly readoutRowShown = new Inputs();
  // Freeze's label, "Freeze" or "Frozen", both in one place so freezing resizes nothing (AD-26).
  private freezeLabel: StackedSummary | undefined;
  // The grid's popover: a row per choice, each reading and writing its one setting, in force in
  // every time base, and the field naming the type drawn.
  private readonly gridRows = new Map<
    GridSettingKind | "Division",
    Segmented
  >();
  private gridSummary: StackedSummary | undefined;
  // The trigger's source: lit as the frame's trigger reads, not as the setting asks.
  private sourceChoices: Segmented | undefined;
  // What the Source row last showed: the view lit and the views enabled.
  private readonly sourceRowShown = new Inputs();
  private viewList: CheckList | undefined;
  private beatSpanField: DragField | undefined;
  private beatSpanNames: string[] = [];
  private readonly freezeShown = new Inputs();
  // Compare's switch in the Views popover (Off, or the lane it adds).
  private compareChoice: Segmented | undefined;
  private trackList: CheckList | undefined;
  private readonly viewsSummaryShown = new Inputs();
  // The Views field's names for screen readers, Single's and Multi's: the button carries the
  // current mode's.
  private viewsNames = { single: "", multi: "" };
  // The mode the Views popover's rows last followed, so that a mode change closes it and a
  // setting resent unchanged, or Compare chosen in it, does not.
  private readonly viewsModeShown = new Inputs();

  constructor(page: Page, ask: ControlsAsk) {
    this.page = page;
    this.ask = ask;
    // Tempo sync: the beat span steps through its named values.
    const beatSpanNames = valueNames("BeatSpan");
    const beatSpanField = new DragField({
      label: "Beat span",
      format: (index) => beatSpanLabels[index] ?? "",
      parse: parseBeatSpan,
      step: (index, delta) =>
        Math.min(
          beatSpanNames.length - 1,
          Math.max(0, Math.round(index) + delta),
        ),
      onRequest: (index) => {
        const name = beatSpanNames[Math.round(index)];
        if (name !== undefined) {
          this.ask.request("beatSpan", name);
        }
      },
    });
    element("beat-span-field").append(beatSpanField.element);
    this.attachToPill(beatSpanField, "beat-span-field");
    this.beatSpanField = beatSpanField;
    this.beatSpanNames = beatSpanNames;

    for (const [name, field] of Object.entries(numberFields)) {
      this.numberField(name as SettingName, field);
    }

    // Single's Channels: the four views of this track, those ticked drawn. One stays ticked; a
    // mono track has Left alone, and None and All change nothing there.
    this.viewList = new CheckList(element("channels"), {
      labelledBy: "channels-label",
      onToggle: (id, checked) => {
        const shown = new Set(this.page.askedViews);
        if (checked) {
          shown.add(id as ViewName);
        } else {
          shown.delete(id as ViewName);
        }
        this.showViews(viewOrder.filter((view) => shown.has(view)));
      },
      onNone: () => {
        this.showViews(viewOrder.slice(0, 1));
      },
      onAll: () => {
        this.showViews(viewOrder);
      },
    });

    const segment = (
      name: SettingName,
      host: string,
      choices: [value: string, label: string, help?: HelpTopic | undefined][],
    ) => {
      this.segmented.set(
        name,
        new Segmented(
          element(host),
          choices.map(([value, label, help]) => ({
            value,
            label,
            ...(help === undefined ? {} : { help }),
          })),
          (value) => {
            this.ask.request(name, value);
          },
        ),
      );
    };
    // Display mode, time base and layout: a field naming the value, its popover the choices.
    const choiceField = (
      name: ChoiceSetting,
      id: string,
      host: string,
      word: string,
    ) => {
      const labels = choiceLabels[name];
      segment(name, host, Object.entries(labels));
      this.choiceSummaries.set(name, {
        summary: new StackedSummary(element(`${id}-summary`), labels),
        details: element(`${id}-details`),
        word,
        labels,
      });
    };
    choiceField("displayMode", "mode", "display-mode", "Mode");
    // Multi's Channels: every Sineless instance in the host, those ticked shown as lanes. The
    // list shows what the engine says is shown, and asks it for any change.
    this.trackList = new CheckList(element("tracks"), {
      labelledBy: "tracks-label",
      onToggle: (id, checked) => {
        const asked = Number(id);
        this.showTracks(
          this.page.tracks
            .filter((track) =>
              track.id === asked ? checked : track.shown && !track.own,
            )
            .map((track) => track.id),
        );
      },
      onNone: () => {
        this.showTracks([]);
      },
      onAll: () => {
        this.showTracks(
          this.page.tracks
            .filter((track) => !track.own)
            .map((track) => track.id),
        );
      },
    });
    // One channel for every lane: single choice, unlike Single's views.
    segment(
      "laneChannel",
      "lane-channel",
      viewOrder.map((name) => [name, viewLabels[name]]),
    );
    // Compare's switch chooses the lane it adds too: one control over two saved settings, so the
    // lane last chosen is kept while Compare is off. The lane first, so that the first Compare
    // frame already shows it.
    this.compareChoice = new Segmented(
      element("compare"),
      [
        { value: "off", label: "Off" },
        ...Object.entries(choiceLabels.compareLane).map(([value, label]) => ({
          value,
          label,
        })),
      ],
      (value) => {
        if (value !== "off") {
          this.ask.request("compareLane", value);
        }
        this.ask.request("compare", value === "off" ? "off" : "on");
      },
    );
    segment(
      "traceShape",
      "trace-shape-choice",
      Object.entries(choiceLabels.traceShape),
    );
    segment("laneLabels", "lane-labels-choice", [
      ["off", "Off"],
      ["on", "On"],
    ]);
    choiceField("timeBase", "time-base", "time-base", "Time");
    choiceField("viewLayout", "layout", "layout", "Layout");
    segment(
      "triggerMode",
      "mode",
      Object.entries(choiceLabels.triggerMode).map(([mode, label]) => [
        mode,
        label,
        triggerModeHelp[mode as keyof typeof triggerModeHelp],
      ]),
    );
    this.sourceChoices = new Segmented(
      element("source"),
      viewOrder.map((name) => ({ value: name, label: viewLabels[name] })),
      (value) => {
        this.ask.request("triggerSource", value);
      },
    );
    segment("triggerSlope", "slope", Object.entries(choiceLabels.triggerSlope));
    this.readoutChoices = new Segmented(
      element("readout-source"),
      viewOrder.map((name) => ({ value: name, label: viewLabels[name] })),
      (value) => {
        this.ask.request("readoutSource", value);
      },
    );

    const gridRow = (
      kind: GridSettingKind | "Division",
      host: string,
      labels: Readonly<Record<string, string>>,
    ) => {
      this.gridRows.set(
        kind,
        new Segmented(
          element(host),
          Object.entries(labels).map(([value, label]) => ({ value, label })),
          (value) => {
            this.ask.request(
              kind === "Division" ? "beatDivision" : gridSettingName(kind),
              value,
            );
          },
        ),
      );
    };
    gridRow("Type", "grid-type", choiceLabels.gridType);
    gridRow("Density", "grid-density", choiceLabels.gridDensity);
    gridRow("Division", "beat-division", choiceLabels.beatDivision);
    this.gridSummary = new StackedSummary(
      element("grid-summary"),
      choiceLabels.gridType,
    );
    this.freezeLabel = new StackedSummary(element("freeze-label"), {
      live: "Freeze",
      frozen: "Frozen",
    });
    this.freezeLabel.show("live");

    element("brand-mark").innerHTML = brand.mark;
    element("wordmark").textContent = brand.name;
    document.title = brand.name;
    element("about-name").textContent = brand.name;
    element("about-details").setAttribute("aria-label", `About ${brand.name}`);
    element("contact").textContent = brand.vendor;

    // A field's button opens its popover, and closes any other; a press elsewhere closes it.
    for (const [group, button, id] of popovers) {
      const details = element(button);
      const popover = element(id);
      details.addEventListener("click", () => {
        if (details.getAttribute("aria-disabled") === "true") {
          return;
        }
        const open = popover.hidden;
        for (const [, otherButton, otherId] of popovers) {
          if (otherId !== id) {
            this.closePopover(otherButton, otherId);
          }
        }
        popover.hidden = !open;
        // Names in it are cut to the room they have, which they have only on show.
        fitCutNames(popover);
        details.setAttribute("aria-expanded", String(open));
        this.placePopover(id, group);
      });
      document.addEventListener("pointerdown", (event) => {
        const target = event.target as Node;
        if (
          !popover.hidden &&
          !popover.contains(target) &&
          !details.contains(target)
        ) {
          popover.hidden = true;
          details.setAttribute("aria-expanded", "false");
        }
      });
    }

    element("contact").addEventListener("click", () => {
      this.ask.contact();
      this.closePopover("about-details", "about-popover");
    });

    element("freeze").addEventListener("click", () => {
      const frozen = !this.page.shown.frozen;
      this.ask.unpan();
      this.ask.freeze(frozen);
    });
    attachResizeGrip(element("resize-grip"), (width, height) => {
      this.ask.resize(width, height);
    });
    const help = new HelpTips(element("help-tip"));
    element("help").addEventListener("click", () => {
      const on = element("help").getAttribute("aria-pressed") !== "true";
      element("help").setAttribute("aria-pressed", String(on));
      help.setEnabled(on, element("help"));
    });
    element("hover-toggle").addEventListener("click", () => {
      this.ask.request(
        "hoverReadout",
        this.page.store.get("hoverReadout") === "on" ? "off" : "on",
      );
    });
    element("meter-toggle").addEventListener("click", () => {
      this.ask.request(
        "meter",
        this.page.store.get("meter") === "on" ? "off" : "on",
      );
    });
    element("auto-freeze").addEventListener("click", () => {
      this.ask.request(
        "autoFreeze",
        this.page.store.get("autoFreeze") === "on" ? "off" : "on",
      );
    });
    element("arm").addEventListener("click", () => {
      this.ask.unpan();
      this.ask.arm();
      this.ask.freeze(false);
    });
  }

  // The controls that follow the frame: the Measure row, the Views summary, the Source row and
  // Freeze.
  showFrameControls(): void {
    this.updateReadoutChoices();
    this.updateViewSummary();
    this.updateSourceChoices();
    this.showFreeze();
  }

  // An open popover under its field again, after the window changed size.
  placePopovers(): void {
    for (const [group, , id] of popovers) {
      this.placePopover(id, group);
    }
  }

  private numberField(name: SettingName, spec: NumberField): void {
    const field = new DragField({
      label: spec.label,
      format: spec.format,
      parse: (text) => {
        const value = parseQuantity(text, spec.quantity, spec.bareScale);
        return spec.whole === true ? wholeOf(value, spec.bareScale) : value;
      },
      step: (value, delta, fine) =>
        clampTo(name, spec.step(value, delta, fine)),
      onRequest: (value) => {
        this.ask.request(name, clampTo(name, value));
      },
    });
    element(spec.host).append(field.element);
    this.attachToPill(field, spec.host);
    this.fields.set(name, field);
  }

  // A field in a bar's pill (Span, Scale) answers anywhere on the pill, its icon or label
  // included, which looks like one control; the popovers' fields have no pill.
  private attachToPill(field: DragField, host: string): void {
    const pill = element(host).closest<HTMLElement>(".icon-field");
    if (pill !== null) {
      field.attach(pill);
    }
  }

  // Only the controls that apply are shown. Multi shows each track's lane channel: the channel views
  // and the trigger source do not apply, and the track list (with its lane channel and Compare) does
  // only there.
  private updateMultiControls(): void {
    const multi = this.page.multiMode;
    element("source-row").hidden = multi;
    // One Views field: its popover's rows are the mode's, A4 in both; its button shows the mode's
    // summary, the other's keeping its room out of sight, and the mode's help. The rows are set
    // before the popover can open, as it is placed by its width when it opens.
    if (this.viewsModeShown.changed(multi)) {
      this.closePopover("views-details", "views-popover");
      for (const row of element("views-popover").querySelectorAll<HTMLElement>(
        "[data-mode]",
      )) {
        row.hidden = (row.dataset["mode"] === "multi") !== multi;
      }
      element("views-single").classList.toggle("on", !multi);
      element("views-multi").classList.toggle("on", multi);
      element("views-group").dataset["help"] = multi
        ? "tracks"
        : "channelViews";
      this.nameViews();
    }
    this.updateViewList();
  }

  private closePopover(button: string, id: string): void {
    element(id).hidden = true;
    element(button).setAttribute("aria-expanded", "false");
  }

  // The Views popover's Measure row: lights the channel read and offers only the views drawn (L
  // alone on a mono track, as the Source row), nothing before a Single frame says what is read.
  private updateReadoutChoices(): void {
    const read = this.page.shown.readChannel;
    const offered =
      read === undefined
        ? noViews
        : this.page.inputChannels < 2
          ? leftAlone
          : this.page.shown.views;
    // Touched only when what it shows changes: it is asked on every frame.
    if (this.readoutRowShown.changed(read, offered)) {
      this.readoutChoices?.show(read ?? "");
      this.readoutChoices?.enable((value) =>
        offered.includes(value as ViewName),
      );
    }
  }

  // Single's summary in the Views field: how many of the four views the frame draws (a mono
  // track's one, whatever was asked for), then the channel read, "—" until a Single frame says:
  // "2/4·L", at one width whatever it says. Its name for screen readers says the same in words.
  private updateViewSummary(): void {
    const drawn = this.page.shown.views;
    const read = this.page.shown.readChannel;
    if (!this.viewsSummaryShown.changed(drawn.length, read)) {
      return;
    }
    const text = `${String(drawn.length)} of ${String(viewOrder.length)} channels, measures ${
      read === undefined ? "—" : viewNames[ChannelView[read]]
    }`;
    element("views-shown").textContent =
      `${String(drawn.length)} of ${String(viewOrder.length)}`;
    this.viewsNames.single = `Views: ${text}`;
    this.nameViews();
  }

  // The Views field's name for screen readers: the current mode's summary, in words.
  private nameViews(): void {
    element("views-details").setAttribute(
      "aria-label",
      this.page.multiMode ? this.viewsNames.multi : this.viewsNames.single,
    );
  }

  // Asks the engine to draw `views`, in Single: at least one, and nothing on a mono track, whose
  // one channel is Left whatever was asked for before it turned mono.
  private showViews(views: readonly ViewName[]): void {
    if (views.length > 0 && this.page.inputChannels >= 2) {
      this.ask.request("channelViews", [...views]);
    }
  }

  // Single's Channels list: each view ticked as asked for, in its trace's colour. The last one
  // ticked cannot be unticked, and on a mono track Left alone is ticked and nothing can change,
  // as the other views would only repeat it. The one place that decides, for every case.
  updateViewList(): void {
    const asked = this.page.askedViews;
    const states = viewOrder.map((view) => ({
      view,
      ...viewToggleState(view, asked, this.page.inputChannels),
    }));
    const ticked = states.filter((state) => state.pressed && !state.disabled);
    this.viewList?.show(
      states.map(({ view, pressed, disabled }) => {
        const checked = pressed && !disabled;
        const locked = disabled
          ? "A mono track has one channel"
          : checked && ticked.length === 1
            ? "One channel always shows"
            : this.page.inputChannels < 2
              ? "A mono track has one channel"
              : undefined;
        const name = viewNames[ChannelView[view]];
        return {
          id: view,
          name: () => [document.createTextNode(name)],
          nameKey: name,
          colour: `var(${viewColorTokens[view]})`,
          checked,
          help: viewHelp[view],
          ...(locked === undefined ? {} : { locked }),
        };
      }),
    );
  }

  // Only the Trigger time base is triggered: in Beats and Free the trigger controls are hidden,
  // with their group, so no empty group keeps its space, and the popover closes. Re-arm shows in
  // the Single trigger mode only.
  private updateTriggerControls(): void {
    const triggered = this.page.store.get("timeBase") === "trigger";
    element("trigger-group").hidden = !triggered;
    element("trigger-tools").hidden = !triggered;
    element("arm").hidden =
      !triggered || this.page.store.get("triggerMode") !== "single";
    if (!triggered) {
      this.closePopover("trigger-details", "trigger-popover");
    }
  }

  // Under its field, left-aligned with it as far as the window allows.
  private placePopover(id: string, groupId: string): void {
    const popover = element(id);
    if (popover.hidden || placedByStyle.has(id)) {
      return;
    }
    const group = element(groupId);
    const bar = popover.offsetParent?.clientWidth ?? window.innerWidth;
    const margin = 8;
    const left = Math.min(group.offsetLeft, bar - popover.offsetWidth - margin);
    popover.style.left = `${String(Math.max(margin, left))}px`;
  }

  // Shows a setting on its control and on the controls that follow settings alone.
  showSetting(name: SettingName, value: SettingValue): void {
    if (typeof value === "number") {
      this.fields.get(name)?.show(value);
    } else if (typeof value === "string") {
      this.segmented.get(name)?.show(value);
      if (name === "compare" || name === "compareLane") {
        const lane = String(this.page.store.get("compareLane"));
        this.compareChoice?.show(
          this.page.store.get("compare") === "on" ? lane : "off",
        );
      }
      const field = this.choiceSummaries.get(name as ChoiceSetting);
      if (field !== undefined) {
        field.summary.show(value);
        field.details.setAttribute(
          "aria-label",
          `${field.word}: ${field.labels[value] ?? value}`,
        );
      }
    }
    if (name === "channelViews") {
      this.updateViewList();
    }
    if (name === "triggerMode" || name === "timeBase") {
      this.updateTriggerControls();
    }
    if (name === "displayMode" || name === "compare") {
      this.updateMultiControls();
    }
    if (name === "hoverReadout") {
      element("hover-toggle").setAttribute(
        "aria-pressed",
        String(value === "on"),
      );
    }
    if (name === "meter") {
      element("meter-toggle").setAttribute(
        "aria-pressed",
        String(value === "on"),
      );
    }
    if (name === "autoFreeze") {
      element("auto-freeze").setAttribute(
        "aria-pressed",
        String(value === "on"),
      );
    }
    if (name === "beatSpan" && typeof value === "string") {
      this.beatSpanField?.show(this.beatSpanNames.indexOf(value));
    }
    // One span pill, of the time base's own span; its help names that span.
    if (name === "timeBase") {
      element("span-field").hidden = value !== "trigger";
      element("free-span-field").hidden = value !== "free";
      element("beat-span-field").hidden = value !== "beats";
      element("time-group").dataset.help =
        value === "free"
          ? "freeSpan"
          : value === "beats"
            ? "beatSpan"
            : "triggerSpan";
    }
    this.updateTriggerSummary();
    if (
      name === "laneChannel" ||
      name === "compare" ||
      name === "compareLane" ||
      name === "laneLabels" ||
      name === "displayMode"
    ) {
      this.updateGroupSummary();
    }
    if (name === "timeBase" || isGridSetting(name)) {
      this.updateGridControls();
    }
  }

  // The Trigger field names the mode, as wide as the longest; the popover holds the rest.
  private updateTriggerSummary(): void {
    const mode = this.page.store.get("triggerMode") as string;
    const name = triggerModeNames[mode] ?? mode;
    this.triggerSummary ??= new StackedSummary(
      element("trigger-summary"),
      triggerModeNames,
    );
    this.triggerSummary.show(mode);
    element("trigger-details").setAttribute("aria-label", `Trigger: ${name}`);
  }

  // Multi's summary in the Views field: how many of the host's tracks are shown, as "3 of 7".
  // Its name for screen readers also says the lane channel and what Compare adds.
  updateGroupSummary(): void {
    const channel = this.page.store.get("laneChannel") as ViewName;
    const compare = this.page.store.get("compare") === "on";
    // Before the list comes, this track alone of the one there is known to be.
    const total = Math.max(this.page.tracks.length, 1);
    const shown = Math.max(
      this.page.tracks.filter((track) => track.shown).length,
      1,
    );
    const count = `${String(shown)} of ${String(total)}`;
    element("views-count").textContent = count;
    const lane =
      this.page.store.get("compareLane") === "difference"
        ? "difference"
        : "sum";
    this.viewsNames.multi = `Views: ${String(shown)} of ${String(total)} ${
      total === 1 ? "track" : "tracks"
    }, ${viewNames[ChannelView[channel]]}${compare ? `, Compare ${lane}` : ""}`;
    this.nameViews();
  }

  // Asks the engine to show `ids`, the other tracks, in Multi: at most as many as it shows with
  // this one, the first in the host's order.
  private showTracks(ids: readonly number[]): void {
    this.ask.showTracks(ids.slice(0, maxShownTracks - 1));
  }

  // The Channels list in Multi, as the tracks message has it: each instance with its lane's
  // colour and name, this track's marked and always ticked, and, once as many are ticked as Multi
  // shows, the others not to be ticked.
  updateTrackList(): void {
    const styles = laneStyles(this.page.tracks);
    const full =
      this.page.tracks.filter((track) => track.shown).length >= maxShownTracks;
    this.trackList?.show(
      this.page.tracks.map((track, index) => {
        const style = styles[index] ?? { name: "", colour: 0, instance: 0 };
        const locked = track.own
          ? "This track is always shown"
          : !track.shown && full
            ? `At most ${String(maxShownTracks)} tracks are shown`
            : undefined;
        return {
          id: String(track.id),
          name: (row: HTMLElement) => laneNameNodes(style, true, row),
          nameKey: `${style.name}/${String(style.instance)}`,
          colour: cssColour(style.colour),
          checked: track.shown,
          ...(locked === undefined ? {} : { locked }),
          ...(track.own ? { tag: "this track" } : {}),
        };
      }),
    );
  }

  // The grid's field and popover show the grid drawn. The Density and the Beat division apply only
  // with labels to place (and lines, which come with them); the Beat division in Beats only.
  private updateGridControls(): void {
    const grid = gridChoice((name) => this.page.store.get(name));
    const timeBase = this.page.store.get("timeBase") as TimeBaseName;
    const steps = drawsLabels(grid.type);
    this.gridSummary?.show(grid.type);
    element("grid-details").setAttribute(
      "aria-label",
      `Grid: ${choiceLabels.gridType[grid.type]}`,
    );
    const rows = [
      ["Type", grid.type, () => true],
      ["Density", grid.time, () => steps],
      ["Division", grid.division, () => steps && timeBase === "beats"],
    ] as const;
    for (const [kind, value, enabled] of rows) {
      const row = this.gridRows.get(kind);
      row?.show(value);
      row?.enable(enabled);
    }
  }

  // The Source row lights the view the trigger reads and offers only views drawn: on a mono
  // track L alone, also while the latest frame draws none (no tempo yet), as Single's Channels list does.
  private updateSourceChoices(): void {
    const drawn =
      this.page.inputChannels < 2 ? leftAlone : this.page.shown.views;
    // Touched only when what it shows changes: it is asked on every frame.
    if (this.sourceRowShown.changed(this.page.shown.triggerView, drawn)) {
      this.sourceChoices?.show(this.page.shown.triggerView);
      this.sourceChoices?.enable((value) => drawn.includes(value as ViewName));
    }
  }

  // Freeze's button and label, as the frame says: the engine may freeze or resume on its own.
  private showFreeze(): void {
    const frozen = this.page.shown.frozen;
    if (this.freezeShown.changed(frozen)) {
      element("freeze").setAttribute("aria-pressed", String(frozen));
      this.freezeLabel?.show(frozen ? "frozen" : "live");
    }
  }
}
