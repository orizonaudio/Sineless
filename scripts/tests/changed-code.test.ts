import { execFileSync, spawnSync } from "node:child_process";
import {
  mkdirSync,
  mkdtempSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { ESLint } from "eslint";
import * as prettier from "prettier";
import { afterEach, describe, expect, test } from "vitest";

import { changedFiles, changesCode, changesUnder } from "../changed-code.ts";

// Changes to documentation only, which CI does not check.
const documentation = [
  ["HOSTS.md"],
  ["CONTRIBUTING.md", "README.md", "engine/README.md"],
  [".github/PULL_REQUEST_TEMPLATE.md"],
  ["docs/ui/layout.html", "docs/ui/tokens/sineless-tokens.json"],
  ["docs/ui/images/layout.png", "docs/DESIGN.md"],
  ["docs/ui/layout.js", "docs/ui/tokens/sineless-tokens.css", "docs/ui/a.cpp"],
];

describe("a change", () => {
  test.each(documentation.map((files) => [files]))(
    "to documentation only, %j, skips the builds and tests",
    (files) => {
      expect(changesCode(files)).toBe(false);
    },
  );

  test.each([
    [["engine/src/Analyzer.cpp"]],
    [["README.md", "ui/src/app.ts"]],
    [["LICENSE"]], // The plugin bundles it.
    [[".github/ISSUE_TEMPLATE/bug.yml"]], // The format check covers it.
    [[".github/workflows/ci.yml"]],
    [["CMakeLists.txt"]],
    [["docs/ui/layout.html", "ui/src/styles.css"]],
    [["ui/docs/a.ts"]], // Only the top-level docs/ folder is documentation.
    [["docsite/index.html"]],
  ])("that touches code, %j, runs the builds and tests", (files) => {
    expect(changesCode(files)).toBe(true);
  });

  test("whose files could not be listed runs the builds and tests", () => {
    expect(changesCode(undefined)).toBe(true);
  });

  test("that lists no files runs the builds and tests", () => {
    expect(changesCode([])).toBe(true);
  });
});

describe("whether a change touches the Audio Unit's sources, which decides whether its mutation job runs", () => {
  test.each([
    [["formats/au/src/AudioUnit.cpp"]],
    [["README.md", "formats/au/src/AudioUnitView.mm"]],
  ])("%j does", (files) => {
    expect(changesUnder(files, "formats/au/src")).toBe(true);
  });

  test.each([
    [["formats/au/tests/AudioUnitTests.cpp"]],
    [["engine/src/Analyzer.cpp", "formats/au/CMakeLists.txt"]],
    [["autumn/src/a.cpp"]],
    [["formats/au/srcs/a.cpp"]],
  ])("%j does not", (files) => {
    expect(changesUnder(files, "formats/au/src")).toBe(false);
  });

  test("counts a change whose files could not be listed, or that lists none, as touching them, so a failure here never skips the job", () => {
    expect(changesUnder(undefined, "formats/au/src")).toBe(true);
    expect(changesUnder([], "formats/au/src")).toBe(true);
  });

  // CI's changes job asks both: whether code changed, which gates every build, and whether
  // formats/au/src did, which gates the Audio Unit's mutation job.
  test.each([
    ["engine/src/a.cpp", [], "true"],
    ["engine/src/a.cpp", ["formats/au/src"], "false"],
    ["formats/au/src/a.cpp", ["formats/au/src"], "true"],
    ["README.md", [], "false"],
  ])(
    "is printed for a change to %s, asked %j, as %s",
    (file, folder, printed) => {
      const repository = mkdtempSync(join(tmpdir(), "changed-code-"));
      const git = (...args: string[]) =>
        execFileSync("git", args, { cwd: repository, stdio: "ignore" });
      try {
        git("init", "-q");
        git("config", "user.email", "test@example.com");
        git("config", "user.name", "Test");
        mkdirSync(join(repository, file, ".."), { recursive: true });
        writeFileSync(join(repository, file), "a\n");
        git("add", ".");
        git("commit", "-q", "-m", "Add");
        writeFileSync(join(repository, file), "b\n");
        git("commit", "-q", "-am", "Change");
        const output = execFileSync(
          process.execPath,
          [
            join(import.meta.dirname, "..", "changed-code.ts"),
            "HEAD~1..HEAD",
            ...folder,
          ],
          { cwd: repository, encoding: "utf8" },
        );
        expect(output.trim()).toBe(printed);
      } finally {
        rmSync(repository, { recursive: true, force: true });
      }
    },
  );
});

describe("the files a change touches", () => {
  let repository: string | undefined;
  afterEach(() => {
    if (repository !== undefined) {
      rmSync(repository, { recursive: true, force: true });
    }
  });

  const git = (...args: string[]) =>
    execFileSync("git", args, { cwd: repository, stdio: "ignore" });

  // A repository with one commit holding a.cpp, then a second that renames it to a.md.
  const renamed = () => {
    repository = mkdtempSync(join(tmpdir(), "changed-code-"));
    git("init", "-q");
    git("config", "user.email", "test@example.com");
    git("config", "user.name", "Test");
    writeFileSync(join(repository, "a.cpp"), "int main() { return 0; }\n");
    git("add", "a.cpp");
    git("commit", "-q", "-m", "Add a.cpp");
    git("mv", "a.cpp", "a.md");
    git("commit", "-q", "-m", "Rename a.cpp to a.md");
    return repository;
  };

  test("include both sides of a rename, so a code file renamed to .md is code", () => {
    const files = changedFiles("HEAD~1..HEAD", renamed());
    expect(files).toEqual(expect.arrayContaining(["a.cpp", "a.md"]));
    expect(changesCode(files)).toBe(true);
  });

  test("are not known without a range, as in a run by hand", () => {
    expect(changedFiles("")).toBeUndefined();
  });

  test("are not known for a range git cannot list, as after a new branch's first push", () => {
    expect(
      changedFiles("0000000000000000000000000000000000000000..HEAD", renamed()),
    ).toBeUndefined();
  });
});

// A change to documentation alone skips CI, so no check a later change runs may read
// documentation: a file merged unchecked would fail that change's checks instead.
describe("documentation, which CI does not check", () => {
  const root = join(import.meta.dirname, "..", "..");
  const files = documentation.flat();
  // Only the top-level docs/ folder is documentation.
  const code = [
    "ui/src/app.ts",
    "ui/docs/a.ts",
    "engine/src/Analyzer.cpp",
    "editor/docs/a.cpp",
  ];

  test("is ignored by the format check, and code is not", async () => {
    const ignored = async (file: string) =>
      (
        await prettier.getFileInfo(join(root, file), {
          ignorePath: join(root, ".prettierignore"),
        })
      ).ignored;
    for (const file of files) {
      expect(await ignored(file), file).toBe(true);
    }
    for (const file of code.filter((file) => !file.endsWith(".cpp"))) {
      expect(await ignored(file), file).toBe(false);
    }
  });

  test("is not linted, and code is", async () => {
    const eslint = new ESLint({ cwd: root });
    const linted = async (file: string) =>
      !(await eslint.isPathIgnored(join(root, file))) &&
      (await eslint.calculateConfigForFile(join(root, file))) !== undefined;
    for (const file of files) {
      expect(await linted(file), file).toBe(false);
    }
    expect(await linted("ui/src/app.ts")).toBe(true);
    expect(await linted("ui/docs/a.ts")).toBe(true);
  });

  // The file lists are read from the scripts and the workflow, then run in a repository holding
  // C++ both in and outside docs/.
  test.each([
    ["scripts/check.sh"],
    ["scripts/check.ps1"],
    [".github/workflows/ci.yml"],
  ])("is not in %s's clang-format file list, and code is", (script) => {
    const line = readFileSync(join(root, script), "utf8")
      .split("\n")
      .find((text) => text.includes("ls-files -co --exclude-standard --"));
    expect(line, "the clang-format file list").toBeDefined();
    const pathspecs = [...(line ?? "").matchAll(/'([^']+)'/g)].map(
      (match) => match[1] ?? "",
    );
    const repository = mkdtempSync(join(tmpdir(), "changed-code-"));
    try {
      execFileSync("git", ["init", "-q"], { cwd: repository });
      const sources = [
        ...files.filter((file) => /\.(cpp|h|mm)$/.test(file)),
        ...code.filter((file) => file.endsWith(".cpp")),
      ];
      for (const file of sources) {
        mkdirSync(join(repository, file, ".."), { recursive: true });
        writeFileSync(join(repository, file), "int a;\n");
      }
      const listed = execFileSync(
        "git",
        ["ls-files", "-co", "--exclude-standard", "--", ...pathspecs],
        { cwd: repository, encoding: "utf8" },
      )
        .split("\n")
        .filter((file) => file !== "");
      expect(listed).toEqual(
        code.filter((file) => file.endsWith(".cpp")).sort(),
      );
    } finally {
      rmSync(repository, { recursive: true, force: true });
    }
  });
});

