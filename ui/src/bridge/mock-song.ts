// The song the pictures of the editor and the website's live plugin show: the Live set the trailer
// is filmed from (hero_video_2, editor/showcase/Showcase.mm), its Sineless instances as the mock's
// tracks. Its stems cannot ship (their drums are sample-pack one-shots), so each track here is a
// function of time modelled on them, measured from the stems once by hand (2026-12-17): when each
// sound hits, its pitch, level and decay. The amplitudes and time constants below are tuned against
// the stems, picture against picture; what each sound is for is tested, not these values.
//
// The address chooses the song with a scene (mockScenes): which instance the page is, and which of
// the others it shows. Without one the mock keeps its own test tracks (mockTracks).
import type { Match } from "../../../protocol/src/frame-decoder.ts";

// The song's tempo, which is also the mock's transport's (mockTempo).
export const songTempo = 120;
const beat = 60 / songTempo;
const sixteenth = beat / 4;
// Four bars of 4/4: the song repeats every phrase.
const phraseSixteenths = 64;
const phrase = phraseSixteenths * sixteenth;
// The rate the noise is indexed at, whatever the host's: a hit is the same at every rate.
export const noiseRate = 48000;

// `time` within `period`, from 0: the page asks for times before 0 too (the first bar after a page
// loads, and a view frozen early then panned back).
function wrap(time: number, period: number): number {
  return ((time % period) + period) % period;
}

// The phrase's sixteenths at which a sound hits, from a pattern of sixteenths in each of its bars.
function everyBar(
  pattern: readonly number[],
  bars: readonly number[] = [0, 1, 2, 3],
): number[] {
  return bars.flatMap((bar) => pattern.map((step) => bar * 16 + step));
}

// For each sixteenth of the phrase, the latest of `hits` (sixteenths of the phrase) at or before it:
// before the phrase's first hit, the last of the phrase before, counted back from 0. A table, as the
// page asks for every sample of every lane in each frame.
function hitTable(hits: readonly number[]): Int16Array {
  const sorted = [...hits].sort((a, b) => a - b);
  const table = new Int16Array(phraseSixteenths);
  let step = (sorted.at(-1) ?? 0) - phraseSixteenths;
  for (let at = 0; at < phraseSixteenths; at++) {
    for (const hit of sorted) {
      if (hit === at) {
        step = hit;
      }
    }
    table[at] = step;
  }
  return table;
}

// The latest hit of a table at or before `time`, and the seconds since it.
function lastHit(
  time: number,
  hits: Int16Array,
): { step: number; since: number } {
  const at = wrap(time, phrase) / sixteenth;
  const step = hits[Math.min(phraseSixteenths - 1, Math.floor(at))] ?? 0;
  return { step, since: (at - step) * sixteenth };
}

// Noise for a hit: a hash of the sample index since the hit, from -1 to 1, the same for every hit
// of a track (its seed), linear between samples so that a zoom to the samples draws it as the page
// draws audio.
function hashed(index: number, seed: number): number {
  let value = (Math.imul(index | 0, 0x9e3779b1) ^ seed) >>> 0;
  value = Math.imul(value ^ (value >>> 15), 0x85ebca6b) >>> 0;
  value = Math.imul(value ^ (value >>> 13), 0xc2b2ae35) >>> 0;
  value = (value ^ (value >>> 16)) >>> 0;
  return value / 0x80000000 - 1;
}
export function noise(since: number, seed: number): number {
  const at = since * noiseRate;
  const index = Math.floor(at);
  const fraction = at - index;
  return (
    hashed(index, seed) * (1 - fraction) + hashed(index + 1, seed) * fraction
  );
}
// Noise with its low end taken out, as a hi-hat's: each value less the one before.
function brightNoise(since: number, seed: number): number {
  return 0.5 * (noise(since, seed) - noise(since - 1 / noiseRate, seed));
}

