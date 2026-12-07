// Help texts, shown as tooltips while help is on. An element names its topic with a data-help
// attribute; the nearest such element under the pointer gives the tooltip.

import type { TriggerMode } from "../../../protocol/src/enums.ts";
import {
  alignReachSeconds,
  analysisGateDbfs,
  cancellationDb,
  cancellationWindowSeconds,
  gridColumnsCoarse,
  gridColumnsFine,
  gridColumnsMedium,
  gridCoarseLevelStride,
  gridFineBeatLineGap,
  gridFineLevelSubdivisions,
  gridLevelStepDb,
  matchReachSeconds,
  matchWindowSeconds,
  maxShownTracks,
  minimumViewSamples,
  summingMarginDb,
  dcOffsetMinimumSeconds,
  loudnessBlockSeconds,
} from "../../../protocol/src/limits.ts";
import { settings } from "../../../protocol/src/settings.ts";
import { choiceLabels } from "./choice-labels.ts";
import { positionFineStep, positionStep } from "./fields.ts";
import { formatPercent, formatSeconds } from "./format.ts";
import { beatSpanLabels } from "./musical-grid.ts";

// Whether the page runs on macOS, which names the modifier keys ⌘ and ⌥: the page also runs in
// WebView2 on Windows, which names them Ctrl and Alt.
export const isMac =
  typeof navigator !== "undefined" && /Mac/u.test(navigator.platform);
const tracksShown = String(maxShownTracks);
const reach = formatSeconds(matchReachSeconds);
const alignReach = formatSeconds(alignReachSeconds);
const matchWindow = formatSeconds(matchWindowSeconds);
const margin = String(summingMarginDb);
const shadedUnder = String(-cancellationDb);
const shadedFor = formatSeconds(cancellationWindowSeconds);
const dcMinimum = formatSeconds(dcOffsetMinimumSeconds);
const loudnessBlock = formatSeconds(loudnessBlockSeconds);
const gate = String(analysisGateDbfs).replace("-", "−");
const positionDefault = formatPercent(settings.triggerPosition.defaultValue);
const positionLowest = formatPercent(settings.triggerPosition.minimum);
const positionHighest = formatPercent(settings.triggerPosition.maximum);
const positionCoarse = formatPercent(positionStep);
const positionFine = formatPercent(positionFineStep);
const shortestTriggerSpan = formatSeconds(settings.triggerSpan.minimum);
const longestTriggerSpan = formatSeconds(settings.triggerSpan.maximum);
const shortestFreeSpan = formatSeconds(settings.freeSpan.minimum);
const longestFreeSpan = formatSeconds(settings.freeSpan.maximum);
// The level lines' steps at Coarse, Medium and Fine, in dB.
const coarseLevelDb = String(gridLevelStepDb * gridCoarseLevelStride);
const mediumLevelDb = String(gridLevelStepDb);
const fineLevelDb = String(gridLevelStepDb / gridFineLevelSubdivisions);

// A topic is read in one order: what it is, its choices, what the hand does, then the limits.
export interface HelpChoice {
  readonly name: string; // as the control names it
  readonly text: string; // what it does, a line of a list
}
export interface HelpAction {
  readonly gesture: string; // such as "Double-click" or "⌘ + scroll"
  readonly effect: string; // what it does, a line of a list
}
export interface HelpText {
  readonly title: string;
  readonly lead: string; // one sentence: what this is
  readonly choices?: readonly HelpChoice[];
  readonly actions?: readonly HelpAction[];
  readonly notes?: readonly string[]; // limits and caveats, as sentences
}

// The lead is read first, to decide whether to read on: a short sentence. Past the topic's budget
// (title aside, choice names and gestures counted) a tip stops being quick to read; the longest
// texts are rewritten to fit, not cut.
export const leadWordBudget = 16;
export const topicWordBudget = 70;

// A topic's words in reading order, a part to a line.
export function helpWords(text: HelpText): string {
  return [
    text.lead,
    ...(text.choices ?? []).map(({ name, text }) => `${name} ${text}`),
    ...(text.actions ?? []).map(
      ({ gesture, effect }) => `${gesture} ${effect}`,
    ),
    ...(text.notes ?? []),
  ].join("\n");
}

