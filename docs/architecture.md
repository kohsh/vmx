# Internal Architecture {#internal_architecture}

This page explains how `vmx` isolates platform audio stacks behind a clean C++20 public interface
while maintaining deterministic observer ordering, glitch-free audio interception, and deadlock-free
lifecycle management.

---

## 1. Public vs. Internal Boundary

`vmx` strictly separates its installed consumer surface from platform implementations:

- **Public headers (`include/vmx/`)** depend **only** on the C++20 standard library. Consumers never
  pull in `<windows.h>`, COM interfaces, CoreAudio, or Objective-C++ headers.
- **Factory boundary**: `vmx::createVolumeMixer()` is implemented per platform:
  - `src/WindowsVolumeMixer.cpp` on Windows (`_WIN32`)
  - `src/MacOSVolumeMixer.cpp` on macOS (`__APPLE__`)
  - `src/VolumeMixer.cpp` fallback on other platforms (logs at `LogLevel::Info` and throws `std::runtime_error`)
- **Base-class state management**: `VolumeMixer`, `AudioDevice`, and `AudioSession` own cached
  state, mutexes, and observer lists. Backends push state transitions exclusively through the
  protected `update*()`, `add*()`, and `remove*()` hooks.

---

## 2. Threading, Dispatch, and Observer Guarantees

### Shared FIFO NotificationDispatcher
All `VolumeMixer`, `AudioDevice`, and `AudioSession` instances acquire a single process-wide
`vmx::NotificationDispatcher` via `NotificationDispatcher::acquire()` (stored as a static
`std::weak_ptr`).

- **Strict FIFO ordering**: Because all objects share one dispatch queue, a device-added event or
  initial `bNotifyNow` snapshot is guaranteed to be delivered before subsequent property updates or
  removal events.
- **Lock-free callbacks**: Object mutexes are never held while invoking user observer callbacks,
  eliminating lock-inversion deadlocks when an observer calls back into getters or mutators.
- **Exception isolation**: `vmx::detail::dispatchToObservers()` wraps each observer callback in
  `try/catch`, logging exceptions via `vmx::logMessage(LogLevel::Error, ...)` without affecting
  subsequent observers or killing the worker thread.
- **Self-destruction safety**: If the last reference to `NotificationDispatcher` is dropped from
  within its own worker thread, `~NotificationDispatcher()` detaches rather than deadlocking on
  `std::thread::join()`.

### Change Suppression & Boundary Preservation
`vmx::detail::updateFieldAndNotify()` suppresses redundant observer notifications when a property
value is unchanged. For normalized floating-point values (volume and peak),
`vmx::detail::floatNearlyEqual()` applies an epsilon of `1e-4f` while preserving exact `0.0f` and
`1.0f` transitions so silence and full-scale endpoints are never coalesced away.

### Periodic Peak Polling
Both platform backends drive peak metering via `vmx::PeriodicWorkThread`, initialized with a `0ms`
(paused) period. Setting a non-zero interval via `VolumeMixer::setPeakSamplingPeriod()` wakes the
worker on its condition variable; setting `0ms` pauses it cleanly without busy-waiting.

---

## 3. macOS Backend (CoreAudio & Process Taps)

### HAL Event Delivery Without CFRunLoop
`MacOSVolumeMixer` sets `kAudioHardwarePropertyRunLoop` to `nullptr` on `kAudioObjectSystemObject`,
instructing CoreAudio HAL to deliver property notifications on its own background thread rather than
requiring host applications to pump a `CFRunLoop`. All CoreAudio property callbacks are serialized
onto dedicated Grand Central Dispatch queues (`DISPATCH_QUEUE_SERIAL`) and guarded with atomic
destruction flags (`m_bDestroyed`) plus synchronous queue drains during teardown.

### Pause Retention & Device Migration (`ProcessDeviceTracker`)
On macOS, pausing playback frequently causes an application's CoreAudio process object to detach
from its output device (`kAudioProcessPropertyDevices` becomes empty) while the process remains
alive. `vmx::ProcessDeviceTracker` retains the process's last-known output device binding until the
process exits, migrating retained bindings automatically when the system default output device
changes. This keeps the process tap armed so resuming playback does not leak unattenuated frames.

