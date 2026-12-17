# BuilderEngine

Native authoring engine (BuilderEngine) and Qt Quick editor (BuilderEditor) for
Playground processing scripts. Design and decisions: Minu-Park/Playground#1053.

Status: Stage 1 (authoring). Engine P1–P2 done; BuilderEditor in progress
(P4). Not yet consumed by Playground.

## Layout

- `src/contracts/`: Qt-free contracts for text, edits, results, diagnostics and builds.
- `src/engine/`: Qt-free document (editing dialect, completion assistance, tokenizer) and script cores, and the private platform layer, which uses Qt Core.
- `src/editor/`: BuilderEditor, the Qt Quick editor (optional; see below).
- `legacy/CodeEditor/`: the imported legacy widget, kept for reference and regression comparison. It is not installed.
- `tools/`: standalone generators, not part of the default build (`script-golden` for the Playground goldens, `unicode-case` for the case-mapping tables).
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

The default build is HEADLESS: no Qt Gui/Quick and no PlaygroundUI SDK. To
build BuilderEditor and its tests, add the editor option and put an installed
PlaygroundUI SDK (Playground `DesignSystem`, component `PluginSDK`) on the
prefix path:

```sh
cmake -S . -B build-editor -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILDER_ENGINE_BUILD_EDITOR=ON "-DCMAKE_PREFIX_PATH=<qt-prefix>;<playgroundui-prefix>"
```

The SDK must be built with the same Qt version, compiler and build type.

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
