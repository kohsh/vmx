# Agent Plan Archive

Plans that have been **carried out**. They're kept for their history and design
rationale only, and aren't kept up to date: file names, APIs and paths in them may be
stale. For how things work now, see the guides in [`docs/`](..) and the source.

| Plan | Scope |
| :-- | :-- |
| [`2026-12-24_fuzzing_plan.md`](2026-12-24_fuzzing_plan.md) | Fuzzers for what the operating system hands over, the volume file and the audio callback, with corpus replay and weekly runs in CI |
| [`2026-12-24_licensing_compliance_plan.md`](2026-12-24_licensing_compliance_plan.md) | Third-party notices and licence texts, checked for what is fetched and vendored (VL-01 to VL-03) |
| [`2026-12-25_linux_backend_plan.md`](2026-12-25_linux_backend_plan.md) | The PulseAudio and PipeWire backend, with libpulse opened at run time (VMX 0.6.0) |
| [`2027-01-01_coverage_plan.md`](2027-01-01_coverage_plan.md) | Raising host-test coverage: seams under CoreAudio and WASAPI, tests through them, branch tests and a weekly trend (lines 57 % to 94 %, branches 85 %) |

When a plan in [`../future_work/`](../future_work/) is finished, move it here and add a row.
