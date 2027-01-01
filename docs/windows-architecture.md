# Windows Backend Architecture (WASAPI & COM) {#windows_architecture}

Windows exposes rich, native audio-mixer primitives through the **Core Audio / WASAPI / MMDevice**
COM APIs (`IMMDeviceEnumerator`, `IAudioEndpointVolume`, `IAudioSessionManager2`,
`ISimpleAudioVolume`, and `IAudioMeterInformation`). Unlike macOS, Windows handles per-application
gain attenuation and peak metering natively inside the OS audio engine—so VMX does not need to
intercept PCM buffers.

However, molding WASAPI and COM cleanly into the VMX model requires carefully overcoming a
different set of platform hazards: mixed render/capture and multi-state device enumeration, COM
threading apartment mismatches, C++ exceptions crossing COM ABI vtables, opaque or empty session
display names, and **WASAPI's infamous re-entrant deadlock** when unregistering session callbacks
during session expiration.

---

## 1. End-to-End Composition & COM Adapter Ownership

@dot "Windows backend object composition, COM interfaces, event adapters, and deferred teardown worker"
digraph WindowsComposition {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    subgraph cluster_mixer {
        label="WindowsVolumeMixer (inherits VolumeMixer)";
        style="rounded,filled";
        fillcolor="#f4fdf9";
        color="#047857";
        fontcolor="#064e3b";
        fontsize=11;

        w_mixer  [label="WindowsVolumeMixer\nCoInitializer (MTA)\nIMMDeviceEnumerator / Collection\nm_audioDevicesMirror", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        w_mm_cb  [label="CMMNotificationClient\n(IMMNotificationClient)\nHot-plug / State / Default / Name", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        w_poll   [label="PeriodicWorkThread\nCalls device->peakSample()\n(CoInitializer per tick)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

        w_mixer -> w_mm_cb [label="RegisterEndpointNotificationCallback"];
        w_mixer -> w_poll;
    }

    subgraph cluster_device {
        label="WindowsAudioDevice (inherits AudioDevice)";
        style="rounded,filled";
        fillcolor="#f4fdf9";
        color="#047857";
        fontcolor="#064e3b";
        fontsize=11;

        w_dev    [label="WindowsAudioDevice\nIMMDevice / IPropertyStore\nIAudioSessionManager2 / Enumerator\nIAudioEndpointVolume\nIAudioMeterInformation\nm_audioSessionsMirror", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        w_sn_cb  [label="CAudioSessionNotification\n(IAudioSessionNotification)\nOnSessionCreated()", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        w_vol_cb [label="CAudioEndpointVolumeCallback\n(IAudioEndpointVolumeCallback)\nOnNotify() -> Vol / Mute", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        w_lt_cb  [label="CAudioSessionLifetimeObserver\n(1 per session, IAudioSessionEvents)\nWatches AudioSessionStateExpired", fillcolor="#fee2e2", color="#b91c1c", fontcolor="#7f1d1d"];
        w_qwt    [label="QueuedWorkThread<std::string>\n(std::jthread - declared LAST!)\nTwo-phase dormant killSession()", fillcolor="#fee2e2", color="#b91c1c", fontcolor="#7f1d1d"];

        w_dev -> w_sn_cb;
        w_dev -> w_vol_cb;
        w_dev -> w_lt_cb [label="m_audioSessionLifetimeObservers"];
        w_lt_cb -> w_qwt [label="markSessionForDeletion()", style=dashed, color="#b91c1c"];
    }

    subgraph cluster_session {
        label="WindowsAudioSession (inherits AudioSession)";
        style="rounded,filled";
        fillcolor="#f4fdf9";
        color="#047857";
        fontcolor="#064e3b";
        fontsize=11;

        w_sess   [label="WindowsAudioSession\nIAudioSessionControl / Control2\nISimpleAudioVolume\nIAudioMeterInformation\nwindowName() PE VersionInfo", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        w_se_cb  [label="CAudioSessionEvents\n(IAudioSessionEvents)\nName / Icon / Vol / Mute / State", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];

        w_sess -> w_se_cb;
    }

    wasapi [label="Windows Core Audio / WASAPI / COM / Win32\nMMDevice API | AudioPolicy | EndpointVolume\nOpenProcess + QueryFullProcessImageNameW + Version.lib", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

    w_mixer -> w_dev [label="owns via addDevice()\n& m_audioDevicesMirror"];
    w_dev -> w_sess [label="owns via addSession()\n& m_audioSessionsMirror"];
    w_qwt -> w_dev [label="off-thread\nkillSession()", style=dashed, color="#b91c1c"];
    w_sess -> wasapi;
    w_mm_cb -> wasapi [dir=back, label="COM callbacks"];
    w_sn_cb -> wasapi [dir=back, label="new sessions"];
    w_vol_cb -> wasapi [dir=back, label="master vol/mute"];
    w_se_cb -> wasapi [dir=back, label="session props"];
}
@enddot

---

## 2. Molding Endpoint Enumeration & Hot-Plug Events (`WindowsVolumeMixer`)

WASAPI's `IMMNotificationClient` broadcasts events for **every** audio endpoint on the system—both
capture (`eCapture`, microphones) and render (`eRender`, speakers/headphones), across all four
endpoint states (`ACTIVE`, `DISABLED`, `NOTPRESENT`, `UNPLUGGED`), and across all three default
device roles (`eConsole`, `eMultimedia`, `eCommunications`).

VMX models a clean set of **active output devices** with a single boolean `isDefault()`.
`WindowsVolumeMixer` and `CMMNotificationClient` mold WASAPI to this contract via the following
state machine. Every event in it runs on the mixer's own worker thread, not on the one Windows
calls `CMMNotificationClient` on (decision 5 below):

@dot "WindowsVolumeMixer endpoint filtering and hot-plug state machine"
digraph WindowsEndpointLifecycle {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.5;
    nodesep=0.45;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    ev_add   [label="OnDeviceAdded(id)\nor OnDeviceStateChanged\n(id, DEVICE_STATE_ACTIVE)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
    filter   [label="tryAddRenderDevice(id)\n1. CoInitializer com{}\n2. Skip if already in mirror\n3. GetDevice() -> IMMEndpoint\n4. Require flow == eRender\n5. Require state == ACTIVE", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
    ignore   [label="Ignored\n(Capture device, inactive,\nor duplicate)", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];
    tracked  [label="Tracked Active Render Device\nConstructed OUTSIDE m_mutex\nInserted via emplace() + addDevice()\n(Race duplicates reset outside lock)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
    removed  [label="Removed & Destroyed\n1. Emit updateState(newState)\n2. Erase from mirror + removeDevice()\n3. Destroy WindowsAudioDevice\n   OUTSIDE m_mutex", fillcolor="#fef2f2", color="#b91c1c", fontcolor="#7f1d1d"];

    ev_add -> filter;
    filter -> ignore [label="eCapture or\n!= ACTIVE"];
    filter -> tracked [label="eRender &&\nACTIVE"];
    tracked -> tracked [label="OnDefaultDeviceChanged\n(flow == eRender && role == eConsole)\nOR OnPropertyValueChanged\n(PKEY_Device_DeviceDesc)"];
    tracked -> removed [label="OnDeviceRemoved(id)\nOR OnDeviceStateChanged\n(DISABLED / NOTPRESENT / UNPLUGGED)"];
}
@enddot

Key design decisions in `WindowsVolumeMixer`:
1. **Graceful headless startup (`E_NOTFOUND`)**: During construction,
   `GetDefaultAudioEndpoint(eRender, eConsole)` returns `E_NOTFOUND` on machines with no active
   audio output endpoints (e.g., headless CI runners or servers). Rather than failing construction,
   `WindowsVolumeMixer` logs at `LogLevel::Info` and proceeds with an empty default ID.
2. **Unified hot-plug gate (`tryAddRenderDevice`)**: Windows may fire `OnDeviceAdded` before a
   device becomes `DEVICE_STATE_ACTIVE`, or fire `OnDeviceStateChanged(DEVICE_STATE_ACTIVE)` when a
   previously disabled/unplugged device returns. Routing both events through `tryAddRenderDevice()`
   with out-of-lock construction + atomic `emplace()` + out-of-lock `duplicateDevice.reset()` makes
   device arrival idempotent and deadlock-free even if both callbacks race simultaneously.
3. **State transition notification before removal**: When a tracked device leaves
   `DEVICE_STATE_ACTIVE` (e.g., headphones unplugged), `handleDeviceStateChanged` first pushes
   `updateState(win::fromDeviceState(dwNewState))` so observers observing the device see the
   `Unplugged`/`Disabled`/`NotPresent` transition before `onAudioDeviceRemoved` arrives in FIFO
   order.
4. **Role and property filtering**:
   - `OnDefaultDeviceChanged` ignores `eCapture` and ignores `eMultimedia`/`eCommunications` roles,
     aligning `isDefault()` strictly with Windows' primary console render role (`eRender` +
     `eConsole`).
   - `OnPropertyValueChanged` filters strictly to `PKEY_Device_DeviceDesc` (ignoring unrelated
     driver/endpoint store property churn) and re-reads the updated name via `ScopedPropVariant`.
5. **Nothing on Windows' notification thread**: Microsoft's documentation for
   `IMMNotificationClient` says a callback must not block, and must not call back into the
   device enumerator. Releasing a removed endpoint's audio objects is such a call: it unregisters
   their own notifications (`UnregisterMediaCallback`), which waits for every notification in
   progress to end, the callback's own included. It never ends, and the callback holds the
   enumerator's lock, so the next `UnregisterEndpointNotificationCallback`, in
   `~WindowsVolumeMixer`, waits for ever too. VMX Deck saw exactly that when an HDMI or USB output
   went away on waking: its device list stopped changing, and Quit hung with the app's tray icon
   already gone. So each callback copies its event (the device ID, the new state) and queues it on
   `m_deviceEvents`, a `SerialWorker` whose thread has COM for as long as it runs, and returns at
   once. The worker keeps the events in order. `~WindowsVolumeMixer` unregisters the callback
   first, then stops the worker, dropping events that have not started. The test
   `WindowsNotificationClientTest` holds the mixer's lock and checks that every callback still
   returns.

---

## 3. Two-Phase Dormant Deferred Session Teardown (`WindowsAudioDevice`)

### The WASAPI Re-Entrant Deadlock & Callback-Unwind Race
WASAPI documents a strict constraint on `IAudioSessionEvents`:

> **Never call `IAudioSessionControl::UnregisterAudioSessionNotification()` synchronously from
> inside an `IAudioSessionEvents` callback.** Doing so deadlocks on WASAPI's internal session
> notification lock.

A naive fix—immediately spawning or signaling another thread to unregister and destroy the
`IAudioSessionEvents` listener—still has a subtle race: if the worker thread calls
`UnregisterAudioSessionNotification()` and drops the last COM reference *while* `OnStateChanged()`
is still returning on the WASAPI callback thread, the worker can stall or race with callback
unwind.

`WindowsAudioDevice` resolves both problems cleanly using **split COM listeners** and a **two-phase
dormant sweep** on `QueuedWorkThread<std::string>` (`std::jthread`):

@dot "Two-phase dormant deferred session teardown avoiding WASAPI callback deadlock and unwind race"
digraph WindowsDeferredTeardown {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.5;
    nodesep=0.45;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    subgraph cluster_com {
        label="WASAPI COM Notification Thread (Must NEVER call UnregisterAudioSessionNotification)";
        style="rounded,filled";
        fillcolor="#fef2f2";
        color="#b91c1c";
        fontcolor="#7f1d1d";
        fontsize=10;

        c_se [label="WindowsAudioSession's CAudioSessionEvents\nOnStateChanged(Expired)\n-> updateState(State::Expired)", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        c_lt [label="WindowsAudioDevice's CAudioSessionLifetimeObserver\nOnStateChanged(Expired)\n-> m_parent.markSessionForDeletion(m_id)\n-> return S_OK immediately", fillcolor="#fee2e2", color="#b91c1c", fontcolor="#7f1d1d"];
    }

    q [label="QueuedWorkThread<std::string>\n(std::jthread + mutex + condition_variable_any)\nFIFO queue of expired session IDs", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

    subgraph cluster_kill {
        label="Off-Thread WindowsAudioDevice::killSession(sessionId) (under m_mutex)";
        style="rounded,filled";
        fillcolor="#f4fdf9";
        color="#047857";
        fontcolor="#064e3b";
        fontsize=10;

        p1 [label="Phase 1: Sweep Previously Dormant Observers\nstd::erase_if(m_audioSessionLifetimeObservers, isReadyForDeletion)\n-> ~CAudioSessionLifetimeObserver() safely calls\n   UnregisterAudioSessionNotification(this)", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
        p2 [label="Phase 2: Destroy Current Session\nm_audioSessionsMirror.erase(sessionId)\nremoveSession(sessionId)\n-> ~WindowsAudioSession() unregisters CAudioSessionEvents\n-> Observers receive onAudioSessionRemoved(sessionId)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        p3 [label="Phase 3: Mark Current Lifetime Observer Dormant\nm_audioSessionLifetimeObservers[sessionId]->markForDeletion()\n(Kept alive until next sweep or ~WindowsAudioDevice()\nso OnStateChanged() finishes unwinding cleanly)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];

        p1 -> p2 -> p3;
    }

    c_lt -> q [label="queue(sessionId)\n(non-blocking)"];
    q -> p1 [label="worker pops\nsessionId"];
    c_se -> p2 [style=dotted, label="FIFO: Expired arrives\nbefore Removed"];
}
@enddot

### Why Split `CAudioSessionLifetimeObserver` From `CAudioSessionEvents`?
Each WASAPI `IAudioSessionControl` has **two** separate COM event sinks attached to it:
1. `CAudioSessionEvents` (owned by `WindowsAudioSession`): forwards display name, icon path, volume,
   mute, and `State` updates into `AudioSession::update*()`.
2. `CAudioSessionLifetimeObserver` (owned by `WindowsAudioDevice`): listens **only** for
   `OnStateChanged(AudioSessionStateExpired)` and triggers `markSessionForDeletion(m_id)`.

Separating ownership lets `WindowsAudioDevice` destroy `WindowsAudioSession` immediately in Phase 2
(releasing `IAudioSessionControl2`, `ISimpleAudioVolume`, `IAudioMeterInformation`, and
`CAudioSessionEvents`) while keeping the lightweight `CAudioSessionLifetimeObserver` dormant until
Phase 1 of the next expiration (or `~WindowsAudioDevice()`).

### Critical Destructor Member-Declaration Ordering
In `WindowsAudioDevice.h`, `QueuedWorkThread<std::string> m_queuedWorkThread` is deliberately
declared **last** among all data members. C++ destroys members in reverse declaration order:
1. `~WindowsAudioDevice()` body runs first: unregisters `IAudioEndpointVolumeCallback` and
   `IAudioSessionNotification` so no new sessions can be created during teardown.
2. `~QueuedWorkThread()` runs **next** (via `std::jthread`'s automatic `request_stop()` + `join()`):
   waits for any in-flight `killSession()` call to exit cleanly.
3. Only **after** the worker thread has joined are `m_audioSessionsMirror`,
   `m_audioSessionLifetimeObservers`, and the underlying COM `SmartComPtr` interfaces destroyed.

---

## 4. COM Apartment Discipline, RAII & ABI Exception Firewall (`WindowsUtils.h`)

### Apartment-Safe `CoInitializer`
COM requires every thread invoking COM methods to have initialized an apartment, yet VMX cannot
control which threads host applications use (UI frameworks like WPF/Win32/Qt typically initialize
their main thread as STA, whereas background worker threads like `PeriodicWorkThread` or caller
worker pools may have no COM apartment at all).

`vmx::CoInitializer` solves this cleanly:
- Calls `CoInitializeEx(nullptr, COINIT_MULTITHREADED)`.
- Sets `m_bCoInitialized = true` and balances with `CoUninitialize()` in `~CoInitializer()` **only**
  if `SUCCEEDED(hr)`.
- Explicitly tolerates `RPC_E_CHANGED_MODE` (logged neither as warning nor error) so callers on STA
  threads work seamlessly without corrupting their existing apartment.
- Instantiated both as a member of `WindowsVolumeMixer` and as a stack guard at every cross-thread
  entry point: `changeVolume()`, `changeMute()`, `peakSample()`, `tryAddRenderDevice()`,
  `OnPropertyValueChanged()`, and `OnSessionCreated()`.

### Deterministic RAII Wrappers & Error Handling Split
`src/WindowsUtils.h` provides zero-overhead RAII wrappers ensuring no COM interface, `PROPVARIANT`,
or Win32 kernel handle leaks across early returns or thrown exceptions:
- **`SmartComPtr<ComClass>`**: Move-only COM smart pointer with explicit `bool bAddRef` constructor
  parameter (`true` when retaining a borrowed parameter like `IMMDevice*`, `false` when adopting a
  newly created `CoCreateInstance`/`QueryInterface`/`new` pointer whose refcount is already `1`).
- **`ScopedPropVariant`**: Pairs `PropVariantInit()` with `PropVariantClear()`.
- **`ScopedHandle`**: Pairs Win32 `HANDLE` ownership with `CloseHandle()` (guarding both `nullptr`
  and `INVALID_HANDLE_VALUE`).
- **Construction vs. runtime error policy**:
  - Constructors use `CHECK_HRESULT(hr)` (throwing `std::runtime_error` with file, line, and hex
    `HRESULT`) because an uninitialized `IMMDeviceEnumerator` or broken `IAudioSessionControl`
    cannot form a valid object.
  - Runtime controls (`changeVolume()`, `changeMute()`) **never throw**: they log the failing
    `HRESULT` via `vmx::logMessage(LogLevel::Error, ...)` and return `false`.

### Where the COM Objects Come From

Only `WindowsVolumeMixer` creates a COM object of its own: the `IMMDeviceEnumerator`, with
`CoCreateInstance`. Every other object (devices, endpoint volumes, meters, session managers,
sessions) is reached from it, and `WindowsAudioDevice` and `WindowsAudioSession` take theirs in
their constructors. `WindowsVolumeMixer(IMMDeviceEnumerator*)` takes the enumerator instead, so a
test can hand it a fake one and drive the whole backend without an audio device.

### COM ABI Exception Firewall
C++ exceptions must never unwind across a COM vtable boundary into Windows Audio Service RPC/COM
threads. Every callback override across all five COM adapter classes (`CMMNotificationClient`,
`CAudioSessionLifetimeObserver`, `CAudioSessionNotification`, `CAudioEndpointVolumeCallback`, and
`CAudioSessionEvents`) wraps its body in `try/catch (const std::exception&)` + `catch (...)`, logs
at `LogLevel::Info`, and returns `E_FAIL`. All five adapters also implement thread-safe
`InterlockedIncrement`/`InterlockedDecrement` reference counting. `CMMNotificationClient`'s
callbacks only queue their event (§2, decision 5), so the firewall there is around the queueing,
and its handlers' exceptions are caught and logged by `SerialWorker`.

---

## 5. Session Display Name Fallback Chain (`WindowsAudioSession`)

Many Win32 applications never call `IAudioSessionControl::SetDisplayName()`, leaving
`GetDisplayName()` empty. Conversely, Windows' built-in System Sounds session returns an opaque
resource string (such as `@%SystemRoot%\System32\AudioSrv.Dll,-202`) rather than a readable label.

`WindowsAudioSession` (both at construction and inside `CAudioSessionEvents::OnDisplayNameChanged`)
normalizes display names through the following fallback pipeline:

@dot "WindowsAudioSession display name resolution pipeline (windowName())"
digraph WindowsDisplayName {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.42;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    s0 [label="Check IsSystemSoundsSession() == S_OK", shape=diamond, fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];
    r_sys [label="Return \"System Sounds\"", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

    s1 [label="Check IAudioSessionControl::GetDisplayName()\n(non-empty UTF-8 string?)", shape=diamond, fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];
    r_disp [label="Use WASAPI Display Name", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

    s2 [label="OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, pid)\n+ QueryFullProcessImageNameW()\n(Dynamic buffer growth: MAX_PATH -> up to 32,768 chars)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

    s3 [label="Query PE Version Resource (Version.lib)\nGetFileVersionInfoW -> \\VarFileInfo\\Translation\n-> \\StringFileInfo\\<lang><cp>\\FileDescription", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

    r_desc [label="Use PE FileDescription\n(e.g. \"Google Chrome\", \"Spotify\")", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
    r_path [label="Fallback: Full UTF-8 Executable Path", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
    r_id   [label="Final Fallback: WASAPI Session Instance ID (m_id)", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

    s0 -> r_sys [label="yes"];
    s0 -> s1 [label="no"];
    s1 -> r_disp [label="non-empty"];
    s1 -> s2 [label="empty"];
    s2 -> r_id [label="OpenProcess / query\nfailed (e.g. elevated PID)"];
    s2 -> s3 [label="imagePathW ok"];
    s3 -> r_desc [label="non-empty FileDescription"];
    s3 -> r_path [label="no version info"];
}
@enddot

---

## 6. Native Peak Metering & Intentional WASAPI Divergences

- **Native hardware/engine peak meters**: Unlike macOS (which must intercept PCM streams and
  synthesize device peaks), `WindowsAudioDevice` and `WindowsAudioSession` query WASAPI's native
  `IAudioMeterInformation::GetPeakValue()` directly from `PeriodicWorkThread`. On
  `WindowsAudioSession::peakSample()`, a `m_bLoggedPeakFailure` latch throttles transient
  `GetPeakValue` failures (for example while a session is expiring) to a single `LogLevel::Info`
  message per outage and reports `0.0f`.
- **Per-channel session volume (`OnChannelVolumeChanged`)**: Deliberately ignored. VMX exposes a
  single normalized scalar master volume per session (`ISimpleAudioVolume::Get/SetMasterVolume`)
  for cross-platform parity with macOS.
- **WASAPI session grouping (`OnGroupingParamChanged`)**: Deliberately ignored rather than merging
  sessions that share a WASAPI grouping GUID. VMX exposes each `IAudioSessionControl` instance
  individually (with its PID, name, and `isSystemSounds()` flag) so higher-level consumers can
  choose their own grouping policy (e.g., grouping by executable/app identity).
- **Control capability**: Because Windows requires no interactive OS capture permission for WASAPI
  session control, `WindowsAudioSession` immediately publishes
  `AudioSession::ControlCapability::Full` upon construction.
- **Volume memory (`VolumeMixerOptions::volumeMemoryFile`)**: Deliberately ignored by
  `WindowsVolumeMixer`. Windows' audio engine already persists per-application volumes natively
  across runs, so `volumeMemoryError()` always returns an empty string on Windows.

---

## Related Pages

- @ref internal_architecture — Shared core infrastructure, lock hierarchy, and FIFO observer engine
- @ref macos_architecture — macOS CoreAudio HAL & Process Tap backend architecture
- @ref testing_and_ci — Unit test boundaries, sanitizer suites, and CI/CD pipelines