// The kick on every beat: a sine whose pitch falls from 173 Hz to 49 Hz within about 60 ms, at
// 0.77 (-2.2 dB), down to 0.1 by 180 ms and gone by 350 ms. Its phase starts with each hit, and
// where its tail stands against the Sub's free-running 49 Hz follows from the fall: (173 - 49) Hz
// times its 12 ms, about 1.5 cycles.
const kickHits = hitTable(everyBar([0, 4, 8, 12]));
const kickLevel = 0.77;
const kickDecay = 0.09;
const kickEnd = 0.35;
const kickFade = 0.05;
const kickStartHz = 173;
const tailHz = 49;
const kickFall = 0.012;
function kick(time: number): number {
  const { since } = lastHit(time, kickHits);
  if (since >= kickEnd) {
    return 0;
  }
  const cycles =
    tailHz * since +
    (kickStartHz - tailHz) * kickFall * (1 - Math.exp(-since / kickFall));
  return (
    kickLevel *
    Math.exp(-since / kickDecay) *
    Math.min(1, (kickEnd - since) / kickFade) *
    Math.sin(2 * Math.PI * cycles)
  );
}

// The Sub and the Bass play on these sixteenths of every bar: two, two, two, one and one.
const lowNotes = hitTable(everyBar([2, 6, 10, 13, 15]));

// The Sub: a 49 Hz sine running free from time 0, as the stems' does. A beat holds 24.5 of its
// cycles, so against the kick's tail it is opposed on every other beat (the two cancel, down to
// about 21 dB where both sound) and in step on the others: the cancelling the trailer shows. A
// phrase holds 392 cycles, so the song still repeats every phrase. A note starts at 0.57, falls
// about 1.8/s while held and dies away from the next beat line (0.45 to 0.08 over 240 ms). The
// start phase sets which beats cancel; with the kick above, the first and third of each bar, as in
// the stems.
const subPhase = 0;
const subLevel = 0.57;
const subHeldFall = 1.8;
const subRelease = 7.2;
const noteAttack = 0.003;
function subOscillator(time: number): number {
  return Math.sin(2 * Math.PI * tailHz * wrap(time, phrase) + subPhase);
}
function subDryLevel(time: number): number {
  const { step, since } = lastHit(time, lowNotes);
  // Held until the next beat line after the note starts.
  const held = (Math.floor(step / 4) * 4 + 4 - step) * sixteenth;
  const attack = Math.min(1, since / noteAttack);
  return since <= held
    ? attack * subLevel * Math.exp(-subHeldFall * since)
    : subLevel *
        Math.exp(-subHeldFall * held) *
        Math.exp(-subRelease * (since - held));
}
// The first compressor, keyed by the kick: down to about half at 20-40 ms after each beat, back by
// about 160 ms.
const duckDepth = 0.52;
const duckAttack = 0.02;
const duckReturn = 0.08;
function kickDuck(time: number): number {
  const since = wrap(time, beat);
  const shape =
    since < duckAttack
      ? since / duckAttack
      : Math.exp(-(since - duckAttack) / duckReturn);
  return 1 - duckDepth * shape;
}
// The second, 4:1 above 0.4, on the notes' level rather than each sample, so it lowers the level
// without bending the wave, as the real one's release does: a note's 0.57 start reads 0.43.
const compressorThreshold = 0.4;
const compressorRatio = 4;
function compressed(level: number): number {
  return level <= compressorThreshold
    ? level
    : compressorThreshold *
        (level / compressorThreshold) ** (1 / compressorRatio);
}
function subDry(time: number): number {
  return subDryLevel(time) * subOscillator(time);
}
function subDucked(time: number): number {
  return subDryLevel(time) * kickDuck(time) * subOscillator(time);
}
function subAfter(time: number): number {
  return compressed(subDryLevel(time) * kickDuck(time)) * subOscillator(time);
}

