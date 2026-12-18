// A back end that runs without the plugin: it answers the session protocol like
// the engine and synthesises frames in the real binary format, so the UI can be developed in a
// browser through the Vite dev server.
import {
  BeatSpan,
  beatSpanQuarterNotes,
  ChannelView,
  CompareLane,
  FrameMode,
} from "../../../protocol/src/enums.ts";
import type { Match } from "../../../protocol/src/frame-decoder.ts";
import {
  encodeFrame,
  type FrameContent,
} from "../../../protocol/src/frame-encoder.ts";
import type {
  AboutMessage,
  LaneLabel,
  SettingValue,
} from "../../../protocol/src/messages.ts";
import {
  defaultSettingValues,
  isSettingName,
  isValidSettingValue,
} from "../../../protocol/src/setting-values.ts";
import type { SettingName } from "../../../protocol/src/settings.ts";
import {
  dcOffsetMinimumSeconds,
  frozenHoldSeconds,
  loudnessBlockSeconds,
  loudnessOffsetLufs,
  maxShownTracks,
  maxPointsPerSample,
  minPointsPerSample,
} from "../../../protocol/src/limits.ts";
import { protocolVersion } from "../../../protocol/src/version.ts";
import { clampPan, viewOrder, type ViewName } from "../view/screen-state.ts";
import {
  mockScenes,
  songTempo,
  songTracks,
  type MockScene,
} from "./mock-song.ts";
import type { ControlMessage, Transport } from "./transport.ts";

export const mockSampleRate = 48000;
// The synthetic signal: L is a 220 Hz tone, R adds its octave, so every view repeats every
// 220 Hz period and the display stays as steady as a triggered one.
export const mockFundamental = 220;
// The simulated transport: 120 BPM in 4/4, the song's tempo (mock-song.ts).
export const mockTempo = songTempo;
export const mockBarQuarterNotes = 4;

function signal(channel: "left" | "right", time: number): number {
  const phase = 2 * Math.PI * mockFundamental * time;
  return channel === "left"
    ? 0.6 * Math.sin(phase)
    : 0.3 * Math.sin(phase) + 0.25 * Math.sin(2 * phase + 0.7);
}

// A raw frame's points per sample for `samples` samples across `columns` columns, as the engine
// gives it (Reconstruction::pointsPerSample): about a point per column, never fewer than
// minPointsPerSample (never the samples alone) nor more than maxPointsPerSample.
export function rawPointsPerSample(samples: number, columns: number): number {
  if (!(samples > 0)) {
    return 1;
  }
  return Math.max(
    minPointsPerSample,
    Math.min(maxPointsPerSample, Math.ceil(columns / samples)),
  );
}

// On a mono track R repeats L, as a host feeds a mono track to a stereo insert.
export function viewSample(
  view: ChannelView,
  time: number,
  mono = false,
): number {
  const left = signal("left", time);
  const right = mono ? left : signal("right", time);
  switch (view) {
    case ChannelView.left:
      return left;
    case ChannelView.right:
      return right;
    case ChannelView.mid:
      return 0.5 * (left + right);
    case ChannelView.side:
      return 0.5 * (left - right);
  }
}

// Tracks of the simulated multi-track view: this instance's kick on every beat,
// a bass line, unnamed hi-hats on the eighths without a host colour, and a second kick mic that
// is inverted and 1.3 ms late. Each carries what the Compare view would find against the kick,
// and the signal as the fix would correct it.
const beatSeconds = 60 / 120;
function decaying(time: number, every: number, rate: number): number {
  const since = ((time % every) + every) % every;
  return Math.exp(-since * rate);
}
function kick(time: number): number {
  return (
    0.9 *
    decaying(time, beatSeconds, 9) *
    Math.sin(
      2 * Math.PI * 52 * (((time % beatSeconds) + beatSeconds) % beatSeconds),
    )
  );
}
const kickMicDelay = 0.0013;
const unrelated: Match = {
  correlation: 0.01,
  related: false,
  offset: Number.NaN,
  inverted: false,
};
// This track's: none, as the engine sends.
const noMatch: Match = {
  correlation: Number.NaN,
  related: false,
  offset: Number.NaN,
  inverted: false,
};
export const mockTracks: readonly (Omit<LaneLabel, "instance"> & {
  readonly sample: (time: number) => number;
  readonly fixed?: (time: number) => number;
  // What the Compare view finds against this track; its offset in samples follows from `delay`.
  readonly match?: Omit<Match, "offset">;
  readonly delay?: number; // Seconds.
  // The period a trigger on this track, as this instance's, holds still at; the tone's period
  // when not given (the fixture's Single draws the tone).
  readonly triggerPeriod?: number;
})[] = [
  {
    id: 1,
    name: "Kick",
    colour: 0xe0533d,
    own: true,
    sample: kick,
  },
  {
    id: 2,
    name: "Bass",
    colour: 0x4f8fe6,
    own: false,
    sample: (time) =>
      0.45 *
      (1 - 0.8 * decaying(time, beatSeconds, 6)) *
      Math.sin(2 * Math.PI * 55 * time),
  },
  {
    id: 3,
    name: "",
    colour: null,
    own: false,
    sample: (time) =>
      0.35 *
      decaying(time, beatSeconds / 2, 40) *
      Math.sin(2 * Math.PI * 6100 * time) *
      Math.sin(2 * Math.PI * 9300 * time),
  },
  {
    id: 4,
    name: "Kick 2",
    colour: 0xe8a35a,
    own: false,
    sample: (time) => -0.8 * kick(time - kickMicDelay),
    fixed: (time) => 0.8 * kick(time),
    match: {
      correlation: -0.93,
      related: true,
      inverted: true,
    },
    delay: kickMicDelay,
  },
];

