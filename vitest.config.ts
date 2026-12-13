import { fileURLToPath } from "node:url";

import { playwright } from "@vitest/browser-playwright";
import { defineConfig } from "vitest/config";

import { unitTests } from "./vitest.unit.ts";

// The app tests run the real page in WebKit (as WKWebView does on macOS) and Chromium (as
// WebView2 does on Windows). CHROMIUM_EXECUTABLE runs them in Chromium alone, with an installed
// browser, where Playwright cannot download its own.
const chromium = process.env["CHROMIUM_EXECUTABLE"];
// Chromium is Playwright's full build in its new headless mode (channel "chromium"), not its
// headless shell, which draws WebGL in software even where a GPU exists: the full build draws on
// the GPU, as WebView2 does (on a GPU-less machine it falls back to software).
const chromiumInstance = {
  browser: "chromium",
  provider: playwright({
    actionTimeout: 10000,
    launchOptions:
      chromium === undefined
        ? { channel: "chromium" }
        : { executablePath: chromium },
  }),
} as const;

export default defineConfig({
  test: {
    // vitest's default reporters (its "minimal" for coding agents left out), and one that fails an
    // app test project whose page stops making
    // progress, saying where: in browser mode the tests' timeouts run in the page, so a page that
    // stops never fails them (ui/tests/app/stall-watchdog.ts).
    reporters: [
      "default",
      ...(process.env["GITHUB_ACTIONS"] === "true" ? ["github-actions"] : []),
      "./ui/tests/app/stall-watchdog.ts",
    ],
    projects: [
      { test: unitTests },
      {
        // The pictures of the editor's page (scripts/screenshot.ts): Node starts Chromium and
        // drives the page built as a release builds it. Run by `npm run test:shots` and CI's shots
        // job, which install the browser; the unit project, which no browser is installed for,
        // leaves the file out.
        test: {
          name: "shots",
          include: ["scripts/tests/screenshot.test.ts"],
          testTimeout: 60000,
        },
      },
      {
        // The page's brand, as an official build has it (ui/vite.config.ts).
        resolve: {
          alias: {
            "@brand": fileURLToPath(new URL("./ui/src/brand", import.meta.url)),
          },
        },
        test: {
          name: "app",
          include: ["ui/tests/app/**/*.test.ts"],
          // ui/tests/app/trace-pictures.test.ts writes its pictures again instead of checking them.
          // On CI, a test whose page stops rendering is skipped (ui/tests/app/harness.ts).
          provide: {
            updateVectors: process.env["ORIZON_UPDATE_VECTORS"] === "1",
            ci: process.env["CI"] === "true",
          },
          // One page at a time: a page out of view gets no animation frames, which draw it.
          fileParallelism: false,
          // The page draws on animation frames; a busy machine draws them late.
          expect: { poll: { timeout: 5000 } },
          testTimeout: 30000,
          browser: {
            enabled: true,
            headless: true,
            // Clicks wait up to 10 s for the page, well within a test's 30 s: on a busy machine,
            // the page draws late.
            provider: playwright({ actionTimeout: 10000 }),
            instances:
              chromium !== undefined
                ? [chromiumInstance]
                : [{ browser: "webkit" }, chromiumInstance],
            // Wider than the editor's minimum width, as a host opens it.
            viewport: { width: 1200, height: 720 },
          },
        },
      },
    ],
  },
});
