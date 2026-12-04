// Hand-written WebGL2 renderer for the traces. Grid, labels and controls are DOM.
//
// The trace is drawn on the GPU from the frame's values as they arrived, uploaded as a buffer:
// one instance per min/max column or raw point, covering that point's piece of the trace (the
// band to the next point, the lines joining their maxes and their mins, and beside a missing
// point its vertical line from min to max), each part a quad of its own. Each pixel measures its
// distance to its part and writes how much of it the line covers into the trace's channel of its group's offscreen target, keeping the larger where
// pieces overlap, which is the coverage of the whole trace; one pass then layers the traces over
// the screen. Edges are smooth at any slope, and a translucent trace (an overlaid one sharing its lane)
// blends once, as a group with an opacity is composited. The CPU builds no vertices, so the cost of a frame hardly depends on its
// size.
import {
  FrameMode,
  TraceShape,
  type ChannelView,
  ViewLayout,
} from "../../../protocol/src/enums.ts";
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import {
  barcodeDataBits,
  barcodeTicksPerMillisecond,
  differenceSharedStrength,
  filledAreaLineHalf,
  highlightOthersAlpha,
  overlaidTraceAlpha,
  previousCycleAlpha,
  sampleDotRadius,
  sampleDotSpacing,
  waitingAlpha,
} from "../../../protocol/src/limits.ts";
import { barcodeRow, barcodeStrip } from "./frame-barcode.ts";
import { fullView, type ViewWindow } from "../view/zoom.ts";
import type { FrameRenderer } from "./render-loop.ts";
import {
  cancellationBands,
  differenceAreas,
  differenceParts,
  type DifferencePart,
  type Lane,
  fullScale,
  traceLayering,
  traceLanes,
  coverageAttachments,
  coverageSlot,
  coverageTargets,
  playheadEdges,
  tracesPerPass,
} from "./trace-geometry.ts";

export type Rgba = readonly [number, number, number, number];

export interface TraceStyle {
  // Resolved at draw time, so colours can come from a stylesheet that loads after start-up.
  readonly colors: () => ReadonlyMap<ChannelView, Rgba>;
  // Multi-track frames: one colour per lane, in lane order.
  readonly laneColors: () => readonly Rgba[];
  // Which lane is this track's, and the colours of a difference's lane: what only the other
  // tracks cover (gained) and what only this one does (lost).
  readonly ownLane: () => number;
  readonly differenceColors: () => {
    readonly gained: Rgba;
    readonly lost: Rgba;
  };
  // A tempo-synced sweep's playhead.
  readonly sweepColors: () => {
    readonly cursor: Rgba;
  };
  // The screen behind this canvas, which dimmed traces move toward.
  readonly screenColor: () => Rgba;
  // Behind a Compare frame's sum lane, where the compared tracks cancel.
  readonly cancellationColor: () => Rgba;
  readonly lineWidthPixels: number;
  // The diagnostic switch: each picture carries the frame barcode.
  readonly frameBarcode?: () => boolean;
}

export interface TraceView {
  readonly verticalScaleDb: number;
  readonly layout: ViewLayout;
  // Each trace's wave as a line, or the area between it and zero.
  readonly traceShape: TraceShape;
  // Shows the trace as stale, e.g. while Normal mode waits for a trigger.
  readonly dim?: boolean;
  // The part of the frame on screen.
  readonly view?: ViewWindow;
  // The overlaid trace highlighted (FR-16.4), an index into the frame's lanes or views: drawn in
  // front, the others of its lane dimmed (traceLayering).
  readonly highlight?: number;
}

// Shared by the trace shaders, in device pixels from the canvas's bottom left. A block (a view
// or a lane) holds `count` points of `stride` values (min and max, or one sample). Point i sits at frame index i + offset (columns at their centres, raw points
// shifted by the frame's start fraction) of `positions`; the frame starts frameLeft screen widths
// from the screen's left and is frameScale screen widths wide, both worked out on the CPU in
// double, as a deep view's start in float would be off by several samples.
const traceCommon = `#version 300 es
precision highp float;
precision highp int;
uniform int count;
uniform int stride;
uniform float offset;
uniform float positions;
uniform float frameLeft;
uniform float frameScale;
uniform float center;
uniform float halfHeight;
uniform float scale;
uniform vec2 canvas;
uniform float lineHalf;
// A raw frame's samples are marked with a dot of this radius every dotEvery points from point 0;
// 0 marks none.
uniform int dotEvery;
uniform float dotRadius;
// 1 for a block that is an area, not a wave (a difference's gained and lost parts): where it is
// thinner than a pixel it covers that share of the pixel, so that a difference far too small to
// see is not drawn as a hairline at full strength. A wave keeps its line however flat it is.
uniform int thin;
// 1 for a trace drawn filled: the area between its wave and zero, clamped to zero at each pixel
// (a wave crossing zero between two points fills only up to the wave), with an edge as soft as
// lineHalf makes it and no line along it.
uniform int fill;
float pixelX(float index) {
  return (frameLeft + index / positions * frameScale) * canvas.x;
}
// A value's height, kept within 1e15 px of its lane by limiting the value before it is divided
// by the scale: a huge sample over a small scale would otherwise overflow, and GLSL promises
// nothing for Inf arithmetic. A line to 1e15 px is vertical to within 1e-9 px over the canvas.
float pixelY(float value) {
  float halfPixels = halfHeight * 0.5 * canvas.y;
  float limit = scale * 1e15 / halfPixels;
  return (center + 1.0) * 0.5 * canvas.y + clamp(value, -limit, limit) / scale * halfPixels;
}
// The rows a block may cover: its lane, widened by what a value on the lane's edge draws past it
// (its line's reach, lineHalf + 0.5, and a dot's radius where samples are dotted) and half a pixel
// more, since the cut below is a pixel's overlap with these rows, not a test on its centre. So a
// wave on the edge keeps its whole line, and a loud trace with the scale raised does not paint over
// the lanes beside it.
vec2 laneRows() {
  float margin = lineHalf + 1.0 + (dotEvery > 0 ? dotRadius : 0.0);
  return vec2((center - halfHeight + 1.0) * 0.5 * canvas.y - margin,
              (center + halfHeight + 1.0) * 0.5 * canvas.y + margin);
}
// A quad's height kept to the canvas and to the rows its pixels may cover partly, half a pixel past
// laneRows, so an area far past its lane costs nothing there.
float inLane(float y) {
  vec2 rows = laneRows();
  return clamp(y, max(rows.x - 0.5, 0.0), min(rows.y + 0.5, canvas.y));
}
// An end beyond the band moved back along the segment to the band's edge: the edge is its height
// exactly and only x is worked out, so the slope is kept.
vec2 clipped(vec2 a, vec2 b, float bottom, float top) {
  if (a.y > top) {
    return vec2(a.x + (top - a.y) / (b.y - a.y) * (b.x - a.x), top);
  }
  if (a.y < bottom) {
    return vec2(a.x + (bottom - a.y) / (b.y - a.y) * (b.x - a.x), bottom);
  }
  return a;
}
`;

