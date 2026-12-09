// Decodes a display frame encoded in the layout of frame.ts (little-endian).
import { ChannelView, CompareLane, FrameMode } from "./enums.ts";
import {
  FrameFlag,
  frameHeader,
  matchValues,
  type FrameHeaderFieldName,
} from "./frame.ts";

export interface Frame {
  readonly mode: FrameMode;
  readonly triggered: boolean;
  readonly frozen: boolean;
  readonly freeRunning: boolean;
  readonly pointCount: number;
  readonly startFraction: number;
  readonly peak: number;
  readonly rms: number;
  readonly truePeak: number;
  readonly dcOffset: number;
  readonly loudness: number;
  readonly correlation: number;
  readonly synced: boolean;
  readonly limited: boolean;
  readonly partial: boolean; // The sweep's first pass is still filling in.
  // A Beats frame before the host has reported a tempo: no sweep, grid or bar positions.
  readonly noTempo: boolean;
  // Playhead position across the screen in a tempo-synced sweep.
  readonly cursor: number | undefined;
  // A free-running frame on the column grid: the grid's index of its first column.
  readonly gridColumn: number | undefined;
  // Musical context of a synced sweep, in quarter notes.
  readonly cycleStart: number;
  readonly cycleSeconds: number; // The left edge's project time.
  // Frozen in Trigger or Free: how far back the view can be panned (seconds); 0 otherwise.
  readonly panReach: number;
  // Samples not finite (measured around): this track's count in what its readouts measure, and a
  // bit per lane holding any in what the frame shows.
  readonly invalidSamples: number;
  readonly invalidLanes: number;
  // The rate of the audio shown (frozen, the one it was held at), for the frame's times.
  readonly sampleRate: number;
  // The time the whole screen width shows in Trigger or Free: the span, or what is kept of it when
  // `limited`. 0 in a tempo-synced sweep.
  readonly spanSeconds: number;
  // The channel view the readouts and `invalidSamples` measure.
  readonly readoutView: ChannelView;
  // The channel view the trigger reads under the current settings.
  readonly triggerView: ChannelView;
  // Where time zero sits across the unpanned span (0 to 1 from the left): the trigger point in
  // Trigger; undefined in Free and Beats.
  readonly triggerPosition: number | undefined;
  readonly spanQuarterNotes: number;
  readonly barQuarterNotes: number;
  // The part of the span this frame covers, and its length in samples.
  readonly viewStart: number;
  readonly viewEnd: number;
  readonly visibleSamples: number;
  // Points per sample of a raw frame: above 1, the wave between the samples is reconstructed.
  readonly pointsPerSample: number;
  // Points of each view present, keyed by ChannelView; min/max pairs in FrameMode.minMax.
  readonly views: ReadonlyMap<ChannelView, Float32Array>;
  // Multi-track frames: one lane per track instead of views, described by the lanes message
  // with the same laneSet.
  readonly lanes: readonly Float32Array[];
  readonly laneSet: number;
  // Compare frames: the analysis of the compared tracks; their sum is the last lane.
  readonly comparison: Comparison | undefined;
}

export interface Comparison {
  // What the last lane is: the compared tracks' sum, or this track minus the others.
  readonly lane: CompareLane;
  readonly sumGain: number;
  readonly fixedGain: number;
  // A difference frame: the difference's level against this track's, in dB; NaN otherwise.
  readonly nullDepth: number;
  // One per track lane, in lane order; zeros for tracks not compared and for this track.
  readonly matches: readonly Match[];
}

// How a track lines up with this track. Unrelated tracks match nowhere clearly: not `related`,
// with no offset and not inverted.
export interface Match {
  readonly correlation: number;
  readonly related: boolean;
  readonly offset: number; // Samples the track lags this track (negative: it leads).
  readonly inverted: boolean;
}

const offsets = Object.fromEntries(
  frameHeader.fields.map((field) => [field.name, field.offset]),
) as Record<FrameHeaderFieldName, number>;

