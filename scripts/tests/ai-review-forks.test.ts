// A pull request from a fork gets no secrets, so a maintainer starts its AI review by commenting
// "/ai-review". Since claude-code-action 1.0.288 the action skips every event on a fork's pull
// request unless the step sets allow_fork_prs: "true"; the review then has no findings list and
// the required ai-review check ends in error, leaving a fork's pull request only a waive.
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { describe, expect, test } from "vitest";

const root = join(import.meta.dirname, "..", "..");
const workflow = readFileSync(
  join(root, ".github", "workflows", "ai-review.yml"),
  "utf8",
);

// The gate's clause for a comment, up to the closing parenthesis of its condition.
const commentClause =
  /\(github\.event_name == 'issue_comment'[\s\S]*?author_association\)\)/u.exec(
    workflow,
  )?.[0] ?? "";

// Each step that runs the action: the file cut at every step's start, then those that use it.
const actionSteps = workflow
  .split(/^(?= {6}- )/mu)
  .filter((step) => /^\s+uses: anthropics\/claude-code-action@/mu.test(step));
const stepName = (step: string) =>
  /name: (.+)$/mu.exec(step)?.[1] ?? step.slice(0, 40);

describe("a maintainer's /ai-review on a fork's pull request", () => {
  test("passes the gate whatever repository the pull request's branch is in", () => {
    expect(commentClause).toContain(
      "startsWith(github.event.comment.body, '/ai-review')",
    );
    expect(commentClause).not.toContain("head.repo");
  });

  test("finds the review's steps that run the action", () => {
    expect(actionSteps.map(stepName)).toEqual(
      expect.arrayContaining(["Find", "Verify"]),
    );
  });

  test.each(actionSteps.map((step) => [stepName(step), step]))(
    "runs the %s step rather than skipping it",
    (_name, step) => {
      expect(step).toMatch(/^\s+allow_fork_prs: "true"$/mu);
    },
  );
});
