// The pictures of the editor's page (scripts/screenshot.ts), taken in Chromium from the page built
// as a release builds it: run by the shots project (vitest.config.ts) and CI's shots job, which
// install the browser.
import { request } from "node:http";
import {
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";

import { chromium, type Browser } from "playwright";
import { build } from "vite";
import { afterAll, beforeAll, describe, expect, test } from "vitest";

import { settings } from "../../protocol/src/settings.ts";
import {
  chosenSizeHeader,
  defaultEditorHeight,
  readmeShot,
} from "../release-screenshot.ts";
import { openShot, serveFolder, shoot, type Shot } from "../screenshot.ts";

let browser: Browser;
let web: string;
let page: { readonly url: string; close(): Promise<void> };

beforeAll(async () => {
  web = mkdtempSync(join(tmpdir(), "sineless-web-"));
  // As release.yml builds it: relative paths, for a sub-folder of a site.
  await build({
    root: "ui",
    base: "./",
    logLevel: "warn",
    build: { outDir: web, emptyOutDir: true },
  });
  page = await serveFolder(web);
  browser = await chromium.launch();
}, 120_000);

afterAll(async () => {
  await browser.close();
  await page.close();
  rmSync(web, { recursive: true, force: true });
});

// A PNG's width and height, from its header.
function pngSize(png: Uint8Array): [number, number] {
  const view = new DataView(png.buffer, png.byteOffset, png.byteLength);
  return [view.getUint32(16), view.getUint32(20)];
}

const multi: Shot = {
  settings: { displayMode: "multi" },
  press: ["time-cursors"],
  at: 2.25,
  width: 1040,
  height: 580,
  scale: 1,
};

describe("a shot", () => {
  test("is the same picture every time, and another picture at another time", async () => {
    const first = await shoot(browser, page.url, multi);
    const again = await shoot(browser, page.url, multi);
    const later = await shoot(browser, page.url, { ...multi, at: 2.5 });
    expect(Buffer.from(again).equals(Buffer.from(first))).toBe(true);
    expect(Buffer.from(later).equals(Buffer.from(first))).toBe(false);
  });

  test("shows the page frozen, in the settings it names, with the buttons it presses pressed", async () => {
    const shown = await openShot(browser, page.url, multi);
    try {
      const frame = await shown.evaluate("window.orizonDebug.lastFrame");
      expect(frame).toMatchObject({ frozen: true });
      expect(
        await shown.locator("#time-cursors").getAttribute("aria-pressed"),
      ).toBe("true");
      // Multi shows the mock's tracks, one lane each; Single shows this track's alone.
      const lanes = (frame as { lanes: readonly unknown[] }).lanes.length;
      expect(lanes).toBeGreaterThan(1);
    } finally {
      await shown.context().close();
    }
  });

  test("needs no settings or presses, and at time 0 is the first frame, frozen", async () => {
    const shown = await openShot(browser, page.url, {
      at: 0,
      width: 1040,
      height: 580,
      scale: 1,
    });
    try {
      expect(await shown.evaluate("window.orizonDebug.lastFrame.frozen")).toBe(
        true,
      );
    } finally {
      await shown.context().close();
    }
  });

  test.each([1, 2])(
    "at scale %i has the window's size times the scale",
    async (scale) => {
      const png = await shoot(browser, page.url, { ...multi, scale });
      expect(pngSize(png)).toEqual([multi.width * scale, multi.height * scale]);
    },
  );

  test("cropped to an element is that element's box", async () => {
    const shown = await openShot(browser, page.url, multi);
    let box: { width: number; height: number } | null;
    try {
      box = await shown.locator("#toolbar").boundingBox();
    } finally {
      await shown.context().close();
    }
    const png = await shoot(browser, page.url, {
      ...multi,
      scale: 2,
      clip: "#toolbar",
    });
    expect(pngSize(png)).toEqual([
      Math.round((box?.width ?? 0) * 2),
      Math.round((box?.height ?? 0) * 2),
    ]);
  });
});

// A value of each kind of setting that the page's address cannot give it: the page would leave the
// setting out, so the picture would show its default unnoticed.
const refused = {
  number: "0x5",
  enum: "notAValue",
  flags: "notAValue",
} as const;
const oneOfEachKind = Object.entries(refused).map(
  ([kind, value]) =>
    [
      kind,
      Object.entries(settings).find(
        ([, setting]) => setting.kind === kind,
      )?.[0] ?? "",
      value,
    ] as const,
);

describe("a shot fails, naming what is wrong, when", () => {
  test("it names a scene the song does not have", async () => {
    await expect(
      shoot(browser, page.url, { ...multi, settings: { scene: "nope" } }),
    ).rejects.toThrow("scene=nope");
  });

  test("it names a setting the protocol does not have", async () => {
    await expect(
      shoot(browser, page.url, { ...multi, settings: { notASetting: "on" } }),
    ).rejects.toThrow("notASetting");
  });

  test.each(oneOfEachKind)(
    "it gives the %s setting %s a value it refuses",
    async (_, name, value) => {
      await expect(
        shoot(browser, page.url, { ...multi, settings: { [name]: value } }),
      ).rejects.toThrow(`${name}=${value}`);
    },
  );

  test("it presses a button the page does not have", async () => {
    await expect(
      shoot(browser, page.url, { ...multi, press: ["no-such-button"] }),
    ).rejects.toThrow("#no-such-button");
  });

  test("it crops to an element the page does not have", async () => {
    await expect(
      shoot(browser, page.url, { ...multi, clip: "#no-such-element" }),
    ).rejects.toThrow("#no-such-element");
  });

  test("the page never receives a frame", async () => {
    const blank = mkdtempSync(join(tmpdir(), "sineless-blank-"));
    writeFileSync(
      join(blank, "index.html"),
      "<!doctype html><title>No editor</title>",
    );
    const served = await serveFolder(blank);
    try {
      await expect(shoot(browser, served.url, multi)).rejects.toThrow(
        "receive a frame",
      );
    } finally {
      await served.close();
      rmSync(blank, { recursive: true, force: true });
    }
  });
});

describe("a shot of the song", () => {
  test("plays the scene it names, not the mock's own tracks", async () => {
    const song = await shoot(browser, page.url, {
      ...multi,
      settings: { displayMode: "multi", scene: "mix" },
    });
    const own = await shoot(browser, page.url, multi);
    expect(Buffer.from(song).equals(Buffer.from(own))).toBe(false);
  });
});

describe("the README's picture", () => {
  test("is taken as the release takes it, at the editor's default size and twice its pixels", async () => {
    const shot = readmeShot(
      defaultEditorHeight(readFileSync(chosenSizeHeader, "utf8")),
    );
    const png = await shoot(browser, page.url, shot);
    expect(pngSize(png)).toEqual([shot.width * 2, shot.height * 2]);
    // Frozen, with the mock's tracks in their lanes, not an empty or waiting screen.
    const shown = await openShot(browser, page.url, shot);
    try {
      const frame = await shown.evaluate("window.orizonDebug.lastFrame");
      expect(frame).toMatchObject({ frozen: true });
      // The song's mix, each of its four tracks sounding in the picture: no empty lane.
      const names = await shown.evaluate(
        "[...document.querySelectorAll('#lane-labels .lane-label')].map((label) => label.textContent)",
      );
      ["Kick", "Bass", "Clap", "Closed Hat"].forEach((name, index) => {
        expect((names as string[])[index]?.startsWith(name)).toBe(true);
      });
      const lanes = (frame as { lanes: Record<string, number>[] }).lanes;
      expect(lanes).toHaveLength(4);
      for (const lane of lanes) {
        expect(Math.max(...Object.values(lane).map(Math.abs))).toBeGreaterThan(
          0.1,
        );
      }
    } finally {
      await shown.context().close();
    }
  });
});

describe("the page's server", () => {
  // The status and content type of a raw request for `path`, unnormalised.
  function get(path: string): Promise<[number, string | undefined]> {
    const { hostname, port } = new URL(page.url);
    return new Promise((answered, failed) => {
      request({ hostname, port, path }, (response) => {
        response.resume();
        answered([response.statusCode ?? 0, response.headers["content-type"]]);
      })
        .on("error", failed)
        .end();
    });
  }

  test("serves the page and its module scripts with their content types", async () => {
    expect(await get("/")).toEqual([200, "text/html; charset=utf-8"]);
    const html = await (await fetch(page.url)).text();
    const script = /src="\.\/(assets\/[^"]+\.js)"/u.exec(html)?.[1];
    expect(script).toBeDefined();
    expect(await get(`/${script ?? ""}`)).toEqual([
      200,
      "text/javascript; charset=utf-8",
    ]);
  });

  // A browser refuses a stylesheet or a module script served as anything else, and the picture
  // would show the page unstyled or not at all.
  test("serves every file of the build with a content type for it", async () => {
    const files = readdirSync(web, { recursive: true, withFileTypes: true });
    for (const file of files.filter((entry) => entry.isFile())) {
      const path = join(file.parentPath, file.name).slice(web.length);
      expect([path, ...(await get(path))]).not.toContain(
        "application/octet-stream",
      );
    }
  });

  test("serves nothing outside its folder, nor a file it does not have", async () => {
    // A file beside the folder: an escaped "/" survives the address's own normalising and would
    // reach it.
    const beside = `${web}-beside.txt`;
    writeFileSync(beside, "outside");
    try {
      expect((await get(`/%2e%2e%2f${basename(beside)}`))[0]).toBe(404);
      expect((await get(`/..%2f${basename(beside)}`))[0]).toBe(404);
    } finally {
      rmSync(beside);
    }
    expect((await get("/missing.js"))[0]).toBe(404);
    expect((await get("/%E0%A4%A"))[0]).toBe(404);
  });
});
