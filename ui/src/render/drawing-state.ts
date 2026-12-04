// The page's own drawing of the traces, as it comes and goes: the renderer made once the first
// snapshot has said who draws, lost with the graphics context and made again when it returns; and
// the messages shown over the screen when the traces cannot be drawn or the engine reports an
// error, with which of them outranks which (DESIGN.md §8).
import type { Frame } from "../../../protocol/src/frame-decoder.ts";
import type { ErrorMessage } from "../../../protocol/src/messages.ts";
import { element } from "../dom.ts";
import {
  TraceMemoryError,
  TraceRenderer,
  type TraceStyle,
  type TraceView,
} from "./trace-renderer.ts";

// What the page says when the traces cannot be drawn (DESIGN.md §8): no WebGL2, or the graphics
// memory for the traces refused, which also comes when the window grows; and, while the macOS
// editor draws them, its native drawing stopped for good.
export const graphicsMessages = {
  noWebGL2:
    "This system gives the editor no WebGL 2 graphics to draw the traces with. Updating the graphics driver may help. Audio still passes through unchanged.",
  memory:
    "The system's graphics could not give the editor the memory to draw the traces. Reopening the editor may help. Audio still passes through unchanged.",
  // macOS native drawing stopped for good this session (a removed GPU, persistent errors).
  lost: "The system's graphics stopped drawing the traces. Close and reopen the editor to draw them again. Audio still passes through unchanged.",
};

export class DrawingState {
  private readonly canvas: HTMLCanvasElement;
  // Undefined while the web view gives the page no WebGL2 or has lost its context: the traces
  // are not drawn, and the message says why.
  private renderer: TraceRenderer | undefined;
  // Makes the renderer, once the first snapshot has said whether the editor draws the traces
  // instead; undefined once chosen.
  private makeRenderer: (() => void) | undefined;
  private graphicsMessage = false; // Whether the message shown is about the graphics.
  // Whether an engine error is shown. Until a snapshot clears it, it outranks the graphics message:
  // it says why the screen is empty and what to do, and the engine does not send it again.
  private engineError = false;
  // Native drawing stopped for good this session: never cleared, so a snapshot read before the
  // editor's message, or a reloaded page, can only show it.
  private nativeGraphicsLost = false;

  // `redraw` asks for the traces to be drawn again from the frame on screen.
  constructor(
    canvas: HTMLCanvasElement,
    style: TraceStyle,
    view: () => TraceView,
    redraw: () => void,
  ) {
    this.canvas = canvas;
    // In native mode the page creates no WebGL context: the editor draws the traces under it.
    this.makeRenderer = () => {
      this.renderer = this.createRenderer(style, view);
    };
    // A lost context comes back only if the page says it will rebuild what it draws with (the
    // WebGL specification, "The Context Lost Event"); until then nothing is drawn.
    canvas.addEventListener("webglcontextlost", (event) => {
      event.preventDefault();
      this.renderer = undefined;
      this.showGraphicsMessage(
        "The system's graphics stopped drawing the traces. They return when it recovers.",
      );
    });
    canvas.addEventListener("webglcontextrestored", () => {
      this.renderer = this.createRenderer(style, view);
      if (this.renderer !== undefined && this.graphicsMessage) {
        this.graphicsMessage = false;
        element("message").hidden = true;
      }
      // The restored canvas starts empty, and while frozen no frame may come to fill it.
      redraw();
    });
  }

  // Draws a frame's traces, where the page draws them.
  draw(frame: Frame, tickTime?: number): void {
    try {
      this.renderer?.draw(frame, tickTime);
    } catch (error) {
      if (!(error instanceof TraceMemoryError)) {
        throw error;
      }
      // After a resize, or when more traces are shown than the coverage targets made hold,
      // the graphics memory for them was refused.
      this.renderer = undefined;
      this.showGraphicsMessage(graphicsMessages.memory);
    }
  }

  // A snapshot says the engine answers: an engine error shown is over, and the graphics message,
  // if there is one, stays.
  engineAnswered(): void {
    this.engineError = false;
    element("message").hidden = !this.graphicsMessage;
  }

  // Who draws the traces is chosen at the first snapshot, never again: the editor decides before
  // it, for the session. Says whether this was that snapshot.
  chooseRenderer(nativeTraces: boolean): boolean {
    if (this.makeRenderer === undefined) {
      return false;
    }
    if (!nativeTraces) {
      this.makeRenderer();
    }
    this.makeRenderer = undefined;
    return true;
  }

  // The editor's native drawing, as a snapshot or its own message reports it: once lost, it says
  // so at each of them.
  nativeDrawing(lost: boolean): void {
    if (lost) {
      this.nativeGraphicsLost = true;
    }
    if (this.nativeGraphicsLost) {
      this.showNativeGraphicsLost();
    }
  }

  showError(message: ErrorMessage): void {
    this.graphicsMessage = false;
    this.engineError = true;
    const texts: Record<string, [string, string]> = {
      protocolMismatch: [
        "Version mismatch",
        `${message.message} Reinstall the plugin so both parts come from the same release.`,
      ],
      engineUnavailable: [
        "Display unavailable",
        "The editor cannot reach the plugin's signal in this host. Audio still passes through unchanged.",
      ],
    };
    const [title, text] = texts[message.code] ?? [
      "Display error",
      message.message,
    ];
    element("message-title").textContent = title;
    element("message-text").textContent = text;
    element("message").hidden = false;
  }

  // The renderer, or undefined with the message shown when the web view gives the page no
  // WebGL2 or the shaders do not build.
  private createRenderer(
    style: TraceStyle,
    view: () => TraceView,
  ): TraceRenderer | undefined {
    try {
      return new TraceRenderer(this.canvas, style, view);
    } catch (error) {
      if (error instanceof TraceMemoryError) {
        this.showGraphicsMessage(graphicsMessages.memory);
        return undefined;
      }
      this.showGraphicsMessage(graphicsMessages.noWebGL2);
      return undefined;
    }
  }

  // Shows the graphics message, unless an engine error is showing, which outranks it (see
  // engineError): every way the graphics fail, at start, when lost, or rebuilt in vain, comes here.
  private showGraphicsMessage(text: string): void {
    if (this.engineError) {
      return;
    }
    element("message-title").textContent = "Graphics unavailable";
    element("message-text").textContent = text;
    element("message").hidden = false;
    this.graphicsMessage = true;
  }

  // Native drawing stopped for good: what to do, unless an engine error outranks it.
  private showNativeGraphicsLost(): void {
    if (this.engineError) {
      return;
    }
    element("message-title").textContent = "Graphics unavailable";
    element("message-text").textContent = graphicsMessages.lost;
    element("message").hidden = false;
  }
}