// The Bass: 48 Hz, saturated into square-ish cycles, up to full scale, on the Sub's sixteenths
// (held for two, two, two, one and one), pushed out under each kick by its sidechain.
const bassHz = 48;
const bassDrive = 2.5;
const bassLengths = new Map([
  [2, 2],
  [6, 2],
  [10, 2],
  [13, 1],
  [15, 1],
]);
const bassRelease = 0.02;
const bassDuckReturn = 0.04;
function bass(time: number): number {
  const { step, since } = lastHit(time, lowNotes);
  const length = (bassLengths.get(wrap(step, 16)) ?? 1) * sixteenth;
  const gate =
    Math.min(1, since / noteAttack) *
    (since <= length ? 1 : Math.max(0, 1 - (since - length) / bassRelease));
  const duck = 1 - Math.exp(-wrap(time, beat) / bassDuckReturn);
  return (
    (gate *
      duck *
      Math.tanh(
        bassDrive * Math.sin(2 * Math.PI * bassHz * wrap(time, phrase)),
      )) /
    Math.tanh(bassDrive)
  );
}

// The Clap on 2 and 4: three quick bursts of noise 9 ms apart, then a short tail, at 0.38 (-8.5 dB).
const clapHits = hitTable(everyBar([4, 12]));
function clap(time: number): number {
  const { since } = lastHit(time, clapHits);
  let level = 0;
  for (const start of [0, 0.009, 0.018]) {
    if (since >= start) {
      level = Math.max(level, Math.exp(-(since - start) / 0.004));
    }
  }
  const tail = since >= 0.018 ? 0.55 * Math.exp(-(since - 0.018) / 0.05) : 0;
  return 0.41 * Math.max(level, tail) * noise(since, 0x1c1a);
}

// The Snare on 2 and 4, and a fill on the last four sixteenths of the phrase: a 180 Hz body and
// noise, at 0.33.
const snareHits = hitTable([...everyBar([4, 12]), 61, 62, 63]);
function snare(time: number): number {
  const { since } = lastHit(time, snareHits);
  return (
    0.16 * Math.exp(-since / 0.06) * Math.sin(2 * Math.PI * 180 * since) +
    0.2 * Math.exp(-since / 0.07) * noise(since, 0x5a4e)
  );
}

// The Closed Hat on the off-beat eighths: bright noise, at 0.41, gone in about 60 ms.
const closedHatHits = hitTable(everyBar([2, 6, 10, 14]));
function closedHat(time: number): number {
  const { since } = lastHit(time, closedHatHits);
  return 0.45 * Math.exp(-since / 0.02) * brightNoise(since, 0xc1a7);
}

// The Open Hat on the last off-beat of the second and fourth bars: bright noise ringing longer.
const openHatHits = hitTable(everyBar([14], [1, 3]));
function openHat(time: number): number {
  const { since } = lastHit(time, openHatHits);
  return 0.32 * Math.exp(-since / 0.12) * brightNoise(since, 0x0be4);
}

// The Pluck, quiet (-17.8 dB), about 480 Hz: the last off-beat of the first three bars, and the
// third of the fourth.
const pluckHits = hitTable([...everyBar([14], [0, 1, 2]), 58]);
function pluck(time: number): number {
  const { since } = lastHit(time, pluckHits);
  return (
    0.09 *
    Math.exp(-since / 0.08) *
    (Math.sin(2 * Math.PI * 480 * since) +
      0.5 * Math.sin(2 * Math.PI * 960 * since))
  );
}

// The Sweep Up, very quiet (-28.5 dB), rising over the phrase's last three sixteenths.
const sweepStart = 61;
function sweepUp(time: number): number {
  const since = wrap(time, phrase) - sweepStart * sixteenth;
  if (since < 0) {
    return 0;
  }
  const rise = since / ((phraseSixteenths - sweepStart) * sixteenth);
  return 0.038 * rise * rise * brightNoise(since, 0x5eeb);
}

// The Reverse Vocal, swelling at about 1 kHz over the phrase's last five sixteenths and stopping at
// the phrase's end.
const vocalStart = 59;
function reverseVocal(time: number): number {
  const since = wrap(time, phrase) - vocalStart * sixteenth;
  if (since < 0) {
    return 0;
  }
  const rise = since / ((phraseSixteenths - vocalStart) * sixteenth);
  return 0.16 * rise ** 3 * Math.sin(2 * Math.PI * 1000 * since);
}

