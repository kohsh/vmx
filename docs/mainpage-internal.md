# vmx — Internal Implementation Documentation

<div class="vmx-scope-banner vmx-scope-banner-internal">
  <strong>Scope: Internal Implementation (<code>src/</code> + <code>include/vmx/</code>)</strong><br/>
  You are viewing contributor-facing internal implementation documentation for <code>vmx</code>.
  Headers under <code>src/</code> are private, are not installed, and may change without notice.
  <br/>
  Looking for the consumer library API? Return to
  <a href="../index.html">&larr; Public Library API Documentation</a>
</div>

This documentation covers the complete internal design of `vmx`: the cross-platform runtime
infrastructure, real-time audio DSP primitives, macOS CoreAudio / Process Tap backend, and Windows
WASAPI / COM backend, alongside the public interfaces they implement.

<div class="vmx-nav-cards">
  <div class="vmx-nav-card">
    <h3><a href="internal_architecture.html">Internal Architecture</a></h3>
    <p>Threading model, lock discipline, macOS process-tap lifecycle, and Windows COM callback safety.</p>
  </div>
  <div class="vmx-nav-card">
    <h3><a href="group__internal__impl.html">Internal Modules</a></h3>
    <p>Browse Core Infrastructure, macOS Backend, and Windows Backend classes and helpers.</p>
  </div>
  <div class="vmx-nav-card">
    <h3><a href="testing_and_ci.html">Testing &amp; CI Strategy</a></h3>
    <p>Unit test architecture, sanitizer verification, consumer smoke tests, and GitHub Actions.</p>
  </div>
  <div class="vmx-nav-card">
    <h3><a href="../index.html">&larr; Public API View</a></h3>
    <p>Clean consumer-only view restricted to installed <code>&lt;vmx/*.h&gt;</code> headers.</p>
  </div>
</div>

---

## Module Map

| Module | Scope | Directory | Key Components |
| :--- | :--- | :--- | :--- |
| @ref public_api | **Public** (installed) | `include/vmx/` | `VolumeMixer`, `AudioDevice`, `AudioSession`, `Log` |
| @ref internal_core | **Internal** | `src/` | `NotificationDispatcher`, `detail` (`ObserverUtils`), `PeriodicWorkThread`, `dsp` (`AudioDsp`), `ProcessDeviceTracker`, `SessionStateCache` |
| @ref internal_macos | **Internal** | `src/MacOS*` | `MacOSVolumeMixer`, `MacOSAudioDevice`, `MacOSAudioSession`, `MacOSProcessTap`, `macos` (`MacOSCoreAudioUtils`) |
| @ref internal_windows | **Internal** | `src/Windows*` | `WindowsVolumeMixer`, `WindowsAudioDevice`, `WindowsAudioSession`, COM callback adapters, `WindowsUtils` (`SmartComPtr`, `QueuedWorkThread`, `CoInitializer`) |

---

## Related Pages

- @ref internal_architecture — Deep dive into threading, DSP, macOS process taps, and Windows COM
- @ref testing_and_ci — Test suites, sanitizers, packaging verification, and CI/CD pipelines
- [Public Library API Documentation](../index.html) — Consumer-facing API reference