// A setting's choices, named by its control's labels and in their order, so help and control
// never differ; a value added to the setting needs its text here before it compiles.
function choicesOf<Value extends string>(
  labels: Readonly<Record<Value, string>>,
  texts: Readonly<Record<Value, string>>,
): HelpChoice[] {
  return (Object.entries(labels) as [Value, string][]).map(([value, name]) => ({
    name,
    text: texts[value],
  }));
}

// The beat spans' range, from their labels, and a label's amount alone as it may be typed.
const [shortestBeatSpan] = beatSpanLabels;
const longestBeatSpan: string = beatSpanLabels.at(-1) ?? shortestBeatSpan;
const bareAmount = (label: string) => label.split(" ")[0] ?? label;

// The table for a platform: `mac` names the keys as macOS does, otherwise as Windows does.
export function helpTextsFor(mac: boolean) {
  const command = mac ? "⌘" : "Ctrl";
  const option = mac ? "⌥" : "Alt";
  return {
    help: {
      title: "Help",
      lead: "Turns help on or off: while on, resting on any control explains it.",
    },
    // Shown at once beside the switch when it turns help on.
    helpOn: {
      title: "Help is on",
      lead: "Rest the pointer on any control to see what it does.",
      actions: [{ gesture: "Click ?", effect: "turn help off" }],
    },
    about: {
      title: "About",
      lead: "Shows which version of the plugin this is, as your host lists it.",
      notes: ["Give it when you report a problem."],
    },
    contact: {
      title: "About Us",
      lead: "Opens our website in your default browser.",
    },
    displayMode: {
      title: "Single or Multi",
      lead: "What the screen shows: this track, or the tracks you choose.",
      choices: choicesOf(choiceLabels.displayMode, {
        single: "this track's channels",
        multi: `the tracks with this plugin that you tick in the Views popover, one lane each, showing the channel chosen there, at most ${tracksShown}`,
      }),
      notes: [
        "Keep all instances in the same plugin hosting mode, and put this plugin last on each track so lanes line up.",
      ],
    },
    compare: {
      title: "Compare",
      lead: "In Multi, adds a lane from the tracks shown and measures each against this one.",
      choices: [
        { name: "Sum", text: "their sum: what they do together in a mix" },
        {
          name: "Diff",
          text: "this track minus the others: what an effect between them changed",
        },
      ],
      notes: [
        "In beta. It takes every track shown: tick the ones to compare under Channels.",
        "Open the instance after the effect to read after minus before.",
        "Saved with the project.",
      ],
    },
    traceShape: {
      title: "Traces",
      lead: "How each trace is drawn.",
      choices: choicesOf(choiceLabels.traceShape, {
        line: "the wave as a line",
        filled:
          "the area between the wave and zero, which shows at a glance how far a track reaches and to which side",
      }),
      notes: [
        "Compare's difference is filled either way; its sum follows the style.",
        "Saved with the project.",
      ],
    },
    laneLabels: {
      title: "Labels",
      lead: "Shows each lane's colour and name: the track's in Multi, the channel's in Single.",
      notes: [
        "Several instances on one track are numbered in the order they were added, in shades of its colour.",
        "Off also hides Compare's readouts beside each track; the sum or difference keeps its label.",
        "Overlaid, resting the pointer on a name brings its trace to the front and dims the others.",
        "Saved with the project.",
      ],
    },
    previewFix: {
      title: "Preview fix",
      lead: "Redraws the sum as if every other track were shifted and flipped as suggested.",
      notes: [
        "The summing gain shown is the one that would give.",
        "Apply it in your host, with track delay and a phase or polarity switch.",
      ],
    },
    sumGain: {
      title: "Summing gain",
      lead: "How loud the tracks shown are together, against unrelated signals of the same levels.",
      choices: [
        { name: `Within ±${margin} dB`, text: "harmless" },
        { name: "Above", text: "they reinforce" },
        { name: "Below", text: "they cancel" },
        {
          name: "—",
          text: "they never sound together, or nothing is measured yet",
        },
      ],
      notes: [
        `Measured over the visible part, only where two or more sound together above ${gate} dBFS.`,
        `Shaded yellow where the sum stays over ${shadedUnder} dB under the louder track for ${shadedFor} or more, whatever this reads.`,
      ],
    },
    sumDepth: {
      title: "Deepest cancelling",
      lead: "How far under the louder track the sum falls, at its deepest shaded point.",
      choices: [{ name: "—", text: "nothing is shaded" }],
      notes: [
        "Peak levels over the shading's window, as the shading compares them; not the summing gain.",
        "It counts everything shown, in Beats the dimmed previous pass too.",
        "The hover readout gives it at the pointer: above 0 where the sum is over the louder track, yellow where shaded.",
      ],
    },
    align: {
      title: "Align",
      lead: "Lines each other track up with this one before taking the difference.",
      notes: [
        `Takes out its delay (within ±${alignReach}, to a fraction of a sample) and a flipped polarity; its level stays.`,
        "Only what is drawn and measured changes, never the audio.",
        "Needs audio that does not repeat within its reach; a host that hides an effect's latency leaves no delay to take out.",
        "Saved with the project.",
      ],
    },
    nullDepth: {
      title: "Difference",
      lead: "This track against the others: the lane's colours, and how loud the difference is.",
      choices: [
        { name: "Faint", text: "what both cover" },
        { name: "Green", text: "gained: only the others reach there" },
        { name: "Red", text: "lost: only this track reaches there" },
        {
          name: "dB",
          text: "the difference against this track: −∞ identical, near 0 unrelated or far apart",
        },
        { name: "—", text: "never sounding together, or not measured yet" },
      ],
      notes: [
        `Measured over the visible part, where this track and another sound together above ${gate} dBFS.`,
      ],
    },
    matchDifference: {
      title: "Against this track",
      lead: "What Align takes out of this track.",
      choices: [
        {
          name: "Delay",
          text: `how late it is, within ±${alignReach}; negative is early`,
        },
        { name: "Ø", text: "its polarity is opposite" },
        {
          name: "Unrelated",
          text: "no shift matches clearly; left as recorded",
        },
        { name: "—", text: "not measured yet" },
      ],
      notes: [
        `Over the ${matchWindow} before the playhead or the newest audio, above ${gate} dBFS only.`,
      ],
    },
    match: {
      title: "Against this track",
      lead: "How this track lines up with yours.",
      choices: [
        {
          name: "Offset",
          text: `how late it is, within ±${reach}; negative is early`,
        },
        { name: "Ø", text: "its polarity is opposite" },
        { name: "Likeness", text: "+1 in step, 0 unrelated, −1 opposite" },
        {
          name: "Unrelated",
          text: "no shift makes them match clearly; Preview fix leaves it",
        },
        {
          name: "—",
          text: "they never sound together as they are, or not measured yet",
        },
      ],
      notes: [
        `Over the ${matchWindow} before the playhead (zoomed away, the newest shown), above ${gate} dBFS only.`,
      ],
    },
    tracks: {
      title: "Views",
      lead: "Which tracks Multi shows, and with Compare their sum or difference.",
      notes: [
        "The field counts the tracks shown of those there are.",
        `Channels lists every track with this plugin: tick up to ${tracksShown}. One added later is not ticked.`,
        "What is ticked is not saved with the project.",
      ],
    },
    laneChannel: {
      title: "Measure",
      lead: "Which channel Multi reads, and every lane shows: Left, Right, Mid or Side.",
      notes: [
        "The Meter, the trigger, snapping and Compare read it; in Compare's own lane, snapping reads that lane.",
        "A mono track shows its one channel whatever the choice.",
        "Chosen while frozen, it redraws this track and leaves the others empty until the display resumes.",
      ],
    },
    channelViews: {
      title: "Views",
      lead: "Which channels this track shows, and which one the Meter reads.",
      notes: [
        "The field counts the channels shown of the four.",
        "Tick the channels to show under Channels; one always shows. A mono track has Left alone.",
      ],
    },
    status: {
      title: "Status",
      lead: "What the display is doing.",
      choices: [
        { name: "Trig’d", text: "locked to a trigger" },
        { name: "Waiting", text: "Normal or Single awaits a trigger" },
        { name: "Sync", text: "following the host's beats" },
        {
          name: "Filling",
          text: "a long sweep draws its first pass",
        },
        { name: "Partial", text: "frozen before it did" },
        { name: "Span limited", text: "shortened to what can be kept" },
        { name: "No tempo", text: "none from the host yet" },
        {
          name: "Invalid samples",
          text: "not numbers, or infinite",
        },
      ],
      notes: [
        "The Meter and Compare measure around them; lane labels name their lanes in yellow.",
      ],
    },
    meter: {
      title: "Meter",
      lead: "When on, shows the levels on screen.",
      choices: [
        { name: "Source", text: "the levels' channel, chosen in Measure" },
        { name: "Peak", text: "the highest sample" },
        { name: "True peak", text: "between samples too (BS.1770)" },
        { name: "Crest", text: "true peak over RMS" },
        { name: "DC", text: `the mean; needs ${dcMinimum}` },
        {
          name: "Loudness (L+R)",
          text: `gated, BS.1770; needs ${loudnessBlock}`,
        },
        { name: "Correlation (L/R)", text: "+1 mono-safe, −1 cancels" },
      ],
      notes: [
        "Zoom in to read a passage; deeply zoomed, levels change as you pan.",
        "Loudness and Correlation read both channels, whatever the Source.",
      ],
    },
    screen: {
      title: "Screen",
      lead: "The signal over time.",
      actions: [
        {
          gesture: `${command} + scroll or pinch`,
          effect: "zoom around the pointer",
        },
        { gesture: "Drag across", effect: "zoom to a region" },
        { gesture: "Swipe sideways", effect: "pan" },
        { gesture: "Double-click", effect: "reset" },
      ],
      notes: [
        `Zoom reaches ${String(minimumViewSamples)} samples at any span; the dots are samples, the curve the wave they make, which can overshoot them at sharp edges.`,
        "In Trig and Free, frozen and not zoomed, swipe to look further back.",
      ],
    },
    triggerMarker: {
      title: "Trigger level",
      lead: "The level the signal must cross to trigger.",
      actions: [{ gesture: "Drag up or down", effect: "set it" }],
    },
    timeCursor: {
      title: "Time cursor",
      lead: "A time cursor, for measuring time.",
      actions: [
        {
          gesture: "Drag sideways",
          effect:
            "move it; it snaps to zero crossings and the highest and lowest points",
        },
        { gesture: `${option} + drag`, effect: "place it freely" },
      ],
    },
    levelCursor: {
      title: "Level cursor",
      lead: "A level cursor, for measuring levels.",
      actions: [
        {
          gesture: "Drag up or down",
          effect:
            "move it; it snaps to the highest and lowest levels and to zero",
        },
        { gesture: `${option} + drag`, effect: "place it freely" },
      ],
    },
    resizeGrip: {
      title: "Resize",
      lead: "Drag to resize the window.",
      notes: [
        "It stays wide enough for every control and, with stacked lanes, tall enough for every lane.",
      ],
    },
    triggerSpan: {
      title: "Time span",
      lead: `How much time the screen shows in Trig, from ${shortestTriggerSpan} to ${longestTriggerSpan}.`,
      actions: [
        {
          gesture: "Drag or scroll",
          effect: "step through 1-2-5 values, with Shift finer",
        },
        {
          gesture: "Double-click",
          effect: "type one, such as 20 ms; a number alone is in milliseconds",
        },
      ],
      notes: ["Longer spans are shown in Free."],
    },
    freeSpan: {
      title: "Time span",
      lead: `How much time the screen shows in Free, from ${shortestFreeSpan} to ${longestFreeSpan}.`,
      actions: [
        {
          gesture: "Drag or scroll",
          effect: "step through 1-2-5 values, with Shift finer",
        },
        {
          gesture: "Double-click",
          effect:
            "type one with its unit, such as 2 s; a number alone is in milliseconds",
        },
      ],
      notes: [
        "Shorter spans are shown in Trig, where the trigger holds the trace still.",
      ],
    },
    beatSpan: {
      title: "Span",
      lead: `How many bars the screen shows at the host tempo, from ${shortestBeatSpan} to ${longestBeatSpan}.`,
      actions: [
        { gesture: "Drag or scroll", effect: "change it" },
        {
          gesture: "Double-click",
          effect: `type it, a number alone included: ${bareAmount(longestBeatSpan)} for ${longestBeatSpan}, ${bareAmount(shortestBeatSpan)} for ${shortestBeatSpan}`,
        },
      ],
    },
    timeBase: {
      title: "Time base",
      lead: "How the screen follows time.",
      choices: choicesOf(choiceLabels.timeBase, {
        beats:
          "sweeps in time with the host, bar line to bar line, with a playhead",
        free: "a fixed amount of time ending at the newest audio; times count back from the right edge",
        trigger:
          "a fixed amount of time placed by the trigger, so a repeating signal stands still",
      }),
    },
    verticalScale: {
      title: "Vertical scale",
      lead: "The level at the top of the screen, from −60 to +6 dBFS.",
      actions: [
        {
          gesture: "Drag or scroll",
          effect: "step by 3 dB, with Shift by 1 dB",
        },
        { gesture: "Double-click", effect: "type a level" },
      ],
    },
    viewLeft: {
      title: "Left",
      lead: "Shows or hides the left channel.",
      notes: ["One channel always shows."],
    },
    viewRight: {
      title: "Right",
      lead: "Shows or hides the right channel.",
      notes: ["One channel always shows."],
    },
    viewMid: {
      title: "Mid",
      lead: "Shows or hides the mid signal, (L + R) / 2: what both channels share.",
      notes: ["One channel always shows."],
    },
    viewSide: {
      title: "Side",
      lead: "Shows or hides the side signal, (L − R) / 2, which carries the stereo width.",
      notes: ["One channel always shows."],
    },
    layout: {
      title: "Layout",
      lead: "How the views share the screen.",
      choices: choicesOf(choiceLabels.viewLayout, {
        overlaid: "all views on one screen",
        stacked: "each view in its own lane",
      }),
      notes: [
        "In Multi with Compare on, Overlay gives the tracks the upper half and the sum or difference the lower.",
        "Overlaid traces sharing a lane are see-through, so a trace behind another still shows.",
        "Labels, in the same popover, names each lane.",
      ],
    },
    trigger: {
      title: "Trigger",
      lead: "Decides when the display draws, so a repeating signal stands still.",
      choices: choicesOf(choiceLabels.triggerMode, {
        auto: "draws on every trigger, and without one when none comes",
        normal: "draws only on a trigger; otherwise the last trace stays",
        single: "captures one trace and freezes it; Re-arm waits for the next",
      }),
      actions: [
        {
          gesture: "Click",
          effect: "set the mode, source, slope, level, hysteresis and hold-off",
        },
      ],
      notes: [
        "Shown in Trig only: Beats follows the host tempo, and Free the newest audio.",
      ],
    },
    modeAuto: {
      title: "Auto",
      lead: "Draws on every trigger, and keeps drawing without one when none arrives for a moment.",
      notes: ["The usual choice."],
    },
    modeNormal: {
      title: "Normal",
      lead: "Draws only when the signal triggers; otherwise the last trace stays.",
    },
    modeSingle: {
      title: "Single",
      lead: "Captures one triggered trace and freezes it.",
      notes: ["Re-arm waits for the next."],
    },
    rearm: {
      title: "Re-arm",
      lead: "In Single mode, waits for the next trigger again.",
    },
    triggerSource: {
      title: "Trigger source",
      lead: "Which signal the trigger watches, among the views drawn.",
      notes: [
        "While the one chosen is hidden, it watches the first view drawn.",
        "It changes only what the trigger reads: the Meter, the hover and snapping keep their own channel, chosen in Views, under Measure.",
        "Not used in Multi, which triggers on the channel chosen in the Views popover.",
      ],
    },
    triggerSlope: {
      title: "Slope",
      lead: "Which way the signal must cross the level to trigger.",
      choices: choicesOf(choiceLabels.triggerSlope, {
        rising: "crossing it going up",
        falling: "crossing it going down",
      }),
    },
    triggerLevel: {
      title: "Trigger level",
      lead: "The sample value the signal must cross, from −1 to +1.",
      actions: [
        { gesture: "Drag or scroll", effect: "change it" },
        { gesture: "Double-click", effect: "type it" },
      ],
      notes: ["Or drag the arrow at the screen's left edge."],
    },
    triggerHysteresis: {
      title: "Hysteresis",
      lead: "How far the signal must move away from the level before it can trigger again.",
      notes: ["Raise it when noise causes false triggers."],
    },
    triggerHoldOff: {
      title: "Hold-off",
      lead: "The least time between triggers.",
      actions: [
        {
          gesture: "Drag or scroll",
          effect: "step through 1-2-5 values, with Shift finer",
        },
        { gesture: "Double-click", effect: "type it" },
      ],
      notes: [
        "Use it to lock onto the start of a repeating pattern instead of a hit inside it.",
      ],
    },
    triggerPosition: {
      title: "Position",
      lead: "Where the trigger point sits; the dashed line marks it, and time counts from it.",
      actions: [
        {
          gesture: "Drag or scroll",
          effect: `step ${positionCoarse}, with Shift ${positionFine}`,
        },
        { gesture: "Double-click", effect: "type it" },
      ],
      notes: [
        `From ${positionLowest}, only what follows the trigger, to ${positionHighest}, only what led up to it; ${positionDefault} by default.`,
        "A low position waits longer on long spans, for audio after the trigger.",
        "Frozen, the trace follows, as far as the held audio allows.",
      ],
    },
    hoverReadout: {
      title: "Hover readout",
      lead: "When on, resting the pointer on a trace shows what is under it.",
      notes: [
        "It shows the position, the level, and the length, frequency and note of the cycle around it.",
        "A dotted line marks the column or point read, and a faint band the cycle measured.",
        "Overlaid, the trace read is brought to the front and the others dimmed.",
        "On Compare's sum, also its level against the louder track's.",
      ],
    },
    readoutSource: {
      title: "Measure",
      lead: "The channel the Meter reads: Left, Right, Mid or Side.",
      actions: [{ gesture: "Click", effect: "choose among the views drawn" }],
      notes: [
        "With the views overlaid, the hover and the cursors' snapping read it too; stacked, each lane reads its own trace.",
        "While the one chosen is hidden, the first view drawn is read.",
        "A mono track has only Left. Multi has a Measure row of its own.",
      ],
    },
    grid: {
      title: "Grid",
      lead: "The screen's grid: what it draws, and how closely it divides time and level.",
      actions: [{ gesture: "Click", effect: "choose" }],
    },
    gridType: {
      title: "Grid type",
      lead: "What the grid draws.",
      choices: choicesOf(choiceLabels.gridType, {
        none: "each lane's zero line alone",
        ticks: "the time and level labels, without lines",
        grid: "the time and level lines and their labels",
      }),
    },
    gridDensity: {
      title: "Density",
      lead: "How closely lines divide time and level.",
      choices: choicesOf(choiceLabels.gridDensity, {
        coarse: `${String(gridColumnsCoarse)} divisions, or in Beats one coarser; lines every ${coarseLevelDb} dB`,
        medium: `${String(gridColumnsMedium)}, or in Beats as the zoom gives; every ${mediumLevelDb} dB`,
        fine: `${String(gridColumnsFine)}, or in Beats one finer where lines stay ${String(gridFineBeatLineGap)} pixels apart; Medium's, with ${fineLevelDb} dB lines between them`,
      }),
      notes: [
        "Before the host reports a tempo, Beats divides equally.",
        "Labels follow it; a short lane shows fewer.",
      ],
    },
    beatDivision: {
      title: "Beat division",
      lead: "How Beats divides the beat.",
      choices: choicesOf(choiceLabels.beatDivision, {
        regular: "halves, quarters and finer",
        triplets:
          "thirds, sixths and finer, labelled as fractions of a beat such as +1/3",
      }),
      notes: ["Positions count as before."],
    },
    concertPitch: {
      title: "Concert pitch",
      lead: "The pitch of A4 that note names refer to, from 400 to 500 Hz.",
      actions: [
        {
          gesture: "Drag or scroll",
          effect: "change it, with Shift by 0.1 Hz",
        },
        { gesture: "Double-click", effect: "type it" },
      ],
    },
    freeze: {
      title: "Freeze",
      lead: "Holds the display so you can study it.",
      actions: [{ gesture: "Click again", effect: "go live" }],
      notes: [
        "Scale, views, zoom and cursors keep working, and in Trig and Free you can swipe to look back.",
      ],
    },
    autoFreeze: {
      title: "Auto-freeze",
      lead: "Freezes the display when the host stops, and goes live again when it plays.",
      notes: [
        "On by default.",
        "While stopped it stays frozen even if you play an instrument through the track; click Freeze to go live.",
        "Turning it off stops later freezes and keeps the current one.",
        "A freeze you make yourself is kept.",
      ],
    },
    timeCursors: {
      title: "Time cursors",
      lead: "Two vertical lines, A and B, for measuring time.",
      actions: [{ gesture: "Drag", effect: "move them" }],
      notes: [
        "The readout shows where each is: in Beats on the project's clock, in Trig from the trigger, in Free back from the newest audio.",
        "It also shows the time between them, its frequency and nearest note, the samples between them and, in Beats, the bars and beats.",
      ],
    },
    levelCursors: {
      title: "Level cursors",
      lead: "Two horizontal lines, 1 and 2, for measuring levels.",
      actions: [{ gesture: "Drag", effect: "move them" }],
      notes: ["The readout shows each level in dBFS and the difference in dB."],
    },
  } as const satisfies Record<string, HelpText>;
}

