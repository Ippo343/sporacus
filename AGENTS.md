# Sporacus

**Be as concise as possible**: in chat (no preamble, no restating the task, no filler) and in code (the smallest
change that does the job, no speculative abstraction, no comments that narrate).

## What this is

PlatformIO + Arduino firmware (C++17) for an ESP32-S3-Zero that keeps a mushroom fruiting box humid and
ventilated, records what happened and is run from a phone. [`PLAN.md`](PLAN.md) holds the features, architecture,
flash layout and build order.

## Orientation

| if you are… | read |
|---|---|
| changing behaviour or starting a task | `PLAN.md` |
| working on the web app or its interface | [`docs/web-api.md`](docs/web-api.md), [`tools/simulator`](tools/simulator/README.md) |
| using or extending the serial console, or testing on the board | [`docs/console.md`](docs/console.md) |
| touching the flash layout | `partitions/sporacus_4mb.csv`, `include/flash-layout.h`, `build-scripts/flash_layout_guard.py` |
| finishing a branch | [`.claude/skills/prep-pr/SKILL.md`](.claude/skills/prep-pr/SKILL.md) |

Otherwise search: headers `include/<topic>.h`, implementations `src/<topic>.cpp`, tests `test/**/test_<topic>.cpp`. The web app is `web/`
(embedded in flash as one page, `build-scripts/web_bundle.py`), its tests `test/web/`.

## Invariants

- **Pure core, thin device edge**: logic lives in dependency-free headers that the host tests compile; the half
  that touches Arduino, WiFi or flash stays in `src/`.
- Fixed-width integers: `int32_t`/`uint32_t`/…, never bare `int`/`long`/`unsigned` (`long` is 64-bit on some test
  hosts). `char` is for text only. `int main` in tests and library signatures are the exceptions.
- Nothing after `setup()` blocks: no blocking loop, no waiting for network or flash, and no `delay()` beyond the
  one-tick yield that ends `loop()`. The one exception: a history sector erase stalls it for up to 0.4 s.

## How the work gets done

| Role | Model | Does | Does not |
|---|---|---|---|
| Coordinator | Opus | Splits the work, writes briefs, reviews finished PRs, reports to the user | Write implementation code |
| Implementer | Sonnet subagent | One task on one branch, takes it through `/prep-pr` | Merge |
| Reviewer | A different, fresh Sonnet subagent | Reviews the branch without seeing the implementer's conversation | Edit the code |

- One task at a time, to stretch the usage limit, in its own worktree.
- At most 3 review rounds, a new reviewer each. If round 3 still finds a real problem, stop: the coordinator
  splits the task smaller before retrying.
- **The coordinator merges** after review and a green sweep, under the user's standing authorization of 2026-12-26,
  until revoked (then the user approves every merge). Unmerged work can be stacked on.
- **Anything with a look** (web UI, status light): the user's visual sign-off comes before the PR. Exception: the web app may be
  merged once the coordinator has compared it with the approved mockups; leave screenshots for the user.

## Workflow

1. **Branch** off `origin/main` (`git switch -c <branch> origin/main`).
2. **Commits**: logically isolated, independently revertable, each explaining *why*.
3. **Finish → `/prep-pr`, unasked.** It reviews, folds history, verifies every commit and opens the PR.
4. **Implementers never merge.** Report the URL and stop.

## Build and test

Run from PowerShell (Git Bash's PATH shadows the compiler the native build needs):

```
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" test -e native         # host tests
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e esp32_s3_zero   # firmware
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" -m unittest discover -s tools/hardware-tests   # harness
npm run test:web                                             # web app logic, needs Node
```

There is no CI: these runs are the only checks. The user has authorized the full sweep on battery until revoked:
run `verify-commits.ps1 -AllowBattery` and open a normal PR (if revoked, the skill's "On battery" applies). `pio run -t erase` wipes the settings and history too.

Formatting: install the clang-format hook once per clone with
`cp build-scripts/pre-commit.hook .git/hooks/pre-commit` (needs `clang-format` on PATH).
