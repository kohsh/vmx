# Security

## Reporting a vulnerability

Please don't open a public issue. Use
[Report a vulnerability](https://github.com/kohsh/vmx/security/advisories/new)
on this repository's Security tab: only the maintainer sees it.

Say which version and operating system it affects, what an attacker could do,
and how to reproduce it.

This is a small project without a fixed response time. You will be credited in
the advisory unless you'd rather not be.

## Supported versions

Fixes go into the latest release. Older ones aren't patched.

## What matters most here

vmx opens no network connections. What it can't control is data from other
programs and the system: process paths, bundle IDs, device and session names,
and the version resources inside other people's executables. It also reads one
file of its own, the remembered app volumes. A way to misuse any of these is
worth a report.

Each release has an SBOM (`vmx-src.spdx.json`), checksums and signed build
provenance: `gh attestation verify vmx-src.zip -R kohsh/vmx`.
