// scripts/macos-signing.sh: a release is signed with a Developer ID and notarized, or its run fails;
// it never falls back to an ad hoc signature, which macOS quarantines (Open Anyway, xattr). Run for
// real in bash, with security, codesign and xcrun stubbed (check-harness.ts).
import { afterEach, describe, expect, test } from "vitest";

import { Layout, variables } from "./check-harness.ts";

const application = "Developer ID Application: Example Developer (ABCDE12345)";
const installer = "Developer ID Installer: Example Developer (ABCDE12345)";
const identities = [
  `  1) 1111111111111111111111111111111111111111 "${application}"`,
  `  2) 2222222222222222222222222222222222222222 "${installer}"`,
  "     2 valid identities found",
].join("\n");

// codesign -dvv of a bundle signed as a release must be.
const signature = (lines: Record<string, string> = {}) =>
  Object.entries({
    authority: `Authority=${application}`,
    team: "TeamIdentifier=ABCDE12345",
    timestamp: "Timestamp=13 Dec 2026 at 16:03:29",
    ...lines,
  })
    .map(([, line]) => line)
    .filter(Boolean)
    .join("\n");

// The three inputs that turn signing on, with the values a signed run gives them.
const inputs: [string, string][] = [
  ["SIGN_APP_IDENTITY", application],
  ["SIGN_INSTALLER_IDENTITY", installer],
  ["NOTARY_PROFILE", "sineless"],
];

let layout: Layout | undefined;
afterEach(() => {
  layout?.remove();
  layout = undefined;
});

// Sources the script as scripts/package.sh does, under the same shell options, and runs `command`.
// Every input is given, empty unless set, so the developer's own environment cannot leak in.
const run = (command: string, env: [string, string][] = []) => {
  layout ??= new Layout(
    ["scripts/macos-signing.sh"],
    ["security", "codesign", "xcrun"],
  );
  return layout.run(
    ["-c", `set -euo pipefail; source scripts/macos-signing.sh; ${command}`],
    variables(
      ...inputs.map(([name]): [string, string] => [name, ""]),
      ["REQUIRE_DEVELOPER_ID", ""],
      ["NOTARY_KEYCHAIN", ""],
      ["STUB_IDENTITIES", identities],
      ...env,
    ),
  );
};

describe("signing_mode", () => {
  // Every subset of the three inputs, with and without REQUIRE_DEVELOPER_ID.
  const cases = [0, 1, 2, 3, 4, 5, 6, 7].flatMap((mask) => {
    const given = inputs.filter((_, bit) => (mask & (1 << bit)) !== 0);
    const missing = inputs.filter((input) => !given.includes(input));
    return [false, true].map((required) => ({
      name: `${given.map(([input]) => input).join(" and ") || "no input"} set${required ? ", signing required" : ""}`,
      given,
      missing,
      required,
    }));
  });

  test.each(cases.map((testCase) => [testCase.name, testCase] as const))(
    "%s",
    (_, { given, missing, required }) => {
      const result = run(
        "signing_mode",
        required ? [...given, ["REQUIRE_DEVELOPER_ID", "1"]] : given,
      );
      if (missing.length === 0) {
        // Every input: the release is signed with the Developer ID.
        expect(result.status).toBe(0);
        expect(result.output.trim()).toBe("developer-id");
      } else if (given.length === 0 && !required) {
        // None, as in a pull request's dry run: ad hoc, as before.
        expect(result.status).toBe(0);
        expect(result.output.trim()).toBe("ad-hoc");
      } else if (given.length === 0) {
        // None where a signed release is required: the run stops instead of shipping ad hoc.
        expect(result.status).not.toBe(0);
        expect(result.output).toContain("must be signed with a Developer ID");
      } else {
        // Some but not all, as a misconfigured run: it stops and names what is missing.
        expect(result.status).not.toBe(0);
        for (const [input] of missing) {
          expect(result.output).toContain(input);
        }
      }
    },
  );

  test.each([
    ["the application identity", application],
    ["the installer identity", installer],
  ])("refuses to sign when the keychain lacks %s", (_, absent) => {
    const result = run("signing_mode", [
      ...inputs,
      [
        "STUB_IDENTITIES",
        identities
          .split("\n")
          .filter((line) => !line.includes(absent))
          .join("\n"),
      ],
    ]);
    expect(result.status).not.toBe(0);
    expect(result.output).toContain(absent);
  });
});

