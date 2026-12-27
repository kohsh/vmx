# Licensing Compliance Plan: VMX

**Status:** implemented (2026-12-25). All items (VL-01 through VL-03) are complete.

VMX is MIT-licensed ([`LICENSE`](../../LICENSE)). A compliance audit across
VMX, [Embr](https://github.com/kohsh/embr), and
[VMX Deck](https://github.com/kohsh/vmx-deck) confirmed **zero copyleft
(GPL/LGPL/AGPL/MPL) compatibility issues**:

- `vmx::core` has **zero** third-party library dependencies (pure C++20 plus
  platform system audio APIs: CoreAudio/AudioToolbox/Foundation on macOS and
  WASAPI/Version on Windows).
- Optional example dependencies fetched via `FetchContent` (`FTXUI` MIT,
  `CLI11` BSD 3-Clause, `{fmt}` MIT) and the test dependency (`GoogleTest`
  BSD 3-Clause) are permissive and not shipped in `vmx-src.zip` (which contains
  only `include/`, `src/`, `cmake/`, `CMakeLists.txt`, and `LICENSE`).

Only minor documentation-theme and notice-hygiene items remain in this repo.
Sibling plans cover
[Embr](https://github.com/kohsh/embr/blob/main/docs/agent_archive/2026-12-24_licensing_compliance_plan.md)
and
[VMX Deck](https://github.com/kohsh/vmx-deck/blob/main/docs/agent_archive/2026-12-24_licensing_compliance_plan.md).

## Work items

Priority: **P1** is a missing required notice in distributed artifacts, **P2**
is a repository/docs-site attribution gap, **P3** is regression prevention.

| ID | Pri | Scope | Finding | Action | Status |
| :-- | :-- | :-- | :-- | :-- | :-- |
| VL-01 | P2 | Repo root (`THIRD_PARTY_NOTICES.md`) | VMX has no `THIRD_PARTY_NOTICES.md` documenting its vendored docs theme (`docs/theme/`, `doxygen-awesome-css`, MIT) or its optional `FetchContent` example/test dependencies. | Add `THIRD_PARTY_NOTICES.md` at the repo root listing `doxygen-awesome-css` (MIT, vendored in `docs/theme/`) and the optional example/test dependencies (`FTXUI`, `CLI11`, `{fmt}`, `GoogleTest`), explicitly noting that `vmx::core` has zero third-party library dependencies. | **Done** |
| VL-02 | P2 | Doxygen site (`docs/Doxyfile.common`) | `docs/theme/doxygen-awesome.css` and `docs/theme/doxygen-awesome-darkmode-toggle.js` are published with the Doxygen HTML site, carrying `SPDX-License-Identifier: MIT` and copyright headers, but `docs/theme/LICENSE` (the full MIT permission notice) is not copied into the generated site. | Add `docs/theme/LICENSE` to `HTML_EXTRA_FILES` in `docs/Doxyfile.common` (under a distinct filename if needed, e.g. `doxygen-awesome-LICENSE` or via `docs/theme/`) so every published docs build ships the full MIT text. | **Done** |
| VL-03 | P3 | Release & docs CI (`.github/workflows/release.yml`, CI workflow) | No automated check prevents unattributed third-party files from entering `vmx-src.zip` or drops of `docs/theme/LICENSE`. | Add a lightweight CI verification step asserting `LICENSE`, `THIRD_PARTY_NOTICES.md`, and `docs/theme/LICENSE` exist, that the generated Doxygen output contains the `doxygen-awesome-css` MIT license text, and that `vmx-src.zip` includes only VMX's own source paths and `LICENSE`. | **Done** |

## Implementation notes

- **Keep `vmx-src.zip` minimal.** `vmx-src.zip` only packages the core library
  (`include/`, `src/`, `cmake/`, `CMakeLists.txt`, `LICENSE`), which has no
  third-party code; no change to the source archive layout is required.
- **Preserve upstream notice in `docs/theme/`.** Keep `docs/theme/LICENSE`
  verbatim alongside any future updates to `doxygen-awesome-css`.

## Verification

- `THIRD_PARTY_NOTICES.md` exists at the repo root and accurately lists
  `doxygen-awesome-css` and all `FetchContent` example/test dependencies.
- Generating both public and internal Doxygen HTML outputs places the
  `doxygen-awesome-css` MIT license text in the output directory.
- `vmx-src.zip` continues to contain zero third-party source files and passes
  the new CI check.
