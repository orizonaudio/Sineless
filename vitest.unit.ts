// The unit tests, in Node: run by vitest.config.ts, and by mutation testing
// (vitest.mutation.config.ts), which runs them with a Vitest of its own, so nothing here may import
// from Vitest.

// The tests that start POSIX scripts, hooks and CI tools under sh or bash, with stand-in commands
// written as shell scripts: Windows cannot start them, and the scripts they test run on Linux and
// macOS (check.ps1's are run under PowerShell on Linux), so scripts\check.ps1 leaves them there.
const posixScriptTests = [
  "ai-review-answers",
  "changed-code",
  "check-linux",
  "check-ps1",
  "check-sh",
  "ci-retry",
  "mutation-run",
  "queue-tested",
  "review-stop-hook",
  "stages-sh",
].map((name) => `scripts/tests/${name}.test.ts`);

export const unitTests = {
  name: "unit",
  include: [
    "protocol/tests/**/*.test.ts",
    "ui/tests/**/*.test.ts",
    "scripts/tests/**/*.test.ts",
  ],
  exclude: [
    "ui/tests/app/**",
    // Started in a real browser, by the shots project (vitest.config.ts).
    "scripts/tests/screenshot.test.ts",
    ...(process.platform === "win32" ? posixScriptTests : []),
  ],
};
