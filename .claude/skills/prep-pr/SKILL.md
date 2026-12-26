---
name: prep-pr
description: >-
  Turn the current branch into a review-ready pull request: review the whole diff with a fresh
  subagent and fix what it finds (at most 3 rounds), fold history, verify the tip and every commit,
  push and open the PR; a stack of PRs when the branch holds several independent items. On battery
  it sweeps anyway while the user's authorization stands. Invoke as soon as a line of work is
  finished, or when the user says "prep a PR", "get this PR-ready", "open the PR".
---

# prep-pr

Phases 0-5 run when the branch is ready; Phase 6 merges and cleans up. There is no CI: Phase 4
is the **only** thing that tests a PR, single-commit ones included.

Scripts are in this skill's `scripts/`; run them from PowerShell with
`powershell -NoProfile -ExecutionPolicy Bypass -File .claude/skills/prep-pr/scripts/<name>.ps1`.

## One change, or several

Decide from `git log --oneline origin/main..HEAD`.

- **One change** (however many commits): fold, sweep, one PR.
- **Several independently revertable items**: a stack, one branch per item on top of the previous,
  never one fat PR.

  ```
  git switch -c <item-1> origin/main    # bottom; edit, commit
  git switch -c <item-2>                # on top; edit, commit
  ```

  Create the branch before editing. Order is merge order, so a fix sits above what it fixes. Every
  layer is one commit and must build and pass on its own. Autosquash with `--update-refs` so lower
  branches follow, and do not fold (it would squash across layers). Check the chain before pushing
  (`git rev-parse <item-n>^` is `<item-(n-1)>`).

## Phase 0: orient

- Refuse to run on `main`. Run `git fetch origin`; the base is `origin/main` unless the user says
  otherwise (local `main` may be stale, or checked out in another worktree).
- `git status --porcelain` must be clean: commit or stash.
- Read `git log --oneline origin/main..HEAD` and all of `git diff origin/main...HEAD` first.
- Power state, said once: `(Get-CimInstance -Namespace root\wmi -ClassName BatteryStatus).PowerOnline`.
  `False` is **on battery**. No instance, or a probe error, is AC.

## Phase 1: code review (fresh subagent)

The author shares the diff's blind spots, so never review inline. Start a **new** Sonnet subagent
(`Agent`, `subagent_type: general-purpose`, `model: sonnet`, never a fork). It gets only the base
and head, `PLAN.md` and the brief below, never your reasoning. It does not edit the code. If you
cannot start one, commit, stop before pushing and return with the first line `READY FOR REVIEW`;
the coordinator runs the review and sends back the findings.

The brief says not to trust commit messages or the author's tests as proof, and asks for:

1. **Diff pass**: correctness bugs, races, off-by-one, null paths; missing or thin tests; dead,
   redundant or misleading code, config and comments; footguns. No style nits the formatter owns.
2. **Interaction pass**: list the features and states the change can meet, read each one's code and
   say what happens when they collide. Start from this list, skipping what does not exist yet:
   - manual override (start, expiry, reboot during it);
   - output limits (max run, min rest, off at boot);
   - fresh-air cycle, cooling and mist spread overlapping a mist pulse;
   - sensor failure, stuck sensor, readings out of range;
   - clock unknown, then set or changed;
   - WiFi loss, reconnect, access-point changes;
   - history writes (power cut, wrap-around, flash layout);
   - settings persistence (defaults, bad values, reboot);
   - the simulator;
   - every other entry point to the same action (web, serial, timer): same guards?

   For each new state, ask what resets it and what reads it from another task.

The reply is a **verdict table**: one row per changed file and per feature touched, each `ok` or
`finding`, with `file:line`, severity (`high`/`medium`/`low`) and the concrete trigger for every
finding, plus a "not covered" list. A missing row is a failure: cover it.

Confirm every finding (build, run, grep) before acting; drop what does not hold.

## Phase 2: fix

Minimal fixes, no opportunistic refactors. Commit each as `git commit --fixup=<sha-it-belongs-to>`.

A fix is new code, so review again with another fresh subagent, scoped to the fixups, until a round
confirms nothing `medium` or higher. **At most 3 rounds.** If round 3 still does, stop and report:
the task is mis-shaped and the coordinator splits it. `low` findings are fixed if trivial, else
listed in the PR body; they never cause another round.