export interface SongTrack {
  readonly id: number;
  readonly name: string;
  // As Live sends it, the same as the showcase tool's (editor/showcase/Showcase.mm, its members).
  readonly colour: number;
  readonly sample: (time: number) => number;
  // The period a trigger on this track holds still at: a hit per beat, or a held note's cycle.
  readonly triggerPeriod: number;
}

// The set's twelve Sineless instances in Live's track order: the Sub has three, before, between and
// after its two compressors. All mono, as the set's are where the page reads both channels (the
// Kick and the Sub).
export const songTracks: readonly SongTrack[] = [
  { id: 1, name: "Kick", colour: 0xff3a34, sample: kick, triggerPeriod: beat },
  {
    id: 2,
    name: "Sub",
    colour: 0x1ca1e4,
    sample: subDry,
    triggerPeriod: 1 / tailHz,
  },
  {
    id: 3,
    name: "Sub",
    colour: 0x1ca1e4,
    sample: subDucked,
    triggerPeriod: 1 / tailHz,
  },
  {
    id: 4,
    name: "Sub",
    colour: 0x1ca1e4,
    sample: subAfter,
    triggerPeriod: 1 / tailHz,
  },
  { id: 5, name: "Bass", colour: 0x5effe0, sample: bass, triggerPeriod: beat },
  { id: 6, name: "Clap", colour: 0xe45805, sample: clap, triggerPeriod: beat },
  {
    id: 7,
    name: "Snare",
    colour: 0xf39628,
    sample: snare,
    triggerPeriod: beat,
  },
  {
    id: 8,
    name: "Closed Hat",
    colour: 0xfaf734,
    sample: closedHat,
    triggerPeriod: beat,
  },
  {
    id: 9,
    name: "Open Hat",
    colour: 0xf3f975,
    sample: openHat,
    triggerPeriod: beat,
  },
  {
    id: 10,
    name: "Pluck",
    colour: 0x83ff60,
    sample: pluck,
    triggerPeriod: beat,
  },
  {
    id: 11,
    name: "Sweep Up",
    colour: 0x9d9d9d,
    sample: sweepUp,
    triggerPeriod: beat,
  },
  {
    id: 12,
    name: "Reverse Vocal",
    colour: 0xc8c8c8,
    sample: reverseVocal,
    triggerPeriod: beat,
  },
];

export interface MockSceneSpec {
  // The instance the page is.
  readonly own: number;
  // The other instances its Multi shows, ticked.
  readonly shown: readonly number[];
  // What Compare finds of each track against this one; every other track matches nowhere clearly.
  readonly related: Readonly<Record<number, Omit<Match, "offset">>>;
}

// The Sub after a compressor against the Sub before it: the same note at a lower level, so as it
// is, with no offset. The correlations are the signals' own over a phrase, which a test of the
// mock computes.
const sameNote = (correlation: number): Omit<Match, "offset"> => ({
  correlation,
  related: true,
  inverted: false,
});

// What the address's `scene` names.
// - mix: the Kick, with the Bass, the Clap and the Closed Hat: the song's picture.
// - kick-sub: the Kick and the Sub after its compressors, the trailer's "where tracks cancel": the
//   Sub flips against the kick each beat, so no one alignment fixes it, and it is unrelated.
// - sub-compressor: the Sub before its compressors against the Sub after them, for what the
//   compressors take away.
export const mockScenes = {
  mix: { own: 1, shown: [5, 6, 8], related: {} },
  "kick-sub": { own: 1, shown: [4], related: {} },
  "sub-compressor": {
    own: 2,
    shown: [4],
    related: { 3: sameNote(0.99), 4: sameNote(0.99) },
  },
} as const satisfies Record<string, MockSceneSpec>;

export type MockScene = keyof typeof mockScenes;

export function isMockScene(name: string): name is MockScene {
  return Object.hasOwn(mockScenes, name);
}
