// Binary layout of a display frame: a little-endian header, then float32 data for each
// view present in `views` (a ChannelView bit mask), in ChannelView order. Each view holds
// `pointCount` points: a min/max pair per point in FrameMode.minMax, one sample per point in
// FrameMode.raw.
//
// Multi-track frames have `laneCount` above 0 and no views: the data holds that many lanes, one
// per track, in the order of the `lanes` message whose `laneSet` matches the frame's.
//
// Compare frames (flag `compared`) hold one lane per track and then one more, which `compareLane`
// names: the sum of the compared tracks (those whose lanes entry has `compared`), or their
// difference, this track minus the other compared tracks; so `laneCount` is the track count plus
// one. In a sum frame, over the visible part, `sumGain` is the sum's level against the level the
// same tracks would give if unrelated, in dB (0 harmless, below 0 cancelling, -Infinity cancelling
// exactly; NaN when they never sound together), and `fixedGain` the same with every compared track
// corrected as found; `nullDepth` is NaN. In a difference frame `nullDepth` is the difference's
// level against this track's, in dB, over the visible part where this track and another compared
// one sound together (-Infinity when they cancel exactly, NaN when they never sound together), and
// the two gains, not measured there, are NaN. All three are raw: the UI's formatter applies the
// gain floor. After the lane data comes one
// match per track, in lane order, of three float32 values each: the correlation with this track
// (-1 to +1), the offset in samples by which the track lags this track (negative: it leads), and
// its polarity: 1 when it matches this track best as it is, -1 when flipped, 0 when it matches
// nowhere clearly (unrelated sounds; the offset is then NaN). Tracks that are not compared, and
// this track, have no correlation or offset (NaN) and polarity 0; a correlation not measured yet,
// or of tracks that never sound together, is NaN too. In a sum frame the offset is a whole number
// of samples within matchReachSeconds, the one a fix would shift by; in a difference frame it is
// the delay Align takes out (and would, when it is off), to a fraction of a sample and within
// alignReachSeconds.
//
// The visible span starts `startFraction` samples after the first point (sub-sample trigger
// alignment). `peak`, `rms` and `invalidSamples` measure the visible part of `readoutView` (a
// ChannelView): in
// Single the readout source when it is drawn, else the first view drawn; in Multi the lane channel
// (Left on a mono track). `peak` and `rms` are NaN when there is nothing to measure. `triggerView` is the view the trigger reads under the
// current settings: in Single the trigger source when it is drawn, else the first view drawn; in
// Multi the lane channel (Left on a mono track). In Beats and Free, which do not trigger, it still names it. In a tempo-synced sweep, `cursor` is the
// playhead's position across the screen (0 to 1), and -1 otherwise; `cycleStart` is the
// project position of the left edge, `spanQuarterNotes` the span shown and `barQuarterNotes` the
// bar length, all in quarter notes (0 when not synced); `cycleSeconds` is the left edge's project
// time in seconds.
//
// Samples that are not finite (NaN or infinite, from a broken signal upstream) are measured
// around: left out of the readouts and Compare's matches and gains, and drawn as they are.
// `invalidSamples` is how many this track has in what its readouts measure, and `invalidLanes`
// has bit i set when lane i has any in what the frame shows; in Single, which has no lanes, bit 0
// when any trace does.
//
// `sampleRate` is the rate of the audio the frame shows, which turns its samples
// (`visibleSamples`, match offsets) into time: frozen, the rate the audio was held at, which the
// host may have changed since.
//
// `triggerPosition` is where time zero sits across the unpanned span, as a fraction from the
// left: in Trigger, the trigger point of a triggered frame, and, untriggered, where a trigger would
// sit (the Position setting). NaN in Free and Beats, whose time counts back from the right edge or
// follows the host's clock. It lies off 0 to 1 when a held or frozen window could not keep its
// trigger point on screen, and off the setting when a frozen one could not keep it there.
//
// `spanSeconds` is the time the whole screen width shows in Trigger or Free, zoomed or not: the
// span set, or, when the frame is `limited`, what is kept of it. 0 in a tempo-synced sweep, whose
// span is `spanQuarterNotes`.
//
// View zoom: the frame covers the part `viewStart` to `viewEnd` of the span (fractions;
// 0 to 1 unzoomed), which holds `visibleSamples` samples. Raw point k sits at
// viewStart + (k - startFraction) / visibleSamples * (viewEnd - viewStart); min/max columns
// divide the covered part evenly.
//
// `gridColumn`: a free-running frame's columns sit on a grid fixed to absolute sample positions
// (FR-4), and `gridColumn` is that grid's index of the frame's first column: two frames of one
// grid differ by the columns the traces moved, which an editor that draws the traces itself uses to
// move the traces it kept instead of drawing them again (AD-30). NaN in every other frame: a
// triggered or tempo-synced one, a frozen one, and a free-running one that shows raw samples or
// has not yet a span's worth of audio.
//
// `pointsPerSample`: a raw frame (at most as many samples shown as columns) carries the
// band-limited wave between its samples, `pointsPerSample` points per sample, at least
// minPointsPerSample (1 only in a frame of no samples, or a min/max frame). Raw
// point k then sits k / pointsPerSample samples after the first sample, and every
// `pointsPerSample`th point, from point 0, is a sample.

