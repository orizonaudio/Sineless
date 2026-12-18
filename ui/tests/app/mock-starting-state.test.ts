// The page in a browser, started on the transport main.ts starts it on: with no native channel it
// runs on the mock, in the state the page's address names (the website's reference opens each
// area of the window this way), and its About reports the version the address names.
import { describe, expect, test } from "vitest";
import { userEvent } from "vitest/browser";

import { browserTransport } from "../../src/bridge/browser-transport.ts";
import { MockTransport } from "../../src/bridge/mock-transport.ts";
import { byId, multiSummary, settle, startApp } from "./harness.ts";

// A browser window with no native channel, at `search`; the test's own window may carry the test
// browser's globals, and its address is the test runner's.
function windowAt(search: string): Window {
  return { location: { search } } as unknown as Window;
}

// The value a field shows: its summary stacks every label and marks the one shown.
const shown = (id: string) => byId(id).querySelector(".on")?.textContent;

async function startAt(search: string): Promise<void> {
  const transport = browserTransport(windowAt(search));
  if (!(transport instanceof MockTransport)) {
    throw new Error("a browser with no native channel runs on the mock");
  }
  await startApp({}, transport);
  await settle();
}

describe("the page in a browser, started from its address", () => {
  test("opens in the settings the address names", async () => {
    await startAt("?displayMode=multi&compare=on&timeBase=trigger");
    expect(window.orizonDebug?.snapshot?.settings).toMatchObject({
      displayMode: "multi",
      compare: "on",
      timeBase: "trigger",
    });
    expect(shown("mode-summary")).toBe("Multi");
    expect(shown("time-base-summary")).toBe("Trig");
    expect(byId("trigger-group").hidden).toBe(false);
    expect(window.orizonDebug?.lastFrame?.comparison).toBeDefined();
  });

  test("opens in the defaults with no address", async () => {
    await startAt("");
    expect(shown("mode-summary")).toBe("Single");
    expect(window.orizonDebug?.lastFrame?.comparison).toBeUndefined();
  });

  test("reports in About the version the address names", async () => {
    await startAt("?version=1.2.3");
    await userEvent.click(byId("about-details"));
    expect(byId("about-version").textContent).toBe("1.2.3");
  });

  // The song (mock-song.ts) the pictures of the editor and the website's live plugin show.
  const laneNames = () =>
    [...byId("lane-labels").querySelectorAll(".lane-label")].map(
      (label) => label.textContent,
    );

  test("plays the song's mix the address names: the Kick, the Bass, the Clap and the Closed Hat, of twelve", async () => {
    await startAt("?scene=mix&displayMode=multi");
    const names = laneNames();
    expect(names).toHaveLength(4);
    ["Kick", "Bass", "Clap", "Closed Hat"].forEach((name, index) => {
      expect(names[index]?.startsWith(name)).toBe(true);
    });
    expect(multiSummary()).toBe("4 of 12");
  });

  test("plays the Sub before its compressors against the Sub after them, with their difference", async () => {
    await startAt(
      "?scene=sub-compressor&displayMode=multi&compare=on&compareLane=difference",
    );
    const names = laneNames();
    // This instance first, as the engine numbers the three on the Sub's track.
    expect(names[0]).toMatch(/^Sub1, instance 1/u);
    expect(names[1]).toMatch(/^Sub3, instance 3/u);
    expect(names[2]?.startsWith("Difference")).toBe(true);
  });

  test("tells a page embedding it the scene it plays, and none for a scene it does not have", async () => {
    await startAt("?scene=kick-sub");
    expect(window.orizonDebug?.scene).toBe("kick-sub");
    await startAt("?scene=nope");
    expect(window.orizonDebug?.scene).toBeUndefined();
  });
});
