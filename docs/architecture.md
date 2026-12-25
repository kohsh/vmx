# Internal Architecture & Core Infrastructure {#internal_architecture}

`vmx` presents a uniform, thread-safe, C++20 object model (`VolumeMixer` &rarr; `AudioDevice`
&rarr; `AudioSession`) on top of three different operating-system audio stacks:
**macOS CoreAudio** (a low-level HAL with no native per-app volume mixer), **Windows WASAPI**
(a COM-based audio policy engine with strict apartment and re-entrancy rules), and **PulseAudio and
PipeWire** on Linux (a sound server that mixes per app, reached over a socket).

This page documents the shared architectural foundation under `src/`—the public/internal boundary,
the cross-platform abstraction gap, state ownership and lock discipline, asynchronous FIFO observer
dispatch, periodic peak sampling, and lock-free diagnostic logging. For platform-specific design
decisions, see:

- @ref macos_architecture — CoreAudio HAL adaptation, `ProcessDeviceTracker`, `SessionStateCache`,
  and macOS 14.2+ `MacOSProcessTap` / TCC / real-time DSP architecture.
- @ref windows_architecture — WASAPI/MMDevice endpoint filtering, COM apartment & exception
  firewalls, and two-phase dormant session teardown.
- @ref linux_architecture — libpulse opened at run time, one session per app, and peak meters.
- @ref testing_and_ci — Test boundaries, the Humble Object extraction strategy, sanitizer suites,
  and CI/CD workflows.

---

## 1. System Composition & Public/Internal Boundary

`vmx` enforces a hard compile-time and ABI boundary between its installed consumer headers
(`include/vmx/`) and its private platform implementations (`src/`):

- **Zero OS header leakage**: Public headers under `include/vmx/` depend **only** on the C++20
  standard library. Consumers never transitively include `<windows.h>`, COM interfaces, CoreAudio
  headers, or Objective-C++ runtime types.
- **Single factory seam**: `vmx::createVolumeMixer()` is the sole platform-selected entry point,
  defined in `src/WindowsVolumeMixer.cpp` on Windows (`_WIN32`), `src/MacOSVolumeMixer.cpp` on
  macOS (`__APPLE__`), and a fallback in `src/VolumeMixer.cpp` on unsupported platforms (logs at
  `LogLevel::Info` and throws `std::runtime_error`).
- **Base-class state authority**: `VolumeMixer`, `AudioDevice`, and `AudioSession` are concrete
  stateful base classes (not pure interfaces). They own cached property values, weak observer
  registries, weak-exposed child maps, and per-object mutexes. Platform backends—and unit-test
  doubles—push every state transition exclusively through protected `update*()`, `add*()`, and
  `remove*()` hooks.

