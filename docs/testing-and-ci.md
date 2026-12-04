# Testing & CI Strategy {#testing_and_ci}

`vmx` uses a layered verification strategy designed to validate behavioral contracts, real-time DSP
correctness, concurrency safety, downstream CMake packaging, and documentation hygiene across all
supported platforms—without requiring physical audio hardware or interactive OS permissions in CI.

---

## 1. Testing Philosophy & Architecture

Audio backends interact directly with OS services (CoreAudio HAL, macOS TCC permissions, Windows
WASAPI/COM) that are unavailable or non-deterministic on headless CI runners. To achieve high
confidence and rapid feedback, `vmx` factors all non-trivial stateful logic, DSP math, observer
dispatch, and threading primitives into platform-independent units that are exhaustively tested on
**Linux, macOS, and Windows**:

1. **Deterministic unit & state-machine tests (`unit` label)**: Powered by **GoogleTest / GoogleMock**
   (`v1.18.0`, fetched via CMake `FetchContent`), compiled with warnings treated as errors
   (`-Wall -Wextra -Wpedantic -Werror -Wshadow` on GCC/Clang, `/W4 /WX` on MSVC) and a 15-second
   per-test timeout.
2. **Test doubles & synchronization barrier (`tests/TestHelpers.h`)**:
   - `FakeVolumeMixer`, `FakeAudioDevice`, and `FakeAudioSession` exercise the exact production
     base-class implementations via their protected subclass hooks.
   - `MockMixerObserver`, `MockDeviceObserver`, and `MockSessionObserver` verify callback ordering,
     argument values, and call counts via GoogleMock.
   - `flushDispatcher()` enqueues a barrier task on the shared `NotificationDispatcher` and waits
     for completion, making asynchronous FIFO callback tests completely deterministic (no brittle
     `sleep()` calls).
3. **Sanitizer & concurrency stress testing**: Multi-threaded stress suites execute under both
   **AddressSanitizer + UndefinedBehaviorSanitizer (`asan`)** and **ThreadSanitizer (`tsan`)** to
   catch data races, lock-order inversions, and lifetime bugs.
4. **End-to-end downstream consumer packaging test (`packaging` label)**: Installs `vmx` into an
   isolated staging prefix and builds/runs an external CMake project using
   `find_package(vmx CONFIG REQUIRED)` and `target_link_libraries(... PRIVATE vmx::core)`.

---

## 2. Test Suite Coverage

| Test Suite | File | Scope & Key Invariants Verified |
| :--- | :--- | :--- |
| **AudioSession** | `tests/AudioSessionTest.cpp` | Synchronous getters, `bNotifyNow` snapshot ordering, observer deduplication, `removeObserver`, exception isolation between observers, float epsilon jitter suppression with exact `0.0f`/`1.0f` boundary preservation, `ControlCapability` transitions |
| **AudioDevice** | `tests/AudioDeviceTest.cpp` | Synchronous getters, session snapshot map (`std::weak_ptr`), initial observer snapshots, session add/remove lifecycle, volume/peak epsilon filtering |
| **VolumeMixer** | `tests/VolumeMixerTest.cpp` | Initial device snapshots on `addObserver(..., true)`, device arrival/removal notifications, observer removal |
| **NotificationDispatcher** | `tests/NotificationDispatcherTest.cpp` | Strict FIFO execution order, exception recovery without stalling the worker, shared `acquire()` singleton lifecycle |
| **PeriodicWorkThread** | `tests/PeriodicWorkThreadTest.cpp` | `0ms` paused behavior, dynamic period changes (pause/resume), clean `stop()` preventing further invocations |
| **AudioDsp** | `tests/AudioDspTest.cpp` | `stepGain()` linear ramping & target snapping, `measurePeak()` on planar & interleaved buffers, mono-to-stereo upmix, smooth ramp to mute, cross-layout interleaved/planar conversions |
| **ProcessDeviceTracker** | `tests/ProcessDeviceTrackerTest.cpp` | Ignoring idle unattached processes, retaining last-known device on pause/detach, dropping exited processes, migrating retained paused processes on default-device change, pruning unplugged devices, explicit output device switching |
| **SessionStateCache** | `tests/SessionStateCacheTest.cpp` | Default fallback settings, PID precedence over app-key fallback, app-key restore for new PIDs, independent volume/mute updates, multi-threaded concurrent read/write safety |
| **Log** | `tests/LogTest.cpp` | Delivery to registered `LogHandler`, swallowing exceptions from user handlers, `Error` logging on throwing observers, `Info` logging on null observer registration and unavailable macOS process taps |
| **ConcurrencyStress** | `tests/ConcurrencyStressTest.cpp` | Parallel session state updates/reads/observer churn and parallel mixer/device topology churn under heavy contention (primary target for TSan/ASan) |
| **Consumer Smoke** | `tests/consumer_smoke/` + `tests/run_consumer_smoke.cmake` | `cmake --install`, exported `vmxConfig.cmake` / `vmxTargets.cmake`, header visibility without OS header leakage, linking `vmx::core` and platform frameworks/libraries |