// A fifth track, for groups of five or more: a far microphone on the hi-hats, whose short hits
// arrive 7 ms late and so never sound together with the kick's as they are: no correlation, and
// still a match at that offset.
const farHatDelay = 0.007;
const farHat: (typeof mockTracks)[number] = {
  id: 5,
  name: "Hat far",
  colour: 0x58b8a8,
  own: false,
  sample: (time) =>
    0.3 *
    decaying(time - farHatDelay, beatSeconds / 2, 900) *
    Math.sin(2 * Math.PI * 7300 * time),
  match: {
    correlation: Number.NaN,
    related: true,
    inverted: false,
  },
  delay: farHatDelay,
};

// A second instance on the bass's track, after an effect there (MockOptions.bassAfter): the host
// gives it the track's name and colour, and the engine numbers the two.
const bassAfter: (typeof mockTracks)[number] = {
  id: 6,
  name: "Bass",
  colour: 0x4f8fe6,
  own: false,
  sample: (time) =>
    0.3 *
    (1 - 0.8 * decaying(time, beatSeconds, 6)) *
    Math.tanh(3 * Math.sin(2 * Math.PI * 55 * time)),
};

// What ownTrack would give with no track this instance's: the constructor always lists one, and
// removeTrack keeps it, so only the type needs it.
const noTrack: (typeof mockTracks)[number] = {
  id: 0,
  name: "",
  colour: null,
  own: true,
  sample: () => 0,
};

// A summing gain in dB from the sum's energy and the tracks' energies added, raw as the engine's
// summingGain sends it: -Infinity when the sum cancels exactly, NaN when the tracks are silent.
// The gain floor is the formatter's.
export function mockSummingGain(
  sumEnergy: number,
  partsEnergy: number,
): number {
  return partsEnergy > 0
    ? 10 * Math.log10(sumEnergy / partsEnergy)
    : Number.NaN;
}

export interface MockOptions {
  // Seconds since start; real time by default.
  readonly now?: () => number;
  // Runs work asynchronously, like a message from another process.
  readonly schedule?: (work: () => void) => void;
  // The host's sample rate; mockSampleRate by default.
  readonly sampleRate?: number;
  // Settings the instance starts with in place of the defaults, as a project restores them. Each is
  // one the engine accepts: mockOptionsFromQuery passes only those. None by default.
  readonly settings?: Readonly<Partial<Record<SettingName, SettingValue>>>;
  // Whether the mock stops sending frames while the page is out of view: scrolled away in a frame,
  // or its frame hidden. The draw loop draws only on arriving frames, so the page then does no
  // work. Browsers leave a same-origin frame's animation frames running out of view (Chromium) or
  // hidden (Chromium, WebKit). Off by default; the browser's own page turns it on.
  readonly pauseOutOfView?: boolean;
  // The track's channels: 1 for a mono track, whose R repeats L and which shows L alone.
  readonly inputChannels?: 1 | 2;
  // Samples of this track that are not finite (NaN or infinite) in what each frame measures, as
  // from a broken plugin upstream; none by default.
  readonly brokenSamples?: number;
  // The longest Seconds span the capture keeps, as after a host changed the sample rate while
  // processing: a longer span shows this much, limited, as the engine sends it. Unlimited by
  // default.
  readonly keptSeconds?: number;
  // Whether the host has reported a tempo, as an instance it has not played through yet has not:
  // Beats frames then say so and hold nothing, until reportTempo(). Reported by default.
  readonly hostTempo?: boolean;
  // The host's bar, in quarter notes: 6 for 6/4. mockBarQuarterNotes (4/4) by default.
  readonly barQuarterNotes?: number;
  // Whether the editor draws the traces itself (macOS), as its snapshots then say; not by
  // default, as on Windows.
  readonly nativeTraces?: boolean;
  // Whether the diagnostic switch is on, as its snapshots then say.
  readonly frameBarcode?: boolean;
  // What the editor says of itself in reply to hello: the version and whether there is a contact
  // page. A preview version with a vendor's site by default; false sends nothing, as a page that
  // has not heard yet.
  readonly about?: Omit<AboutMessage, "type"> | false;
  // The song's instances in place of mockTracks (mock-song.ts): which one this instance is, which
  // others it shows, and what Compare finds against it. With a scene, trackCount, bassAfter and
  // tracksBefore do nothing; names still apply. None by default.
  readonly scene?: MockScene;
  // The instances in the host: mockTracks, then the far hi-hat microphone, then plain sines.
  // mockTracks' four by default.
  readonly trackCount?: number;
  // A second instance on the bass's track, as when one sits before an effect and one after: the
  // last track. Off by default.
  readonly bassAfter?: boolean;
  // How many of the other tracks the host lists before this one, as when this track is
  // not the project's first: the engine sends the lanes in the host's order. None by default.
  readonly tracksBefore?: number;
  // Names the host gives tracks in place of the mock's, by lane id, as for a track with a long
  // name. None by default.
  readonly names?: Readonly<Record<number, string>>;
  // Whether this instance's Multi shows the other tracks from the start, as when the user ticked
  // each (the first of them, as many as Multi shows): true by default. False is a new instance,
  // which shows its own track alone.
  readonly othersShown?: boolean;
}

