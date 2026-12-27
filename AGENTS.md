# Guidance for AI Coding Agents

This file is the entry point for AI agents working in this repository. It
summarises the rules and links to the documents that hold the details. When
this file and a linked document disagree, the linked document wins; update
this file to match.

> **In-flight work:** if `HANDOFF.md` exists at the repository root, read it
> before anything else. It is the live status left by the previous agent
> (local only, never committed); keep it current as you work.

## Read First

| Document | What it covers |
| :-- | :-- |
| [`README.md`](README.md) | What VMX is, what each platform supports, the quick start |
| [`CONTRIBUTING.md`](CONTRIBUTING.md) | How to work on a change, commits, third-party code |
| [`docs/architecture.md`](docs/architecture.md) | The design, and pages for [Windows](docs/windows-architecture.md), [macOS](docs/macos-architecture.md) and [Linux](docs/linux-architecture.md) |
| [`docs/testing-and-ci.md`](docs/testing-and-ci.md) | Presets, tests, fuzzers, CI, and the "Humble Object" rule |
| [`docs/future_work/`](docs/future_work/) | Plans to do or in progress |
| [`docs/agent_archive/`](docs/agent_archive/) | Finished plans (history only; may be stale) |

## Rules

- **The public API is the same everywhere.** No operating system header reaches a public
  one in `include/`.
- **Platform code stays thin.** Logic goes where it can be tested without audio hardware.
- **The library has no dependencies.** Tests and examples may fetch a permissively
  licensed project, pinned to a commit; `CONTRIBUTING.md` says where to record it.
- **A bug fix has a test** that fails without it. For threading or memory changes, run the
  `asan` and `tsan` presets, too.
- One logical change per commit, with a conventional subject such as `fix(macos): ...`.
- In text the names are VMX, Embr and VMX Deck; lowercase only in code and paths.

## Plans

- Plans still to do, or in progress, are in [`docs/future_work/`](docs/future_work/).
  Finished ones are in [`docs/agent_archive/`](docs/agent_archive/): history only, and
  maybe stale. Don't carry out a plan from there.
- **A plan's name starts with the day it was written:** `YYYY-MM-DD_<topic>_plan.md`, so
  that a folder sorts from the oldest to the newest. The date never changes afterwards.
- **Finishing a plan includes moving it.** When its last item is done, in the same change:
  1. set its status to done, with the date and the release;
  2. `git mv` it from `docs/future_work/` to `docs/agent_archive/`;
  3. add a row to `docs/agent_archive/README.md`;
  4. fix the links to it: `git grep <file name>`, in the other two repositories, too.
- A plan with anything open stays in `docs/future_work/`, its status saying what is left.
  Move open items that outlive it to a plan of their own.
