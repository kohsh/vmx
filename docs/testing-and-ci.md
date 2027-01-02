# Testing Boundaries & CI Strategy {#testing_and_ci}

VMX uses a layered verification strategy designed to validate behavioral contracts, real-time DSP
correctness, stateful OS-adaptation logic, concurrency safety, downstream CMake packaging, and
documentation hygiene across all supported platforms—without requiring physical audio hardware or
interactive OS permissions in CI.

---

## 1. Architectural Test Boundaries (The "Humble Object" Strategy)

Audio backends interact directly with OS services (CoreAudio HAL, macOS TCC System Audio Recording
permissions, real-time `AudioDeviceIOProc` callbacks, and Windows WASAPI/COM endpoints) that are
unavailable, non-deterministic, or interactively gated on headless CI runners.

Rather than relying on brittle OS mocks or leaving complex backend behavior untested, VMX applies
the **Humble Object** pattern: every non-trivial algorithm, state machine, DSP routine, cache,
observer engine, and worker primitive is factored out of the OS adapter layer into pure,
platform-independent C++20 units that compile and execute deterministically on **Linux, macOS, and
Windows**. Only the thinnest possible OS API glue sits outside the automated unit-test boundary.

@dot "Test boundary map: what is verified by unit tests, platform-conditional tests, packaging tests, and interactive verification"
digraph TestBoundaries {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.35;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    subgraph cluster_z1 {
        label="Zone 1: Cross-Platform Automated Unit & Stress Tests (Linux, macOS, Windows + ASan/UBSan + TSan)";
        style="rounded,filled";
        fillcolor="#fffbeb";
        color="#b45309";
        fontcolor="#451a03";
        fontsize=11;

        t_base   [label="AudioSessionTest / AudioDeviceTest /\nVolumeMixerTest / PeakRateTest /\nMockVolumeMixerTest / FakeVolumeMixerTest /\nConcurrencyStressTest", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        t_infra  [label="NotificationDispatcherTest\nPeriodicWorkThreadTest\nSerialWorkerTest\nLogTest", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        t_algos  [label="AudioDspTest / AudioBufferViewTest /\nCoreAudioBufferListTest / ProcessDeviceTrackerTest\nPulseBackendLogicTest / SessionStateCacheTest / VolumeMemoryTest\nSystemSoundsTest / MacOSProcessPolicyTest", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];

        p_base   [label="Production Base Classes, Peak Routing & vmx::mock\nVolumeMixer / AudioDevice / AudioSession / PeakRate\nPeakRouter / PeakSink / ObserverUtils / Mock* & Fake*", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        p_infra  [label="Production Core Runtime\nNotificationDispatcher (FIFO singleton)\nPeriodicWorkThread (0ms / steady_clock)\nSerialWorker (private FIFO)\nLog (lock-free fast path)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        p_algos  [label="Extracted Backend Logic (Humble Objects)\nAudioDsp / AudioBufferView / CoreAudioBufferList\nProcessDeviceTracker / SessionStateCache\nAppVolumeStore & VolumeMemory\nSystemSounds / MacOSProcessPolicy\nPulseObjectTracker / PulseStreamPolicy / PulseMeterBuffer", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

        t_base -> p_base [label="verifies"];
        t_infra -> p_infra [label="verifies"];
        t_algos -> p_algos [label="verifies"];
    }

    subgraph cluster_z2 {
        label="Zone 2: Platform-Conditional Seam (macOS CI) & Zone 3: Downstream Packaging Seam (All OSes)";
        style="rounded,filled";
        fillcolor="#f4fdf9";
        color="#047857";
        fontcolor="#064e3b";
        fontsize=11;

        t_mac_seam [label="LogTest (#ifdef __APPLE__)\nMacOSAudioSession(kAudioObjectUnknown)\nVerifies graceful tap fallback -> Unsupported", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        t_pkg      [label="Packaging.FindPackageConsumerSmoke\ncmake --install -> find_package(vmx CONFIG)\nVerifies exported headers (no OS leaks),\nlink flags (CoreAudio / Version.lib), SmokeSession", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
    }

    subgraph cluster_z4 {
        label="Zone 4: Live OS Hardware & Permission Seam (Outside Headless CI - Verified via examples/ftxui-observer)";
        style="rounded,filled";
        fillcolor="#f8fafc";
        color="#4b5563";
        fontcolor="#1f2937";
        fontsize=11;

        os_mac [label="Live macOS CoreAudio HAL & TCC\nAudioHardwareCreateProcessTap / AggregateDevice\nReal AudioDeviceIOProc / Hardware DACs / Hot-Plug", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];
        os_win [label="Live Windows WASAPI / COM\nIMMDeviceEnumerator / IAudioSessionManager2\nISimpleAudioVolume / IAudioMeterInformation / Hot-Plug", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];
    }

    p_algos -> os_mac [style=dotted, label="thin OS adapter glue"];
    p_infra -> os_win [style=dotted, label="thin OS adapter glue"];
    p_base -> t_pkg [style=dotted, label="installed ABI"];
    p_base -> t_mac_seam [style=dotted];
}
@enddot

### How Test Doubles Exercise Production Code (`tests/TestHelpers.h`)
Rather than introducing virtual mock layers inside the library, `VolumeMixer`, `AudioDevice`, and
`AudioSession` expose their exact backend contract through **protected subclass hooks**
(`addDevice()`, `removeDevice()`, `addSession()`, `removeSession()`, and `update*()`).

`tests/TestHelpers.h` subclasses those production base classes directly:
- **`FakeVolumeMixer`, `FakeAudioDevice`, and `FakeAudioSession`** sit at the exact same
  inheritance seam as `MacOS*` and `Windows*`, driving the real base-class mutexes, `ObserverUtils`
  change suppression, weak-observer pruning, and the real process-wide `NotificationDispatcher`.
- **`MockMixerObserver`, `MockDeviceObserver`, and `MockSessionObserver`** use GoogleMock
  (`InSequence`, `EXPECT_CALL`, `Throw`) to assert exact delivery order, arguments, call counts,
  and exception isolation.
- **`flushDispatcher()` synchronization barrier** acquires the shared `NotificationDispatcher`,
  enqueues a lightweight completion task behind all prior notifications, and waits on a
  `std::condition_variable` (up to 2 seconds). Because the dispatcher is strictly FIFO, returning
  from `flushDispatcher()` guarantees every previously enqueued observer callback has finished
  executing—making asynchronous callback tests 100% deterministic with zero `sleep()` flakes.

### The Fake CoreAudio (`tests/MacOSFakeCoreAudio.h`)
The macOS backend reaches CoreAudio only through the `MacOSCoreAudioApi` table. `FakeCoreAudio`
fills that table with an in-memory tree of devices, processes and taps, so the real
`MacOSVolumeMixer`, `MacOSAudioDevice`, `MacOSAudioSession` and `MacOSProcessTap` run without audio
hardware or a permission prompt. A test changes a property, fires its listeners and waits for them,
makes any call fail, or feeds samples to a tap's IO proc. It ends by checking that no listener, tap,
aggregate device or IO proc is left. The fake shows only how CoreAudio was understood: real taps and
hardware are still checked by hand (Zone 4).

The installed `vmx::mock` target (`<vmx/mock/*.h>`) offers consumers the same seam:
`vmx::mock::FakeVolumeMixer`, `FakeAudioDevice` and `FakeAudioSession` subclass the same base
classes, with `emit*()` methods to publish changes and `setFailBackend()` to refuse them, and
`vmx::mock::MockVolumeMixer` animates two devices and two sessions without audio hardware. The
fakes in `tests/TestHelpers.h` stay private to VMX's own tests.

@dot "Test harness seam: Fake* subclasses drive production base classes and NotificationDispatcher deterministically"
digraph TestDoubleSeam {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.5;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    test_case [label="GoogleTest Case\n(Test Thread)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
    fakes     [label="FakeVolumeMixer\nFakeAudioDevice\nFakeAudioSession\n(Test Doubles)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
    prod_base [label="Production Base Classes\nVolumeMixer / AudioDevice / AudioSession\n+ ObserverUtils (m_mutex, floatNearlyEqual)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
    prod_disp [label="Production NotificationDispatcher\n(Real FIFO Worker Thread)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
    mocks     [label="Mock*Observer (GoogleMock)\nInSequence / EXPECT_CALL / Throw", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
    barrier   [label="flushDispatcher() Barrier\nEnqueues sentinel task &\nwaits on condition_variable", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

    test_case -> fakes [label="trigger state &\ntopology changes"];
    fakes -> prod_base [label="protected update*()\nadd*() / remove*()"];
    prod_base -> prod_disp [label="enqueue FIFO\nobserver tasks"];
    prod_disp -> mocks [label="invoke callbacks\non worker thread"];
    test_case -> barrier [label="sync point"];
    barrier -> prod_disp [label="enqueue sentinel\nbehind all events"];
    prod_disp -> barrier [label="signal done", style=dashed, color="#047857"];
}
@enddot

---

## 2. Test Suite Coverage Matrix

All GoogleTest suites are compiled with warnings treated as errors (`-Wall -Wextra -Wpedantic
-Werror -Wshadow` on GCC/Clang, `/W4 /WX` on MSVC), labeled `unit`, and enforced with a 15-second
per-test timeout. The downstream install test is labeled `packaging` with a 120-second timeout.

On Windows, `tests/WindowsFakeAudio.h` and `tests/WindowsFakeAudio.cpp` provide in-memory COM fakes
implementing `IMMDeviceEnumerator`, `IMMDeviceCollection`, `IMMDevice`/`IMMEndpoint`,
`IPropertyStore`, `IAudioEndpointVolume`, `IAudioMeterInformation`, `IAudioSessionManager2`,
`IAudioSessionEnumerator`, `IAudioSessionControl`/`IAudioSessionControl2`, and
`ISimpleAudioVolume`—complete with tracked COM reference counting, callback registration so tests
can fire WASAPI notifications directly, and per-method `HRESULT` fault injection. Passing a fake
`IMMDeviceEnumerator` into `WindowsVolumeMixer(IMMDeviceEnumerator*)` (and fake devices/sessions
directly into `WindowsAudioDevice` and `WindowsAudioSession`) drives the real Windows backend
deterministically without audio hardware.

| Test Suite | File | Production Component(s) Backed | Key Invariants Verified |
| :--- | :--- | :--- | :--- |
| **AudioSession** | `tests/AudioSessionTest.cpp` | `AudioSession`, `ObserverUtils` | Synchronous getters, `bNotifyNow` snapshot ordering before subsequent deltas, duplicate observer deduplication, `removeObserver`, exception isolation across sibling observers, `1e-4f` float epsilon jitter suppression with exact `0.0f`/`1.0f` boundary preservation, non-finite level rejection, volume `[0.0, 1.0]` clamping, preserving finite peaks above `1.0`, `ControlCapability` transitions (`PendingAuthorization` &rarr; `Full`) |
| **AudioDevice** | `tests/AudioDeviceTest.cpp` | `AudioDevice`, `ObserverUtils` | Synchronous getters, weak session snapshot map (`getSessions()`), `bNotifyNow` snapshot ordering, session add/remove lifecycle, volume epsilon filtering, non-finite level rejection, volume `[0.0, 1.0]` clamping, preserving finite peaks above `1.0` |
| **PeakRate** | `tests/PeakRateTest.cpp` | `PeakRate.h`, `VolumeMixer`, `PeakRouter`, `PeakSink` | The rate ladder and `nearestPeakRate()`, the fastest live rate driving the backend period, re-registering replacing a rate, rates for unregistered observers ignored, expired observers dropping out on the next sample, per-observer max-hold delivery, session IDs on session peaks, unchanged levels skipped, no peaks without a rate or from removed sessions and devices or after the mixer is gone |
| **VolumeMemory** | `tests/VolumeMemoryTest.cpp` | `AppVolumeKey.h`, `AppVolumeStore`, `VolumeMemory` (backing `MacOSAudioSession`) | Key precedence and one-line keys, clamping and file precision, the file format and its recency order, skipping unreadable lines, refusing foreign files, making the folder, forgetting the oldest past 512 apps, background and final saves, write errors reported, concurrent remembering |
| **VolumeMixer** | `tests/VolumeMixerTest.cpp` | `VolumeMixer`, `ObserverUtils` | Initial device snapshots on `addObserver(..., true)`, exception isolation during initial device snapshots, device arrival/removal notifications, `removeObserver` cutoff |
| **NotificationDispatcher** | `tests/NotificationDispatcherTest.cpp` | `NotificationDispatcher` | Strict FIFO execution order, exception recovery without stalling the worker thread, shared `acquire()` singleton identity while alive |
| **PeriodicWorkThread** | `tests/PeriodicWorkThreadTest.cpp` | `PeriodicWorkThread` | `0ms` paused condition-variable idle state, dynamic period updates (resume and re-pause), clean `stop()` preventing subsequent invocations |
| **SerialWorker** | `tests/SerialWorkerTest.cpp` | `SerialWorker` (backing `WindowsVolumeMixer`'s endpoint events) | FIFO order on its own thread, `enqueue()` returning before the task runs, exception recovery, the thread scope wrapping the loop, `stop()` waiting for the running task and dropping the rest |
| **AudioDsp** | `tests/AudioDspTest.cpp` | `AudioDsp` (backing `MacOSProcessTap` RT IOProc) | `stepGain()` linear ramping & exact target snapping, `measurePeak()` across planar and interleaved buffers, mono-to-stereo upmix, smooth ramp to mute, interleaved &harr; planar layout conversions |
| **AudioBufferView** | `tests/AudioBufferViewTest.cpp` | `AudioBufferView` (backing `MacOSProcessTap` RT IOProc) | Bounds-checked planar & interleaved `AudioBufferView` construction, `kMaxChannels` clamping, buffer offset handling, zero-channel and partial-frame safety |
| **MacOSCoreAudioApi** | `tests/MacOSCoreAudioApiTest.cpp` (macOS only) | `MacOSCoreAudioApi` | The default table holds the system's CoreAudio functions, with none missing. |
| **MacOSCoreAudioUtils** | `tests/MacOSCoreAudioUtilsTest.cpp` (macOS only) | `MacOSCoreAudioUtils.h` | Each property reader with the property present, missing, failing and short; strings, URLs and stream configurations; process paths. |
| **MacOSAudioDevice** | `tests/MacOSAudioDeviceTest.cpp` (macOS only) | `MacOSAudioDevice` | Name, UID and state; each volume and mute tier, read, written, read-only and failing; listeners; sessions and peak-only taps; the synthesized peak. |
| **MacOSAudioSession** | `tests/MacOSAudioSessionTest.cpp` (macOS only) | `MacOSAudioSession`, `MacOSProcessTap` | Identity, state, volume and mute with and without a tap, authorization when audio arrives, restored settings, the silence hint, listeners. |
| **MacOSVolumeMixer** | `tests/MacOSVolumeMixerTest.cpp` (macOS only) | `MacOSVolumeMixer` | Devices and processes appearing and going, the default device, skipped aggregates, its own and transient processes, System Sounds, failing registrations, peaks reaching an observer. |
| **CoreAudioBufferList** | `tests/CoreAudioBufferListTest.cpp` | `CoreAudioBufferList` (backing `MacOSCoreAudioUtils` / `MacOSProcessTap`) | Bounds checking `mNumberBuffers` against returned byte size before reading buffer headers, overflow-safe channel summation, property array capacity clamping |
| **ProcessDeviceTracker** | `tests/ProcessDeviceTrackerTest.cpp` | `ProcessDeviceTracker` (backing `MacOSVolumeMixer`) | Ignoring idle never-attached processes, retaining last-known device on pause/detach, dropping exited processes (even if ID later reappears), migrating retained paused processes when default device changes while leaving non-default pinned processes intact, pruning unplugged non-default devices, explicit output device switching, pinned processes (always present on their pinned device while idle, following the devices they actually use while playing, ignored when pinned to an unknown device) |
| **SystemSounds** | `tests/SystemSoundsTest.cpp` | `isMacOSSystemSoundsProcess()` (backing `MacOSVolumeMixer` and `MacOSAudioSession`) | Recognizing `systemsoundserverd` by executable path, bare name or bundle ID, and not matching other processes or look-alike names |
| **MacOSProcessPolicy** | `tests/MacOSProcessPolicyTest.cpp` | `isMacOSWebKitHelperProcess()`, `isMacOSTransientSystemProcess()`, `resolveMacOSProcessIdentity()` (backing `MacOSVolumeMixer` and `MacOSAudioSession`) | Transient built-in daemon/CoreServices classification (all 9 path prefixes including active & staged `Incoming/OS` Cryptex roots, `CoreServices/Applications/` carve-out, 17 bundle-ID fallbacks, `systemsoundserverd` exclusion), WebKit XPC helper detection & responsible host `.app` attribution, and identity fallback chain |
| **SessionStateCache** | `tests/SessionStateCacheTest.cpp` | `SessionStateCache` (backing `MacOSAudioSession`) | Default `{1.0f, false}` fallback, PID precedence over `appKey` fallback, `appKey` restore for new PIDs, independent volume vs. mute updates preserving the other field, multi-threaded concurrent read/write safety |
| **Log** | `tests/LogTest.cpp` | `Log`, `ObserverUtils`, `MacOSAudioSession` (`__APPLE__`) | Delivery to registered `LogHandler`, clearing via `nullptr`, swallowing exceptions from user handlers, `Error` logging on throwing observers, `Info` logging on null observer registration, and (on macOS) `MacOSAudioSession(kAudioObjectUnknown)` tap-unavailable fallback to `ControlCapability::Unsupported` |
| **ConcurrencyStress** | `tests/ConcurrencyStressTest.cpp` | `VolumeMixer`, `AudioDevice`, `AudioSession`, `NotificationDispatcher`, `ObserverUtils` | Parallel writer/reader/ephemeral-observer-churn contention on `AudioSession` and parallel mixer/device/session topology churn (primary target for TSan and ASan+UBSan) |
| **MockVolumeMixer** | `tests/MockVolumeMixerTest.cpp` | `vmx::mock::MockVolumeMixer` (private `MockAudioDevice`, `MockAudioSession`) | Two devices and two sessions with their names, defaults and volumes; volume and mute changes apply; peaks animate only while an observer asks for a rate |
| **FakeVolumeMixer** | `tests/FakeVolumeMixerTest.cpp` | `vmx::mock::FakeVolumeMixer`, `FakeAudioDevice`, `FakeAudioSession` | Building devices and sessions, `emit*()` reaching observers, refusing changes with `setFailBackend(true)`, recording the sampling period observers' rates call for, emitted peaks reaching mixer observers |
| **VersionResource** | `tests/VersionResourceTest.cpp` | `VersionResource.h` (backing `WindowsAudioSession`) | Language order, empty and unlisted descriptions, every truncation, unterminated text, and (on Windows) agreement with `VerQueryValueW()` on the system programs |
| **WindowsAudioSession** | `tests/WindowsAudioSessionTest.cpp` (Windows only) | `WindowsAudioSession`, `CAudioSessionEvents`, `WindowsUtils.h` | Initial COM property reads, System Sounds and process-name fallback chain (current process path, PE `FileDescription`, invalid PID fallback), volume/mute clamping and COM error handling, `CoInitializer` STA tolerance, `IAudioSessionEvents` updates, constructor `HRESULT` failure matrix, COM refcount restoration |
| **WindowsAudioDevice** | `tests/WindowsAudioDeviceTest.cpp` (Windows only) | `WindowsAudioDevice`, `CAudioSessionLifetimeObserver`, `CAudioSessionNotification`, `CAudioEndpointVolumeCallback` | Initial endpoint properties and sessions, all `DEVICE_STATE_*` mappings, volume/mute control and failure logging, `IAudioEndpointVolumeCallback` and `IAudioSessionNotification` callbacks, two-phase dormant deferred session teardown and sweeping, constructor `HRESULT` failure matrix, COM refcount restoration |
| **WindowsVolumeMixer** | `tests/WindowsVolumeMixerTest.cpp` (Windows only) | `WindowsVolumeMixer`, `CMMNotificationClient` | Active-render-only enumeration and headless `E_NOTFOUND` default handling, hot-plug filtering (capture/inactive/duplicate/error), state-change-before-removal ordering, default-device role/flow filtering, `PKEY_Device_DeviceDesc` rename handling, end-to-end peak polling and session error throttling, constructor `HRESULT` failure matrix, COM refcount restoration |
| **WindowsNotificationClient** | `tests/WindowsNotificationClientTest.cpp` (Windows only) | `CMMNotificationClient`, `WindowsVolumeMixer` | Every `IMMNotificationClient` callback returns at once while the mixer's lock is held, and its queued event runs afterwards; skipped where the audio service is missing |
| **TextEncoding** | `tests/TextEncodingTest.cpp` | `win::utf8Encode()`, `macos::cfStringToUtf8()` | Valid UTF-8 for any UTF-16, unpaired surrogates included |
| **Fuzz Corpus Replay** | `tests/fuzz/vf*.cpp` + `tests/fuzz/corpus/` | All 13 cross-platform core & extracted units (`vf01_audio_dsp` .. `vf13_buffer_list`) | Replays committed seed corpora without libFuzzer (`fuzz-corpus` CTest label) on all OSes and under `asan` / `tsan`, checking independent oracle properties (DSP invariants, file/store LRU models, slow history model for `ProcessDeviceTracker`, policy invariants, observer stories, `PeakRouter`, `SessionStateCache`, `PeakRate`, `Log` thread-safety, buffer bounds) |
| **Consumer Smoke** | `tests/consumer_smoke/` + `tests/run_consumer_smoke.cmake` | Exported CMake package (`vmxConfig.cmake`, `vmxTargets.cmake`, `include/vmx/`) | `cmake --install` into an isolated staging prefix, `find_package(vmx CONFIG REQUIRED)` without access to `src/`, zero OS header leakage under strict `-Werror`/`/WX`, linking `vmx::mock` and `vmx::core` + OS frameworks (`CoreAudio`, `Version.lib`), verifying `&vmx::createVolumeMixer` symbol resolution, `SmokeSession` execution, and a `MockVolumeMixer` and `FakeVolumeMixer` from the installed `<vmx/mock/>` headers |

---

## 3. Running Tests Locally (CMake Presets)

`CMakePresets.json` defines standardized presets for local development and sanitizer verification:

| Preset | Build Type | Examples | Tests | Fuzzers | Install | Instrumentation |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| `dev` | Debug | ON | ON | OFF | ON | None |
| `release` | Release | ON | ON | OFF | ON | None |
| `asan` | Debug | OFF | ON | OFF | OFF | `-fsanitize=address,undefined -fno-omit-frame-pointer -g` |
| `tsan` | Debug | OFF | ON | OFF | OFF | `-fsanitize=thread -fno-omit-frame-pointer -g` |
| `coverage` | Debug | OFF | ON | OFF | OFF | `--coverage -fprofile-update=atomic -O0 -g` (GCC or Clang; read by gcovr, see Weekly Code Coverage) |
| `fuzz` | RelWithDebInfo | OFF | OFF | ON | OFF | Clang (`clang` on Linux, Homebrew LLVM on macOS) + `-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined` |

```sh
# Standard debug build + all unit, fuzz-corpus, and packaging tests
cmake --preset dev
cmake --build --preset dev --parallel
ctest --preset dev

# Run AddressSanitizer + UndefinedBehaviorSanitizer
cmake --preset asan
cmake --build --preset asan --parallel
ctest --preset asan

# Run ThreadSanitizer
cmake --preset tsan
cmake --build --preset tsan --parallel
ctest --preset tsan

# Build libFuzzer targets into build/fuzz/fuzz/<name> (VMX_BUILD_FUZZERS=ON)
cmake --preset fuzz
cmake --build --preset fuzz --parallel
./build/fuzz/fuzz/vf01_audio_dsp -max_total_time=30 tests/fuzz/corpus/vf01_audio_dsp
```

When a fuzz target fails:

1. Replay its input, which CI uploads as an artifact: `./build/fuzz/fuzz/<name> <file>`.
2. Make it smaller: `./build/fuzz/fuzz/<name> -minimize_crash=1 -max_total_time=60 -exact_artifact_path=small <file>`.
3. Fix the code, or the harness if its expectation is wrong. A bug in the code also gets a unit test.
4. Commit the input to `tests/fuzz/corpus/<name>/` under a name that says what it is. `ctest` replays
   it on every platform from then on.

Before trusting a new target, plant a bug it should catch and see it caught.
[Embr's guide](https://github.com/kohsh/embr/blob/main/docs/topics/development.md#fuzzing) says more.

Filter tests by CTest label when iterating:

```sh
ctest --test-dir build/dev -L unit --output-on-failure --parallel
ctest --test-dir build/dev -L fuzz-corpus --output-on-failure --parallel
ctest --test-dir build/dev -L packaging --output-on-failure
```

---

## 4. Continuous Integration & Delivery (GitHub Actions)

Four GitHub Actions workflows automate cross-platform verification, sanitizer analysis, runner
recovery, hosted documentation generation, and source release packaging:

@dot "GitHub Actions CI/CD verification and publishing pipelines"
digraph CiCdPipelines {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.5;
    nodesep=0.35;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    trigger_pr  [label="Push / Pull Request\non main", fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];
    trigger_rel [label="GitHub Release\nPublished", fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];

    subgraph cluster_ci {
        label=".github/workflows/ci.yml";
        style="rounded,filled";
        fillcolor="#fffbeb";
        color="#b45309";
        fontcolor="#451a03";
        fontsize=10;

        ci_mat [label="build-and-test Matrix\nubuntu-latest | macos-latest | windows-latest\nRelease build (-Werror / /WX)\nExamples + Unit Tests + Consumer Smoke", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        ci_san [label="sanitizers Matrix (ubuntu-latest)\nPreset: asan (ASan + UBSan)\nPreset: tsan (ThreadSanitizer)\nRuns full unit + ConcurrencyStressTest", fillcolor="#fee2e2", color="#b91c1c", fontcolor="#7f1d1d"];
        ci_lin [label="linux-backend Matrix\nubuntu-22.04 | ubuntu-24.04\ndev | asan | tsan\nReal PipeWire and PulseAudio servers", fillcolor="#f0f9ff", color="#0369a1", fontcolor="#0c4a6e"];
    }

    subgraph cluster_rerun {
        label=".github/workflows/rerun-unacquired.yml";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=10;

        ci_rerun [label="workflow_run (CI failed / cancelled)\nrerun_unacquired.py\nRetries up to four times if a job\nwas never acquired by a runner", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
    }

    subgraph cluster_docs {
        label=".github/workflows/docs.yml";
        style="rounded,filled";
        fillcolor="#f8fbff";
        color="#0b5cad";
        fontcolor="#0f2942";
        fontsize=10;

        docs_build [label="Doxygen + Graphviz (WARN_AS_ERROR = YES)\nDoxyfile.public -> build/docs/html/\nDoxyfile.internal -> build/docs/html/internal/\nVerify generated HTML layout", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        docs_pub   [label="Deploy GitHub Pages\n(main pushes & dispatch only)", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

        docs_build -> docs_pub [label="main only"];
    }

    subgraph cluster_rel {
        label=".github/workflows/release.yml";
        style="rounded,filled";
        fillcolor="#faf5ff";
        color="#6d28d9";
        fontcolor="#2e1065";
        fontsize=10;

        rel_pkg [label="Build vmx_src_package (vmx-src.zip)\ninclude/ + src/ + cmake/ + CMakeLists.txt + LICENSE\nUpload Release Asset via gh CLI", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
    }

    trigger_pr -> ci_mat;
    trigger_pr -> ci_san;
    trigger_pr -> ci_lin;
    trigger_pr -> docs_build;
    ci_mat -> ci_rerun [style=dashed, label="unacquired runner"];
    trigger_rel -> rel_pkg;
}
@enddot

### Build, Test & Sanitizers (`.github/workflows/ci.yml`)
Triggered on pushes to `main`, pull requests targeting `main`, and manual `workflow_dispatch`:

- **`build-and-test` matrix (`ubuntu-latest`, `macos-latest`, `windows-latest`)**:
  - Configures with `-DCMAKE_BUILD_TYPE=Release`, `VMX_BUILD_EXAMPLES=ON`, `VMX_BUILD_TESTS=ON`,
    and `VMX_INSTALL=ON`.
  - Builds the libraries (`vmx::core` and `vmx::mock`), the FTXUI example application, and the GoogleTest + `fuzz-corpus` replay suites with strict warnings-as-errors enabled.
  - Runs all `unit` tests, `fuzz-corpus` seed replays, and the `Packaging.FindPackageConsumerSmoke`
    install/consume verification via `ctest`.
  - On `ubuntu-latest`, also builds `vmx_src_package` and runs `.github/scripts/check_licensing.py`
    to verify `LICENSE`, `THIRD_PARTY_NOTICES.md`, `docs/theme/LICENSE`, and the contents of
    `vmx-src.zip`, and `.github/scripts/make_sbom.py` to write the software bill of materials that
    each release publishes. It fails if a fetched project isn't pinned to a commit.
- **`sanitizers` matrix (`asan`, `tsan` on `ubuntu-latest`)**:
  - Runs the full GoogleTest suite (including `ConcurrencyStressTest`) and all `fuzz-corpus`
    replays (including multi-threaded `vf06`, `vf07`, and `vf10` seeds) under ASan+UBSan and TSan
    using the repository's `CMakePresets.json` definitions.
- **`linux-backend` matrix (`ubuntu-22.04` and `ubuntu-24.04`, with `dev`, `asan`, and on the latter `tsan`)**:
  - Runs `tests/linux/LinuxBackendTest.cpp` against PipeWire and against PulseAudio, eight times each.
    `tests/linux/sound_server.sh` starts a private server with virtual devices, `pactl` plays the part
    of another mixer, and `pacat` that of the apps. Covers devices, the default, volume, mute, app
    grouping, moves, peaks and a restart of the server. `linux-backend-debian` repeats it on Debian 12,
    whose PipeWire ended when asked for peaks only.
  - Locally on Linux, `ctest --preset dev -L integration` does the same, and skips a server that isn't
    installed.
- **`fuzz` job (`ubuntu-latest`, pull requests touching `src/` or `include/`)**:
  - Builds all 15 libFuzzer targets via `cmake --preset fuzz` and runs each target for 30 seconds
    against its committed seed corpus, uploading any failing input as an artifact.
- A new push to a pull request cancels that pull request's older run; every push to `main` runs
  in full.

### Scheduled Continuous Fuzzing (`.github/workflows/fuzz.yml`)
Triggered weekly (`cron: '0 3 * * 0'`) and manually (`workflow_dispatch`) on `ubuntu-latest`:

- Shards all 15 targets (`vf01_audio_dsp` .. `vf16_pulse_tracker`; VF-14 is a test) across a
  matrix (`fail-fast: false`).
- Builds each target with `cmake --preset fuzz`, restores and persists its accumulated corpus in the
  GitHub Actions cache, runs libFuzzer for 1 hour, and uploads any crashing input as a workflow
  artifact on failure.
- Runs that hour in 10-minute slices. AddressSanitizer keeps a few hundred bytes for every thread
  ever started, so one long run of a target that starts threads runs out of memory without a leak.

### Weekly Code Coverage (`.github/workflows/coverage.yml`)
Triggered weekly (`cron: '17 6 * * 1'`) and manually (`workflow_dispatch`, or
`gh workflow run coverage.yml -R kohsh/vmx`); never on every commit. A pull request runs it only
when it changes the coverage workflow or its helper, and then publishes nothing. The report is at
**[kohsh.github.io/vmx/coverage](https://kohsh.github.io/vmx/coverage/)**.

- **Linux** (`ubuntu-latest`, with PipeWire and PulseAudio for the `LinuxBackend.*` tests) and
  **macOS** (`macos-latest`) build the `coverage` preset (GCC or Apple Clang with `--coverage`),
  run every test, and read the result with gcovr into JSON.
- **Windows** (`windows-latest`) builds the `dev` preset with MSVC and runs the tests under
  OpenCppCoverage; `.github/scripts/coverage_report.py` makes its Cobertura paths relative to the
  repository (its unit tests, `.github/scripts/test_coverage_report.py`, run first in the report job).
- A last job merges them with gcovr into one HTML report of `src/` and `include/`: a line counts
  as covered if a test ran it on any platform, so each backend is measured where it builds. The
  source pages have syntax highlighting, covered lines in green and missed ones in red. The title
  names the platforms and the commit; a platform whose tests fail still adds its coverage, and the
  run fails. The `coverage-html` artifact (the HTML, `coverage.xml` and `summary.json`) is kept 90 days.
- Branch coverage counts decisions in the source: it comes from GCC on Linux, without the exception paths GCC adds to calls (gcovr `--exclude-throw-branches`) or the branches it proves unreachable. Apple's gcov doesn't mark exception paths, so macOS, like Windows, adds lines only.
- The job summary also compares `summary.json` against the previous `main` run (via
  `.github/scripts/coverage_report.py compare`), showing the change in line, function and branch
  totals, any file whose line coverage fell by more than 2 points, and the ten files with the most
  missed lines (on a first run with no previous artifact, only the top-ten list). A drop of more
  than 1 point in total line coverage emits a workflow warning without failing the run.
- A run on `main` then deploys the docs: `docs.yml` copies the newest report to `coverage/` on every
  deploy (a placeholder page before the first one).

Locally, on Linux or macOS with gcovr (`python3 -m pip install gcovr`):

```bash
cmake --preset coverage && cmake --build --preset coverage && ctest --preset coverage
gcovr --root . --filter src/ --filter include/ --merge-lines --html-nested build/coverage/html/index.html build/coverage
```

On macOS add `--gcov-executable "xcrun llvm-cov gcov"`.

### Rerunning Jobs That Never Started (`.github/workflows/rerun-unacquired.yml`)
When GitHub runs short of macOS arm64 runners it cancels a queued job after about 15 minutes
("The job was not acquired by Runner of type hosted"). This workflow runs after a `CI` run that
ends failed or cancelled and reruns it, up to four times, only if one of its jobs never got a runner;
real failures and runs superseded by a newer push are left alone
(`.github/scripts/rerun_unacquired.py`, which takes `--dry-run`).

### Hosted API & Internal Documentation (`.github/workflows/docs.yml`)
Triggered on pushes to `main`, pull requests targeting `main`, and manual `workflow_dispatch`:

- Installs `doxygen` and `graphviz` on `ubuntu-latest`.
- Generates **two clearly delineated documentation sites** with `WARN_AS_ERROR = YES`:
  - **Public API Documentation** (`docs/Doxyfile.public`) &rarr; site root (`/`)
  - **Internal Implementation Documentation** (`docs/Doxyfile.internal`) &rarr; `/internal/`
- Pull requests run the full documentation build, layout verification, and licensing check
  (`.github/scripts/check_licensing.py --docs build/docs/html`, ensuring `docs/theme/LICENSE`
  is present in both generated sites) as a required quality check without publishing.
- Pushes to `main` (and manual dispatches) deploy the combined static site automatically to
  **GitHub Pages** via `actions/upload-pages-artifact` and `actions/deploy-pages`.

### Before a Release

The host tests run the backends against fakes of CoreAudio and WASAPI. Before tagging a
release that changes a backend, or the first release after the 2027-01-01 seams (V1, V2 of
the [coverage plan](https://github.com/kohsh/vmx/blob/main/docs/agent_archive/2027-01-01_coverage_plan.md)), check it on real machines:

- **macOS:** with a VMX Deck app built from this VMX, change one app's volume, and check that
  its process tap (the recording permission) still gives peaks.
  Done for the first release after the seams on 2027-01-01, by the maintainer: one app's volume
  and mute, and the Mac's overall volume, with VMX Deck 99ca1dd on VMX f546496. The peaks
  were not reported, so check those at the next release.
- **Windows:** with a VMX Deck app built from this VMX, change a device's and an app's volume,
  and unplug and replug a device.

### Source Release Packaging (`.github/workflows/release.yml`)
Triggered when a GitHub Release is published:

- Builds the `vmx_src_package` CMake target (`vmx-src.zip`, bundling `include/`, `src/`, `cmake/`,
  `CMakeLists.txt`, and `LICENSE`), verifies licensing and archive contents via
  `.github/scripts/check_licensing.py --zip build/vmx-src.zip`, and uploads it as a release asset.
