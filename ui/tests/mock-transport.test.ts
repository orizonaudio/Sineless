import { describe, expect, test } from "vitest";

import {
  ChannelView,
  CompareLane,
  DisplayMode,
  FrameMode,
  TimeBase,
  Toggle,
} from "../../protocol/src/enums.ts";
import { decodeFrame, type Frame } from "../../protocol/src/frame-decoder.ts";
import {
  defaultTriggerPosition,
  frozenHoldSeconds,
  maxPointsPerSample,
  maxShownTracks,
  minPointsPerSample,
} from "../../protocol/src/limits.ts";
import {
  mockScenes,
  noise,
  noiseRate,
  songTempo,
  songTracks,
  type MockScene,
} from "../src/bridge/mock-song.ts";
import {
  mockFundamental,
  mockSummingGain,
  MockTransport,
  rawPointsPerSample,
  viewSample,
  type MockOptions,
} from "../src/bridge/mock-transport.ts";
import type { ControlMessage } from "../src/bridge/transport.ts";
import { sumCancellation } from "../src/render/trace-geometry.ts";
import { viewOrder } from "../src/view/screen-state.ts";

// A page `viewWidth` CSS pixels wide, at a pixel ratio of 2.
function connect(
  options: MockOptions = {},
  viewWidth = 400,
): {
  transport: MockTransport;
  messages: ControlMessage[];
  frames: Frame[];
} {
  const transport = new MockTransport({
    now: () => 1.0,
    schedule: (work) => {
      work();
    },
    ...options,
  });
  const messages: ControlMessage[] = [];
  const frames: Frame[] = [];
  transport.onMessage((message) => {
    messages.push(message);
  });
  transport.onFrame((frame) => {
    frames.push(decodeFrame(frame));
  });
  transport.send({
    type: "hello",
    protocolVersion: 1,
    viewWidth,
    pixelRatio: 2,
  });
  transport.requestFrame();
  return { transport, messages, frames };
}

// Beats is the default time base; these tests use Trigger, or Free.
function useTrigger(transport: MockTransport): void {
  transport.send({ type: "setSetting", name: "timeBase", value: "trigger" });
}

// The Free time base at `span` seconds.
function runFree(transport: MockTransport, span: number): void {
  transport.send({ type: "setSetting", name: "timeBase", value: "free" });
  transport.send({ type: "setSetting", name: "freeSpan", value: span });
}