// The host's tracks: mockTracks, the far hi-hat, then unnamed sines, one octave step apart, as
// many as asked.
function tracksOf(count: number): typeof mockTracks {
  return Array.from(
    { length: Math.max(1, count) },
    (_, index) =>
      mockTracks[index] ??
      (index === mockTracks.length ? farHat : undefined) ?? {
        id: index + 1,
        name: "",
        colour: null,
        own: false,
        sample: (time: number) =>
          0.5 * Math.sin(2 * Math.PI * 110 * (index - 2) * time),
      },
  );
}

export class MockTransport implements Transport {
  private messageHandler: ((message: ControlMessage) => void) | undefined;
  private frameHandler: ((frame: ArrayBuffer) => void) | undefined;
  private readonly settings = defaultSettingValues();
  private readonly now: () => number;
  private readonly schedule: (work: () => void) => void;
  private columns = 0;
  private frozenAt: number | undefined;
  // The part of the span on screen; only that part is synthesised.
  private view = { start: 0, end: 1 };
  private laneSet = 0;
  private lanesKey = "";
  // The other tracks Multi shows, by id, and whether Compare's sum previews the fix. The
  // selection outlives the page, as the engine keeps it with the instance.
  private shown: readonly number[] = [];
  private tracksKey = "";
  private previewFix = false;
  // Whether the page is in view, as an IntersectionObserver last said; in view until it says
  // otherwise. A request for a frame made out of view waits in `held` until the page is back.
  private inView = true;
  private held = false;
  private readonly sampleRate: number;
  private inputChannels: 1 | 2;
  private readonly brokenSamples: number;
  private tempoKnown: boolean;
  private readonly barQuarterNotes: number;
  private readonly keptSeconds: number;
  private readonly nativeTraces: boolean;
  private readonly frameBarcode: boolean;
  private readonly about: Omit<AboutMessage, "type"> | false;
  private tracks: typeof mockTracks;
  // The song's scene the mock plays, if any (MockOptions.scene).
  readonly scene: MockScene | undefined;
  // How far back the frozen view is panned, within its reach (see frame panReach).
  private panSeconds = 0;
  // The last live Trigger or Free window before a freeze (none when frozen in Beats mode), whether
  // it ran free, and its trigger point, from which a frozen view is placed as the engine places it
  // (see frozenWindow).
  private lastLive:
    | {
        readonly start: number;
        readonly span: number;
        readonly free: boolean;
        readonly zero: number;
      }
    | undefined;

  constructor(options: MockOptions = {}) {
    const start = performance.now();
    this.now = options.now ?? (() => (performance.now() - start) / 1000);
    this.schedule = options.schedule ?? ((work) => setTimeout(work, 0));
    this.sampleRate = options.sampleRate ?? mockSampleRate;
    this.inputChannels = options.inputChannels ?? 2;
    this.brokenSamples = options.brokenSamples ?? 0;
    this.keptSeconds = options.keptSeconds ?? Infinity;
    this.tempoKnown = options.hostTempo ?? true;
    this.barQuarterNotes = options.barQuarterNotes ?? mockBarQuarterNotes;
    this.nativeTraces = options.nativeTraces ?? false;
    this.frameBarcode = options.frameBarcode ?? false;
    this.about = options.about ?? { version: "preview", contact: true };
    if (
      options.pauseOutOfView === true &&
      typeof IntersectionObserver !== "undefined"
    ) {
      // The implicit root: the top-level viewport, through any frames the page is in.
      new IntersectionObserver((entries) => {
        const latest = entries.at(-1);
        if (latest !== undefined) {
          this.setInView(latest.isIntersecting);
        }
      }).observe(document.documentElement);
    }
    Object.assign(this.settings, options.settings);
    this.scene = options.scene;
    const named = <Track extends { id: number; name: string }>(
      track: Track,
    ): Track => ({ ...track, name: options.names?.[track.id] ?? track.name });
    if (options.scene !== undefined) {
      // The song in Live's order, this instance and the others as the scene says.
      const scene: {
        own: number;
        shown: readonly number[];
        related: Readonly<Record<number, Omit<Match, "offset">>>;
      } = mockScenes[options.scene];
      this.tracks = songTracks.map((track) =>
        named({
          ...track,
          own: track.id === scene.own,
          ...(scene.related[track.id] === undefined
            ? {}
            : { match: scene.related[track.id] }),
        }),
      );
      if (options.othersShown !== false) {
        this.shown = scene.shown;
      }
      return;
    }
    const group = [
      ...tracksOf(options.trackCount ?? mockTracks.length),
      ...(options.bassAfter === true ? [bassAfter] : []),
    ].map(named);
    const others = group.filter((track) => !track.own);
    const before = options.tracksBefore ?? 0;
    this.tracks = [
      ...others.slice(0, before),
      ...group.filter((track) => track.own),
      ...others.slice(before),
    ];
    if (options.othersShown !== false) {
      this.shown = this.tracks
        .filter((track) => !track.own)
        .slice(0, maxShownTracks - 1)
        .map((track) => track.id);
    }
  }

