# Working agreement

This file records how this repository is maintained. It applies to people and to
automated agents working in it.

## Ground rules

* **No `git push` without the owner's explicit authorisation.** Local commits are
  fine; publishing is not. The same applies to tags, `git revert`, history
  rewriting and force pushes: ask first, and show what would be published
  (`git log origin/main..main`, `git diff --stat`).
* **The clean-room rule.** This project is an independent reimplementation. It
  must not link or copy the original application, and it uses no third-party UI
  framework and no GPU API (neither the original's toolkit nor any other). The
  only third-party code allowed is the vendored, public-domain single-header
  libraries in `third_party/` and the zstd decoder subset.
* **Repository content is English.** Commit messages, comments, documentation and
  identifiers. Discussion with the owner happens in French.
* **`~/rea-work/mpc-remote-screen` is read-only analysis material.** It holds the
  original binary, the reverse-engineering notes and the capture tools. It may be
  read and analysed; nothing in it may be modified except artefacts produced by
  that analysis.

## Code conventions

* C++17, two-space indent, `mpc::` for core code and `plat::` for platform code.
* No exceptions for control flow, no RTTI tricks, no hidden allocation in the
  drawing path.
* Platform code lives behind the interfaces in `src/platform/platform.h`; a new
  backend must build for the platforms that already exist.
* Anything user visible that depends on the protocol goes through `src/core`.

## Before committing

```sh
bash tools/build-linux.sh      # configure, build, run the unit tests
ctest --test-dir build/linux --output-on-failure
```

* Keep `build*/` and `dist/` out of the repository: they are generated.
* A behaviour change needs a test, or a note in the commit message explaining
  why it cannot be tested here (for example the macOS backend, which only the
  CI job builds).
* Measurements taken against a real device belong in `docs/PROTOCOL.md` (with the
  wording "observed"), not in code comments.
* Never commit captures, recordings or files that contain personal data
  (host names, addresses, Wi-Fi credentials, screenshots of someone's projects).

## Releasing

1. Update `CHANGELOG.md` and `VERSION`-carrying files.
2. `bash tools/package.sh` — builds, runs the smoke tests and writes `dist/`.
3. Report the contents of `dist/SHA256SUMS`.
4. Push only after the owner agrees (see the first rule).