// One instance per point: its piece of the trace, from its own point to the next, in up to five
// parts, each a quad of its own shaded only for its own distance: 0 the band between the two
// points, 1 and 2 the lines joining their maxes and their mins, 3 the point's own vertical line,
// 4 a dot marking a raw frame's sample.
// That line is drawn only beside a missing point: between two present ones it is the edge the
// two bands share, inside the trace, so the bands and the lines already give every pixel near it
// the same coverage. A part that does not apply collapses to a point. Quads reach pad from their
// lines: as far as coverage does (lineHalf + 0.5) and a quarter pixel more, so a pixel centre
// still covered stays inside where the rasterizer snaps corners to its grid (a sixty-fourth was
// too little for Chromium drawing without a GPU, which lost faint fringe pixels).
const traceVertexShader = `${traceCommon}
// The values of points i, i + 1 and i - 1, as their bits.
in uvec2 hereValues;
in uvec2 nextValues;
in uvec2 previousValues;
// A point's vertical range, unless it is missing: outside the block, or a value not finite (read
// from its bits, so no NaN comparison is involved).
bool point(bool inside, uvec2 bits, out float lo, out float hi) {
  lo = 0.0;
  hi = 0.0;
  if (!inside) {
    return false;
  }
  uint low = bits.x;
  uint high = stride == 2 ? bits.y : low;
  if ((low & 0x7f800000u) == 0x7f800000u || (high & 0x7f800000u) == 0x7f800000u) {
    return false;
  }
  lo = pixelY(uintBitsToFloat(low));
  hi = pixelY(uintBitsToFloat(high));
  return true;
}
// Points i and i + 1 (lo, hi), the part, and its line: the band's two x, a joining line's ends,
// or the vertical line's x.
flat out vec2 here;
flat out vec2 next;
flat out int part;
flat out vec4 line;
void main() {
  part = gl_VertexID / 6;
  int corner = gl_VertexID % 6;
  // Corners of two triangles (0, 1, 2) and (2, 1, 3): at the far end, on the upper side.
  bool far = corner == 2 || corner == 3 || corner == 5;
  bool upper = corner == 1 || corner == 4 || corner == 5;
  int i = gl_InstanceID;
  float pad = lineHalf + 0.75;
  float lo;
  float hi;
  bool present = point(true, hereValues, lo, hi);
  float lo2;
  float hi2;
  bool joined = point(i + 1 < count, nextValues, lo2, hi2);
  float loBefore;
  float hiBefore;
  bool before = point(i > 0, previousValues, loBefore, hiBefore);
  here = vec2(lo, hi);
  next = vec2(lo2, hi2);
  line = vec4(0.0);
  float xa = pixelX(float(i) + offset);
  float xb = joined ? pixelX(float(i + 1) + offset) : xa;
  vec2 c = vec2(0.0);
  if (part == 0 && present && joined) {
    // Half a pixel wider each side, so a pixel centre on a point lies inside the quad; filled, it
    // reaches to zero, and as far past the area as its soft edge.
    float zero = pixelY(0.0);
    float low = inLane(fill != 0 ? min(min(lo, lo2), zero) - pad : min(lo, lo2));
    float high = inLane(fill != 0 ? max(max(hi, hi2), zero) + pad : max(hi, hi2));
    c = vec2(far ? xb + 0.5 : xa - 0.5, upper ? high : low);
    line = vec4(xa, xb, 0.0, 0.0);
  } else if ((part == 1 || part == 2) && present && joined) {
    float bottom = -4.0 * canvas.y;
    float top = 5.0 * canvas.y;
    vec2 a = vec2(xa, part == 1 ? hi : lo);
    vec2 b = vec2(xb, part == 1 ? hi2 : lo2);
    // A line wholly beyond one side of the band is out of reach.
    if (!((a.y > top && b.y > top) || (a.y < bottom && b.y < bottom))) {
      vec2 a2 = clipped(a, b, bottom, top);
      vec2 b2 = clipped(b, a, bottom, top);
      vec2 along = b2 - a2;
      float run = length(along);
      vec2 direction = run > 0.0 ? along / run : vec2(1.0, 0.0);
      vec2 across = vec2(-direction.y, direction.x);
      // Not clamped to the canvas, which would bend the edge; the GPU clips it there.
      c = (far ? b2 + direction * pad : a2 - direction * pad) + (upper ? across : -across) * pad;
      line = vec4(a2, b2);
    }
  } else if (part == 3 && present && !(before && joined)) {
    // Filled, beside a gap the area ends in an edge from zero to the wave.
    if (fill != 0) {
      here = vec2(min(lo, pixelY(0.0)), max(hi, pixelY(0.0)));
    }
    float low = inLane(here.x - pad);
    float high = inLane(here.y + pad);
    c = vec2(far ? xa + pad : xa - pad, upper ? high : low);
    line = vec4(xa, 0.0, 0.0, 0.0);
  } else if (part == 4 && present && dotEvery > 0 && i % dotEvery == 0) {
    float reach = dotRadius + pad;
    c = vec2(far ? xa + reach : xa - reach, upper ? lo + reach : lo - reach);
    line = vec4(xa, lo, 0.0, 0.0);
  }
  gl_Position = vec4(c.x / canvas.x * 2.0 - 1.0, c.y / canvas.y * 2.0 - 1.0, 0.0, 1.0);
}`;

