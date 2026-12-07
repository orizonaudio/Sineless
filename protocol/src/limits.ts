// Numbers the engine and the UI must agree on. Each is defined here once; the C++ header is
// generated from this list (see cpp-generator.ts), so neither side keeps a copy of its own.

// Three different "too quiet" limits, for three different quantities. For scale: 16-bit dither is
// about -96 dBFS RMS, converter and analog noise floors -110 to -120, 24-bit dither about -144,
// and the residue of a polarity flip after a float gain round trip about -150.
//
// Level readouts (peak, RMS, hover, level cursors) show minus infinity at or below this level
// (dBFS): converter noise floors still read as numbers; 24-bit dither and digital residue do not.
export const levelFloorDbfs = -120;

// A summing gain (a ratio: the sum against unrelated tracks of the same levels, in dB) shows
// minus infinity at or below this: a deep but real null shows its depth, while what is left of
// an exact cancellation after float rounding reads as none. The engine sends gains unfloored (an
// exact cancellation as -Infinity); only the UI's formatter applies this. Compare's null depth
// (the difference of the compared tracks against this track, in dB) is floored here too: the same
// kind of ratio of a combined signal to its parts, with the same residue left by float rounding.
// So is the depth of the sum's shading (the sum's peak level against the louder track's, in dB,
// on the sum's label and in the hover readout): again a combined signal against one of its parts.
export const gainFloorDb = -140;

// Analysis leaves out audio whose RMS level (dBFS) is at or below this: Compare does not match
// tracks there, and the hover readout finds no cycle there. 16-bit dither falls below it.
export const analysisGateDbfs = -90;

// How the hover readout finds a signal's cycles: where it rises through its mean level,
// after first falling this fraction of its peak-to-peak range below it, so noise riding on a
// crossing does not count twice.
export const crossingHysteresis = 0.1;

// A cycle under the hover is steady when a neighbouring cycle lasts within this fraction of it;
// otherwise it has no frequency to show (noise, or several pitches at once).
export const periodTolerance = 0.15;

// Seconds a frozen Trigger or Free view can be panned back through: the longest span, Free's
// longest (settings.freeSpan takes its maximum from here). The freeze holds
// twice pacingDelayCapSeconds more, as the paced edge may stand that far behind the newest audio
// (kSecondsFreezeSeconds). The engine's capture is sized to keep that at 384 kHz, the highest
// rate hosts run at (CaptureRing::capacityFor; the build checks it), so a longer hold needs a
// larger one.
export const frozenHoldSeconds = 4;

// Where the trigger point sits unless the Trigger Position setting says otherwise, as a fraction
// of the span from the left: the setting's default, and where every trigger sat before it was a
// setting, so old projects open as they were. A tenth leaves room to see what led up to the edge
// while most of the screen shows what follows it.
export const defaultTriggerPosition = 0.1;

// The longest span of the Trigger time base (seconds). Longer, a trigger would hold one trace for
// a long time and show little of the signal's change (Auto's wait for an edge grows with the
// span too); the Free time base shows longer spans moving instead.
export const longestTriggerSpanSeconds = 1;

// The shortest span of the Free time base (seconds). A free-running window moves one refresh's
// worth of audio each frame: 16.7 ms at 60 Hz, a sixth of the screen at 100 ms. Shorter, each
// refresh shows a different slice of the waveform, which cannot be read; the trigger is what
// makes a picture there.
export const shortestFreeSpanSeconds = 0.1;

// The most a free-running window's edge trails the newest audio (seconds). Hosts deliver audio in
// blocks, and frames come at display rate; an edge at the newest sample moves by one block on some
// frames and two on others. The edge is paced instead: a steady clock estimates the sample due now
// and the edge stays a measured delay behind it, about a block. The cap covers 4096-sample blocks
// at 44.1 kHz (93 ms), the longest hosts commonly use, with a third more for late deliveries; a
// host whose blocks come further apart steps as before. A freeze holds twice this beyond the
// longest span, so the frozen window is the one last shown.
export const pacingDelayCapSeconds = 0.125;

