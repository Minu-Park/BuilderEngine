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
| `builder_engine_platform` | Object library: processes, clangd session and toolchain (library registry, Windows toolchain, build) (private headers) | Qt Core, private | Inside `BuilderEngine::Engine` |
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

## Toolchain

`builder/engine/toolchain.hpp` is the public toolchain API: the host-owned
`LibraryRegistry`, Windows MSVC/SDK detection, build-environment detection,
compile planning (`prepareCompile`), compilation (`compile`, over
`runProcess`) and `environmentFingerprint`. It moved from the legacy CodeEditor
registry, tool paths, Windows toolchain and build service (see
`docs/provenance.md`); the Qt Core logic stays in `builder_engine_platform`
behind std types. There is no process-wide singleton and no
`QCoreApplication` dynamic property: hosts pass `ToolPaths` explicitly, and
the engine never probes a host install layout. Registry changes are reported
through `LibraryRegistry::setChangeHandler` and counted by
`LibraryRegistry::revision()`.

Threading: `LibraryRegistry` is not synchronized and belongs to one owner
thread. Detection, validation and `compile()` may block (file system,
`vswhere`, compiler) and must run on a worker thread, never a UI thread.

Settings compatibility: persistence uses the legacy CodeEditor INI keys
(`CodeEditor/Libraries/List`, `CodeEditor/Libraries/<id>/...`,
`CodeEditor/LastBrowseDirectory`, same `;`/`|` separators), so an existing
host settings file is shared with the legacy registry without migration.

## Platform notes

- macOS: `QProcess` passes argv in NFD. Tests assert the NFD bytes.
- Linux follows the POSIX paths below; it has not been validated yet.
- POSIX: the child leads its own process group (`setpgid` in the
  `QProcess` child-process modifier). Cancel/timeout sends SIGTERM to the
  group, waits `terminateGrace`, then SIGKILL; leftover descendants of an
  exited leader are killed with the same group kill.
- Windows: each child gets its own Job Object with
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` (no breakaway, no CPU/memory/UI
  limits). The child is placed in the job by the operating system during
  `CreateProcess`: the private layer installs a `QProcess`
  create-process-arguments modifier that supplies a `STARTUPINFOEXW` with
  `PROC_THREAD_ATTRIBUTE_JOB_LIST`. Assignment is therefore atomic with
  creation, and no descendant can be spawned before the child is in the
  job. (A `CREATE_SUSPENDED` + assign + resume sequence was not used: Qt
  exposes no primary-thread handle and does not resume suspended
  processes.) If creation-time assignment is rejected — for example when
  the caller itself runs in an incompatible job — startup retries once
  with a suspended start, assigns, then resumes; the primary thread has
  not run yet, so this path is race-free too. This fallback is not yet
  exercised by any test. Startup fails closed rather than running a child
  that could not be contained.
- Windows cancellation has no graceful phase: cancel/timeout terminates
  the whole job at once (`TerminateJobObject`), so `terminateGrace` is
  POSIX-only and ignored on Windows. After a leader exits, leftover job
  members are terminated explicitly; the job handle itself is closed by a
  reaper thread once the job is empty (`KILL_ON_JOB_CLOSE` remains as the
  safety net if the host process dies first). Job-list creation needs
  Windows 10 or newer.
- Windows validation uses the MSVC x64 developer environment, Ninja, the
  Qt 6 MSVC kit and LLVM `clangd`/`clang++`.
