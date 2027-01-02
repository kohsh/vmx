# Real Virtual Audio Devices in the macOS Coverage Job: VMX

**Status:** to do, optional (written 2027-01-01). Moved out of the finished
[coverage plan](../agent_archive/2027-01-01_coverage_plan.md) (its V5): the seams and the tests
through them are done, and this only adds confidence.

## The Work

*Suggested: Antigravity. Optional.*

Files: `.github/workflows/coverage.yml` (the `gcov` job's macOS steps only);
a new, opt-in test label.

1. Find a virtual audio driver that installs without a prompt on a hosted
   macOS runner and has a licence that allows CI use. Try it on a branch.
2. If it works, add a `real-device` CTest label for tests that run against
   the system's devices (written as part of this stream, in
   `tests/MacOSRealDeviceTest.cpp`), and run that label only in the weekly
   job.
3. If nothing installs cleanly, write down what was tried in this plan and
   close the stream. V1 and V3 are the plan; this only adds confidence.

Windows hosted runners have no audio endpoints and the virtual drivers need
signing; not worth a stream unless V5 shows an easy path.