// Spans shorter than this (seconds) are not paced: below about one frame (11 to 20 ms, as the page
// draws 50 to 90 frames a second) the whole trace is new every frame, and pacing would only show
// it later.
export const pacedSpanMinimumSeconds = 0.02;

// The fewest samples a view can zoom in to, at every span and time base: a few cycles of a
// high-frequency wave on screen (32 samples at 48 kHz is two thirds of a millisecond, about three
// cycles at 5 kHz).
export const minimumViewSamples = 32;

// Once a view shows at most a sample a screen column, the engine sends raw frames: the band-limited
// wave between the samples, not the samples alone, about a point per column and at most
// maxPointsPerSample a sample, so a point lies within a thirty-second of a sample of every crest
// and the curve between points is smooth. At least minPointsPerSample a sample, from that first
// raw zoom: drawn straight between samples, a crest between two would stand up to 2.4 dB (10 kHz
// at 44.1 kHz) lower than in the min/max columns just wider. At 4 points a sample the lines
// between points still read a crest up to 20·log10(cos(π f / 4 fs)) low: 0.14 dB at 10 kHz at
// 44.1 kHz, 0.44 dB at 0.4 of the rate, the step left where zoom crosses from columns to raw.
export const maxPointsPerSample = 16;
export const minPointsPerSample = 4;

// Zoomed in far enough that the wave between the samples is drawn (a raw frame of more than one
// point per sample), each sample is marked with a dot of sampleDotRadius line widths once samples
// stand sampleDotSpacing line widths apart on screen: closer, the dots would merge into a thicker
// line.
export const sampleDotSpacing = 3;
export const sampleDotRadius = 1;

// The most lanes the multi-track view draws: the tracks shown and, with Compare on, the lane it
// adds.
export const maxLanes = 16;
// The most tracks the multi-track view shows, this instance's own included: one fewer than the
// lanes, so that Compare's lane always has a place and turning Compare on never hides a track.
export const maxShownTracks = maxLanes - 1;

// How often readouts are measured and refreshed (seconds): legible while frames arrive faster.
export const readoutIntervalSeconds = 0.1;

// The Meter's loudness, to ITU-R BS.1770: gated loudness of the visible part, from 400 ms blocks
// (loudnessBlockSeconds) starting every 100 ms (loudnessStepSeconds, a 75% overlap) from the
// visible part's start; a view shorter than one block has none. A block's loudness is
// loudnessOffsetLufs + 10·log10 of its K-weighted mean square, Left and Right added (the offset
// makes a 997 Hz sine at 0 dBFS in one channel read −3.01 LUFS). Blocks count only when above the
// absolute gate (loudnessAbsoluteGateLufs) and above the relative gate, loudnessRelativeGateLu
// below the loudness of the blocks above the absolute gate: so silence and quiet stretches do not
// pull a passage's loudness down. All four are the standard's.
export const loudnessBlockSeconds = 0.4;
export const loudnessStepSeconds = 0.1;
export const loudnessOffsetLufs = -0.691;
export const loudnessAbsoluteGateLufs = -70;
export const loudnessRelativeGateLu = -10;

// The Meter's True peak, to ITU-R BS.1770 Annex 2, reads the wave between samples with the
// standard's 4-phase interpolator below truePeakHalfRateHz, with two of its phases (half a sample
// apart) from there, and reads the samples alone from truePeakSampleRateHz: higher rates "require
// proportionately less over-sampling" (the standard), and 192 kHz is the rate its dB TP label asks
// for. The cost per second of audio stays about the same at every rate.
export const truePeakHalfRateHz = 96000;
export const truePeakSampleRateHz = 192000;

// How far apart two tracks may be for Compare to find their offset (seconds, either way), and how
// much audio before the playhead it compares them over.
export const matchReachSeconds = 0.01;
export const matchWindowSeconds = 8;

