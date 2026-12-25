# Contributing

Bug reports and pull requests are welcome. For anything large, please open an
issue first, so the work isn't wasted.

## Working on a change

1. [Testing & CI](docs/testing-and-ci.md) explains the presets and the tests.
2. Platform code stays thin, and logic goes where it can be tested without
   audio hardware (the "Humble Object" rule on that page).
3. Add a test. A bug fix needs one that fails without it.
4. Before you push:

   ```sh
   cmake --preset dev
   cmake --build --preset dev --parallel
   ctest --preset dev
   ```

   For threading or memory changes, run the `asan` and `tsan` presets as well.
5. One logical change per commit, with a
   [conventional](https://www.conventionalcommits.org/) subject such as
   `fix(macos): ...`.

## Third-party code

The library itself has no dependencies, and should stay that way. Tests and
examples may fetch a project with CMake, pinned to a commit. Add it to
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and to `DEVELOPMENT` in
`.github/scripts/make_sbom.py`. Its licence has to be a permissive one.

By contributing you agree that your work is under the [MIT licence](LICENSE).
