# Validation and focused regression coverage

## Hosted headless lane

[BE Validation](../../.github/workflows/validation.yml) triggers automatically on `pull_request` (opened, synchronize, reopened, ready_for_review; all base branches, plain event only) but not on pushes to `main`, with `contents: read`, no secrets, and a per-PR concurrency group that cancels superseded runs. Draft PRs are skipped. The merge gate that consumes these runs is owned by [PR validation](../workflow/validation.md#ci-and-merge-evidence).

For a full-scope plan, the workflow calls [BE headless checks](../../.github/workflows/be-headless.yml), a Windows/macOS/Linux matrix on GitHub-hosted runners:

| OS | Runner | Toolchain | Qt arch |
| --- | --- | --- | --- |
| Linux | `ubuntu-24.04` | LLVM 22 `clang`/`clangd`/`lld` from apt.llvm.org (matching the pinned Windows LLVM) | `linux_gcc_64` |
| macOS | `macos-26` (arm64; pinned so the image does not move with `macos-latest`) | Xcode clang/clangd | `clang_64` |
| Windows | `windows-2022` | MSVC environment (`VsDevCmd` x64) plus hash-pinned LLVM 22.1.7 `clang-cl`/`clangd` from [`.github/scripts/bootstrap_llvm.py`](../../.github/scripts/bootstrap_llvm.py) | `win64_msvc2022_64` |

Qt is pinned to 6.12.0 on every OS; the installer action is pinned by commit SHA and driven with a pinned aqtinstall source commit because aqtinstall 3.3.0 cannot read the Qt 6.12 Windows repository layout. The Linux job also runs the Python tooling tests (`tools/git` and `.github/scripts`).

[`.github/scripts/check-headless.py`](../../.github/scripts/check-headless.py) configures the per-OS `be-headless-*` preset, asserts the headless cache settings, builds, and runs the full ctest suite. It then fails the lane unless all of the following hold:

- No harness skip marker (`skip compile …`, `skip buildScript …`, `skip generated …`, `skip <tag>: …`, `skip unicodePathAndDependency: …`) appears in the captured ctest output. Several tests print such a line and exit 0 when no compiler or clangd is found, so a green exit code alone is not evidence of toolchain coverage.
- The JUnit report contains exactly the expected 16-test roster, with no skipped, failed or error case. Adding, removing or renaming a test updates `EXPECTED_TESTS` in the same change.

Test logs (`ctest.log`, `ctest-junit.xml`, `LastTest.log`) are uploaded as a workflow artifact on failure. Recognized Markdown-only changes skip the platform lanes after the offline documentation policy passes; the `BE Validation` verdict job still binds the exact PR, head and base.

## Local validation

Run the same lane locally with a Qt prefix and the real toolchain on `PATH`:

```sh
CMAKE_PREFIX_PATH=<qt-prefix> python3 .github/scripts/check-headless.py
```

A local run without a detectable compiler or clangd produces the same skip markers and fails the same guard; do not report it as a pass. Local evidence is diagnostic only: the merge gate requires the hosted run on the exact head.

## Not covered by hosted CI

- The editor configuration (`BUILDER_ENGINE_BUILD_EDITOR=ON`): it needs the PlaygroundUI SDK (Playground `DesignSystem`, component `PluginSDK`), which does not exist as a standalone artifact. Playground CI and manual runs cover it; hosted BE CI never configures it.
- The legacy CodeEditor target and the script-editor host example (both OFF by default).
- Consumer acceptance beyond the in-tree installed-consumer and parent-project tests, which are part of the 16-test headless roster.

## Focused regression coverage

Run the smallest focused test that exposes the contract (`ctest --test-dir build -R <name> --output-on-failure`), then the full configured suite for shared contracts. Run `git diff --check` before publication. Report platform, toolchain and editor-SDK exclusions separately instead of generalizing a local or single-OS result.