// How far apart two tracks may be for Compare's Align to find their delay (seconds, either way):
// the latency of an effect between two instances on one track, which reaches tens to hundreds of
// milliseconds (a spectral denoiser 46 ms, a dereverberator 220 ms), far beyond the distance
// between two microphones that matchReachSeconds covers. Not longer: within a longer reach
// repeating material matches a beat away (0.5 s at 120 BPM). Kept apart from matchReachSeconds,
// which the sum's match and Preview fix keep.
export const alignReachSeconds = 0.25;

// Tracks cancel when their sum is more than this many dB quieter than the same tracks would sum
// if unrelated (the summing gain), and reinforce when it is that much louder; within it, summing
// is harmless.
export const summingMarginDb = 1;

// The audible range (Hz): a frequency outside it, from the time cursors or the hover,
// reads "—" and has no note; below 20 Hz a "frequency" is a slow change, above 20 kHz an artefact.
export const lowestAudibleHz = 20;
export const highestAudibleHz = 20000;

// The shortest visible part the Meter measures a DC offset over (seconds): four periods of the
// lowest audible frequency. A mean over part of a cycle reads part of the wave as offset: over
// four periods of a 20 Hz tone of amplitude A, at most A / (4π), 22 dB below its peak, and less
// for higher notes and longer views. Shorter views show "—".
export const dcOffsetMinimumSeconds = 4 / lowestAudibleHz;

// The editor's layout (CSS pixels): its minimum width, which fits the widest toolbar (Trig, the
// Single trigger mode with Re-arm, frozen, in Single or in Multi with Compare on: one width since
// Single's and Multi's summaries share one Views field, as wide as Multi's count of tracks at two
// digits each side, "88 of 88", #425; it leaves 12.2 px in Chromium) with at least 8 px to spare for text that renders wider on another
// platform; the status bar fits too, its chip area being what that bar leaves less the same 8 px
// (ui/src/styles.css, .chips; docs/ui/README.md); its default width,
// the same, as nothing in the window changes with its width; its minimum height, which fits the
// tallest panel in the screen's corner (Time cursors in Beats, Level cursors and the Meter's eight
// rows, measured at 399 px from 9 px below the screen's top) with at least 8 px to spare, rounded up
// to 10;
// the minimum height of a stacked lane; and the height of everything around the screen (toolbar
// and status bar), at most: measured at 82, with room for rounding at other display scales. The
// editor tests check the page against them.
export const defaultEditorWidth = 1040;
export const minimumEditorWidth = 1040;
export const minimumEditorHeight = 500;
export const minimumLaneHeight = 40;
export const chromeHeight = 84;

// Frames are drawn on every n-th display refresh, n the smallest whole number keeping the refresh
// rate divided by n at or below this (the page counts requestAnimationFrame ticks, the macOS editor
// its display link's refreshes), so each frame stays on screen for the same n ticks (#308): a
// frame held for 2, 1, 2 ticks while the playhead moves by the time between frames judders.
// Every tick up to 90 Hz, 50 frames a second at 100 Hz, 72 at 144 Hz. 95 Hz lies between the
// common rates 90 and 100 Hz, and its multiples (190, 285, 380 Hz) between theirs, so a measured
// rate a little off never puts a common display on the wrong side.
export const fullRateUpToHz = 95;
// Once n is set, it changes only when the measured rate is this share past a line, so a rate
// measured near one does not change n back and forth. The common rates lie further from the
// lines (5%).
export const lineHysteresis = 0.02;

// The page's frame around the screen (CSS pixels): the toolbar's and the status bar's heights, the
// screen's margin at each side, its border and its corner radius. The page's stylesheet takes them
// at start-up, and the macOS editor works the screen's rectangle out from them, so the traces it
// draws natively sit exactly in the page's screen. The design tokens hold the same sizes
// (docs/ui/tokens/sineless-tokens.json: toolbar-height, status-height, screen-inset, screen-radius).
export const toolbarHeight = 48;
export const statusBarHeight = 34;
export const screenMargin = 8;
export const screenBorder = 1;
export const screenRadius = 10;