  // An instance added to the host, as when the user inserts the plugin on another track: listed
  // last, and not shown until ticked. Returns its lane id.
  addTrack(name: string): number {
    const id = Math.max(...this.tracks.map((track) => track.id)) + 1;
    this.tracks = [
      ...this.tracks,
      {
        id,
        name,
        colour: null,
        own: false,
        sample: (time: number) => 0.4 * Math.sin(2 * Math.PI * 330 * time),
      },
    ];
    this.sendLanes();
    return id;
  }

  // An instance removed from the host: it leaves the list, and the tracks shown.
  removeTrack(id: number): void {
    this.tracks = this.tracks.filter((track) => track.own || track.id !== id);
    this.shown = this.shown.filter((shown) => shown !== id);
    this.sendLanes();
  }

  onMessage(handler: (message: ControlMessage) => void): void {
    this.messageHandler = handler;
  }

  onFrame(handler: (frame: ArrayBuffer) => void): void {
    this.frameHandler = handler;
  }

  send(message: ControlMessage): void {
    this.schedule(() => {
      this.receive(message);
    });
  }

  requestFrame(): void {
    if (!this.inView) {
      this.held = true;
      return;
    }
    this.schedule(() => {
      this.sendFrame();
    });
  }

  // The page came into view or left it; a request held while out of view is answered on return.
  setInView(inView: boolean): void {
    this.inView = inView;
    if (inView && this.held) {
      this.held = false;
      this.requestFrame();
    }
  }

  private reply(message: ControlMessage): void {
    this.messageHandler?.(message);
  }

  // The snapshot the engine would send now; tests extend it (native traces) and deliver it.
  lastSnapshot(): ControlMessage {
    return {
      type: "snapshot",
      protocolVersion,
      settings: { ...this.settings },
      sampleRate: this.sampleRate,
      inputChannels: this.inputChannels,
      ...(this.nativeTraces
        ? { nativeTraces: true, nativeGraphicsLost: false }
        : {}),
      ...(this.frameBarcode ? { frameBarcode: true } : {}),
    };
  }

  private receive(message: ControlMessage): void {
    switch (message.type) {
      case "hello":
        // The editor's own reply comes first, as in the plugin. The mock opens nothing on contact.
        if (this.about !== false) {
          this.reply({ type: "about", ...this.about });
        }
        this.setViewport(message);
        this.reply(this.lastSnapshot());
        this.lanesKey = "";
        this.tracksKey = "";
        this.sendLanes();
        break;
      case "setSetting":
        this.setSetting(message["name"], message["value"]);
        break;
      case "viewport":
        this.setViewport(message);
        break;
      case "freeze":
        if (message["frozen"] !== true) {
          this.frozenAt = undefined;
          this.lastLive = undefined;
        } else if (this.frozenAt === undefined) {
          this.frozenAt = this.now();
          const span = this.secondsSpan();
          this.lastLive =
            this.setting("timeBase") === "beats"
              ? undefined
              : {
                  start: this.liveStart(this.frozenAt, span),
                  span,
                  free: this.freeRunning(),
                  zero: this.triggerTime(this.frozenAt, span),
                };
        }
        this.panSeconds = 0;
        break;
      case "pan": {
        const seconds = message["seconds"];
        if (typeof seconds === "number" && Number.isFinite(seconds)) {
          this.panSeconds = clampPan(seconds, this.panReach());
        }
        break;
      }
      case "view": {
        const start = message["start"];
        const end = message["end"];
        if (
          typeof start === "number" &&
          typeof end === "number" &&
          start >= 0 &&
          end <= 1 &&
          end > start
        ) {
          this.view = { start, end };
        }
        break;
      }
      case "showTracks": {
        const ids = message["ids"];
        if (Array.isArray(ids)) {
          // As the engine keeps them: the other tracks there are, as many as Multi shows.
          this.shown = this.tracks
            .filter((track) => !track.own && ids.includes(track.id))
            .slice(0, maxShownTracks - 1)
            .map((track) => track.id);
          this.sendLanes();
        }
        break;
      }
      case "previewFix":
        this.previewFix = message["on"] === true;
        break;
      default:
        break;
    }
  }

  private setSetting(name: unknown, value: unknown): void {
    if (!isSettingName(name)) {
      return;
    }
    if (isValidSettingValue(name, value)) {
      this.settings[name] = value;
    }
    this.reply({ type: "stateChanged", name, value: this.settings[name] });
    this.sendLanes();
  }

