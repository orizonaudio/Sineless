# Sineless: Design Document

| | |
| --- | --- |
| Status | Reference: an overview of the product and the reasons behind it, brought up to date with the code a few times a year |
| Last synced with | 0.5.1 (protocol version 6, state version 2), on 2026-10-17 |
| Structure | [arc42](https://arc42.org), sections 1–12 |
| Authoritative sources | Values the engine and UI share: `protocol/src/limits.ts`. Settings: `protocol/src/settings.ts`. Messages and frames: `protocol/src/messages.ts`, `protocol/src/frame.ts`. Test levels and CI: [CONTRIBUTING.md](../CONTRIBUTING.md). Host results: [HOSTS.md](../HOSTS.md). Where this document restates a value, those files win. |

This document records what Sineless must do, how it is built and why, for contributors and
agents who want the whole picture without reading the whole repository. It is not updated with
every change, so details may lag behind the code: where the two differ, the code and the sources
above are right.

**Contents.** 1 Introduction and goals (requirements, settings, user interface) · 2 Constraints ·
3 Context and scope · 4 Solution strategy · 5 Building blocks · 6 Runtime view · 7 Deployment ·
8 Crosscutting concepts · 9 Architecture decisions · 10 Quality requirements · 11 Risks and
technical debt · 12 Glossary.

**Where to start.**

- Contributing a change: 1.2.1 (what each mode and time base does), 5, 6, 8.2 and 8.6.
- Checking a change against the requirements: 1.2, 1.5, 8.4, 8.6 and 10.2.
- Revisiting a decision: 9 and 11.

IDs: FR functional requirement, QG quality goal, C constraint, AD architecture decision, QS
quality scenario, R risk. IDs are stable: a removed one is not reused.

## 1. Introduction and goals

### 1.1 Purpose

An open-source oscilloscope and multi-track analyser, as a VST3 plugin and, on macOS, an Audio
Unit, that displays the audio on its input in real time and passes it through unchanged, with zero
latency.

| | |
| --- | --- |
| Product | Sineless |
| Vendor | Orizon Audio |
| Bundles | `Sineless.vst3`; macOS bundle identifier `com.orizonaudio.sineless`. On macOS also the Audio Unit `Sineless.component`, bundle identifier `com.orizonaudio.sineless.component` |
| VST3 subcategory | `Fx\|Analyzer` |
| Audio Unit | Effect (`aufx`), subtype `Snls`, manufacturer `Oriz`, factory `SinelessFactory`; the codes are saved in projects and never change |
| Repository | github.com/orizonaudio/Sineless |
| Release assets | `Sineless-<version>-macOS.zip`, `Sineless-<version>-Windows.zip`, `Sineless-<version>-web.zip` (the editor's page for a browser), `Sineless-screenshot.png` (the README's picture), `SHA256SUMS.txt`, build provenance |

The CMake project (`OrizonOscilloscope`) and npm package (`orizon-oscilloscope`) keep their
original internal names.

### 1.2 Functional requirements

Each requirement is numbered for reference from tests, issues and commits; long requirements have
numbered parts. "Verified by" names the main tests; it is a pointer, not the full list.

**Display modes and time bases.** Most requirements depend on two settings: the display mode
(Single, Multi; Multi with the Compare switch on adds Compare) and the time base (Beats, Free, or
Trigger, labelled "Trig" in the UI).
In Trigger the window is *triggered*; in Free it *runs free*; in Beats the display *sweeps*.
"Single" is both a display mode and a trigger mode; this document always says which. Section 1.2.1
gives, for each combination, what the trigger reads, what readouts measure, what cursors snap to
and what a freeze holds.

#### 1.2.1 Behaviour by mode and time base

| | Trigger | Free | Beats (sweep) |
| --- | --- | --- | --- |
| **Single display mode**: trigger reads | Trigger source, when drawn | — | — |
| **Single display mode**: the Meter; overlaid, cursor snap and hover | The Measure choice, when drawn | Same | Same |
| **Multi** (Compare on or off): trigger reads | This track's lane channel | — | — |
| **Multi** (Compare on or off): readouts, cursor snap | This track's lane channel; in Compare's own lane, Compare's (FR-15.1) | Same | Same |
| Freeze holds | Newest 4.25 s (4 s to pan through); lanes 1 s more | Same | Readable capture (7/8); sweep image kept |
| Pan while frozen | Yes, not zoomed | Yes, not zoomed | No |
| Time labels (Grid type Ticks or Grid) | From the trigger point | Back from the right edge | bar.beat over project time |

The trigger source picks only the channel the trigger reads. Like Measure, it is used only
while its view is drawn; otherwise the trigger reads the first view drawn, and the frame names the
view read, which the level marker takes the lane and colour of. Measure (the readout source
setting), chosen in the Views popover's Measure row, beside the views it can read, is read only while
its view is drawn; otherwise the first view drawn (L, R, M, S order) is read, and the choice applies
again once its view is drawn again. The frame names the channel read, the *readout channel*, which
the Views field names after the views drawn, so it is always a drawn trace. On a mono track, L takes the place of the trigger source and
of the readout channel in Single display mode. In stacked lanes, level cursors snap to each lane's
own trace and the hover reads the lane under the pointer; so does Compare's lane, which has a place
of its own when the tracks are overlaid (FR-15.1). Holds keep 7/8 of the capture because the audio thread keeps writing into the
last eighth while a freeze copies (5.2, CaptureRing).

#### 1.2.2 Requirements

| ID | Requirement | Verified by |
| --- | --- | --- |
| FR-1 | Accepts a mono or stereo main input (one input and one output bus, of the same arrangement) and passes it to the output bit-exactly, in 32- or 64-bit as the host processes, with zero latency. Channels the host flags silent are captured as silence and the flags are passed on. There is no bypass of its own: the host's bypass applies. | `formats/vst3/tests/ProcessorTests.cpp` |
| FR-2 | Draws the input as a time-domain trace with an adjustable vertical scale (top of screen −60 to +6 dBFS) and span. The visible span (full screen width) is the time base's own: in Trigger from 0.5 ms to 1 s (`longestTriggerSpanSeconds`), in Free from 100 ms (`shortestFreeSpanSeconds`) to 4 s, and in Beats a beat span (FR-9). Each time base keeps its span, so returning to one brings its span back. | `AnalyzerTests`, `ui/tests/app/controls.test.ts` |
| FR-3 | In the Trigger time base the window is placed by an edge trigger with level, slope, hysteresis and hold-off, in one of three modes. **Auto** triggers on edges, and draws untriggered if no edge arrives within the larger of the span and 100 ms. **Normal** draws only on a trigger and otherwise holds the last trace; switched to from Free or Beats, it first shows the newest span, untriggered. **Single** (the trigger mode) arms, captures one triggered frame and then freezes; Re-arm arms it again. The trigger point sits where the Position setting places it, 0 to 100% of the span from the left edge (default `defaultTriggerPosition`, 10%), and a triggered trace is drawn once the part of the span after its trigger has arrived, and the 16 samples after the span that the wave between samples reads there (AD-32; 0.36 ms at 44.1 kHz), so a triggered trace, and Single's freeze of it, has them; Auto's timeout counts from the last edge that could be drawn. The frame says where the trigger point is (`triggerPosition`), and the page draws the dashed line and counts time from there; an untriggered frame counts from the Position too. A trace Normal or Auto holds keeps its trigger point until the next trigger; a frozen view keeps its trigger point at the Position, as far as the audio held after it allows. A sample that is not finite neither arms nor crosses. The trigger is off in Beats and Free, and its controls and Re-arm show in Trigger only. | `TriggerTests`, `AnalyzerTests` |
| FR-4 | In the Free time base the window *runs free*, whatever the trigger mode: it ends at the newest audio and moves with it. It shows exactly the span, on columns on a grid fixed to absolute sample positions (column *k* covers ⌊*k*·span/columns⌋ onwards), so the trace does not shimmer, and moves by whole columns, which an editor that draws the traces itself relies on to keep them between frames (AD-30); time labels (when the grid type draws labels: Ticks, Grid) and hover read back from the right edge; a freeze keeps the right edge, also when Trigger is then chosen (its span then ends there); no chip names it, as the time base's button does. Live, the right edge is *paced* (AD-29): it moves evenly between the host's blocks, a measured delay (about a block, at most `pacingDelayCapSeconds`) behind the newest audio, never past it; the newest sample offline, before the block clock locks, and for spans under `pacedSpanMinimumSeconds`. Auto drawing untriggered ends at the paced edge too. Where the editor draws the traces itself (macOS 14+ and Windows, AD-30) each frame reads the edge at the display clock's time, so successive frames move by their refreshes' worth of audio, to within QS-14. | `FreeRunningTests`, `AnalyzerTests`, `PacedAnalyzerTests`, `MotionTests`, `FramePacingTests`, `WakeGridTests` |
| FR-5 | Channel views L, R, Mid = (L+R)/2 and Side = (L−R)/2, overlaid or stacked, with the trigger source selectable among the views drawn. On a mono track only L exists: it is drawn, triggered on and measured, and the other views are disabled. Each trace is drawn in the style chosen (Traces, in the Layout popover, saved with the project): its wave as a line, or filled, the area between the wave and the zero line, clamped to zero at every pixel so a wave crossing zero between two samples fills only up to the wave, with an edge as soft as the difference lane's (`filledAreaLineHalf`) and no line along it; zoomed in to the samples, their dots sit on the area's edge. Overlaid, every trace that shares its lane with another is drawn translucent as a whole, at `overlaidTraceAlpha`, so where traces overlap the one behind shows through; a trace alone in its lane (a lone overlaid trace, Compare's lane, every stacked trace) has nothing behind it and is opaque, as is a highlighted one (FR-16.4). Each trace stays within its lane: with the vertical scale raised, a wave louder than its lane is cut at the lane's edge, past which it draws no further than its own line would (its half width, a dot's radius where samples are dotted, and a pixel), so a loud view does not hide the lanes beside it. Views apply in Single display mode, where they are ticked in the Views popover's Channels list (one always stays ticked; a mono track has Left alone); Multi shows each track's lane channel (FR-14.2). | `ChannelViewsTests`, `ui/tests/app/mono.test.ts` |
| FR-6 | Freeze holds recent audio, and scale, views, zoom, cursors and readouts keep working on it; Multi's lane channel chosen while frozen redraws this track's lane, and leaves the other tracks' lanes empty until the display resumes, as their audio is held in the channel shown at the freeze alone (a mono track's lane stays). A track ticked while Multi is frozen (FR-14.1) shows an empty lane until the display resumes, also when unticked and ticked again, as none of its audio was held at the freeze; the lanes Multi has when it comes on in a display frozen in Single are held then, and drawn. In Trigger and Free a freeze holds the newest 4 s (`frozenHoldSeconds`), which can be panned back through while not zoomed, as far as the frame's pan reach, and twice `pacingDelayCapSeconds` more, so that freezing a paced window keeps the window last shown. In Beats it holds what the capture holds (FR-9.6). A frozen view keeps the sample rate its audio was recorded at. Freeze is never saved. | `HoldBufferTests`, `ui/tests/app/frozen-pan.test.ts`, `held-rate.test.ts` |
| FR-7 | The Meter: with its toggle on (saved, off by default), a panel in the screen's top-right corner, above the cursor readouts, titled Meter, names the readout channel (1.2.1) in its first row (Source: Left, Right, Mid or Side in Single display mode, where the readout source chooses it; "This track (Mid)", the lane channel, in Multi; "—" before any frame) and shows of that channel: the sample peak (Peak) and the true peak (True peak, dBTP) and the RMS in dBFS, their crest factor in dB (Crest: the true peak's level over the RMS's, from the levels as measured and rounded once, so a sine reads 3.0 to 3.2 dB, the standard interpolator's ripple; "—" when either has no level, not measured or −∞ at the level floor, as silence is), and its DC offset (DC, the mean, as a signed percentage of full scale; "—" over less than `dcOffsetMinimumSeconds`, four periods of the lowest audible note, where part of a cycle would read as offset). Of the track's Left and Right whatever the readout channel (a mono track's one channel), it shows the gated loudness (Loudness (L+R), LUFS) and their correlation at zero offset (Correlation (L/R), −1 to +1; the labels say both channels are read, on a mono track too, so the panel keeps its width: +1 the same in both, mono-compatible; 0 unrelated; −1 cancelling in mono; "—" on a mono track or where the two never both sound: each above the analysis gate and within 60 dB of its loudest 10 ms block). True peak is ITU-R BS.1770 Annex 2's: its 48-tap interpolator at 4 points a sample below `truePeakHalfRateHz`, 2 below `truePeakSampleRateHz`, the samples alone from there, and never below the sample peak; it can read a steady tone up to 0.25 dB either side of its amplitude (the filter's ripple and gain), so it matches other true-peak meters, not the display's wave, which the hover reads (AD-32). Loudness is BS.1770's gated loudness of the visible part: K-weighting (the standard's analog prototype at every rate), `loudnessBlockSeconds` blocks every `loudnessStepSeconds` from the visible part's start, a trailing part shorter than a block left out, the absolute (`loudnessAbsoluteGateLufs`) and relative (`loudnessRelativeGateLu`) gates; "—" under one block or when no block passes the gates; the filters settle on the audio before the view where it is held (in Trigger and Free, this track's audio as the Meter has followed it, at least 0.1 s; in Beats, the sweep to its left), so a view of silence just after loud audio reads the filters' tail in its first block (8.6). They cover the visible part, zoomed or not, live and frozen, in every display mode and time base: the samples whose positions lie on screen, so a zoom onto a passage reads that passage, as Compare's summing gain (FR-15.3) and the hover do; on a deep zoom they describe a few samples and change as the view pans (help says so). They refresh every 0.1 s of audio (`readoutIntervalSeconds`), whenever the zoom changes, and on every frame while frozen; switched on, the Meter shows the Peak and RMS last taken at once and its other rows from the next frame. (Until #420 they covered the whole span whatever the zoom, a choice no record explains: the steady numbers it gave described audio not on screen; and they were indicative, with no true peak or loudness.) With the Meter off the engine measures the Peak, the RMS and the count of samples that are not finite, of the readout channel alone, for the Invalid samples chip and for the levels shown as the Meter is switched on; it measures the true peak, the DC offset, the loudness and the correlation only while the Meter is on, as nothing else shows them and they are most of the Meter's cost (the frame carries NaN for them otherwise), and switching it on measures in the next frame. It then keeps their statistics per 10 ms block, so that a readout measures the audio that arrived since the last one and reads the samples at the view's edges, whatever the span, zoom or pan: of the sweep in Beats, and in Trigger and Free of this track's captured audio, which the blocks follow for as much as a freeze there holds (4.25 s), so that a freeze and a frozen pan measure nothing again. There is no frequency readout: the time cursors (FR-12.1) and the hover readout (FR-16.1) give the frequency where the signal repeats. Samples that are not finite are left out of every measurement (entering the K-weighting filters as 0), counted where the readout channel holds one, and while the Meter is on where Left or Right does, and reported (8.6; the Invalid samples chip, 1.5). | `MeterTests`, `MatrixTests` (`MeterView`, `MeterRows`, `MeterOff`, `MeterStream`, `MeterSwitch`, `BrokenChannel`), `SignalCorpusTests`, `ui/tests/crest-factor.test.ts`, `ui/tests/formatters.test.ts`, `ui/tests/app/meter.test.ts` |
| FR-8 | All settings (table below) are saved with the host project as plugin state; none is a host-automatable parameter. A value is accepted only if finite and in range (enum and flag values integral, flags non-empty); an invalid value is refused, not clamped. | `StateTests`, `SettingsTests`, `setting-values.test.ts` |
| FR-9 | Tempo sync (Beats time base). | `SweepTests`, `SweepImageTests`, `TimelineTests`, `MatrixTests` |
| FR-9.1 | The span is a beat span, in bars of the host time signature, from 1/8 bar to 16 bars (1.3), at the host tempo; a beat is a quarter note. Typed, a span may be its number alone ("16", "1/4"). The display sweeps: the left edge is the start of the current cycle, aligned to multiples of the span from the project start. Until the host has reported a tempo (an instance it has not played through yet), nothing musical is placed: no sweep, beats, bars or bar labels, and the UI says so ("No tempo"); the grid shows the equal divisions of the grid Density, as in Trigger and Free. | `AnalyzerTests`, `ui/tests/app/no-tempo.test.ts` |
| FR-9.2 | A playhead line follows the host position, with the current cycle to its left and the previous cycle to its right, its traces (and in Compare the shading) dimmed, their colour moved `previousCycleAlpha` of the way from the screen's and still covering what is under them as live traces do (overlaid, as translucently, and with one trace highlighted the others dimmed further, FR-16.4); the grid, the zero lines and the labels are not dimmed, so the scale stays steady across the playhead. As on a sweeping scope, what is drawn stays in place until the playhead passes it again, also when the transport jumps (stop and play, loops, relocation): audio is placed by the position of the block it came in, except when a change of the sweep's length (its beat span, or a tempo or metre change too large for it to keep its length, FR-9.4) redraws the whole sweep from the audio held, which places all of it by the position at its newest audio. While stopped, the sweep continues at the last tempo. Live, the playhead and the audio reaching it stand at the paced edge (AD-29), so they move evenly between blocks and nothing newer than the playhead shows in the dimmed cycle; other tracks' lanes reach the same musical position, except until both instances have played with a host position (before that each timeline runs on from where it started; after it they stay aligned while stopped, AD-15), and while this track receives no blocks, when each lane is drawn to its own newest audio. A freeze keeps the playhead and the sweep where they were going: the audio is held up to the playhead (the paced edge at the freeze, each lane's where it was placed), not the newest audio it had not reached, as Trigger and Free keep the window last shown; not paced, the playhead is the newest audio, held as before. Where the editor draws the traces itself (macOS 14+ and Windows, AD-30) the playhead and the sweeps are placed at the display clock's time, and the playhead at its exact position with soft edges. | `PacedSweepTests`, `MetalTraceRendererTests`, `D3D11TraceRendererTestsWin` |
| FR-9.3 | A sweep may be longer than the audio the capture holds: it shows what has been captured and fills in as the playhead passes ("Filling"). A sweep is limited to 2^23 samples per lane (87 s at 96 kHz); a longer beat span is stepped down, or at the shortest, 1/8 bar, shortened to the capture (a long bar at a slow tempo), and the UI says so ("Span limited"). | |
| FR-9.4 | A tempo change that alters the sweep's length by at most 1/1024 keeps the sweep; a larger one starts it again. Other tracks' lanes take this track's sweep length within the same tolerance. | |
| FR-9.5 | Sweeps keep receiving audio while the editor's page is hidden, so it is complete when shown again. | |
| FR-9.6 | Freezing a sweep keeps the image on screen and holds as much audio as the capture can (7/8 of it). Choosing a shorter span while frozen crops it from the image once the image is complete; a longer span is rebuilt from the held audio and, where the held audio does not reach, is drawn in part and flagged ("Partial"). A frozen sweep does not pan. | |
| FR-10 | View zoom: the displayed frame can be magnified horizontally, down to `minimumViewSamples` (32) samples across the screen at every span, time base, live and frozen, and panned, in every mode. Zoom is temporary: it never changes a setting, and it resets when the span, beat span or time base changes; a view kept across a host sample-rate change or, in Beats, a tempo or metre change can show fewer samples until the next zoom gesture. The engine renders the zoomed region at full resolution: the trigger, free-running or sweep window is placed from the whole span, and only the visible part is reduced to screen columns. Once the view shows at most a sample a column (a raw frame), the trace is the band-limited wave the samples describe (AD-32), each sample marked with a dot once samples stand `sampleDotSpacing` line widths apart; it can overshoot the samples at sharp edges, as a converter's output does. Wider, each min/max column takes its lowest and highest points from that wave around its lowest and highest samples (AD-32), so a steady tone draws at its height at every zoom: within 0.02 dB up to a third of the rate, 1 dB low at 0.4 of it. On dense audio a column can miss a higher crest away from its extreme samples; it never reads below them. | `zoom.test.ts`, `MatrixTests` (`DeepZoom`, `RawCrossing`, `FlatTone`), `ReconstructionTests`, `ColumnWaveTests` |
| FR-11 | Auto-freeze: when on, the display freezes when the host transport goes from playing to stopped while the editor is open, and resumes when it plays again. A freeze made by the user or by Single mode is never ended by playback; unfreezing by hand while stopped cancels the resume. Turning Auto-freeze off leaves a current freeze in place. When off, the transport does not affect freezing. In Beats, playing again keeps the frozen picture until the paced playhead reaches the audio played after the stop (about the pacing delay, at most the cap and a frame), so no audio processed while stopped shows ahead of where play resumed; a stop, or unfreezing by hand, meanwhile ends that wait. On in a new instance; a project saved before Auto-freeze existed (state version 1) opens with it on, as a missing setting takes its default (8.4). | `AnalyzerTests`, `PacedSweepTests` (`PacedAutoFreeze`) |
| FR-12 | Cursors. | `cursors.test.ts`, `snap.test.ts` |
| FR-12.1 | Time cursors: two vertical lines, A and B, starting at 1/3 and 2/3 of the screen. The readout, titled "Time cursors", gives one row each: A and B (the project time in Beats; from the trigger point when triggered; back from the right edge when free-running, as the hover reads a point), Δt, its frequency 1/Δt (f) and the nearest note with its cent offset (Note), both "—" outside the audible range (FR-16.1), in Beats the distance Δb (below a beat in fractions of a beat to a 32nd, then in beats to two decimals up to a bar, then in bars), and Δs in samples; a row with no value shows "—". They sit at positions in the signal, so they follow zoom and pan. While the diagnostic switch is on (§8.3), the readout is hidden; the cursors stay. | |
| FR-12.2 | Level cursors: two horizontal lines, 1 and 2, drawn in every lane at a sample value, starting 6 and 12 dB below the top of the screen (−6 and −12 dBFS at the default scale); the readout, titled "Level cursors" and ruled off from the time cursors' when both are on, gives each level in dBFS and the difference in dB. While the diagnostic switch is on (§8.3), the readout is hidden; the cursors stay. | |
| FR-12.3 | While dragged, time cursors snap to zero crossings and to where the trace reaches its highest and lowest values, and level cursors to the trace's highest and lowest values and to zero, within 10 px; holding ⌥ (Alt on Windows) places them freely. With the views overlaid they snap to the readout channel, chosen in the Views popover's Measure row (1.2.1), always a drawn trace; stacked, time cursors snap to the lane they are dragged in and level cursors to the lane's own trace. Compare's lane, in a place of its own below overlaid tracks (FR-15.1), is a lane as a stacked one is: dragged there, the cursors snap to it. | |
| FR-12.4 | Cursors work live and frozen, and are temporary (not saved). | |
| FR-13 | Help: a toggle near the right end of the status bar, before About, off whenever the editor opens. While on, resting the pointer on any control, readout or the screen for 400 ms shows a tooltip that explains what it is, what it does and how to use it, with numbers read from the shared limits. A drag, a move with a mouse button held, never shows one. While off, the UI shows no tooltips except the help switch's own, so it can be found, and the whole of a name cut for its place, for a user who asked for reduced motion (FR-14.3): the name does not roll for them, so the tip is the only place it reads whole, and it holds the name alone, with no help text. Turning help on with the switch says so at once, in a tooltip above the switch, until the switch is pressed again, a press lands elsewhere or the pointer leaves the switch; a small move over the switch keeps it. | `help.test.ts`, `ui/tests/app/help-tips.test.ts`, `ui/tests/app/long-names.test.ts`, `ui/tests/app/track-list.test.ts` |
| FR-13.1 | About: an info button after Help, at the right end of the status bar, opens a popover with the product's name and its version as the host lists it, shown also when the editor cannot reach the engine. In a build with the brand (AD-27) it also holds an About Us row, whose button, named after the vendor, opens the vendor's site, at its home page, in the default browser, never in the editor. The page names no address: the editor opens only the one it was built with. | `ui/tests/app/about.test.ts`, `EditorTest.ShowsTheVersionTheHostIsGiven`, `EditorTest.AboutUsOpensTheVendorsPageOnlyInABrandedBuild` |
| FR-14 | Multi-track view. | `InstanceRegistryTests`, `AnalyzerTests`, `ui/tests/app/multi-track.test.ts` |
| FR-14.1 | Each instance chooses the tracks its Multi shows from every Sineless instance in the host process, whatever each one's own display mode: the Views popover's Channels list in Multi has a row for each, in the lanes' order (FR-14.3), with a check box, the lane's colour and its name; this instance's own track is marked "this track" and is always ticked. A new instance shows its own track alone. An instance added to the host later is listed, not ticked; one that goes away leaves the list and the selection, and if the host brings it back (an undo) it is listed as new, not ticked. The selection is kept while the plugin is loaded (closing and opening the editor, switching modes and the host restoring state keep it) but is not saved: a project reloaded starts every instance at its own track. | `AnalyzerTests` (`MultiTrackTest`), `SessionTests` (`SessionLanes`), `ui/tests/app/track-list.test.ts` |
| FR-14.2 | An instance in Multi mode shows each ticked track, at most 15 with its own (`maxShownTracks`, one fewer than the 16 lanes, `maxLanes`, so that Compare's lane, FR-15.1, always has a place and hides no track), as the track's lane channel, stacked in lanes or overlaid (with Compare on, the overlaid tracks take the upper half of the screen, FR-15.1), each drawn in the style chosen, kept within its lane, and translucent when overlaid with another, as FR-5's views are (Compare's sum, alone in its own lane, is opaque). The lane channel is one of L, R, Mid and Side, chosen for every lane (Channel, in the Views popover), Mid unless chosen, saved with the project. A mono track's lane shows its one channel whatever the choice. The trigger, readouts and cursor snap read this track's lane channel (the cursors and the hover in Compare's own lane read that lane), and Compare (FR-15) sums and matches it. Once 15 are ticked the other rows cannot be ticked; All ticks this track and the first 14 others in the lanes' order, None this track alone. Limit: many tracks of a similar level overlaid still turn opaque inside, so the inner ones are not readable at any opacity that leaves one track bright enough. | |
| FR-14.3 | Lanes are labelled and coloured with the host's track name and colour where the host provides them (otherwise "Track n" and a fallback palette), ordered by the host's track order, then by creation; the instance's own lane is marked. A track with no host name is "Track n" and one with no host colour takes the palette's nth colour, n its place among every instance in that order, so that it reads alike in the Channels list and on the screen whichever tracks are shown. Several instances on one host track (one before an effect and one after it) carry the same name and colour: they are numbered in the order they were created, counting every instance in the process, shown or not, the number small and lowered after the name ("Bass 2" with a 1; to a screen reader "Bass 2, instance 1") wherever a lane is named (the Channels list, the lane labels, the hover readout), and from the second on a lane whose colour the host gave takes a shade of it, lighter and darker in turn, at least 4.5:1 against the screen. A track's only instance keeps its plain name. A name too long for its place (154 px on the screen, `--track-name-width`) is cut in the middle, keeping its start and its end ("Drum Bus Para…ush Right"), by its rendered width and never through a character; under the pointer it rolls once to its end and back, within 5 s, and for a user who asked for reduced motion it stays still and shows whole in a tip; a screen reader is always given the whole name. Two instances are on one track when the host gives both the same track position; when it gives neither a position, when both have the same name (R-11). Hosts do not say where in a track's chain an instance sits, so the numbers follow creation, not the chain. Each name's chip on the screen takes the pointer, beside it the label lets the pointer through to the screen: resting on a name in Overlay highlights its trace (FR-16.4), and a press, drag, wheel or pinch there acts on the screen as anywhere else on it. | |
| FR-14.4 | Lanes share the vertical scale, time window, freeze, zoom and cursors. In Beats lanes align on the shared musical clock; in Trigger and Free the instance's own track places the window (by its trigger, or at its newest audio) and the other lanes show the same time window. Frozen lanes recorded at another sample rate are drawn silent. Lanes line up only when Sineless is the last plugin on each track: the host compensates for the latency of plugins after it by delaying the other tracks, so their instances see their audio later (R-2). | |
| FR-14.5 | With stacked lanes, the editor's minimum height grows so that each lane is at least 40 px tall (1.5, Layout). | `MinimumHeightTests` |
| FR-15 | Compare (beta): a switch in Multi. | `PairAnalysisTests`, `FftTests`, `AnalyzerTests`, `SignalCorpusTests` |
| FR-15.1 | A switch (Compare: Off \| Sum \| Diff) in Multi's Views popover, saved with the project, adds to Multi a lane made of the lane channel of every track shown (FR-14.1), after the tracks, in a lane of its own in both layouts: stacked, the last lane; with the tracks overlaid, the lower half of the screen, under the tracks' upper half, so that the sum is not drawn over the tracks nor the difference's parts (FR-15.8) under them. It is their sample-by-sample sum, or their difference (FR-15.8), this track the reference. The lane takes the sixteenth place, which the tracks never use (FR-14.2). The switch is one control over two settings, whether Compare is on (`compare`) and which lane it adds (`compareLane`), so the lane last chosen is kept while it is off. With only this track shown there is no lane to add, and the screen says there is no other track to compare with (and, where the host has other instances, where to tick one). The switch keeps its state while the display mode is Single, which it does not change; the Views field shows the count of tracks alone, and its accessible name says what Compare adds. Matches and summing gains are measured only while Compare is on show, so Multi without it costs what Multi costs (QS-3). Turning it off, or leaving Multi, removes all that it adds and resets Preview fix. Turned on again, the sum and its gains are those of the audio now held, as if it had been on all along: in Beats, where they are kept from frame to frame and brought up to date only where new audio lands, they are measured again over the next few frames (live or frozen), not left as they were until the sweep has passed. | `ui/tests/trace-geometry.test.ts` (`lanes`), `TraceGeometryTests`, `MetalTraceRendererTest`, `ui/tests/app/compare-overlay.test.ts` |
| FR-15.3 | Summing gain: over the visible part of the span, refreshed every 0.1 s, counting only 10 ms blocks where at least two of the tracks shown sound together (within 20 dB of each other, not more than 60 dB below the loudest block, and above −90 dBFS), the engine reports the level of the shown tracks' sum against the level they would give if unrelated. Within ±1 dB (`summingMarginDb`) summing is harmless; below it the tracks cancel, above it they reinforce. | |
| FR-15.4 | Match: for each other track shown, over the 8 s before the playhead (`matchWindowSeconds`; the newest 8 s of the view when zoomed away from it), the engine reports its correlation with this track at zero offset (−1 to +1), measured where both sound together, and the offset, within ±10 ms (`matchReachSeconds`), and polarity that would align them best. The offset is searched at the tracks' full rate, at every whole sample within the reach, so that bright tracks (hi-hats, cymbals) are matched as surely as full-range ones, and each track is searched wherever it sounds itself, so that a short hit is found however late its copy arrives; of matches within 2% of each other the smaller shift is preferred (a steady tone matches every period, and flipped every half), and the offset is the top of the match so chosen. The match there is then measured where both sound once shifted: weaker than 0.3, the track is reported as unrelated, with nothing to fix; not clearly better than no shift, no shift is suggested. A track that matches at an offset may have no correlation at zero offset (short hits that never sound together as they are). On material below about 150 Hz at 192 kHz and above, the offset can be up to 8 microseconds off (1 to 3 samples), where shifts that close match alike to a hundred-thousandth. Each track's match is refreshed at most every 0.5 s, one track at a time. | |
| FR-15.5 | Each other track's lane label, while Labels is On (FR-14.3; Off hides the tracks' labels and these readouts with them, and the sum's or difference's label stays), shows its offset, polarity (Ø) and correlation ("—" for a correlation not measured, beside an offset when there is one); the sum label shows the summing gain, how deep its shaded stretches cancel ("deepest", FR-15.6) and Preview fix, which redraws the sum as if every other track were shifted and flipped as suggested, with the new summing gain measured only where every shifted track has audio. Preview fix is temporary. | `ui/tests/app/sum-depth.test.ts` |
| FR-15.6 | The sum lane is shaded where the sum's level is more than 3 dB below the louder track's (`cancellationDb`), whether or not the tracks are related (FR-15.4): being related says whether a shift or flip would fix them, which Preview fix offers, not whether their sum falls. A lane's level at a point is the peak it reaches in every window of 25 ms that holds the point (`cancellationWindowSeconds`: a whole cycle at 40 Hz, half a cycle at 20 Hz), so that levels are compared and not instants, at every span and zoom: a dip of the sum counts only if it lasts a window. A stretch that cancels for a window or longer is marked whole; a shorter one is not marked. Beside silence the mark ends with the stretch; beside audio that goes on it can run on by less than a window, where that audio's sum is momentarily low next to the stretch. The window is counted in whole points of the picture: where columns are near half a window or longer, a stretch under half a window is never marked and one of two windows, or of two columns, always is. Tracks that beat against each other are shaded in the dips of their sum. Very quiet stretches (about 26 dB below the loudest) are not shaded, and gaps of three points or less are bridged. In Beats a mark that ends at the playhead settles once the playhead is a window past it. At the view's edges the window is cut short, and a stretch that runs to the edge is marked from about half a window. A view shorter than the window is judged as a whole, from what it shows: the lane is shaded across or not at all, and a view much shorter than a cycle of what it shows can be shaded at a zero crossing of the sum. The shading is not the summing gain (FR-15.3), one level over the visible part against unrelated tracks: either can show without the other. How deep the shaded stretches cancel is said beside them. The depth at a point is the sum's level against the louder track's there, in dB, from the levels the shading compares: peak levels over its window, so 0 dB is the louder track alone, not "harmless", and tracks in step read above it. The sum's label shows, after the summing gain, the deepest of the points that cancel in what is shown ("deepest"): a gap bridged between them apart, which says nothing of the stretch; −∞ for an exact cancellation; "—" when nothing is shaded. The figure keeps its place, so that Preview fix after it does not move as the figure changes. The hover readout gives the depth at the pointer (FR-16.1). Both are read from the frame held, as the shading is, at every span, zoom and time base, and follow Preview fix's sum: in Beats the previous pass, dimmed past the playhead, counts as it is shaded, and the figure changes as the playhead passes a stretch. Where the editor draws the traces, live, they read a frame up to a readout interval older than the shading drawn (6.2). | `trace-geometry.test.ts`, `ui/tests/app/sum-depth.test.ts` |
| FR-15.7 | Freeze, zoom, cursors and every time base work as in Multi without Compare. | |
| FR-15.8 | The difference: with the switch on Diff (FR-15.1), the last lane shows this track against the other tracks shown, sample by sample, where the sum's lane shows them added. The frame says which the lane is, which the label follows (its name, "Sum" or "Difference", and its figure). With an instance before an effect and one after it, the difference is what the effect added or took away. The lane is not drawn as the difference's wave about zero, where a change of a few dB at a peak is a thin trace far from the peak it belongs to: it is filled. Each wave is taken as the area between it and the zero line, and the lane shows what this track's area and the others' share (this track's colour moved toward the screen's, opaque, so the grid does not show through: `differenceSharedStrength`), what only this track covers (lost, red) and what only the others cover (gained, green; the two colours also differ in lightness). At every point the lost and gained heights add up to the difference there, so it is the same difference, placed where the amplitude went. The parts are drawn as the lanes' traces are, with the same joins and smoothed edges, in both renderers (`differenceAreas`), and the same whichever style the traces are drawn in (FR-5), which Compare's sum follows like any track; a gained or lost part thinner than a pixel covers of the pixel what it is tall, so tracks that all but agree (a compressor's tail) are not outlined in red and green by differences too small to see; zoomed in they are exact point by point, zoomed out a column compares the tracks' highest and lowest samples. Limit: zoomed out with more than one other track shown, the others' reach in a column is their columns added, which is at least as far as their sum reaches. The lane's figure is the null depth: the difference's level against this track's, in dB, over the visible part, counting only 10 ms blocks where this track and another track shown sound together (as the summing gain judges it); −∞ when they cancel exactly, "—" when they never sound together. The summing gains, the cancelling shading (FR-15.6) and Preview fix are the sum's: they are not measured, drawn or offered while the difference shows, and Preview fix resets when the difference takes the sum's place. Whichever of the two is not on show is not kept up to date, so the difference costs no more than the sum; it is measured afresh over a few frames when it comes back (FR-15.1). | `MatrixTests` (`Difference`, `ReturningSum`), `PairAnalysisTests` (`NullDepth`), `ui/tests/trace-geometry.test.ts`, `TraceGeometryTests`, `MetalTraceRendererTest`, `ui/tests/app/trace-drawing.test.ts`, `compare-difference.test.ts`, `recorded-compare-difference.test.ts` |
| FR-15.9 | Align: while the difference shows, each other track that is related to this one is lined up with it before the difference is taken, unless Align, a switch on the difference's label (on by default, saved with the project, `align`), is off. What is taken out of the track is its delay, to a fraction of a sample and within ±0.25 s (`alignReachSeconds`: an effect's latency, far beyond the sum's reach), and a flipped polarity: neither changes how the track sounds by itself. Its level is not taken out: a change of level, like a change of harmonic content, is part of what the effect did, and stays in the difference. Align changes only what is drawn and measured: the difference, its null depth, and the track's own lane, which is drawn as lined up, so the two lanes can be compared by eye. The label of each other track then says what is taken out, or would be with Align off: "delay · Ø", "unrelated" for a track that matches nowhere clearly, which is left as recorded. The search for it is the match's (FR-15.4) over Align's reach, between the samples (the match interpolated four times, then refined to a thirty-second of a sample and settled against the whole samples either side by the exact match there, so an effect's whole-sample latency reads as whole and nulls exactly), and over audio that does not depend on the view, since shapes are compared zoomed to a few samples: the 8 s before the playhead in Beats, shown or not, and in Trigger and Free the newest 8 s that both tracks hold; a zoom or pan makes no search due. A delay between samples is read through a 32-tap windowed sinc, which is exact to below −60 dB for audio below a third of the sample rate and less so towards half of it. An alignment in use is replaced only by one that differs (the delay by more than 1e-4 sample, or the polarity), so a steady routing redraws nothing. Where the lined-up track has no audio of the moments shown, its lane and the difference are empty there, not this track alone, which would read as a large difference: over the delay before the newest audio, seen from the earlier track, until that audio arrives; in Trigger and Free a track is read as far beyond the window as its capture (frozen, its hold) has it, so a latency longer than the window still lines up; in Beats, where the sweep holds one pass, also where the shift reads past the sweep's edges or across the playhead, and the null depth is measured beside those parts. A lane's joins are marked where the shift puts them; the difference's are not (AD-32). Align needs material that does not repeat within its reach (a steady tone matches at every period), and has nothing to take out where the host already compensates the effect's latency between the two instances (R-2). | `PairAnalysisTests` (`Alignment`, `BetweenSamples`, `WholeDelay`), `MatrixTests` (`Aligned`, `AlignedBetweenSamples`, `AlignedView`, `AlignedWork`, `ReturningSum`), `ReducerTests` (`RollColumns`), `ui/tests/app/compare-difference.test.ts` |
| FR-16 | Hover readout and measuring extras. | `hover.test.ts`, `musical-grid.test.ts` |
| FR-16.1 | With the Hover toggle on (saved, off by default), resting the pointer on a trace (stacked, the lane under the pointer; overlaid, the readout channel, 1.2.1, or Compare's lane in its own place below the tracks, FR-15.1) shows beside it the trace's name, the position (bar.beat.sixteenth, the sixteenth shown on whole beats too, and project time in Beats; time from the trigger point when triggered; time back from the right edge when free-running), the peak level there, and the cycle around the pointer: its length and its frequency and note, one row each, a row with no value "—". The readout is placed at whole pixels. Cycles are found from the rising crossings of the mean level, with hysteresis of 10% of the peak-to-peak range (`crossingHysteresis`), only where a neighbouring cycle lasts within 15% of it (`periodTolerance`) and the level is above −90 dBFS (`analysisGateDbfs`); exact from raw samples, and from min/max columns only with at least 24 columns per cycle, rounded and marked approximate (≈), its note's cents included. A frequency outside the audible range, 20 Hz to 20 kHz (`lowestAudibleHz`, `highestAudibleHz`), here and at the time cursors, reads "—" and has no note. A dotted line marks the point read and a band the cycle. Overlaid, while it shows over the tracks' or views' lane, the trace it reads is highlighted (FR-16.4); a lane label under the pointer hides it, as the pointer is then not on the traces. On Compare's sum lane a row after the level, "vs louder", gives the sum's level against the louder track's at the point read (FR-15.6): the levels the shading compares over its window, not the level row's instant; in the shading's colour inside a shaded stretch, a bridged gap included, whatever it reads; "—" where the tracks are too quiet to judge or a level is not finite. | `hover.test.ts`, `ui/tests/app/sum-depth.test.ts` |
| FR-16.2 | Beats-mode grid labels (when the grid type draws labels: Ticks, Grid) carry the project time under bar.beat. | |
| FR-16.3 | A concert pitch setting (A4, 400–500 Hz, default 440), the last row of the Grid popover, enabled whatever the grid type, tunes every note name. Nothing else shows it: with nothing shown, 440 Hz is what people assume. | |
| FR-16.4 | One overlaid trace is highlighted at a time: the one whose lane label (FR-14.3) the pointer rests on, in Single and Multi, live and frozen, Hover on or off; else, with Hover on, the one the hover readout reads over the overlaid traces (FR-16.1). It is drawn last, in front of the others, at full strength: opaque, not translucent as overlaid traces are (FR-5), and every other trace in its lane drawn in its colour moved toward the screen's (`highlightOthersAlpha`), keeping its coverage, as the previous cycle's is (FR-9.2), so each keeps its hue. Overlay only: in Stack each trace has a lane of its own and nothing is highlighted, nor with a single trace in the lane; Compare's lane, which has a place of its own (FR-15.1), is never highlighted and is left as it is while a track is. The dimming of Waiting and of the previous cycle applies on top. The highlight is never saved, and ends as soon as the pointer leaves the label, the readout hides, a button is pressed or the labels are rebuilt; nothing stays highlighted after a click. | `ui/tests/app/highlight.test.ts`, `trace-geometry.test.ts`, `ui/tests/app/trace-drawing.test.ts`, `TraceGeometryTests`, `TraceViewTests`, `MetalTraceRendererTests` |

#### 1.2.3 Settings

The protocol's settings table (`protocol/src/settings.ts`) is authoritative; the engine validates
against it and the UI builds its controls from it.

| Setting | Values | Default |
| --- | --- | --- |
| Trigger span | 0.5 ms – 1 s, logarithmic | 1 s |
| Free span | 100 ms – 4 s, logarithmic | 4 s |
| Vertical scale (top of screen) | −60 dBFS … +6 dBFS | 0 dBFS |
| Channel views | Any non-empty set of L, R, Mid, Side | L + R |
| View layout | Overlaid, stacked | Stacked |
| Trigger mode | Auto, Normal, Single | Auto |
| Trigger source (used only while drawn, 1.2.1) | L, R, Mid, Side | Mid |
| Measure, saved as the readout source (Single; read only while drawn, 1.2.1) | L, R, Mid, Side | Mid |
| Lane channel (Multi, FR-14.2) | L, R, Mid, Side | Mid |
| Trigger slope | Rising, falling | Rising |
| Trigger level | −1.0 … +1.0 (linear, full scale) | 0.0 |
| Trigger hysteresis | 0 … 0.5 (linear, full scale) | 0.01 |
| Trigger hold-off | 0 … 1 s (stored in seconds, shown in ms) | 0 |
| Trigger position | 0 … 100% of the span from the left (stored as a fraction, shown in whole percent) | 10% |
| Time base | Beats, Free, Trigger | Beats |
| Beat span | 1/8, 1/6, 1/4, 1/3 and 1/2 bar; 1, 2, 3, 4, 6, 8 and 16 bars | 1 bar |
| Auto-freeze | Off, on | On |
| Display mode | Single, Multi | Single |
| Compare (applies in Multi; kept in Single) | Off, on | Off |
| Compare shows (the last lane; kept with Compare off and in Single, FR-15.8) | Sum, difference | Sum |
| Align (the difference's tracks; kept while the sum shows, FR-15.9) | Off, on | On |
| Trace shape (Traces, in the Layout popover; Single and Multi, overlaid and stacked; Compare's difference is filled either way, FR-5) | Line, filled | Line |
| Lane labels (Single and Multi, chosen in the Layout popover; Compare's own lane keeps its label) | Off, on | On |
| Hover readout | Off, on | Off |
| Meter | Off, on | Off |
| Concert pitch (A4) | 400 – 500 Hz, linear | 440 Hz |
| Grid type | None, Ticks, Grid | Grid |
| Grid density (sets the time and the level steps) | Coarse, Medium, Fine | Medium |
| Beat division | Regular, Triplets | Regular |

Enumeration names are stable: projects save them; the numbers may change. Values that are not
settings, and how long each lasts, are in 8.4.

### 1.3 Quality goals

The top goals, in priority order. Section 10 states each as measurable scenarios.

| ID | Goal | Meaning |
| --- | --- | --- |
| QG-1 | Real-time safety | The audio thread never allocates, locks, blocks or does I/O. |
| QG-2 | Transparency | The plugin passes audio bit-exactly and adds zero latency. |
| QG-3 | Truthful display | What is shown is what the engine measured. A missing value is shown as "—", never as 0; levels and limits are defined once. |
| QG-4 | Light on the host | Display cost stays low and nearly flat in tracks, span and window size; opening and closing the editor leaves nothing behind. |
| QG-5 | Minimal dependencies | An external library is adopted only for a genuinely complex problem, and only if it is widely used, permissively licensed and easy to integrate (8.1). |
| QG-6 | Maintainability | Clear module boundaries, consistent naming, tests at every level, automated validation and CI. |

### 1.4 Stakeholders

| Role | Expectation |
| --- | --- |
| Users (producers, mix and mastering engineers) | A scope that is accurate, responsive and never disturbs playback; clear help. |
| Hosts (DAWs) | A well-behaved VST3: conformant, real-time safe, no latency, stable editor lifecycle. |
| Contributors | A design that says what must hold and why; fast, trustworthy checks (CONTRIBUTING.md). |
| Maintainer (Orizon Audio) | A small dependency surface; releases that can be verified (checksums, provenance). |

### 1.5 User interface

What the editor shows and how it responds, in every mode. The requirements above say what each
feature does; this section says where it is and how it looks. The values here are in the UI's
source (`ui/src/view/`) and its tests; where they differ, the source wins. The design work behind
it, with its reasoning and previews, is in [docs/ui/](ui/README.md).

#### Layout

- A toolbar, the screen and a status bar fill the window. Every control that applies in the
  current mode is in the toolbar, always; one that does not apply is hidden, not dimmed. Nothing
  folds away or hides as the window narrows (AD-26).
- The editor's minimum width, 1040 px, is the narrowest that fits the widest toolbar (Trigger, the
  Single trigger mode and frozen) and the status bar in every state, the wordmark included (the
  editor tests check each state); the toolbar is the wider, and the status bar's chip area takes what
  that bar leaves (below). Its minimum height is 500 px (`minimumEditorHeight`, the tallest corner panel: Time cursors in Beats, Level cursors and the Meter's eight rows; 420 px before the Meter gained five rows, #420), or 84 px plus 40 px per stacked
  lane when that is more (with Compare on, its sum lane counts); the editor asks the host to grow when lanes
  are added, and to return to the size the user chose when they go. The default size is 1040 × 580.
  The size the user chose, by dragging the host's window edge or the editor's grip, is saved with
  the project (8.4); the editor's own growth for lanes, a display-scale change and the host's
  placement of the window as it opens never change it. The size is kept in CSS pixels across
  display-scale changes.

| Area | Left to right |
| --- | --- |
| Toolbar | Mark and wordmark · Mode (the display mode) · Views, one field in both modes, showing one value as the other fields do: how many are shown of those there are, as "2 of 4" channel views in Single and "3 of 7" tracks in Multi (not "3/7", which reads as one of the Span's fractions beside it); the count is as wide as it reads, and the room of the digits it does not use, up to two each side, comes after it, so the field is one width up to 99 tracks · Layout ‖ Time (the time base) · Span (the time base's own, one width in every time base) · Vertical scale ‖ Trigger (Trigger), and Re-arm in the Single trigger mode ‖ Auto-freeze · Freeze, at the right. Groups (‖) are set apart by space alone, 13 px, the Trigger group shown only with Trigger; the last is set apart by the space left (#409, replacing #393's dividers) |
| Mode popover | Single \| Multi |
| Time base popover | Beats \| Free \| Trig |
| Layout popover | Lanes (Overlay \| Stack; with Compare on, Overlay gives the tracks the upper half and Compare's lane the lower, FR-15.1) · Traces (Line \| Filled: each trace's wave as a line, or the area between it and zero, FR-5) · Labels (Off \| On: the lane labels, FR-14.3, in Single and in Multi). The field shows the layout alone: whether the labels show is seen on the screen. |
| Views popover | Its rows follow the display mode, those of the other hidden. The same rows in both: Channels · Measure, then Compare (Off \| Sum \| Diff) in Multi only. Single: Channels: the list Multi has (below), with Left, Right, Mid and Side, each with its trace's colour; one stays ticked, and on a mono track Left alone is, with nothing to change · Measure: L \| R \| M \| S, the readout source (1.2.1), the views not drawn disabled (R, M and S on a mono track), the channel read lit; nothing before a Single frame says what is read. Multi: Channels: a panel with the controls' rim holding "n of m selected" with None \| All, and the list of tracks (FR-14.1), four rows tall and scrolling beyond (its own scroll bar, a rounded 8 px thumb on a rounded 12 px track, where the system's ends square), 214 px wide whatever the names, which are cut in the middle (FR-14.3); rows that cannot be changed (this track's; the unticked ones at 15 ticked) stay in the tab order and say why · Measure (L \| R \| M \| S): the lane channel (FR-14.2), which every lane draws and the readouts read. |
| Trigger popover | Mode (Auto \| Normal \| Single), Source (Single; the views not drawn disabled, the view the trigger reads lit), Slope, Level, Hysteresis, Hold-off, Position |
| Screen, top right | The Meter and the cursor readouts, in that order; the frame barcode instead while the diagnostic switch is on (§8.3) |
| Status bar | Left: Grid (the type drawn) ‖ Meter, Time, Level, Hover, groups set apart as the toolbar's. Right: the state chips, in a fixed width · Help switch · About |
| Grid popover | Type (None \| Ticks \| Grid) · Density (Coarse \| Medium \| Fine) · Beat division (Regular \| Triplets, Beats only); with None, Density and Beat division disabled · A4 (concert pitch, FR-16.3), never disabled |

- Every toolbar field shows an icon, not a word, then its value: Mode, Views (a track list), Layout,
  Time, Span, Scale, Trigger. The Views field counts the views the frame
  draws of the four, as "2 of 4"; the Trigger field the mode; their popovers carry the labels,
  one labelled row per setting (Tracks, Sweep, Lanes in Mode's, Time base's and Layout's). Mode,
  Time and Layout are each as wide as their longest value, so a choice moves nothing after it; a
  choice keeps the popover open, as in the others. The Trigger field is as wide as its longest mode, and every drop-down's
  arrow sits at its right edge.
- A field's button opens its popover under it, aligned with its left edge and kept 8 px inside the
  window; it closes any other popover, and a press outside closes it. The status bar's popovers
  open above their buttons instead, About's aligned with its right edge and the Grid popover with
  its button's left edge, and follow the same rules.
- The status bar never moves: the Grid field (as wide as "Ticks"), the Meter and the cursor
  buttons keep their width, and the chips have a fixed area, as wide as the bar leaves at the
  minimum width less 8 px (500 px; it was 520, what the bar left before the Grid field, until the
  grouped controls of #409 took the room and the minimum width was kept instead; A4's move to the Views popover, #412, left it so). Invalid samples, a problem in the audio, comes first, so it always shows. Chips that
  do not fit fold, from the last, into one "+n" chip that lists them on hover or focus; the first
  stays shown.

#### Screen

- The grid follows the Grid settings, one Type and Density for every time base; the Density sets
  both the time and the level steps; a new instance draws Grid at Medium.
- Time, in Trigger and Free: 5, 10 or 20 equal divisions (Coarse, Medium, Fine); time labels on the
  fifths of the screen at every step, following zoom.
- Level lines down from the top of each lane to 12 dB below it, placed where the linear trace
  reaches them; a brighter zero line for each lane. Medium: every 3 dB, thinning to 6 dB steps,
  then to the top only, when they would sit closer than 8 px. Coarse: every 6 dB, thinning to the
  top only at 8 px. Fine: Medium's lines in the brighter colour, with the 1 dB lines between two
  neighbouring 3 dB lines where they stay 6 px apart (those nearest the zero line, the narrowest,
  go first).
- Level labels in dB on the left, with Ticks and Grid: the top reads the vertical scale with its unit, the zero line
  −∞; labels sit on the 6 dB lines at Coarse and the 3 dB lines at Medium and Fine, thinning by
  the same rules at 14 px, and stacked lanes are labelled above their zero line only. Level labels
  that would reach into the band of the time labels along the bottom are left out, across the whole
  width: with one lane, the bottom-left label that repeats the top's value; stacked, the bottom
  lane's −∞ once its lane is short (about 64 px or less in Beats, 42 px in Trig and Free). Every time
  label sits 4 px right of its line, the first one on the left edge included.
- The types add to one another: None draws each lane's zero line alone, with no lines or labels,
  and the Grid popover greys out the Density and the Beat division, which keep their choice; Ticks
  adds the time and level labels, without lines, the level labels at the Density's level step and, in Beats,
  the time labels at its time step and the Beat division (Trig and Free label the fifths); Grid adds the lines. The trigger point's line and the lane labels (while Labels is On) stay in every type.
- A dashed line marks the trigger point, and a level marker on the left edge, in the own lane's
  colour, can be dragged.
- Beats, at Medium: grid lines on bars with stronger lines every four bars when 8 bars or more are
  visible; on beats with stronger bar lines from one bar; below a bar on sixteenths, halving down
  to 1/1024 beat. Coarse draws one level coarser on the ladder 16 bars, 4 bars, bar, beat, 1/4,
  1/8 … (bars where Medium draws beats), Fine one level finer, only where its lines stay 8 px
  apart (else Medium's); both draw stronger lines one level up. With the Beat division Triplets,
  the levels below the beat are 1/3, 1/6, 1/12 … of a beat, stronger on the next coarser triplet
  level, and labels read thirds of a beat ("+1/3"). Positions count as before (a beat is a quarter
  note). With no tempo yet, the Density's equal divisions. At most five labels, each bar.beat
  with the project time under it. The playhead is
  a vertical line; the previous cycle's traces are dimmed, and the grid stays as it is. Trigger controls do not apply: they are hidden,
  the trigger popover closes, and the trigger line and marker are hidden.
- Lane labels at the top of each stacked lane, or as a legend when overlaid (with Compare on, the
  tracks' legend tops the upper half and Compare's label its own lane below), in Single (each view
  drawn, by its name: Left, Right, Mid, Side) and in Multi: a square in the lane's
  colour, the name (with its number among its track's instances, FR-14.3), and "this track" on the
  own track. Compare, when on, adds match
  readouts, and on the last lane's label its name (Sum or Difference, as Compare's switch
  chooses, FR-15.1), then the sum's gain (yellow where tracks cancel) and Preview
  fix, or the difference's null depth and Align (FR-15.9). Labels Off hides them,
  stacked and overlaid, the match readouts with them; the sum's or difference's label stays, as
  it holds Compare's figure and switch.
- A trace waiting for a trigger is dimmed.

#### Interaction

| Action | macOS | Windows |
| --- | --- | --- |
| Zoom around the pointer | ⌘ + scroll, or pinch | Ctrl + scroll, or pinch |
| Zoom to a region | Drag across the screen (at least 4 px) | Same |
| Pan | Horizontal swipe or scroll | Same |
| Reset zoom | Double-click | Same |
| Pan back while frozen (Trigger and Free, not zoomed) | Horizontal swipe or scroll | Same |
| Place a cursor without snapping | ⌥ while dragging | Alt while dragging |

- Numeric values are drag fields: drag vertically (8 px a step), scroll to step (one notch or
  100 px of trackpad a step), double-click to type (units are parsed; a bare number in a time
  field is milliseconds). Shift gives fine steps. In the bars (Span, Scale) the whole pill,
  icon or label included, does the same.
- While a value is pressed with the mouse, the pointer hides and stays put, so a drag goes on
  past the screen's edge; on release it shows again where it was pressed, as in Live's own
  devices (AD-28). In Audio Units a host loads in an XPC service, the pointer follows the drag.
- The Trigger and Free spans step through one 1-2-5 sequence (0.5 ms to 2 s, then 4 s), each
  within its own range; hold-off 1-2-5 from
  0 to 1 s; vertical scale 3 dB (1 dB fine).
- Every control shows only values reported by the engine.
- Keystrokes go to the host unless a text field is being typed into, so the host's transport
  shortcuts keep working; the page has no keyboard navigation of its own.

#### Readouts and states

- Peak and RMS in dBFS, True peak in dBTP, Crest in dB, DC as a signed percentage of full scale, Loudness in LUFS, Correlation signed from −1 to +1; frequencies (time cursors, hover) marked ≈ where approximate; "—" when there is no value.

| Chip | Shown when |
| --- | --- |
| Trig'd | A trigger placed the frame. |
| Waiting | Normal or Single trigger mode with no frame for 0.25 s. |
| *trigger mode* (Auto, Normal, Single) | Trigger, after Trig'd or Waiting. |
| Span limited | Free, when the span is longer than the capture keeps (a host changed the sample rate while processing, or a rate above 384 kHz); no chip otherwise, as the Free button names the time base. |
| Sync | Beats. With **Span limited** when the beat span was stepped down (FR-9.3), **Filling** while the sweep fills in. |
| No tempo | Beats before the host has reported a tempo (FR-9.1): no sweep, beats or bars are placed until it does. Also after **Frozen**. |
| Frozen | Frozen (in the accent colour); followed by the pan offset (for example "−1.2 s") when panned, **Span limited** when the span was shortened to what is held, and **Partial** when the held audio does not cover the span. |
| Zoom ×n | Zoomed in. |
| Invalid samples | A drawn trace, or what the Meter reads on screen (the readout channel; Left and Right too while the Meter is on), holds samples that are not finite (in yellow, the problem colour). |

- Messages over the screen replace the traces and explain what to do: **Version mismatch**,
  **Display unavailable** (no engine) and **Display error** come from the engine; **Graphics
  unavailable** from the page, when there is no WebGL2, the graphics memory for the traces is
  refused, or the graphics context is lost, and on macOS 14+ when the editor's native drawing
  stops for good (close and reopen the editor, AD-30). An engine error outranks the graphics message,
  which never replaces it. Each says that audio still passes through. Failures of the webview
  itself are in 8.9.

#### Help

- Each help tooltip (FR-13) reads in one order: its heading; a lead, one sentence of at most 16
  words saying what the control is; then, where they apply, its choices (each value under the
  name its control shows, in semibold, then what it does, one to a line), its actions (gestures
  in one column, each on one line, and what each does beside it) and its notes (limits and
  caveats, smaller, in the heading's ink). A tooltip holds at most 70 words besides its heading,
  and is at most 300 px wide.
- Help lists every value of the display mode, time base, layout, trigger slope and trigger mode;
  each trigger mode's button also explains its own mode. Gestures name the keys as the platform
  does: ⌘ and ⌥ on macOS, Ctrl and Alt on Windows.

#### Style

The colours are tokens (`ui/src/tokens.css`, from `docs/ui/tokens/`), checked for contrast and
colour blindness in `docs/ui/colour.html`. The contrast bar applies to what is meant to be read;
where the point is to set something back (a disabled control, a dimmed old picture, overlaid traces
sharing a lane, drawn see-through so that the ones behind still show), it does not.

- Dark theme only: graphite chrome around an inset black screen, its greys one cool hue (red and
  green equal, blue above them, more on the lighter greys), so every surface reads as one material. The case colour is also the
  webview's native background, so nothing flashes while loading.
- The bars' controls are flat fills with a faint highlight along their top, no outline, so they
  sit in the bar; in groups: 2 px apart with small inner
  corners, capsule-round at the group's ends. Under the pointer a control lightens a step; a menu
  whose popover is open lightens a step more and turns its chevron up; a switch that is on, and a
  chosen option, take a light fill with dark text. Menus show a chevron, drag fields in the bars (Span,
  Scale) an up-down cue. Control text is white; disabled controls are at 35%, an option that cannot
  be chosen in the labels' grey.
- Popovers float lighter than the bars, with a dark outer and a faint light inner edge. A choice,
  and a number field, is a track a step lighter than the popover with the controls' rim, the chosen
  option a raised thumb in it; Channels, which
  may have several chosen, keeps chosen neighbours 2 px apart with small facing corners, as
  controls in a bar group. Help tips and the "+n"
  list take the popover's edge. The Meter, cursor and hover readouts are drawn in the bars' colour,
  opaque, with a hairline edge: part of the instrument, not menus.
- Colour belongs to traces. Trace colours: L blue, R pink, Mid white, Side lime. Lanes take the
  host's track colour, or a 16-colour fallback palette ordered so that neighbouring lanes differ
  with colour blindness too; the sum lane is white. Cursors, the playhead, the hover line and the
  focus ring are white or grey.
- Orange, the brand's accent, marks Frozen alone: the Frozen button and chip. Yellow marks a
  problem: invalid samples, tracks that cancel when summed.
- Geist for text and labels, Geist Mono for values (embedded).
- The mark and the product's name come from `ui/src/brand/`, which has terms of its own (README,
  TRADEMARKS.md); a build without the brand shows neutral ones (AD-27).
- A visible focus ring on every control.

## 2. Constraints

| ID | Constraint |
| --- | --- |
| C-1 | Plugin formats: VST3 on macOS and Windows, and Audio Unit v2 on macOS (AD-25). |
| C-2 | Platforms shipped: macOS 14+ (universal binary, arm64 and x86_64) and Windows 10+ x64. Windows on Arm runs the x64 build in an x64 host or REAPER's ARM64EC build; a native ARM64 build is not shipped for now (AD-24). The native traces (AD-30) have run on Windows 11 only: Windows 10 is untested for them. Linux builds the engine, plugin and editor's shared code for the checks only, with no editor window. |
| C-3 | Licence: GPL-3.0-only, with an additional permission under section 7 for the logo files in `ui/src/brand/`, under their own terms in `LICENSES/LicenseRef-Orizon-Brand.txt` (README, Licence); the names and the logo are not under the GPL (TRADEMARKS.md). `REUSE.toml` gives every file's licence. Every dependency must be GPL-3.0-compatible. |
| C-4 | Engine and plugin back end: C++20; the Audio Unit module C++23 (AudioUnitSDK's headers need it); the macOS editor glue and the Audio Unit's view in Objective-C++. |
| C-5 | User interface: TypeScript, hosted in the operating system's webview: WKWebView on macOS, the Evergreen WebView2 Runtime on Windows. The WebView2 loader and the C runtime are linked statically, so no other runtime is installed. |
| C-6 | Toolchain: Xcode 16+, Visual Studio 2022 or 2026, CMake 3.25+, Node.js 22.18+. |

## 3. Context and scope

### 3.1 Context

```mermaid
flowchart LR
  User([User])
  subgraph Host["DAW host process (for Audio Units in Logic and GarageBand, its plugin-hosting process)"]
    AudioThread["Host audio thread"]
    HostUI["Host UI thread"]
    Project[("Project file")]
    S1["Sineless (this instance)"]
    S2["Other Sineless instances"]
  end
  Webview["OS webview<br/>WKWebView / WebView2"]
  Releases[("GitHub Releases")]

  AudioThread -- "audio, tempo, position,<br/>time signature" --> S1
  S1 -- "audio, unchanged" --> AudioThread
  HostUI -- "editor open/close, size,<br/>track name, colour, order" --> S1
  Project <-- "plugin state (JSON)" --> S1
  S1 <-- "capture rings (same process)" --> S2
  S1 <-- "page, messages, frames" --> Webview
  User -- "pointer, keys" --> Webview
  User -- "download zip or installer" --> Releases
```

| Interface | Partner | What crosses it |
| --- | --- | --- |
| `IAudioProcessor` | Host audio thread | Audio in and out (32/64-bit, mono or stereo), `ProcessContext` (tempo, musical position, time signature, playing), silence flags. |
| `IComponent`, `IAudioProcessor` setup | Host UI thread | Bus arrangements, `setupProcessing`, activation; plugin state through `getState`/`setState` (8.4). |
| `IEditController`, `IPlugView` | Host UI thread | Editor creation, attach, size and resize requests, content scale. |
| `ChannelContext::IInfoListener` | Host | Track name, colour and position, where the host provides them. |
| `IConnectionPoint` | Own controller | A token that lets the editor find the processor's engine (AD-10). |
| Instance registry | Other Sineless instances of the same version in the process | Shared read access to their capture rings and track details (AD-14). |
| WKWebView / WebView2 | Operating system | The embedded page (`orizon://ui/`), JSON control messages, binary frames (AD-3). |
| GitHub Releases | Users | Zips, checksums and build provenance (7). |

### 3.2 Scope

In scope: everything in 1.2.

Deferred: XY/vectorscope, spectrum analyser and phosphor persistence. The capture and frame design
must not preclude them.

Out of scope: other plugin formats (C-1), such as AUv3, AAX, CLAP and LV2; sound-shaping or automatable parameters (AD-6);
Momentary, Short-term and programme Integrated loudness and Loudness Range (FR-7's Loudness is BS.1770's gated loudness of what is on screen, not of a programme).

## 4. Solution strategy

| Goal | Approach | Decisions |
| --- | --- | --- |
| Real-time safety (QG-1) | The audio thread only copies samples into a preallocated ring and publishes the musical position and when each block arrived; all analysis runs on a worker thread per open editor. | AD-2, AD-13, 8.2 |
| Transparency (QG-2) | Pass-through by copy (or nothing, in place); no processing, no latency. | FR-1 |
| Truthful display (QG-3) | The engine measures and renders; the UI draws what the frame carries and does not work it out again. Shared numbers are defined once in the protocol module and generated into C++. "No value" is NaN. | AD-2, AD-18, 8.6 |
| Light on the host (QG-4) | Cost follows change, not size; one frame in flight, paced by the display; binary frames drawn by the GPU. | AD-12, AD-17, AD-19, AD-21, AD-22 |
| Minimal dependencies (QG-5) | Each format's SDK directly (VST3 SDK, AudioUnitSDK), the OS webview, no UI framework. | AD-1, AD-4, AD-7, AD-25 |
| Maintainability (QG-6) | Format-agnostic engine; protocol defined once; tests at every level, sanitizers, fuzzing, mutation testing. | 5.1, 8.3 |

## 5. Building block view

### 5.1 Level 1: modules

```mermaid
flowchart TB
  protocol["protocol<br/>(TypeScript, generates C++ header)"]
  engine["engine<br/>(C++ static library)"]
  ui["ui<br/>(TypeScript page)"]
  editor["editor<br/>(C++ / Objective-C++)"]
  vst3["formats/vst3<br/>(C++, VST3)"]
  au["formats/au<br/>(C++23 / Objective-C++, Audio Unit, macOS)"]

  engine --> protocol
  ui --> protocol
  editor --> engine
  editor --> ui
  vst3 --> editor
  vst3 --> engine
  au --> editor
  au --> engine
```

Arrows point from a module to what it depends on. Each module is a top-level folder with its own
`tests/`; the two plugin formats' are the folders of `formats/`.

| Module | Language | Responsibility |
| --- | --- | --- |
| `protocol` | TypeScript | Defines enums, settings, shared limits (`limits.ts`), setting validation, message types and the frame layout once, as `as const` modules, with a frame encoder and decoder. The UI imports it directly; at build time a Node script generates the matching C++ header (never committed). Golden frames and messages in `protocol/tests/data` are shared by the C++ and TypeScript tests. |
| `engine` | C++ (static library) | Capture, musical clock, analysis (trigger, reduction, sweeps, readouts, Compare), settings (the store of record), saved state, frame encoding, the instance registry, and the engine token registry the formats' editors find their engine by (AD-10). No dependency on the VST3 SDK or any webview; the build forbids it. Optimised in Debug builds too. |
| `ui` | TypeScript | The page: a typed bridge behind a transport interface, an observable settings store, a render loop, a WebGL2 trace renderer, DOM views for labels, readouts and controls (`view/`, `components/`), and an in-memory mock back end for running in a browser, which starts in the settings and reports the version the page's address names (`?displayMode=multi&version=1.2.3`, each setting by its protocol name; the website's reference opens the page so), plays its own test tracks or, when the address names a scene (`scene=mix`), the tracks of the song the trailer is filmed from, modelled on its stems (`bridge/mock-song.ts`), and sends no frames while the page is out of view, scrolled away in a frame or its frame hidden, so the page then draws nothing (browsers keep a same-origin frame's animation frames running there). No runtime dependencies. |
| `editor` | C++ / Objective-C++ | One library, `editor_core`, whatever the format: `EditorCore` (the window's contents and sizing rules), the webview wrapper per platform (`mac/`, `win/`, a `linux/` stub) and the page rules both follow (`PageRules`: the reload budget, the page's addresses, the notices and their colours), the embedded assets and their URL scheme, the session (protocol handling), frame flow, the UI-thread dispatcher and display scale. Each format's view around it is in that format's module. Benchmarks (`bench/`). It builds the `ui` page with Vite and embeds it. |
| `formats/vst3` | C++ | VST3 processor, controller and factory, and the view (`IPlugView`) around `EditorCore`; the process benchmark. |
| `formats/au` | C++23 / Objective-C++ (macOS) | The Audio Unit on AudioUnitSDK (AD-25): the effect (pass-through, capture, timeline from the host's callbacks, state, track name from the context name), its Cocoa view around `EditorCore`, the factory the component exports, and `Sineless.component` with its Info.plist. |

The build enforces the C++ boundaries (`orizon_forbid_dependencies` in `CMakeLists.txt`): protocol,
engine and editor fail configuration if they link a module above them; the engine and
`editor_core` link neither plugin SDK, nor do the editor's tests, its benchmark and the showcase;
`au` links neither `vst3` nor the VST3 SDK; and only `au` links AudioUnitSDK. What the `ui` page imports, and C++ file names, are kept by review.

### 5.2 Level 2: engine

```mermaid
flowchart LR
  Proc["Processor::process<br/>(plugin, audio thread)"]
  Ctrl["Controller<br/>(plugin, UI thread)"]
  subgraph Engine["Engine (per instance)"]
    Ring["CaptureRing"]
    Clock["Timeline<br/>(musical clock)"]
    Settings["Settings"]
    Track["TrackInfo,<br/>compared set"]
  end
  subgraph Worker["AnalysisWorker (per open editor)"]
    Analyzer["Analyzer"]
    Source["SampleSource"]
    Hold["HoldBuffer, LaneHold"]
    Sweep["SweepImage"]
    Reduce["Reducer, FreeRunning, Trigger"]
    Stats["Readouts, BlockStats,<br/>PairAnalysis"]
    Enc["FrameEncoder"]
  end
  Registry["InstanceRegistry<br/>(process-wide)"]
  Others["Other instances'<br/>engines"]
  Flow["FrameFlow (editor)"]

  Proc -- "copy samples" --> Ring
  Proc -- "stamp" --> Clock
  Ctrl -- "track name, colour, order" --> Track
  Analyzer -- "reads" --> Settings
  Analyzer -- "instances" --> Registry
  Registry -. "weak references" .-> Others
  Analyzer --> Source
  Source --> Ring & Hold & Sweep
  Source -. "rings, clocks" .-> Others
  Clock --> Analyzer
  Analyzer --> Reduce & Stats
  Analyzer --> Enc --> Flow
```

The tables follow the diagram from the audio thread to the frame.

| Block | Responsibility |
| --- | --- |
| CaptureRing | Per instance, preallocated in `setupProcessing` for the sample rate: a power of two of at least 2^20 samples (21.8 s at 48 kHz), 2^21 above 215.9 kHz, sized so a Trigger or Free freeze (4.25 s: the longest span and twice `pacingDelayCapSeconds`) fits at up to 384 kHz. Its writer, the audio thread, is lock-free and copies samples on every block whether or not an editor is open, so opening the editor shows recent history at once. Readers hold its storage by shared ownership across a resize. 7/8 of it is readable at any time: the last eighth (at least 0.57 s at any rate) is where the audio thread keeps writing while a reader copies, and a reader detects samples overwritten during its copy (8.2). Channels the host flags silent are written as silence. |
| Timeline | The musical clock. The audio thread publishes the latest musical stamp (position, tempo, time signature, playing, at a capture index) through a seqlock; readers map sample indices to quarter notes and back by extrapolating from it, free-running at the last tempo while stopped (AD-13). |
| Settings | The store of record, validated against the protocol's settings table, with its JSON form (`SettingJson`) shared by saved state and messages. |
| AnalysisWorker | One thread per open editor, running the Analyzer every 2 ms or when a frame is requested. |
| Analyzer | Produces each frame: places the trigger, free-running or sweep window, reduces it to columns, measures readouts and Compare, and encodes the frame. Reads all sources through `SampleSource`, an abstraction over the ring, held audio and sweep images. The class is the step that decides what a frame shows; each part of the work is a component of its own (`engine/src/analyzer/`), which keeps its own state: the page's commands (CommandInbox), the freeze (Freeze), this track's paced edge (Pacing), the placing of a sweep's audio (SweepPlacer) and of a Trigger or Free window (WindowPlacement), Single's view (SingleView), the lanes and each one's mapping to this track (Lanes, LaneMapping), Multi's frames (LaneFrames), Compare (Compare), the readouts and the Meter (TrackReadouts), and the frame's points (FrameBody). |
| SweepImage | One per lane in Beats: the sweep as columns that persist between frames, reporting which ranges changed (AD-17, AD-19). |
| Reducer, FreeRunning, Trigger | Min/max reduction to about one pair per device pixel, each column's extremes from the band-limited wave around its extreme samples (AD-32) (raw samples when zoomed in far enough), free-running columns on a grid fixed to absolute indices (FR-4), edge trigger (FR-3). |
| Reconstruction | The band-limited wave between samples, in every raw frame and, with a shorter filter, around each min/max column's extreme samples: a windowed sinc over each sample's neighbours, read past a window's ends from the audio around it, drawn straight where no audio is held or a join lies among them (FR-10, AD-32). |
| Meter, BlockStats | The Meter's readouts over the visible part (FR-7), from statistics kept per 10 ms block, so that a zoom or pan reads the blocks inside the view and the samples of the two at its edges: while the Meter is on, MeterBlocks (levels, true peak, DC, K-weighted energy and its filters' state, Left and Right's sums), kept with a sweep in Beats and following this track's captured audio in Trigger and Free; while it is off, the levels alone, from BlockStats in Beats (the per-10 ms levels that also keep summing-gain cost proportional to new audio) and from the visible samples in Trigger and Free. |
| PairAnalysis, Fft | Compare's correlation, offset and polarity, and summing gains (FR-15). The offset comes from the tracks' cross-correlation over the whole reach, taken with Fourier transforms a block of the window at a time, so that a search spreads over frames; Fft is a radix-2 complex transform in float, written for it (no dependency), used on the analysis thread only. |
| HoldBuffer, LaneHold | On freeze, this track's held audio (4.25 s in Trigger and Free, the readable capture in Beats) and each other track's lane channel (4.25 s + 1 s margin). HoldBuffer is allocated at the capture's size when the editor opens and kept until it closes; LaneHold is allocated on freeze and released on unfreeze. |
| InstanceRegistry | Process-wide list of engines, held weakly, ordered by host position, then creation (AD-14). |
| FrameEncoder | Writes the binary frame (8.5). |

### 5.3 Level 2: editor and UI

| Block | Responsibility |
| --- | --- |
| Editor | The VST3 `IPlugView` (`formats/vst3`) around `EditorCore`, as the Audio Unit's Cocoa view is (`formats/au`): the core creates the webview, the worker and the session on attach; sizing, minimum size from the lanes shown (FR-14.5), and content scale. With no engine it creates no session and answers the page's `hello` with `engineUnavailable` itself. |
| Session | The protocol's native side: handshake, settings, freeze, pan, zoom, Compare choices. The Editor's 100 ms timer calls its `sync`, which sends what changed in the engine meanwhile (`setState`, sample rate, channel count, lanes). |
| FrameFlow | Credit-based delivery (AD-12): on the worker, makes a frame only while the page's request is open; on the UI thread, hands it to the webview. Where the editor draws the traces itself (macOS 14+ and Windows, AD-30) the native layer's request is the credit, and the page's request takes a copy of the newest frame drawn that it has not had, when it needs one (a change of the frame's structure, a frozen frame, or a readout interval since its last: AD-30); each frame made for the display reports how long it took from the request to the display clock, which asks that much earlier (AD-30). |
| Transport | One interface to the webview's message channel and frame requests, per platform. |
| UiDispatcher, DisplayScale | Posting work to the UI thread (main queue on macOS, a message-only window on Windows); the display's scale factor. |
| WebView (`mac/`, `win/`) | Own thin wrappers (AD-4), the `orizon://` scheme handler serving embedded assets and frames, keyboard handoff to the host, crash recovery. |
| TraceLayerCore, DelayReturn | What a native trace layer does at each display refresh, whatever draws and presents the picture (AD-30): steps the display clock, draws the newest frame and the page's trace view when either changed, asks for the frame the next shown refresh needs, counts what reached the screen, and says when native drawing is lost. `DelayReturn` says when a refresh draws nothing so that pictures shown a refresh later, after a late one, come back to the shorter delay. The platform's layer gives it a surface to draw into and calls it once a refresh. |
| TraceLayer, MetalTraceRenderer (`mac/`) | macOS 14+ (AD-30): the Metal layer below the page at its screen rectangle, presented from the view's display link (`CADisplayLink`) on a thread of its own, each picture at once; the page's renderer, grid, shading and playhead in Metal. |
| PictureChange | What of a frame's traces differs from the frame a native renderer last drew (AD-30): everything, or the pixel columns the changed points' pieces reach. Shared, with the frame's placement values (`FramePlacement`) and where the shaders put a point (`TracePlacement`); no platform code. |
| TraceLayerWin, D3D11TraceRenderer (`win/`), WakeGrid | Windows (AD-30): a child window below the page at its screen rectangle, whose DirectComposition tree shows a swap chain; one thread waits for the display's vertical blanks, another draws and presents each picture. `WakeGrid` turns the moments that thread woke into steady refresh times for the display clock. The same renderer in Direct3D 11, its shaders compiled when the plugin is built. |
| FramePacing (engine), TraceView, TraceGeometry | The display clock frames and sweeps are placed by (held back a refresh where the layer comes back to the shorter delay, and closing it slowly), and which refreshes show a new frame (AD-12, AD-30); the page's `traceView` parsed and checked; the lanes, grid and shading the page draws around the traces, ported and checked against its own helpers. |
| Page (`ui/`) | Bridge and store (applies only engine replies), render loop on `requestAnimationFrame`, WebGL2 renderer (or, under a native layer, the `traceView` it needs), DOM views, help. |

## 6. Runtime view

Message contents are defined only in the protocol module; 8.5 summarises them. Which thread each
step runs on is in 8.2.

### 6.1 UI session

```mermaid
sequenceDiagram
  participant P as Page (ui)
  participant Ed as Editor (UI thread)
  participant S as Session (UI thread)
  participant E as Engine
  P->>Ed: hello(protocolVersion, viewWidth, pixelRatio)
  alt no engine (no session)
    Ed-->>P: error(engineUnavailable)
  else version mismatch
    Ed->>S: hello
    S-->>P: error(protocolMismatch), session stays stopped
  else
    Ed->>S: hello
    S->>E: read settings, sample rate, channels
    S-->>P: snapshot(settings, sampleRate, inputChannels)
  end
  P->>S: setSetting(name, value)
  S->>E: validate, store if valid
  S-->>P: stateChanged(name, accepted value)
  loop Editor timer, every 100 ms
    Ed->>S: sync
    S-->>P: stateChanged for each change, a new snapshot if rate or channels changed,<br/>lanes if the lane set changed
  end
```

1. The page sends `hello` with its protocol version, view width and pixel ratio.
2. With no engine, the Editor itself replies `engineUnavailable`. Otherwise the session replies
   with one full snapshot: settings, sample rate and channel layout; on a protocol version
   mismatch it replies with an error and ignores everything until a matching `hello`. The UI shows
   either error in place of the traces.
3. The UI never updates its store optimistically. It sends `setSetting` and applies only the
   `stateChanged` reply, which always comes: a refused value is answered with the current one, so
   the control snaps back.
4. Changes made elsewhere (the host's `setState`, a new sample rate or channel count, tracks
   added to or removed from the host, the tracks shown) reach the page through the Editor's 100 ms timer, which calls the
   session's `sync`.
5. The handshake can be repeated at any time, for example after a page reload.

### 6.2 Frame delivery

```mermaid
sequenceDiagram
  participant R as Page render loop
  participant W as WebView (UI thread)
  participant F as FrameFlow
  participant A as Analysis worker
  R->>W: fetch orizon://ui/frame (the credit)
  W->>F: grant the credit
  W->>A: wake
  loop every 2 ms, or at once when woken
    alt credit held
      A->>A: produce a frame (keeps the credit if nothing changed)
    else no credit
      A->>A: advance: place new audio in sweeps only
    end
  end
  A->>F: frame made: credit spent
  F->>W: post delivery to the UI thread
  W-->>R: binary response
  R->>R: draw on every n-th animation frame (at most 95/s, within 2%), then fetch again
```

Without a credit the worker makes no frame; it only keeps the sweeps current, so a hidden page's
sweep is complete when shown (FR-9.5). Waking the worker on a request means a frame does not wait
for the next 2 ms step.

Where the editor draws the traces itself (AD-30) the display drives instead: the view's display
link on macOS 14+, the display's vertical blanks on Windows. Each callback, on the layer's own thread,
steps the display clock to its target time less the measured lead, draws the newest
frame made since the last callback (or the last one again when the page's `traceView` changed) and
presents it, and, before a refresh that shows a new frame, asks for one: the worker, woken, makes it
at the display clock's time, and the next callback draws it. Each frame is placed the margin
before the callback that draws it and shown two refreshes after that callback (three after a
picture that missed the window server's deadline, until the layer comes back, AD-30), and
successive frames exactly n refreshes apart, but where the layer comes back: that callback draws
nothing and asks for no frame, the next draws the frame it kept, and the refresh regained is
closed at 0.25 ms a callback. The page's fetch takes
a copy of the newest frame drawn that it has not had, as it needs one (AD-30: at once when the
frame's structure changed or it is frozen, since no newer frame may come, and otherwise once a
readout interval), and never makes one, so the sweeps advance whenever the display has not
asked. On Windows a picture that finds the swap chain's one slot still taken is drawn at the next
refresh, from the newest frame: one picture stays for two refreshes and the next moves by two
refreshes' worth (AD-30).

### 6.3 Freeze and trigger states

Two things are independent: why the display is frozen, and, in the Single trigger mode, whether
it is armed.

The display:

```mermaid
stateDiagram-v2
  [*] --> Live
  Live --> FrozenUser: Freeze
  Live --> FrozenAuto: transport stops [Auto-freeze on]
  Live --> FrozenSingle: trigger [Single trigger mode, armed]
  FrozenAuto --> Live: transport plays [Trigger, Free]
  FrozenAuto --> Resuming: transport plays [Beats]
  Resuming --> Live: paced playhead reaches the audio played after the stop
  Resuming --> FrozenAuto: transport stops
  Resuming --> FrozenUser: Auto-freeze turned off
  Resuming --> Live: Unfreeze or Re-arm
  FrozenAuto --> FrozenUser: Auto-freeze turned off
  FrozenUser --> Live: Unfreeze or Re-arm
  FrozenAuto --> Live: Unfreeze (cancels the resume) or Re-arm
  FrozenSingle --> Live: Unfreeze or Re-arm
```

The Single trigger mode (the Trigger time base):

```mermaid
stateDiagram-v2
  [*] --> Armed
  Armed --> Disarmed: frame captured (the display freezes)
  Disarmed --> Armed: Re-arm
```

- Only an automatic freeze is ended by playback (FR-11). In Beats, Resuming still shows the frozen
  picture: the paced playhead is a delay behind the newest audio, in audio from the stop.
- Re-arm is the page sending `arm` and then `freeze(false)`, so it also ends any freeze.
- Unfrozen without Re-arm, the Single trigger mode stays disarmed and keeps showing the last trace.
- Every frozen state holds audio as FR-6 and FR-9.6 describe.

### 6.4 Reading another instance

When the page shows Multi, the worker asks the registry for every instance, keeps those this
instance shows (FR-14.1), takes shared ownership of each of their engines for the read, maps this track's window to each track's own
capture through the musical clocks (AD-15), and reads their rings directly. Nothing runs on any
audio thread for this; an instance removed meanwhile stays readable until the read ends.

### 6.5 Instance and editor lifecycle

```mermaid
sequenceDiagram
  participant H as Host
  participant P as Processor
  participant C as Controller
  participant Ed as Editor
  H->>P: initialize
  P->>P: create Engine, add it to EngineRegistry (token) and InstanceRegistry
  H->>P: setupProcessing(rate)
  P->>P: prepare: size the capture for the rate
  H->>P: connect
  P->>C: message with the engine's token
  C->>C: find the engine by token (shared ownership)
  H->>C: setChannelContextInfos
  C->>C: store track name, colour, order in the Engine
  H->>C: createView
  C->>Ed: new Editor(engine)
  H->>Ed: attached
  Ed->>Ed: webview, dispatcher and 100 ms timer, Analyzer, FrameFlow, Session, worker
  H->>Ed: removed
  Ed->>Ed: join the worker first, then drop the timer, session, flow, analyzer, view
  H->>P: terminate
  P->>P: leave both registries, readers keep the engine until they finish
```

- Bus arrangements other than one input and one output of the same mono or stereo layout are
  refused.
- A `setupProcessing` while active, which the VST3 rules do not allow but some hosts send, keeps
  the capture's size and lets holds shrink to fit, rather than move memory under the audio thread.
  A triggered Single view whose rate rises this way with no new audio keeps its last frame until
  audio arrives: an accepted limit of QS-12, too rare and brief to justify more state.
- The editor's state (holds, zoom, cursors) goes with it; the tracks Multi shows stay on the Engine
  (8.4).

### 6.6 Saving and restoring a project

```mermaid
sequenceDiagram
  participant H as Host (UI thread)
  participant P as Processor
  participant C as Controller
  participant E as Engine settings
  participant S as Session (if an editor is open)
  H->>P: getState(stream)
  P->>E: read
  P-->>H: {"version": 2, "settings": {...}}
  H->>P: setState(stream)
  P->>P: read at most 1 MB, parse, migrate, validate each field
  P->>E: replace all settings
  H->>C: setComponentState (ignored: the controller keeps no copy)
  Note over S: within 100 ms, sync sends stateChanged for each change
```

How state is read, migrated and validated is in 8.4.

## 7. Deployment view

```mermaid
flowchart LR
  Tag["v* tag"] --> Version["release-version:<br/>tag names the CMake version,<br/>commit is on main"]
  Version --> Mac["release-macos:<br/>universal, Developer ID signed,<br/>notarized; the page's web build"]
  Version --> Win["release-windows:<br/>x64"]
  Mac --> Draft["release-draft:<br/>SHA256SUMS.txt,<br/>build provenance,<br/>draft release"]
  Win --> Draft
  Draft --> Manual["HOSTS.md smoke test,<br/>soak.sh"]
  Manual --> Publish["Published by hand"]
```

- One `.vst3` bundle per platform: universal (arm64 and x86_64) on macOS, x64 on Windows; on
  macOS also the Audio Unit, `Sineless.component`, universal.
- Each platform's release on GitHub Releases is a zip and an installer. The macOS installer
  installs both formats for the user, without a password, into `~/Library/Audio/Plug-Ins/VST3`
  and `~/Library/Audio/Plug-Ins/Components`, opening on a checkbox for each so that either can be
  left out; the Windows installer installs into `C:\Program Files\Common Files\VST3` for all
  users. From a zip, users move the bundles into those folders.
- At run time the plugin writes to disk only on Windows: WebView2's profile, in
  `%LOCALAPPDATA%\Orizon Audio\Sineless\WebView2-<n>` (8.7).
- The macOS bundles and installer are signed with a Developer ID and the installer notarized, its
  ticket and each bundle's stapled (AD-33), from the `apple-signing` environment, which only `main`
  and `v*` tags may use; macOS opens the downloads with no Open Anyway or Terminal step, and the
  release runner checks Gatekeeper accepts them as notarized. The Windows bundle is not signed.
- Each release also carries `Sineless-<version>-web.zip`: the editor's page alone, built with paths
  relative to it, which runs in a browser on its built-in mock (§5, `ui`). The website's controls
  reference shows it in a frame, from that release's zip, started in the state each page describes;
  `release-macos` fails if the build names an absolute path.
- Each release also carries `Sineless-screenshot.png`, the README's picture of the editor, taken
  from that page in Chromium (`scripts/release-screenshot.ts`), under the same name in every
  release so the README shows the latest's: the song's mix, its Kick, Bass, Clap and Closed Hat. A
  shot (`scripts/screenshot.ts`) starts the page in the settings and the song's scene it names, presses the buttons it names and freezes it at a time it names, on a clock it
  holds, so the same shot is the same picture on any machine; the website runs that file from the
  release's source for pictures of its own. CI's `shots` job takes the pictures on every change but
  documentation, and `release-macos` fails, making no draft, if the README's cannot be made.
- Each release carries `SHA256SUMS.txt` and a build provenance attestation, also attached as
  `Sineless-<version>.intoto.jsonl` so a download can be checked from the files alone with
  `gh attestation verify`.
- A release is built only from a commit on `main` whose tag names the version in
  `CMakeLists.txt` (`scripts/release-on-main.ts`, `scripts/release-version.ts`); anything else
  stops the workflow.
- Packaging checks each bundle: the macOS minimum version and both architectures, and on Windows
  the x64 machine type and no dependency on the Visual C++ runtime DLLs. The release runner
  installs each installer and checks what it installed.
- Each bundle carries the licences of the third-party code compiled into it
  (`cmake/Licences.cmake`).
- The release workflow can be run as a dry run by hand, and runs as one on a pull request that
  changes its scripts. A run by hand on `main` or a tag signs and notarizes but creates no release;
  a pull request's run, and one by hand on another branch, build ad hoc.

## 8. Crosscutting concepts

### 8.1 Dependencies

| Dependency | Licence | Scope | Purpose | Pinned by |
| --- | --- | --- | --- | --- |
| VST3 SDK | MIT | shipped | Plugin API. | FetchContent, git tag |
| WebView2 SDK | BSD-3-Clause | shipped (Windows) | Webview embedding; static loader. | NuGet version + SHA-256 |
| AudioUnitSDK | Apache-2.0 | shipped (macOS Audio Unit) | The Audio Unit (AUv2) API: dispatch, buses, state, render. Its headers need C++23. | FetchContent, URL + SHA-256 |
| nlohmann/json | MIT | shipped | Control messages and saved state. | FetchContent, URL + SHA-256 |
| Geist, Geist Mono | SIL OFL 1.1 | shipped (embedded in the UI) | The UI's fonts, the same on every system (subset; see `ui/src/fonts/README.md`). | In repo |
| GoogleTest (with GMock) | BSD-3-Clause | tests | C++ unit tests. | FetchContent, URL + SHA-256 |
| TypeScript, Vite, Vitest, ESLint, typescript-eslint, Prettier, @types/node | Apache-2.0 / MIT | dev | UI build, dev server, tests, lint. | `package-lock.json` |
| Playwright, @vitest/browser-playwright | Apache-2.0 / MIT | dev | App tests in WebKit and Chromium. | `package-lock.json` |
| fast-check | MIT | dev | Property tests. | `package-lock.json` |
| Stryker | Apache-2.0 | dev | TypeScript mutation testing (`tools/mutation`). | its own lock file |
| pluginval | GPL-3.0 | checks | Host-like stress testing of the built VST3 plugin and Audio Unit. | download, version + SHA-256 |
| LLVM 23 (clang, clang-tidy, clang-format, sanitizers, libFuzzer) | Apache-2.0 with LLVM exception | checks | Lint, sanitizers, fuzzing on Linux; clang-tidy on Windows. | apt.llvm.org; clang-format via pipx version |
| Mull | Apache-2.0 | checks | C++ mutation testing. | `.deb` + SHA-256 |
| reuse (with charset-normalizer) | GPL-3.0-or-later; MIT | checks | Every file's copyright and licence (`REUSE.toml`). | pipx version |
| GitHub Actions, Docker base images | various | CI | CI and release. | commit SHA; image digest |

Dependabot updates npm, Actions and Docker images weekly; the C++ dependencies are updated by hand.
A new dependency is agreed on first and pinned (CONTRIBUTING.md).

### 8.2 Real-time safety and threads

- `Processor::process` and everything it calls are marked `ORIZON_NONBLOCKING`
  (`[[clang::nonblocking]]` where supported), and `-Wfunction-effects` is enabled on every
  compiler that accepts it.
- RealtimeSanitizer runs the processor tests on Linux with LLVM 23.
- On every compiler, tests replace global `operator new`/`delete` with counting versions and
  assert that the audio path makes no allocations.
- The audio thread's work per block: copy the block into the capture ring (a lock-free writer),
  publish one musical stamp and one block stamp (seqlock writers; the block stamp's time is a
  nonblocking read of the monotonic clock, AD-29). It never waits on a reader.
- A performance benchmark runs eight instances and requires that all of them together use at most
  5% of each block's duration, at the 99.9th percentile (QS-1).

**Threads.** Three kinds of thread touch an instance, and a fourth where the editor draws the
traces itself (AD-30): the native layer's render thread (the display link's on macOS 14+; on
Windows one of the layer's own, woken by a second that only waits for the display's vertical
blanks), which steps the display clock, draws and presents, and shares with the
worker only atomics (the clock) and FrameFlow's lock (the request and the frame). Only the audio
thread is real-time.

```mermaid
flowchart LR
  subgraph AT["Host audio thread"]
    Proc["Processor::process"]
  end
  subgraph UT["Host UI thread"]
    Ctrl["Controller"]
    Ed["Editor, 100 ms timer"]
    Ses["Session"]
    Del["FrameFlow delivery"]
    WV["WebView"]
  end
  subgraph WT["Analysis worker, per open editor"]
    Step["FrameFlow step"]
    An["Analyzer"]
  end
  subgraph Eng["Engine, shared ownership"]
    Ring[("CaptureRing")]
    TL[("Timeline")]
    Set[("SettingsStore")]
    Trk[("TrackInfo")]
  end
  Proc -- "write, lock-free" --> Ring
  Proc -- "stamp, seqlock" --> TL
  Ctrl -- "track info" --> Trk
  WV -- "messages" --> Ses
  Ed -- "sync" --> Ses
  Ses -- "settings" --> Set
  Ses -- "commands" --> An
  WV -- "credit, wake" --> Step
  Step --> An
  An -- "read" --> Ring & TL & Set & Trk
  Step -- "post" --> Del --> WV
```

| Shared object | Written by | Read by | How |
| --- | --- | --- | --- |
| CaptureRing samples | Audio thread | Workers (this instance's and others') | Lock-free. The writer publishes the index it is about to overwrite before writing and the written end after, so a reader detects samples overwritten while it copied. Readers take the storage pointer under a lock the writer never takes. |
| Timeline stamp | Audio thread | Workers | Seqlock: the writer never waits; a reader retries if it overlapped a write. |
| Block stamp (capture index, arrival time, paced) | Audio thread | Workers | Seqlock, as the Timeline stamp. The time is read with `monotonicNanos`, a nonblocking read of the platform's monotonic clock. |
| SettingsStore | UI thread (session, `setState`) | UI thread, workers | Mutex. The audio thread never reads settings. |
| TrackInfo, compared set | UI thread (controller, session) | Workers | Mutex. |
| Analyzer commands (freeze, pan, view, arm, Compare) | UI thread (session) | Its worker | Mutex; the worker takes them on its next step. |
| Published lane set | Worker | UI thread (session) | Mutex. |
| FrameFlow credit and frame | UI thread (credit), worker (frame) | The other | Mutex; delivery is posted to the UI thread. |
| InstanceRegistry | Any thread adding or removing an instance | Workers | Mutex over weak references; a reader holds each engine by shared ownership while it reads. |

No lock is ever taken by the audio thread, and no thread waits for it.

### 8.3 Build, checks and testing

CMake builds the C++; presets cover macOS, Windows x64, Linux and the sanitizer, fuzz and
benchmark builds. Test levels, where each runs and the definition of done are in
[CONTRIBUTING.md](../CONTRIBUTING.md); review questions in [REVIEW.md](../REVIEW.md). In summary:

| Kind | What | Where |
| --- | --- | --- |
| Static | `tsc -b` (strict, `noUncheckedIndexedAccess`, `exactOptionalPropertyTypes`), ESLint (strict type-checked), Prettier, clang-format, clang-tidy | Linux; clang-tidy for the macOS glue on macOS and for the Windows glue on Windows |
| Unit, component, contract | GoogleTest and Vitest; golden frames and messages shared by C++ and TypeScript, golden saved states for C++; a signal corpus of approved frames; a matrix of sample rates, spans, mono/stereo, live/frozen | All platforms |
| Integration and app | The editor with its page in a real WKWebView or WebView2; on macOS, the page in a program linked as an older SDK compared with one linked as the current SDK (QS-15); the real page against the mock, and on sessions the real engine recorded, in WebKit and Chromium (Playwright) | macOS, Windows |
| Conformance | Steinberg VST3 validator (part of the build); pluginval at strictness 10; for the Audio Unit, Apple's auval (strict, in and out of process) and pluginval on a copy installed for the user (`scripts/validate-au.sh`) | macOS, Windows |
| Sanitizers | RealtimeSanitizer, ThreadSanitizer, AddressSanitizer + LeakSanitizer + UBSan on the shared code (Linux); ASan + UBSan and TSan on the macOS glue; MSVC ASan on the Windows glue | Linux, macOS, Windows |
| Fuzzing | libFuzzer on state loading, setting values, the session's messages, and host events (rates, channels, generated audio, transport, tracks joining and leaving, freezing), checking that the same events draw the same frames; fast-check on frame decoding and transport. Five minutes per pull request, 30 nightly, from a corpus kept on main | Linux |
| Mutation | Mutation testing of changed lines (Stryker, Mull; each C++ mutant stopped at a limit from its tests' time with no mutant), the mutants no test noticed triaged in CI (below) | Linux |
| Performance | Audio-thread deadline, frame rate, analysis CPU, reopen leaks (section 10); reported in CI, judged locally | macOS, Windows |
| Release | Soak test (`scripts/soak.sh`), the HOSTS.md smoke test by hand; occasionally the full HOSTS.md protocol and the scripted REAPER test on Windows (CONTRIBUTING.md, Releasing) | Before a release |

CI runs on pull requests, the merge queue and pushes to main; changes to documentation only skip
the builds. `main` is changed only through the merge queue. A push to main whose commit the queue
already tested only fuzzes and builds what fills main's compiler caches, which no other run saves
for main; the performance measurements (reported, never judged on CI) come from the pull request's
run. When it cannot be told whether the queue tested the commit, everything runs.

```mermaid
flowchart TB
  PR["Pull request push"] --> CI["CI: build, tests, lint, sanitizers, fuzzing,<br/>mutation, performance"]
  PR --> AIR["ai-review: specialist reviewers,<br/>then a verifier per Important finding"]
  CI -- "when it completes" --> MT["mutation-triage: judges the mutants<br/>no test noticed"]
  AIR -- "required status" --> Q["Merge queue"]
  CI -- "required checks" --> Q
  MT -. "answered before queueing" .-> Q
  Q --> CIQ["CI again, without fuzzing"]
  CIQ --> Main["main"]
  Main --> CIM["CI on the push: fuzzing and the cache builds"]
```

- **ai-review** reviews each push against REVIEW.md and fails while a verified finding is
  Important. Its verifiers see the author's answers to earlier findings, and keep a finding an
  answer covers only if they show the answer wrong. A maintainer can start it on a fork's pull request with `/ai-review`, or pass it with
  `/ai-review waive <reason>`; after three failed reviews the pull request is labelled
  `needs-human`, and its author stops fixing findings until a maintainer has decided: a Claude
  Code hook keeps an agent session from pushing to it, asking for another review or removing the
  label, and from pushing while a review is running. In the merge queue it passes at once: the
  pull request was reviewed.
- **mutation-triage** runs after CI, from `main`'s version of the workflow, and passes or fails
  on whether each surviving mutant needs a test (REVIEW.md); `/mutation-triage waive <reason>`
  passes it.
- **ci-retry** runs after a failed CI run, from `main`'s version of the workflow: when every job
  that failed never got a runner, it reruns a pull request's or main's failed jobs once, and
  comments on the pull request of a merge-queue run, to be queued again.
- Fuzzing also runs nightly for 30 minutes. Dependency review fails a pull request that adds a
  dependency with a known vulnerability; OpenSSF Scorecard runs weekly; a closed pull request's
  caches are deleted.

**Frame timing.** Motion that stutters, judders or flickers is measured at the screen, not from
the page's or the engine's own timestamps (the `frame-timing` skill). With
`SINELESS_FRAME_BARCODE=1` in the host's environment as the editor opens, every picture of the
traces, the page's (WebGL) and the editor's (Metal, Direct3D) alike, carries the frame barcode in the
screen's top right corner, which the cursor readouts and the Meter give up meanwhile (FR-12.1, FR-12.2, FR-7): two rows
of cells holding the picture's number and the time it was drawn for (`limits.ts`). A screen
recording, read back by `scripts/frame-barcode`, then counts per refresh the pictures shown on
time or late, the repeats with nothing drawn for them (making) or with a picture drawn and shown
late or never (presentation), and what the recorder itself missed. Nothing else changes with the
switch, and nothing is drawn without it.

### 8.4 State and persistence

Every value a user sees or sets lives in one of three tiers. A new value is placed in a tier by
what it is, not by convenience.

| Tier | Lasts | Values |
| --- | --- | --- |
| Saved with the project | Until changed; travels with the project | The settings table (1.2.3); the editor's size the user chose (1.5). |
| Kept while the plugin is loaded | Until the instance is removed or the project closed; survives closing and opening the editor | The tracks Multi shows (on the Engine). |
| Reset when the editor closes | The editor session | Freeze and held audio, pan, zoom, cursors, Preview fix, Help. |

Saved state:

- Format: `{ "version": n, "settings": { ... }, "editor": { "width", "height" } }`, current
  version in the header. Settings are saved by name, and enum and flag values by the names of
  their values, so the protocol may reorder or add values without breaking saved projects;
  renaming or removing one needs a migration.
- `editor` is the size the user chose, in CSS pixels, absent until the user resizes. Width and
  height that are not both numbers give the default size; the editor raises a size below its
  minimum and lowers one above its largest (16384) when it opens. It is read only when the editor
  opens: a project, preset or host undo loaded while the editor is open applies at the next open.
  Older versions ignore it.
- On load, migrations run in sequence from the saved version up to the current one. Version 2
  made Beats the default time base; its migration gives a version 1 state without a time base
  (saved before tempo sync) the Seconds time base. Version 3 made Free a time base: a Seconds
  project opens in Free where its window ran free (the Free trigger mode, or a span above 1 s),
  else in Trigger; its span goes to the span whose range holds it, and to Free's, clamped to Free's
  range, where it ran free; a missing or invalid span counts as 1 s, the old default; the Free
  trigger mode becomes Auto. Version 4 made Compare a switch in Multi rather than a display mode: a
  project saved in Compare opens in Multi with Compare on. Version 5 counts beat spans in bars: a
  span saved in beats opens as the bar span it equals in 4/4 (2 beats as 1/2 bar, 1 beat as 1/4
  bar, shorter ones as 1/8 bar). Version 6 sets the grid's time and level steps with one Density:
  a project opens with its Time step's density, and a Level step that differed is lost; a missing
  or unreadable Time step gives Medium. Version 7 has no groups: the group is dropped, and each
  instance opens showing its own track (FR-14.1).
- Each field is validated on its own. A missing or invalid field takes its default, and unknown
  fields are ignored, so a project saved by a newer version still opens in an older one; a
  setting added without a version change is simply absent from older states.
- Loading never throws to the host. A state larger than 1 MB, a stream that fails or ends early,
  or text that does not parse loads every default; a state that parses loads field by field as
  above.
- The processor's engine holds the only copy; the controller ignores the component state.
- Tests keep a golden state for each state version, and for each release that adds settings
  without a new version, and prove that every setting and every value name in them still loads
  (`engine/tests/data`).

### 8.5 Engine–UI protocol

Defined in `protocol/src`; `protocolVersion` (current value in the header) changes on any
incompatible change.

**Control messages** (JSON over the webview's message channel):

| Message | Direction | Fields | Purpose |
| --- | --- | --- | --- |
| `hello` | UI → engine | protocolVersion, viewWidth, pixelRatio | Start or restart a session. |
| `snapshot` | engine → UI | protocolVersion, settings, sampleRate, inputChannels; on macOS 14+ nativeTraces, nativeGraphicsLost; frameBarcode while the diagnostic switch is on | Full state. |
| `error` | engine → UI | code (`protocolMismatch`, `engineUnavailable`), message | Replace the screen with an explanation. |
| `setSetting` | UI → engine | name, value | Change a setting. |
| `stateChanged` | engine → UI | name, value | The setting's accepted value. |
| `viewport` | UI → engine | viewWidth, pixelRatio | Screen width in device pixels. |
| `freeze` | UI → engine | frozen | Freeze or unfreeze. |
| `pan` | UI → engine | seconds | Pan back through held audio. |
| `arm` | UI → engine | — | Re-arm Single. |
| `view` | UI → engine | start, end (fractions of the span) | Zoom. |
| `lanes` | engine → UI | laneSet, lanes (id, name, colour, own, instance) | Who the lanes are; `instance` numbers the instances on one track (FR-14.3), 0 for a track's only one. |
| `tracks` | engine → UI | tracks (id, name, colour, own, instance, shown) | Every Sineless instance in the process, in the lanes' order, and which this instance's Multi shows (FR-14.1); sent in Multi when the list changes. |
| `showTracks` | UI → engine | ids | The other tracks to show, at most 14. |
| `previewFix` | UI → engine | on | Preview fix. |
| `traceView` | UI → engine | viewStart, viewEnd, layout, traceShape, verticalScaleDb, dim, highlight (the overlaid trace highlighted: a view's name or a lane's track id, or none), lineWidth, emptyFrameLanes, colours, laneSets (each lane's colour and whether it is this track's), the gained and lost colours, gridChoice (the grid drawn: type, the Density's time and level steps, Beat division) | What only the page knows about drawing the traces, while the editor draws them (AD-30). |
| `nativeGraphicsLost` | engine → UI | — | The editor's native drawing stopped for good (AD-30). |
| `about` | editor → UI | version, contact | In reply to every `hello`, first and with or without an engine: the version the host lists, and whether the build has a vendor's site to open (FR-13.1). |
| `contact` | UI → editor | — | Open the vendor's site, at its home page, in the default browser, if the build has one (FR-13.1). |

- `snapshot` is sent in reply to `hello`, and again when the sample rate or channel count changes;
  `stateChanged` in reply to every `setSetting` and for each change found by the 100 ms sync;
  `lanes` when the set of lanes changes.
- The native side ignores every message before a `hello` it accepts (but `resize`, `traceView`
  and `contact`, which the editor itself handles), and drops a message of an
  unknown type or with missing or malformed fields without replying, except a `setSetting` for a
  known setting, which is always answered (6.1).
- Each `lanes` message and each frame carry a lane set id. The page names and colours a frame's
  lanes from the `lanes` message with the same id (the latest one until it arrives), so labels
  stay with their traces although the two travel separately.

**Frames** (binary, little-endian; the reply to `fetch("orizon://ui/frame")`): a fixed header
(`frameHeaderFields` in `protocol/src/frame.ts`, 152 bytes), then float32 data.

| Part | Contents |
| --- | --- |
| Header | mode (min/max or raw), flags, views, lane count, point count; view start and end, cycle start (quarter notes), cycle seconds and the sweep cursor as float64, precise at a view of a few samples late in a song or a long sweep; the grid's column of a free-running frame's first column (float64; NaN in every other frame), by which an editor that draws the traces itself moves the traces it kept (AD-30); start fraction; peak, RMS; true peak, DC offset, loudness and correlation (NaN while the Meter is off); span and bar in quarter notes; visible samples; lane set; summing gain and fixed gain; pan reach; invalid sample count and lane mask; sample rate; span seconds; readout and trigger views; trigger position; points per sample; what a Compare frame's last lane is (the sum or the difference) and the difference's null depth. |
| Flags | triggered, frozen, freeRunning, synced, limited, compared, partial (shown as "Filling" live, "Partial" frozen). |
| Data | Per view (Single) or per lane (Multi, Compare; the sum or the difference last): min/max pairs or raw points. A raw frame with more than one point per sample carries the wave between its samples: every `pointsPerSample`th point, from the first, is a sample. Compare frames then carry three values for each track: its correlation, its offset in samples (in the difference, the delay Align takes out, to a fraction of a sample) and its polarity. |

For example, a Compare frame with three tracks has four lanes (the sum last): 4 × point count × 2
floats of min/max pairs, then 3 × 3 match values.

"No value" travels as NaN (8.6).

### 8.6 Values and levels

- "No value" (not measured, silent, never sounding together) is NaN and shows "—"; a real 0 dB or
  0 correlation stays distinguishable. One exception: the Meter's Loudness of a view of silence
  that starts within about 30 ms of loud audio (low notes; about 10 ms after a full-scale 1 kHz
  tone) reads the K-weighting filters' tail, as a meter running through the passage would, and
  its True peak the points just inside the view, which read the loud samples before it (FR-7).
- Levels are converted, floored and formatted only through the shared helpers
  (`protocol/src/limits.ts`, `ui/src/view/format.ts`).
- Three different "too quiet" limits apply to three quantities: level readouts show −∞ at or
  below −120 dBFS; a summing gain shows −∞ at or below −140 dB; analysis (Compare, the hover's
  cycles) ignores audio at or below −90 dBFS RMS.
- Samples that are not finite are left out of measurements, counted, and shown: an "Invalid
  samples" chip, and, while the lane labels show, affected lanes named in yellow, the problem
  colour.

Shared limits (`protocol/src/limits.ts`, generated into the C++ header; the file explains each):

| Name | Value | What it is |
| --- | --- | --- |
| `levelFloorDbfs` | −120 dBFS | Level readouts show −∞ at or below. |
| `gainFloorDb` | −140 dB | Summing gains, and the difference's null depth, show −∞ at or below. |
| `analysisGateDbfs` | −90 dBFS | Analysis ignores audio at or below. |
| `crossingHysteresis` | 0.1 | Of peak-to-peak, for finding cycles. |
| `periodTolerance` | 0.15 | A cycle under the hover is steady when a neighbouring cycle lasts within this fraction of it. |
| `frozenHoldSeconds` | 4 s | How far a frozen Trigger or Free view pans back (the longest span, Free's); the freeze holds twice `pacingDelayCapSeconds` more (AD-29). |
| `defaultTriggerPosition` | 0.1 | The Trigger position setting's default: the trigger point's place from the left, and where it sat before it was a setting. |
| `longestTriggerSpanSeconds` | 1 s | Trigger's longest span: longer, a trigger holds one trace too long. |
| `shortestFreeSpanSeconds` | 0.1 s | Free's shortest span: a refresh moves the window a sixth of the screen at 60 Hz. |
| `pacingDelayCapSeconds` | 0.125 s | Most a paced edge trails the newest audio (4096-sample blocks at 44.1 kHz and a third). |
| `pacedSpanMinimumSeconds` | 0.02 s | Shorter spans are not paced (their whole trace is new every frame). |
| `minimumViewSamples` | 32 | Narrowest zoom, in samples at every span: a few cycles of a high tone. |
| `minPointsPerSample`, `maxPointsPerSample` | 4, 16 | The wave between samples in every raw frame, from one sample a column: at least 4 points a sample (straight lines between samples would read a crest up to 2.4 dB low beside the columns), at most 16 (a point within a thirty-second of a sample of every crest). |
| `sampleDotSpacing`, `sampleDotRadius` | 3, 1 line widths | Samples are dotted from this spacing (closer, dots merge into a line), dots this large. |
| `maxLanes` | 16 | Multi's lanes: the tracks shown and, with Compare on, the lane it adds. |
| `maxShownTracks` | 15 | Tracks Multi shows, this one included: one fewer than the lanes, so that Compare's lane always has a place (FR-14.2). |
| `readoutIntervalSeconds` | 0.1 s | Readout refresh. |
| `matchReachSeconds` | 0.01 s | Compare offset reach, each way. |
| `matchWindowSeconds` | 8 s | Audio Compare matches over. |
| `differenceSharedStrength` | 0.4 | How far what both tracks cover in the difference's lane is moved from the screen's colour to this track's, opaque: the gained and lost colours stand out on a track of any colour. |
| `overlaidTraceAlpha` | 0.65 | Opacity, as a whole, of every overlaid trace sharing its lane with another but a highlighted one, so the one behind shows through (FR-5, FR-14.2, FR-16.4). |
| `highlightOthersAlpha` | 0.35 | While one overlaid trace is highlighted, the share of the way from the screen's colour to its own that every other trace in its lane keeps (FR-16.4). |
| `filledAreaLineHalf` | 0.5 px | Half line width the difference lane's filled parts are drawn with: fully covered inside, an edge half a pixel soft. |
| `alignReachSeconds` | 0.25 s | Align's delay reach, each way: an effect's latency (look-ahead, linear phase), where the sum's fix is for microphone distances. With a late block it fits in what a lane's hold keeps beyond the span (0.53 s at 384 kHz). |
| `summingMarginDb` | 1 dB | Harmless summing band. |
| `loudnessBlockSeconds`, `loudnessStepSeconds` | 0.4 s, 0.1 s | BS.1770 gating blocks and their step (75% overlap). |
| `loudnessOffsetLufs` | −0.691 | BS.1770's offset: a 0 dBFS 1 kHz sine in one channel reads −3.01 LUFS. |
| `loudnessAbsoluteGateLufs`, `loudnessRelativeGateLu` | −70 LUFS, −10 LU | BS.1770's gates. |
| `dcOffsetMinimumSeconds` | 0.2 s | Shortest view with a DC offset: four periods of 20 Hz. |
| `truePeakHalfRateHz`, `truePeakSampleRateHz` | 96 kHz, 192 kHz | True peak reads 2 points a sample from the first rate, the samples alone from the second. |
| `minimumEditorWidth` | 1040 px | Editor minimum width. |
| `minimumEditorHeight` | 500 px | Editor minimum height: the tallest corner panel fits. |
| `minimumLaneHeight` | 40 px | Stacked lane minimum height. |
| `chromeHeight` | 84 px | Height around the screen. |

Engine-only thresholds live in the engine source, each with its reason; the requirements state
the behaviour they set: the Auto timeout (FR-3), the sweep cap
and tempo tolerance (FR-9.3, FR-9.4), Compare's "together", "audible" and "related" levels and its
match pacing (FR-15.3, FR-15.4), the 10 ms statistics block and the lane hold margin (5.2), and
the highest sample rate the capture is sized for (5.2, CaptureRing).

**Floating point.** NaN and infinity must survive the build: "no value" is NaN, and samples that
are not finite are detected and counted. The engine therefore needs a precise floating-point
model; the VST3 SDK turns on `/fp:fast`, the project turns it off again
(`cmake/ProjectOptions.cmake`), and `engine/include/engine/PreciseFloatingPoint.h` fails the build
under `/fp:fast` or `-ffast-math`.

### 8.7 Webview integration

The editor hosts its page in the system's webview through its own thin wrapper per platform
(AD-4): `editor/src/mac/WebViewMac.mm` and `editor/src/win/WebViewWin.cpp`.

- **One origin.** The page and its fonts are embedded in the binary and served from `orizon://ui/`
  (AD-11); the frame endpoint is `orizon://ui/frame`. Native code accepts messages only from that
  origin's main frame.
- **Several plugins in one process.** On macOS the Objective-C classes are created at run time
  with names unique to the loaded binary, so two copies or versions of Sineless, or another
  plugin's classes, never clash.
- **Keyboard.** Keystrokes go to the host unless a text field in the page has focus, so the
  host's transport shortcuts keep working. On Windows, where WebView2 runs in another process,
  shortcuts arrive as accelerator keys and the page reports other keys for forwarding.
- **WebView2 profile (Windows).** WebView2 keeps a profile on disk. Its default folder sits next to
  the host's executable, which may not be writable, so it is set to
  `%LOCALAPPDATA%\Orizon Audio\Sineless\WebView2-<n>`. Views sharing a folder share one browser
  process, which refuses views with other environment options or another DPI awareness: `<n>`
  changes with the options, and DPI-unaware host windows (Live's Auto-Scale) get a folder of
  their own. The editor tests keep theirs under `%TEMP%\Sineless tests`, so that the tests that
  end their browser never stop an editor a host has open on the same machine.
- **No flash.** The panel colour is also the webview's native background.
- **Native traces (macOS 14+, AD-30).** The web view stops painting its background
  (`drawsBackground`) and the page's own stylesheet makes it transparent over the screen; the trace
  layer sits below it at the screen's rectangle, takes no events, and is hidden with the page
  (before it has loaded, while it reloads after a crash, behind a failure message). Its view
  follows the container's size and backing scale itself, and the container clips it with the page.
- **Native traces (Windows, AD-30).** The web view's default background is transparent and the
  page's stylesheet makes it transparent over the screen, as on macOS. The trace layer is a child
  window at the bottom of the editor's container, disabled so that it takes no events, hidden with
  the page as on macOS. The container paints the panel colour under the page as well as around it
  (under an opaque page it leaves its children's area out; under a transparent one that left
  whatever the editor grew by black). The layer's picture is the page's screen on the device
  pixels the browser puts it at. At a display scale that is no whole number (125 %, 150 %, 175 %)
  those are not the CSS rectangle times the scale: the browser makes the screen's border a whole
  number of device pixels, lays the page out in a viewport rounded up to whole CSS pixels (up to
  two device pixels more than the web view has), and snaps each edge on its own; the layer follows
  the same rules, checked against the page at six scales. In a DPI-unaware host window (Live's
  Auto-Scale) the compositor magnifies the window's content, so the layer's composition tree is
  scaled down by as much and the picture stays on device pixels; at a window size that is no whole
  number of device pixels the magnification spreads the page's border over two faint pixels, with
  the page drawing the traces as well.
- **Crash recovery** is in 8.9.

**Hardening.** The context menu is off on both platforms. On Windows, page zoom, pinch
zoom of the page, browser accelerator keys and developer tools are off too; on macOS, the first
click acts in an inactive window.

### 8.8 Security

Sineless opens no network connection or socket and serves only its embedded content (10.1); About Us
opens the vendor's site in the system's default browser, which makes the connection (FR-13.1). The
inputs it does not control are the threats it guards against (SECURITY.md):

| Input | Risk | Guard | Checked by |
| --- | --- | --- | --- |
| Plugin state from a project someone else made | Crash or memory corruption while loading | At most 1 MB read; parsed by nlohmann/json; each field validated against the settings table, an invalid one refused (FR-8); never throws to the host | State fuzzer, `StateFaultTests`, ASan + UBSan |
| Messages from the page | A page that misbehaves drives the engine into bad state | Only from `orizon://ui/`'s main frame; unknown or malformed messages dropped; settings validated; the viewport width capped at 16384 columns | Session fuzzer, `SessionTests` (the width cap: `CapsTheTraceWidthAPageCanAskFor`); ignoring a message from another origin has no test of its own (R-8) |
| Navigation from the page | The page loads or opens content from elsewhere | Navigation outside `orizon://ui/` and new windows are refused on both platforms; the page can ask only for the vendor's site, which the editor opens from its own build-time address, in the default browser | `EditorTests` on both platforms: `StaysOnTheEmbeddedUi` for navigation, `AboutUsOpensTheVendorsPageOnlyInABrandedBuild` for the vendor's site; the refusal of a new window has no test of its own (R-8) |
| Audio | Samples that are not finite corrupt readouts | Left out of every measurement, counted and reported (FR-7) | Signal corpus, `invalid-samples.test.ts`, host fuzzer |
| Downloads | A release altered after it was built | Checksums and a build provenance attestation (7); on macOS a Developer ID signature and notarization (AD-33) | Release workflow |

Vulnerabilities are reported privately through GitHub's security advisories (SECURITY.md).
Unsigned Windows binaries are a known limit, not a vulnerability (R-4).

### 8.9 Failure handling

What happens when something the editor depends on fails. In every case audio keeps passing
through unchanged, and the editor says what happened in place of the traces.

| Failure | What the user sees | Where |
| --- | --- | --- |
| The editor finds no engine (AD-10) | "Display unavailable" | Editor, `drawing-state.ts` |
| The page and the plugin come from different releases | "Version mismatch", and the session stays stopped | Session |
| No WebGL2, the shaders fail to build, or the graphics memory for the traces cannot be allocated (at start, when the window grows or when more traces are shown) | "Graphics unavailable" | `drawing-state.ts` |
| The graphics context is lost (GPU reset, driver update) | "Graphics unavailable" until the context is back, then the last frame is drawn again; it stays if the restored context cannot draw | `drawing-state.ts` |
| Native drawing stops (macOS 14+, AD-30): a removed GPU, revoked access, command buffers failing for half a second, refused graphics memory | "Graphics unavailable": close and reopen the editor; the last picture stays under the message, and the page's readouts stay live from frames it fetches again | `TraceLayerMac.mm`, `TraceLayerCore`, `EditorCore`, `drawing-state.ts` |
| The graphics device is removed or reset on Windows (a driver update, a reset; AD-30) | The layer makes its device again and goes on; nothing is said. Only if it cannot be made again for five seconds, graphics memory is refused, or the layer's window and composition cannot be made at all: "Graphics unavailable", as on macOS | `TraceLayerWin.cpp`, `TraceLayerCore`, `EditorCore` |
| An engine error and a graphics failure together | The engine error, which says what to do; the graphics message never replaces it | `drawing-state.ts` |
| The page's process ends (macOS memory pressure, a crash) | The page loads afresh, says `hello` and gets the session's state again; after 3 failures within a minute it is not reloaded and the editor says to reopen it, a notice that stays, the web view hidden under it, when the host hides and shows the editor's window | `WebViewMac.mm`, `WebViewWin.cpp`, `PageRules` |
| The page cannot load: missing from a broken build, or on Windows a WebView2 Runtime older than 110, which cannot register the editor's scheme | "The editor could not load its page", in the page's place, instead of the web view's own error page or an empty window; not for a navigation the guard refuses, nor once the page is up | `WebViewMac.mm`, `WebViewWin.cpp`, `PageRules` |
| The page stops answering (a long script, a busy machine, the host's thread held up; WebView2 reports it on Windows, macOS has no such signal) | Nothing: the page is left to recover, keeping its state; it is not reloaded and counts toward no limit. A page that stays hung stays so until the editor is reopened | `WebViewWin.cpp` |
| WebView2's browser process exits (Windows) | A native message to close and reopen the editor; every view sharing that process is affected | `WebViewWin.cpp` |
| No WebView2 Runtime, or WebView2 fails to start (Windows) | A native message saying what is needed | `WebViewWin.cpp` |
| The host's stream fails while loading state | Every setting at its default (8.4) | `Processor::setState` |

### 8.10 Naming conventions

| Element | C++ (follows the VST3 SDK) | TypeScript |
| --- | --- | --- |
| Types, classes | `PascalCase` | `PascalCase` |
| Functions, variables, members | `camelCase`, no member prefix | `camelCase`; a leading `_` marks an unused parameter |
| Constants, enumerators | `kPascalCase` | `camelCase`; enum-like `as const` objects are `PascalCase` |
| Namespaces | lowercase, rooted at `orizon` (`engine`, `editor`, `vst3`, `au`, `protocol`) | n/a |
| Files | `PascalCase.h`/`.cpp`/`.mm`, named after the main type | `kebab-case.ts` |

The protocol generator maps schema names to the C++ convention. clang-tidy and ESLint enforce
identifiers, and ESLint TypeScript file names; C++ file names are kept by review.

## 9. Architecture decisions

This table is the project's only decision log. A decision is edited in place while it stands;
when it is replaced, its status says by which decision, and git history keeps earlier versions.

| ID | Status | Decision | Rationale |
| --- | --- | --- | --- |
| AD-1 | Accepted; amended by AD-25 | Build directly on each format's SDK (the VST3 SDK; AudioUnitSDK for the Audio Unit), with no plugin framework. | With two formats sharing a format-agnostic engine and editor core, a framework's cross-format layer adds little: each format's glue is thin. Using the SDKs directly runs no third-party code per block and avoids a large dependency. Cost: editor and webview embedding, and each format's view, are written in-house. |
| AD-2 | Accepted | Trigger, reduction, readouts and Compare analysis run in C++ on a worker per open editor; the UI only draws. | Deterministic and unit-testable in C++. Small frames over the bridge instead of raw samples, and no analysis on the DAW's UI thread or in the webview. No editor, no worker: a closed editor costs only the capture. |
| AD-3 | Accepted; its frame transport superseded by AD-21 | Engine and UI exchange control messages as JSON over the webview's native message channel (page to native through `webkit.messageHandlers` or `chrome.webview.postMessage`; native to page through `evaluateJavaScript` or `PostWebMessageAsString`). Display frames travel separately, as binary (AD-21). Each side reaches both through one transport interface. | No sockets and no local attack surface. The interface lets the transport change, as it did for frames when profiling demanded it. |
| AD-4 | Accepted | Own thin webview wrapper per platform, and a stub on Linux for the checks. | Full control over plugin-specific issues: class-name collisions between plugins in one process, keyboard handoff to the host, the WebView2 user-data folder, teardown order, crash recovery. |
| AD-5 | Accepted; amended by AD-30 | Traces drawn by a hand-written WebGL2 renderer; text and controls are DOM. On macOS 14+ and on Windows the editor draws the traces natively, with Metal and Direct3D 11 (AD-30). | Smooth at high resolutions and refresh rates, and leaves room for persistence and XY without a rewrite. |
| AD-6 | Accepted | No host-automatable parameters; all settings are plugin state. | A scope's settings are view settings, not sound-shaping, and a parameter list is a permanent compatibility contract. |
| AD-7 | Accepted | No UI framework. | Few controls, and the per-frame path must bypass any reactive framework anyway. Zero runtime dependencies. |
| AD-8 | Accepted | GoogleTest for C++; Vite and Vitest for the UI, with Playwright for the real page in WebKit and Chromium. | Widely adopted. Vitest shares Vite's configuration, and the Vite dev server with the mock back end gives fast UI iteration outside a DAW. WebKit is what macOS hosts the page in. |
| AD-9 | Accepted | JSON via nlohmann/json for control messages and saved state, never on the audio thread. | Readable, easy to version and migrate. Robust parsing of untrusted state is a problem worth delegating. |
| AD-10 | Accepted | Separate VST3 processor and controller. At connect time the processor sends the controller a random 64-bit token, which the controller looks up in a module-wide registry to get shared ownership of the processor's engine. If no engine is found, the editor shows an "unavailable" state. | Follows the SDK's recommended structure, which the validator and hosts expect, while letting the editor read the capture ring without copying frames through the host's message system. Passing a token rather than a pointer means the controller never holds a raw address, and holds the engine by shared ownership while it uses it. |
| AD-11 | Accepted | The built UI, fonts included, is embedded in the binary at build time and served through a custom URL scheme on both platforms. | Self-contained binary with one stable origin; nothing on disk can go missing or be altered; the same fonts on every system. |
| AD-12 | Accepted | Frame flow is credit-based with one frame in flight. The credit is the page's open request for a frame; the worker hands over a frame only while one is open, and the page asks again after drawing. The page draws an engine frame on every n-th tick of its requestAnimationFrame clock, n the smallest whole number keeping the tick rate divided by n at or below 95 Hz (n changes only once the measured rate is 2% past a line, so a display measured near one does not flip it), counted in ticks, so each frame stays on screen for the same number of ticks: every tick up to 90 Hz, at most 90 frames a second on common displays (50 at 100 Hz, 72 at 144 Hz). Where the editor draws the traces itself (macOS 14+ and Windows) the credit is the native layer's request, by the same rule counted in display refreshes, and the page's request only takes copies, as often as it needs them (AD-30). | Production follows the display's refresh rate, no backlog can build up, and it stops by itself while the page is hidden. A fixed 60 frames a second does not divide 75, 100 or 144 Hz: frames stayed for 2, 1, 2 ticks while the playhead moved by the time between them, a constant judder (#308). Holding each frame for a whole number of refreshes is what games and platforms do (Unity's vSyncCount, DXGI's SyncInterval, CADisplayLink's rate as a factor of the display's). The page measures its own tick rate, which WebKit may divide below the display's. |
| AD-13 | Accepted | The audio thread publishes the host's latest musical position (position, tempo, time signature, playing, whether the instance has played with a position, at a capture index) through a seqlock, and records each position that does not continue the last one recorded (a transport jump, a tempo change beyond the sweep-length tolerance, a metre change, the first block, the block that first plays with a position) in a ring of the newest 256, each behind a seqlock of its own. Readers map sample indices to quarter notes and back by extrapolating from the record in effect at each index, or from the latest position; while stopped the clock free-runs at the last tempo. | Tempo sync needs to map sample indices to beats off the audio thread. A sweep is placed a delay behind the newest audio (AD-29), so the audio it places was often played under an earlier position than the latest: keeping the changes where they happen places each block by its own, with no state for every reader to keep. One comparison per block and a write only on a change, no locks, no waiting. |
| AD-14 | Accepted | Instances find each other through a process-wide registry in the engine module, holding weak references to the engines in a flat list of every instance, ordered by host track position, then creation; each instance keeps, with its Engine, which of the others its Multi shows. Each engine carries its track name, colour and position. Readers get shared ownership for as long as they read, and the editor's worker reads other instances' capture rings directly. | Needs no routing in the host and no audio-thread work: capture rings already allow lock-free writing alongside readers, and shared ownership keeps a ring alive while another editor reads it; weak references let an instance vanish even if it was never removed. It works wherever instances share a process, which is every major host's default (R-1). Instances of different Sineless versions, or of different formats (VST3 and Audio Unit), keep separate registries, so they never read each other's data. |
| AD-15 | Accepted | Lanes align on the musical clock (AD-13) that every instance receives from the host. In Beats each lane's sweep follows its own instance's clock. In Trigger and Free the own track's window start is mapped to quarter notes on its clock, then to each other track's sample index on that track's clock. | All instances see the same host position while their capture indices start at different moments. The clocks already exist, so the audio thread does no new work. While stopped, every clock free-runs at the same tempo from the same position, so lanes stay aligned; a host that reports no position would leave tracks offset by when they started. |
| AD-16 | Accepted | The engine renders Compare frames through the multi-track lane path: the tracks shown, then their sum, and computes the analysis on raw samples, each track against this one. The summing gains travel in the frame header and each track's match after the lane data. The UI names tracks by the lane id that each `lanes` entry carries. Which tracks are shown lives on the Engine (AD-14). | Summing and correlating min/max columns in the UI would be wrong; only the engine has the samples. Results in the frame stay in step with the lanes they describe, at no extra message traffic. Correlation and offset are pairwise, so each track is measured against one reference: this track. On the Engine, the choice outlives the editor but not the project (8.4). |
| AD-17 | Accepted | Display cost follows change, not size. Lanes and views keep their screen columns between frames: a sweep reduces again only the columns its newest samples landed in (SweepImage reports changed ranges), a free-running window only the columns that scrolled in (columns on a grid fixed to absolute indices, exact for any span and width), and a Compare sum lane only where compared tracks changed. Readouts and summing gains are measured at most every 0.1 s of audio (always while frozen), from per-block statistics; Compare matches at most every 0.5 s per track, one track per frame, one every 0.1 s at most. The engine is optimised in Debug builds too. Where the editor draws the traces itself, the display follows the same rule: on macOS the renderer keeps the traces it drew and draws again only the pixels whose traces differ from the frame it last drew (AD-30). Measured with `editor/bench/PerfBench.mm` (`scripts/bench.sh`). | The analysis thread spent 70% of a core re-reducing whole lanes every frame, and Debug builds dropped to 5–16 frames/s. After: costs nearly flat in tracks, span and window width (doubling the width adds about 1 point). |
| AD-18 | Accepted | Numbers the engine and UI share are defined once in `protocol/src/limits.ts`, with what each measures and why it has its value, and generated into the C++ header; help text reads them from there. "No value" is NaN end to end. | Two copies of a threshold drift apart, and a display that shows 0 for "not measured" misleads. One definition makes engine, UI and help agree by construction. |
| AD-19 | Accepted | Long sweeps keep raw sample images per lane, with no lower-resolution tier: a sweep may be longer than the capture and fills in as it plays, up to 2^23 samples per lane. The worst case accepted is 15 lanes of 16 bars at 60 BPM and 96 kHz, about 580 MB, checked in Live. | One representation keeps zoom exact at every span and the code simple. The cap bounds memory; the worst case was measured acceptable in a host, and the performance check keeps it so. |
| AD-20 | Accepted | Values are persisted in three tiers (8.4): saved with the project, kept while the plugin is loaded, reset when the editor closes. | Zoom, freeze, cursors and the tracks Multi shows are viewing choices, not settings of the track; saving them would make the project change when it is only looked at. The tracks shown are kept while the plugin is loaded so that closing and opening the editor does not undo them. One viewing choice is saved all the same: the editor's size the user chose, since each instance's window is laid out for its track and a reopened project should show it as it was; only the user's own resizes change it, so looking at a project never does. |
| AD-21 | Accepted | Frames travel as the binary body of the response to the page's fetch of `orizon://ui/frame`, which is also the credit (AD-12). Replaces AD-3's frames as base64 text over the message channel. Where the editor draws the traces itself (macOS 14+ and Windows) frames reach the native renderer directly, and the fetch carries copies of the frames drawn (AD-30). | Text encoding and decoding on both sides cost a fixed share of every frame in WebKit. A fetch carries bytes as they are, and the open request is a natural credit. |
| AD-22 | Accepted | The page builds trace geometry on the GPU: instanced quads read from the frame's bytes as received (uploaded as a vertex buffer), one instance per column or raw point drawing its piece of the trace as quads for the band to the next point, the two lines joining their maxes and their mins and, beside a missing point, its own vertical line, each writing the coverage worked out from the pixel's distance to that part into the trace's channel of its group's offscreen target (four traces a target, each writing only its own channel), keeping the larger where pieces overlap (a filled trace's band reaches to the zero line, clamped to it at each pixel, its distance outside giving the soft edge), and limited to the block's lane widened by what a value on its edge draws past it (each pixel's share inside, so the cut is as soft as an edge); one pass then layers the traces over the screen, later over earlier, except that a highlighted overlaid trace (FR-16.4) goes last, in front and opaque, with the others of its lane in their colours moved toward the screen's (`highlightOthersAlpha`): an order and colours per slot, the shaders unchanged. Edges are anti-aliased without relying on multisampling, and a translucent trace (every overlaid one sharing its lane: its colour's alpha times `overlaidTraceAlpha`) blends once, as a group with an opacity is composited (SVG 2 §3.6.1); no per-frame JavaScript geometry. The sweep playhead is drawn in WebGL, not as page elements, on whole device pixels. While the diagnostic switch is on (§8.3), every picture ends with the frame barcode, drawn the same way. On macOS 14+ and on Windows the same passes run natively, in Metal and in Direct3D 11 (AD-30), where the playhead and Compare's shading edges are drawn at their exact positions with coverage. In both the coverage and the layering are clipped to the pixel columns that changed, the layering draws into a layer of the traces' own, not dimmed, and a last pass puts that layer over the grid and the shading and dims it there (AD-30): the same value, since a pixel's traces all dim alike. | Per-frame JavaScript geometry and DOM changes added fixed WebKit cost on every frame. The remaining cost is WebKit's per-frame display pipeline (QS-3). Boxes per column and quads per segment, smoothed by multisampling, drew steep flanks as stairs and blended a translucent trace twice where quads overlapped (#269). Shading each pixel from a loop over its neighbouring points drew the same picture but made drawing without a GPU 3 to 5 times slower than before, too slow for the app tests on GPU-less CI runners. One quad per piece, shading its whole box with all its distances, every trace writing all four targets and a composite indexed at run time cost about twice the GPU time for the same picture. |
| AD-23 | Superseded by AD-26 | The editor's layout is stable: nothing is cropped, hidden or moved as the window is resized. The minimum width (`minimumEditorWidth`) fits the widest content in every state, and content of unbounded width (the status chips) wraps in a place with room for it, the screen's top-right corner. No responsive breakpoints, compact labels or hidden elements. | A control that disappears, shortens or moves at some sizes is hard to find again and makes the window feel unreliable; and a plugin window is resized often. Rejected: a shrinking chip area, hiding the wordmark below a width, single-letter compact controls. Cost: a wider minimum window (900 px), checked in every state by the editor tests. |
| AD-24 | Accepted | Windows ships x64 only; no native ARM64 build is built, tested or released for now. Windows on Arm runs the x64 build in an x64 host or in REAPER's ARM64EC build. The ARM64 presets stay, and `scripts/package.ps1` says how to bring the build back. | No native ARM64 Windows host is expected among users soon, and its CI job was among the slowest, waiting for an ARM runner. Shipping only what CI tests means dropping the binary with the job. Revisit when a user needs a native ARM64 host (R-5). |
| AD-25 | Accepted | On macOS, also an Audio Unit v2, native on Apple's AudioUnitSDK, in its own module (`formats/au`) beside the VST3 glue (`formats/vst3`), sharing the engine and `editor_core`. Codes `aufx`/`Snls`/`Oriz` (placeholders in a build without the brand, AD-27). Its view is a Cocoa view factory named per build; it exports only its factory and leaves out `sandboxSafe`, so sandboxed hosts load it out of process. | Logic Pro and GarageBand load Audio Units only. AUv2 with the host's context name keeps track names, and a spike showed Logic and GarageBand keep a project's instances in one process (out of process, in AUHostingService) and Live in its own, so Multi works, Compare included. Rejected: Steinberg's VST3-to-AU wrapper (no track names, Xcode generator only), clap-wrapper (needs a CLAP port first, no track names), AUv3 (an app extension in a sandboxed process where instances do not reliably share a process, which Multi needs, and a Developer ID for distribution). |
| AD-26 | Accepted | The editor's layout (1.5, `docs/ui/`): a toolbar holding every control that applies in the current mode, always; controls that don't apply are hidden; popovers carry the details and the choices (Mode, Views, Time base, Layout, Trigger); a status bar with the Grid field, the Meter's button and the cursor buttons, the state chips in a fixed width, folding into "+n", Help and About. Nothing folds away or hides as the window narrows: the minimum width (`minimumEditorWidth`, 1040 px since the Grid field grew to "Ticks", #384) fits the widest toolbar, wordmark included, and the status bar. Controls also keep their place and width when a mode changes or the display freezes: each field and Freeze's label is as wide as its longest value, and one Views field serves both modes, its popover's rows following the mode and its button as wide as the wider summary (#412; since #425 the field shows one value, how many channels or tracks are shown of those there are). A4 sits in the Grid popover (#425; #412 had moved it from the status bar into the Views popover: a setting most leave at 440 Hz held a permanent place). Replaces AD-23. | The redesign gives the signal most of the window (the screen gets about 85% at the default size, against about 70% with the old strip) and shows what applies instead of dimming what doesn't, which the audit found cluttered and ambiguous. AD-23's stability is kept where it matters: no control moves, shortens or folds as the window is resized, and the status bar never moves when values or states change. Rejected: folding controls into a ⋯ menu (controls move between places), a side panel of settings (a third less screen, and a tall window). Cost: a minimum window of 1040 px, checked in every state by the editor tests. |
| AD-27 | Accepted | The product's name, logo and plugin IDs come from one switch, `SINELESS_BRANDING` (cmake/Branding.cmake, on by default). The logo lives in `ui/src/brand/` under terms of its own (LICENSES/LicenseRef-Orizon-Brand.txt), shipped beside it; with the switch off, the page takes `ui/src/unbranded/`, and the plugin a neutral name, placeholder VST3 IDs and Audio Unit codes, no logo or its terms, and no vendor's site to open (FR-13.1). | The code is GPL, and forks are welcome, but the names and the logo identify official releases (TRADEMARKS.md, GPLv3 section 7(c) and (e)); a fork must be able to build without them in one step, and must not collide with Sineless in a host's plugin list or saved projects. Keeping the logo in files of its own, never inlined in GPL source, keeps the split clear in REUSE.toml and the build. The switch also names the VST3 and Audio Unit bundles and the Audio Unit's view class. Not covered: internal identifiers (CMake target names, Windows window classes, the WebView2 data folder, thread names), which a fork renames with the project. |
| AD-28 | Accepted | While a value is dragged with the mouse (1.5), the macOS editor holds the pointer natively: on the press the page asks for the hold, and the editor hides the pointer and dissociates it from the mouse (`CGDisplayHideCursor`, `CGAssociateMouseAndMouseCursorPosition`), reads the motion from the drag events' deltas, reports the travel since the press to the page, and on release moves the pointer back to the press point before reassociating it. The shared state machine is `editor/src/PointerHold.cpp`. In Apple's hosts (Logic Pro Creator Studio, tested; Logic Pro and GarageBand, by the same bundle-identifier gate, not yet tested) the Audio Unit's view also turns the window server's undocumented `SetsCursorInBackground` connection property on for each hold and off once the pointer shows again (`CGSSetConnectionProperty`, looked up at run time and skipped where missing). Not where a host loads the Audio Unit in an XPC service, which cannot dissociate the pointer (AD-25's statement that Logic does was measured on an earlier Logic and is re-checked in its own issue). On Windows, WebView2 gives the editor's process no mouse events and nothing dissociates the pointer from the mouse, so the editor hides the pointer with `ShowCursor` from the host's UI thread, reads its position on a timer asked every 10 ms, moves it back to where it is kept and reports the travel in the page's pixels (the position read and set as a per-monitor-aware thread, so in the screen's own pixels whatever awareness the host calls in); the press point is where the pointer is when the page's request arrives. | It is WebKit's own pointer lock, which the page cannot use: WKWebView grants Pointer Lock only through a private delegate, and WebView2 shows a banner that cannot be hidden. Travel is measured from the press on both sides, so the page switches from its own travel to the editor's without losing or repeating a step, and drags as before wherever the editor does not answer (on Windows the editor counts from where the pointer is when the request arrives, so the page can step back once by what the pointer moved in between; iPlug2 holds the pointer the same way there, by `ShowCursor` and moving it back). Holding from the press, as Live's own devices do, hides the pointer before it can move; a click or the double-click to type hides it briefly, and a pointer still within a point of the press is shown there without a warp, so nothing delays the double-click's second press. Logic Pro Creator Studio 12.4 runs the Audio Unit in its own process, where the public calls report success without hiding the pointer, and nothing public hid it (a blank cursor, `[NSCursor hide]`, CSS `cursor: none`); since the failure cannot be detected, the property is chosen by host, and it is on only while a hold hides the pointer. |
| AD-29 | Accepted | A free-running window's right edge, and a live sweep's playhead, are paced, not the newest sample. The audio thread stamps each block with its capture index and the time it arrived (a nonblocking read of the platform's monotonic clock, published through a seqlock), and whether the host processes in real time (VST3 `kRealtime`; the Audio Unit's `OfflineRender` unset). The analysis worker filters the arrival times with a delay-locked loop (Adriaensen 2005, JACK2's frame timer: B = 1/8 Hz, b = √2·ω, c = ω²) into the index due at any time; it sees the newest stamp at every step, also while frozen, so blocks never fold into one late update; and draws the edge a delay behind it: it starts at the largest lead seen while the loop locked, rises by at most 10% of the motion when a later block needs more, and falls by half of itself a second down to, never below, the largest lead of the blocks in the last 0.5 to 1 s (or what another track's later blocks need, held alike), all capped at `pacingDelayCapSeconds`, so one late block is forgotten within seconds; never past the newest sample or backwards. Unpaced (the newest sample) before the loop locks (16 updates), after a stall, offline, when blocks come further apart than the cap, and for a window or sweep shorter than `pacedSpanMinimumSeconds`. A freeze holds twice the cap beyond the longest span. Triggered frames stay keyed on new audio. In Beats, the sweep is filled and its playhead placed up to the paced edge, each lane's at the same musical position (AD-15): a lane whose blocks come later raises the delay while they do, and one whose blocks stopped (as long as a stall takes) is left at its newest audio. Lanes follow their own newest audio while this track's blocks have stopped (its playhead stands still), and until both instances have played with a host position (a position reported while stopped, which an instance takes on its first block, is not shared). Audio is placed by the position it was played at, from the positions the audio thread records where they change (AD-13), so a sweep that was frozen, in Trigger or Free or in the other display mode meanwhile places it the same way. A sweep redrawn whole (its length changed: the beat span, live or frozen, or a tempo or metre change live) starts over: it places the audio held by the position at its newest audio alone. Where the editor draws the traces itself (macOS 14+ and Windows) frames and sweeps read the edge at the display clock's time (AD-30). | Hosts deliver blocks (512 samples every 10.7 ms at 48 kHz) and frames come every 11 to 20 ms, so an edge at the newest sample moved by one block on some frames and two on others: a visible stutter at long spans. None of the open-source scopes checked paces its edge (JUCE `AudioVisualiserComponent`, x42 sisco, Surge XT); they hide the steps with coarse zoom, which Sineless's sample-level detail does not. Host time fields are not used: Live does not set VST3 `systemTime`, and an Audio Unit's host time is up to the host. Cost: the display trails the audio by about a block; on macOS 14+ and on Windows by the two refreshes from the layer's callback to the screen (on Windows one, on a second display behind a faster primary) and a few milliseconds more (about 37 ms at 60 Hz; on macOS a refresh more for about two seconds after a late picture, longer in a view that keeps losing the shorter delay, AD-30). |
| AD-30 | Accepted | On macOS 14+ the editor draws the moving picture itself: a Metal layer below the transparent page, at the page's screen rectangle (worked out from the window's size and the insets in `limits.ts`, inside the border's curve), presented from the view's display link (`CADisplayLink`) on a thread of its own: each picture into a drawable taken for it and presented at once. It draws each frame with the page's renderer ported to Metal (AD-22's coverage, targets and composite), the grid under the traces, Compare's shading, the previous cycle's dimming of the traces and the shading (their colour moved toward the screen's in their own shaders, from the playhead's left edge, so the grid is not dimmed) and the playhead, whose moving edges sit at their exact positions with coverage; the playhead's edges fade over 1.5 device pixels and blend in linear light, so it gives off the same light wherever it sits. While the diagnostic switch is on (§8.3) every picture also carries the frame barcode, as the page draws it, stamped with the link's target time. Between frames the Metal renderer keeps the traces, in a layer of their own (the difference's filled parts and the traces as layered and coloured, premultiplied, 8 bits a channel, not dimmed): it compares each frame's values, as bit patterns, with those of the frame it last drew (`PictureChange`) and draws again only the pixel columns a changed point's pieces reach, its own and its two neighbours', out to the line's margin, cleared first; coverage is scratch, drawn for those columns alone. The grid, the shading, the dimming, the playhead and the barcode are drawn every frame in the pass that fills the screen, the layer between the shading and the playhead: none of them can be kept (the playhead moves, and the shading hangs on the loudest point of the whole frame). Every trace is drawn afresh when the size, the pixel ratio, the trace view, a view's channel, the number of values or any header value the renderers read but the playhead's position differs, when a picture's commands failed (the pictures already under way when the failure is known may have drawn their parts over what it left: stale columns for a refresh or two after a GPU error), and when the layer is made anew; a frame like the one before draws no trace again. So a sweep costs a strip a frame: in Beats over four bars on an M1 at 2764 columns, 1.7 ms of GPU time a picture against 8.7 with fifteen tracks and Compare on, 0.9 against 8.3 with seven tracks, the layer's thread unchanged (2026-12-09). In Free a frame's columns sit on a grid fixed to absolute sample positions and the frame carries its first column's index on that grid (`gridColumn`, FR-4): from one frame to the next the renderer moves the kept traces left by the difference, a whole number of columns and of pixels (copied into a second layer, the two used in turn, since a texture cannot be copied onto itself), compares the values where they now lie, and draws again the new columns at the right and the few pixels of the left edge, whose first column has lost the neighbour it was joined to. A frame off the grid, further back along it, a whole width on or more, or whose range is not the trace view's window (for a refresh while a zoom settles) is drawn afresh. A rolled picture equals one drawn from scratch to within a level in 255 at some edge pixels at most, the shaders placing a column in 32-bit floats; the difference does not add up, a kept pixel being drawn once and copied exactly after. A view whose every frame is a new capture (Trigger while it triggers, a free-running view of raw samples) saves nothing and pays the layer's pass, 0.3 to 0.6 ms a picture (4 to 10 %), accepted for one way of drawing; a view that holds or waits draws nothing, as before. The layer rounds the traces' colour to its 8 bits before it meets the grid, so a partly see-through pixel can be a level off the page's value, within what the parity test allows. It costs one more texture of the picture's size, and a second once a view has rolled. The Direct3D renderer keeps the traces the same way, with what Direct3D asks for: a part of a target is cleared by drawing nothing over it under a scissor (Direct3D clears whole views only), a part's first point goes to the shaders in their uniforms (a draw's instances count from zero there), a roll copies between the two layers with `CopySubresourceRegion`, and a device made again makes a new renderer, which has kept nothing. On a laptop's integrated GPU (Intel, a Core 5 120U) a picture of 1820 by 1113 pixels with eleven traces, drawn back to back, takes 18.6 ms drawn whole, more than a 60 Hz refresh, and 1.1 to 1.5 ms for a sweep's new columns, 2.2 for a roll and 0.6 for a frame like the one before; the layer's pass costs 0.25 ms where every column is new (2026-12-09, the renderer alone, not in a host). The page keeps the controls, labels, cursors and readouts, sends what only it knows (`traceView`: the view window, layout, trace shape, scale, Waiting's dim, the trace highlighted, colours, line width, the grid chosen) and is handed a copy of the newest frame drawn as it needs one, not one for every frame: when the frame differs from the last it was given in anything but the three header fields that move with every frame (the playhead's position, the trigger's sub-sample start and a free-running frame's column on its grid; `everyFrame` in the protocol's field table), which covers every change its labels, markers and controls follow and the readouts' values in the header; every frozen frame; and otherwise once a readout interval (`readoutIntervalSeconds`), so the last frame before a pause still reaches it. It draws none of them, and its readouts refresh on that interval anyway; a copy per frame cost 7 to 8% of a core for nothing (2026-12-04). Limits accepted with it: under a moving pointer on a live trace, hover and cursor snapping read a copy up to a readout interval old, as they always did under a resting one; Waiting begins up to a readout interval later after the last trigger; and a stall of the host's main thread shows Waiting after about 130 ms where a copy per frame took about 230 ms. Frames and sweeps are placed by one display clock: each callback's target time (the next refresh's) less a fixed lead (the largest of the first 30 callbacks' leads), a frame asked for each shown refresh (AD-12's rule, in display periods; none at a callback where the layer comes back to the shorter delay), on a timer just before the callback that draws it (a callback period less a margin after the callback was due) and placed for that moment, not a refresh earlier (the margin: 4 ms, or for a view whose frames take longer the slowest of the last 60 frames' times from when the request was due to ready, the timer's lateness included, plus 3 ms, at most a callback period; it moves toward that by at most 0.25 ms a callback, since the frames' placement moves with it, QS-14); the monotonic time while paused, before the lead is known, after four callback periods with no callback and once native drawing has stopped. A removed GPU, revoked access, command buffers failing for half a second or refused graphics memory stop native drawing for the session: the page says so and its own fetch makes the frames again. On Windows the editor does the same with Direct3D 11: the picture is a swap chain shown through a DirectComposition tree on a child window of the editor's container, below the page (whose web view has a transparent background), drawn by the same renderer ported to Direct3D and presented from a thread of the layer's own, one picture in flight; no step passes through the host's main thread or through WebView2. Windows gives a wake at each vertical blank of the window's display and no time for it, stamped a varying while after the blank, and the compositor's own times follow the primary display, or the fastest one, whichever display the window is on: so the wakes are fitted to a grid (`WakeGrid`: a period and a point, pulled at each wake a sixteenth of the way toward the median of the last half second's wakes), and the display clock is called with the grid's times for the wake's own vertical blank and the next, and with the engine's time of that same blank, not of the moment the layer's thread ran (given that moment, every frame carried its wake's lateness: 0.3 ms for one frame in twenty on a laptop, against under a thousandth with the blank's time). No landing is read there: a picture is on screen two refreshes after its wake (one on a second display behind a faster primary) and none was seen to stay later, so no refresh draws nothing on purpose. A picture waits up to 2 ms for the swap chain's one slot (it comes free 0.2 ms after the wake at the median); when none comes the next refresh draws the newest frame, so one picture stays for two refreshes and the next moves two refreshes' worth, as after a refused drawable on macOS. A removed or reset graphics device is made again and the layer goes on (after a forced reset the pictures stood for 6.6 s, as the whole display does, and went on); only a device that cannot be made again for five seconds, refused graphics memory, or a window or composition that cannot be made at all stop native drawing as on macOS. The showcase keeps the page's WebGL. | WebKit commits each frame's layer changes through the host's main thread: in Live a busy main thread held commits back and frames repeated on screen, whatever the page did. A layer presented from its own thread never waits for the host. Drawing only what moves keeps the page's controls, text and their tests; a whole native UI would rewrite them. Placing frames by the display's own target times moves the traces by exact refreshes. A hard one-pixel playhead flashed as it crossed pixels on a 1x display (one bright pixel, then two dim ones), and one snapped to whole pixels moved unevenly (steps of 4 and 5 pixels); the soft edge looked steady on both kinds of display (checked in Live). Cost: two renderers to keep in step (a parity test compares their pictures, scene by scene), a latency of the time from the callback to the screen and the margin, 4 ms or, for a few seconds after a slow frame and while a view is heavy, what its slowest recent frames took plus 3 ms. A picture is shown two refreshes after the callback that drew it (33.3 ms at 60 Hz, measured in Live and in the benchmark), or three from a picture whose GPU work missed the window server's deadline (about 11 ms after the callback on an M1) until a callback draws nothing: pictures are shown in order, one a refresh, and the layer's three drawables let the late one wait, so the later state holds steadily, absorbs further late pictures, and repeats stay at the callbacks that drew nothing. Left alone it lasted up to 72 s in a light view in Live (a fifth of its time), so the layer comes back (#451): it reads where each picture landed from Metal's presented time (whole refreshes after its callback's target), and once pictures have landed later than the shortest (one refresh after the target) for a wait, one callback draws nothing and asks for no frame; the picture waiting fills that refresh, so none repeats, and the next callback draws the frame kept. The display clock is held back by that refresh at the same callback and closes it at 0.25 ms a callback (about a second at 60 Hz), so the traces keep their pace instead of stepping two frames' worth at once (Android's Choreographer offsets its frame time the same way after its "buffer stuffing"; a screen recording shows no double step, and shows it without the held refresh). The wait is 2 s, doubles each time the shorter delay is lost within a minute of a return reaching it, up to 60 s, and halves for each minute it holds (counted in callbacks that draw); a return after which pictures land no sooner doubles it the same way (under a burst of load a picture late straight after the return lands there too: in Live four of twelve returns, and going to the longest wait at once then left a window without a return for minutes). A loss after the delay came back by itself, at a callback that drew nothing, leaves the wait: a busy machine flips the delay that way with no return involved (in Live, four times in 80 s while other programs opened), and a longer wait would save none of those repeats, only keep the traces later once the machine is free. A view at the window server's deadline, one that cannot make the shorter delay, or a display whose shortest is a refresh more than the one measured (an M1 at 60 Hz, built-in and external), thus costs four repeated pictures more in its first minute (returns 2, 6, 14 and 30 s in) and about one a minute after. GPU times do not tell which views hold the shorter delay (views ending 9 to 10 ms after the callback held it for whole runs in the benchmark and lost it every few seconds in Live), so the layer goes by what happens. Two drawables, or never drawing while a picture waits, would come back at once after every late picture, each time with a repeat and a double step. Above 95 Hz (n of 2 or more) every other callback draws nothing and the later state cannot hold. A `CAMetalDisplayLink` showed each picture three refreshes after its callback in a host's window (49.95 ms with `preferredFrameLatency` 1, the least it allows) and four after a late one, which is why the layer presents from the view's plain link, against Apple's advice to pace with the Metal one: the pacing here is the display clock's own (#396), a private WebKit switch for the transparent page (`drawsBackground`), and a layer that trails a live resize by a refresh or two, as the page's own relayout does. On Windows the page's pictures went through WebView2's compositor, which in Live showed no new picture on about one refresh in ten (9.3 to 10.7 % in a light view, 19 % with eleven tracks and Compare on); the native layer leaves 1.4 to 3.3 % and 9 %, most of them refreshes the system's own compositor skipped, and none never shown (a laptop with integrated graphics, 60 Hz at 125 %, 30 s runs, 2026-12-08, #316). Cost there: a third renderer to keep in step (the same parity test, within two levels a channel on a hardware device), the layer's box following the browser's own pixel rules at display scales that are no whole number (8.7), and, on Intel's driver, one event handle kept for each pair of shaders that has drawn after they are released (about five for each opening of the editor; nothing a user sees). |
| AD-31 | Accepted | The time base chooses how the window is placed: Beats sweeps, Free runs free, Trigger is placed by the trigger. Free and Trigger keep a span each (100 ms to 4 s, and 0.5 ms to 1 s), and the trigger's controls and Re-arm show in Trigger only. It replaces Seconds, which ran free above 1 s or in a Free trigger mode, and was triggered otherwise. | With two settings deciding together, the controls showed a trigger that did not apply: a trigger mode named above 1 s, live trigger settings, a Re-arm that did nothing; and the Free trigger mode at a short span showed a different slice of the waveform each refresh. Hardware scopes agree that a rolling display has no trigger and only slow time bases (Keysight, Agilent, Rigol, Tenma manuals); some switch to it by the time base (Rigol's Roll Auto, Tenma), others by an explicit choice (Keysight, Rigol's Roll On/Off). Sineless takes the explicit choice, so the control shown is the one that applies. |
| AD-32 | Accepted | In every raw frame, from one sample a column, the engine sends the band-limited wave between the samples, not the samples alone: a Kaiser-windowed sinc (β 8.6) over 16 samples each side of each point, about a point per column, at least 4 (`minPointsPerSample`) and at most 16 a sample, read with the neighbours beyond the view, and past the span's ends too: in Trigger and Free from the audio around it (the capture, or the hold when frozen), in Beats round the sweep's wrap, where its last position is followed by the next pass's first; where no audio is held there (before the oldest held, past the newest, as at the end of an untriggered short span live), a join lies among them (a sweep's playhead joining two passes, a transport jump, the edges of a frozen shorter span rebuilt from the held audio beside the image's own samples), or a sample is not finite, it is drawn straight between the samples. The trigger shows an edge once the 16 samples past its span have arrived (FR-3), so a triggered trace has them. The renderers draw the points as they draw raw samples and mark every `pointsPerSample`th, a sample, with a dot. Readouts that read points (the hover, level snapping) read the same curve, so on clipped audio they can read above the Meter's Peak, and differ slightly from its True peak, which reads BS.1770's interpolator (FR-7). | Lines between samples show corners the audio cannot hold and crests a sample short: a 5 kHz tone at 44.1 kHz drew uneven triangles. A converter, a true-peak meter (ITU-R BS.1770 Annex 2) and an oscilloscope's sin(x)/x mode all reconstruct the band-limited wave; an audio editor that interpolates does it the same way, oversampling with a windowed sinc. In the engine, it is written once for the page, Metal and Windows, and its neighbours come from where the samples are. Lines between samples just past the crossing from min/max columns read a crest up to 2.4 dB lower than the columns beside them (10 kHz at 44.1 kHz), hence the floor of 4 points; at 4 the lines between points still read up to 0.14 dB low there (0.44 dB at 0.4 of the rate). Cost: 4 to 16 times the points of a raw frame (a few thousand a trace) and 32 multiply-adds each, only in raw frames. Tones above about 0.4 of the rate sag (8% at 0.45), the filter's length traded for its cost. Min/max columns take their extremes from the wave too: around each column's highest and lowest sample, a shorter filter of the same kind (12 taps a point, Kaiser β 6) at 4 points a sample over the gaps from two samples before to one after, and the vertex of the parabola at each local extreme of those points (quadratic peak interpolation). The gaps follow the same straight rule, and every join in a sweep image (the playhead, a transport jump, each lane's own) is one, except in Compare's sum with Fix preview on: a part shifted by its match's offset carries its lane's join that far from where it is marked, so a few sum columns beside it can read the wave across it, only while the fix is previewed. A column can show the wave's peak up to a gap past its own samples. Columns of samples alone rippled on a steady high tone (2.4 dB at 10 kHz at 44.1 kHz) and read a tone at a fixed fraction of the rate low at every zoom (3 dB at a quarter, ITU-R BS.1770's figure); the short filter reads within 0.02 dB up to a third of the rate, 1 dB low at 0.4 and 5 dB at 0.45 (more than the raw view there). Its cost is fixed per column at every zoom, about 300 multiply-adds; with the raw view's filter it cost 2.5 times as much where windows are reduced every frame, and oversampling every gap, a meter's way, stalled a zoomed-out sixteen-bar redraw for over a second. Clipped audio and full-band noise overshoot in columns too, noise up to about 4 dB above its sample peak. |
| AD-33 | Accepted | macOS releases are signed with a Developer ID and notarized in the release workflow (`scripts/package.sh`, `scripts/macos-signing.sh`): each bundle with the Developer ID Application identity, the hardened runtime and a secure timestamp, no `--deep` and no entitlements; the installer with the Developer ID Installer identity; one notarization, of the installer, after which its ticket and the zip's copies of the bundles are stapled, and the runner checks Gatekeeper accepts each download, quarantined, as notarized. The certificates and the notarization key are in the `apple-signing` environment, which only `main` and `v*` tags may use; a run that uses it, and every tag push, signs or fails, never falling back to ad hoc. Pull requests and local builds stay ad hoc. | Hosts load a quarantined plug-in only if it is notarized, and macOS refuses an unidentified installer, so ad hoc releases needed Open Anyway and a Terminal step. Apple issues a ticket for each item nested in a submission, so one submission covers the installer and both bundles; stapling the zip's copies lets an offline Mac load them. The hardened runtime does nothing in a host, but costs nothing and is what plug-in projects pass. Rejected: a dmg (the installer and the zip already cover both formats); repository secrets (same-repository pull requests can read them; the environment's rules refuse a pull request's ref); notarizing the zip separately (a second wait for the same tickets); `--deep` (Apple advises against it, and each bundle holds one Mach-O). |

## 10. Quality requirements

### 10.1 Overview

| Category (ISO/IEC 25010) | Requirement | Goals |
| --- | --- | --- |
| Performance efficiency | The audio thread meets its deadline with headroom; the editor draws at display rate at low CPU; memory is bounded. | QG-1, QG-4 |
| Functional suitability | Measurements are correct across sample rates, spans, channel layouts and live/frozen states; "no value" is never shown as a number. | QG-3 |
| Compatibility | Passes VST3 conformance; works in the major hosts (HOSTS.md); state from any release loads. | QG-2 |
| Reliability | Malformed state, messages or samples never crash or corrupt; the editor survives reopening and webview crashes (8.9). | QG-1, QG-6 |
| Maintainability | Every change is checked by static analysis, tests at every level, sanitizers, and mutation testing of the lines it changes. | QG-6 |
| Security | No network or sockets; embedded assets only; untrusted state and messages refused safely; dependencies pinned and reviewed; releases verifiable (8.8). | QG-1, QG-5 |

### 10.2 Scenarios

| ID | Scenario | Measure | Checked by |
| --- | --- | --- | --- |
| QS-1 | Eight instances process audio together. | All eight together use at most 5% of each block's duration at the 99.9th percentile; zero allocations on the audio path. | `process_bench`; allocation-counting tests; RealtimeSanitizer |
| QS-2 | Audio passes through any instance, in any state. | Bit-exact output; reported latency 0. | `ProcessorTests` |
| QS-3 | The editor shows seven tracks over four bars, in Multi with Compare off and on. | At least 45 frames/s (on macOS 14+ the frames the native layer presents, AD-30); analysis thread within 10% (Compare off) and 30% (Compare on) of a core. A track ticked with Compare on joins the sum over the next frames, not in one (`kSumRefreshSamples`). Limit: a track ticked while frozen is drawn when the display resumes, and that one frame sums its whole sweep into the sums again (58 ms in a debug build at sixteen bars, 60 BPM and 96 kHz with three tracks, on the analysis thread): a late frame once, not worth a mechanism. | `perf_bench` (judged locally, reported in CI), `MatrixTests` (`CompareSumWork`), `AnalyzerTests` (`TickedWhilePlaying`) |
| QS-4 | The worst case: fifteen tracks over sixteen bars at 60 BPM and 96 kHz. | At least 45 frames/s once filled (on macOS 14+ presented natively), in either trace style and layout (filled and overlaid, which draws the most pixels, measured on 2026-11-17 at 60 frames/s and 7.8 ms of CPU a frame, as stacked lines at 7.9); analysis within 20% of a core; host memory grows well under 1 GB. | `perf_bench`, which natively also reports the GPU's time a picture and how much of the traces each frame drew again (AD-30); HOSTS.md step 10, in the full protocol when due |
| QS-5 | The editor is opened and closed 50 times while playing (200 before a release). | No threads or web views left behind; memory grows at most 20 MB (40 MB over 200). | `perf_bench --reopen=50` (the editor with no format around it); each format's view closing the editor when its host removes it (`vst3_view_tests`, `au_view_tests`); `soak.sh` |
| QS-6 | A project saved by any earlier release is opened. | Every setting it saved is restored; missing or invalid ones take their defaults; loading never throws. | `StateTests` golden files; state fuzzer |
| QS-7 | A host passes malformed state, a page sends malformed messages, a frame is malformed. | No crash, no undefined behaviour; the input is refused. | libFuzzer and fast-check; ASan + UBSan |
| QS-8 | Audio contains NaN or infinite samples. | They are left out of every measurement and reported; other values stay correct. | `ui/tests/app/invalid-samples.test.ts`; signal corpus |
| QS-9 | Any sample rate from 44.1 to 384 kHz, mono or stereo, live or frozen. | Readouts, lanes and holds are correct at each. | `MatrixTests`, `high-sample-rate.test.ts`, the recorded sessions (`ui/tests/app/recorded-*.test.ts`) |
| QS-10 | A change adds a setting, mode or formatter. | Generated test cases cover it without new test code. | Parameterised tests over the protocol's tables |
| QS-11 | The page's process crashes, or the graphics context is lost, while playing. | The editor recovers by itself (up to 3 page failures a minute) or says what to do; audio is unaffected. Where the editor draws the traces itself (AD-30) they hide while the page reloads; on macOS 14+ a lost GPU stops them for the session with the page saying what to do, and on Windows a removed or reset graphics device is made again, and only one that cannot be stops them the same way. | Editor tests, `NativeTracesTests`, `TraceLayerTests`, `TraceLayerCoreTests`, `TraceLayerTestsWin`; `graphics-lost.test.ts`, `graphics-and-errors.test.ts`, `native-mode.test.ts` |
| QS-12 | The host changes the sample rate or channel count with the editor open. | The page gets a new snapshot at the next sync, within 100 ms. | `SessionTests` |
| QS-13 | The page sends a message from another origin, or tries to navigate away. | The message is ignored; the navigation is refused. | Navigation: `EditorTests` (`StaysOnTheEmbeddedUi`), on both platforms; the message from another origin is not yet tested (R-8) |
| QS-14 | A host delivers blocks of 32 to 4096 samples at 44.1 to 384 kHz, on time, jittered, split or in pairs, and the page draws at 30 to 120 Hz, or the editor's native layer is called at 50 to 240 Hz (macOS 14+'s display link; on Windows the display's vertical blanks through `WakeGrid`; AD-30). | A free-running edge, or a sweep's playhead, moves within 1 ms of steady motion per frame (99th percentile; 2 ms at most) wherever the longest gap between deliveries is at most 0.6 of `pacingDelayCapSeconds`; never past the newest audio or backwards; the newest sample, as before, fails this from 5 ms blocks. Not while the delay changes after a late block (it rises at 10% slow and falls at up to 6% fast, half the delay a second at the cap, for a few seconds), nor for blocks both longer than about 20 ms and jittered, whose recent peak wanders. | `MotionTests` (simulated hosts), `PacedSweepTests`, `PacedAnalyzerTests` and `FramePacingTests` (a simulated display link), `WakeGridTests` (recorded and generated wakes); `perf_bench` reports the analyzer's edge and playhead |
| QS-15 | The editor opens in a host built against an older macOS SDK (REAPER 7.83 is built with 11.0, for which WebKit gives form controls a legacy margin and keeps other layout of its own). | The page is laid out as in a host built against the current SDK, every box in every display mode, time base, trigger mode and Compare choice, live and frozen, popovers open. Limit: layout only (not drawing or input); the areas sized by what they show (the state chips, the Meter's readout) are compared only where both show the same text; SDKs before 11.0 are not compared. | `LayoutAcrossSdksTest` (the page in a program linked as macOS 11.0 against one linked as the current SDK); the bars' spacing under an emulated legacy margin in `toolbar-stable.test.ts` and `status-bar-stable.test.ts` |

## 11. Risks and technical debt

Known risks and debts, with what limits them. A risk is removed when it no longer holds; its ID is
not reused.

| ID | Risk or debt | Effect | Mitigation | See |
| --- | --- | --- | --- | --- |
| R-1 | Hosts that run plugins in separate processes (REAPER's "Dedicated process", Bitwig's "Individually") | Instances cannot find each other: Multi shows each track alone. | Shared processes are every major host's default; HOSTS.md records each host's modes. A cross-process registry would need shared memory and is not planned. | AD-14, HOSTS.md |
| R-2 | Lane alignment depends on the host | Lanes line up only when Sineless is last on each track (the host delays other tracks to compensate for later plugins' latency) and when the host reports a musical position (AD-15). Between two instances on one track, before and after an effect, hosts differ too: some show the effect's latency as a delay between them, some hide it. | The README tells users to put Sineless last. In the difference, Align takes out whatever delay the host shows (FR-15.9). | FR-14.4, FR-15.9, AD-15 |
| R-3 | Memory of long sweeps | The worst case (15 lanes, 16 bars at 60 BPM, 96 kHz) uses about 580 MB. | The sweep cap bounds it; the performance check keeps it so, and HOSTS.md step 10 checks it in a host whenever memory or capture changes (CONTRIBUTING.md, Releasing). | AD-19, QS-4 |
| R-4 | Windows releases are not signed with a code-signing certificate | Windows may warn (SmartScreen) before the installer runs. | Checksums and build provenance let a download be verified (7). | SECURITY.md |
| R-5 | No native Windows ARM64 build | Windows on Arm needs an x64 host or REAPER's ARM64EC build. | Its presets remain; `scripts/package.ps1` names what to add. | C-2, AD-24 |
| R-6 | Few hosts tested | Live (macOS, Windows) and REAPER (Windows) are tested; Cubase, Studio One, Bitwig and FL Studio are not. | pluginval and the VST3 validator on every change; the HOSTS.md smoke test before each release, and the full protocol occasionally; HOSTS.md lists the hosts tested, and reports add others. | HOSTS.md |
| R-7 | Compare is in beta | Its matching, its summing gain, the difference, how its lane is drawn and Align may change with use. | Called beta in its help and in the docs; the signal corpus pins its results. Its switch, in Multi's Views popover, carries no tag, as its button did not since the redesign kept the toolbar's width (AD-26). | FR-15 |
| R-8 | Two security guards have no test: ignoring a message from another origin, and the refusal of a new window | A regression would go unnoticed. | Both are small and reviewed; tests to be added. | 8.8 |
| R-9 | Mutation testing holds Vitest for Stryker at 4 | Its Vitest lags the project's until Stryker supports Vitest 5. | Pinned in `.github/dependabot.yml`, with the upstream issues named. | 8.3 |
| R-10 | The C++ dependencies are updated by hand | Fixes upstream arrive only when someone updates them. | Each is pinned by version and hash (8.1). | 8.1 |
| R-11 | Audio Unit hosts tell the plugin less, and run it apart from the VST3 plugin | Audio Units get no track colour or position: lanes take palette colours and creation order, and instances are told to be on one track by its name alone, so two tracks named alike are numbered as one track's instances (FR-14.3). A VST3 and an Audio Unit instance of Sineless in one host keep separate registries, so they never see each other in Multi. Logic and GarageBand run Audio Units out of process; Multi relies on them keeping a project's instances in one process, and closing a project leaves its instances for about ten seconds. | The track name comes from the host's context name; HOSTS.md records each host's process model; the README names the formats. | AD-14, AD-25, HOSTS.md |
| R-12 | The transparent page relies on a private WebKit key (macOS, AD-30) | The native traces need the web view not to paint its background; WebKit offers this only as the private `drawsBackground` key, which a release could change. | Long relied on for transparent web views; the native-mode editor tests check the page over the layer in every build, so a change shows at once; the page path stays, a switch away. | AD-30 |
| R-13 | The transparent page relies on WebView2 honouring a transparent background (Windows, AD-30) | The runtime updates itself, and a release that painted the page opaque would hide the native traces; transparency has regressed in past runtimes. | A native-mode editor test reads the traces from the screen's own pixels under both kinds of host window, so a runtime that hides them fails wherever the tests run with it; the page path stays, a switch away. No test can show it for a user's runtime before it arrives. | AD-30 |

## 12. Glossary

| Term | Meaning |
| --- | --- |
| Beat | A quarter note, whatever the time signature. |
| Beat span | The span in Beats, in bars, from 1/8 bar to 16 bars. |
| Capture (ring) | Each instance's recent audio, written by the audio thread. |
| Channel view | L, R, Mid or Side of this track. Not to be confused with the zoomed *view*. |
| Clock (musical) | An instance's mapping between capture samples and quarter notes (AD-13). |
| Column | One screen column of a reduced trace: a min/max pair, the wave's lowest and highest points around its samples, or raw samples when zoomed in far. |
| Compared track | A track included in Compare's sum and matches: every track Multi shows. |
| Credit | The page's open request for a frame (AD-12). |
| Cycle | One pass of a sweep across the screen ("sweep cycle"); also one period of a signal (FR-7, FR-16). The text says which where both could apply. |
| Filling | A sweep longer than the captured audio, filling in as the playhead passes. |
| Frame | One binary message from engine to page with everything one screen needs. |
| Freeze, hold | Stopping the display on held audio; the held audio itself. |
| Lane | One track's trace in Multi, or one channel view when stacked. |
| Match | Compare's correlation, offset and polarity of a track against this track. |
| No value | NaN in a frame, shown "—": not measured, silent or never sounding together. |
| This track (own track) | The track this instance is inserted on; the UI says "this track". |
| Partial | A frozen sweep whose held audio does not cover the span. |
| Readout channel | What the Meter, and overlaid the cursors and the hover, read in each mode, as the Views field names it in Single (1.2.1); in Compare's own lane below overlaid tracks, the cursors and the hover read that lane. |
| Related | A track whose best match with this track reaches 0.3. |
| Free | The time base whose window runs free, ending at the newest audio. |
| Free-running | A window that ends at the newest audio and moves with it: the Free time base. |
| Single | A display mode (one track, its channel views) and, separately, a trigger mode (capture one triggered frame, then freeze). Always qualified. |
| Span | The time the full screen width shows: seconds, or a beat span. |
| Span limited | A span shortened to what can be kept: a beat span stepped down, or shortened at 1/8 bar, because its sweep would exceed the cap, or a Free span longer than the capture or the freeze holds. |
| Sum lane | The lane Compare adds to Multi, with the sample-by-sample sum of the tracks shown. With Compare's switch on Diff it shows the difference of this track and the others instead, filled (FR-15.8). |
| Trigger | The time base whose window is placed by the trigger; labelled "Trig" in the UI. Also the toolbar's field for the trigger's settings. |
| Summing gain | The level of the shown tracks' sum against the level they would give if unrelated, in dB. |
| Null depth | The level of the difference of the tracks shown (this track minus the others) against this track's, in dB: how completely they cancel. |
| Sweep | The Beats display: written left to right by a playhead, cycle after cycle. |
| View (zoom) | The visible part of the span, after zoom and pan. |

**Abbreviations.** ASan, TSan, UBSan, LSan, RTSan: Address, Thread, Undefined Behaviour, Leak and
Realtime Sanitizer. CI: continuous integration. DAW: digital audio workstation (the host). dBFS:
decibels relative to digital full scale. p99.9: the 99.9th percentile. RMS: root mean square.
Seqlock: a sequence lock, where the writer never waits and readers retry if a write overlapped.
Ø: polarity inverted.