// The screen's grid, which the page and the macOS editor both draw.
//
// Time, in Trig and Free: the screen's width in gridColumnsCoarse, gridColumnsMedium or
// gridColumnsFine equal divisions by the Density. Time labels sit on its fifths
// (timeLabelColumns), which every step's divisions include: four labels at each step, on the
// lines Medium labels, neither crowded at Fine nor thinned at Coarse.
export const gridColumnsCoarse = 5;
export const gridColumnsMedium = 10;
export const gridColumnsFine = 20;
export const timeLabelColumns = 5;

// Level: lines every gridLevelStepDb down from the top of each lane, at most gridLevelsBelowTop
// below it (the trace is linear, so a line d dB down sits at 10^(-d / 20) of the half-lane), at
// every Density. Coarse draws every gridCoarseLevelStride-th of them (6 dB); Fine adds
// gridFineLevelSubdivisions - 1 minor lines inside each step (every 1 dB).
export const gridLevelStepDb = 3;
export const gridLevelsBelowTop = 4;
export const gridCoarseLevelStride = 2;
export const gridFineLevelSubdivisions = 3;
// The closest (CSS pixels) drawn level lines come at each Density before a short lane drops
// some. Medium's 3 dB lines thin to 6 dB, then to the top only, then to none; Coarse's 6 dB lines
// to the top only, then to none. Fine's minor 1 dB lines may come closer than the major lines,
// being minor and drawn only between two of them; those nearest zero, the narrowest, drop first.
// Coarse's and Medium's are equal but kept apart: each is the spacing of its own lines.
export const gridCoarseLineGap = 8;
export const gridMediumLineGap = 8;
export const gridFineLineGap = 6;
// Beats at Fine draws one ladder level finer than Medium only where those lines stay
// this far apart (CSS pixels); closer, it draws Medium's. A time spacing, kept apart from the
// level gaps.
export const gridFineBeatLineGap = 8;

// Compare's cancellation shading, which the page and the macOS editor both draw. Where the sum's
// level falls more than cancellationDb below the louder track's, they cancel strongly: whether or
// not the tracks are related, which says only whether a shift or flip would fix them.
// This is not the summing gain readout's rule (energy against unrelated tracks, ±1 dB), and cannot
// be: a point of the picture holds only peaks. A lane's level at a point is the peak it reaches in
// every window of cancellationWindowSeconds that holds the point (the largest peak in the window,
// at its smallest over the windows), counted in whole points: a dip counts only if it lasts a
// window, so that levels are compared and not instants. A single point compares instants once it
// holds a small part of a cycle or a few samples: tracks out of step are then shaded at each zero
// crossing of their sum, and unrelated ones by chance. The window is a whole cycle at 40 Hz (a
// bass's low E is 41 Hz), so any wave down to there shows its peak in it, and half a cycle, enough
// for a sine, at 20 Hz; shorter would bring those stripes back in the bass register, longer would
// leave a kick's body unmarked. It is also the shortest cancelling marked. Tracks that beat are
// shaded in the dips of their sum. Stretches quieter than cancellationQuietShare of the loudest
// moment (about -26 dB) cancel nothing audible; gaps of up to cancellationBridgedPoints (columns,
// or samples of a raw frame, whatever the points drawn between them) inside a cancelling stretch
// belong to it.
export const cancellationDb = -3;
export const cancellationQuietShare = 0.05;
export const cancellationBridgedPoints = 3;
export const cancellationWindowSeconds = 0.025;

