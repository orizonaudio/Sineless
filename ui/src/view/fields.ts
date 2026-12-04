// The number fields: how each shows its setting, steps it, and reads what is typed into it. The
// controls are built from this table, and the tests walk it, so every field is tested.
import { settingOf } from "../../../protocol/src/setting-values.ts";
import {
  settings,
  type NumberSetting,
  type SettingName,
} from "../../../protocol/src/settings.ts";
import {
  formatDb,
  formatPercent,
  formatPitch,
  formatSeconds,
  signed,
  type Quantity,
} from "./format.ts";
import {
  holdOffSteps,
  spanSteps,
  stepFine,
  stepLinear,
  stepThrough,
} from "./steps.ts";

// The trigger Position's steps, a drag or scroll step and its Shift step; the help names them.
export const positionStep = 0.05;
export const positionFineStep = 0.01;

export interface NumberField {
  readonly host: string; // The element the field goes into.
  readonly label: string;
  readonly format: (value: number) => string;
  readonly step: (value: number, delta: number, fine: boolean) => number;
  readonly quantity: Quantity;
  readonly bareScale?: number; // What a bare typed number is in: 0.001 for milliseconds.
  // Typed values must be whole numbers of the bare unit (whole dB, whole percent), as its steps
  // are.
  readonly whole?: boolean;
}

// The trigger level, to its finest step (0.001), wherever it is shown.
export function formatTriggerLevel(value: number): string {
  return signed(value, 3);
}

// The 1-2-5 span steps within a span setting's range.
function stepsOf(name: "triggerSpan" | "freeSpan"): readonly number[] {
  const { minimum, maximum } = settings[name];
  return spanSteps.filter((step) => step >= minimum && step <= maximum);
}

// A span field: Trigger's or Free's, each over the steps of its own range.
function spanField(
  name: "triggerSpan" | "freeSpan",
  host: string,
): NumberField {
  const steps = stepsOf(name);
  return {
    host,
    label: "Time span",
    format: formatSeconds,
    step: (value, delta, fine) =>
      fine ? stepFine(steps, value, delta) : stepThrough(steps, value, delta),
    quantity: "time",
    bareScale: 0.001,
  };
}

export const numberFields: Partial<Record<SettingName, NumberField>> = {
  triggerSpan: spanField("triggerSpan", "span-field"),
  freeSpan: spanField("freeSpan", "free-span-field"),
  verticalScale: {
    host: "scale-field",
    label: "Vertical scale",
    format: formatDb,
    step: (value, delta, fine) =>
      stepLinear(value, delta, fine ? 1 : 3, -60, 6),
    quantity: "level",
    // Whole dB, as the steps: a typed 1.5 would also widen the field.
    whole: true,
  },
  triggerLevel: {
    host: "level-field",
    label: "Trigger level",
    format: formatTriggerLevel,
    step: (value, delta, fine) =>
      stepLinear(value, delta, fine ? 0.001 : 0.01, -1, 1),
    quantity: "number",
  },
  triggerHysteresis: {
    host: "hysteresis-field",
    label: "Trigger hysteresis",
    format: (value) => value.toFixed(3),
    step: (value, delta, fine) =>
      stepLinear(value, delta, fine ? 0.001 : 0.005, 0, 0.5),
    quantity: "number",
  },
  triggerHoldOff: {
    host: "hold-off-field",
    label: "Trigger hold-off",
    format: formatSeconds,
    step: (value, delta, fine) =>
      fine
        ? stepFine(holdOffSteps, value, delta)
        : stepThrough(holdOffSteps, value, delta),
    quantity: "time",
    bareScale: 0.001,
  },
  triggerPosition: {
    host: "position-field",
    label: "Trigger position",
    format: formatPercent,
    step: (value, delta, fine) =>
      stepLinear(value, delta, fine ? positionFineStep : positionStep, 0, 1),
    quantity: "percent",
    bareScale: 0.01,
    // Whole percent, as its steps.
    whole: true,
  },
  concertPitch: {
    host: "concert-pitch-field",
    label: "Concert pitch",
    format: (value) => `${formatPitch(value)} Hz`,
    step: (value, delta, fine) => value + delta * (fine ? 0.1 : 1),
    quantity: "pitch",
  },
};

// A number setting's range, from the settings table, and a value kept within it.
export function range(name: SettingName): NumberSetting {
  return settingOf(name) as NumberSetting;
}

export function clampTo(name: SettingName, value: number): number {
  const { minimum, maximum } = range(name);
  return Math.min(maximum, Math.max(minimum, value));
}