export function decodeFrame(buffer: ArrayBuffer): Frame {
  if (buffer.byteLength < frameHeader.size) {
    throw new Error(
      `Frame of ${String(buffer.byteLength)} bytes is shorter than its header`,
    );
  }
  const header = new DataView(buffer, 0, frameHeader.size);
  const u8 = (name: FrameHeaderFieldName): number =>
    header.getUint8(offsets[name]);
  const u32 = (name: FrameHeaderFieldName): number =>
    header.getUint32(offsets[name], true);
  const f32 = (name: FrameHeaderFieldName): number =>
    header.getFloat32(offsets[name], true);
  const f64 = (name: FrameHeaderFieldName): number =>
    header.getFloat64(offsets[name], true);

  const mode = u8("mode") as FrameMode;
  const flags = u8("flags");
  const viewMask = u8("views");
  const pointCount = u32("pointCount");
  const valuesPerView = pointCount * (mode === FrameMode.minMax ? 2 : 1);

  let offset = frameHeader.size;
  const next = (): Float32Array => {
    if (offset + valuesPerView * 4 > buffer.byteLength) {
      throw new Error("Frame data is shorter than its header announces");
    }
    const values = new Float32Array(buffer, offset, valuesPerView);
    offset += valuesPerView * 4;
    return values;
  };
  const views = new Map<ChannelView, Float32Array>();
  for (const view of Object.values(ChannelView)) {
    if ((viewMask & (1 << view)) !== 0) {
      views.set(view, next());
    }
  }
  const lanes = Array.from({ length: u8("laneCount") }, next);
  const compared = (flags & FrameFlag.compared) !== 0;
  const matches: Match[] = [];
  if (compared) {
    const count = Math.max(lanes.length - 1, 0);
    if (offset + count * matchValues * 4 > buffer.byteLength) {
      throw new Error("Frame data is shorter than its header announces");
    }
    const values = new Float32Array(buffer, offset, count * matchValues);
    for (let i = 0; i < count; i++) {
      const polarity = values[i * matchValues + 2] ?? 0;
      matches.push({
        correlation: values[i * matchValues] ?? 0,
        related: polarity !== 0,
        offset: values[i * matchValues + 1] ?? 0,
        inverted: polarity < 0,
      });
    }
  }

  const cursor = f64("cursor");
  const gridColumn = f64("gridColumn");
  const triggerPosition = f32("triggerPosition");
  return {
    mode,
    triggered: (flags & FrameFlag.triggered) !== 0,
    frozen: (flags & FrameFlag.frozen) !== 0,
    freeRunning: (flags & FrameFlag.freeRunning) !== 0,
    pointCount,
    startFraction: f32("startFraction"),
    peak: f32("peak"),
    rms: f32("rms"),
    truePeak: f32("truePeak"),
    dcOffset: f32("dcOffset"),
    loudness: f32("loudness"),
    correlation: f32("correlation"),
    synced: (flags & FrameFlag.synced) !== 0,
    limited: (flags & FrameFlag.limited) !== 0,
    partial: (flags & FrameFlag.partial) !== 0,
    noTempo: (flags & FrameFlag.noTempo) !== 0,
    cursor: cursor >= 0 ? cursor : undefined,
    gridColumn: Number.isNaN(gridColumn) ? undefined : gridColumn,
    cycleStart: f64("cycleStart"),
    cycleSeconds: f64("cycleSeconds"),
    panReach: f32("panReach"),
    invalidSamples: u32("invalidSamples"),
    invalidLanes: u32("invalidLanes"),
    sampleRate: f32("sampleRate"),
    spanSeconds: f32("spanSeconds"),
    readoutView: u32("readoutView") as ChannelView,
    triggerView: u32("triggerView") as ChannelView,
    triggerPosition: Number.isNaN(triggerPosition)
      ? undefined
      : triggerPosition,
    spanQuarterNotes: f32("spanQuarterNotes"),
    barQuarterNotes: f32("barQuarterNotes"),
    viewStart: f64("viewStart"),
    viewEnd: f64("viewEnd"),
    visibleSamples: f32("visibleSamples"),
    pointsPerSample: u32("pointsPerSample"),
    views,
    lanes,
    laneSet: u32("laneSet"),
    comparison: compared
      ? {
          lane:
            u32("compareLane") === CompareLane.difference
              ? CompareLane.difference
              : CompareLane.sum,
          sumGain: f32("sumGain"),
          fixedGain: f32("fixedGain"),
          nullDepth: f32("nullDepth"),
          matches,
        }
      : undefined,
  };
}