---

## 3. Running Tests Locally (CMake Presets)

`CMakePresets.json` defines standardized presets for local development and sanitizer verification:

| Preset | Build Type | Examples | Tests | Install | Instrumentation |
| :--- | :--- | :---: | :---: | :---: | :--- |
| `dev` | Debug | ON | ON | ON | None |
| `release` | Release | ON | ON | ON | None |
| `asan` | Debug | OFF | ON | OFF | `-fsanitize=address,undefined -fno-omit-frame-pointer -g` |
| `tsan` | Debug | OFF | ON | OFF | `-fsanitize=thread -fno-omit-frame-pointer -g` |

```sh
# Standard debug build + all unit and packaging tests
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
```

Filter tests by CTest label when iterating:

```sh
ctest --test-dir build/dev -L unit --output-on-failure --parallel
ctest --test-dir build/dev -L packaging --output-on-failure
```

---

## 4. Continuous Integration & Delivery (GitHub Actions)

Three GitHub Actions workflows automate verification, documentation hosting, and release packaging:

### Build, Test & Sanitizers (`.github/workflows/ci.yml`)
Triggered on pushes to `main`, pull requests targeting `main`, and manual `workflow_dispatch`:

- **`build-and-test` matrix (`ubuntu-latest`, `macos-latest`, `windows-latest`)**:
  - Configures with `-DCMAKE_BUILD_TYPE=Release`, `VMX_BUILD_EXAMPLES=ON`, `VMX_BUILD_TESTS=ON`,
    and `VMX_INSTALL=ON`.
  - Builds the library (`vmx::core`), FTXUI example application, and GoogleTest suite with strict
    warnings-as-errors enabled.
  - Runs all `unit` tests and the `Packaging.FindPackageConsumerSmoke` install/consume verification
    via `ctest`.
- **`sanitizers` matrix (`asan`, `tsan` on `ubuntu-latest`)**:
  - Runs the full GoogleTest suite (including `ConcurrencyStressTest`) under ASan+UBSan and TSan
    using the repository's `CMakePresets.json` definitions.

### Hosted API & Internal Documentation (`.github/workflows/docs.yml`)
Triggered on pushes to `main`, pull requests targeting `main`, and manual `workflow_dispatch`:

- Installs `doxygen` and `graphviz` on `ubuntu-latest`.
- Generates **two clearly delineated documentation sites** with `WARN_AS_ERROR = YES`:
  - **Public API Documentation** (`docs/Doxyfile.public`) &rarr; site root (`/`)
  - **Internal Implementation Documentation** (`docs/Doxyfile.internal`) &rarr; `/internal/`
- Pull requests run the full documentation build as a required quality check without publishing.
- Pushes to `main` (and manual dispatches) deploy the combined static site automatically to
  **GitHub Pages** via `actions/upload-pages-artifact` and `actions/deploy-pages`.

### Source Release Packaging (`.github/workflows/release.yml`)
Triggered when a GitHub Release is published:

- Builds the `vmx_src_package` CMake target (`vmx-src.zip`, bundling `include/`, `src/`, `cmake/`,
  `CMakeLists.txt`, and `LICENSE`) and uploads it as a release asset.
