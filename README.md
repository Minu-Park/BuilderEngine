# BuilderEngine

Native authoring engine (BuilderEngine) and Qt Quick editor (BuilderEditor) for
Playground processing scripts. Design and decisions: Minu-Park/Playground#1053.

Status: P1 foundation. Not yet consumed by Playground.

## Layout

- `src/contracts/`: Qt-free contracts for text, edits, results, diagnostics and builds.
- `src/engine/`: Qt-free document core and the private platform layer, which uses Qt Core.
- `legacy/CodeEditor/`: the imported legacy widget, kept for reference and regression comparison. It is not installed.
- `tests/`: engine tests, dependency-policy tests and the installed-consumer test.
- `docs/`: [architecture](docs/architecture.md) and [provenance](docs/provenance.md).

## Build

Requires CMake 3.21+, a C++17 compiler and Qt 6.5+ (Core; Widgets and Test for
the legacy target). `lsp_tests` also needs `clangd`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<qt-prefix>
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

On Windows, run the commands from an MSVC x64 developer prompt
(`vcvars64.bat`) so `cl`, `INCLUDE` and `LIB` are set; use the Qt MSVC kit
as `<qt-prefix>`. If LLVM tools share `PATH` and shadow `cl`, pass
`-DCMAKE_CXX_COMPILER=cl` to the configure command. `clangd` and `clang++`
must be findable at test time (the test harness prepends the LLVM `bin`
directory it finds, e.g. `C:/Program Files/LLVM/bin`). Process containment
there uses Job Objects; see
[Platform notes](docs/architecture.md#platform-notes).

## Consume

```cmake
find_package(BuilderEngine 0.1 CONFIG REQUIRED)
target_link_libraries(app PRIVATE BuilderEngine::Engine)
```
