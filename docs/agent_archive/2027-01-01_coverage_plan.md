# Host-Test Coverage Plan: VMX

**Status:** done (2027-01-01), in no release yet: it ships with the next VMX release. V1 to V4,
V6 and V7 are done (PRs 29 to 34, 37 and 39), with the Windows bugs V4 found (33), the macOS
NaN fix (36) and a test race (38). Lines went from 57.2 % to 93.7 %; branches, counted as
decisions since https://github.com/kohsh/vmx/pull/35, are at 85.2 %. V5, optional, moved to
[its own plan](../future_work/2027-01-01_virtual_audio_ci_plan.md). The checks on real machines
of the V1 and V2 seams are in [the release checks](../testing-and-ci.md#before-a-release). Its siblings:
[Embr's](https://github.com/kohsh/embr/blob/main/docs/agent_archive/2027-01-01_coverage_plan.md) and [VMX Deck's](https://github.com/kohsh/vmx-deck/blob/main/docs/future_work/2027-01-01_coverage_plan.md).

The weekly coverage report (<https://kohsh.github.io/vmx/coverage/>, from
`.github/workflows/coverage.yml`) measures what the host tests run on Linux,
macOS and Windows, merged. On 2027-01-01, with each line counted once, it
read **57.2 % of lines** (2802 of 4898), 81.3 % of functions and 43.3 % of
branches.

Almost all of the gap is two backends the tests never construct:

| File | Lines | Covered | Why |
| :-- | --: | --: | :-- |
| `src/MacOSAudioDevice.cpp` | 318 | 0 % | Calls CoreAudio directly; the tests use fakes above it |
| `src/MacOSVolumeMixer.cpp` | 271 | 0 % | Same |
| `src/MacOSProcessTap.mm` | 444 | 18 % | Needs an audio-capture permission CI can't grant |
| `src/MacOSAudioSession.cpp` | 195 | 33 % | Only the parts reachable without a device |
| `src/MacOSCoreAudioUtils.h` | 152 | 17 % | Helpers of the above |
| `src/WindowsAudioDevice.cpp` | 313 | 0 % | Calls WASAPI/COM directly |
| `src/WindowsAudioSession.cpp` | 225 | 0 % | Same |
| `src/WindowsVolumeMixer.cpp` | 284 | 47 % | Only the notification client is tested |
| `src/WindowsUtils.h` | 107 | 39 % | Helpers of the above |

The Linux backend reaches nearly 100 %: its tests run against real PipeWire
and PulseAudio servers in CI. The goal is the same for macOS and Windows,
by a different route: a **seam** (a small table of the OS calls, replaceable
in tests), then tests through it. A real device in CI is a bonus, not the
plan. This is the "Humble Object" rule of
[`docs/testing-and-ci.md`](../testing-and-ci.md) carried one step further:
the humble part shrinks to the table of OS calls.

Branches are counted as decisions in the source since 2027-01-01: GCC on Linux, without the exception paths it adds to calls or the branches it proves unreachable (macOS and Windows add lines only). The figures before that date counted about half exception paths; the targets below are on the new measure. On it, branches were at 82.0 % (1,682 of 2,050) when this measure started.

**Target:** lines above 80 %, branches above 85 %, with no host-test change
that needs hardware or a permission prompt.

## Contents

- [How to split the work](#how-to-split-the-work)
- [Workstreams](#workstreams)
- [Order and dependencies](#order-and-dependencies)
- [Left out on purpose](#left-out-on-purpose)
- [Risks](#risks)

## How to split the work

The plan is cut into workstreams that touch **disjoint files**, so several
agents can work at once without conflicts. The rules for every workstream:

- **One branch and one PR per workstream**, named `coverage/<id>-<topic>`
  (`coverage/v2-wasapi-seam`). Rebase on `main` before the PR; never merge
  another workstream's branch into yours.
- **Only the files the workstream lists.** A workstream that needs a change
  elsewhere stops and says so in its PR, rather than editing shared files.
  `src/CMakeLists.txt` and `tests/CMakeLists.txt` are shared: add lines in
  your own block, in the order shown by existing blocks, and expect a trivial
  rebase.
- **Measure before and after.** On the platform you can build:
  `cmake --preset coverage && cmake --build --preset coverage && ctest --preset coverage`,
  then `gcovr --root . --filter src/ --filter include/ --merge-lines --txt-summary build/coverage`.
  Put both numbers for the files you touched in the PR. The merged figure
  comes from running the Coverage workflow on the branch
  (`gh workflow run coverage.yml --ref <branch>`).
- **The usual gate.** Warnings are errors, docs stay in step (the backend's
  page and `docs/testing-and-ci.md`), conventional commits with a scope, no
  AI co-author lines.
- **A behaviour change is a bug.** A seam refactor must not change what the
  backend does: the existing macOS and Windows CI tests, and a manual check
  on a real machine where noted, must pass unchanged.

**Who takes what.** Each workstream suggests an agent. *Claude* suits
refactors that thread a new seam through existing code and need careful
reasoning about the OS API's contract. *Antigravity* suits well-specified
test writing once the seam exists, CI YAML, and anything it can check by
looking at output. These are suggestions: any agent can take any stream.

## Workstreams

### V1. CoreAudio seam (macOS)

*Suggested: Claude. Needs a Mac. Blocks V3.*

Files: new `src/MacOSCoreAudioApi.h` / `.cpp`; `src/MacOSAudioDevice.*`,
`src/MacOSVolumeMixer.*`, `src/MacOSAudioSession.*`,
`src/MacOSCoreAudioUtils.h`.

1. List every CoreAudio and AudioToolbox call the three classes and the utils
   header make (`AudioObjectGetPropertyData`, `AudioObjectSetPropertyData`,
   `AudioObjectGetPropertyDataSize`, `AudioObjectAddPropertyListener(Block)`,
   `AudioObjectRemovePropertyListener(Block)`, `AudioObjectHasProperty`,
   `AudioObjectIsPropertySettable`, and the rest `grep` finds).
2. Put them in a struct of function pointers, `MacOSCoreAudioApi`, with a
   `system()` instance that points at the real functions. Follow the shape of
   `LinuxPulseApi` (an X-macro list of the functions, so the list is written
   once).
3. Give each class a constructor that takes the table (by reference, lifetime
   documented); the existing constructors pass `MacOSCoreAudioApi::system()`.
   No other change to the public API.
4. Move the listener callback bodies into named functions the tests can
   reach, if they are lambdas today.

Done when: CI's macOS jobs pass unchanged, and a run on a real Mac
(`examples/` or VMX Deck with the new build) lists devices and changes a
volume.

### V2. WASAPI/COM seam (Windows)

*Suggested: Claude. Needs Windows. Blocks V4. Runs alongside V1.*

Files: new `src/WindowsAudioApi.h` / `.cpp`; `src/WindowsAudioDevice.*`,
`src/WindowsAudioSession.*`, `src/WindowsVolumeMixer.*`, `src/WindowsUtils.h`.

COM is already a set of interfaces, so the seam is where the code *gets*
them:

1. Find each `CoCreateInstance`, `IMMDevice::Activate`,
   `IMMDeviceEnumerator::*` and `IAudioSessionManager2::*` call that creates
   or looks up an object.
2. Put those entry points behind `WindowsAudioApi` (an interface, or a struct
   of `std::function`s): "make a device enumerator", "activate this interface
   on that device", and the process queries (`OpenProcess`,
   `QueryFullProcessImageNameW`) the session code uses.
3. Pass it in the same way as V1; the default is the real system.
4. Keep `CoInitializeEx` ownership where it is: the seam changes where
   objects come from, not the threading.

Done when: CI's Windows jobs pass unchanged, and VMX Deck built against the
branch shows and changes real volumes on a Windows PC (the maintainer's
check; note it in the PR).

### V3. Tests through the CoreAudio seam

*Suggested: Antigravity. Needs V1. Any OS builds it; runs on macOS.*

Files: new `tests/MacOSFakeCoreAudio.h` / `.cpp`, `tests/MacOSAudioDeviceTest.cpp`,
`tests/MacOSVolumeMixerTest.cpp`, `tests/MacOSAudioSessionTest.cpp`;
the macOS block of `tests/CMakeLists.txt`.

1. A fake table: an in-memory object tree (system object, devices, their
   properties: name, UID, volume per channel, mute, streams), with the
   getters and setters reading and writing it, and listeners stored so a test
   can fire them.
2. Tests for each public behaviour the classes document: listing devices, the
   default device, volume and mute get/set (scalar and per channel), a
   device added and removed while running, the default changing, a property
   call failing (every `OSStatus` path: make the fake return an error on
   demand), and the listeners being removed on destruction.
3. Aim at the red lines in the report, file by file, and write down in the
   PR any that no test can reach and why.

Done when: the four macOS backend files are above 85 % on macOS.

### V4. Tests through the WASAPI seam

*Suggested: Antigravity. Needs V2. Runs on Windows.*

Files: new `tests/WindowsFakeAudio.h` / `.cpp`, `tests/WindowsAudioDeviceTest.cpp`,
`tests/WindowsAudioSessionTest.cpp`, `tests/WindowsVolumeMixerTest.cpp`;
the Windows block of `tests/CMakeLists.txt`.

1. Fake COM objects implementing `IMMDeviceEnumerator`, `IMMDeviceCollection`,
   `IMMDevice`, `IPropertyStore`, `IAudioEndpointVolume`,
   `IAudioSessionManager2`, `IAudioSessionEnumerator`, `IAudioSessionControl2`,
   `ISimpleAudioVolume` and `IAudioMeterInformation`, with reference counting
   that a test can check (no leak, no early release). Reuse what
   `tests/WindowsNotificationClientTest.cpp` already has.
2. The same behaviours as V3, plus sessions: a session appearing, expiring,
   its process gone, and `HRESULT` failures from each call.
3. As in V3, list any line no test can reach.

Done when: the four Windows backend files are above 85 % on Windows.

### V5. Real virtual devices in the macOS coverage job

*Suggested: Antigravity. Independent; optional.*

Files: `.github/workflows/coverage.yml` (the `gcov` job's macOS steps only);
a new, opt-in test label.

1. Find a virtual audio driver that installs without a prompt on a hosted
   macOS runner and has a licence that allows CI use. Try it on a branch.
2. If it works, add a `real-device` CTest label for tests that run against
   the system's devices (written as part of this stream, in
   `tests/MacOSRealDeviceTest.cpp`), and run that label only in the weekly
   job.
3. If nothing installs cleanly, write down what was tried in this plan and
   close the stream. V1 and V3 are the plan; this only adds confidence.

Windows hosted runners have no audio endpoints and the virtual drivers need
signing; not worth a stream unless V5 shows an easy path.

### V6. Errors and branches

*Suggested: Claude. After V3 and V4.*

Branches are 43 %; most missed ones are error paths. With the fakes in place
they are one line each to trigger. Files: the test files of V3 and V4 only.

Go through the report's branch view of each backend and the shared files
(`VolumeMixer.cpp`, `AppVolumeStore.cpp`, `PeakRouter.cpp`) and add a test
per missed error path that has documented behaviour. Don't test `assert`s
or unreachable `default:`s; mark them `// GCOVR_EXCL_LINE` with a reason
only when they really can't run.

Done when: branches above 85 % merged.

### V7. A weekly trend and a watch list

*Suggested: Antigravity. Independent. Same change in Embr and VMX Deck:
one agent can do all three.*

Files: `.github/scripts/coverage_report.py` and its test; the `report` job of
`.github/workflows/coverage.yml`.

1. A `compare` command in the helper: given this run's `summary.json` and the
   last main run's (downloaded like the docs step does), print the totals'
   change and the files whose line coverage fell by more than 2 points.
2. Add to the step summary: the totals' change since last week, and the ten
   files with the most missed lines.
3. A drop of more than 1 point in total lines is a workflow **warning**, not
   a failure: the job stays weekly and never blocks a PR.

Done when: a weekly run shows the change and the list, and the helper's
tests cover `compare`.

## Order and dependencies

```text
V1 CoreAudio seam ──► V3 macOS tests ──┐
V2 WASAPI seam ────► V4 Windows tests ─┼─► V6 errors and branches
V5 virtual devices (optional)          │
V7 trend and watch list ───────────────┘ (independent)
```

V1, V2, V5 and V7 can start together. V3 and V4 start when their seam is
merged; V6 last.

## Left out on purpose

- **Process taps in CI.** `MacOSProcessTap.mm` needs the system-audio
  recording permission, which a CI runner can't grant. Its pure logic can be
  split out and tested; the tap itself is checked by hand.
- **Coverage per PR.** It stays weekly and on demand, as decided.

## Risks

- **A seam changes behaviour.** Keep each seam PR free of any other change,
  and have the maintainer try it on a real machine before merging.
- **Fakes drift from the OS.** A fake only reflects how the API was
  understood. Each fake documents the OS behaviour it models and links to
  Apple's or Microsoft's page for it.
