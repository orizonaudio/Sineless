// The README's picture of the editor, taken from the release's page for a browser and attached to
// the release as Sineless-screenshot.png, the name every release gives it, so the README can show
// the latest release's (.github/workflows/release.yml). To change the picture, change readmeShot.
//   node scripts/release-screenshot.ts <web build folder> <picture.png>
import { readFileSync, writeFileSync } from "node:fs";

import { chromium } from "playwright";

import { defaultEditorWidth } from "../protocol/src/limits.ts";
import { serveFolder, shoot, type Shot } from "./screenshot.ts";

export const chosenSizeHeader = "editor/include/editor/ChosenSize.h";

// The editor's default height, which only its C++ header holds, read as the website reads it.
export function defaultEditorHeight(header: string): number {
  const height = /kDefaultHeight = (\d+)/u.exec(header)?.[1];
  if (height === undefined) {
    throw new Error(`No kDefaultHeight = <pixels> in ${chosenSizeHeader}`);
  }
  return Number(height);
}

// The song's mix in Multi (the Kick, the Bass, the Clap and the Closed Hat), Beats (the default time
// base), with the time cursors and their readout, at the editor's default size, at twice its pixels
// as on a Retina display.
export function readmeShot(height: number): Shot {
  return {
    settings: { displayMode: "multi", scene: "mix" },
    press: ["time-cursors"],
    // Late in the second bar, so the sweep has drawn nearly the whole screen since the bar line.
    at: 3.9,
    width: defaultEditorWidth,
    height,
    scale: 2,
  };
}

if (process.argv[1]?.endsWith("release-screenshot.ts") === true) {
  const [web, out] = process.argv.slice(2);
  if (web === undefined || out === undefined) {
    console.error(
      "Usage: node scripts/release-screenshot.ts <web build folder> <picture.png>",
    );
    process.exit(1);
  }
  const shot = readmeShot(
    defaultEditorHeight(readFileSync(chosenSizeHeader, "utf8")),
  );
  const server = await serveFolder(web);
  const browser = await chromium.launch();
  try {
    writeFileSync(out, await shoot(browser, server.url, shot));
  } finally {
    await browser.close();
    await server.close();
  }
  console.log(`release-screenshot: ${out}`);
}