@dot "Overall vmx layered composition across public API, shared core infrastructure, and OS backends"
digraph VmxComposition {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    consumer [label="Consumer Application\n(e.g. examples/ftxui-observer)", fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];

    subgraph cluster_public {
        label="Public Library Interface (include/vmx/ - Installed, C++20 STL only)";
        style="rounded,filled";
        fillcolor="#f8fbff";
        color="#0b5cad";
        fontcolor="#0f2942";
        fontsize=11;

        pub_mixer   [label="VolumeMixer\ncreateVolumeMixer(options)\nVolumeMixerOptions / PeakRate\nVolumeMixer::Observer", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        pub_device  [label="AudioDevice\nAudioDevice::State\nAudioDevice::Observer", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        pub_session [label="AudioSession\nState / ControlCapability\nAudioSession::Observer", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        pub_log     [label="Log\nsetLogHandler()\nlogMessage()", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

        pub_mixer -> pub_device [label="owns shared_ptr\nexposes weak_ptr"];
        pub_device -> pub_session [label="owns shared_ptr\nexposes weak_ptr"];
    }

    subgraph cluster_core {
        label="Shared Core Infrastructure (src/ - Platform-Independent, Cross-Platform Tested)";
        style="rounded,filled";
        fillcolor="#faf5ff";
        color="#6d28d9";
        fontcolor="#2e1065";
        fontsize=11;

        core_dispatch [label="NotificationDispatcher\nShared FIFO worker\n(weak_ptr singleton)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_obs      [label="ObserverUtils (detail)\nupdateFieldAndNotify()\nfloatNearlyEqual(1e-4f)\nsnapshotAndPrune()", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_periodic [label="PeriodicWorkThread\n0ms paused / steady_clock\npeak polling worker", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_dsp      [label="AudioDsp (dsp)\napplyRampedGain()\nmeasurePeak()\nAudioBufferView", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_tracker  [label="ProcessDeviceTracker\nPause retention &\ndefault migration", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_cache    [label="SessionStateCache\nPID + appKey\nvolume/mute cache", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_memory   [label="VolumeMemory\nAppVolumeStore file\nsaved after a change", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_peaks    [label="PeakRouter / PeakSink\nfastest rate wins\nper-observer max-hold", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        core_policy   [label="SystemSounds &\nMacOSProcessPolicy\ntransient filter & WebKit host", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
    }

    subgraph cluster_macos {
        label="macOS Backend (src/MacOS*)";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=11;

        mac_mixer   [label="MacOSVolumeMixer\nHAL listeners + GCD\nSystem Sounds pinning", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        mac_device  [label="MacOSAudioDevice\nVolume/mute fallbacks\nSynthetic peak + m_peakOnlyTaps", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        mac_session [label="MacOSAudioSession\nProcess metadata\nTCC capability", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        mac_tap     [label="MacOSProcessTap (.mm)\nAggregate device + IOProc\nCATapUnmuted -> Muted / bMonitorOnly", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];

        mac_mixer -> mac_device -> mac_session -> mac_tap;
        mac_device -> mac_tap [style=dashed, label="syncPeakOnlyTaps()"];
    }

    subgraph cluster_windows {
        label="Windows Backend (src/Windows*)";
        style="rounded,filled";
        fillcolor="#f4fdf9";
        color="#047857";
        fontcolor="#064e3b";
        fontsize=11;

        win_mixer   [label="WindowsVolumeMixer\nCMMNotificationClient", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        win_device  [label="WindowsAudioDevice\nCAudioSessionNotification\nCAudioEndpointVolumeCallback\nCAudioSessionLifetimeObserver\nQueuedWorkThread", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        win_session [label="WindowsAudioSession\nCAudioSessionEvents\nPE VersionInfo resolver", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        win_utils   [label="WindowsUtils\nCoInitializer / SmartComPtr\nScopedPropVariant / ScopedHandle", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

        win_mixer -> win_device -> win_session;
    }

    os_mac [label="macOS Frameworks\nCoreAudio HAL / AudioHardwareTapping\nAudioToolbox / Foundation / libproc", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];
    os_win [label="Windows OS APIs\nWASAPI / MMDevice / COM\nWin32 Process & Version.lib", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

    consumer -> pub_mixer;
    consumer -> pub_log [style=dashed];

    pub_mixer -> core_dispatch;
    pub_mixer -> core_peaks;
    pub_device -> core_obs;
    pub_session -> core_obs;
    core_obs -> core_dispatch;

    mac_mixer -> pub_mixer [style=dashed, arrowhead=onormal, label="inherits"];
    mac_mixer -> core_periodic [style=dotted];
    mac_mixer -> core_tracker [style=dotted];
    mac_mixer -> core_memory [style=dotted];
    mac_mixer -> core_policy [style=dotted];
    mac_session -> core_cache [style=dotted];
    mac_session -> core_memory [style=dotted];
    mac_session -> core_policy [style=dotted];
    mac_tap -> core_dsp [style=dotted];
    mac_tap -> os_mac;

    win_mixer -> pub_mixer [style=dashed, arrowhead=onormal, label="inherits"];
    win_mixer -> core_periodic [style=dotted];
    win_device -> win_utils [style=dotted];
    win_session -> os_win;
}
@enddot

---

## 2. Molding Divergent OS APIs to the VMX Model

The central architectural challenge of `vmx` is that **Windows WASAPI** and **macOS CoreAudio**
expose opposite abstractions for nearly every concept in a volume mixer. The table below summarizes
how each platform deviates from the unified `vmx` contract and which internal mechanism bridges the
gap. Linux deviates least, and has its own table in @ref linux_architecture.

| VMX Abstraction | macOS CoreAudio Reality | macOS Molding Strategy | Windows WASAPI Reality | Windows Molding Strategy |
| :--- | :--- | :--- | :--- | :--- |
| **Output Devices (`VolumeMixer`)** | Flat list of input, output, aggregate, and virtual `AudioDeviceID`s; HAL events require a `CFRunLoop` by default. | Detach `kAudioHardwarePropertyRunLoop` (`nullptr`), filter to `getOutputChannelCount() > 0`, exclude private `com.vmx.tap-aggregate.*` devices. | Mixed `eRender` / `eCapture` endpoints across 4 states (`ACTIVE`, `DISABLED`, `NOTPRESENT`, `UNPLUGGED`). | Initial enum `eRender` + `DEVICE_STATE_ACTIVE`; hot-plug `tryAddRenderDevice()` filters flow/state and removes devices leaving `ACTIVE`. |
| **Default Device (`isDefault()`)** | Single `kAudioHardwarePropertyDefaultOutputDevice` scalar. | Direct mapping; also drives `ProcessDeviceTracker` paused-process migration. | Three independent roles (`eConsole`, `eMultimedia`, `eCommunications`) per data flow. | Filter strictly to `eRender` + `eConsole` in `GetDefaultAudioEndpoint` and `OnDefaultDeviceChanged`. |
| **Master Volume & Mute** | Devices vary wildly: `VirtualMainVolume`, element-0 `VolumeScalar`, per-channel `1..N` scalars, or no control at all. | 3-tier read/write fallback hierarchy + per-channel average/all-muted synthesis + read-back verification. | Uniform `IAudioEndpointVolume` scalar (`0.0..1.0`) + mute + `IAudioEndpointVolumeCallback`. | Direct mapping via `SetMasterVolumeLevelScalar` / `SetMute` with `CoInitializer` guard. |
| **Per-App Volume & Mute** | **No OS per-app volume API.** Only macOS 14.2+ CoreAudio Process Taps (`AudioHardwareCreateProcessTap`). | Private aggregate device + `CATapDescription` + real-time `AudioDeviceIOProc` + `dsp::applyRampedGain()` + `SessionStateCache` + opt-in `VolumeMemory`. | Native `ISimpleAudioVolume` (`Get/SetMasterVolume`, `Get/SetMute`) on each `IAudioSessionControl`. | Direct mapping; intentionally ignores per-channel volume and grouping-parameter GUIDs (OS persists per-app volume natively). |
| **Per-App & Device Peak Metering** | **No OS peak meter API** for processes or output devices. | Process peak measured inside tap IOProc via atomic CAS max; device peak synthesized as `max(sessionPeaks, peakOnlyTapPeaks) * cachedVolume` (or `0` if muted). | Native `IAudioMeterInformation::GetPeakValue()` on both `IMMDevice` and `IAudioSessionControl`. | Polled directly on `PeriodicWorkThread` (with per-tick `CoInitializer` and throttled error logging). |
| **Session Lifecycle & Pause Handling** | Pausing playback clears `kAudioProcessPropertyDevices`, detaching the process from its device while alive; built-in transient system daemons also appear as CoreAudio processes. | `ProcessDeviceTracker` retains last-known bindings until exit and pins `systemsoundserverd` to the system output device; built-in transient system processes are excluded from the session list and given immediate-drop `m_peakOnlyTaps` while outputting. | Sessions transition to `AudioSessionStateExpired`; calling `UnregisterAudioSessionNotification()` inside `OnStateChanged` deadlocks WASAPI. | Dedicated `CAudioSessionLifetimeObserver` + `QueuedWorkThread<std::string>` two-phase dormant teardown off COM threads. |
| **Permissions (`ControlCapability`)** | Process taps require System Audio Recording (TCC) permission; no non-intrusive sync query, and muting while ungranted silences the app! | Start in passive `CATapUnmuted` (`PendingAuthorization`); promote in-place to `CATapMutedWhenTapped` (`Full`) once non-zero audio is observed (monitor-only taps stay `CATapUnmuted`). | No special user permission required for session enumeration/control. | Always `ControlCapability::Full` immediately on construction. |
| **Session Display Name & Icon** | CoreAudio process object only exposes PID and optional `BundleID`; Safari / `WKWebView` apps emit audio from shared `WebKit.framework` XPC helpers. | `resolveMacOSProcessIdentity()` attributes WebKit helpers to their responsible host `.app` (name, icon, host PID, cache key), then extracts `.app` name/path via `proc_pidpath()`, falling back to binary basename, `BundleID` suffix, or `"PID <n>"`; `systemsoundserverd` is `"System Sounds"` (`isSystemSounds()`), pinned, with the Sound settings icon. | `GetDisplayName()` is often empty or returns an opaque DLL resource string for System Sounds. | System Sounds check &rarr; `OpenProcess` + `QueryFullProcessImageNameW` &rarr; PE `FileDescription` (`Version.lib`) &rarr; exe path &rarr; session ID. |

---

## 3. State Ownership, Shadow Mirrors & Lock Discipline

### Base-Class Ownership vs. Backend Shadow Mirrors
`VolumeMixer` owns `std::map<std::string, std::shared_ptr<AudioDevice>>` and `AudioDevice` owns
`std::map<std::string, std::shared_ptr<AudioSession>>` as **private** members, exposing only
`std::weak_ptr` snapshots through `getDevices()` and `getSessions()`.

Because backends need to call platform-specific methods on their child objects (such as
`MacOSAudioDevice::syncSessions()`, `MacOSAudioDevice::peakSample()`, `WindowsAudioDevice::peakSample()`,
or accessing `WindowsAudioDevice::m_pPropertyStore`), each backend maintains a typed **shadow mirror
map**:

- **macOS**: `MacOSVolumeMixer::m_devicesByAudioId` (`AudioDeviceID -> shared_ptr<MacOSAudioDevice>`),
  `MacOSAudioDevice::m_sessions` (`AudioObjectID -> shared_ptr<MacOSAudioSession>`), and
  `MacOSAudioDevice::m_peakOnlyTaps` (`AudioObjectID -> unique_ptr<MacOSProcessTap>` for hidden
  monitor-only taps on active transient system processes).
- **Windows**: `WindowsVolumeMixer::m_audioDevicesMirror` (`deviceId -> shared_ptr<WindowsAudioDevice>`)
  and `WindowsAudioDevice::m_audioSessionsMirror` (`sessionId -> shared_ptr<WindowsAudioSession>`).

This keeps the public base classes completely free of backend types and eliminates `dynamic_cast`
overhead while ensuring every device or session remains alive until *both* the backend mirror and
the base-class map release their `std::shared_ptr` handles.

### Lock Hierarchy & Out-of-Lock Teardown Rules
Every layer obeys a strict top-down lock order and **never** holds a mutex across user observer
callbacks, heavy OS resource teardown, or synchronous thread/queue joins:

1. **Top-down lock order**:
   - Backend mixer mutex (`MacOSVolumeMixer::m_mutex` / `WindowsVolumeMixer::m_mutex`)
     &rarr; base `VolumeMixer::m_mutex` (non-recursive `std::mutex`)
     &rarr; `NotificationDispatcher::m_mutex` (leaf lock, held only to push onto `std::queue`).
   - Backend device mutex (`m_mutex`, `std::recursive_mutex`)
     &rarr; base `AudioDevice::m_mutex` (`std::recursive_mutex`)
     &rarr; `NotificationDispatcher::m_mutex`.
   - Backend session mutex (`m_mutex`, `std::recursive_mutex`)
     &rarr; base `AudioSession::m_mutex` (`std::recursive_mutex`)
     &rarr; `NotificationDispatcher::m_mutex`.
2. **Never invoke user callbacks under lock**: `updateFieldAndNotify()`, `addDevice()`,
   `removeDevice()`, `addSession()`, `removeSession()`, and `addObserver(..., true)` snapshot
   state and enqueue a closure onto `NotificationDispatcher` while holding the object mutex, then
   release the mutex immediately. Observers execute exclusively on the dispatcher worker thread and
   can freely call back into any getter (`getVolume()`, `getDevices()`, etc.) or mutator
   (`changeVolume()`, `addObserver()`, `removeObserver()`) without risking lock-inversion deadlock.
3. **Construct & destroy OS-backed children outside parent locks**:
   - In `MacOSVolumeMixer::refreshDevices()`, `MacOSAudioDevice::syncSessions()`,
     `MacOSAudioDevice::syncPeakOnlyTaps()`, and `WindowsVolumeMixer::tryAddRenderDevice()`, new
     devices/sessions/taps are constructed **outside**
     the parent mutex, inserted via `emplace()`, and any racing duplicate (or removed object) is
     moved into a local vector/pointer and destroyed **after** releasing the mutex. This prevents
     deadlocks when child constructors/destructors register or unregister OS listeners (`AudioObject*`,
     `dispatch_sync`, or COM `Unregister*`) that may synchronize with in-flight OS callback threads.
4. **Snapshot before polling**: Both `peakSample()` implementations copy `std::shared_ptr` handles
   into a local `std::vector` under lock, unlock, and then poll each child outside the parent mutex.

@dot "Lock ordering, snapshot-and-enqueue boundary, and deadlock-free callback loop"
digraph LockAndDispatch {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    subgraph cluster_producers {
        label="Producer Threads (OS HAL/COM, Peak Poller, User Mutators)";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=10;

        os_cb   [label="OS Callback Thread\n(GCD / WASAPI COM)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        poller  [label="PeriodicWorkThread\n(Peak Poller)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        caller  [label="User App Thread\nchangeVolume() / addObserver()", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
    }

    subgraph cluster_locks {
        label="Strict Top-Down Lock Hierarchy (Short Critical Sections Only)";
        style="rounded,filled";
        fillcolor="#faf5ff";
        color="#6d28d9";
        fontcolor="#2e1065";
        fontsize=10;

        be_lock   [label="1. Backend m_mutex\n(Shadow mirror map;\nno OS teardown inside)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        base_lock [label="2. Base m_mutex\nCompare via floatNearlyEqual()\nUpdate field + snapshotAndPrune()", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        disp_lock [label="3. Dispatcher m_mutex (Leaf)\nPush closure onto FIFO queue\nnotify_one()", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

        be_lock -> base_lock -> disp_lock;
    }

    subgraph cluster_worker {
        label="NotificationDispatcher Worker Thread (Zero Object Locks Held)";
        style="rounded,filled";
        fillcolor="#f8fbff";
        color="#0b5cad";
        fontcolor="#0f2942";
        fontsize=10;

        fifo_pop [label="Pop next FIFO task\nLock each weak_ptr<Observer>", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        obs_exec [label="User Observer Callback\nWrapped in per-observer try/catch\n(Exceptions -> LogLevel::Error)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

        fifo_pop -> obs_exec;
    }

    os_cb -> be_lock;
    poller -> be_lock;
    caller -> be_lock;
    caller -> base_lock [label="getters /\naddObserver()"];
    disp_lock -> fifo_pop [label="async FIFO\nhandoff", style=bold, color="#6d28d9"];
    obs_exec -> base_lock [label="safe re-entrant\nget*() / change*()", style=dashed, color="#047857"];
}
@enddot

---

## 4. Asynchronous FIFO Dispatch & Observer Engine

### Process-Wide `NotificationDispatcher` Singleton
All `VolumeMixer`, `AudioDevice`, and `AudioSession` instances acquire a shared
`std::shared_ptr<NotificationDispatcher>` via `NotificationDispatcher::acquire()`:

- **On-demand lifecycle (`std::weak_ptr` singleton)**: `acquire()` stores a function-local
  `static std::weak_ptr<NotificationDispatcher>` guarded by a `static std::mutex`. The single
  background worker thread spawns lazily when the first `vmx` object is constructed and stops
  automatically when the last owning `VolumeMixer`, `AudioDevice`, or `AudioSession` is destroyed—no
  global static destruction order hazards.
- **Cross-object strict FIFO ordering**: Because devices, sessions, and the mixer all share one
  queue, cross-object causal order is preserved automatically. For example, if a backend calls
  `addDevice()` followed by `device->updateName()` and `device->addSession()`, observers are
  guaranteed to receive `onAudioDeviceAdded` before any subsequent property or removal events.
- **Atomic `bNotifyNow` snapshot ordering**: When a caller invokes `addObserver(obs, true)`, the
  base class captures the current state (and current child `weak_ptr` maps) **while holding
  `m_mutex`**, appends `obs` to `m_observers`, and enqueues the initial snapshot task onto
  `m_dispatcher` *before* releasing `m_mutex`. Any concurrent `update*()` call must acquire
  `m_mutex` afterward and therefore enqueues its delta *behind* the initial snapshot in the FIFO
  queue.
- **Per-observer exception isolation**: `detail::dispatchToObservers()` wraps **each individual**
  observer call in `try/catch` and logs failures via `logMessage(LogLevel::Error, "Observer", ...)`.
  A second outer `try/catch` in `NotificationDispatcher::run()` protects arbitrary queued tasks
  (such as `bNotifyNow` snapshots). One throwing observer can never block sibling observers or
  terminate the dispatcher thread.
- **Self-destruction safety**: If user code drops the final `std::shared_ptr` holding a
  `NotificationDispatcher` from *inside* an observer callback (on the dispatcher thread itself),
  `~NotificationDispatcher()` detects `std::this_thread::get_id() == m_thread.get_id()`, logs an
  `Info` diagnostic, and calls `m_thread.detach()` rather than deadlocking on `m_thread.join()`.
  Tasks enqueued after `m_bStopping` is set are dropped and logged at `LogLevel::Info`.

### Change Suppression & Boundary-Preserving Float Equality (`ObserverUtils.h`)
Audio backends frequently report redundant callbacks or sub-perceptual floating-point noise (e.g.,
hardware volume quantization or residual peak jitter). `detail::updateFieldAndNotify()` suppresses
no-op notifications before touching `NotificationDispatcher`:

- **Discrete properties** (name, icon path, state, default flag, mute, `ControlCapability`):
  compared with `std::equal_to<ValueT>{}`.
- **Normalized floating-point properties**:
  - Device/session volume is compared in `detail::updateFieldAndNotify()` with
    `detail::floatNearlyEqual(a, b, 1e-4f)`.
  - Device/session peak samples (`updatePeakSample()`) store `m_peak` and forward straight to
    `m_pPeakSink`, where `detail::PeakRouter::onPeak()` applies the same
    `detail::floatNearlyEqual(a, b, 1e-4f)` filter independently per subscribed
    `VolumeMixer::Observer`.
  ```cpp
  if ((a == 0.0f) != (b == 0.0f) || (a == 1.0f) != (b == 1.0f))
  {
      return false; // Never coalesce transitions into or out of exact 0.0f or 1.0f
  }
  return std::fabs(a - b) <= epsilon;
  ```
  This eliminates redundant notifications from tiny noise (`0.50000f -> 0.50002f`) while guaranteeing
  that transitions to/from true silence (`0.00005f -> 0.0f`) or full scale (`0.99995f -> 1.0f`)
  are **always** delivered so UI meters cleanly settle at `0%` and `100%`.
- **Automatic weak-observer pruning**: `detail::snapshotAndPrune()` erases expired
  `std::weak_ptr<Observer>` entries inline during every dispatch; `detail::addUniqueObserver()`
  deduplicates registrations by comparing locked `std::shared_ptr` identity; and
  `detail::eraseObserver()` removes both the requested observer and any expired entries.

---

## 5. Periodic Peak Polling & Diagnostic Logging

### Steady-Clock `PeriodicWorkThread`
Neither OS provides push-based peak-level notifications, so both `MacOSVolumeMixer` and
`WindowsVolumeMixer` embed a `vmx::PeriodicWorkThread` initialized with `0ms` (paused):

- **Zero busy-waiting when paused**: When `m_period == 0ms`, the worker blocks indefinitely on
  `m_cv.wait()` until `changePeriod()` supplies a non-zero interval or `stop()` is called.
- **Responsive period changes**: `changePeriod()` sets `m_bPeriodUpdated = true` and notifies the
  condition variable immediately, waking the worker out of any long sleep (`wait_until(now + m_period)`)
  so transitioning from `1000ms` to `50ms` (or back to `0ms`) takes effect right away.
- **Lock-free callback execution & idempotent `stop()`**: `m_mutex` is unlocked before invoking
  `m_periodicFunction()`, and both mixer destructors explicitly call `m_peakSamplingThread.stop()`
  **before** releasing devices or unregistering OS listeners so the poller can never race with
  member teardown.

### Peak Rates per Observer (`PeakRouter`, `PeakSink`)
Observers ask the mixer, not devices or sessions, for peaks, each at its own `vmx::PeakRate`
(25 ms &times; 2<sup>n</sup>). `VolumeMixer` owns a `detail::PeakRouter` that holds each
observer's rate by `weak_ptr`:

- **Arbitration**: the fastest live rate wins. Whenever it changes (an observer added, re-rated,
  removed, or found expired on the next sample) the router calls the protected backend hook
  `setPeakSamplingPeriod()`, which only changes the backend's `PeriodicWorkThread` period and so
  is safe from the sampling thread itself. With no rate left, sampling pauses (`0ms`).
- **Routing**: `updatePeakSample()` on a device or session hands the level to its
  `detail::PeakSink`. A session's sink forwards to its device's sink with the session's ID, and a
  device's sink forwards to the router with the device's ID. Removing a session or device clears
  its sink (waiting out an in-flight sample), so a removed or orphaned object's peaks go nowhere.
- **Per-observer delivery**: with the mixer sampling at period *P* and an observer at period
  *Q* (a whole multiple of *P*), the router keeps the loudest of every *Q/P* samples per device and
  session and delivers it through the dispatcher to `Observer::onPeakSample(deviceId, sessionId,
  peak)`, skipping a level within `1e-4` of the last one that observer got.

### Lock-Free Fast-Path Diagnostic Logging (`Log.h` / `Log.cpp`)
Because logging calls are sprinkled across hot backend paths and observer error handlers,
`vmx::logMessage()` optimizes aggressively for the default unset-handler case:

- **Acquire/release atomic guard**: `setLogHandler()` stores the `LogHandler` under `LogState::mutex`
  and publishes `hasHandler.store(bool(handler), std::memory_order_release)`. `logMessage()` checks
  `hasHandler.load(std::memory_order_acquire)` first and returns immediately without acquiring any
  mutex when no handler is installed.
- **Invoke outside lock + exception firewall**: When a handler is active, `logMessage()` copies the
  `std::function` under lock, releases `LogState::mutex` (preventing deadlock if a handler calls
  `setLogHandler()` or re-enters `logMessage()`), and wraps invocation in `try/catch (...)` so a
  misbehaving user log sink can never break audio control or crash COM/HAL callbacks.

---

## Related Deep Dives

- @ref macos_architecture — CoreAudio HAL adaptation, `ProcessDeviceTracker`, `SessionStateCache`,
  and macOS 14.2+ `MacOSProcessTap` / TCC / real-time DSP
- @ref windows_architecture — Windows WASAPI / MMDevice filtering, COM adapters, and two-phase
  dormant session teardown
- @ref linux_architecture — libpulse on PipeWire and PulseAudio, app grouping, and peak meters
- @ref testing_and_ci — Test boundaries, Humble Object coverage map, sanitizers, and CI workflows