### Per-Session Settings Persistence (`SessionStateCache`)
`vmx::SessionStateCache` persists user-requested volume and mute settings keyed by PID with a
fallback to application identity (bundle ID / resolved app name), ensuring per-app gain survives
transient device switches or session recreations.

### Process Tap Interception & TCC Permission Handling (`MacOSProcessTap`)
On macOS 14.2+, `MacOSProcessTap` creates a CoreAudio process tap (`AudioHardwareCreateProcessTap`)
attached to a private aggregate device (prefixed with `com.vmx.tap-aggregate.` so `MacOSVolumeMixer`
filters it out of public device enumeration) and installs a real-time `AudioDeviceIOProc`:

1. **Passive probe before TCC authorization**: Until non-zero audio is observed by any tap in the
   host process, taps start in `CATapUnmuted` mode and report
   `AudioSession::ControlCapability::PendingAuthorization`. Applications are never accidentally
   silenced while permission is ungranted.
2. **Active interception once authorized**: As soon as authorized audio is observed, the process-wide
   authorization flag is set, the tap promotes to `CATapMutedWhenTapped`, and `MacOSAudioSession`
   transitions to `AudioSession::ControlCapability::Full`.
3. **Real-time DSP (`vmx::dsp`)**: Inside the CoreAudio IOProc, `vmx::dsp::applyRampedGain()`
   performs allocation-free, `noexcept` per-frame linear gain ramping (`1/128` step per frame) to
   eliminate clicks/pops across volume and mute transitions, handles planar/interleaved buffers and
   mono-to-stereo upmix, and updates an atomic peak accumulator read by `consumePeak()`.
4. **Configuration-change recovery**: Target and aggregate device property listeners detect sample
   rate or stream-configuration changes and transparently rebuild the aggregate tap pipeline.

---

## 4. Windows Backend (WASAPI & COM)

### COM Lifetime & RAII Wrappers (`WindowsUtils.h`)
- `vmx::CoInitializer` initializes COM (`COINIT_MULTITHREADED`) and balances `CoUninitialize()`
  while tolerating `RPC_E_CHANGED_MODE` if the caller already initialized an STA thread.
- `vmx::SmartComPtr`, `vmx::ScopedPropVariant`, and `vmx::ScopedHandle` enforce deterministic
  release of COM interfaces, property variants, and Win32 handles across early returns and exceptions.
- `vmx::win` provides UTF-16-to-UTF-8 conversion (`utf8Encode`) and enum translation from WASAPI
  `AudioSessionState` and `DEVICE_STATE_*` constants.

### Endpoint & Session Notification Flow
- `WindowsVolumeMixer` enumerates active `eRender` endpoints through `IMMDeviceEnumerator` and
  subscribes to topology/default/property changes via `CMMNotificationClient`.
- `WindowsAudioDevice` activates `IAudioSessionManager2`, `IAudioEndpointVolume`, and
  `IAudioMeterInformation`, subscribing to new sessions (`CAudioSessionNotification`) and master
  volume/mute notifications (`CAudioEndpointVolumeCallback`).
- `WindowsAudioSession` wraps `IAudioSessionControl`, `IAudioSessionControl2`, `ISimpleAudioVolume`,
  and `IAudioMeterInformation`, tracking live metadata/volume/state updates through
  `CAudioSessionEvents`.

### Deadlock-Free Deferred Session Teardown
WASAPI prohibits calling `UnregisterAudioSessionNotification()` synchronously from inside an
`IAudioSessionEvents` callback. `WindowsAudioDevice` pairs each session with a
`CAudioSessionLifetimeObserver` that marks expired or disconnected sessions and enqueues their IDs
onto a `vmx::QueuedWorkThread<std::string>` (`std::jthread`), allowing safe off-thread unregistration
and destruction.