// The distance from the pixel's centre to its part: none inside the band, between the
// interpolated lines over the two points' own heights rather than the clipped lines; to the
// joining line; or to the vertical line from min to max. Coverage falls from 1 to 0 over the
// pixel either side of the line's edge; the colour mask lets it into the trace's own channel
// only, and the blending keeps the larger where parts and pieces overlap, which is the coverage
// of the whole trace.
const traceFragmentShader = `${traceCommon}
flat in vec2 here;
flat in vec2 next;
flat in int part;
flat in vec4 line;
out vec4 coverage;
float segment(vec2 p, vec2 a, vec2 b) {
  vec2 ab = b - a;
  float dd = dot(ab, ab);
  float t = dd > 0.0 ? clamp(dot(p - a, ab) / dd, 0.0, 1.0) : 0.0;
  return length(p - a - t * ab);
}
void main() {
  vec2 p = gl_FragCoord.xy;
  float d;
  if (part == 0) {
    // From the two x themselves: float subtraction is monotonic, so a pixel centre between them
    // has f within 0 and 1 exactly, and neighbouring bands meet with no gap and no overlap past
    // their points.
    float f = (p.x - line.x) / (line.y - line.x);
    if (!(f >= 0.0 && f <= 1.0)) {
      discard;
    }
    float bottom = mix(here.x, next.x, f);
    float top = mix(here.y, next.y, f);
    if (fill != 0) {
      // The area between the wave at this pixel and zero; outside it, the distance to it.
      float zero = pixelY(0.0);
      d = max(0.0, max(p.y - max(top, zero), min(bottom, zero) - p.y));
    } else {
      if (!(p.y >= bottom && p.y <= top)) {
        discard;
      }
      d = 0.0;
    }
  } else if (part == 3) {
    d = length(vec2(p.x - line.x, p.y - clamp(p.y, here.x, here.y)));
  } else if (part == 4) {
    d = max(0.0, length(p - line.xy) - dotRadius);
  } else {
    d = segment(p, line.xy, line.zw);
  }
  float covered = clamp(lineHalf + 0.5 - d, 0.0, 1.0);
  if (thin != 0) {
    // The block's height at this pixel, between its two points.
    float f = 0.0;
    if (part == 0) {
      f = clamp((p.x - line.x) / (line.y - line.x), 0.0, 1.0);
    } else if (part == 1 || part == 2) {
      float run = line.z - line.x;
      f = run != 0.0 ? clamp((p.x - line.x) / run, 0.0, 1.0) : 0.0;
    }
    float tall = part == 3 ? here.y - here.x : mix(here.y - here.x, next.y - next.x, f);
    covered *= clamp(tall, 0.0, 1.0);
  }
  // Kept to the lane's rows: the share of the pixel inside them.
  vec2 rows = laneRows();
  covered *= clamp(min(p.y + 0.5, rows.y) - max(p.y - 0.5, rows.x), 0.0, 1.0);
  if (covered <= 0.0) {
    discard;
  }
  coverage = vec4(covered);
}`;

// What is drawn from the audio (the traces and the shading), dimmed: its colour moved a share of
// the way from the screen's, its coverage kept, so a dimmed trace covers the grid under the canvas
// as a live one does and the grid shows unchanged where nothing is drawn. dimAll over the whole
// screen (Waiting), and dimKeep from pixel column dimFrom on (the previous cycle, right of a Beats
// playhead); 1 dims nothing. Pixel centres are half a pixel in, so a whole column dimFrom starts
// the dimming on that column, as the playhead's left edge does.
const dimming = `uniform highp float dimFrom;
uniform highp float dimKeep;
uniform highp float dimAll;
uniform highp vec3 screen;
vec3 dimmed(vec3 colour) {
  float keep = dimAll * (gl_FragCoord.x >= dimFrom ? dimKeep : 1.0);
  return screen + keep * (colour - screen);
}`;

