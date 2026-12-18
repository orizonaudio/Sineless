// The mock's starting state from the page's address: a page showing the editor in a browser (the
// website's reference) opens it in the state the address asks for, and an address it cannot read
// changes nothing.
import { describe, expect, test } from "vitest";

import type { SettingValue } from "../../protocol/src/messages.ts";
import {
  settingNames,
  settingOf,
  valueNames,
} from "../../protocol/src/setting-values.ts";
import type { SettingName } from "../../protocol/src/settings.ts";
import { mockOptionsFromQuery } from "../src/bridge/mock-options.ts";
import { mockScenes } from "../src/bridge/mock-song.ts";

// A value as an address writes it.
function asText(value: SettingValue): string {
  return Array.isArray(value) ? value.join(",") : String(value);
}

// The setting's default, and one other value it takes.
function valuesOf(name: SettingName): [SettingValue, SettingValue] {
  const setting = settingOf(name);
  switch (setting.kind) {
    case "number":
      return [setting.defaultValue, setting.maximum];
    case "enum": {
      const names = valueNames(setting.values);
      const first = names[setting.defaultValue] ?? "";
      return [first, names.find((value) => value !== first) ?? first];
    }
    case "flags": {
      const names = valueNames(setting.values);
      const all = names.filter(
        (_, index) => (setting.defaultValue & (1 << index)) !== 0,
      );
      return [all, all.length === names.length ? names.slice(0, 1) : names];
    }
  }
}

// A value of the right form that the setting refuses.
function refusedText(name: SettingName): string {
  const setting = settingOf(name);
  switch (setting.kind) {
    case "number":
      return String(setting.maximum + 1);
    case "enum":
      return "nonsense";
    case "flags":
      return `${valueNames(setting.values)[0] ?? ""},nonsense`;
  }
}

const settingsFrom = (search: string) =>
  mockOptionsFromQuery(search).settings ?? {};

describe("mock options from the address", () => {
  test.each(settingNames)(
    "%s starts at the value the address names",
    (name) => {
      for (const value of valuesOf(name)) {
        const query = new URLSearchParams({ [name]: asText(value) });
        expect(settingsFrom(`?${query}`)).toEqual({ [name]: value });
      }
    },
  );

  test.each(settingNames)(
    "%s keeps its default when the address names a value it refuses",
    (name) => {
      const query = new URLSearchParams({ [name]: refusedText(name) });
      expect(settingsFrom(`?${query}`)).toEqual({});
    },
  );

  test.each(settingNames)(
    "%s keeps its default when the address leaves its value empty",
    (name) => {
      expect(settingsFrom(`?${name}=`)).toEqual({});
      expect(settingsFrom(`?${name}=%20`)).toEqual({});
    },
  );

  // Number() would read each as a number the vertical scale accepts (-60 to +6 dB); the address
  // writes a number as decimal text only.
  test.each(["0x5", "1e-3", ".5", "+1", "5."])(
    "a number written as %s is refused",
    (text) => {
      expect(
        settingsFrom(`?verticalScale=${encodeURIComponent(text)}`),
      ).toEqual({});
    },
  );

  test("an enum named by its number is refused", () => {
    expect(settingsFrom("?displayMode=1")).toEqual({});
  });

  test("a name that is no setting is ignored, and the settings around it kept", () => {
    expect(settingsFrom("?nonsense=1&displayMode=multi&barcode")).toEqual({
      displayMode: "multi",
    });
  });

  // Release versions such as 0.11.0 have parts of more than one digit, in any place.
  test("About reports the version the address names, if it is a release's", () => {
    for (const version of [
      "1.2.3",
      "0.11.0",
      "10.0.0",
      "1.2.34",
      "12.34.567",
    ]) {
      expect(mockOptionsFromQuery(`?version=${version}`).about).toEqual({
        version,
        contact: true,
      });
    }
    for (const version of ["1.2", "v1.2.3", "1.2.3-beta", ""]) {
      expect(mockOptionsFromQuery(`?version=${version}`).about).toBeUndefined();
    }
  });

  test.each(Object.keys(mockScenes))(
    "the song's %s scene starts as the address names it",
    (scene) => {
      expect(
        mockOptionsFromQuery(`?scene=${scene}&displayMode=multi`),
      ).toMatchObject({
        scene,
        settings: { displayMode: "multi" },
      });
    },
  );

  test("a scene the song does not have leaves the mock's own tracks", () => {
    for (const search of [
      "?scene=nope",
      "?scene=",
      "?scene=MIX",
      "?scene=toString",
    ]) {
      expect(mockOptionsFromQuery(search).scene).toBeUndefined();
    }
  });
});