// What the page and the macOS editor draw fainter than the live picture: while Normal mode waits
// for a trigger, the last traces and the shading in a colour moved waitingAlpha of the way from the
// screen's to their own, so the picture reads as old but stays legible, still covering the grid as
// live traces do (sharing a lane, as translucently as they do: overlaidTraceAlpha).
export const waitingAlpha = 0.45;
// In Compare's difference lane, what this track and the others both cover is filled in this
// track's colour moved this share of the way from the screen's to its own, opaque (as the Waiting
// dim moves a colour, above): enough to read as the wave's shape, and dull enough that what only
// one of them covers, in the gained and lost colours, stands out beside it whatever the track's
// own colour is (a red track against the lost colour). Opaque, not see-through, so that the grid
// does not show through it and it sits as the gained and lost parts do.
export const differenceSharedStrength = 0.4;
// The half line width the difference lane's filled parts are drawn with, in device pixels: the
// least at which the inside of a filled part is fully covered (the traces' coverage is this plus
// a half, less the distance from the shape), so a part is its own shape with an edge half a pixel
// soft, not that shape under a trace's line width.
export const filledAreaLineHalf = 0.5;
// In Beats, right of the playhead, the previous cycle's traces and Compare's shading in a colour
// moved previousCycleAlpha of the way from the screen's to their own, so the old cycle reads as old
// beside the new one; they keep their coverage, so they cover the grid as live traces do (in
// Overlay, as translucently), and the grid, its zero lines and labels are not dimmed, so the scale
// stays steady (FR-9.2).
export const previousCycleAlpha = 0.5;
// In Overlay, every trace sharing its lane with another is drawn at this opacity, as a whole: where
// two overlap, the one behind shows through, so each keeps its outline, and a trace's own
// overlapping pieces are no denser. Bright enough that each still reads as a trace, faint enough
// that two overlapping ones both show; it looked right between 0.6 and 0.7, for lines and filled
// traces alike. That takes some trace colours below the 4.5:1 contrast bar for traces, on purpose:
// docs/ui/colour.html leaves out what is set back so that what is behind it shows. A trace alone in
// its lane (a lone overlaid trace, Compare's lane, every stacked trace) stays opaque: nothing lies
// behind it but the screen. So does a highlighted trace (FR-16.4): in front, it is the one to read.
// Limit: many traces of a similar level overlaid still turn opaque inside (ten at 0.65 cover
// 1 − 0.35¹⁰ of a pixel), so the inner ones are not readable at any opacity that leaves one trace
// bright enough (FR-14.2).
export const overlaidTraceAlpha = 0.65;
// While one overlaid trace is highlighted (its lane label under the pointer, or the trace the Hover
// readout reads, FR-16.4), every other trace in its lane is drawn in a colour moved this share of
// the way from the screen's to its own, keeping its coverage, as the previous cycle's is: the
// highlighted one, drawn in front and opaque, stands out, and the others still show where
// they are, each in its own hue. Fainter than the previous cycle's dimming, so a highlighted trace
// stands out more than the new cycle does from the old. The other dimming multiplies on top, so at
// any point the highlighted trace stays the strongest (right of a Beats playhead 0.5 against
// 0.175). Tuned by eye, between about 0.25 and 0.45.
export const highlightOthersAlpha = 0.35;

// Musical positions worked out in floating point (a step's multiples, a view's edges) count as
// whole, or as on an edge, within musicalTolerance quarter notes or steps: far above the rounding
// of a sum of steps, far below the finest grid step (a 1/1024 note).
export const musicalTolerance = 1e-6;

