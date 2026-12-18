# Configure and build

The hosted-CI configuration is the headless preset for the host platform: tests ON; editor, legacy and examples OFF. Select it by host OS (`be-headless-linux`, `be-headless-macos` or `be-headless-windows`):

```sh
cmake --preset be-headless-<os> -DCMAKE_PREFIX_PATH=<qt-prefix>
cmake --build --preset be-headless-<os>
ctest --preset be-headless-<os> --output-on-failure
```

Requirements: CMake 3.21+, Ninja, a C++17 compiler, and Qt 6.5+ Core (hosted CI pins Qt 6.12.0). The full suite also needs a real compiler driver and `clangd` on `PATH`: the script and runtime tests print a skip and exit 0 when no toolchain is detected, and the language/LSP tests fail without clangd. Hosted CI fails the lane if any skip marker appears; see [validation](validation.md).

The equivalent explicit configure is:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<qt-prefix>
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Platform toolchains:

- **Windows:** configure and build from an MSVC x64 developer environment (`VsDevCmd.bat -arch=x64 -host_arch=x64`) with the Qt MSVC kit as `<qt-prefix>`. Hosted CI additionally supplies hash-pinned LLVM `clang-cl`/`clangd` tools (LLVM 22.1.7, verified by SHA-256) through [`.github/scripts/bootstrap_llvm.py`](../../.github/scripts/bootstrap_llvm.py); the script-build tests detect `clang-cl.exe` first and need the MSVC/Windows SDK dirs that detection finds. If LLVM tools on `PATH` shadow `cl`, pass `-DCMAKE_CXX_COMPILER=cl`. Process containment there uses Job Objects; see [Platform notes](../architecture.md#platform-notes).
- **macOS:** the Xcode clang/clangd toolchain.
- **Linux:** `clang`/`clangd` on `PATH` (hosted CI pins LLVM 22 from apt.llvm.org, matching the Windows LLVM pin).

The editor configuration (`-DBUILDER_ENGINE_BUILD_EDITOR=ON`) is not part of hosted CI: it needs an installed PlaygroundUI SDK that does not exist standalone. Build it manually as described in the [README](../../README.md), with the SDK on the prefix path and the same Qt version, compiler and build type.

Focused checks: list the suite with `ctest --test-dir build -N`, and run one suite with `ctest --test-dir build -R <name> --output-on-failure`. The hosted roster is owned by `EXPECTED_TESTS` in [`.github/scripts/check-headless.py`](../../.github/scripts/check-headless.py); adding, removing or renaming a ctest case updates it in the same change.