## Phase 3: fold history (never deferred)

```
git -c sequence.editor=true rebase -i --autosquash origin/main    # a stack: add --update-refs
```

Then keep a commit only if `git revert` of it alone leaves a coherent tree **and** a reviewer would
want it as its own diff. Fold plumbing, partial steps, tests and docs for code from the same
branch, and "fix build" follow-ups into their parent; never across unrelated behaviours. Carry the
folded commits' *why* into the surviving message.

```
fold-commits.ps1 -List
fold-commits.ps1 -Keep <sha>,<sha> [-DryRun]     # the first commit must be kept
```

It folds everything not kept and asserts the final tree is unchanged.

## Phase 4: verify

**Battery:** the user has authorized the full sweep on battery until revoked. Add `-AllowBattery` to
`verify-commits.ps1` and open a normal PR. If revoked, skip this phase on battery and follow "On battery" below.

**Anything with a look** (web UI, status light) needs the user's visual sign-off before this.

```
verify-commits.ps1                   # tip, then every other commit
verify-commits.ps1 -Stage tip        # resume: one stage
verify-commits.ps1 -From <sha>       # resume: history from here
```

The tip gets the native tests, the harness tests, the web tests and an ESP32-S3 build; earlier
commits the test suites. Harness tests run only where they exist, web tests where `package.json` does. It does not trust `pio test`'s exit code: a
program that runs zero cases exits 0. Logs stay in `.pio/verify/logs/`; read them before re-running.
On a RED, fixup into the commit at fault, autosquash, re-run with `-From <first rewritten sha>`.
For a stack, run it from the top layer, then `-Stage tip` with each lower layer checked out, so
every layer gets a firmware build.

Prose-only changes (`*.md`) skip the sweep; changes to the skill's scripts do not.

## Phase 5: push and open the PR

- `git push -u origin <branch>`. After a rewrite, `git push --force-with-lease`; if the remote
  branch was deleted by an earlier merge, check the local ref and push plainly.
- `gh pr create --base main --title "<outcome, one line>" --body "<body>"`. The body says what
  changed and why, what was verified (and the timing), what was **not** tried on real hardware,
  any `low` findings left, one `Closes #N` line per issue (GitHub reads only the first after a
  keyword), and the attribution line from your instructions.
- **Stack**: push each layer, `gh stack link <item-1> … <item-n>` (bottom to top), then give every
  PR a real title and body (`gh pr edit`), including its place in the stack.
- **Report the URL(s) and stop. Never merge.**

### On battery

Only if the authorization in Phase 4 has been revoked. Open a **draft** (`--draft`; each layer of a stack) whose body **opens** with:

```markdown
## BLOCKED - verification sweep not run

Prepped on battery: no sweep has been run over this branch's commits. Do not merge until:

- [ ] On AC, from the branch: `verify-commits.ps1` is GREEN
- [ ] Any RED fixed, folded into its commit, and pushed with `--force-with-lease`
- [ ] `gh pr ready <n>`, and this section replaced by what was verified
```

Say exactly what did run during development, and claim nothing more. If GitHub refuses drafts for
the repo, open a normal PR with `[BLOCKED]` in front of the title and the same section.

Closing it out later, on AC: run the list above; on a RED, fix the branch (fixup, autosquash,
`-From`), not just the PR.

## Phase 6: merge and clean up

Not the implementer's job. The coordinator merges after review and a green sweep, under the user's
standing authorization of 2026-12-26, until revoked (then only with the user's explicit approval of
that PR, or of the stack). Never while the body still opens with the BLOCKED section.

- If the branch has its own worktree, `git worktree remove` it first.
- `gh pr merge <n> --merge --delete-branch`. If GitHub reports conflicts: `git fetch origin`,
  rebase onto `origin/main`, re-run Phase 4, `git push --force-with-lease`, merge.
- Stack: `gh stack merge <stack> --yes --merge`. If refused, merge bottom-up one at a time,
  retargeting the next PR to `main` first (`gh pr edit <n> --base main`).
- Then, in the primary checkout: `git checkout main`, `git pull --ff-only` and
  `git branch -d <branch>` (every layer).

## Conventions

Never `--no-verify`, never bypass signing. If the clang-format hook rewrites files, let it.
