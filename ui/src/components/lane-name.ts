import { laneName } from "../view/lanes.ts";
import { cutName } from "./cut-name.ts";

// A lane's name as it is shown wherever a lane is named: the name alone, or, for one of several
// instances on a track, the name with its number small and lowered after it (styled, as the
// embedded fonts have no subscript digits) and, for a screen reader, the words that say what the
// number is. A name too long for its place is cut in the middle (cut-name.ts), whole to a screen
// reader; `live` where it stays on screen, so it follows its width and rolls under the pointer.
export function laneNameNodes(
  lane: {
    readonly name: string;
    readonly instance: number;
  },
  live: boolean,
  trigger?: HTMLElement,
): HTMLElement[] {
  const { name: text, number, spoken } = laneName(lane);
  const name = cutName(
    text,
    trigger === undefined ? { live } : { live, trigger },
  );
  if (number === undefined || spoken === undefined) {
    return [name];
  }
  const shown = document.createElement("span");
  shown.className = "instance";
  shown.setAttribute("aria-hidden", "true");
  shown.textContent = number;
  const said = document.createElement("span");
  said.className = "visually-hidden";
  said.textContent = spoken;
  const whole = document.createElement("span");
  whole.className = "lane-name";
  whole.append(name, shown, said);
  return [whole];
}