// The frame barcode, drawn on every picture while the diagnostic switch is on and read back from
// screen recordings to count, per refresh, pictures shown, repeated and lost. Each row is a white
// and a black reference cell (the decoder takes its threshold from the picture itself, under
// scaling, colour management and compression), barcodeDataBits value cells, most significant
// first, white for 1, an even parity cell (a misread cell fails it, so a row is rejected rather
// than guessed) and a black end cell (a clipped row reads unreadable, not as a smaller value). 16
// bits wrap after 65,536 pictures, 18 minutes at 60 frames/s, and the drawn-for time, counted in
// barcodeTicksPerMillisecond, after 16.4 s: both far longer than a picture is ever late. A quarter
// millisecond resolves lateness well inside the half refresh it is judged by (2 ms at 240 Hz), and
// is the finest step that still wraps after more than 16 s, so a lateness is unwrapped across 8 s
// either way (to the nearest value within half the range). barcodeCellPixels is a cell's side in device pixels: 4 decoded on every refresh of
// recordings of the owner's external 1x and built-in Retina displays (2026-11-03).
export const barcodeDataBits = 16;
export const barcodeTicksPerMillisecond = 4;
export const barcodeCellPixels = 4;
// The strip's margin beyond the screen's rounded corner (CSS pixels): it sits screenRadius plus
// this from the screen's top and right edges, so the corner's clip and its anti-aliased edge never
// reach a cell. The page and the macOS editor draw it in the same place, which the recordings'
// locator and the native and page picture comparison rely on.
export const barcodeCornerMargin = 2;

type Kind = "double" | "count" | "pixels";