// One triangle over the whole screen.
const compositeVertexShader = `#version 300 es
void main() {
  vec2 corner = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
  gl_Position = vec4(corner, 0.0, 1.0);
}`;

// The composite shader's layering of the traces, later over earlier: one step per trace the pass
// holds, each with its own fixed indices. A loop to the frame's trace count, indexing by its
// counter, is an array indexed at run time, which Metal keeps in slow memory: the composite took
// 3.2 ms a frame instead of 0.7 on an M1.
function compositeLayering(): string {
  return Array.from({ length: tracesPerPass }, (_, index) => {
    const { attachment, channel } = coverageSlot(index);
    const k = String(index);
    return `  if (${k} < traces) {
    float a = colors[${k}].a * coverage[${String(attachment)}].${"rgba"[channel] ?? ""};
    rgb = rgb * (1.0 - a) + colors[${k}].rgb * a;
    alpha = alpha * (1.0 - a) + a;
  }`;
  }).join("\n");
}

// The traces layered at each pixel in drawing order, later over earlier, then blended over
// the screen once: the same as blending each in turn, since layering is associative.
const compositeFragmentShader = `#version 300 es
precision highp float;
uniform sampler2D coverage0;
uniform sampler2D coverage1;
uniform sampler2D coverage2;
uniform sampler2D coverage3;
uniform vec4 colors[${String(tracesPerPass)}];
uniform int traces;
uniform int attachments;
out vec4 fragmentColor;
${dimming}
void main() {
  ivec2 at = ivec2(gl_FragCoord.xy);
  vec4 coverage[${String(coverageAttachments)}];
  coverage[0] = texelFetch(coverage0, at, 0);
  coverage[1] = attachments > 1 ? texelFetch(coverage1, at, 0) : vec4(0.0);
  coverage[2] = attachments > 2 ? texelFetch(coverage2, at, 0) : vec4(0.0);
  coverage[3] = attachments > 3 ? texelFetch(coverage3, at, 0) : vec4(0.0);
  vec3 rgb = vec3(0.0);
  float alpha = 0.0;
${compositeLayering()}
  if (alpha <= 0.0) {
    discard;
  }
  // Not premultiplied: the blend multiplies by alpha. The traces dim as one group, their layered
  // colour moved toward the screen's.
  fragmentColor = vec4(dimmed(rgb / alpha), alpha);
}`;

// Ready-made clip-space triangles, for the cancellation shading, the playhead and the barcode.
const plainShader = `#version 300 es
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }`;

const plainFragmentShader = `#version 300 es
precision mediump float;
uniform vec4 color;
out vec4 fragmentColor;
${dimming}
void main() { fragmentColor = vec4(dimmed(color.rgb), color.a); }`;

function compile(
  gl: WebGL2RenderingContext,
  type: number,
  source: string,
): WebGLShader {
  const shader = gl.createShader(type);
  if (shader === null) {
    throw new Error("Could not create a WebGL shader");
  }
  gl.shaderSource(shader, source);
  gl.compileShader(shader);
  if (gl.getShaderParameter(shader, gl.COMPILE_STATUS) !== true) {
    throw new Error(
      `Shader compilation failed: ${gl.getShaderInfoLog(shader) ?? ""}`,
    );
  }
  return shader;
}

// A linked program with its uniform and attribute locations, looked up once.
class Program {
  readonly program: WebGLProgram;
  private readonly uniforms = new Map<string, WebGLUniformLocation | null>();
  private readonly gl: WebGL2RenderingContext;

  constructor(
    gl: WebGL2RenderingContext,
    vertexSource: string,
    fragmentSource: string,
  ) {
    this.gl = gl;
    const program = gl.createProgram();
    gl.attachShader(program, compile(gl, gl.VERTEX_SHADER, vertexSource));
    gl.attachShader(program, compile(gl, gl.FRAGMENT_SHADER, fragmentSource));
    gl.linkProgram(program);
    if (gl.getProgramParameter(program, gl.LINK_STATUS) !== true) {
      throw new Error(
        `Shader linking failed: ${gl.getProgramInfoLog(program) ?? ""}`,
      );
    }
    this.program = program;
  }

  uniform(name: string): WebGLUniformLocation | null {
    if (!this.uniforms.has(name)) {
      this.uniforms.set(name, this.gl.getUniformLocation(this.program, name));
    }
    return this.uniforms.get(name) ?? null;
  }

  attribute(name: string): number {
    return this.gl.getAttribLocation(this.program, name);
  }
}

// The graphics memory for the traces' coverage could not be allocated: the page says so rather
// than drawing nothing.
export class TraceMemoryError extends Error {}

// The share of the way from the screen's colour to its own that a colour keeps: `all` over the
// whole screen, times `keep` from `from` on, in device pixels from the left.
interface Dimming {
  readonly from: number;
  readonly keep: number;
  readonly all: number;
}
const undimmed: Dimming = { from: 0, keep: 1, all: 1 };

