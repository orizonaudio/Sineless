// Pictures of the editor's page, taken in a browser while it runs on its built-in mock: the
// README's picture, attached to each release (scripts/release-screenshot.ts), and the website's,
// which runs this file from the release's source with a shot list of its own. So it imports at run
// time only Node's modules and the repository's own, and is given the browser by its caller.
//
// A shot starts the page in the settings it names, presses the buttons it names, and freezes the
// page at a time it names, all on a clock the shot holds (Playwright's page.clock): the mock draws
// its signals from that clock (ui/src/bridge/mock-transport.ts), so the same shot is the same
// picture on every machine, however fast.
import { createServer, type Server } from "node:http";
import { readFile } from "node:fs/promises";
import { extname, join, resolve, sep } from "node:path";
import type { Browser, Page } from "playwright";

import { mockOptionsFromQuery } from "../ui/src/bridge/mock-options.ts";

export type Shot = {
  // The page's address options (ui/src/bridge/mock-options.ts): the mock's starting settings, each
  // by its protocol name, as the address writes them (an enum by its name, flags separated by
  // commas, a number as decimal text), and `scene`, the song's tracks it plays
  // (ui/src/bridge/mock-song.ts).
  readonly settings?: Readonly<Record<string, string>>;
  // The page's buttons, by id, pressed in this order once it has its first frame.
  readonly press?: readonly string[];
  // The mock's time, in seconds, at which Freeze is pressed (the freeze lands a step of the clock
  // later). A time before the first frame gives the first frame's picture.
  readonly at: number;
  // The window, in CSS pixels, and the device pixels per CSS pixel.
  readonly width: number;
  readonly height: number;
  readonly scale: number;
  // A CSS selector: the picture is that element's box (the first, if several). The whole window
  // without one.
  readonly clip?: string;
};

// The shot's clock moves in steps of one animation frame of Playwright's clock, which fires frames
// every 16 ms of its time (packages/injected/src/clock.ts, getTimeToNextFrame). The picture depends
// on the step, so it is fixed.
export const stepMs = 16;
// The most steps a wait for the page takes before the shot fails: 5 s of the page's time, against
// a first frame that comes on the first step and a freeze on the next.
const maxWaitSteps = 5000 / stepMs;

// The page's address with the shot's settings, which must all be ones the page accepts: the page
// leaves out one it would refuse, which in a picture would show the default unnoticed.
function shotAddress(pageUrl: string, shot: Shot): string {
  const settings = shot.settings ?? {};
  const query = new URLSearchParams(settings);
  const options = mockOptionsFromQuery(`?${query.toString()}`);
  const accepted = {
    ...options.settings,
    ...(options.scene === undefined ? {} : { scene: options.scene }),
  };
  for (const [name, value] of Object.entries(settings)) {
    if (!(name in accepted)) {
      throw new Error(`The page accepts no setting ${name}=${value}`);
    }
  }
  const url = new URL(pageUrl);
  url.search = query.toString();
  return url.href;
}

// Moves the page's clock a step at a time until `ready` holds in the page, at most maxWaitSteps
// steps; returns the steps taken.
async function stepUntil(
  page: Page,
  ready: string,
  what: string,
): Promise<number> {
  for (let steps = 0; steps <= maxWaitSteps; ++steps) {
    if ((await page.evaluate(ready)) === true) {
      return steps;
    }
    await page.clock.runFor(stepMs);
  }
  throw new Error(
    `The page did not ${what} within ${String(maxWaitSteps * stepMs)} ms of its time`,
  );
}

// Presses the page's button `id`, which must be there.
async function press(page: Page, id: string): Promise<void> {
  const button = page.locator(`id=${id}`);
  if ((await button.count()) === 0) {
    throw new Error(`The page has no #${id} to press`);
  }
  await button.click();
}