describe("mock back end", () => {
  // As the editor does: what it says of itself first, then the engine's snapshot.
  test("answers hello with about and a snapshot, and the first request with a frame", () => {
    const { messages, frames } = connect();
    expect(messages[0]).toMatchObject({ type: "about", contact: true });
    expect(messages[1]).toMatchObject({
      type: "snapshot",
      sampleRate: 48000,
      inputChannels: 2,
    });
    expect(frames).toHaveLength(1);
  });

  test("sends one frame per request and none without", () => {
    const { transport, frames } = connect();
    transport.requestFrame();
    transport.requestFrame();
    expect(frames).toHaveLength(3);
  });

  test("synthesises frames in the real format for the selected views", () => {
    const { transport, frames } = connect();
    useTrigger(transport);
    transport.send({
      type: "setSetting",
      name: "channelViews",
      value: ["mid", "side"],
    });
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    transport.requestFrame();
    const frame = frames.at(-1);
    expect(frame?.mode).toBe(FrameMode.minMax);
    expect(frame?.pointCount).toBe(800);
    expect([...(frame?.views.keys() ?? [])]).toEqual([
      ChannelView.mid,
      ChannelView.side,
    ]);
    expect(frame?.triggered).toBe(true);
  });

  test("echoes the kept value for valid and invalid settings", () => {
    const { transport, messages } = connect();
    transport.send({
      type: "setSetting",
      name: "triggerMode",
      value: "normal",
    });
    transport.send({ type: "setSetting", name: "triggerSpan", value: 99 });
    expect(
      messages.filter((message) => message.type === "stateChanged"),
    ).toEqual([
      { type: "stateChanged", name: "triggerMode", value: "normal" },
      { type: "stateChanged", name: "triggerSpan", value: 1 },
    ]);
  });

  test("lists every track and draws the ticked ones as lanes in Multi mode", () => {
    const { transport, messages, frames } = connect();
    const lanes = () => messages.filter((message) => message.type === "lanes");
    const tracks = () =>
      messages.filter((message) => message.type === "tracks");
    expect(lanes()).toHaveLength(1);
    expect(lanes()[0]).toMatchObject({ laneSet: 1 });
    expect(lanes()[0]).not.toHaveProperty("hidden");
    // Every instance, each shown by default, as when the user ticked them.
    expect(tracks()).toHaveLength(1);
    expect(tracks()[0]).toMatchObject({
      tracks: [
        { name: "Kick", own: true, shown: true },
        { name: "Bass", own: false, shown: true },
        { name: "", shown: true },
        { name: "Kick 2", shown: true },
      ],
    });
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.requestFrame();
    const frame = frames.at(-1);
    expect(frame?.views.size).toBe(0);
    expect(frame?.lanes).toHaveLength(4);
    expect(frame?.laneSet).toBe(1);

    // Only the bass ticked: this track and the bass, and the list says so.
    transport.send({ type: "showTracks", ids: [2] });
    transport.requestFrame();
    expect(lanes()).toHaveLength(2);
    expect(lanes()[1]).toMatchObject({
      laneSet: 2,
      lanes: [
        { name: "Kick", own: true },
        { name: "Bass", own: false },
      ],
    });
    expect(tracks()).toHaveLength(2);
    expect(tracks()[1]).toMatchObject({
      tracks: [
        { shown: true },
        { shown: true },
        { shown: false },
        { shown: false },
      ],
    });
    expect(frames.at(-1)?.lanes).toHaveLength(2);

    // None ticked, with this track's own id and one of no track asked for: this track alone.
    transport.send({ type: "showTracks", ids: [1, 99] });
    transport.requestFrame();
    expect(lanes().at(-1)).toMatchObject({
      lanes: [{ name: "Kick", own: true }],
    });
    expect(frames.at(-1)?.lanes).toHaveLength(1);
  });

  test("a new instance shows its own track alone, and lists the others", () => {
    const { transport, messages, frames } = connect({ othersShown: false });
    expect(messages.find((message) => message.type === "tracks")).toMatchObject(
      {
        tracks: [
          { name: "Kick", shown: true },
          { shown: false },
          { shown: false },
          { shown: false },
        ],
      },
    );
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.requestFrame();
    expect(frames.at(-1)?.lanes).toHaveLength(1);
  });

  test("shows at most the tracks Multi has lanes for, the first in the host's order", () => {
    const { transport, messages, frames } = connect({ trackCount: 20 });
    const shown = () =>
      (
        messages.filter((message) => message.type === "tracks").at(-1) as
          { tracks: { shown: boolean }[] } | undefined
      )?.tracks.map((track) => track.shown) ?? [];
    expect(shown()).toHaveLength(20);
    expect(shown().filter(Boolean)).toHaveLength(maxShownTracks);
    transport.send({
      type: "showTracks",
      ids: Array.from({ length: 20 }, (_, index) => index + 1),
    });
    expect(shown().filter(Boolean)).toHaveLength(maxShownTracks);
    expect(shown().slice(maxShownTracks)).toEqual(
      new Array<boolean>(20 - maxShownTracks).fill(false),
    );
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.send({ type: "setSetting", name: "compare", value: "on" });
    transport.requestFrame();
    expect(frames.at(-1)?.lanes).toHaveLength(maxShownTracks + 1);
  });

  test("lists an instance added to the host unticked, and forgets one removed", () => {
    const { transport, messages } = connect();
    const last = () =>
      messages.filter((message) => message.type === "tracks").at(-1) as
        { tracks: { id: number; name: string; shown: boolean }[] } | undefined;
    const id = transport.addTrack("Vox");
    expect(last()?.tracks.at(-1)).toMatchObject({
      id,
      name: "Vox",
      shown: false,
    });
    expect(messages.filter((message) => message.type === "lanes")).toHaveLength(
      1,
    );
    transport.removeTrack(2);
    expect(last()?.tracks.map((track) => track.name)).toEqual([
      "Kick",
      "",
      "Kick 2",
      "Vox",
    ]);
    expect(
      messages.filter((message) => message.type === "lanes").at(-1),
    ).toMatchObject({
      lanes: [{ name: "Kick" }, { name: "" }, { name: "Kick 2" }],
    });
  });

  // The engine sends the lanes in the host's order, wherever this track is in it: the page must
  // not take the first for this track's.
  test("lists this track after the tracks the host lists before it", () => {
    const { transport, messages, frames } = connect({ tracksBefore: 2 });
    const lanes = messages.find((message) => message.type === "lanes");
    expect(lanes).toMatchObject({
      lanes: [
        { name: "Bass", own: false },
        { name: "", own: false },
        { name: "Kick", own: true },
        { name: "Kick 2", own: false },
      ],
    });
    // The lanes follow: the bass's is the first, where the kick's is by default.
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.requestFrame();
    const listedLater = frames.at(-1);
    const first = connect();
    first.transport.send({
      type: "setSetting",
      name: "displayMode",
      value: "multi",
    });
    first.transport.requestFrame();
    expect(Array.from(listedLater?.lanes[2] ?? [])).toEqual(
      Array.from(first.frames.at(-1)?.lanes[0] ?? []),
    );
    expect(Array.from(listedLater?.lanes[0] ?? [])).toEqual(
      Array.from(first.frames.at(-1)?.lanes[1] ?? []),
    );
  });

  test("shows the difference of the tracks shown when asked, with its null depth and no gains", () => {
    const { transport, frames } = connect();
    transport.send({ type: "showTracks", ids: [2] });
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.send({ type: "setSetting", name: "compare", value: "on" });
    transport.requestFrame();
    const sum = frames.at(-1);
    expect(sum?.comparison?.lane).toBe(CompareLane.sum);
    expect(sum?.comparison?.nullDepth).toBeNaN();

    transport.send({
      type: "setSetting",
      name: "compareLane",
      value: "difference",
    });
    transport.requestFrame();
    const difference = frames.at(-1);
    expect(difference?.comparison?.lane).toBe(CompareLane.difference);
    expect(difference?.comparison?.sumGain).toBeNaN();
    expect(difference?.comparison?.fixedGain).toBeNaN();
    // Kick minus the bass, which is unrelated to it: louder than the kick alone, a number.
    expect(difference?.comparison?.nullDepth).toBeGreaterThan(0);
    // The last lane is not the sum's any more.
    expect(Array.from(difference?.lanes.at(-1) ?? [])).not.toEqual(
      Array.from(sum?.lanes.at(-1) ?? []),
    );
  });

  test("compares this track with every track shown and previews the fix", () => {
    const { transport, frames } = connect();
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.send({ type: "setSetting", name: "compare", value: "on" });
    transport.requestFrame();
    expect(frames.at(-1)?.lanes).toHaveLength(5);
    expect(frames.at(-1)?.comparison?.matches).toHaveLength(4);
    // This track has no match, as the engine sends; every other track has one.
    const own = frames.at(-1)?.comparison?.matches[0];
    expect(own?.correlation).toBeNaN();
    expect(own?.offset).toBeNaN();
    expect(own?.related).toBe(false);
    for (const index of [1, 2, 3]) {
      expect(
        frames.at(-1)?.comparison?.matches[index]?.correlation,
      ).not.toBeNaN();
    }

    // The kick and its second microphone alone, which is late and inverted.
    transport.send({ type: "showTracks", ids: [4] });
    transport.requestFrame();
    const cancelling = frames.at(-1);
    expect(cancelling?.lanes).toHaveLength(3);
    expect(cancelling?.comparison?.matches[1]).toMatchObject({
      inverted: true,
    });
    expect(cancelling?.comparison?.sumGain).toBeLessThan(-6);
    expect(cancelling?.comparison?.fixedGain).toBeGreaterThan(2);

    transport.send({ type: "previewFix", on: true });
    transport.requestFrame();
    const fixed = frames.at(-1);
    const peak = (values: Float32Array | undefined) =>
      Math.max(...Array.from(values ?? [], Math.abs));
    expect(peak(fixed?.lanes[2])).toBeGreaterThan(peak(cancelling?.lanes[2]));

    // This track alone: nothing to compare, so no lane is added.
    transport.send({ type: "showTracks", ids: [] });
    transport.requestFrame();
    expect(frames.at(-1)?.lanes).toHaveLength(1);
    expect(frames.at(-1)?.comparison).toBeUndefined();
  });

  // As the engine decides: Compare is on show only with the switch on in Multi. The app tests run
  // against this mock, so a wrong predicate here would let them pass on a wrong page.
  test.each([
    ["single", "off", false],
    ["single", "on", false],
    ["multi", "off", false],
    ["multi", "on", true],
  ] as const)(
    "sends Compare frames in %s with Compare %s: %s",
    (displayMode, compare, comparing) => {
      const { transport, frames } = connect();
      transport.send({
        type: "setSetting",
        name: "displayMode",
        value: displayMode,
      });
      transport.send({ type: "setSetting", name: "compare", value: compare });
      transport.requestFrame();
      expect(frames.at(-1)?.comparison !== undefined).toBe(comparing);
    },
  );

  test("sweeps in sync with a simulated transport in Beats mode", () => {
    const { transport, frames } = connect(); // now = 1 s: 2 beats into bar 1 at 120 BPM.
    transport.send({ type: "setSetting", name: "timeBase", value: "beats" });
    transport.send({ type: "setSetting", name: "beatSpan", value: "oneBar" });
    transport.requestFrame();
    const frame = frames.at(-1);
    expect(frame?.synced).toBe(true);
    expect(frame?.cursor).toBeCloseTo(0.5);
    expect(frame?.cycleStart).toBe(0);
    expect(frame?.spanQuarterNotes).toBe(4);
    expect(frame?.barQuarterNotes).toBe(4);
  });

  test("synthesises only the visible part at full resolution", () => {
    const { transport, frames } = connect();
    useTrigger(transport);
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    transport.send({ type: "view", start: 0.5, end: 0.6 });
    transport.requestFrame();
    const frame = frames.at(-1);
    expect(frame?.viewStart).toBe(0.5);
    expect(frame?.visibleSamples).toBe(480);
    expect(frame?.mode).toBe(FrameMode.raw); // 480 samples fit in 800 columns.
  });

  // As the engine does, where zoom crosses from columns to raw samples: a raw frame draws the wave
  // between its samples (never the samples alone, which would stand a crest lower than the
  // columns beside the crossing), about a point per column within the limits.
  test("never sends a raw frame drawn straight between its samples", () => {
    const { transport, frames } = connect();
    useTrigger(transport);
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    const spanSamples = 4800;
    const columns = 800;
    let raw = 0;
    for (let samples = columns - 40; samples <= columns + 3; samples += 0.73) {
      transport.send({
        type: "view",
        start: 0.2,
        end: 0.2 + samples / spanSamples,
      });
      transport.requestFrame();
      const frame = frames.at(-1);
      if (frame?.mode !== FrameMode.raw) {
        continue;
      }
      raw++;
      expect(frame.pointsPerSample).toBeGreaterThanOrEqual(minPointsPerSample);
      expect(frame.pointsPerSample).toBeLessThanOrEqual(maxPointsPerSample);
    }
    expect(raw).toBeGreaterThan(0);
  });

  test.each([8, 32, 100, 799.5, 1000])(
    "gives a raw frame of %s samples a point per column within the limits",
    (samples) => {
      let previous = 1;
      for (let columns = 1; columns < 40000; columns += 7) {
        const points = rawPointsPerSample(samples, columns);
        expect(points).toBeGreaterThanOrEqual(minPointsPerSample);
        expect(points).toBeLessThanOrEqual(maxPointsPerSample);
        expect(points).toBeGreaterThanOrEqual(
          Math.min(columns / samples, maxPointsPerSample),
        );
        expect(points).toBeGreaterThanOrEqual(previous);
        previous = points;
      }
      expect(rawPointsPerSample(0, 2000)).toBe(1);
    },
  );

  test("runs the Free time base free and reports freeze", () => {
    const { transport, frames } = connect();
    runFree(transport, 2);
    transport.send({ type: "freeze", frozen: true });
    transport.requestFrame();
    expect(frames.at(-1)?.freeRunning).toBe(true);
    expect(frames.at(-1)?.frozen).toBe(true);
  });

  // As the engine does: the readout source when drawn, else the first view drawn, whatever the
  // trigger reads, and the frame names it. Every time base, every source, with every set of views.
  test.each(
    Object.keys(TimeBase).flatMap((timeBase) =>
      viewOrder.map((source) => [timeBase, source] as const),
    ),
  )("measures the readout source in %s when drawn: %s", (timeBase, source) => {
    for (let drawn = 1; drawn < 1 << viewOrder.length; drawn++) {
      const { transport, frames } = connect();
      const views = viewOrder.filter(
        (_, index) => (drawn & (1 << index)) !== 0,
      );
      transport.send({
        type: "setSetting",
        name: "triggerSource",
        value: "mid",
      });
      transport.send({
        type: "setSetting",
        name: "readoutSource",
        value: source,
      });
      transport.send({
        type: "setSetting",
        name: "channelViews",
        value: views,
      });
      useTrigger(transport);
      transport.send({ type: "setSetting", name: "timeBase", value: timeBase });
      transport.requestFrame();
      const measured =
        ChannelView[views.includes(source) ? source : (views[0] ?? "left")];
      let peak = 0;
      for (let step = 0; step < 10000; step++) {
        peak = Math.max(
          peak,
          Math.abs(viewSample(measured, step / 10000 / mockFundamental)),
        );
      }
      expect(frames.at(-1)?.readoutView, views.join(" ")).toBe(measured);
      expect(frames.at(-1)?.peak, views.join(" ")).toBeCloseTo(peak, 2);
    }
  });

  // As the engine does: the trigger source when drawn, else the first view drawn, a mono track's L
  // alone, and this track's lane channel in Multi (L on a mono track), Compare off or on; the frame
  // names it. Every source (the lane channel follows it), every set of views, every display mode
  // with Compare off and on. Thirty sessions a case, all computation: up to 1.7 s alone on a laptop,
  // past vitest's 5 s there beside the other test files, so the limit is ten times the case alone.
  test.each(
    Object.keys(DisplayMode).flatMap((mode) =>
      Object.keys(Toggle).flatMap((compare) =>
        viewOrder.map((source) => [mode, compare, source] as const),
      ),
    ),
  )(
    "names the view the trigger reads in %s with Compare %s: %s",
    (mode, compare, source) => {
      for (const inputChannels of [2, 1] as const) {
        for (let drawn = 1; drawn < 1 << viewOrder.length; drawn++) {
          const { transport, frames } = connect({ inputChannels });
          const views = viewOrder.filter(
            (_, index) => (drawn & (1 << index)) !== 0,
          );
          transport.send({
            type: "setSetting",
            name: "triggerSource",
            value: source,
          });
          transport.send({
            type: "setSetting",
            name: "channelViews",
            value: views,
          });
          transport.send({
            type: "setSetting",
            name: "displayMode",
            value: mode,
          });
          transport.send({
            type: "setSetting",
            name: "compare",
            value: compare,
          });
          transport.send({
            type: "setSetting",
            name: "laneChannel",
            value: source,
          });
          useTrigger(transport);
          transport.requestFrame();
          const shown: readonly (typeof viewOrder)[number][] =
            inputChannels === 1 ? ["left"] : views;
          const expected =
            mode === "single"
              ? ChannelView[
                  shown.includes(source) ? source : (shown[0] ?? "left")
                ]
              : inputChannels === 1
                ? ChannelView.left
                : ChannelView[source];
          expect(
            frames.at(-1)?.triggerView,
            `${views.join(" ")}, ${String(inputChannels)}`,
          ).toBe(expected);
        }
      }
    },
    20000,
  );

  // A frame with no tempo yet names the channel too, and Multi, Compare off or on, by its lane set.
  test.each(
    Object.keys(DisplayMode).flatMap((mode) =>
      Object.keys(Toggle).map((compare) => [mode, compare] as const),
    ),
  )(
    "names the readout channel with no tempo in %s with Compare %s",
    (mode, compare) => {
      const { transport, frames } = connect({ hostTempo: false });
      transport.send({
        type: "setSetting",
        name: "readoutSource",
        value: "side",
      });
      transport.send({
        type: "setSetting",
        name: "channelViews",
        value: ["mid", "side"],
      });
      transport.send({ type: "setSetting", name: "displayMode", value: mode });
      transport.send({ type: "setSetting", name: "compare", value: compare });
      transport.send({
        type: "setSetting",
        name: "laneChannel",
        value: "right",
      });
      transport.send({ type: "setSetting", name: "timeBase", value: "beats" });
      transport.requestFrame();
      const frame = frames.at(-1);
      expect(frame?.noTempo).toBe(true);
      expect(frame?.readoutView).toBe(
        mode === "single" ? ChannelView.side : ChannelView.right,
      );
      expect(frame?.laneSet !== 0).toBe(mode !== "single");
    },
  );

  test("keeps a frozen view's trigger point and pans back to the held audio", () => {
    const { transport, frames } = connect(); // now = 1 s.
    useTrigger(transport);
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    transport.requestFrame();
    expect(frames.at(-1)?.panReach).toBe(0); // Live: nothing to pan through.

    // Frozen, the trigger point stays where the live window had it: a span back, at 0.9 s (198
    // periods of 220 Hz). The view reaches back from there to the oldest audio held.
    transport.send({ type: "freeze", frozen: true });
    transport.requestFrame();
    const trigger = 0.9;
    // From where the span is placed: around the trigger point, as late as the audio held, which
    // ends at 1 s, allows.
    const reach = (span: number) =>
      Math.min(trigger - defaultTriggerPosition * span, 1 - span) -
      (1 - frozenHoldSeconds);
    expect(frames.at(-1)?.panReach).toBeCloseTo(reach(0.1), 3);

    // A longer span grows around the trigger point, so the reach shrinks: here it ends at the
    // newest audio held, short of 90% of it after the trigger.
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.5 });
    transport.requestFrame();
    expect(frames.at(-1)?.panReach).toBeCloseTo(reach(0.5), 3);

    // Free ends at the right edge of the last live window instead: the trigger point and the rest
    // of that window after it.
    runFree(transport, 2);
    transport.requestFrame();
    expect(frames.at(-1)?.freeRunning).toBe(true);
    const liveEnd = trigger + (1 - defaultTriggerPosition) * 0.1;
    expect(frames.at(-1)?.panReach).toBeCloseTo(
      liveEnd - 2 - (1 - frozenHoldSeconds),
      3,
    );

    // Unfrozen, nothing to pan through again.
    transport.send({ type: "freeze", frozen: false });
    transport.requestFrame();
    expect(frames.at(-1)?.panReach).toBe(0);
  });

  // As the engine does: a frozen view that cannot keep its trigger point where the Position asks,
  // for too little audio held after it, says where the trigger point is, and pans back from there.
  test("says where a frozen trigger point is when the held audio cannot place it", () => {
    const { transport, frames } = connect(); // now = 1 s.
    useTrigger(transport);
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    transport.requestFrame();
    expect(frames.at(-1)?.triggerPosition).toBeCloseTo(
      defaultTriggerPosition,
      6,
    );
    transport.send({ type: "freeze", frozen: true });
    transport.send({ type: "setSetting", name: "triggerPosition", value: 0.5 });
    transport.requestFrame();
    expect(frames.at(-1)?.triggerPosition).toBeCloseTo(0.5, 6); // Room for it: placed there.

    // At 0% and a 0.5 s span the trigger, at 0.9 s, would need 0.5 s after it; 0.1 s is held. The
    // span ends at the newest audio held, at 1 s, with the trigger point 0.4 s into it.
    transport.send({ type: "setSetting", name: "triggerPosition", value: 0 });
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.5 });
    transport.requestFrame();
    expect(frames.at(-1)?.triggerPosition).toBeCloseTo(0.8, 3);
    expect(frames.at(-1)?.panReach).toBeCloseTo(
      0.5 - (1 - frozenHoldSeconds),
      3,
    );

    runFree(transport, 2);
    transport.requestFrame();
    expect(frames.at(-1)?.triggerPosition).toBeUndefined(); // Free counts from the right edge.
  });

  test("measures L on a mono track, whatever the trigger and readout sources", () => {
    const { transport, frames } = connect({ inputChannels: 1 });
    useTrigger(transport);
    transport.send({
      type: "setSetting",
      name: "triggerSource",
      value: "side",
    });
    transport.send({
      type: "setSetting",
      name: "readoutSource",
      value: "side",
    });
    transport.requestFrame();
    expect(frames.at(-1)?.readoutView).toBe(ChannelView.left);
    expect(frames.at(-1)?.peak).toBeCloseTo(0.6, 2);
  });

  test("shows a mono track's L alone, whatever views are asked for", () => {
    const { transport, messages, frames } = connect({ inputChannels: 1 });
    expect(messages[1]).toMatchObject({ type: "snapshot", inputChannels: 1 });
    useTrigger(transport);
    transport.send({
      type: "setSetting",
      name: "channelViews",
      value: ["mid", "side"],
    });
    transport.requestFrame();
    expect([...(frames.at(-1)?.views.keys() ?? [])]).toEqual([
      ChannelView.left,
    ]);
  });

  test("runs at the sample rate it is given", () => {
    const { transport, messages, frames } = connect({ sampleRate: 96000 });
    expect(messages[1]).toMatchObject({ type: "snapshot", sampleRate: 96000 });
    useTrigger(transport);
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    transport.send({ type: "view", start: 0.5, end: 0.6 });
    transport.send({ type: "setSetting", name: "displayMode", value: "multi" });
    transport.send({ type: "setSetting", name: "compare", value: "on" });
    transport.requestFrame();
    const frame = frames.at(-1);
    expect(frame?.visibleSamples).toBe(960);
    expect(frame?.sampleRate).toBe(96000);
    // Kick 2 is 1.3 ms late: 125 samples at 96 kHz.
    expect(frame?.comparison?.matches[3]?.offset).toBe(125);
  });

  test("places a view frozen while running free around that window", () => {
    const { transport, frames } = connect(); // now = 1 s.
    runFree(transport, 2);
    transport.send({ type: "freeze", frozen: true });
    // The live 2 s window ended at 1 s. In Trigger at 100 ms the view is the 100 ms ending there,
    // as the engine shows it, and reaches back to the oldest audio held.
    useTrigger(transport);
    transport.send({ type: "setSetting", name: "triggerSpan", value: 0.1 });
    transport.requestFrame();
    expect(frames.at(-1)?.freeRunning).toBe(false);
    expect(frames.at(-1)?.panReach).toBeCloseTo(
      1 - 0.1 - (1 - frozenHoldSeconds),
      3,
    );
  });
});