// ai-review.yml picks its reviewers from the files gh lists, with a grep of its own:
// review-rules alone for a change to documentation only, the same changes changesCode skips.
// The pattern is run as a JavaScript regular expression, which reads this one the same as grep
// -E, so the test needs no grep (Git for Windows does not put it on the PATH).
describe("ai-review's choice of reviewers", () => {
  const workflow = readFileSync(
    join(
      import.meta.dirname,
      "..",
      "..",
      ".github",
      "workflows",
      "ai-review.yml",
    ),
    "utf8",
  );
  const pattern = /grep -qvE '([^']+)'/.exec(workflow)?.[1];
  // The listing must page through every file: gh returns 30 a page.
  const filter =
    /gh api "repos\/\$REPO\/pulls\/\$number\/files" --paginate \\\s*--jq '([^']+)'/.exec(
      workflow,
    )?.[1];
  // grep -qv succeeds when a listed file is not documentation: the specialists for code run.
  const reviewsAsCode = (files: string[]) => {
    const documentation = new RegExp(pattern ?? "");
    return files.some((file) => !documentation.test(file));
  };

  test("reads the pattern and the file listing from the workflow", () => {
    expect(pattern).toBeDefined();
    expect(filter).toBeDefined();
  });

  test.each(
    [
      ...documentation,
      ["engine/src/Analyzer.cpp"],
      ["README.md", "ui/src/app.ts"],
      ["docs/ui/layout.html", "ui/src/styles.css"],
      ["ui/docs/a.ts"],
      ["docsite/index.html"],
    ].map((files) => [files]),
  )("agrees with changesCode on %j", (files) => {
    expect(reviewsAsCode(files)).toBe(changesCode(files));
  });

  // gh applies the --jq filter itself and prints strings raw, as jq -r does. jq is on CI's
  // runners; a machine without it skips this test.
  const jq = spawnSync("jq", ["--version"]).status === 0;
  // GitHub's response, as JSON: its keys are snake_case.
  test.skipIf(!jq).each([
    [
      "code moved into docs/, as code",
      '[{"filename": "docs/Analyzer.cpp", "previous_filename": "engine/src/Analyzer.cpp"}]',
      true,
    ],
    [
      "documentation moved within docs/, as documentation",
      '[{"filename": "docs/ui/layout.html", "previous_filename": "docs/layout.html"}, {"filename": "README.md"}]',
      false,
    ],
    [
      "a new file under docs/, as documentation",
      '[{"filename": "docs/ui/a.png"}]',
      false,
    ],
  ])("reviews %s", (_, response, asCode) => {
    const listed = execFileSync("jq", ["-r", filter ?? "."], {
      input: response,
      encoding: "utf8",
    })
      .split("\n")
      .filter((file) => file !== "");
    expect(reviewsAsCode(listed)).toBe(asCode);
  });
});