// The page in a context of its own, as the shot describes it, frozen at its time and drawn. The
// caller closes the page's context.
export async function openShot(
  browser: Browser,
  pageUrl: string,
  shot: Shot,
): Promise<Page> {
  const address = shotAddress(pageUrl, shot);
  const context = await browser.newContext({
    viewport: { width: shot.width, height: shot.height },
    // The page sizes its canvases by it, so it is the context's from the start.
    deviceScaleFactor: shot.scale,
    // A cut track name shows whole rather than rolling (ui/src/components/cut-name.ts).
    reducedMotion: "reduce",
  });
  try {
    const page = await context.newPage();
    // Installed before the page loads and held well after it: the mock's clock starts when the page
    // makes it, under the held clock, so its time is the steps taken since, whatever the load took.
    // pauseAt refuses a time already past.
    await page.clock.install();
    await page.clock.pauseAt(Date.now() + 60_000);
    await page.goto(address);
    // orizonDebug.frameCount counts the frames that arrived (ui/src/app.ts).
    const steps = await stepUntil(
      page,
      "(window.orizonDebug?.frameCount ?? 0) > 0",
      "receive a frame",
    );
    for (const id of shot.press ?? []) {
      await press(page, id);
    }
    // Straight to the shot's time, the frames between left undrawn (fastForward fires a due timer
    // once): the frozen picture depends on the time Freeze is pressed at, not on the frames before
    // it (the mock works out the frozen window from that time and the settings alone).
    const remaining = shot.at * 1000 - steps * stepMs;
    if (remaining > 0) {
      await page.clock.fastForward(remaining);
    }
    await press(page, "freeze");
    await stepUntil(
      page,
      "window.orizonDebug?.lastFrame?.frozen === true",
      "freeze",
    );
    // The frozen frame arrived; a step more draws it.
    await page.clock.runFor(stepMs);
    return page;
  } catch (error) {
    await context.close();
    throw error;
  }
}

// The shot's picture, as PNG.
export async function shoot(
  browser: Browser,
  pageUrl: string,
  shot: Shot,
): Promise<Uint8Array> {
  const page = await openShot(browser, pageUrl, shot);
  try {
    if (shot.clip === undefined) {
      return await page.screenshot({ animations: "disabled" });
    }
    const element = page.locator(shot.clip).first();
    if ((await element.count()) === 0) {
      throw new Error(`The page has nothing matching ${shot.clip} to crop to`);
    }
    return await element.screenshot({ animations: "disabled" });
  } finally {
    await page.context().close();
  }
}

const contentTypes: Readonly<Record<string, string>> = {
  ".html": "text/html; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".json": "application/json",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".woff2": "font/woff2",
};

// Serves the files in `dir` (the page built for a browser) at a local address: a module script does
// not load from file://, whose requests are never same-origin.
export async function serveFolder(
  dir: string,
): Promise<{ readonly url: string; close(): Promise<void> }> {
  const root = resolve(dir);
  const server: Server = createServer((request, response) => {
    // An escape that decodes to no text answers 404, as a missing file does.
    let path: string;
    try {
      path = decodeURIComponent(
        new URL(request.url ?? "/", "http://localhost").pathname,
      );
    } catch {
      response.writeHead(404).end();
      return;
    }
    const file = resolve(
      join(root, path.endsWith("/") ? `${path}index.html` : path),
    );
    if (!file.startsWith(root + sep)) {
      response.writeHead(404).end();
      return;
    }
    readFile(file).then(
      (body) => {
        response.writeHead(200, {
          "content-type":
            contentTypes[extname(file)] ?? "application/octet-stream",
        });
        response.end(body);
      },
      () => {
        response.writeHead(404).end();
      },
    );
  });
  await new Promise<void>((started) => server.listen(0, "127.0.0.1", started));
  const address = server.address();
  if (address === null || typeof address === "string") {
    throw new Error("The page's server has no port");
  }
  return {
    url: `http://127.0.0.1:${String(address.port)}/`,
    close: () =>
      new Promise<void>((closed, failed) => {
        server.close((error) => {
          if (error === undefined) {
            closed();
          } else {
            failed(error);
          }
        });
      }),
  };
}
