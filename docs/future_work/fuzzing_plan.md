# Fuzzing Plan: vmx

**Status:** done (2026-12-25). Every item is implemented, and all 13 planned targets
ran for an hour each in CI without a finding. The weekly run repeats that.

`vmx` has no network code and reads one file of its own. What it can't
control is the operating system: process paths, bundle IDs, device names and
formats, version resources inside other people's programs, and the order in
which devices and applications come and go. It also runs a real-time audio
callback, where a bug is heard at once.

Most of that logic is already split from the OS code (the "Humble Object" rule
in [Testing & CI](../testing-and-ci.md)), so it can be fuzzed on Linux without
audio hardware.

## Targets

Priority: **P1** runs in the audio callback or parses another program's data,
**P2** holds state that goes wrong quietly, **P3** is simple or local.

Every target checks for crashes, over-reads, undefined behaviour, leaks and
hangs, plus the property in the last column.

### Runs on every system

| ID | Pri | Interface | Input | Must always hold |
| :-- | :-- | :-- | :-- | :-- |
| VF-01 | P1 | `dsp::applyRampedGain()`, `measurePeak()`, `stepGain()` | Planar and interleaved layouts, 0 to 32 channels, null channels, mismatched frame counts, NaN and infinite samples, gains and ramp steps | Nothing read or written outside the buffers (guard samples); the gain moves by at most one step a frame and lands exactly on its target; same output for planar and interleaved; one block or many gives the same samples |
| VF-02 | P2 | `AppVolumeStore`'s constructor (its file loader) | File contents: raw, and valid with changed fields | Every volume is finite and from 0 to 1; at most `kMaxEntries`; a foreign file sets `loadError()` and loads nothing |
| VF-03 | P2 | `AppVolumeStore`: `remember`, `find`, `save`, reload, with keys from `appVolumeKey()` | Lists of operations | Agrees with a simple model, including which entry is forgotten first; a reload gives the same entries in the same order; a key is always one line |
| VF-04 | P2 | `ProcessDeviceTracker::resolve()` | Rounds of processes, devices, defaults and pins | Agrees with a slow, separately written model; only active processes and known devices appear; a playing process is always on the device it uses |
| VF-05 | P2 | `isMacOSWebKitHelperProcess()`, `isMacOSTransientSystemProcess()`, `resolveMacOSProcessIdentity()`, `isMacOSSystemSoundsProcess()` | Paths and bundle IDs from a dictionary and mutations | The name is never empty; an icon path is a prefix of a path given; System Sounds is never hidden as transient |
| VF-06 | P2 | `VolumeMixer`, `AudioDevice`, `AudioSession` through `vmx::mock::Fake*` | Adds, removes, changes, observers that come, go, throw and call back in | Each observer sees a consistent story: added before changed, nothing after removed, and its last value equal to the getter's |
| VF-07 | P2 | `detail::PeakRouter` with `NotificationDispatcher` | Rates, peaks, removals, expired observers | The active rate is the fastest live one; no observer gets a peak above the loudest sample sent, or one from a removed session |
| VF-08 | P3 | `SessionStateCache` | Updates and lookups by process and key | Agrees with a model: the process first, then the key, then the defaults; volume and mute don't disturb each other |
| VF-09 | P3 | `nearestPeakRate()`, `peakPeriod()` | Any `std::chrono::milliseconds` | No overflow; every rate's own period maps back to it; the answer is really the nearest |
| VF-10 | P3 | `setLogHandler()`, `logMessage()` | Handlers replaced, cleared and throwing, from several threads | Nothing escapes; no call to a handler after it was replaced and calls in flight ended |

### Needs a small extraction first

These parse OS data inside platform files. Each needs its logic moved into a
unit of its own, as the project already does elsewhere. That is worth doing
even without the fuzzer.

