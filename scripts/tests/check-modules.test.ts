// What the scripted REAPER tests conclude from a run's measure.txt
// (scripts/windows/Check-Modules.ps1): which copy of Sineless REAPER loaded, and whether it ran
// where the mode puts it. The script reads two text files only, so it runs under PowerShell on
// CI's Linux runners; where PowerShell is missing (macOS) these tests are skipped.
import { spawnSync } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { afterEach, describe, expect, test } from "vitest";

const script = resolve(import.meta.dirname, "../windows/Check-Modules.ps1");
const pwsh =
  spawnSync("pwsh", ["-NoProfile", "-Command", "exit 0"]).status === 0;

const build = String.raw`C:\dev\Sineless\build\release`;
const system = String.raw`C:\Program Files\Common Files\VST3`;
const binary = String.raw`\Sineless.vst3\Contents\x86_64-win\Sineless.vst3`;
// A line of measure.txt as Measure-Reaper.ps1 -Modules writes it.
const loaded = (process: string, folder: string) =>
  `  module in ${process} (4242): ${folder}${binary}`;

let folder: string | undefined;
afterEach(() => {
  if (folder !== undefined) {
    rmSync(folder, { recursive: true, force: true });
    folder = undefined;
  }
});

interface Run {
  // measure.txt's module lines; undefined for a run that left no measure.txt.
  modules: string[] | undefined;
  // The value of vstpath64 in the configuration's reaper.ini.
  pluginPath?: string;
  mode: "Default" | "Dedicated";
}

// The script's verdict on a run: its faults (the lines it returns) and its warnings.
const check = ({ modules, pluginPath = build, mode }: Run) => {
  folder = mkdtempSync(join(tmpdir(), "check-modules-"));
  writeFileSync(
    join(folder, "reaper.ini"),
    `[reaper]\nvstpath64=${pluginPath}\n`,
  );
  const measure = join(folder, "measure.txt");
  if (modules !== undefined) {
    writeFileSync(
      measure,
      [
        "17:26:10 editors-open private_mb=136,8 handles=512 threads=44",
        ...modules,
        String.raw`  module in reaper (4242): C:\Edge\EmbeddedBrowserWebView.dll`,
        "",
      ].join("\n"),
    );
  }
  const result = spawnSync(
    "pwsh",
    [
      "-NoProfile",
      "-File",
      script,
      "-Measure",
      measure,
      "-Config",
      folder,
      "-Mode",
      mode,
    ],
    // eslint-disable-next-line @typescript-eslint/naming-convention -- The variable's own name.
    { encoding: "utf8", env: { ...process.env, NO_COLOR: "1" } },
  );
  const lines = (result.stdout + result.stderr)
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line !== "");
  return {
    faults: lines.filter((line) => !line.startsWith("WARNING:")),
    warnings: lines.filter((line) => line.startsWith("WARNING:")),
  };
};

describe.skipIf(!pwsh)("the check of what REAPER loaded in a run", () => {
  test.each([
    { mode: "Default", process: "reaper" },
    { mode: "Dedicated", process: "reaper_host64" },
  ] as const)(
    "passes a $mode run of the build in $process",
    ({ mode, process: name }) => {
      expect(check({ modules: [loaded(name, build)], mode })).toEqual({
        faults: [],
        warnings: [],
      });
    },
  );

  test.each([
    {
      mode: "Default",
      process: "reaper_host64",
      where: /a process of its own/,
    },
    { mode: "Dedicated", process: "reaper", where: /REAPER's process/ },
  ] as const)(
    "reports a $mode run in which Sineless ran in $process",
    ({ mode, process: name, where }) => {
      const { faults } = check({ modules: [loaded(name, build)], mode });
      expect(faults).toHaveLength(1);
      expect(faults[0]).toMatch(where);
    },
  );

  test.each([
    { name: "no Sineless module", modules: [] },
    { name: "no measure.txt", modules: undefined },
  ])("reports a run that left $name", ({ modules }) => {
    const { faults } = check({ modules, mode: "Default" });
    expect(faults).toHaveLength(1);
    expect(faults[0]).toMatch(/no Sineless module is listed/);
  });

  test.each([
    {
      name: "the system's folder, the plugin path being the build's alone",
      from: system,
      pluginPath: build,
    },
    {
      name: "the system's folder, with REAPER's own entries for it in the path",
      from: system,
      pluginPath: String.raw`${build};%COMMONPROGRAMFILES%\VST3;%LOCALAPPDATA%\Programs\Common\VST3`,
    },
    {
      name: "a folder whose name only starts as the build's does",
      from: `${build}-old`,
      pluginPath: build,
    },
  ])(
    "warns that another copy than the build ran, from $name",
    ({ from, pluginPath }) => {
      const { faults, warnings } = check({
        modules: [loaded("reaper", from)],
        pluginPath,
        mode: "Default",
      });
      expect(warnings.join(" ")).toMatch(/not the build/);
      expect(faults).toEqual([]);
    },
  );

  test.each([
    { name: "forward slashes", pluginPath: "C:/dev/Sineless/build/release" },
    { name: "another case", pluginPath: build.toUpperCase() },
    { name: "a slash at the end", pluginPath: `${build}\\` },
    { name: "another folder before it", pluginPath: `C:\\other;${build}` },
  ])(
    "takes a module for the build when reaper.ini names its folder with $name",
    ({ pluginPath }) => {
      expect(
        check({
          modules: [loaded("reaper", build)],
          pluginPath,
          mode: "Default",
        }).warnings,
      ).toEqual([]);
    },
  );
});