describe("sign_bundle", () => {
  test("signs a dry run's bundle ad hoc", () => {
    const result = run("sign_bundle ad-hoc Sineless.vst3");
    expect(result.status).toBe(0);
    expect(result.calls).toContain("codesign --force --sign - Sineless.vst3");
  });

  test("signs a release's bundle with the Developer ID, the hardened runtime and a timestamp", () => {
    const result = run("sign_bundle developer-id Sineless.component", [
      ...inputs,
      ["STUB_SIGNATURE", signature()],
    ]);
    expect(result.status).toBe(0);
    expect(result.calls).toContain(
      `codesign --force --options runtime --timestamp --sign ${application} Sineless.component`,
    );
    expect(result.calls.join("\n")).not.toContain("--deep");
  });

  test.each([
    // Without a timestamp the signature stops being trusted when the certificate expires.
    ["no secure timestamp", { timestamp: "" }],
    ["another team", { team: "TeamIdentifier=ZZZZZ99999" }],
    ["an ad hoc signature", { authority: "Signature=adhoc" }],
  ])("refuses a release's bundle signed with %s", (_, lines) => {
    const result = run("sign_bundle developer-id Sineless.vst3", [
      ...inputs,
      ["STUB_SIGNATURE", signature(lines)],
    ]);
    expect(result.status).not.toBe(0);
  });
});

describe("notarize", () => {
  const answer = (status: string) =>
    `{"message":"Processing complete","id":"0f8c3b52-1111-2222-3333-444455556666","status":"${status}"}`;

  test("accepts a submission Apple accepted, and prints its log", () => {
    const result = run("notarize Sineless.pkg", [
      ...inputs,
      ["STUB_NOTARY_ANSWER", answer("Accepted")],
    ]);
    expect(result.status).toBe(0);
    expect(result.output).toContain("The notarization log");
  });

  test.each([
    ["Invalid", answer("Invalid")],
    // The wait ran out: Apple has not answered, so the release is not notarized yet.
    ["still In Progress", answer("In Progress")],
  ])("fails a submission %s, and prints its log", (_, notaryAnswer) => {
    const result = run("notarize Sineless.pkg", [
      ...inputs,
      ["STUB_NOTARY_ANSWER", notaryAnswer],
    ]);
    expect(result.status).not.toBe(0);
    expect(result.output).toContain("The notarization log");
  });

  // The release workflow stores the profile in a keychain of its own (NOTARY_KEYCHAIN); a local
  // run finds it in the default keychain. notarytool must be pointed at the profile's keychain, or
  // it cannot find the profile and the release is never notarized.
  test.each([
    [
      "in the release's own keychain",
      "/runner/temp/developer-id.keychain-db",
      "--keychain-profile sineless --keychain /runner/temp/developer-id.keychain-db",
    ],
    ["in the default keychain", "", "--keychain-profile sineless"],
  ])("finds the notarization profile %s", (_, keychain, profile) => {
    const result = run("notarize Sineless.pkg", [
      ...inputs,
      ["NOTARY_KEYCHAIN", keychain],
      ["STUB_NOTARY_ANSWER", answer("Accepted")],
    ]);
    expect(result.status).toBe(0);
    const submit = result.calls.find((call) =>
      call.startsWith("xcrun notarytool submit "),
    );
    expect(submit).toContain(`Sineless.pkg ${profile} --wait`);
    expect(result.calls).toContain(
      `xcrun notarytool log 0f8c3b52-1111-2222-3333-444455556666 ${profile}`,
    );
  });
});
