<p align="center">
  <img src="./examples/ftxui-observer/capture.gif" alt="Demo image"></img>
</p>

## vmx

<i>Volume Mixer</i>

C++20 Volume Mixer Library for Windows and macOS.

## Features
- **Platform-agnostic C++20 API** behind `vmx::createVolumeMixer()` without leaking OS headers (`<windows.h>`, CoreAudio) to consumers
- **Audio device discovery & control**: enumerate output devices, detect default device changes, adjust master volume and mute, and monitor peak levels
- **Per-application audio session control**: observe active audio sessions per device, read process metadata (name, icon path, PID), adjust per-session volume and mute, and sample peak levels
- **Ordered, thread-safe observer & pull APIs**: FIFO notification delivery via a shared `NotificationDispatcher` alongside thread-safe synchronous getters (`getVolume()`, `isMuted()`, `getDevices()`, `getSessions()`, etc.)
- **Interactive terminal example**: cross-platform FTXUI mixer UI in `examples/ftxui-observer`

## Operating systems
- **Windows** (WASAPI / Core Audio APIs)
- **macOS** (CoreAudio; per-application volume, mute, and peak metering require **macOS 14.2+** CoreAudio process taps)

### macOS permissions (TCC)
On macOS 14.2+, per-application volume, mute, and peak metering use CoreAudio process taps (`AudioHardwareCreateProcessTap`), which require **System Audio Recording** permission:
- Embed an `Info.plist` containing `NSAudioCaptureUsageDescription` (see `examples/ftxui-observer/Info.plist`) and sign the binary (ad-hoc signing works for local builds).
- Grant permission under **System Settings → Privacy & Security → Screen & System Audio Recording** when prompted.
- Until authorization is observed, `vmx` monitors taps passively (`CATapUnmuted`) so applications are never accidentally silenced, and exposes live permission state via `AudioSession::getControlCapability()` / `AudioSession::canControlVolume()` and `Observer::onControlCapabilityChange()`.

## Documentation

Include `<vmx/VolumeMixer.h>` (which also pulls in `<vmx/AudioDevice.h>` and `<vmx/AudioSession.h>`), create a mixer instance with `vmx::createVolumeMixer()`, and attach observers or query state synchronously:

```cpp
#include <vmx/VolumeMixer.h>
#include <chrono>

auto mixer = vmx::createVolumeMixer();
mixer->setPeakSamplingPeriod(std::chrono::milliseconds(100));

// Pull current devices and sessions synchronously
for (const auto &[deviceId, weakDevice] : mixer->getDevices())
{
    if (auto device = weakDevice.lock())
    {
        float vol = device->getVolume();
        device->changeVolume(vol);
    }
}
```

For reactive updates, implement `vmx::VolumeMixer::Observer`, `vmx::AudioDevice::Observer`, and `vmx::AudioSession::Observer`, and register them with `addObserver(observer, /*bNotifyNow=*/true)`. See [`examples/ftxui-observer`](examples/ftxui-observer) for a complete interactive example.

## How to use in your project

### CMake `FetchContent`
`vmx` works out of the box with CMake's `FetchContent`:
```cmake
include(FetchContent)

FetchContent_Declare(
  vmx
  GIT_REPOSITORY https://github.com/kohsh/vmx.git
  GIT_TAG        v0.1.0
)
FetchContent_MakeAvailable(vmx)

target_link_libraries(your_target PRIVATE vmx::core)
```

### Installed CMake package (`find_package`)
```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
cmake --install build --prefix /path/to/prefix
```
Then in your `CMakeLists.txt`:
```cmake
find_package(vmx CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE vmx::core)
```

## Building examples & tests
```sh
cmake -S . -B build -DVMX_BUILD_EXAMPLES=ON -DVMX_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure --parallel
```
Tests are labeled `unit` (GoogleTest suites) and `packaging` (`find_package(vmx)` install smoke test), so you can filter with `ctest --test-dir build -L unit` or `ctest --test-dir build -L packaging`.
