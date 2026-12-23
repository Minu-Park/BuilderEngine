# BuilderEngine

Native authoring engine (BuilderEngine) and Qt Quick editor (BuilderEditor) for
Playground processing scripts. Design and decisions: Minu-Park/Playground#1053.

Status: Stage 1 (authoring). Engine P1–P2 done; BuilderEditor in progress
(P4). Not yet consumed by Playground.

## Layout

- `src/contracts/`: Qt-free contracts for text, edits, results, diagnostics and builds.
- `src/engine/`: Qt-free document (editing dialect, completion assistance, tokenizer) and script cores, and the private platform layer, which uses Qt Core.
- `src/editor/`: BuilderEditor, the Qt Quick editor (optional; see below).
- `tools/`: a standalone generator for the case-mapping tables (`unicode-case`), not part of the default build.
- `tests/`: engine tests, dependency-policy tests and the installed-consumer test.
- `docs/`: [architecture](docs/architecture.md), [provenance](docs/provenance.md), and the [documentation index](docs/INDEX.md) routing to `docs/operations/` (build/validation) and `docs/workflow/` (development, review, publication, test design).

## Build

Requires CMake 3.21+, a C++17 compiler and Qt 6.5+ (Core; Widgets and Test for
the legacy target). `lsp_tests` also needs `clangd`. The
`be-headless-<os>` presets in `CMakePresets.json` select the hosted-CI
configuration below (tests ON; editor, legacy and examples OFF); see
[build](docs/operations/build.md).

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

The SDK must be built with the same Qt version, compiler and build type, and
provide `Playground.UI`'s `SplitView.secondCollapsed` property (use a current
Playground DesignSystem `PluginSDK`). A matching package version is not enough.
The standalone editor tests and example check the installed QML with the Qt
kit's `qmllint` at configure time; building only the editor library or the
HEADLESS profile does not perform this check.

On Windows, run the commands from an MSVC x64 developer prompt
(`vcvars64.bat`) so `cl`, `INCLUDE` and `LIB` are set; use the Qt MSVC kit
as `<qt-prefix>`. If LLVM tools share `PATH` and shadow `cl`, pass
`-DCMAKE_CXX_COMPILER=cl` to the configure command. `clangd` and `clang++`
must be findable at test time (the test harness prepends the LLVM `bin`
directory it finds, e.g. `C:/Program Files/LLVM/bin`). Process containment
there uses Job Objects; see
[Platform notes](docs/architecture.md#platform-notes).

## Hosted validation

GitHub Actions runs the headless lane automatically on every non-draft pull
request (not on pushes to `main`): Windows and Linux runners (macOS stays
local/manual), pinned Qt 6.12.0 Core, the real clang/clangd toolchain, and a
guard that fails the lane if any test reports a toolchain skip. The editor
configuration is not part of hosted CI because it needs the PlaygroundUI SDK,
which does not exist standalone; Playground CI and manual runs cover it. See
[validation](docs/operations/validation.md).

## Consume

```cmake
find_package(BuilderEngine 1.0 CONFIG REQUIRED)
target_link_libraries(app PRIVATE BuilderEngine::Engine)
```

For installed Runtime-only consumers, Qt is not needed:

```cmake
find_package(BuilderEngine 1.0 CONFIG REQUIRED COMPONENTS Runtime)
target_link_libraries(app PRIVATE BuilderEngine::Runtime)
```

Use the `Contracts` component if you need only the public value types.
The default package and a required `Engine` component still need Qt Core. Use
`OPTIONAL_COMPONENTS Engine` to import it when Qt Core is available without
making it a dependency of a required Runtime-only consumer.
