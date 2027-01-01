# macOS Backend Architecture (CoreAudio & Process Taps) {#macos_architecture}

Unlike Windows WASAPI, macOS CoreAudio does **not** provide a built-in per-application volume
mixer, per-process peak meters, or an endpoint-level output peak meter. Instead, CoreAudio exposes
a low-level hardware abstraction layer (`AudioObject*`), a flat list of audio client processes
(`kAudioHardwarePropertyProcessObjectList`), and—starting in **macOS 14.2**—CoreAudio Process Taps
(`AudioHardwareCreateProcessTap`) gated by **System Audio Recording** TCC permissions.

To mold CoreAudio into the unified VMX model (`VolumeMixer` &rarr; `AudioDevice` &rarr;
`AudioSession`) without clicks, dropouts, feedback loops, or accidental app muting, the macOS
backend composes a private aggregate-device interception pipeline, a real-time DSP gain ramper, a
pause-retaining process tracker, and a persistent per-app settings cache.

---

## 1. End-to-End Composition & Ownership

@dot "macOS backend object composition, serial GCD queues, real-time IOProc, and CoreAudio HAL boundaries"
digraph MacOSComposition {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    subgraph cluster_mixer {
        label="MacOSVolumeMixer (inherits VolumeMixer)";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=11;

        m_mixer   [label="MacOSVolumeMixer\nm_devicesByAudioId\nm_trackedProcessObjects\nm_bDestroyed (atomic)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        m_q_mix   [label="Serial GCD Queue\ncom.vmx.macos.mixer\n(System + Process listeners)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        m_tracker [label="ProcessDeviceTracker\nRetains paused bindings\nMigrates on default change\npinnedProcesses (System Sounds)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        m_cache   [label="SessionStateCache (shared_ptr)\nPID -> m_cacheKey fallback\nvolume / mute persistence", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        m_vmem    [label="VolumeMemory (optional)\nAppVolumeStore file\nremembered across runs", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        m_policy  [label="MacOSProcessPolicy &\nSystemSounds\ntransient filter & WebKit host", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
        m_poll    [label="PeriodicWorkThread\nCalls device->peakSample()", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

        m_mixer -> m_q_mix;
        m_mixer -> m_tracker;
        m_mixer -> m_cache;
        m_mixer -> m_vmem;
        m_mixer -> m_policy;
        m_mixer -> m_poll;
    }

    subgraph cluster_device {
        label="MacOSAudioDevice (inherits AudioDevice)";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=11;

        m_dev   [label="MacOSAudioDevice\nAudioDeviceID + persistent UID\nm_sessions + m_peakOnlyTaps\nm_cachedVolume / m_cachedMuted", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        m_q_dev [label="Serial GCD Queue\ncom.vmx.macos.device\n(Name/Alive/Jack/Vol/Mute)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];

        m_dev -> m_q_dev;
    }

    subgraph cluster_session {
        label="MacOSAudioSession (inherits AudioSession)";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=11;

        m_sess   [label="MacOSAudioSession\nAudioObjectID + PID + m_cacheKey\nresolveMacOSProcessIdentity()\nisMacOSSystemSoundsProcess()\nControlCapability state", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        m_q_sess [label="Serial GCD Queue\ncom.vmx.macos.session\n(IsRunningOutput / IsRunning)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];

        m_sess -> m_q_sess;
    }

    subgraph cluster_tap {
        label="MacOSProcessTap (ObjC++ / ARC - macOS 14.2+)";
        style="rounded,filled";
        fillcolor="#fef2f2";
        color="#b91c1c";
        fontcolor="#7f1d1d";
        fontsize=11;

        m_tap_ctl [label="Tap Lifecycle Controller\nm_lifecycleMutex\nCATapDescription (tapId)\nPrivate Aggregate Device\n(active or bMonitorOnly)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        m_q_rec   [label="RecoveryState GCD Queue\ncom.vmx.macos.tap-recovery\nDISPATCH_SOURCE_TYPE_DATA_OR", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];
        m_ioproc  [label="Real-Time AudioDeviceIOProc\n(noexcept, lock-free, alloc-free)\ndsp::applyRampedGain() / measurePeak()\natomic peakAccumulator", fillcolor="#fee2e2", color="#b91c1c", fontcolor="#7f1d1d"];

        m_tap_ctl -> m_q_rec [label="config listeners &\nauth wakeup"];
        m_tap_ctl -> m_ioproc [label="AudioDeviceStart\n/ Stop"];
        m_ioproc -> m_q_rec [label="dispatch_source_merge_data()\n(__unsafe_unretained)", style=dashed, color="#b91c1c"];
    }

    hal [label="macOS CoreAudio HAL & Frameworks\nkAudioObjectSystemObject (RunLoop = nullptr)\nAudioHardwareCreateProcessTap / AggregateDevice\nlibproc (proc_pidpath)\nresponsibility_get_pid_responsible_for_pid", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

    m_mixer -> m_dev [label="owns via addDevice()\n& m_devicesByAudioId"];
    m_dev -> m_sess [label="syncSessions()\naddSession()"];
    m_dev -> m_tap_ctl [style=dashed, label="syncPeakOnlyTaps()\n(bMonitorOnly = true)"];
    m_sess -> m_tap_ctl [label="unique_ptr\nsetVolume/setMute/consumePeak"];
    m_sess -> m_cache [style=dotted, label="find / persist"];
    m_sess -> m_vmem [style=dotted, label="recall / remember"];
    m_sess -> m_policy [style=dotted, label="identity / System Sounds"];
    m_tap_ctl -> hal;
    m_q_mix -> hal [dir=back, label="HAL events"];
    m_q_dev -> hal [dir=back, label="device props"];
    m_q_sess -> hal [dir=back, label="process props"];
}
@enddot

### The CoreAudio Table (`MacOSCoreAudioApi`)

The backend calls no CoreAudio function directly. It goes through `MacOSCoreAudioApi`, a table of
function pointers named after the functions, as `LinuxPulseApi` does for libpulse.
`MacOSVolumeMixer`, `MacOSAudioDevice`, `MacOSAudioSession` and `MacOSProcessTap::create()` take the
table as their last parameter and hand it to the objects they create. The default is
`MacOSCoreAudioApi::system()`, the system's own functions.

- The table is held by reference, so it must outlive every object made with it.
- A new CoreAudio call goes into `VMX_COREAUDIO_FUNCTIONS`, never straight into a class.
- The two process tap functions are declared for Objective-C only and need macOS 14.2. The table
  lists them by hand, and the system's versions check the macOS version.

---

## 2. CoreAudio HAL Event Delivery Without `CFRunLoop`

By default, CoreAudio HAL dispatches property listener notifications onto the host application's
main `CFRunLoop`. Command-line tools, background daemons, and terminal UIs (such as
`examples/ftxui-observer`) do not pump a `CFRunLoop`, which would silently starve all hot-plug and
volume notifications.

### Design Decisions (`MacOSVolumeMixer`, `MacOSAudioDevice`, `MacOSAudioSession`)
1. **Detaching the HAL run loop**: On construction, `MacOSVolumeMixer` sets
   `kAudioHardwarePropertyRunLoop` to `nullptr` on `kAudioObjectSystemObject`. This instructs
   CoreAudio to deliver property notifications from its own internal background thread regardless of
   whether the host embeds an AppKit/Cocoa run loop.
2. **Per-component serial GCD queues**: Every CoreAudio listener block is bound to a dedicated
   `DISPATCH_QUEUE_SERIAL` (`com.vmx.macos.mixer`, `com.vmx.macos.device`,
   `com.vmx.macos.session`, `com.vmx.macos.tap-recovery`) via
   `AudioObjectAddPropertyListenerBlock()`. Serializing callbacks per object eliminates concurrent
   property-refresh races while keeping slow work on one device from blocking unrelated devices.
3. **Destruction fence & synchronous queue drain**: Because CoreAudio may already have queued a
   block onto GCD when an object begins destroying:
   - Each destructor first sets `m_bDestroyed.store(true, std::memory_order_release)` (checked at
     the top of every listener block with `memory_order_acquire`).
   - Next, it unregisters all `AudioObjectRemovePropertyListenerBlock()` entries **without holding
     `m_mutex`** (preventing lock-inversion deadlocks with CoreAudio HAL locks).
   - Finally, it executes `dispatch_sync(m_listenerQueue, ^{})` to drain any already-dispatched
     block before calling `dispatch_release()` and `Block_release()`.
4. **Exception firewall around CoreAudio blocks**: Every GCD listener block wraps its handler in
   `try/catch` and logs via `vmx::logMessage(LogLevel::Info, ...)`, preventing C++ exceptions from
   escaping into Objective-C / libdispatch runtime frames.

---

## 3. Device Enumeration, Feedback-Loop Prevention & Volume Fallbacks

### Preventing Self-Tapping Feedback Loops & Ghost Devices
Because `MacOSProcessTap` creates a **private CoreAudio aggregate device** for every tapped
application and writes tapped audio into it from the host process:

1. **Ghost-device exclusion**: Every aggregate device created by `MacOSProcessTap` is assigned a
   UID prefixed with `MacOSProcessTap::kAggregateUidPrefix` (`"com.vmx.tap-aggregate."`).
   `MacOSVolumeMixer::refreshDevices()` skips any `AudioDeviceID` whose
   `kAudioDevicePropertyDeviceUID` starts with this prefix, ensuring private tap aggregates never
   leak into `VolumeMixer::getDevices()`.
2. **Output-only filtering**: Only devices where `macos::getOutputChannelCount(deviceId) > 0`
   (summing `mBuffers[i].mNumberChannels` across `kAudioDevicePropertyStreamConfiguration` on
   `kAudioObjectPropertyScopeOutput`) are surfaced as `AudioDevice`s; pure microphones/inputs are
   excluded.
3. **Self-PID exclusion**: When `MacOSVolumeMixer::refreshProcesses()` iterates
   `kAudioHardwarePropertyProcessObjectList`, it checks `kAudioProcessPropertyPID` against
   `getpid()` and skips the host process itself. Without this guard, VMX would discover its own
   process outputting tapped audio through private aggregates, attach a tap to itself, and create a
   runaway audio feedback loop.

### 3-Tier Master Volume & Mute Fallback Hierarchy (`MacOSAudioDevice`)
CoreAudio drivers are inconsistent across hardware (built-in speakers, Bluetooth headsets, USB DACs,
HDMI/DisplayPort monitors, virtual audio devices). Some expose `VirtualMainVolume`, some expose
only main-element (`0`) `VolumeScalar`, some expose only per-channel (`1..N`) scalars, and HDMI
outputs often expose no settable volume control at all.

@dot "MacOSAudioDevice master volume and mute fallback resolution hierarchy"
digraph MacOSVolumeFallback {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.45;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    subgraph cluster_vol {
        label="Master Volume: readVolume() / changeVolume()";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=11;

        v1 [label="Tier 1: VirtualMainVolume\nkAudioHardwareServiceDeviceProperty_VirtualMainVolume\n(ScopeOutput, ElementMain)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        v2 [label="Tier 2: Main Volume Scalar\nkAudioDevicePropertyVolumeScalar\n(ScopeOutput, ElementMain)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        v3 [label="Tier 3: Per-Channel Volume Scalars\nChannels 1..m_outputChannelCount\nRead: arithmetic mean | Write: set each settable ch", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        v4 [label="Fallback (e.g. HDMI / fixed-gain DAC)\nRead: 1.0f | Write: return false + LogLevel::Info", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

        v1 -> v2 [label="absent / not settable"];
        v2 -> v3 [label="absent / not settable"];
        v3 -> v4 [label="no channels available"];
    }

    subgraph cluster_mute {
        label="Master Mute: readMute() / changeMute()";
        style="rounded,filled";
        fillcolor="#f8fbff";
        color="#0b5cad";
        fontcolor="#0f2942";
        fontsize=11;

        m1 [label="Tier 1: Main Mute\nkAudioDevicePropertyMute\n(ScopeOutput, ElementMain)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        m2 [label="Tier 2: Per-Channel Mute\nChannels 1..m_outputChannelCount\nRead: true iff all present ch muted\nWrite: set each settable ch", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];
        m3 [label="Fallback\nRead: false | Write: return false + LogLevel::Info", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

        m1 -> m2 [label="absent / not settable"];
        m2 -> m3 [label="no channels available"];
    }
}
@enddot

Additional `MacOSAudioDevice` molding details:
- **Post-write read-back**: After `changeVolume()` or `changeMute()`, `MacOSAudioDevice` always
  re-reads `readVolume()` / `readMute()`, updates `m_cachedVolume` / `m_cachedMuted`, and calls
  `updateVolume()` / `updateMute()` so cached state reflects any hardware quantization or rejected
  write immediately.
- **Listeners on every channel**: The constructor registers property listeners not only on
  `VirtualMainVolume`, main `VolumeScalar`, and main `Mute`, but also on `VolumeScalar` and `Mute`
  for every output channel `1..m_outputChannelCount` where present.
- **Availability state mapping**: `readState()` checks `kAudioDevicePropertyDeviceIsAlive`
  (`0` &rarr; `State::NotPresent`), then `kAudioDevicePropertyJackIsConnected` (`0` &rarr;
  `State::Unplugged`), defaulting to `State::Active`.
- **Synthesized device peak meter**: Because CoreAudio has no output-endpoint peak meter,
  `MacOSAudioDevice::peakSample()` samples every child `MacOSAudioSession::peakSample()` **and**
  any active hidden monitor-only taps for transient system processes (`m_peakOnlyTaps`), computes
  `maxSessionPeak`, and scales it by `m_cachedVolume` (or `0.0f` when `m_cachedMuted` is true) using
  relaxed atomics.

---

## 4. Pause Retention, Device Migration & Session State Persistence

### The macOS Pause-Detach Problem (`ProcessDeviceTracker`)
On macOS, when a user pauses playback in Safari, Spotify, or Music, the application typically tears
down its `AudioQueue` / `AUGraph` output stream. CoreAudio keeps the process entry alive in
`kAudioHardwarePropertyProcessObjectList`, but its `kAudioProcessPropertyDevices` array becomes
**empty**.

If `MacOSVolumeMixer` destroyed the `MacOSAudioSession` and its `MacOSProcessTap` whenever
`kAudioProcessPropertyDevices` went empty, two severe UX bugs would occur:
1. The app would vanish from the volume mixer UI every time the user paused playback.
2. When the user pressed Play again, CoreAudio would start playing audio *before* VMX received
   the HAL notification and rebuilt a process tap, leaking a loud burst of unattenuated audio!

`vmx::ProcessDeviceTracker<AudioObjectID, AudioDeviceID>` (factored into a pure C++20 header under
`src/ProcessDeviceTracker.h` so it is exhaustively unit-tested on all platforms) solves this by
maintaining a small state machine across every `refreshProcesses()` snapshot:

@dot "ProcessDeviceTracker state transitions for pause retention and default-device migration"
digraph ProcessDeviceTrackerFlow {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.45;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    idle     [label="Idle / Never Attached\n(In ProcessObjectList,\nno output devices yet)\n-> Ignored (no session)", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];
    attached [label="Actively Attached\n(currentProcessDevices non-empty)\n-> Save binding in\nm_lastDevicesByProcess", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];
    retained [label="Paused / Retained\n(Still in activeProcesses,\ncurrentProcessDevices empty)\n-> Keep tap armed on last device", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
    dropped  [label="Removed / Forgotten\n-> Session & tap destroyed\n(erase m_lastDevicesByProcess)", fillcolor="#fef2f2", color="#b91c1c", fontcolor="#7f1d1d"];

    idle -> attached [label="outputs to known\ndevice D"];
    attached -> attached [label="explicit switch\nD1 -> D2"];
    attached -> retained [label="pause / detach\n(devices empty)"];
    retained -> attached [label="resume playback\n(tap already armed!)"];
    retained -> retained [label="default changes D1 -> D2:\nmigrate D1 bindings to D2"];
    attached -> dropped [label="process exits"];
    retained -> dropped [label="process exits OR\nnon-default device unplugged"];
}
@enddot

Key invariants enforced by `ProcessDeviceTracker::resolve()`:
- **Never creates sessions for silent background processes**: Processes that appear in
  `kAudioHardwarePropertyProcessObjectList` without ever attaching to a known output device are
  ignored.
- **Smart default-device migration**: When a paused process was retained on the *previous* system
  default device (`prevDefaultDeviceId`) and the user switches the system default to a new valid
  device (`defaultDeviceId`), the retained binding migrates automatically to the new default device.
  Processes that were pinned to a *non-default* device stay pinned there (or are pruned if that
  device is unplugged).
- **Clean exit cleanup**: As soon as a process disappears from `activeProcesses`, its retained entry
  is erased so a later reuse of the same `AudioObjectID` starts fresh.
- **Pinned processes are always present**: `resolve()` takes an optional `pinnedProcesses` map.
  `MacOSVolumeMixer` pins `systemsoundserverd` (the system sounds daemon) to the
  `kAudioHardwarePropertyDefaultSystemOutputDevice`, the device Sound settings plays sound effects
  through. While the daemon plays nothing it sits on that device instead of being ignored, so the
  System Sounds session is always there, as on Windows; while it plays, it follows the devices it
  actually uses. The mixer listens for changes of the system output device and moves it.
- **Transient built-in system processes stay hidden from the session list**: Built-in macOS
  background daemons and CoreServices agents (e.g. `PowerChime`, `NotificationCenter`,
  `ControlCenter`, `avconferenced`, `heard`, `QuickLookUIService`, Siri/speech daemons) are
  classified by `vmx::isMacOSTransientSystemProcess()` in `src/MacOSProcessPolicy.h` (matching 9
  system executable path prefixes—including both active and staged `Incoming/OS` Cryptex roots—with
  a carve-out for user-launched utilities under `/System/Library/CoreServices/Applications/`, plus
  17 bundle-ID fallbacks when `proc_pidpath()` is unavailable) and excluded from
  `ProcessDeviceTracker` and `AudioDevice::getSessions()`. `MacOSVolumeMixer` listens to both
  `kAudioProcessPropertyDevices` and `kAudioProcessPropertyIsRunningOutput` on tracked process
  objects: while a transient process is actively outputting (`kAudioProcessPropertyIsRunningOutput
  != 0`) on a known device, `MacOSAudioDevice::syncPeakOnlyTaps()` attaches a passive
  `CATapUnmuted` monitor-only `MacOSProcessTap` (`bMonitorOnly = true`) so its audio still shows up
  on the device's peak meter; as soon as output stops, the tap is dropped immediately.

### Cross-Session Settings Persistence (`SessionStateCache`)
Because CoreAudio has no OS-side per-app mixer database, `MacOSVolumeMixer` owns a shared
`std::shared_ptr<SessionStateCache>` passed to every `MacOSAudioDevice` and `MacOSAudioSession`:

- **Two-tier lookup (`find()` + `VolumeMemory` fallback)**: `find(cachePid, m_cacheKey)` checks the
  effective process ID first (for WebKit helpers, `cachePid` is `0` so helpers are keyed by their
  owning host app's `m_cacheKey`—its `.app` path or name—rather than colliding under
  `com.apple.WebKit.GPU`), falls back to `m_cacheKey` (bundle ID for normal apps, host app key for
  WebKit helpers), then checks `VolumeMemory::recall()` if configured, and finally defaults to
  `{1.0f, false}`.
- **Zero-leak initialization**: `MacOSAudioSession` queries `SessionStateCache` *before* calling
  `MacOSProcessTap::create()` and passes `initialSettings.volume` and `initialSettings.bMuted`
  directly into the tap constructor. When the process is already TCC-authorized, the tap starts
  immediately in `CATapMutedWhenTapped` with `m_currentGain` initialized to the cached gain—so even
  a device migration or app restart never emits an unattenuated frame.

### Volume Memory Across Runs (`VolumeMemory`)
`SessionStateCache` lasts as long as the mixer. With `VolumeMixerOptions::volumeMemoryFile` set,
`MacOSVolumeMixer` also owns a `VolumeMemory` (an `AppVolumeStore` file behind a mutex), passed
down to every session beside the cache:

- **Key**: `appVolumeKey()`: `system-sounds`, else `icon:` and the `.app` path, else `name:` and
  the session name, the same keys VMX Deck used, so its `app-volumes.txt` files carry over.
- **Restore**: a session with no `SessionStateCache` entry starts at its remembered volume, set
  before the tap is created like any cached volume, so the app is never heard louder first.
- **Remember**: `changeVolume()` remembers the new volume. Only VMX changes per-app volume on
  macOS, so that sees every change. A thread of its own writes the file a second after the first
  unsaved change (one write for a whole slider drag), and the destructor writes what is left.
  Mute is not remembered. `volumeMemoryError()` reports a file that can't be read or written.

Windows needs none of this: it remembers each app's volume itself.

### Process Name & Icon Path Resolution (`resolveMacOSProcessIdentity`)
CoreAudio process objects expose only a `pid_t` and optional `kAudioProcessPropertyBundleID`.
`MacOSAudioSession` resolves a user-friendly display name and `.app` icon path via
`vmx::resolveMacOSProcessIdentity()` (`src/MacOSProcessPolicy.h`):
1. **WebKit XPC host attribution**: Safari, Safari Web Apps, Mail, and third-party `WKWebView`
   apps emit audio from a shared `WebKit.framework` XPC helper (`com.apple.WebKit.GPU` /
   `com.apple.WebKit.WebContent`). For processes matching `isMacOSWebKitHelperProcess()`,
   `macos::getResponsibleProcess()` queries macOS's
   `responsibility_get_pid_responsible_for_pid` symbol to resolve the owning host `.app` bundle
   (e.g. `Safari`, its `.app` path, and its host PID via `getProcessId()` so AppKit UIs get the
   host app's icon instead of the generic XPC icon), and keys `SessionStateCache` by that host app
   so multiple WebKit apps do not collide under `com.apple.WebKit.GPU`.
2. Call `proc_pidpath(pid, ...)` (`<libproc.h>`). If the executable path contains `".app/"`,
   extract the `.app` bundle directory as `iconPath` (e.g., `/Applications/Google Chrome.app`) and
   the bundle base name as `name` (e.g., `"Google Chrome"`).
3. Otherwise, use the executable's filename basename after the last `'/'`.
4. If `proc_pidpath()` fails (e.g., short-lived or restricted process) and `bundleId` is non-empty,
   use the suffix after the last `'.'` of the reverse-DNS bundle ID (e.g., `com.apple.Music` &rarr;
   `"Music"`).
5. Final fallback: `"PID <pid>"` (or the stringified `AudioObjectID`).

`systemsoundserverd` (recognized by `vmx::isMacOSSystemSoundsProcess()` in `src/SystemSounds.h`,
from its executable name or bundle ID) skips the chain: it is named `"System Sounds"`, as on
Windows, its `isSystemSounds()` is true, and its icon path is the System Settings Sound pane
(`/System/Library/ExtensionKit/Extensions/Sound.appex`), since the daemon has no icon of its own.

---

## 5. CoreAudio Process Tap Interception & TCC Permission Machine (`MacOSProcessTap`)

Per-application volume, mute, and peak metering on macOS 14.2+ are implemented in Objective-C++
(`src/MacOSProcessTap.mm`, compiled with `-fobjc-arc`) using `AudioHardwareCreateProcessTap` and
`AudioHardwareCreateAggregateDevice`.

### The macOS TCC Paradox & Safe Two-Mode Promotion
macOS gates `AudioHardwareCreateProcessTap` behind **System Audio Recording** TCC permission:
- There is **no non-intrusive synchronous CoreAudio API** to test whether System Audio Recording
  has been granted without creating a tap.
- When TCC permission is **not** granted, `AudioHardwareCreateProcessTap` can still succeed and
  start the IOProc, **delivering all-zero buffers**.
- If a tap were started in `CATapMutedWhenTapped` mode while TCC is ungranted, CoreAudio would mute
  the target app's direct hardware output while feeding zeros to our IOProc—**completely silencing
  every audio app on the user's Mac!**

`MacOSProcessTap` solves this with a **passive-probe &rarr; active-interception** state machine and
a process-wide authorization atomic (`g_bProcessAudioCaptureAuthorized`, since macOS grants TCC per
host process rather than per tapped application):

@dot "MacOSProcessTap TCC authorization and mute-behavior state machine"
digraph MacOSTccStateMachine {
    rankdir=TB;
    bgcolor="white";
    pad=0.25;
    ranksep=0.5;
    nodesep=0.45;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    start [label="MacOSProcessTap::create()\nCheck bMonitorOnly &\ng_bProcessAudioCaptureAuthorized", shape=diamond, fillcolor="#f8fafc", color="#334155", fontcolor="#0f172a"];

    unsupported [label="ControlCapability::Unsupported\n(macOS < 14.2 or tap/aggregate\ncreation failed -> read-only session)", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

    monitor [label="Monitor-Only Mode (Permanent)\nbMonitorOnly = true | CATapUnmuted\nIOProc: zero output + measurePeak(in)\n(Peak-only tap for transient processes;\nnever promotes or intercepts audio)", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

    passive [label="Passive Probe Mode\nCATapUnmuted | m_bPassthroughActive = false\nControlCapability::PendingAuthorization\nIOProc: zero output + measurePeak(in)\n(App plays normally; never silenced!)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];

    promote [label="Promotion on Recovery GCD Queue\n1. Try in-place kAudioTapPropertyDescription\n   setTapMuteBehaviorLocked(true) (no gap!)\n2. Fallback: stopLocked() + startLocked(true)", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];

    active [label="Active Interception Mode (Permanent)\nCATapMutedWhenTapped | m_bPassthroughActive = true\nControlCapability::Full\nIOProc: dsp::applyRampedGain(in -> out)\nStays active across 0%..100% and pauses", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

    start -> monitor [label="bMonitorOnly = true"];
    start -> active [label="already authorized\n(start directly muted-when-tapped)"];
    start -> passive [label="not yet observed\n(or active start failed)"];
    start -> unsupported [label="startLocked(false)\nfailed"];

    passive -> promote [label="IOProc sees rawPeak > 0.0f:\nset g_bProcessAudioCaptureAuthorized\n+ dispatch_source_merge_data()"];
    promote -> active [label="promotion succeeded\n+ invoke onAuthorized()"];
    promote -> passive [label="both in-place & restart\nfailed (fallback passive)"];
    promote -> unsupported [label="passive restore\nalso failed"];
}
@enddot

Key engineering details of this state machine:
1. **In-place promotion without dropouts**: When promotion triggers in `updateInterceptionMode()`,
   `setTapMuteBehaviorLocked(true)` first attempts to mutate `kAudioTapPropertyDescription`
   in-place on the live `m_tapId` (changing `updatedDesc.muteBehavior` to `CATapMutedWhenTapped`),
   keeping the aggregate device and IOProc running continuously without an unmuted gap. Only if
   CoreAudio rejects the in-place update does it fall back to `stopLocked()` + `startLocked(true)`.
2. **Staying in `CATapMutedWhenTapped` at 100% volume**: Once authorized, `MacOSProcessTap` stays
   permanently in `CATapMutedWhenTapped` across the entire `0.0..1.0` volume range—including `100%`.
   Toggling between `CATapUnmuted` (at 100%) and `CATapMutedWhenTapped` (at 99%) would hand the audio
   path back and forth between the app and our aggregate device, producing audible clicks and
   dropouts. Keeping the tap active lets `dsp::applyRampedGain()` transition `99% <-> 100%` smoothly.
3. **Silent-active TCC diagnostic hint**: In `MacOSAudioSession::peakSample()`, if a session reports
   `State::Active` (`kAudioProcessPropertyIsRunningOutput == 1`) while still un-authorized for
   `kSilentActivePollThreshold = 8` consecutive peak polls, VMX emits a one-shot `LogLevel::Info`
   hint directing the user to *System Settings &rarr; Privacy & Security &rarr; System Audio
   Recording*.

---

## 6. Real-Time Audio Dataflow, Aggregate Device & Lock-Free DSP

@dot "Real-time CoreAudio aggregate device routing and lock-free DSP pipeline inside MacOSProcessTap"
digraph MacOSAudioPipeline {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.5;
    nodesep=0.4;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    app [label="Target Application\n(AudioObjectID)\nStereo Mixdown Tap", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

    subgraph cluster_agg {
        label="Private CoreAudio Aggregate Device (com.vmx.tap-aggregate.<UUID>)";
        style="rounded,filled";
        fillcolor="#fffaf5";
        color="#b84a14";
        fontcolor="#431407";
        fontsize=11;

        subtap [label="Sub-Tap Input\nkAudioSubTapDriftCompensation = YES\nkAudioAggregateDeviceTapAutoStart = YES", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];
        hw_in  [label="Target Device HW Inputs\n(0 buffers for speakers;\nN buffers for combo USB DAC)", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];

        subgraph cluster_rt {
            label="Real-Time AudioDeviceIOProc (noexcept, zero alloc, zero locks, zero ARC calls)";
            style="rounded,filled";
            fillcolor="#fef2f2";
            color="#b91c1c";
            fontcolor="#7f1d1d";
            fontsize=10;

            offset [label="Buffer Alignment\nSkip m_tapInputBufferOffset\nmakeInputView() / makeOutputView()\n(Planar or Interleaved float32)", fillcolor="#fee2e2", color="#b91c1c", fontcolor="#7f1d1d"];
            dsp    [label="vmx::dsp::applyRampedGain()\n1/128 linear ramp (~2.7ms @ 48kHz)\nMono -> Stereo upmix\nSnap gain on passthrough entry", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];
            peak   [label="updateAtomicMax()\nCAS loop into\nm_peakAccumulator", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

            offset -> dsp -> peak;
        }

        subdev [label="Main Sub-Device Output\n(ClockDevice = targetDeviceUid)", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];

        subtap -> offset [label="tap buffers"];
        hw_in -> offset [label="skipped via\nm_tapInputBufferOffset", style=dotted];
        dsp -> subdev [label="attenuated\nfloat32 PCM"];
    }

    speakers [label="Physical Output Device\n(Speakers / Headphones / DAC)", style="filled,dashed", fillcolor="#f3f4f6", color="#4b5563", fontcolor="#1f2937"];
    poller   [label="PeriodicWorkThread\nconsumePeak()\natomic exchange(0.0f)", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

    app -> subtap [label="CATapMutedWhenTapped\n(direct path muted)"];
    subdev -> speakers;
    peak -> poller [style=dashed, label="lock-free\nread+reset"];
}
@enddot

### Crucial Low-Level Audio-Thread Design Decisions
1. **Combo USB interface buffer offset (`m_tapInputBufferOffset`)**: When the target hardware output
   device is a combined input+output audio interface (e.g., a USB DAC/ADC or headset with mic), the
   private aggregate device's `inInputData` `AudioBufferList` contains the hardware device's own
   input buffers **before** the process tap's input buffers. Before creating the aggregate device,
   `startLocked()` queries `getInputBufferCount(m_targetDeviceId)` and stores it as
   `m_tapInputBufferOffset`, which `makeInputView()` skips on every audio callback so we never tap
   the microphone instead of the application!
2. **Real-time ARC safety (`__unsafe_unretained dispatch_source_t`)**: `MacOSProcessTap.mm` is
   compiled with `-fobjc-arc`. Under ARC, reading a normal `dispatch_source_t` property on a
   real-time audio thread can emit `objc_retain`/`objc_release` calls (which acquire runtime locks).
   `RecoveryState` stores a non-retaining alias (`__unsafe_unretained dispatch_source_t
   authWakeupSourceRt`) whose lifetime is strictly bounded by `m_recovery->authWakeupSource` and the
   destructor's `AudioDeviceStop` + `dispatch_sync` barrier. When non-zero audio is first seen on
   the audio thread, `markAudioObserved()` calls `dispatch_source_merge_data(authWakeupSourceRt, 1)`
   —an atomic, lock-free, allocation-free signal that wakes `m_recovery->queue`.
3. **Clock master & drift compensation**: The aggregate descriptor pins
   `kAudioAggregateDeviceMainSubDeviceKey` and `kAudioAggregateDeviceClockDeviceKey` to the target
   hardware device UID, and enables `kAudioSubTapDriftCompensationKey = @YES` on the sub-tap so the
   tap clock tracks hardware drift cleanly.
4. **Format validation**: Both `kAudioTapPropertyFormat` and the aggregate output's
   `kAudioDevicePropertyStreamFormat` are validated with `isFloat32LinearPcm()` before starting the
   IOProc, aborting cleanly if an exotic non-float32 stream is encountered.
5. **Click-free gain ramping & passthrough snap**: `dsp::applyRampedGain()` advances `m_currentGain`
   by `1/128` per frame (`~2.7 ms` for a full `0 -> 1` sweep at 48 kHz), snapping cleanly to
   `targetGain` when within one step. On the very first block after `m_bPassthroughActive` flips
   from `false` to `true`, `m_bWasPassthroughActive` snaps `m_currentGain = targetGain` so enabling
   passthrough never ramps from a stale pre-authorization value.
6. **Zero-before-return**: `processAudio()` unconditionally zeroes `outOutputData` at entry so any
   early return (passive mode, empty input, mismatched format) can never emit uninitialized buffer
   noise to speakers.

---

## 7. Configuration-Change Recovery & Two-Stage Destructor Drain

Hardware sample rate switches (e.g., plugging in Bluetooth headphones in HFP mode or switching DAC
sample rates from 44.1 kHz to 96 kHz) invalidate an active aggregate device. `MacOSProcessTap`
handles this transparently:

- **Target listeners** (`m_targetDeviceId`): `NominalSampleRate`, Input `StreamConfiguration`,
  Output `StreamConfiguration`, and `DeviceIsAlive`.
- **Aggregate listeners** (`m_aggregateDeviceId`): `DeviceIsAlive` and `NominalSampleRate`.
- **Serialized rebuild**: Any change dispatches `handleDeviceConfigurationChange()` on
  `m_recovery->queue` under `m_lifecycleMutex`. If the target device is no longer alive, the tap
  stops cleanly; otherwise it calls `stopLocked()` and restarts in the appropriate authorized or
  passive mode.
- **Two-stage drain in `~MacOSProcessTap()`**:
  1. Set `m_bDestroyed = true`, unregister target listeners, and `dispatch_source_cancel(authWakeupSource)`.
  2. **First `dispatch_sync(m_recovery->queue, ^{})`**: guarantees no in-flight configuration
     recovery or authorization callback is running before acquiring `m_lifecycleMutex`.
  3. Acquire `m_lifecycleMutex` and call `stopLocked()` (which unregisters aggregate listeners,
     stops and destroys the IOProc, destroys the aggregate device, and destroys the process tap).
  4. **Second `dispatch_sync(m_recovery->queue, ^{})`**: drains any aggregate listener block that
     CoreAudio may have enqueued onto `m_recovery->queue` right before `unregisterAggregateListenersLocked()`
     completed, guaranteeing `this` is completely unreferenced before `m_recovery` is freed.

---

## Related Pages

- @ref internal_architecture — Shared core infrastructure, lock hierarchy, and FIFO observer engine
- @ref windows_architecture — Windows WASAPI / COM backend architecture
- @ref testing_and_ci — Unit test boundaries (`AudioDspTest`, `ProcessDeviceTrackerTest`,
  `MacOSProcessPolicyTest`, `SystemSoundsTest`, `SessionStateCacheTest`, `VolumeMemoryTest`,
  `LogTest`) backing the macOS implementation
