# Third-Party Notices

## Core Library (`vmx::core` and `vmx-src.zip`)

`vmx::core` has **zero third-party library dependencies**. It is written in
pure C++20 and links only against standard platform system libraries and
frameworks (CoreAudio, AudioToolbox, CoreFoundation, and Foundation on macOS;
WASAPI and Version on Windows).

On Linux it uses the system's **libpulse** (LGPL-2.1-or-later,
https://www.freedesktop.org/wiki/Software/PulseAudio/). It opens the installed
library at run time with `dlopen()`, and doesn't link to, contain or ship it.
Building needs libpulse's headers, which aren't in this repository either.

The source release archive (`vmx-src.zip`) packages only `vmx`'s own source and
build files (`include/`, `src/`, `cmake/`, `CMakeLists.txt`, and `LICENSE`)
under the [MIT License](LICENSE).

---

## Vendored Documentation Theme

The generated Doxygen sites incorporate the `doxygen-awesome-css` theme
vendored under `docs/theme/`:

- **doxygen-awesome-css** (v2.5.0) — https://github.com/jothepro/doxygen-awesome-css
  - License: MIT License (`docs/theme/LICENSE`)
  - Copyright: `Copyright (c) 2021 - 2023 jothepro` (source headers in
    `docs/theme/doxygen-awesome.css` and
    `docs/theme/doxygen-awesome-darkmode-toggle.js` carry `Copyright (c) 2021 - 2025 jothepro`)
  - Embedded toggle SVG icons in `docs/theme/doxygen-awesome-darkmode-toggle.js`
    are from Google Material Icons under the Apache License 2.0.

```text
MIT License

Copyright (c) 2021 - 2023 jothepro

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## Optional Example and Test Dependencies (`FetchContent`)

When `VMX_BUILD_EXAMPLES=ON` or `VMX_BUILD_TESTS=ON`, CMake fetches the
following optional permissive dependencies at configure time. None of these are
compiled into `vmx::core` or included in `vmx-src.zip`.

### Example Application (`examples/ftxui-observer`, `VMX_BUILD_EXAMPLES=ON`)

- **FTXUI** (`v5.0.0`) — https://github.com/ArthurSonzogni/ftxui
  - License: MIT License
  - Copyright: `Copyright (c) 2019 Arthur Sonzogni.`
- **CLI11** (`v2.7.2`) — https://github.com/CLIUtils/CLI11
  - License: BSD 3-Clause License
  - Copyright: `Copyright (c) 2017-2026 University of Cincinnati, developed by Henry Schreiner under NSF AWARD 1414736. All rights reserved.`
- **{fmt}** (`12.2.1`) — https://github.com/fmtlib/fmt
  - License: MIT License
  - Copyright: `Copyright (c) 2012 - present, Victor Zverovich and {fmt} contributors`

### Unit Test Suite (`tests/`, `VMX_BUILD_TESTS=ON`)

- **GoogleTest** (`v1.18.0`) — https://github.com/google/googletest.git
  - License: BSD 3-Clause License
  - Copyright: `Copyright 2008, Google Inc. All rights reserved.`