describe("mockSummingGain", () => {
  test.each([
    [2, 1, 10 * Math.log10(2)],
    [1e-40, 1, -400],
    [0, 1, -Infinity], // An exact cancellation, not a number at a floor.
    [0, 1e-300, -Infinity],
  ])("sum %s against parts %s reads %s dB", (sum, parts, expected) => {
    expect(mockSummingGain(sum, parts)).toBeCloseTo(expected);
  });
  test.each([
    [0, 0],
    [1, 0],
  ])("is NaN, not 0, for silent tracks (%s, %s)", (sum, parts) => {
    expect(mockSummingGain(sum, parts)).toBeNaN();
  });
});

// The song's scenes (mock-song.ts): the tracks the pictures of the editor and the website's live
// plugin show, which a user reads as a mix, a cancelling pair and a compressor's work.
describe("the song's scenes", () => {
  const scenes = Object.keys(mockScenes) as MockScene[];

  // By default a page 100 pixels wide: 200 columns, 10 ms each over a bar, enough to tell beats
  // and sixteenths apart. Each column synthesises every track the scene shows, and mutation
  // testing instruments the song, so 800 columns took these tests past vitest's 5 s there. A
  // 10 ms Trigger window is raw only on the full width (`rawWidth`).
  function inScene(
    scene: MockScene,
    settings: MockOptions["settings"] = {},
    now = 1.0,
    viewWidth = 100,
  ) {
    return connect({ scene, settings, now: () => now }, viewWidth);
  }
  const rawWidth = 400;

  // The latest frame, frozen at `now`.
  function frozenFrame(
    scene: MockScene,
    settings: MockOptions["settings"],
    now: number,
  ): Frame {
    const { transport, frames } = inScene(scene, settings, now);
    transport.send({ type: "freeze", frozen: true });
    transport.requestFrame();
    return frames.at(-1) as Frame;
  }

  // The largest magnitude of a lane or view's points from `first` to `last` (columns of a min/max
  // frame, points of a raw one).
  function peakOf(
    frame: Frame,
    values: Float32Array,
    first = 0,
    last = frame.pointCount,
  ): number {
    const per = frame.mode === FrameMode.minMax ? 2 : 1;
    let peak = 0;
    for (let index = first * per; index < last * per; index++) {
      peak = Math.max(peak, Math.abs(values[index] ?? 0));
    }
    return peak;
  }

  // Where a raw trace crosses zero going up.
  function risingCrossings(values: Float32Array): number[] {
    const crossings: number[] = [];
    for (let index = 1; index < values.length; index++) {
      if ((values[index - 1] ?? 0) < 0 && (values[index] ?? 0) >= 0) {
        crossings.push(index);
      }
    }
    return crossings;
  }

  const ownLane = (scene: MockScene, frame: Frame): Float32Array => {
    const spec = mockScenes[scene];
    const shown = songTracks.filter(
      (track) =>
        track.id === spec.own ||
        (spec.shown as readonly number[]).includes(track.id),
    );
    return frame.lanes[
      shown.findIndex((track) => track.id === spec.own)
    ] as Float32Array;
  };

  test.each(scenes)(
    "%s lists the song's twelve instances in Live's order, the Subs numbered, as the scene picks them",
    (scene) => {
      const { messages } = inScene(scene);
      const tracks = messages
        .filter((message) => message.type === "tracks")
        .at(-1)?.["tracks"] as {
        id: number;
        name: string;
        colour: number;
        own: boolean;
        instance: number;
        shown: boolean;
      }[];
      const spec = mockScenes[scene];
      expect(tracks.map(({ name, colour }) => ({ name, colour }))).toEqual(
        songTracks.map(({ name, colour }) => ({ name, colour })),
      );
      expect(
        tracks
          .filter((track) => track.name === "Sub")
          .map((track) => track.instance),
      ).toEqual([1, 2, 3]);
      expect(
        tracks.filter((track) => track.own).map((track) => track.id),
      ).toEqual([spec.own]);
      expect(
        tracks
          .filter((track) => track.shown && !track.own)
          .map((track) => track.id),
      ).toEqual(spec.shown);
    },
  );

  // The phrase's first bar too, where the Sub's note comes from the end of the phrase before.
  test.each([1.99, 3.99])(
    "the Kick and the Sub cancel where the page shades them: on the first and third beats of the bar to %s s",
    (now) => {
      const frame = frozenFrame(
        "kick-sub",
        { displayMode: "multi", compare: "on" },
        now,
      );
      const cancelling = sumCancellation(frame);
      const perBeat = [0, 0, 0, 0];
      cancelling?.shaded.forEach((shaded, column) => {
        if (shaded) {
          const beat = Math.floor((column / frame.pointCount) * 4);
          perBeat[beat] = (perBeat[beat] ?? 0) + 1;
        }
      });
      expect(perBeat[0]).toBeGreaterThan(0);
      expect(perBeat[2]).toBeGreaterThan(0);
      expect(perBeat[1]).toBe(0);
      expect(perBeat[3]).toBe(0);
      // It flips against the kick every beat, so no one shift or flip lines it up.
      expect(frame.comparison?.matches[1]?.related).toBe(false);
    },
  );

  // Where the Kick's tail and the Sub both sound on the first and third beats they cancel deeply,
  // well past the page's shading threshold, not at its edge: the 25 ms the page shades over, from
  // 30 to 200 ms after each such beat of the phrase, the deepest at least 10 dB under the two
  // tracks' energies added.
  test("the Kick and the Sub cancel deeply on every first and third beat of the phrase", () => {
    const sample = (id: number) =>
      (
        songTracks.find(
          (track) => track.id === id,
        ) as (typeof songTracks)[number]
      ).sample;
    const kick = sample(mockScenes["kick-sub"].own);
    const sub = sample(mockScenes["kick-sub"].shown[0]);
    const beat = 60 / songTempo;
    for (let hit = 0; hit < 16 * beat; hit += 2 * beat) {
      let deepest = Infinity;
      for (let start = 0.03; start + 0.025 <= 0.2; start += 0.025) {
        let together = 0;
        let apart = 0;
        for (let sample = 0; sample < 0.025 * 48000; sample++) {
          const time = hit + start + sample / 48000;
          together += (kick(time) + sub(time)) ** 2;
          apart += kick(time) ** 2 + sub(time) ** 2;
        }
        deepest = Math.min(deepest, together / apart);
      }
      expect(deepest, String(hit)).toBeLessThan(0.1);
    }
  });

  // The Sub's notes die away from the beat line they are held to, so the Sub plays notes, not a
  // drone: on every beat line with two sixteenths to the next note (all but each bar's last beat),
  // the Sub at the end of that gap is well below the Sub just before the line.
  test("the Sub's notes die away between them all through the phrase", () => {
    const dry = (
      songTracks.find(
        (track) => track.name === "Sub",
      ) as (typeof songTracks)[number]
    ).sample;
    const peak = (from: number, to: number) => {
      let largest = 0;
      for (let time = from; time < to; time += 1 / 48000) {
        largest = Math.max(largest, Math.abs(dry(time)));
      }
      return largest;
    };
    const beat = 60 / songTempo;
    for (let index = 1; index <= 16; index++) {
      if (index % 4 === 3) {
        continue;
      }
      const line = index * beat;
      expect(peak(line - 0.02, line), String(line)).toBeGreaterThan(
        3 * peak(line + 0.2, line + 0.24),
      );
    }
  });

  // The first of the Sub's compressors, keyed by the Kick, ducks it under each kick: from 10 to
  // 40 ms after every beat the Sub after it (the second Sub instance in Live's order) is well below
  // the Sub before it (the first).
  test("the Sub's first compressor ducks it under every kick of the phrase", () => {
    const [dry, ducked] = songTracks
      .filter((track) => track.name === "Sub")
      .map((track) => track.sample) as [
      (time: number) => number,
      (time: number) => number,
    ];
    const peak = (signal: (time: number) => number, from: number) => {
      let largest = 0;
      for (let sample = 0; sample < 0.03 * 48000; sample++) {
        largest = Math.max(largest, Math.abs(signal(from + sample / 48000)));
      }
      return largest;
    };
    const beat = 60 / songTempo;
    for (let hit = 0; hit < 16 * beat; hit += beat) {
      expect(peak(ducked, hit + 0.01), String(hit)).toBeLessThan(
        0.8 * peak(dry, hit + 0.01),
      );
    }
  });

  // Compare reports each track the scene relates to this one as related, at the scene's likeness
  // and in step, and every other track as unrelated.
  test.each(scenes)(
    "%s's Compare reports the related tracks it shows as related, the others as unrelated",
    (scene) => {
      const spec: {
        own: number;
        shown: readonly number[];
        related: Readonly<Record<number, { correlation: number }>>;
      } = mockScenes[scene];
      const frame = frozenFrame(
        scene,
        { displayMode: "multi", compare: "on" },
        3.99,
      );
      const shown = songTracks.filter(
        (track) => track.id === spec.own || spec.shown.includes(track.id),
      );
      expect(frame.comparison?.matches).toHaveLength(shown.length);
      shown.forEach((track, index) => {
        const match = frame.comparison?.matches[index];
        const related = spec.related[track.id];
        if (track.id === spec.own) {
          return;
        }
        expect(match?.related, track.name).toBe(related !== undefined);
        if (related !== undefined) {
          expect(match?.correlation).toBeCloseTo(related.correlation, 2);
          expect(match?.offset).toBe(0);
        }
      });
    },
  );

  test.each(scenes)(
    "%s's readouts in Multi measure this instance's own track",
    (scene) => {
      const frame = frozenFrame(scene, { displayMode: "multi" }, 3.99);
      const own = peakOf(frame, ownLane(scene, frame));
      expect(Math.abs(frame.peak - own) / own).toBeLessThan(0.05);
    },
  );

  // Without a scene the mock's own kick is this track: its Multi readouts and Diff's null depth
  // measure that, as before the song was added.
  test("without a scene, Multi's readouts and Diff's null depth measure the test tracks' kick", () => {
    const { transport, frames } = connect({
      settings: {
        displayMode: "multi",
        compare: "on",
        compareLane: "difference",
      },
      now: () => 3.99,
    });
    transport.send({ type: "freeze", frozen: true });
    transport.requestFrame();
    const frame = frames.at(-1) as Frame;
    const kickLane = frame.lanes[0] as Float32Array;
    const drawn = peakOf(frame, kickLane);
    expect(Math.abs(frame.peak - drawn) / drawn).toBeLessThan(0.05);
    const { transport: raw, frames: rawFrames } = connect({
      settings: {
        displayMode: "multi",
        compare: "on",
        compareLane: "difference",
        timeBase: "trigger",
        triggerSpan: 0.01,
      },
      now: () => 1.0,
    });
    raw.requestFrame();
    const zoomed = rawFrames.at(-1) as Frame;
    expect(zoomed.mode).toBe(FrameMode.raw);
    const energy = (values: Float32Array) =>
      values.reduce((total, value) => total + value * value, 0);
    expect(zoomed.comparison?.nullDepth).toBeCloseTo(
      10 *
        Math.log10(
          energy(zoomed.lanes.at(-1) as Float32Array) /
            energy(zoomed.lanes[0] as Float32Array),
        ),
      0,
    );
  });

  test("the null depth of the Sub's compressors is the difference's level against the Sub before them", () => {
    const { transport, frames } = inScene(
      "sub-compressor",
      {
        displayMode: "multi",
        compare: "on",
        compareLane: "difference",
        timeBase: "trigger",
        triggerSpan: 0.01,
      },
      1.0,
      rawWidth,
    );
    transport.requestFrame();
    const frame = frames.at(-1) as Frame;
    expect(frame.mode).toBe(FrameMode.raw);
    const energy = (values: Float32Array) =>
      values.reduce((total, value) => total + value * value, 0);
    const difference = frame.lanes.at(-1) as Float32Array;
    const expected =
      10 *
      Math.log10(energy(difference) / energy(frame.lanes[0] as Float32Array));
    expect(frame.comparison?.nullDepth).toBeCloseTo(expected, 0);
  });

  test("the difference of the Sub's compressors is largest just after each kick, where the first ducks it", () => {
    const frame = frozenFrame(
      "sub-compressor",
      { displayMode: "multi", compare: "on", compareLane: "difference" },
      3.99,
    );
    const difference = frame.lanes.at(-1) as Float32Array;
    const beat = frame.pointCount / 4;
    const sixteenth = beat / 4;
    // The 100 ms after the second beat, against the middle of the note that follows it (held from
    // the beat's third sixteenth to the next beat line), where only the 4:1 acts.
    const afterKick = peakOf(frame, difference, beat, beat + beat / 5);
    const held = peakOf(
      frame,
      difference,
      Math.round(beat + 2.9 * sixteenth),
      Math.round(beat + 3.1 * sixteenth),
    );
    expect(afterKick).toBeGreaterThan(2 * held);
    // The 4:1 still lowers the held note, so the difference does not vanish there.
    expect(held).toBeGreaterThan(afterKick / 10);
  });

  test.each(scenes)(
    "%s's Preview fix changes nothing, as no track is reported inverted or late",
    (scene) => {
      const { transport, frames } = inScene(
        scene,
        { displayMode: "multi", compare: "on" },
        3.99,
      );
      transport.send({ type: "freeze", frozen: true });
      transport.requestFrame();
      const before = frames.at(-1) as Frame;
      transport.send({ type: "previewFix", on: true });
      transport.requestFrame();
      const fixed = frames.at(-1) as Frame;
      expect(fixed.lanes).toEqual(before.lanes);
      expect(fixed.comparison?.fixedGain).toBe(before.comparison?.sumGain);
    },
  );

  test("Single shows this instance's own track: the Kick's hits, not a tone", () => {
    const { frames } = inScene("mix", {}, 3.99);
    const frame = frames.at(-1) as Frame;
    const left = frame.views.get(ChannelView.left) as Float32Array;
    const beat = frame.pointCount / 4;
    expect(peakOf(frame, left, beat, beat + 10)).toBeGreaterThan(
      10 * peakOf(frame, left, beat - 10, beat),
    );
  });

  test("Single shows the Sub's 49 Hz when it is this instance, the same on both channels", () => {
    const { frames } = inScene(
      "sub-compressor",
      {
        timeBase: "trigger",
        triggerSpan: 0.01,
        channelViews: ["left", "right", "side"],
      },
      1.3,
      rawWidth,
    );
    const frame = frames.at(-1) as Frame;
    const left = frame.views.get(ChannelView.left) as Float32Array;
    // 0.49 cycles in 10 ms: never more than one rising crossing (the tone has two).
    expect(risingCrossings(left).length).toBeLessThanOrEqual(1);
    expect(frame.views.get(ChannelView.right)).toEqual(left);
    expect(
      peakOf(frame, frame.views.get(ChannelView.side) as Float32Array),
    ).toBe(0);
  });

  // What the readouts measure in Single is what Single draws: this instance's own track, mono, so
  // L and R alike (a correlation of +1), not the test tracks' tone.
  test.each(scenes)(
    "%s's readouts in Single measure the own track Single draws",
    (scene) => {
      const frame = frozenFrame(scene, { meter: "on" }, 3.99);
      const drawn = peakOf(
        frame,
        frame.views.get(ChannelView.left) as Float32Array,
      );
      expect(Math.abs(frame.peak - drawn) / drawn).toBeLessThan(0.05);
      expect(frame.correlation).toBeCloseTo(1, 6);
    },
  );

  test.each(scenes)(
    "%s's readouts on a mono track measure the own track's L",
    (scene) => {
      const { transport, frames } = connect({
        scene,
        inputChannels: 1,
        settings: { meter: "on" },
        now: () => 3.99,
      });
      transport.send({ type: "freeze", frozen: true });
      transport.requestFrame();
      const frame = frames.at(-1) as Frame;
      const drawn = peakOf(
        frame,
        frame.views.get(ChannelView.left) as Float32Array,
      );
      expect(Math.abs(frame.peak - drawn) / drawn).toBeLessThan(0.05);
    },
  );

  test("a mono track in a scene still shows L alone, its own track", () => {
    const { frames } = connect({
      scene: "mix",
      inputChannels: 1,
      now: () => 3.99,
    });
    const frame = frames.at(-1) as Frame;
    expect([...frame.views.keys()]).toEqual([ChannelView.left]);
    const beat = frame.pointCount / 4;
    const left = frame.views.get(ChannelView.left) as Float32Array;
    expect(peakOf(frame, left, beat, beat + 10)).toBeGreaterThan(0.5);
  });

  test.each(scenes)(
    "Trigger holds %s's own track still from one trigger to the next",
    (scene) => {
      const crossingsAt = (now: number) => {
        const { frames } = inScene(
          scene,
          { timeBase: "trigger", triggerSpan: 0.01 },
          now,
          rawWidth,
        );
        const frame = frames.at(-1) as Frame;
        expect(frame.mode).toBe(FrameMode.raw);
        return risingCrossings(
          frame.views.get(ChannelView.left) as Float32Array,
        );
      };
      const first = crossingsAt(1.0);
      expect(first.length).toBeGreaterThan(0);
      expect(crossingsAt(1.75)).toEqual(first);
    },
  );

  // What Compare reports of a related track is the likeness of the two signals as the page draws
  // them, so a retuned Sub cannot leave the readout saying something else.
  test.each(scenes)(
    "%s reports the correlation its related tracks have with this one",
    (scene) => {
      const spec: {
        own: number;
        related: Readonly<Record<number, { correlation: number }>>;
      } = mockScenes[scene];
      const signal = (id: number) =>
        songTracks.find((track) => track.id === id)?.sample ?? (() => 0);
      const own = signal(spec.own);
      for (const [id, match] of Object.entries(spec.related)) {
        const other = signal(Number(id));
        let products = 0;
        let ownSquares = 0;
        let otherSquares = 0;
        for (let sample = 0; sample < 8 * 48000; sample += 7) {
          const time = sample / 48000;
          products += own(time) * other(time);
          ownSquares += own(time) ** 2;
          otherSquares += other(time) ** 2;
        }
        expect(products / Math.sqrt(ownSquares * otherSquares)).toBeCloseTo(
          match.correlation,
          2,
        );
      }
    },
  );

  // The Bass plays low cycles at about the Sub's pitch through every note of the phrase: not a
  // level, not a sweep. Each cycle a rising crossing, gaps between notes left out.
  test("the Bass plays loud cycles at about the Sub's pitch throughout the phrase", () => {
    const track = (name: string) =>
      songTracks.find(
        (candidate) => candidate.name === name,
      ) as (typeof songTracks)[number];
    const period = track("Sub").triggerPeriod;
    const bass = track("Bass").sample;
    const phrase = (16 * 60) / songTempo;
    const cycles: number[] = [];
    let previous = bass(0);
    let crossing = Number.NaN;
    for (let sample = 1; sample < phrase * 48000; sample++) {
      const time = sample / 48000;
      const value = bass(time);
      if (previous < 0 && value > 0) {
        const length = time - crossing;
        if (length < 1.5 * period) {
          cycles.push(length);
        }
        crossing = time;
      }
      previous = value;
    }
    // Twenty notes in the phrase, the shortest a sixteenth: some 100 cycles or more.
    expect(cycles.length).toBeGreaterThan(100);
    for (const length of cycles) {
      expect(Math.abs(length / period - 1)).toBeLessThan(0.1);
    }
    // And loud: every beat holds a note that reaches near full scale.
    const beat = 60 / songTempo;
    for (let start = 0; start < phrase; start += beat) {
      let peak = 0;
      for (let time = start; time < start + beat; time += 1 / 48000) {
        peak = Math.max(peak, Math.abs(bass(time)));
      }
      expect(peak, String(start)).toBeGreaterThan(0.5);
    }
    // And notes, not a drone: every note has ended a sixteenth after the beat line it reaches, as
    // none starts there.
    for (let line = beat; line <= phrase; line += beat) {
      let after = 0;
      for (let time = line + 0.03; time < line + 0.12; time += 1 / 48000) {
        after = Math.max(after, Math.abs(bass(time)));
      }
      expect(after, String(line)).toBeLessThan(0.01);
    }
  });

  // The drums are hits, not tones, bands of noise or silence: each sounds at its hit, as loud as a
  // lane shows (the README picture's test asks the same), and falls well below that by halfway to
  // the next. The first hit and the spacing in beats: the Kick on every beat, the Clap and the
  // Snare on 2 and 4, the Closed Hat on the off-beats, the Open Hat on the last off-beat of the
  // second and fourth bars.
  test.each([
    ["Kick", 0, 1],
    ["Clap", 1, 2],
    ["Snare", 1, 2],
    ["Closed Hat", 0.5, 1],
    ["Open Hat", 7.5, 8],
  ] as const)(
    "the %s sounds at each hit and dies away before the next, all through the phrase",
    (name, first, spacing) => {
      const sample = (
        songTracks.find(
          (track) => track.name === name,
        ) as (typeof songTracks)[number]
      ).sample;
      const beat = 60 / songTempo;
      const peak = (from: number, to: number) => {
        let largest = 0;
        for (let time = from; time < to; time += 1 / 48000) {
          largest = Math.max(largest, Math.abs(sample(time)));
        }
        return largest;
      };
      for (let hit = first * beat; hit < 16 * beat; hit += spacing * beat) {
        const next = hit + spacing * beat;
        const atHit = peak(hit, hit + 0.02);
        expect(atHit, String(hit)).toBeGreaterThan(0.1);
        expect(atHit, String(hit)).toBeGreaterThan(
          4 * peak((hit + next) / 2, next),
        );
      }
    },
  );

  // The hits' noise runs from -1 to 1 and is linear between samples, so a zoom to the samples
  // draws it as the page draws audio, with no steps and no peaks between them.
  test("the hits' noise is linear between its samples, within full scale", () => {
    for (const seed of [0, 0x1c1a, 0xc1a7]) {
      for (let index = 0; index < 2000; index++) {
        const first = noise(index / noiseRate, seed);
        const next = noise((index + 1) / noiseRate, seed);
        for (const fraction of [0.25, 0.5, 0.75]) {
          const value = noise((index + fraction) / noiseRate, seed);
          expect(Math.abs(value)).toBeLessThanOrEqual(1);
          expect(value).toBeCloseTo(first + (next - first) * fraction, 9);
        }
      }
    }
  });

  test.each(songTracks.map((track) => [track.name, track.id, track] as const))(
    "%s (%i) stays finite and within full scale, and repeats every phrase, before time 0 too",
    (_name, _id, track) => {
      for (let time = -30; time < 20; time += 0.0137) {
        const value = track.sample(time);
        expect(Number.isFinite(value) && Math.abs(value) <= 1).toBe(true);
        expect(Math.abs(track.sample(time + 8) - value)).toBeLessThan(1e-6);
      }
    },
  );

  test("the first bar after the page loads draws the song where the beats fall, before time 0 too", () => {
    const { frames } = inScene("mix", { displayMode: "multi" }, 0.3);
    const frame = frames.at(-1) as Frame;
    for (const lane of frame.lanes) {
      expect(lane.every((value) => Number.isFinite(value))).toBe(true);
    }
    // The Kick's lane: a hit at every beat, those of the bar before time 0 included.
    const kickLane = frame.lanes[0] as Float32Array;
    const beat = frame.pointCount / 4;
    for (const start of [0, beat, 2 * beat, 3 * beat]) {
      expect(peakOf(frame, kickLane, start, start + 10)).toBeGreaterThan(0.5);
    }
  });

  test("a view frozen early and panned back past time 0 draws the song no louder than it plays", () => {
    const { transport, frames } = inScene(
      "mix",
      { displayMode: "multi", timeBase: "trigger", triggerSpan: 1 },
      1.0,
    );
    transport.send({ type: "freeze", frozen: true });
    transport.send({ type: "pan", seconds: frozenHoldSeconds });
    transport.requestFrame();
    const frame = frames.at(-1) as Frame;
    expect(frame.panReach).toBeGreaterThan(0);
    for (const lane of frame.lanes) {
      expect(
        lane.every((value) => Number.isFinite(value) && Math.abs(value) <= 1),
      ).toBe(true);
    }
  });
});