| ID | Pri | Interface today | Extraction | Must always hold |
| :-- | :-- | :-- | :-- | :-- |
| VF-11 | P1 | `makeInputView()` and its output twin in `MacOSProcessTap.mm` (file-local) | A header that takes buffer counts, channel counts, sizes and pointers instead of an `AudioBufferList` | Channels stay within `kMaxChannels`; `frameCount` × `stride` never passes the buffer's byte size, for any mix of buffers |
| VF-12 | P1 | The version resource lookup in `WindowsAudioSession.cpp` | A function from resource bytes to a description, with `VerQueryValueW()` behind it | Never reads past the resource; the result is valid UTF-8 or the fallback path. The bytes come from whatever program is playing sound |
| VF-13 | P2 | `getOutputChannelCount()`, `getInputBufferCount()` and the property readers in `MacOSCoreAudioUtils.h` | A checked reader for the returned list | The buffer count is checked against the bytes the OS returned, before anything is read |
| VF-14 | P3 | `win::utf8Encode()`, `macos::cfStringToUtf8()` | None; run on their own system | Valid UTF-8 for any input, broken surrogates included |

### Added with the Linux backend

| ID | Pri | Interface | Input | Must always hold |
| :-- | :-- | :-- | :-- | :-- |
| VF-15 | P2 | `pulse::identifyApp()`, volume conversion and scaling, `PulseMeterBuffer` | What streams say about themselves, channel volumes, bursts of peaks | Key and name never empty; two sandboxed apps never share a session; the loudest channel lands exactly on its target; no peak is lost |
| VF-16 | P2 | `pulse::PulseObjectTracker` | A pretend server's events, with late answers | Every stream is in exactly one session; once everything has arrived, it agrees with the server |

Each found the three bugs planted in the code it covers.

VF-12 went further than planned: `src/VersionResource.h` reads the resource
itself instead of calling `VerQueryValueW()`. That makes it portable, so it is
fuzzed on Linux with the rest. The old code read the description up to a
terminator that the file didn't have to contain. A Windows test compares the
new reader with `VerQueryValueW()` on every program in the system folder.

VF-14 is a test rather than a fuzzer (`tests/TextEncodingTest.cpp`): 20,000
random strings, mostly surrogates, on Windows and macOS. Both conversions are
single calls into the system, so coverage guidance has nothing to follow.

### Concurrency

VF-06, VF-07 and VF-10 also build with ThreadSanitizer. There the input decides
how the operations are shared between two or three threads. A fuzzer doesn't
control the scheduler, so this supplements `ConcurrencyStressTest` rather than
replacing it, and a TSan report counts even when it can't be replayed: the two
stacks are the evidence.

## To check first

Seen while reading the code for this plan. None has been confirmed by a run.

- **Invalid levels.** `updateVolume()` and `updatePeakSample()` store what they
  are given, NaN included. `floatNearlyEqual()` is false for NaN, so the same
  NaN reported twice would notify observers twice. **Done (2026-12-25):**
  `AudioDevice` and `AudioSession` (and `PeakRouter::onPeak()`) ignore NaN and
  infinite values and keep the last good value without notifying; finite volumes
  are clamped to `[0.0, 1.0]` and finite peaks above `1.0` are kept (negative
  finite peaks clamped to `0.0`). Documented on the public API and verified by
  unit tests and VF-06.
- **List sizes from the OS.** **Done (2026-12-25):** `src/CoreAudioBufferList.h`
  validates `mNumberBuffers` against the returned byte size before reading any
  buffer entry (VF-13), and `MacOSCoreAudioUtils.h` clamps returned property
  array byte counts.
- **Long periods.** `PeriodicWorkThread` adds its period to the current time,
  so a huge period would overflow. Callers use `peakPeriod()`, at most 400 ms,
  so an assertion may be enough.

`AppVolumeStore::remember()` doesn't refuse a key with a line break, and such a
key doesn't survive a reload (confirmed). The library always makes keys with
`appVolumeKey()`, which replaces them, so this isn't a bug today. VF-03 uses
the same function; consider refusing them in the store as well.

## Harness notes

- **Operations, not bytes.** Apart from VF-02 and VF-12, the fuzzer's bytes are
  read as a list of operations with `FuzzedDataProvider`. Keep the pools small
  (four devices, eight processes), so that they collide often.
