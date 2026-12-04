// Status chips of the status bar, derived from the latest frame and the trigger mode.
import { choiceLabels } from "./choice-labels.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";

import { formatSeconds } from "./format.ts";

export interface Chip {
  readonly text: string;
  // What the chip's colour marks: orange for Frozen alone; yellow for a problem in the audio.
  readonly kind?: "frozen" | "problem";
}

// The status bar's chips, and whether the page waits for a trigger: Normal or Single with no
// frame for a while, which also dims the traces.
export interface Status {
  readonly chips: Chip[];
  readonly waiting: boolean;
}

// The trigger modes as the Trigger field and the mode chip name them.
export const triggerModeNames: Readonly<Record<string, string>> =
  choiceLabels.triggerMode;

// How many of the chips, of these widths and with this gap between them, the status bar shows in
// `room`: all of them when they fit; otherwise as many from the first as fit beside the "+n" chip
// (`moreWidth`) that lists the rest, and always the first, so that "+n" never folds a lone chip.
export function shownChipCount(
  widths: readonly number[],
  gap: number,
  moreWidth: number,
  room: number,
): number {
  const total = widths.reduce((sum, width) => sum + width, 0);
  if (total + gap * Math.max(0, widths.length - 1) <= room) {
    return widths.length;
  }
  let shown = 1;
  let used = widths[0] ?? 0;
  while (shown < widths.length - 1) {
    const next = used + gap + (widths[shown] ?? 0);
    if (next + gap + moreWidth > room) {
      break;
    }
    used = next;
    shown++;
  }
  return shown;
}

// Normal and Single show "Waiting" once no frame has arrived for this long. Longer than the time
// between frames while they are made, with room: where the editor draws the traces itself (macOS,
// AD-30) it hands the page a frame once a readout interval (readoutIntervalSeconds, 0.1 s), so the
// page may go that long and one refresh of the slowest display link (20 ms at 50 Hz) between
// frames, which leaves about 130 ms for the frame's way through the host's main thread.
export const waitingAfterSeconds = 0.25;

// Whether lane `index` of `frame` shows samples that are not finite (NaN or infinite).
export function laneHoldsInvalid(frame: Frame, index: number): boolean {
  return index < 32 && (frame.invalidLanes & (2 ** index)) !== 0;
}

export function statusChips(
  frame: Frame | undefined,
  mode: string,
  secondsSinceFrame: number,
  panSeconds: number,
): Status {
  const status = modeChips(frame, mode, secondsSinceFrame, panSeconds);
  // Samples that are not finite reached the measurements, which measure around them. A problem
  // in the audio comes first, so it is never folded away when the chips don't all fit.
  if (
    frame !== undefined &&
    (frame.invalidSamples > 0 || frame.invalidLanes !== 0)
  ) {
    status.chips.unshift({ text: "Invalid samples", kind: "problem" });
  }
  return status;
}

// The span was shortened to what can be kept: a beat span stepped down, or a Free span longer
// than the capture.
const spanLimited: Chip = { text: "Span limited" };
// Beats mode before the host has reported a tempo: nothing is placed until it does.
const noTempo: Chip = { text: "No tempo" };

function modeChips(
  frame: Frame | undefined,
  mode: string,
  secondsSinceFrame: number,
  panSeconds: number,
): Status {
  const chips: Chip[] = [];
  if (frame?.frozen === true) {
    chips.push({ text: "Frozen", kind: "frozen" });
    if (panSeconds > 0) {
      chips.push({ text: `−${formatSeconds(panSeconds)}` });
    }
    if (frame.noTempo) {
      chips.push(noTempo);
    }
    if (frame.limited) {
      chips.push(spanLimited);
    }
    if (frame.partial) {
      chips.push({ text: "Partial" });
    }
    return { chips, waiting: false };
  }
  if (frame?.synced === true && frame.noTempo) {
    return { chips: [noTempo], waiting: false };
  }
  if (frame?.synced === true) {
    chips.push({ text: "Sync" });
    if (frame.limited) {
      chips.push(spanLimited);
    }
    if (frame.partial) {
      chips.push({ text: "Filling" });
    }
    return { chips, waiting: false };
  }
  // The Free time base names itself: only a limited span is said.
  if (frame?.freeRunning === true) {
    return { chips: frame.limited ? [spanLimited] : [], waiting: false };
  }
  const waiting =
    (mode === "normal" || mode === "single") &&
    (frame === undefined || secondsSinceFrame > waitingAfterSeconds);
  if (waiting) {
    chips.push({ text: "Waiting" });
  } else if (frame?.triggered === true) {
    chips.push({ text: "Trig’d" });
  }
  // Named as the Trigger field names it: "Auto", not the setting's value "auto".
  chips.push({ text: triggerModeNames[mode] ?? mode });
  return { chips, waiting };
}
