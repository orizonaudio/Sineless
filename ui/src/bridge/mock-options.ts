// The mock's starting state, read from the page's address, so that a page showing the editor in a
// browser (the website's reference) can open it in the state it describes: each setting by its
// protocol name, the version About reports, and the song's scene it plays (mock-song.ts). The plugin's own page never reads it: there the
// native channel exists and the mock is not made (browser-transport.ts).
import type { SettingValue } from "../../../protocol/src/messages.ts";
import {
  isSettingName,
  isValidSettingValue,
  settingOf,
} from "../../../protocol/src/setting-values.ts";
import type { SettingName } from "../../../protocol/src/settings.ts";
import { isMockScene } from "./mock-song.ts";
import type { MockOptions } from "./mock-transport.ts";

// Decimal text only: Number() would also take "", " " (both 0) and "0x10".
const decimal = /^-?\d+(\.\d+)?$/u;
// A release's version, as its tag names it.
const releaseVersion = /^\d+\.\d+\.\d+$/u;

// A setting's value as the address writes it: an enum value by its name, flags as names separated
// by commas, a number as decimal text. Undefined where the text is no such value.
function settingValue(name: SettingName, text: string): unknown {
  switch (settingOf(name).kind) {
    case "number":
      return decimal.test(text) ? Number(text) : undefined;
    case "enum":
      return text;
    case "flags":
      return text.split(",");
  }
}

// The options for the mock from a query string such as "?displayMode=multi&version=1.2.3&scene=mix".
// A setting the protocol does not name, or a value it would refuse, is left out, as the mock leaves
// out an invalid setSetting; so is a version that is not x.y.z, and a scene the song does not have
// (the mock then plays its own test tracks).
export function mockOptionsFromQuery(search: string): MockOptions {
  const query = new URLSearchParams(search);
  const settings: Partial<Record<SettingName, SettingValue>> = {};
  for (const [name, text] of query) {
    if (!isSettingName(name)) {
      continue;
    }
    const value = settingValue(name, text);
    if (isValidSettingValue(name, value)) {
      settings[name] = value;
    }
  }
  const version = query.get("version");
  const scene = query.get("scene");
  return {
    settings,
    ...(scene !== null && isMockScene(scene) ? { scene } : {}),
    ...(version !== null && releaseVersion.test(version)
      ? { about: { version, contact: true } }
      : {}),
  };
}