- **Models are written separately and simply.** VF-04's works each round out
  from the full history. It may be slow; it must not share code with the
  tracker.
- **Wait for the dispatcher.** Notifications arrive on a shared worker thread.
  VF-06 and VF-07 use the `flushDispatcher()` barrier from
  `tests/TestHelpers.h` before checking. One harness process keeps one
  dispatcher alive; starting a thread for each input would be slow.
- **Files.** VF-02 and VF-03 need a real path. Use one temporary folder per
  process. If that is too slow, give the loader a `std::istream` overload.
- **No fuzzing macro in library code.** What ships is what is tested.

## Build

- `vmx` is a standalone library, so it doesn't use Embr's helper: a short
  `vmx_add_fuzzer()` in `tests/fuzz/CMakeLists.txt`, the option
  `VMX_BUILD_FUZZERS` (off by default, never installed) and a `fuzz` preset
  using Clang with `-fsanitize=fuzzer,address,undefined`. `vmx_core` needs
  `fuzzer-no-link` in that preset for coverage.
- Harnesses in `tests/fuzz/`, seeds in `tests/fuzz/corpus/<name>/`.
- The same harnesses replay their corpus as ctest tests in the normal builds,
  under a `fuzz-corpus` label, on all three systems and in the `asan` and
  `tsan` presets.
- On macOS, use Homebrew's LLVM: Apple's Clang has no libFuzzer.

## CI

Ubuntu only.

| When | What | Budget |
| :-- | :-- | :-- |
| Every pull request | Corpus replay, inside the existing test jobs | Seconds |
| Pull requests touching `src/` or `include/` | Every Linux target, in one job | 30 s a target |
| Weekly and by hand | Every target, sharded, with the corpus kept in the Actions cache | 1 h a target |

This adds no macOS job.

## When a target finds something

1. Minimize it and reproduce it locally. If an input doesn't reproduce, look
   for hidden state in the harness; nothing gets called flaky.
2. Fix the cause and commit the input to the corpus, with a unit test where
   that reads better.
3. If behaviour changes for library users (a clamped volume, say), document it
   on the public method.
4. VMX Deck pins a `vmx` version: release the fix, then move its pin.

## Order

| Phase | Work | Done when | Status |
| :-- | :-- | :-- | :-- |
| 1 | The option, preset, replay runner and CI job, with VF-02 and VF-03 | Both find a planted bug, then run 1 h with no findings | **Done** (`fuzz` preset, `fuzz-corpus` replay, CI jobs, `vf02_volume_file`, `vf03_volume_store`) |
| 2 | VF-01; extract and fuzz VF-11 | Same | **Done** (`vf01_audio_dsp`, `src/AudioBufferView.h`, `vf11_buffer_view`) |
| 3 | Reject invalid levels in the base classes, VF-06, VF-07 | Same, and clean under TSan | **Done** (base-class clamping/filtering, `vf06_object_graph`, `vf07_peak_router`) |
| 4 | VF-04, VF-05, VF-08, VF-09, VF-10 | Same | **Done** (`vf04_process_tracker`, `vf05_process_policy`, `vf08_state_cache`, `vf09_peak_rate`, `vf10_log`) |
| 5 | Extract VF-12 and VF-13; VF-14 | VF-12 runs weekly | **Done** (`src/VersionResource.h`, `vf12_version_resource`, `src/CoreAudioBufferList.h`, `vf13_buffer_list`, `TextEncodingTest`) |

For every target, look at line coverage of the code it aims at, explain what it
can't reach, and confirm that the oracle catches a planted bug before trusting
a quiet run. Add the new suites to the matrix in
[Testing & CI](../testing-and-ci.md).

## Not covered

- **CoreAudio, WASAPI and COM.** The operating system's own code, and its
  permission prompts, stay outside CI.
- **The platform mixers and the live audio callback.** Without real devices
  there is nothing repeatable to drive; what they compute is in VF-01, VF-04
  and VF-11.
- **`examples/`.** The FTXUI viewer is a demo.