// The list the C++ header is generated from.
export const limits: readonly {
  readonly name: string;
  readonly value: number;
  readonly kind: Kind;
}[] = [
  { name: "levelFloorDbfs", value: levelFloorDbfs, kind: "double" },
  { name: "gainFloorDb", value: gainFloorDb, kind: "double" },
  { name: "analysisGateDbfs", value: analysisGateDbfs, kind: "double" },
  { name: "crossingHysteresis", value: crossingHysteresis, kind: "double" },
  { name: "periodTolerance", value: periodTolerance, kind: "double" },
  { name: "frozenHoldSeconds", value: frozenHoldSeconds, kind: "double" },
  {
    name: "defaultTriggerPosition",
    value: defaultTriggerPosition,
    kind: "double",
  },
  {
    name: "longestTriggerSpanSeconds",
    value: longestTriggerSpanSeconds,
    kind: "double",
  },
  {
    name: "shortestFreeSpanSeconds",
    value: shortestFreeSpanSeconds,
    kind: "double",
  },
  {
    name: "pacingDelayCapSeconds",
    value: pacingDelayCapSeconds,
    kind: "double",
  },
  {
    name: "pacedSpanMinimumSeconds",
    value: pacedSpanMinimumSeconds,
    kind: "double",
  },
  { name: "minimumViewSamples", value: minimumViewSamples, kind: "double" },
  { name: "maxPointsPerSample", value: maxPointsPerSample, kind: "count" },
  { name: "minPointsPerSample", value: minPointsPerSample, kind: "count" },
  { name: "sampleDotSpacing", value: sampleDotSpacing, kind: "double" },
  { name: "sampleDotRadius", value: sampleDotRadius, kind: "double" },
  { name: "maxLanes", value: maxLanes, kind: "count" },
  { name: "maxShownTracks", value: maxShownTracks, kind: "count" },
  {
    name: "readoutIntervalSeconds",
    value: readoutIntervalSeconds,
    kind: "double",
  },
  { name: "matchReachSeconds", value: matchReachSeconds, kind: "double" },
  { name: "matchWindowSeconds", value: matchWindowSeconds, kind: "double" },
  { name: "alignReachSeconds", value: alignReachSeconds, kind: "double" },
  { name: "summingMarginDb", value: summingMarginDb, kind: "double" },
  { name: "loudnessBlockSeconds", value: loudnessBlockSeconds, kind: "double" },
  { name: "loudnessStepSeconds", value: loudnessStepSeconds, kind: "double" },
  { name: "loudnessOffsetLufs", value: loudnessOffsetLufs, kind: "double" },
  {
    name: "loudnessAbsoluteGateLufs",
    value: loudnessAbsoluteGateLufs,
    kind: "double",
  },
  {
    name: "loudnessRelativeGateLu",
    value: loudnessRelativeGateLu,
    kind: "double",
  },
  {
    name: "dcOffsetMinimumSeconds",
    value: dcOffsetMinimumSeconds,
    kind: "double",
  },
  { name: "truePeakHalfRateHz", value: truePeakHalfRateHz, kind: "double" },
  {
    name: "truePeakSampleRateHz",
    value: truePeakSampleRateHz,
    kind: "double",
  },
  { name: "defaultEditorWidth", value: defaultEditorWidth, kind: "pixels" },
  { name: "minimumEditorWidth", value: minimumEditorWidth, kind: "pixels" },
  { name: "minimumEditorHeight", value: minimumEditorHeight, kind: "pixels" },
  { name: "minimumLaneHeight", value: minimumLaneHeight, kind: "pixels" },
  { name: "chromeHeight", value: chromeHeight, kind: "pixels" },
  { name: "fullRateUpToHz", value: fullRateUpToHz, kind: "double" },
  { name: "lineHysteresis", value: lineHysteresis, kind: "double" },
  { name: "toolbarHeight", value: toolbarHeight, kind: "pixels" },
  { name: "statusBarHeight", value: statusBarHeight, kind: "pixels" },
  { name: "screenMargin", value: screenMargin, kind: "pixels" },
  { name: "screenBorder", value: screenBorder, kind: "pixels" },
  { name: "screenRadius", value: screenRadius, kind: "pixels" },
  { name: "gridColumnsCoarse", value: gridColumnsCoarse, kind: "count" },
  { name: "gridColumnsMedium", value: gridColumnsMedium, kind: "count" },
  { name: "gridColumnsFine", value: gridColumnsFine, kind: "count" },
  { name: "timeLabelColumns", value: timeLabelColumns, kind: "count" },
  { name: "gridLevelStepDb", value: gridLevelStepDb, kind: "double" },
  { name: "gridLevelsBelowTop", value: gridLevelsBelowTop, kind: "count" },
  {
    name: "gridCoarseLevelStride",
    value: gridCoarseLevelStride,
    kind: "count",
  },
  {
    name: "gridFineLevelSubdivisions",
    value: gridFineLevelSubdivisions,
    kind: "count",
  },
  { name: "gridCoarseLineGap", value: gridCoarseLineGap, kind: "double" },
  { name: "gridMediumLineGap", value: gridMediumLineGap, kind: "double" },
  { name: "gridFineLineGap", value: gridFineLineGap, kind: "double" },
  { name: "gridFineBeatLineGap", value: gridFineBeatLineGap, kind: "double" },
  { name: "cancellationDb", value: cancellationDb, kind: "double" },
  { name: "waitingAlpha", value: waitingAlpha, kind: "double" },
  { name: "previousCycleAlpha", value: previousCycleAlpha, kind: "double" },
  { name: "overlaidTraceAlpha", value: overlaidTraceAlpha, kind: "double" },
  { name: "highlightOthersAlpha", value: highlightOthersAlpha, kind: "double" },
  { name: "barcodeDataBits", value: barcodeDataBits, kind: "count" },
  {
    name: "barcodeTicksPerMillisecond",
    value: barcodeTicksPerMillisecond,
    kind: "count",
  },
  { name: "barcodeCellPixels", value: barcodeCellPixels, kind: "count" },
  { name: "barcodeCornerMargin", value: barcodeCornerMargin, kind: "pixels" },
  {
    name: "differenceSharedStrength",
    value: differenceSharedStrength,
    kind: "double",
  },
  { name: "filledAreaLineHalf", value: filledAreaLineHalf, kind: "double" },
  { name: "musicalTolerance", value: musicalTolerance, kind: "double" },
  {
    name: "cancellationQuietShare",
    value: cancellationQuietShare,
    kind: "double",
  },
  {
    name: "cancellationBridgedPoints",
    value: cancellationBridgedPoints,
    kind: "count",
  },
  {
    name: "cancellationWindowSeconds",
    value: cancellationWindowSeconds,
    kind: "double",
  },
];