export const helpTexts = helpTextsFor(isMac);

export type HelpTopic = keyof typeof helpTexts;

export function isHelpTopic(name: string): name is HelpTopic {
  return Object.hasOwn(helpTexts, name);
}

// Which topic explains each of a setting's values, or why none lists them. Every setting the
// protocol makes a choice of one value is here: one added without an entry does not compile.
type EnumSetting = {
  [
    Name in keyof typeof settings
  ]: (typeof settings)[Name]["kind"] extends "enum" ? Name : never;
}[keyof typeof settings];

// `labels` names the control's labels where several settings share them (the grid's Time and
// Level).
export const choiceHelp: {
  readonly [Name in EnumSetting]:
    | { readonly topic: HelpTopic; readonly labels?: keyof typeof choiceLabels }
    | { readonly exempt: string };
} = {
  displayMode: { topic: "displayMode" },
  timeBase: { topic: "timeBase" },
  viewLayout: { topic: "layout" },
  traceShape: { topic: "traceShape" },
  triggerSlope: { topic: "triggerSlope" },
  triggerMode: { topic: "trigger" },
  compare: {
    exempt:
      "on and off behind Compare's switch, whose topic explains the lanes it offers",
  },
  compareLane: { topic: "compare" },
  align: { exempt: "an on/off switch, whose topic says what on does" },
  laneLabels: { exempt: "an on/off switch, whose topic says what on does" },
  autoFreeze: { exempt: "an on/off switch, whose topic says what on does" },
  hoverReadout: { exempt: "an on/off switch, whose topic says what on does" },
  meter: { exempt: "an on/off switch, whose topic says what on does" },
  beatSpan: {
    exempt: "a range of twelve spans, named by its shortest and longest",
  },
  triggerSource: { exempt: "channel letters, as the views name them" },
  readoutSource: { exempt: "channel names, explained in the topic's lead" },
  laneChannel: { exempt: "channel names, explained in the topic's lead" },
  gridType: { topic: "gridType" },
  gridDensity: { topic: "gridDensity", labels: "gridDensity" },
  beatDivision: { topic: "beatDivision" },
};

// Each trigger mode's button explains its own mode.
export const triggerModeHelp: Readonly<
  Record<keyof typeof TriggerMode, HelpTopic>
> = {
  auto: "modeAuto",
  normal: "modeNormal",
  single: "modeSingle",
};
