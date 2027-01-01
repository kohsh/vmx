# VMX — Internal Implementation Documentation

@htmlonly
<div class="vmx-scope-banner vmx-scope-banner-internal">
  <strong>Scope: Internal Implementation (<code>src/</code> + <code>include/vmx/</code>)</strong><br/>
  You are viewing contributor-facing internal implementation documentation for VMX.
  Headers under <code>src/</code> are private, are not installed, and may change without notice.<br/>
  Looking for the consumer library API? Return to
  <a href="../index.html">&larr; Public Library API Documentation</a>
</div>
@endhtmlonly

This documentation details the complete internal engineering of VMX: how the cross-platform core
infrastructure guarantees deterministic FIFO notifications and lock-free audio DSP, how the
**macOS (CoreAudio / Process Taps)**, **Windows (WASAPI / COM)** and **Linux (libpulse)** backends mold divergent OS APIs
onto the uniform VMX interface, and how the test suite delineates and verifies those components.

@htmlonly
<div class="vmx-nav-cards">
  <a class="vmx-nav-card" href="internal_architecture.html">
    <span class="vmx-nav-card-title">Core Architecture</span>
    <span class="vmx-nav-card-desc">System composition, platform gap matrix, lock hierarchy, FIFO dispatch, peak routing, and observer engine.</span>
  </a>
  <a class="vmx-nav-card" href="macos_architecture.html">
    <span class="vmx-nav-card-title">macOS Backend (CoreAudio)</span>
    <span class="vmx-nav-card-desc">HAL RunLoop detach, ProcessDeviceTracker, transient peak taps, WebKit attribution, VolumeMemory, TCC state machine, and RT DSP.</span>
  </a>
  <a class="vmx-nav-card" href="windows_architecture.html">
    <span class="vmx-nav-card-title">Windows Backend (WASAPI)</span>
    <span class="vmx-nav-card-desc">Active-render filtering, COM apartment/exception firewalls, and two-phase dormant session teardown.</span>
  </a>
  <a class="vmx-nav-card" href="linux_architecture.html">
    <span class="vmx-nav-card-title">Linux Backend (libpulse)</span>
    <span class="vmx-nav-card-desc">PipeWire and PulseAudio through one library opened at run time, one session per app, and peak meters.</span>
  </a>
  <a class="vmx-nav-card" href="testing_and_ci.html">
    <span class="vmx-nav-card-title">Testing Boundaries &amp; CI</span>
    <span class="vmx-nav-card-desc">Humble Object test boundary map, Fake/Mock harness seam, ASan/TSan suites, and GitHub Actions.</span>
  </a>
  <a class="vmx-nav-card" href="group__internal__impl.html">
    <span class="vmx-nav-card-title">Internal Modules</span>
    <span class="vmx-nav-card-desc">Browse Core Infrastructure, macOS Backend, Windows Backend, and Linux Backend classes and helpers.</span>
  </a>
  <a class="vmx-nav-card" href="../index.html">
    <span class="vmx-nav-card-title">&larr; Public API View</span>
    <span class="vmx-nav-card-desc">Clean consumer-only view restricted to installed <code>&lt;vmx/*.h&gt;</code> headers.</span>
  </a>
</div>
@endhtmlonly

---

## Architecture at a Glance

@dot "High-level map connecting the public interface, cross-platform core, OS backends, and test boundaries"
digraph InternalOverview {
    rankdir=LR;
    bgcolor="white";
    pad=0.25;
    ranksep=0.55;
    nodesep=0.45;
    fontname="Helvetica,Arial,sans-serif";
    node [shape=box, style="rounded,filled", fontname="Helvetica,Arial,sans-serif", fontsize=10, penwidth=1.3];
    edge [fontname="Helvetica,Arial,sans-serif", fontsize=9, color="#4b5563"];

    pub [label="Public Interface\ninclude/vmx/\nVolumeMixer / AudioDevice\nAudioSession / PeakRate\nVolumeMixerOptions / Log", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

    mock [label="Mock & Fake Mixers\ninclude/vmx/mock/ + src/mock/\nMockVolumeMixer\nFakeVolumeMixer / Device / Session", fillcolor="#eef6ff", color="#0b5cad", fontcolor="#0f2942"];

    core [label="Shared Core (src/)\nNotificationDispatcher / PeakRouter\nObserverUtils / PeriodicWorkThread\nSerialWorker / AudioDsp / ProcessDeviceTracker\nSessionStateCache / VolumeMemory\nSystemSounds / MacOSProcessPolicy", fillcolor="#f3e8ff", color="#6d28d9", fontcolor="#2e1065"];

    mac [label="macOS Backend\nsrc/MacOS*\nCoreAudio HAL + GCD\nProcess Tap + Peak-Only Taps\nReal-Time IOProc + TCC", fillcolor="#fff7ed", color="#b84a14", fontcolor="#431407"];

    win [label="Windows Backend\nsrc/Windows*\nWASAPI / MMDevice / COM\n5 COM Event Adapters\nQueuedWorkThread Teardown", fillcolor="#ecfdf5", color="#047857", fontcolor="#064e3b"];

    lin [label="Linux Backend\nsrc/Linux* + src/Pulse*\nlibpulse via dlopen()\nPipeWire & PulseAudio", fillcolor="#f0f9ff", color="#0369a1", fontcolor="#0c4a6e"];

    tests [label="Automated Test Boundary\ntests/ (GoogleTest + GMock)\nASan/UBSan + TSan\nConsumer Smoke Package", fillcolor="#fef3c7", color="#b45309", fontcolor="#451a03"];

    pub -> core [label="state, peaks &\nFIFO dispatch"];
    mock -> pub [style=dashed, arrowhead=onormal];
    mac -> pub [style=dashed, arrowhead=onormal];
    win -> pub [style=dashed, arrowhead=onormal];
    lin -> pub [style=dashed, arrowhead=onormal];
    lin -> core [style=dotted, label="uses poller,\nSystemSounds"];
    tests -> lin [style=dotted, label="real servers,\nvirtual devices"];
    mac -> core [style=dotted, label="uses DSP, tracker, cache,\nmemory, policy, poller"];
    win -> core [style=dotted, label="uses poller,\nSystemSounds"];
    tests -> pub [label="Fake* / Mock*\n+ Smoke"];
    tests -> mock [label="Mock* / Fake*\nunit tests"];
    tests -> core [label="direct unit &\nstress tests"];
    tests -> mac [style=dotted, label="tap-unavailable\nseam (__APPLE__)"];
}
@enddot

---

## Module Map

| Module | Scope | Directory | Key Components | Architecture Guide |
| :--- | :--- | :--- | :--- | :--- |
| @ref public_api | **Public** (installed) | `include/vmx/` | `VolumeMixer`, `AudioDevice`, `AudioSession`, `PeakRate`, `VolumeMixerOptions`, `Log` | @ref internal_architecture |
| @ref mock_api | **Public** (installed, `vmx::mock`) | `include/vmx/mock/`, `src/mock/` | `MockVolumeMixer`, `FakeVolumeMixer`, `FakeAudioDevice`, `FakeAudioSession` | @ref testing_and_ci |
| @ref internal_core | **Internal** | `src/` | `NotificationDispatcher`, `detail` (`ObserverUtils`, `PeakRouter`, `PeakSink`), `PeriodicWorkThread`, `SerialWorker`, `dsp` (`AudioDsp`), `ProcessDeviceTracker`, `SessionStateCache`, `VolumeMemory` (`AppVolumeStore`, `AppVolumeKey`), `SystemSounds`, `MacOSProcessPolicy` | @ref internal_architecture |
| @ref internal_macos | **Internal** | `src/MacOS*` | `MacOSVolumeMixer`, `MacOSAudioDevice`, `MacOSAudioSession`, `MacOSProcessTap`, `MacOSCoreAudioApi`, `macos` (`MacOSCoreAudioUtils`) | @ref macos_architecture |
| @ref internal_windows | **Internal** | `src/Windows*` | `WindowsVolumeMixer`, `WindowsAudioDevice`, `WindowsAudioSession`, COM callback adapters, `WindowsUtils` (`SmartComPtr`, `QueuedWorkThread`, `CoInitializer`) | @ref windows_architecture |
| @ref internal_linux | **Internal** | `src/Linux*`, `src/Pulse*` | `LinuxVolumeMixer`, `LinuxAudioDevice`, `LinuxAudioSession`, `pulse` (`LinuxPulseApi`, `LinuxPulseClient`, `PulseObjectTracker`, `PulseStreamPolicy`, `PulseMeterBuffer`) | @ref linux_architecture |

---

## Deep-Dive Guides

- @ref internal_architecture — System composition, OS-abstraction gap matrix, shadow mirrors, lock discipline, peak routing, and FIFO observer dispatch
- @ref macos_architecture — CoreAudio HAL adaptation, volume/mute fallbacks, `ProcessDeviceTracker` (pause retention & System Sounds pinning), transient peak-only taps, WebKit host attribution, `SessionStateCache`, `VolumeMemory`, TCC state machine, and real-time DSP
- @ref windows_architecture — WASAPI endpoint filtering, COM apartment & exception firewalls, two-phase dormant session teardown, and PE display-name fallback
- @ref linux_architecture — libpulse opened at run time, object tracking, one session per app, locks, and peak meters
- @ref testing_and_ci — Humble Object test boundaries, test-double harness diagram, sanitizer verification, and CI/CD pipelines
- [Public Library API Documentation](../index.html) — Consumer-facing API reference
