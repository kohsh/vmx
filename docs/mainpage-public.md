# vmx — Public C++20 API Documentation

@htmlonly
<div class="vmx-scope-banner">
  <strong>Scope: Public Library Interface (<code>include/vmx/</code>)</strong><br/>
  You are viewing the stable consumer API for <code>vmx</code>. Internal backend classes and
  implementation details are intentionally excluded from this view.<br/>
  Looking for contributor docs? Switch to
  <a href="internal/index.html">Internal Implementation Documentation &rarr;</a>
</div>
@endhtmlonly

**vmx** (*Volume Mixer*) is a cross-platform C++20 library for discovering audio output devices,
monitoring and controlling master and per-application audio sessions, and sampling peak levels on
**Windows (WASAPI)** and **macOS (CoreAudio / Process Taps)** without leaking OS headers to consumers.

@htmlonly
<div class="vmx-nav-cards">
  <a class="vmx-nav-card" href="group__public__api.html">
    <span class="vmx-nav-card-title">Public API Reference</span>
    <span class="vmx-nav-card-desc">Stable headers, classes, observer interfaces, and logging hooks under <code>&lt;vmx/*.h&gt;</code>.</span>
  </a>
  <a class="vmx-nav-card" href="testing_and_ci.html">
    <span class="vmx-nav-card-title">Testing Boundaries &amp; CI</span>
    <span class="vmx-nav-card-desc">Unit test boundaries, ASan/UBSan/TSan presets, packaging smoke test, and GitHub Actions workflows.</span>
  </a>
  <a class="vmx-nav-card" href="internal/index.html">
    <span class="vmx-nav-card-title">Internal Implementation Docs &rarr;</span>
    <span class="vmx-nav-card-desc">Contributor deep dives covering core infrastructure, DSP, macOS CoreAudio, and Windows WASAPI internals.</span>
  </a>
</div>
@endhtmlonly

---

## Public Object Model & Ownership

@dot "Public vmx object hierarchy, ownership semantics, and pull/push consumer interaction"
digraph PublicApiModel {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.45;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    app     [label="Your Application\nCalls vmx::createVolumeMixer()\nOwns unique_ptr<VolumeMixer>", fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];
    mixer   [label="vmx::VolumeMixer\ngetDevices() -> map<id, weak_ptr>\nsetPeakSamplingPeriod(ms)\naddObserver() / removeObserver()", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
    device  [label="vmx::AudioDevice\ngetName() / isDefault() / getState()\ngetVolume() / isMuted() / getPeak()\nchangeVolume() / changeMute()\ngetSessions() -> map<id, weak_ptr>", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
    session [label="vmx::AudioSession\ngetName() / getProcessId() / getState()\ngetVolume() / isMuted() / getPeak()\ngetControlCapability() / canControlVolume()\nchangeVolume() / changeMute()", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
    obs     [label="User Observers\nVolumeMixer::Observer\nAudioDevice::Observer\nAudioSession::Observer\n(Held via weak_ptr; FIFO async)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
    log     [label="vmx::setLogHandler()\nOptional diagnostic sink\n(Debug / Info / Warning / Error)", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

    app -> mixer [label="unique_ptr"];
    mixer -> device [label="owns shared_ptr\nexposes weak_ptr"];
    device -> session [label="owns shared_ptr\nexposes weak_ptr"];
    mixer -> obs [style=dashed, label="FIFO async"];
    device -> obs [style=dashed, label="FIFO async"];
    session -> obs [style=dashed, label="FIFO async"];
    app -> log [style=dotted, label="optional hook"];
}
@enddot

---

## Public Interface Overview

Include `<vmx/VolumeMixer.h>` to pull in the complete public API:

| Header | Primary Types & Functions | Responsibility |
| :--- | :--- | :--- |
| `<vmx/VolumeMixer.h>` | `vmx::VolumeMixer`, `vmx::VolumeMixer::Observer`, `vmx::createVolumeMixer()` | Entry point, device discovery, peak polling cadence |
| `<vmx/AudioDevice.h>` | `vmx::AudioDevice`, `vmx::AudioDevice::State`, `vmx::AudioDevice::Observer` | Output endpoint state, master volume/mute, attached sessions |
| `<vmx/AudioSession.h>` | `vmx::AudioSession`, `vmx::AudioSession::State`, `vmx::AudioSession::ControlCapability`, `vmx::AudioSession::Observer` | Per-application stream metadata, volume/mute, peak metering, permission capability |
| `<vmx/Log.h>` | `vmx::LogLevel`, `vmx::LogHandler`, `vmx::setLogHandler()`, `vmx::logMessage()` | Thread-safe process-wide diagnostic logging hook |

The `vmx::mock` target adds mixers that need no audio hardware (see @ref mock_api):

| Header | Primary Types | Responsibility |
| :--- | :--- | :--- |
| `<vmx/mock/MockVolumeMixer.h>` | `vmx::mock::MockVolumeMixer` | Synthetic mixer with two devices and two sessions and animated peak meters, for demos, previews and end-to-end tests |
| `<vmx/mock/FakeVolumeMixer.h>` | `vmx::mock::FakeVolumeMixer` | Deterministic mixer for unit tests; records the peak sampling period it is given |
| `<vmx/mock/FakeAudioDevice.h>` | `vmx::mock::FakeAudioDevice` | Deterministic device: `emit*()` publishes changes, `addFakeSession()` adds sessions, the backend can refuse changes |
| `<vmx/mock/FakeAudioSession.h>` | `vmx::mock::FakeAudioSession` | Deterministic session: `emit*()` publishes changes, the backend can refuse changes |

---

## Quick Start

```cpp
#include <vmx/VolumeMixer.h>
#include <chrono>
#include <iostream>

int main()
{
    // Optional: install a diagnostic log handler (pass nullptr to disable)
    vmx::setLogHandler([](vmx::LogLevel level, const std::string &component, const std::string &message)
    {
        (void)level;
        std::cerr << "[" << component << "] " << message << "\n";
    });

    auto mixer = vmx::createVolumeMixer();
    mixer->setPeakSamplingPeriod(std::chrono::milliseconds(100));

    // Pull current devices and sessions synchronously
    for (const auto &[deviceId, weakDevice] : mixer->getDevices())
    {
        if (auto device = weakDevice.lock())
        {
            float vol = device->getVolume();
            if (!device->changeVolume(vol))
            {
                // Returns false on OS error or unsupported control; details logged via setLogHandler()
            }
        }
    }
}
```

For reactive updates, implement `vmx::VolumeMixer::Observer`, `vmx::AudioDevice::Observer`, and
`vmx::AudioSession::Observer`, and register them with `addObserver(observer, /*bNotifyNow=*/true)`.

---

## Thread Safety, Ownership, and Error Handling

- **Thread safety**: All public getters, mutators, and observer registration methods are thread-safe.
- **FIFO asynchronous callbacks**: Observer callbacks are delivered asynchronously in strict FIFO
  order on a shared internal notification thread (`NotificationDispatcher`).
- **Weak ownership**: Observers, devices returned by `VolumeMixer::getDevices()`, and sessions
  returned by `AudioDevice::getSessions()` are exposed as `std::weak_ptr`. Always `lock()` before
  use and handle expiration gracefully.
- **Error reporting**: `vmx::createVolumeMixer()` throws `std::runtime_error` on unsupported
  platforms or unrecoverable initialization errors. Runtime control methods (`changeVolume()`,
  `changeMute()`) return `bool` (`false` on failure or unsupported control) and emit diagnostics
  through `vmx::setLogHandler()`.
- **macOS TCC permissions**: On macOS 14.2+, per-session control uses CoreAudio process taps and
  requires **System Audio Recording** permission (`NSAudioCaptureUsageDescription` in `Info.plist`).
  Live authorization state is exposed via `vmx::AudioSession::getControlCapability()`,
  `vmx::AudioSession::canControlVolume()`, and `vmx::AudioSession::Observer::onControlCapabilityChange()`.

---

## CMake Integration

### FetchContent

```cmake
include(FetchContent)

FetchContent_Declare(
  vmx
  GIT_REPOSITORY https://github.com/kohsh/vmx.git
  GIT_TAG        v0.4.0
)
FetchContent_MakeAvailable(vmx)

target_link_libraries(your_target PRIVATE vmx::core)
# For the mock and fake mixers, list vmx::mock first:
# target_link_libraries(your_target PRIVATE vmx::mock vmx::core)
```

### Installed Package (`find_package`)

```cmake
find_package(vmx CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE vmx::core)
```

---

## Related Pages

- @ref testing_and_ci — Test boundaries, sanitizer presets, packaging smoke tests, and CI workflows
- [Internal Implementation Documentation](internal/index.html) — Core architecture, macOS CoreAudio/ProcessTap, and Windows WASAPI/COM deep dives