  // What the engine says of this track's broken samples: how many its readouts measured
  // around, and its lane and, in Compare, the sum's, as holding some; in Single, bit 0.
  private invalidFields(
    multi: boolean,
    comparing: boolean,
  ): { invalidSamples: number; invalidLanes: number } {
    if (this.brokenSamples === 0) {
      return { invalidSamples: 0, invalidLanes: 0 };
    }
    const tracks = this.shownTracks();
    const own = tracks.findIndex((track) => track.own);
    const lanes = multi ? 2 ** own + (comparing ? 2 ** tracks.length : 0) : 1;
    return { invalidSamples: this.brokenSamples, invalidLanes: lanes };
  }

  // This instance's track: the fixture's kick, or the scene's own.
  private ownTrack(): (typeof mockTracks)[number] {
    return this.tracks.find((track) => track.own) ?? noTrack;
  }

  // The views of this track's channels: the fixture's tone (viewSample), or in a scene this track's
  // own, which is mono, so L, R and M are the track and S is silent. Chosen once a frame: the frame
  // calls it for every sample.
  private channelSampler(): typeof viewSample {
    if (this.scene === undefined) {
      return viewSample;
    }
    const own = this.ownTrack().sample;
    return (view, time) => (view === ChannelView.side ? 0 : own(time));
  }

  // The tracks Multi shows, in the host's order: this one and the others ticked.
  private shownTracks(): typeof mockTracks {
    return this.tracks.filter(
      (track) => track.own || this.shown.includes(track.id),
    );
  }

  // The tracks Compare takes: every track shown, when it is on show (in Multi, as the engine
  // decides it) and another track is shown with this one.
  private comparedTracks(): typeof mockTracks {
    const shown = this.shownTracks();
    return this.setting("displayMode") === "multi" &&
      this.setting("compare") === "on" &&
      shown.length > 1
      ? shown
      : [];
  }

  // The list of every instance, and the lanes of those shown, each sent when it changes.
  private sendLanes(): void {
    // As the engine numbers them: the instances that share a track's name, in order, when there
    // are several, counting those not shown.
    const labels = this.tracks.map(({ id, name, colour, own }, _, tracks) => {
      const onItsTrack = tracks.filter(
        (track) => name !== "" && track.name === name,
      );
      return {
        id,
        name,
        colour,
        own,
        instance:
          onItsTrack.length > 1
            ? onItsTrack.findIndex((track) => track.id === id) + 1
            : 0,
      };
    });
    const shown = (id: number) =>
      this.shownTracks().some((track) => track.id === id);
    const tracks = labels.map((label) => ({
      ...label,
      shown: shown(label.id),
    }));
    const tracksKey = JSON.stringify(tracks);
    if (tracksKey !== this.tracksKey) {
      this.tracksKey = tracksKey;
      this.reply({ type: "tracks", tracks });
    }
    const lanes = labels.filter((label) => shown(label.id));
    const key = JSON.stringify(lanes);
    if (key === this.lanesKey) {
      return;
    }
    this.lanesKey = key;
    this.reply({ type: "lanes", laneSet: ++this.laneSet, lanes });
  }

  private setViewport(message: ControlMessage): void {
    const width = message["viewWidth"];
    const ratio = message["pixelRatio"];
    if (
      typeof width === "number" &&
      typeof ratio === "number" &&
      width > 0 &&
      ratio > 0
    ) {
      this.columns = Math.max(1, Math.round(width * ratio));
    }
  }

  private setting(name: SettingName): SettingValue {
    return this.settings[name];
  }

  // The trigger point of a live triggered window of `span` at `time`: the last period
  // boundary a span back.
  private triggerTime(time: number, span: number): number {
    const period = this.ownTrack().triggerPeriod ?? 1 / mockFundamental;
    return Math.floor((time - span) / period) * period;
  }

  // Whether the window runs free, as the engine decides (FreeRunning.h): the Free time base.
  private freeRunning(): boolean {
    return this.setting("timeBase") === "free";
  }

  // The span setting of the time base: Free's or Trigger's.
  private spanSetting(): number {
    return this.setting(
      this.freeRunning() ? "freeSpan" : "triggerSpan",
    ) as number;
  }

  // Where the trigger point sits across the span: the Position setting.
  private position(): number {
    return this.setting("triggerPosition") as number;
  }

  // Where a live Seconds window of `span` at `time` starts: triggered spans the Position's part
  // of the span before a period boundary, free-running spans ending now.
  private liveStart(time: number, span: number): number {
    return this.freeRunning()
      ? time - span
      : this.triggerTime(time, span) - this.position() * span;
  }

  // A frozen Trigger or Free view, placed as the engine places it (WindowPlacement): the last live
  // window's trigger point stays put, where the Position puts it unless too little is held after
  // it, or its right edge when either window runs free (the newest audio held when there was no
  // live window); the view pans back from there to the oldest of the frozenHoldSeconds of audio
  // held. `zero` is where its time counts from: the trigger point, NaN running free.
  private frozenWindow(span: number): {
    start: number;
    reach: number;
    placed: number;
    zero: number;
  } {
    const frozenAt = this.frozenAt ?? 0;
    const free = this.freeRunning();
    const live = this.lastLive;
    const fromEdge = live === undefined || free || live.free;
    const anchor =
      live === undefined
        ? frozenAt
        : fromEdge
          ? live.start + live.span
          : live.zero;
    const offset = fromEdge ? span : this.position() * span;
    const earliest = frozenAt - frozenHoldSeconds;
    const latest = Math.max(earliest, frozenAt - span);
    const placed = Math.min(latest, Math.max(earliest, anchor - offset));
    return {
      start: Math.min(latest, Math.max(earliest, placed - this.panSeconds)),
      reach: Math.max(0, placed - earliest),
      placed,
      zero: free
        ? Number.NaN
        : fromEdge
          ? placed + this.position() * span
          : anchor,
    };
  }