export class TraceRenderer implements FrameRenderer {
  private readonly canvas: HTMLCanvasElement;
  private readonly gl: WebGL2RenderingContext;
  private readonly trace: Program;
  private readonly composite: Program;
  private readonly plain: Program;
  // The traces' coverage, a channel each, drawn offscreen and layered over the screen: the
  // targets made so far at the drawing buffer's size, each the only target of its framebuffer.
  // One is made when a frame's traces first need it, so a window holds the targets of the most
  // traces it has shown at its size, not all of them (each is 4 bytes a pixel, used or not).
  private readonly coverage: {
    readonly texture: WebGLTexture;
    readonly framebuffer: WebGLFramebuffer;
  }[] = [];
  private coverageWidth = 0;
  private coverageHeight = 0;
  // The frame's values as received, and how many bytes the buffer holds.
  private readonly valuesBuffer: WebGLBuffer;
  private valuesAllocated = 0;
  // The cancellation shading's and the playhead's triangles.
  private readonly shadingBuffer: WebGLBuffer;
  private readonly style: TraceStyle;
  private readonly view: () => TraceView;
  // Average CPU time of draw(), in milliseconds, for profiling.
  drawMilliseconds = 0;
  // The frame barcode: pictures drawn since it was turned on, and the current one's drawn-for time.
  private barcodePictures = 0;
  private tickTime = 0;

  constructor(
    canvas: HTMLCanvasElement,
    style: TraceStyle,
    view: () => TraceView,
  ) {
    // No multisampling: the trace shader works out each pixel's coverage itself, into targets of
    // its own.
    const gl = canvas.getContext("webgl2", { antialias: false, alpha: true });
    if (gl === null) {
      throw new Error("WebGL2 is not available");
    }
    this.canvas = canvas;
    this.gl = gl;
    this.style = style;
    this.view = view;
    this.trace = new Program(gl, traceVertexShader, traceFragmentShader);
    this.composite = new Program(
      gl,
      compositeVertexShader,
      compositeFragmentShader,
    );
    this.plain = new Program(gl, plainShader, plainFragmentShader);
    this.shadingBuffer = gl.createBuffer();
    this.valuesBuffer = gl.createBuffer();
    gl.enable(gl.BLEND);
    // The canvas is composited as premultiplied: alpha accumulates as coverage.
    gl.blendFuncSeparate(
      gl.SRC_ALPHA,
      gl.ONE_MINUS_SRC_ALPHA,
      gl.ONE,
      gl.ONE_MINUS_SRC_ALPHA,
    );
    // The first target, always: memory refused is then found as the editor opens, traces or none.
    this.fitCoverage(1);
  }

  // The first `targets` coverage targets at the drawing buffer's size, which is at least 1×1 even
  // for a hidden editor's canvas of no size (WebKit and Chromium), so an attachment is never
  // empty. Those of another size are deleted; the ones missing are made.
  private fitCoverage(targets: number): void {
    const gl = this.gl;
    const width = gl.drawingBufferWidth;
    const height = gl.drawingBufferHeight;
    if (width !== this.coverageWidth || height !== this.coverageHeight) {
      for (const { texture, framebuffer } of this.coverage.splice(0)) {
        gl.deleteFramebuffer(framebuffer);
        gl.deleteTexture(texture);
      }
      this.coverageWidth = width;
      this.coverageHeight = height;
    }
    while (this.coverage.length < targets) {
      const texture = gl.createTexture();
      const framebuffer = gl.createFramebuffer();
      gl.bindTexture(gl.TEXTURE_2D, texture);
      gl.texImage2D(
        gl.TEXTURE_2D,
        0,
        gl.RGBA8,
        width,
        height,
        0,
        gl.RGBA,
        gl.UNSIGNED_BYTE,
        null,
      );
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
      gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
      gl.framebufferTexture2D(
        gl.FRAMEBUFFER,
        gl.COLOR_ATTACHMENT0,
        gl.TEXTURE_2D,
        texture,
        0,
      );
      const status = gl.checkFramebufferStatus(gl.FRAMEBUFFER);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      if (status !== gl.FRAMEBUFFER_COMPLETE) {
        gl.deleteFramebuffer(framebuffer);
        gl.deleteTexture(texture);
        throw new TraceMemoryError(
          `A coverage target for the traces is incomplete (${String(status)})`,
        );
      }
      this.coverage.push({ texture, framebuffer });
    }
  }

