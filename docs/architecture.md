# Architecture

Design authority: Minu-Park/Playground#1053. This page records the boundaries
that the build enforces today.

## Stages

- **Stage 1 (authoring):** document and edit commands, language and catalog,
  build and toolchain, clangd, and the BuilderEditor Qt Quick editor.
- **Stage 2 (execution):** the runtime and worker. It starts after the
  GraphicsEngine v2 transport (Minu-Park/Playground#1048) is settled.

## Targets

| Target | Kind | Qt | Installed |
| --- | --- | --- | --- |
| `BuilderEngine::Contracts` | Header-only interface: text, edit, result, diagnostic and build contracts | None | Yes |
| `builder_engine_document` | Object library: document, undo, editing commands, UTF mapping, tokenizer | None | Inside `BuilderEngine::Engine` |
| `builder_engine_platform` | Object library: processes and clangd session (private headers) | Qt Core, private | Inside `BuilderEngine::Engine` |
| `BuilderEngine::Engine` | Static library `libBuilderEngine.a` | Qt Core as a link-only dependency | Yes |
| `CodeEditor::CodeEditor` | Legacy Qt Widgets editor, imported verbatim | Qt Widgets | No |

Public headers (`builder/contracts/*`, `builder/engine/*`) include no Qt
header. Consumers compile against them without a Qt include directory. The
installed package still needs Qt Core at link time, because the platform layer
uses `QProcess` and Qt JSON.

## Enforced rules

`cmake/BuilderEngineDependencyPolicy.cmake` walks each target's transitive
link closure once all targets exist and fails configuration on a violation.

| Policy | Applies to | Forbids |
| --- | --- | --- |
| `ALL` | Contracts, document core | Any Qt target or Qt include directory |
| `GUI` | Engine | Qt Gui, Widgets, Quick, Qml, QuickWidgets, QuickControls2, OpenGL |
| Every policy | All of the above | Playground targets, GraphicsViewer, VTK, BuilderEditor, legacy CodeEditor |

The tests check each rule:

- `policy_headers_qt_free` compiles every public and platform header with no Qt on the include path.
- `policy_sources_qt_free` rejects Qt includes and Qt macros in the contracts and the document core.
- `policy_rejects_gui_link` configures a project that links `Qt6::Gui` into the Engine and expects the policy error.
- `installed_consumer` installs the package, moves the prefix to a path with a space and non-ASCII characters, then builds and runs a fresh consumer. The consumer sees only that prefix and Qt. The test fails if an installed file or the consumer cache refers to the source tree, the build tree or the original prefix.

## Platform notes

- macOS: `QProcess` passes argv in NFD. Tests assert the NFD bytes.
- Validation runs on macOS only for now. Windows (Job Objects, Gate 2/4
  artifacts) is deferred by owner decision; Linux follows the POSIX paths.
