# <img src="docs/logo.svg" alt="" width="40" align="top"> vmx

[![CI](https://github.com/kohsh/vmx/actions/workflows/ci.yml/badge.svg)](https://github.com/kohsh/vmx/actions/workflows/ci.yml)
[![Docs](https://github.com/kohsh/vmx/actions/workflows/docs.yml/badge.svg)](https://kohsh.github.io/vmx/)

`vmx` is a C++20 volume mixer library for Windows (WASAPI), macOS (CoreAudio) and Linux (PipeWire and PulseAudio). It discovers audio output devices and per-application sessions, controls their volume and mute state, and streams live peak levels behind a single platform-agnostic API.

<p align="center">
  <img src="./examples/ftxui-observer/capture.gif" alt="vmx terminal mixer demo">
</p>

## Features

- **Platform-agnostic C++20 API** behind `vmx::createVolumeMixer()` without leaking OS headers (`<windows.h>`, CoreAudio, libpulse) to consumers
- **Audio device discovery & control**: enumerate output devices, detect default device changes, adjust master volume and mute, and monitor peak levels
- **Per-application audio session control**: observe active audio sessions per device, read process metadata (name, icon path, PID), adjust per-session volume and mute, and sample peak levels
- **Peak rates per observer**: each mixer observer requests its own peak rate (`vmx::PeakRate`, 2.5 to 40 Hz); the mixer samples at the fastest requested rate and stops when no observer wants peaks
- **Volume memory** (opt-in): remember each app's volume in a file and restore it when the app plays again (`vmx::VolumeMixerOptions::volumeMemoryFile`)
- **Ordered, thread-safe observer & pull APIs**: FIFO notification delivery via a shared `NotificationDispatcher` alongside thread-safe synchronous getters (`getVolume()`, `isMuted()`, `getDevices()`, `getSessions()`, etc.)
- **Diagnostic logging hook**: thread-safe `vmx::setLogHandler()` callback (`Debug`, `Info`, `Warning`, `Error`) for backend diagnostics, OS errors, and observer exceptions, with a lock-free fast path when unset
- **Mock and fake mixers** (`vmx::mock`): `MockVolumeMixer` with animated peak meters for running without audio hardware or permissions, plus deterministic `FakeVolumeMixer`, `FakeAudioDevice`, and `FakeAudioSession` for unit tests
- **Interactive terminal example**: cross-platform FTXUI mixer UI with a live diagnostic log panel in [`examples/ftxui-observer`](examples/ftxui-observer) (`--mock` runs the mock mixer)

## Operating Systems

- **Windows** — WASAPI / Core Audio APIs
- **macOS** — CoreAudio (per-application volume, mute, and peak metering require **macOS 14.2+** CoreAudio process taps)
- **Linux** — PipeWire (through `pipewire-pulse`) and PulseAudio, with libpulse 14 or newer

### Linux

- Building needs libpulse's headers: `libpulse-dev` (Debian, Ubuntu), `pulseaudio-libs-devel` (Fedora) or `libpulse` (Arch). `-DVMX_LINUX_PULSE=OFF` builds without a Linux backend.
- At run time, `vmx` opens the system's libpulse. It isn't linked or shipped. `vmx::createVolumeMixer()` throws if it is missing. If no sound server is running, the mixer starts empty and waits for one.
- An app's streams on one device are one session.
- Volumes can go up to 150 %: `VolumeMixer::maxVolume()` is 1.5, and 1.0 on the other platforms. A volume that another program set higher is reported as it is.

### macOS Permissions (TCC)

On macOS 14.2+, per-application volume, mute, and peak metering use CoreAudio process taps (`AudioHardwareCreateProcessTap`), which require **System Audio Recording** permission:

- Embed an `Info.plist` containing `NSAudioCaptureUsageDescription` (see [`examples/ftxui-observer/Info.plist`](examples/ftxui-observer/Info.plist)) and sign the binary (ad-hoc signing works for local builds).
- Grant permission under **System Settings → Privacy & Security → Screen & System Audio Recording** when prompted.
- Until authorization is observed, `vmx` monitors taps passively (`CATapUnmuted`) so applications are never accidentally silenced, and exposes live permission state via `AudioSession::getControlCapability()`, `AudioSession::canControlVolume()`, and `Observer::onControlCapabilityChange()`.
- Once authorization is confirmed, process taps remain active across pauses and volume adjustments (`0%–100%`) so playback resumes and transitions smoothly without audio glitches.

## Quick Start

Include `<vmx/VolumeMixer.h>` (which also pulls in `<vmx/AudioDevice.h>`, `<vmx/AudioSession.h>`, `<vmx/PeakRate.h>`, `<vmx/VolumeMixerOptions.h>`, and `<vmx/Log.h>`), create a mixer instance with `vmx::createVolumeMixer()`, and attach observers or query state synchronously:

```cpp
#include <vmx/VolumeMixer.h>
#include <iostream>

// Optional: receive backend diagnostic logs (pass nullptr to disable)
vmx::setLogHandler([](vmx::LogLevel level, const std::string &component, const std::string &message)
{
    std::cerr << "[" << component << "] " << message << "\n";
});

// Optional: remember each app's volume across runs (acted on by macOS; Windows and Linux do this themselves)
vmx::VolumeMixerOptions options;
options.volumeMemoryFile = "app-volumes.txt";
auto mixer = vmx::createVolumeMixer(options);

// Pull current devices and sessions synchronously
for (const auto &[deviceId, weakDevice] : mixer->getDevices())
{
    if (auto device = weakDevice.lock())
    {
        float vol = device->getVolume();
        if (!device->changeVolume(vol))
        {
            // Returns false on OS failure or unsupported control (details logged via setLogHandler)
        }
    }
}
```

`changeVolume()` and `changeMute()` on both `AudioDevice` and `AudioSession` return `bool` (`false` on OS failure or unsupported control) and emit diagnostics via `vmx::setLogHandler()` rather than throwing.

For reactive updates, implement `vmx::VolumeMixer::Observer`, `vmx::AudioDevice::Observer`, and `vmx::AudioSession::Observer`, and register them with `addObserver(observer, /*bNotifyNow=*/true)`. Peak levels are delivered to `VolumeMixer::Observer::onPeakSample(deviceId, sessionId, peak)` at the observer's registered rate (e.g. `mixer->addObserver(observer, true, vmx::PeakRate::Hz10)`). See [`examples/ftxui-observer`](examples/ftxui-observer) for a complete interactive example.

## Integration

### CMake `FetchContent`

```cmake
include(FetchContent)

FetchContent_Declare(
  vmx
  GIT_REPOSITORY https://github.com/kohsh/vmx.git
  GIT_TAG        v0.6.1
)
FetchContent_MakeAvailable(vmx)

target_link_libraries(your_target PRIVATE vmx::core)
```

Link `vmx::mock` as well for the mock and fake mixers (`<vmx/mock/*.h>`). List it before `vmx::core`, which it links, so Apple's linker sees `vmx::core` once.

### Installed CMake Package (`find_package`)

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
cmake --install build --prefix /path/to/prefix
```

Then in your `CMakeLists.txt`:

```cmake
find_package(vmx CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE vmx::core)
# For the mock and fake mixers, list vmx::mock first:
# target_link_libraries(your_target PRIVATE vmx::mock vmx::core)
```

## Building Examples & Tests

Using CMake presets ([`CMakePresets.json`](CMakePresets.json)) — available presets are `dev`, `release`, `asan` (ASan + UBSan), and `tsan` (ThreadSanitizer):

```sh
cmake --preset dev
cmake --build --preset dev --parallel
ctest --preset dev
```

To run the sanitizer test suites (`asan` or `tsan`):

```sh
cmake --preset asan
cmake --build --preset asan --parallel
ctest --preset asan
```

*(Pass `-DVMX_BUILD_EXAMPLES=ON` when configuring `asan` or `tsan` to also build `vmx_example_ftxui_observer` with sanitizer instrumentation.)*

Or configure manually without presets:

```sh
cmake -S . -B build -DVMX_BUILD_EXAMPLES=ON -DVMX_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure --parallel
```

Tests are labeled `unit` (GoogleTest suites) and `packaging` (`find_package(vmx)` install smoke test), so you can filter with `ctest --test-dir build -L unit` or `ctest --test-dir build -L packaging`.

## Documentation

Hosted Doxygen documentation is published automatically to GitHub Pages with separate views for library consumers and contributors:

- **[Public API Documentation](https://kohsh.github.io/vmx/)** — stable `<vmx/*.h>` and `<vmx/mock/*.h>` headers (`include/vmx/`)
- **[Internal Implementation Documentation](https://kohsh.github.io/vmx/internal/)** — core infrastructure, DSP, macOS CoreAudio/ProcessTap, and Windows WASAPI/COM internals (`src/`)
  - **[Core Architecture](https://kohsh.github.io/vmx/internal/internal_architecture.html)** — system composition, OS-abstraction gap matrix, lock hierarchy, and FIFO observer engine (source: [`docs/architecture.md`](docs/architecture.md))
  - **[macOS Backend Architecture](https://kohsh.github.io/vmx/internal/macos_architecture.html)** — CoreAudio HAL adaptation, `ProcessDeviceTracker` (pause retention & System Sounds pinning), transient peak-only taps, WebKit host attribution, `SessionStateCache`, `VolumeMemory`, TCC state machine, and real-time DSP (source: [`docs/macos-architecture.md`](docs/macos-architecture.md))
  - **[Windows Backend Architecture](https://kohsh.github.io/vmx/internal/windows_architecture.html)** — WASAPI endpoint filtering, COM apartment/exception firewalls, and two-phase dormant session teardown (source: [`docs/windows-architecture.md`](docs/windows-architecture.md))
- **[Testing Boundaries & CI Strategy](https://kohsh.github.io/vmx/testing_and_ci.html)** — test boundary diagrams, unit test suites, sanitizers, packaging smoke tests, and GitHub Actions workflows (source: [`docs/testing-and-ci.md`](docs/testing-and-ci.md))

To generate both documentation views locally (requires `doxygen` and `graphviz`):

```sh
mkdir -p build/docs/html/internal
doxygen docs/Doxyfile.public
doxygen docs/Doxyfile.internal
```

Or via CMake with `-DVMX_BUILD_DOCS=ON` and `cmake --build build --target vmx_docs`.

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md). Please report vulnerabilities in private, as [SECURITY.md](SECURITY.md) describes.

## Licence

MIT ([LICENSE](LICENSE)). Each release comes with a software bill of materials (`vmx-src.spdx.json`, SPDX 2.3), checksums and signed build provenance: `gh attestation verify vmx-src.zip -R kohsh/vmx`.