export type FieldType = "u8" | "u16" | "u32" | "f32" | "f64";

export interface FrameField {
  readonly name: string;
  readonly type: FieldType;
  // Set on a field that moves with every frame of a running display: a position within the
  // picture, not the frame's structure or a readout's value. Nothing the page shows follows such
  // a field but its readouts and hover, on their own schedule. Where an editor draws the traces
  // itself and hands the page a copy of a frame only as the page needs one (AD-30), a change in
  // these fields alone is no reason to hand it one at once; a change in any other field is. A
  // field not marked is therefore followed at once, which is the safe default for a new one.
  readonly everyFrame?: true;
}

export const frameHeaderFields = [
  { name: "mode", type: "u8" },
  { name: "flags", type: "u8" },
  { name: "views", type: "u8" },
  { name: "laneCount", type: "u8" },
  { name: "pointCount", type: "u32" },
  { name: "viewStart", type: "f64" },
  { name: "viewEnd", type: "f64" },
  { name: "cycleStart", type: "f64" },
  { name: "cycleSeconds", type: "f64" },
  { name: "cursor", type: "f64", everyFrame: true },
  { name: "gridColumn", type: "f64", everyFrame: true },
  { name: "startFraction", type: "f32", everyFrame: true },
  { name: "peak", type: "f32" },
  { name: "rms", type: "f32" },
  { name: "spanQuarterNotes", type: "f32" },
  { name: "barQuarterNotes", type: "f32" },
  { name: "visibleSamples", type: "f32" },
  { name: "laneSet", type: "u32" },
  { name: "sumGain", type: "f32" },
  { name: "fixedGain", type: "f32" },
  { name: "panReach", type: "f32" },
  { name: "invalidSamples", type: "u32" },
  { name: "invalidLanes", type: "u32" },
  { name: "sampleRate", type: "f32" },
  { name: "spanSeconds", type: "f32" },
  { name: "readoutView", type: "u32" },
  { name: "triggerView", type: "u32" },
  { name: "triggerPosition", type: "f32" },
  { name: "pointsPerSample", type: "u32" },
  { name: "compareLane", type: "u32" },
  { name: "nullDepth", type: "f32" },
  { name: "truePeak", type: "f32" },
  { name: "dcOffset", type: "f32" },
  { name: "loudness", type: "f32" },
  { name: "correlation", type: "f32" },
] as const satisfies readonly FrameField[];

export type FrameHeaderFieldName = (typeof frameHeaderFields)[number]["name"];

// Bits of the `flags` field.
// `freeRunning`: the window ends at the newest audio and moves with it (the Free time base), its
// time read back from the right edge. `synced`: a tempo-synced
// sweep. `limited`: the span was shortened to what can be kept.
// `partial`: a sweep longer than what the capture held is still filling in its first pass.
// `noTempo`: a Beats frame before the host has reported a tempo (an instance it has not played
// through yet): no sweep, grid or bar positions, which a default tempo would make up.
export const FrameFlag = {
  triggered: 1,
  frozen: 2,
  freeRunning: 4,
  synced: 8,
  limited: 16,
  compared: 32,
  partial: 64,
  noTempo: 128,
} as const;

// Values per track in a Compare frame's matches: correlation, offset and polarity. The
// correlation is NaN when the two tracks never sound together, so nothing was measured.
export const matchValues = 3;

const fieldSizes: Record<FieldType, number> = {
  u8: 1,
  u16: 2,
  u32: 4,
  f32: 4,
  f64: 8,
};

export interface FieldLayout {
  readonly name: string;
  readonly type: FieldType;
  readonly offset: number;
  readonly size: number; // Bytes.
  readonly everyFrame: boolean;
}

// Offsets follow the field order. Every field must be naturally aligned.
export function layoutFields(fields: readonly FrameField[]): {
  fields: FieldLayout[];
  size: number;
} {
  let offset = 0;
  const laidOut = fields.map((field) => {
    const size = fieldSizes[field.type];
    if (offset % size !== 0) {
      throw new Error(
        `Frame field '${field.name}' is not aligned to ${String(size)} bytes`,
      );
    }
    const layout = {
      name: field.name,
      type: field.type,
      offset,
      size,
      everyFrame: field.everyFrame === true,
    };
    offset += size;
    return layout;
  });
  return { fields: laidOut, size: offset };
}

export const frameHeader = layoutFields(frameHeaderFields);