  // Where time zero sits across a Trigger frame's unpanned span, as the engine sends it; undefined
  // running free or in Beats.
  private triggerPositionOf(span: number, synced: boolean): number | undefined {
    if (synced || this.freeRunning()) {
      return undefined;
    }
    if (this.frozenAt === undefined) {
      return this.position();
    }
    const { placed, zero } = this.frozenWindow(span);
    return (zero - placed) / span;
  }

  // The Seconds span shown: the setting, or what the capture keeps of it.
  private secondsSpan(): number {
    return Math.min(this.spanSetting(), this.keptSeconds);
  }

  private panReach(): number {
    if (this.frozenAt === undefined || this.setting("timeBase") === "beats") {
      return 0;
    }
    return this.frozenWindow(this.secondsSpan()).reach;
  }

  // The host reports its tempo, as when it first plays the instance through.
  reportTempo(): void {
    this.tempoKnown = true;
  }

  // The host changes the track's channels with the editor open. As in the engine, frames follow
  // at once; the snapshot that reports the new count comes at the next sync, here only when
  // `snapshot` is set, so a test can tell what follows the frames from what follows snapshots.
  changeChannels(channels: 1 | 2, snapshot = false): void {
    this.inputChannels = channels;
    if (snapshot) {
      this.reply({
        type: "snapshot",
        protocolVersion,
        settings: { ...this.settings },
        sampleRate: this.sampleRate,
        inputChannels: this.inputChannels,
      });
    }
  }

  // The views drawn in Single: those asked for, or L alone on a mono track.
  private drawnViews(): ViewName[] {
    const names =
      this.inputChannels === 1
        ? ["left"]
        : (this.setting("channelViews") as readonly string[]);
    return viewOrder.filter((name) => names.includes(name));
  }

  // What the engine's readouts measure, or its trigger reads (`setting` names the source): in
  // Single the source when it is drawn, else the first view drawn; in Multi this track's lane
  // channel, L on a mono track.
  private drawnChoice(
    setting: "readoutSource" | "triggerSource",
    multi: boolean,
  ): ChannelView {
    if (multi) {
      return this.inputChannels === 1
        ? ChannelView.left
        : ChannelView[this.setting("laneChannel") as ViewName];
    }
    const drawn = this.drawnViews();
    const source = this.setting(setting) as ViewName;
    return ChannelView[drawn.includes(source) ? source : (drawn[0] ?? "left")];
  }