  // Ready-made clip-space triangles in one colour.
  private drawTriangles(
    vertices: Float32Array,
    color: Rgba,
    dimming: Dimming = undimmed,
  ): void {
    const gl = this.gl;
    const program = this.plain;
    gl.useProgram(program.program);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.shadingBuffer);
    gl.bufferData(gl.ARRAY_BUFFER, vertices, gl.STREAM_DRAW);
    const position = program.attribute("position");
    gl.enableVertexAttribArray(position);
    gl.vertexAttribPointer(position, 2, gl.FLOAT, false, 0, 0);
    gl.uniform4f(
      program.uniform("color"),
      color[0],
      color[1],
      color[2],
      color[3],
    );
    this.setDimming(program, dimming);
    gl.drawArrays(gl.TRIANGLES, 0, vertices.length / 2);
    gl.disableVertexAttribArray(position);
  }

  private setDimming(program: Program, dimming: Dimming): void {
    const gl = this.gl;
    const [r, g, b] = this.style.screenColor();
    gl.uniform1f(program.uniform("dimFrom"), dimming.from);
    gl.uniform1f(program.uniform("dimKeep"), dimming.keep);
    gl.uniform1f(program.uniform("dimAll"), dimming.all);
    gl.uniform3f(program.uniform("screen"), r, g, b);
  }

  // The whole screen while waiting for a trigger; the previous cycle right of the playhead, from
  // the playhead's left edge (a whole device pixel), or none once the playhead reaches the right
  // edge.
  private dimmingAt(position: number | undefined, waiting: boolean): Dimming {
    const all = waiting ? waitingAlpha : 1;
    if (position === undefined || position >= 1) {
      return { ...undimmed, all };
    }
    const { left } = playheadEdges(
      position,
      this.canvas.width,
      window.devicePixelRatio,
    );
    return {
      from: Math.round(((left + 1) / 2) * this.canvas.width),
      keep: previousCycleAlpha,
      all,
    };
  }

  // The playhead, over the traces; drawn here rather than as a page element, so that a sweep
  // changes nothing on the page but this canvas.
  private drawSweep(position: number): void {
    const { cursor } = this.style.sweepColors();
    const { left, right } = playheadEdges(
      position,
      this.canvas.width,
      window.devicePixelRatio,
    );
    const rectangle = (left: number, right: number) =>
      new Float32Array([
        left,
        -1,
        left,
        1,
        right,
        -1,
        right,
        -1,
        left,
        1,
        right,
        1,
      ]);
    if (position >= 0 && position <= 1) {
      this.drawTriangles(rectangle(left, right), cursor);
    }
  }

  // The values of all blocks, which lie one after another in the frame's bytes, from 8 bytes in
  // and with 8 to spare: the first point's previous-point attribute and the last point's
  // next-point attribute read there (and their index marks them missing).
  private upload(blocks: readonly Float32Array[]): number {
    const gl = this.gl;
    const start = Math.min(...blocks.map((values) => values.byteOffset));
    const end = Math.max(
      ...blocks.map((values) => values.byteOffset + values.byteLength),
    );
    const first = blocks[0];
    if (first === undefined) {
      return start;
    }
    const values = new Uint8Array(first.buffer, start, end - start);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.valuesBuffer);
    const size = values.byteLength + 16;
    if (size > this.valuesAllocated) {
      gl.bufferData(gl.ARRAY_BUFFER, size, gl.STREAM_DRAW);
      this.valuesAllocated = size;
    }
    gl.bufferSubData(gl.ARRAY_BUFFER, 8, values);
    return start;
  }

  // One pass of traces: each block's coverage into the channel of its slot (several blocks may
  // share a slot, and so a colour; slots in rising order), then the slots layered over the screen
  // in their colours, later over earlier. A block holds the frame's points as `stride` values
  // each: a low and a high, or one sample.
  private drawTraces(
    pass: {
      readonly frame: Frame;
      readonly screen: ViewWindow;
      readonly scale: number;
      readonly stride: 1 | 2;
      readonly lineHalf: number;
      // Each block drawn filled (the shaders' `fill`).
      readonly fill?: boolean;
    },
    blocks: readonly {
      readonly values: Float32Array;
      readonly lane: Lane;
      readonly slot: number;
      // An area thinner than a pixel covers that share of it (the shaders' `thin`).
      readonly thin?: boolean;
    }[],
    slotColors: readonly Rgba[],
    dimming: Dimming,
  ): void {
    const gl = this.gl;
    const { frame, screen, stride } = pass;
    if (blocks.length === 0) {
      return;
    }
    const start = this.upload(blocks.map(({ values }) => values));
    const minMax = frame.mode === FrameMode.minMax;
    const program = this.trace;
    const slots = slotColors.length;
    const targets = coverageTargets(slots);
    this.fitCoverage(targets);
    gl.useProgram(program.program);
    const here = program.attribute("hereValues");
    const next = program.attribute("nextValues");
    const previous = program.attribute("previousValues");
    gl.bindBuffer(gl.ARRAY_BUFFER, this.valuesBuffer);
    for (const attribute of [here, next, previous]) {
      gl.enableVertexAttribArray(attribute);
      gl.vertexAttribDivisor(attribute, 1);
    }
    const positions = minMax
      ? frame.pointCount
      : frame.visibleSamples > 0
        ? frame.visibleSamples * frame.pointsPerSample
        : frame.pointCount;
    const frameWidth = frame.viewEnd - frame.viewStart;
    const viewWidth = screen.end - screen.start;
    gl.uniform1i(program.uniform("count"), frame.pointCount);
    gl.uniform1i(program.uniform("stride"), stride);
    gl.uniform1f(
      program.uniform("offset"),
      minMax ? 0.5 : -frame.startFraction * frame.pointsPerSample,
    );
    gl.uniform1f(program.uniform("positions"), positions);
    gl.uniform1f(program.uniform("scale"), pass.scale);
    gl.uniform1f(
      program.uniform("frameLeft"),
      (frame.viewStart - screen.start) / viewWidth,
    );
    gl.uniform1f(program.uniform("frameScale"), frameWidth / viewWidth);
    gl.uniform2f(
      program.uniform("canvas"),
      this.canvas.width,
      this.canvas.height,
    );
    gl.uniform1f(program.uniform("lineHalf"), pass.lineHalf);
    // Samples are marked where the wave between them is drawn, once they stand far enough apart
    // not to merge (limits.ts); a block of lows and highs is not a wave through samples.
    const sampleSpacing =
      minMax ||
      stride !== 1 ||
      frame.pointsPerSample <= 1 ||
      frame.visibleSamples <= 0
        ? 0
        : ((frameWidth / viewWidth) * this.canvas.width) / frame.visibleSamples;
    gl.uniform1i(
      program.uniform("dotEvery"),
      sampleSpacing >= sampleDotSpacing * this.style.lineWidthPixels
        ? frame.pointsPerSample
        : 0,
    );
    gl.uniform1f(
      program.uniform("dotRadius"),
      sampleDotRadius * this.style.lineWidthPixels,
    );

    // Each trace's coverage into its channel, the larger kept where its pieces overlap. Writing
    // only that channel of that target, rather than zeros into all four targets, takes about a
    // third of the GPU time (16 overlaid lanes on an M1); a framebuffer per target, rather than
    // one switching its draw buffers, keeps ANGLE from converting between draws.
    gl.blendEquation(gl.MAX);
    const colors = new Float32Array(tracesPerPass * 4);
    slotColors.forEach((color, slot) => {
      colors.set(color, slot * 4);
    });
    let bound = -1;
    // Binds each target up to `attachment` in turn and clears it, leaving that one bound (the
    // blocks come in slot order). Every target the composite reads is cleared, drawn into or
    // not: a slot with no block (the difference's own wave, in a target of its own) would
    // otherwise show what an earlier frame drew there.
    const clearTo = (attachment: number) => {
      while (bound < attachment) {
        bound++;
        gl.bindFramebuffer(
          gl.FRAMEBUFFER,
          this.coverage[bound]?.framebuffer ?? null,
        );
        // A clear honours the colour mask: every channel, then each trace's own.
        gl.colorMask(true, true, true, true);
        gl.clear(gl.COLOR_BUFFER_BIT);
      }
    };
    for (const { values, lane, slot, thin } of blocks) {
      const { attachment, channel } = coverageSlot(slot);
      clearTo(attachment);
      gl.colorMask(channel === 0, channel === 1, channel === 2, channel === 3);
      gl.uniform1f(program.uniform("center"), lane.center);
      gl.uniform1f(program.uniform("halfHeight"), lane.halfHeight);
      gl.uniform1i(program.uniform("thin"), thin === true ? 1 : 0);
      gl.uniform1i(program.uniform("fill"), pass.fill === true ? 1 : 0);
      // One point per instance: its own values, the next point's and the previous point's.
      const offset = values.byteOffset - start + 8;
      gl.vertexAttribIPointer(
        here,
        stride,
        gl.UNSIGNED_INT,
        stride * 4,
        offset,
      );
      gl.vertexAttribIPointer(
        next,
        stride,
        gl.UNSIGNED_INT,
        stride * 4,
        offset + stride * 4,
      );
      gl.vertexAttribIPointer(
        previous,
        stride,
        gl.UNSIGNED_INT,
        stride * 4,
        offset - stride * 4,
      );
      // Five parts of six vertices each.
      gl.drawArraysInstanced(gl.TRIANGLES, 0, 30, frame.pointCount);
    }
    clearTo(targets - 1);
    for (const attribute of [here, next, previous]) {
      gl.vertexAttribDivisor(attribute, 0);
      gl.disableVertexAttribArray(attribute);
    }
    gl.colorMask(true, true, true, true);
    // Then layered over the screen, once.
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.blendEquation(gl.FUNC_ADD);
    const composite = this.composite;
    gl.useProgram(composite.program);
    // Every sampler has a texture: a target the composite does not read (none made for it yet)
    // holds the first.
    for (let attachment = 0; attachment < coverageAttachments; attachment++) {
      gl.activeTexture(gl.TEXTURE1 + attachment);
      gl.bindTexture(
        gl.TEXTURE_2D,
        (this.coverage[attachment] ?? this.coverage[0])?.texture ?? null,
      );
      gl.uniform1i(
        composite.uniform(`coverage${String(attachment)}`),
        1 + attachment,
      );
    }
    gl.activeTexture(gl.TEXTURE0);
    gl.uniform4fv(composite.uniform("colors"), colors);
    gl.uniform1i(composite.uniform("traces"), slots);
    gl.uniform1i(composite.uniform("attachments"), targets);
    this.setDimming(composite, dimming);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
  }

  draw(frame: Frame, tickTime?: number): void {
    const started = performance.now();
    this.tickTime = tickTime ?? started;
    const gl = this.gl;
    gl.viewport(0, 0, this.canvas.width, this.canvas.height);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT);
    const view = this.view();
    const white: Rgba = [1, 1, 1, 1];

    // The traces: views in ChannelView order, or lanes, each in its own lane of the screen.
    let blocks: [Float32Array, Rgba][];
    if (frame.lanes.length > 0) {
      const colors = this.style.laneColors();
      blocks = frame.lanes.map((values, index) => [
        values,
        colors[index] ?? white,
      ]);
    } else {
      const colors = this.style.colors();
      blocks = [...frame.views].map(([channelView, values]) => [
        values,
        colors.get(channelView) ?? white,
      ]);
    }

    const layout = {
      layout: view.layout,
      ...(view.view === undefined ? {} : { view: view.view }),
    };
    // A tempo-synced sweep's playhead, as a fraction of the screen from the left.
    const screen = view.view ?? fullView;
    const sweep =
      frame.synced && frame.cursor !== undefined
        ? (frame.cursor - screen.start) / (screen.end - screen.start)
        : undefined;
    const dimming = this.dimmingAt(sweep, view.dim === true);

    const shading = cancellationBands(frame, layout);
    if (shading.length > 0) {
      this.drawTriangles(shading, this.style.cancellationColor(), dimming);
    }
    if (blocks.length === 0 || frame.pointCount === 0) {
      if (sweep !== undefined) {
        this.drawSweep(sweep);
      }
      this.finish(started);
      return;
    }
    const blockLanes = traceLanes(
      blocks.length,
      view.layout,
      frame.comparison !== undefined,
    );
    // A difference's lane is filled, not traced (differenceAreas): what this track and the
    // others both cover in this track's colour, dulled, so that what only one covers stands out
    // on a track of any colour. The parts go through the traces' own drawing, in a pass of their
    // own under the lanes', with soft edges and no line's width added (filledAreaLineHalf).
    const own = this.style.ownLane();
    const areas = differenceAreas(frame, own);
    const pass = { frame, screen, scale: fullScale(view.verticalScaleDb) };
    if (areas !== undefined) {
      const lane = blockLanes.at(-1) ?? { center: 0, halfHeight: 1 };
      // Opaque, in this track's colour moved toward the screen's: the grid does not show
      // through it.
      const [r, g, b, a] = blocks[own]?.[1] ?? white;
      const [sr, sg, sb] = this.style.screenColor();
      const toward = (screen: number, colour: number) =>
        screen + differenceSharedStrength * (colour - screen);
      const shared: Rgba = [toward(sr, r), toward(sg, g), toward(sb, b), a];
      const { gained, lost } = this.style.differenceColors();
      const slots: Record<DifferencePart, number> = {
        shared: 0,
        lostAbove: 1,
        lostBelow: 1,
        gainedAbove: 2,
        gainedBelow: 2,
      };
      this.drawTraces(
        { ...pass, stride: 2, lineHalf: filledAreaLineHalf },
        // What is shared keeps a line along zero where it has no height, as a silent lane has;
        // what is gained or lost fades out where it is thinner than a pixel.
        areas.map((values, part) => ({
          values,
          lane,
          slot: slots[differenceParts[part] ?? "shared"],
          thin: differenceParts[part] !== "shared",
        })),
        [shared, lost, gained],
        dimming,
      );
    }
    // A frame holds at most maxLanes traces, which one pass holds. One overlaid trace may be
    // highlighted: layered last, in front, and the others of its lane in a colour moved toward the
    // screen's, keeping their coverage (highlightOthersAlpha), under the other dimming.
    const minMax = frame.mode === FrameMode.minMax;
    const drawn = blocks.slice(0, tracesPerPass);
    const { order, dimmed, translucent } = traceLayering(
      drawn.length,
      view.layout,
      frame.comparison !== undefined,
      view.highlight,
    );
    const [sr, sg, sb] = this.style.screenColor();
    const toward = (screen: number, colour: number) =>
      screen + highlightOthersAlpha * (colour - screen);
    this.drawTraces(
      {
        ...pass,
        stride: minMax ? 2 : 1,
        // Filled, each trace is an area with the difference lane's soft edge and no line.
        ...(view.traceShape === TraceShape.filled
          ? { lineHalf: filledAreaLineHalf, fill: true }
          : { lineHalf: this.style.lineWidthPixels / 2 }),
      },
      order
        .map((index, slot) => ({
          index,
          values: drawn[index]?.[0] ?? new Float32Array(),
          lane: blockLanes[index] ?? { center: 0, halfHeight: 1 },
          slot,
        }))
        // The difference's own wave is not drawn: its lane holds the areas.
        .filter(
          ({ index }) => areas === undefined || index + 1 < blocks.length,
        ),
      // A trace sharing its lane is translucent as a whole, so the one behind shows through where
      // they overlap: its colour's alpha, which the composite layers its coverage with.
      order.map((index): Rgba => {
        const [r, g, b, a] = drawn[index]?.[1] ?? white;
        const alpha = translucent[index] === true ? a * overlaidTraceAlpha : a;
        return dimmed[index] === true
          ? [toward(sr, r), toward(sg, g), toward(sb, b), alpha]
          : [r, g, b, alpha];
      }),
      dimming,
    );
    if (sweep !== undefined) {
      this.drawSweep(sweep);
    }
    this.finish(started);
  }

  // The picture's number and the time it was drawn for, over everything else (frame-barcode.ts).
  private drawBarcode(): void {
    if (this.style.frameBarcode?.() !== true) {
      return;
    }
    const picture = this.barcodePictures++;
    const range = 2 ** barcodeDataBits;
    const drawnFor =
      Math.round(this.tickTime * barcodeTicksPerMillisecond) % range;
    const { width, height } = this.canvas;
    const strip = barcodeStrip(width, height, window.devicePixelRatio);
    const white: number[] = [];
    const black: number[] = [];
    [barcodeRow(picture), barcodeRow(drawnFor)].forEach((cells, row) => {
      const top = 1 - ((strip.top + row * strip.cell) / height) * 2;
      const bottom = 1 - ((strip.top + (row + 1) * strip.cell) / height) * 2;
      cells.forEach((on, cell) => {
        const left = ((strip.left + cell * strip.cell) / width) * 2 - 1;
        const right = ((strip.left + (cell + 1) * strip.cell) / width) * 2 - 1;
        (on ? white : black).push(
          left,
          bottom,
          left,
          top,
          right,
          bottom,
          right,
          bottom,
          left,
          top,
          right,
          top,
        );
      });
    });
    this.drawTriangles(new Float32Array(white), [1, 1, 1, 1]);
    this.drawTriangles(new Float32Array(black), [0, 0, 0, 1]);
  }

  private finish(started: number): void {
    this.drawBarcode();
    const elapsed = performance.now() - started;
    this.drawMilliseconds = this.drawMilliseconds * 0.95 + elapsed * 0.05;
  }
}