  private sendFrame(): void {
    if (this.columns === 0) {
      return;
    }
    const multi = this.setting("displayMode") !== "single";
    if (this.setting("timeBase") === "beats" && !this.tempoKnown) {
      this.frameHandler?.(
        encodeFrame({
          mode: FrameMode.raw,
          triggered: false,
          frozen: this.frozenAt !== undefined,
          freeRunning: false,
          synced: true,
          noTempo: true,
          pointCount: 0,
          startFraction: 0,
          peak: Number.NaN,
          rms: Number.NaN,
          truePeak: Number.NaN,
          dcOffset: Number.NaN,
          loudness: Number.NaN,
          correlation: Number.NaN,
          sampleRate: this.sampleRate,
          views: new Map(),
          laneSet: multi ? this.laneSet : 0,
          readoutView: this.drawnChoice("readoutSource", multi),
          triggerView: this.drawnChoice("triggerSource", multi),
        }),
      );
      return;
    }
    // A pan keeps within the reach, which shrinks when the span grows.
    this.panSeconds = clampPan(this.panSeconds, this.panReach());
    const time = this.frozenAt ?? this.now();
    const synced = this.setting("timeBase") === "beats";
    let span = this.spanSetting();
    let timeOf: (fraction: number) => number;
    let cursor: number | undefined;
    let cycleStart = 0;
    let spanQuarterNotes = 0;
    // Where a live window starts, in seconds, for a free-running frame's grid column.
    let windowStart: number | undefined;
    const freeRunning = !synced && this.freeRunning();
    const limited = !synced && span > this.keptSeconds;
    if (limited) {
      span = this.keptSeconds;
    }
    if (synced) {
      // A transport playing at the mock tempo since start-up.
      const name = this.setting("beatSpan") as keyof typeof BeatSpan;
      spanQuarterNotes = beatSpanQuarterNotes(
        BeatSpan[name],
        this.barQuarterNotes,
      );
      const secondsPerQuarterNote = 60 / mockTempo;
      span = spanQuarterNotes * secondsPerQuarterNote;
      const playhead = time / secondsPerQuarterNote;
      cycleStart = Math.floor(playhead / spanQuarterNotes) * spanQuarterNotes;
      const phase = (playhead - cycleStart) / spanQuarterNotes;
      const cycleTime = cycleStart * secondsPerQuarterNote;
      cursor = phase;
      timeOf = (fraction) =>
        (fraction < phase ? cycleTime : cycleTime - span) + fraction * span;
    } else {
      const start =
        this.frozenAt !== undefined
          ? this.frozenWindow(span).start
          : this.liveStart(time, span);
      windowStart = this.frozenAt === undefined ? start : undefined;
      timeOf = (fraction) => start + fraction * span;
    }

    const visibleWidth = this.view.end - this.view.start;
    const sampleCount = Math.max(
      1,
      Math.round(span * visibleWidth * this.sampleRate),
    );
    const sampleTime = (sample: number) =>
      timeOf(this.view.start + (sample / sampleCount) * visibleWidth);
    const minMax = sampleCount > this.columns;
    const pointsPerSample = minMax
      ? 1
      : rawPointsPerSample(sampleCount, this.columns);
    const pointCount = minMax
      ? this.columns
      : (sampleCount - 1) * pointsPerSample + 1;
    const samplesPerPoint = sampleCount / pointCount;
    const points = (signalAt: (time: number) => number): Float32Array => {
      const values = new Float32Array(minMax ? pointCount * 2 : pointCount);
      for (let point = 0; point < pointCount; point++) {
        if (!minMax) {
          values[point] = signalAt(sampleTime(point / pointsPerSample));
          continue;
        }
        let low = Infinity;
        let high = -Infinity;
        let lowAt = 0;
        let highAt = 0;
        const first = Math.floor(point * samplesPerPoint);
        const last = Math.floor((point + 1) * samplesPerPoint);
        // Long spans: sample each column sparsely, enough for a mock.
        const stride = Math.max(1, Math.floor((last - first) / 64));
        for (let sample = first; sample < last; sample += stride) {
          const value = signalAt(sampleTime(sample));
          if (value < low) {
            low = value;
            lowAt = sample;
          }
          if (value > high) {
            high = value;
            highAt = sample;
          }
        }
        // As the engine does (ColumnPeaks): the wave within a sample of the extreme samples,
        // here the signal itself, 16 points a sample.
        for (let step = -16; step <= 16; step++) {
          high = Math.max(high, signalAt(sampleTime(highAt + step / 16)));
          low = Math.min(low, signalAt(sampleTime(lowAt + step / 16)));
        }
        values[point * 2] = low;
        values[point * 2 + 1] = high;
      }
      return values;
    };

    // The multi-track view draws the tracks shown; readouts measure this one. The Compare view
    // adds their sum or difference.
    const compared = this.comparedTracks();
    const views = new Map<ChannelView, Float32Array>();
    const lanes: Float32Array[] = [];
    // The readouts measure what the engine's do, whatever the trigger source.
    const mono = this.inputChannels === 1;
    const channelSample = this.channelSampler();
    const source = this.drawnChoice("readoutSource", multi);
    let readoutSignal = (time: number) => channelSample(source, time, mono);
    let comparison: FrameContent["comparison"];
    // The last lane as the settings ask: the shown tracks' sum, or this track minus the others,
    // each lined up with this one first while Align is on.
    const showsDifference =
      compared.length > 0 && this.setting("compareLane") === "difference";
    const aligning = showsDifference && this.setting("align") === "on";
    // A track as Align lines it up, as the engine does: read its delay later, and with its flip
    // taken out (its level stays); a track with no match stays as recorded.
    const lanedUp = (track: (typeof mockTracks)[number]) => {
      const match = track.match;
      if (!aligning || match?.related !== true) {
        return track.sample;
      }
      const sign = match.inverted ? -1 : 1;
      const delay = track.delay ?? 0;
      return (time: number) => sign * track.sample(time + delay);
    };
    if (multi) {
      for (const track of this.shownTracks()) {
        lanes.push(points(lanedUp(track)));
      }
      readoutSignal = this.ownTrack().sample;
    }
    if (compared.length > 0) {
      const sum = (fix: boolean) => (time: number) =>
        compared.reduce(
          (total, track) =>
            total + (fix ? (track.fixed ?? track.sample) : track.sample)(time),
          0,
        );
      const difference = (time: number) =>
        compared.reduce(
          (total, track) => total + (track.own ? 1 : -1) * lanedUp(track)(time),
          0,
        );
      lanes.push(points(showsDifference ? difference : sum(this.previewFix)));
      // Summing gains over the window, from a few thousand samples.
      const gain = (fix: boolean) => {
        let together = 0;
        let apart = 0;
        const stride = Math.max(1, Math.floor(sampleCount / 4096));
        for (let sample = 0; sample < sampleCount; sample += stride) {
          const time = sampleTime(sample);
          together += sum(fix)(time) ** 2;
          for (const track of compared) {
            apart +=
              (fix ? (track.fixed ?? track.sample) : track.sample)(time) ** 2;
          }
        }
        return mockSummingGain(together, apart);
      };
      // The difference's level against this track's, over the window: its null depth.
      const ownSample = this.ownTrack().sample;
      const depth = () => {
        let left = 0;
        let own = 0;
        const stride = Math.max(1, Math.floor(sampleCount / 4096));
        for (let sample = 0; sample < sampleCount; sample += stride) {
          const time = sampleTime(sample);
          left += difference(time) ** 2;
          own += ownSample(time) ** 2;
        }
        return compared.length < 2 ? Number.NaN : mockSummingGain(left, own);
      };
      comparison = {
        lane: showsDifference ? CompareLane.difference : CompareLane.sum,
        sumGain: showsDifference ? Number.NaN : gain(false),
        fixedGain: showsDifference ? Number.NaN : gain(true),
        nullDepth: showsDifference ? depth() : Number.NaN,
        matches: this.shownTracks().map((track) =>
          track.own
            ? noMatch
            : track.match === undefined
              ? unrelated
              : {
                  ...track.match,
                  offset: Math.round((track.delay ?? 0) * this.sampleRate),
                },
        ),
      };
    } else if (!multi) {
      const names: readonly string[] = this.drawnViews();
      for (const [name, view] of Object.entries(ChannelView)) {
        if (names.includes(name)) {
          views.set(
            view,
            points((time) => channelSample(view, time, mono)),
          );
        }
      }
    }

    // The Meter's readouts over the visible samples, a few thousand of them: plain computations,
    // enough for the page. The true peak reads the signal between samples too, so it differs from
    // the peak as the engine's does; the loudness has no K-weighting; Left and Right are this
    // track's (in Multi, its lane signal in both).
    let sumOfSquares = 0;
    let sum = 0;
    let peak = 0;
    let truePeak = 0;
    let leftSquares = 0;
    let rightSquares = 0;
    let products = 0;
    const readoutStride = Math.max(1, Math.floor(sampleCount / 4096));
    let readoutSamples = 0;
    const leftOf = multi
      ? readoutSignal
      : (time: number) => channelSample(ChannelView.left, time, mono);
    const rightOf = multi
      ? readoutSignal
      : (time: number) => channelSample(ChannelView.right, time, mono);
    for (let sample = 0; sample < sampleCount; sample += readoutStride) {
      const value = readoutSignal(sampleTime(sample));
      sumOfSquares += value * value;
      sum += value;
      peak = Math.max(peak, Math.abs(value));
      // Between this point and the next the peak reads, at eight more.
      for (let point = 1; point < 8; point++) {
        const between = readoutSignal(
          sampleTime(sample + (point * readoutStride) / 8),
        );
        truePeak = Math.max(truePeak, Math.abs(between));
      }
      const left = leftOf(sampleTime(sample));
      const right = rightOf(sampleTime(sample));
      leftSquares += left * left;
      rightSquares += right * right;
      products += left * right;
      readoutSamples++;
    }
    const measured = readoutSamples > 0;
    const metered = measured && this.setting("meter") === "on";
    const seconds = sampleCount / this.sampleRate;
    const power = (leftSquares + (mono ? 0 : rightSquares)) / readoutSamples;

    this.frameHandler?.(
      encodeFrame({
        mode: minMax ? FrameMode.minMax : FrameMode.raw,
        triggered: !freeRunning && !synced,
        frozen: this.frozenAt !== undefined,
        panReach: this.panReach(),
        sampleRate: this.sampleRate,
        freeRunning,
        synced,
        limited,
        // As the engine says it: live, free-running and in columns, the index of the frame's first
        // column on a grid of columns this wide from time zero.
        gridColumn:
          freeRunning && minMax && windowStart !== undefined
            ? Math.max(
                0,
                Math.floor(
                  (windowStart * this.columns) / (span * visibleWidth),
                ),
              )
            : undefined,
        spanSeconds: synced ? 0 : span,
        triggerPosition: this.triggerPositionOf(span, synced),
        cursor,
        cycleStart,
        cycleSeconds: (cycleStart * 60) / mockTempo,
        spanQuarterNotes,
        barQuarterNotes: synced ? this.barQuarterNotes : 0,
        viewStart: this.view.start,
        viewEnd: this.view.end,
        // As the engine places a free-running window (FreeRunning.h), its part on screen is
        // exactly the samples there.
        visibleSamples: sampleCount,
        pointsPerSample,
        pointCount,
        startFraction: 0,
        peak: measured ? peak : Number.NaN,
        rms: measured ? Math.sqrt(sumOfSquares / readoutSamples) : Number.NaN,
        // As the engine: the four below only while the Meter is on, when the page shows them.
        truePeak: metered ? Math.max(peak, truePeak) : Number.NaN,
        dcOffset:
          metered && seconds >= dcOffsetMinimumSeconds
            ? sum / readoutSamples
            : Number.NaN,
        loudness:
          metered && seconds >= loudnessBlockSeconds && power > 0
            ? loudnessOffsetLufs + 10 * Math.log10(power)
            : Number.NaN,
        correlation:
          metered && !mono && leftSquares > 0 && rightSquares > 0
            ? products / Math.sqrt(leftSquares * rightSquares)
            : Number.NaN,
        views,
        lanes,
        laneSet: multi ? this.laneSet : 0,
        readoutView: source,
        triggerView: this.drawnChoice("triggerSource", multi),
        ...this.invalidFields(multi, comparison !== undefined),
        ...(comparison === undefined ? {} : { comparison }),
      }),
    );
  }
}
