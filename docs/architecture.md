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
| `builder_engine_document` | Object library: document, undo, editing commands (editing dialect), UTF mapping, tokenizer, completion assistance | None | Inside `BuilderEngine::Engine` |
| `builder_engine_script` | Object library: script document format, `@interactive` parameters, capabilities, catalog/dialect, wrapper codegen (ABI v7), build planning, compiler-log mapping, clangd analysis adapters | None | Inside `BuilderEngine::Engine` |
| `builder_engine_platform` | Object library: processes, clangd session and language service, toolchain (library registry, Windows toolchain, build) (private headers) | Qt Core, private | Inside `BuilderEngine::Engine` |
| `BuilderEngine::Engine` | Static library `libBuilderEngine.a` | Qt Core as a link-only dependency | Yes |
| `BuilderEngine::Editor` | Static library `libBuilderEditor.a` and the `Builder.Editor 1.0` static QML module (BuilderEditor); built only with `BUILDER_ENGINE_BUILD_EDITOR=ON` | Qt Gui, Qml, Quick | Not yet |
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
| `ALL` | Contracts, document core, script core | Any Qt target or Qt include directory |
| `GUI` | Engine | Qt Gui, Widgets, Quick, Qml, QuickWidgets, QuickControls2, OpenGL; BuilderEditor |
| `EDITOR` | BuilderEditor and its QML plugin | Qt Widgets, QuickWidgets, OpenGLWidgets |
| Every policy | All of the above | Playground targets (including the PlaygroundUI SDK), GraphicsViewer, VTK, legacy CodeEditor |

The tests check each rule:

- `policy_headers_qt_free` compiles every public and platform header with no Qt on the include path.
- `policy_sources_qt_free` rejects Qt includes and Qt macros in the contracts, the document core and the script core (`src/engine/script`).
- `policy_rejects_gui_link` configures a project that links `Qt6::Gui` into the Engine and expects the policy error. With the editor enabled, `policy_rejects_editor_widgets` and `policy_rejects_editor_sdk_link` do the same for `Qt6::Widgets` and `Playground::UIQml` linked into the editor.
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

## Language service

`builder/engine/language.hpp` is the public clangd language-service API; the
implementation (`src/engine/platform/language_service.cpp`) moved from the
legacy CodeEditor clangd service (see `docs/provenance.md`) onto the private
`LspSession`. Qt JSON stays inside the platform layer and public headers are
Qt-free.

Coordinates: every public offset is a UTF-8 byte offset into the host source
passed to `setDocument`, never into the generated analysis document, and
source-map columns are UTF-8 bytes. The service negotiates
`general.positionEncodings` with `utf-8` first (clangd 22 accepts it and
answers `positionEncoding: utf-8`); when a server picks UTF-16 instead, each
line is converted between UTF-8 bytes and UTF-16 units with the `utf.hpp`
helpers, endpoint by endpoint, so Korean text and emoji (surrogate pairs)
map exactly in both directions. Through the source map, the wrapper column
of a source column is `wrapperColumnOffset + column` (the CodeEditor and
script codegen convention; the offset may be negative);
an empty source map is the identity. `refreshDocument()` rebuilds the
analysis document from the current source and resynchronizes under the same
host revision.

Revisions and results: the host revision must increase (`setDocument` ignores
non-increasing revisions before the `DocumentBuilder` runs). Every result
carries the revision it was computed for and is `Stale` (with an empty
payload) unless that is still current when the response is claimed.
Diagnostics are published only for the current revision: positions outside
the mapped source are dropped, except the legacy generated-boundary clamp
(a gap of at most 8 wrapper lines maps to the end of the nearest mapped
source line) and a whole-document failure (no mapped line at all), which the
contract maps to offset 0. At most one request per kind is active: a new one
supersedes the previous (completed as `Superseded`, its LSP request
cancelled).

Threading: all methods are thread-safe and non-blocking (`start()` aside,
which blocks on the `initialize` response). The `DocumentBuilder` runs on
the caller's thread inside `setDocument`/`refreshDocument`. Every other
callback (request results, `onDiagnostics`, `onStateChanged`,
`onAnalysisInvalidated`) runs exactly once on the service's internal
dispatcher thread, never on the caller's thread and never under a service
lock; hosts marshal to their UI thread. Destruction first completes pending
requests with `Unavailable`, then closes clangd and joins its threads; a
clangd crash completes pending requests with `Unavailable` and moves the
service to `Failed`. The service keeps no timers (the legacy 20 ms
semantic-token timer and every debounce were dropped): debouncing is the
editor's job, and `requestSemanticTokens` sends immediately.

Server and flags: `findLanguageServer` returns `ToolPaths.languageServer`
when it names an executable, else `clangd` from PATH; no host install layout
is probed. `start()` writes `compile_flags.txt` into `scratchDir` from the
`Options.environment` snapshot plus `extraIncludeDirs` (library include dirs
split on `|`), and sends the same list as `fallbackFlags`. GCC-style drivers
get the legacy `-std=c++20` / `-I` / `-isystem` set (plus the legacy macOS
SDK block); MSVC/clang-cl gets `--driver-mode=cl`, `/std:c++20`, `/I` and
`-imsvc` system dirs — the driver-mode flag is required because
`compile_flags.txt` carries no compiler name, and without it clangd parses
the MSVC-style flags as a GNU driver and rejects `-imsvc`.

Presentation follows the contract, not the legacy editor widgets:
completions keep clangd order (insert-text sanitizing, the completion
filter, the CodeEditor kind names shared with the script catalog, call-syntax `()` for method/function/
constructor kinds, and the legacy annotation text are kept; the legacy
semantic re-sorting is the catalog's job), and hover text is the plain text
or markdown clangd returned, trimmed, instead of the legacy HTML tooltip.
Completion-assistance logic (triggering, filtering, ranking, signature
context, hover and occurrence rules) is the Qt-free core described under
[Editing dialect and completion assistance](#editing-dialect-and-completion-assistance);
the editor presents its results.

## Script layer

`builder/script/language.hpp` and `builder/script/build.hpp` declare the
Playground processing-script contract; `builder_engine_script` (sources
under `src/engine/script/`) implements it with no Qt at all, under the `ALL`
dependency policy. It uses only the public toolchain API
(`detectBuildEnvironment`, `prepareCompile`, `environmentFingerprint`):
hosts pass `ToolchainDefaults`, extra include directories and the
`LibraryRegistry` explicitly — no PG build-time defines and no singleton
registry. `configurationId` is `environmentFingerprint` salted with the
script ABI version (7) and the OpenCV/PCL capabilities.

Script build: `buildScript` plans, writes and compiles one script on the
calling worker thread and returns exactly one `BuildResult` carrying the
request id and document version and `configurationId(environment)`.
`Succeeded` requires exit 0 with an existing artifact (its path is then the
only `artifactPathUtf8`); compiler errors or a crash are `Failed`,
cancellation and timeout map to `Cancelled` and `TimedOut`, and environment
validation, planning or compiler-start failures are
`ToolchainUnavailable` with the reason in `logUtf8`. Mapped compiler
diagnostics become `contracts::Diagnostic` byte ranges over the request
source: the range starts at the reported line/column and covers the
identifier there (or one character), a column-less location covers the
whole line, locations outside the script are dropped, severity Note maps
to Information, and `source` is `"compiler"`. `logUtf8` holds the mapped
console lines bounded by `maxLogBytes` (`logTruncated` when cut).

Parameter-line errors (a deliberate change from Playground): the generated
`@interactive` parameter declarations sit before the user lines' `#line`
directive. Playground let the compiler report them with physical line
numbers, which overlap the remapped script range, so their errors landed on
a wrong script line or were dropped. BuilderEngine emits `#line <script
line>` before each such declaration and restores physical numbering after
the block, so these errors map to the parameter's variable name. clangd is
unaffected because LSP positions and the source map use physical lines. The
golden comparison removes exactly these directives, checking each number,
before comparing with the Playground output.

The code was ported from Playground `src/Script/Compile` and
`src/Script/Language` at `42edb7220c7c` (see `docs/provenance.md`); columns
are UTF-8 bytes where PG used UTF-16 QString columns. Equivalence is proven
by goldens recorded from the original PG code:

- `tests/script/fixtures/` holds the script/log fixtures.
- `tools/script-golden/` is a standalone generator project (not part of the
  normal build) that compiles the original PG sources plus the legacy
  CodeEditor and writes `tests/script/golden/`; regeneration commands are
  in `tests/script/golden/README.md`.
- `script_tests` compares the implementation byte-for-byte with every
  golden and compiles the generated source for each capability combo the
  machine supports (probed OpenCV/PCL installs; at least none) into a
  shared library in a Unicode scratch directory, checking the exported
  ABI v7 symbols.

## BuilderEditor

BuilderEditor (`src/editor`, QML module `Builder.Editor 1.0`) is the Qt Quick
presentation of the Engine. It holds no text, undo or language authority of
its own. The default build is HEADLESS: it resolves neither Qt Quick nor the
PlaygroundUI SDK. `-DBUILDER_ENGINE_BUILD_EDITOR=ON` adds the editor, and
its tests also need the PlaygroundUI SDK on `CMAKE_PREFIX_PATH`.

The code surface is a QML `TextEdit` that projects one native
`engine::Document` (the Spike A design accepted on #1053):

- The native document is the only text and the only undo history. The
  `QTextDocument` behind the `TextEdit` has its undo stack disabled.
- Command keys (Tab, Backtab, Enter, `}`, undo/redo) run native commands, and
  their minimal patches are projected into the view.
- Typing, paste, cut and IME commits reach `CodeDocumentBridge` through
  `contentsChange` and are forwarded as revision-checked edits. IME preedit
  stays in the view and never reaches the document.
- If the view and the document disagree, the bridge resyncs the view from the
  document and counts the resync.
- Text is loaded through the `TextEdit` `text` property. Hanging-indent block
  formats (left margin plus a negative first-line indent) are applied in the
  same edit block as the text patch. `CodeGutter` paints the line numbers and
  a `|` on each wrapped continuation row.
- The host mount gives Tab and Backtab to the QML focus item first
  (`QQuickWidget`, editor-first Tab routing).

The editor imports `Playground.UI 1.0` and takes colors and fonts from
`Ui.Theme`, but it never links the SDK. The host composition (Playground, the
Workbench, or the tests) links `Playground::UIQml` once and owns the single
static `Playground.UI` plugin and theme authority.

| Test | Checks |
| --- | --- |
| `bridge_tests` | Typing, deletion, paste, IME preedit and commit (Hangul, a surrogate pair, a combining mark), external edits, undo/redo, document switching, hanging indent and gutter mapping, narrow viewports |
| `work_counter_tests` | Per-keystroke and per-command work at 1k and 10k lines, counted on editor-owned counters and the view's `QTextDocument`: blocks reported changed to the `TextEdit`, hanging-indent blocks recomputed, highlighted blocks, UTF-16 units forwarded, resyncs and full reloads. Counts must match across sizes and stay within the touched lines. Qt scene-graph glyph-node counts are logged only, because they depend on the font atlas and the render loop. No wall-clock or memory thresholds |
| `theme_authority_tests` | Two QML engines resolve the same `Ui.Theme` revision; a palette change reaches both editors; the toolbar icons resolve from the SDK |
| `editor_static_plugin_registration` | The test binary has exactly one `Playground.UI` static plugin registration, and the editor archive has no PlaygroundUI symbols |

## Member-access correction

`Document::cmdMemberAccess` types `.` or `>` with the `.`/`->` correction
(Minu-Park/Playground#1059). For a caret right after a plain identifier, `.`
becomes `->` when the resolver reports a pointer, and a `->` being completed
becomes `.` when it reports a value; anything else is ordinary coalescible
typing, and a correction is its own undo step. The document core holds no
language knowledge: `builder::script::memberAccessResolver()` supplies it from
the dialect's `memberAccessTypes` (`cv::Mat`). It scans the text before the
caret once, without copying, skipping comments and literals, and takes the
last `T name`, `const T& name` (value) or `T* name` (pointer) declaration.
Anything it cannot classify, such as `T* a, b`, qualified or member names,
and typing inside comments or strings, is left uncorrected.

## Editing dialect and completion assistance

`builder/engine/dialect.hpp` declares the host-supplied `EditingDialect`: block-marker
pairs, comment directives, emphasized calls (with a theme-token `role`), and
no-parameter completions. It is installed per document with
`Document::setDialect` (a `shared_ptr<const EditingDialect>`); the default is
an empty dialect, which is plain C++. Changing the dialect touches neither
text nor history. Colors are not engine data: each `role` names a theme token
the editor resolves. `builder::script::dialect().editing` supplies the
Playground dialect (`@init`/`@endinit`, `@release`/`@endrelease`, the
`@interactive` directive, the emphasized entry calls, and
`noParameterCompletions()`); `memberAccessTypes` stays beside it for the
member-access resolver.

The document commands are dialect-driven, each as one undo step, and an
unchanged outcome creates no undo step and does not bump the revision:

- `cmdEnter` at the end of a standalone marker-opener line inserts a body
  line at the opener's indentation, plus the closer when no closer line
  follows yet; the caret lands on the body line.
- `cmdCommitCompletion` replaces the selection, or the longest suffix before
  the caret that case-insensitively equals a prefix of the completion (else
  the typed prefix when the line ends with it), opens a completed marker
  block as Enter does, otherwise leaves the caret inside a new `()` (unless
  the completion takes no parameters) and reports signature help, moves a
  completed directive into a trailing comment, and arms a pending Tab
  expansion when the completion is exactly a directive token.
- `cmdMoveDirectiveIntoComment` moves the first listed dialect directive on
  the caret line behind `//`, inserting `; // ` when the preceding code has
  no `;`, `{` or `}` terminator; a directive already in a comment is left
  alone. `cmdApplyExpansion` inserts an armed expansion at its anchor (same
  caret, same revision, empty selection, else `StaleRevision`), moves the
  caret by the directive's offset, then applies the same move, as one step.

The tokenizer follows the document dialect: a standalone marker line is one
`BlockMarker` span carrying `markerIndex`, and a call named in
`emphasizedCalls` is an `EmphasizedCall` span. `tokenizeLine` and
`tokenizeDocument` take the dialect from the document; `tokenizeLineText`
takes it explicitly. An empty dialect recognizes neither.

`builder/engine/completion.hpp` holds the editor-assistance logic ported from
the legacy editor: kind priorities and the semantic sort, the module-owned
C++ keyword rows, merge/deduplication, the fuzzy-match filter (exact <
prefix < other, ties in input order), the common-prefix Tab expansion,
prefix and trigger classification for ordinary keystrokes and explicit
completion, the still-applies check for late results, signature-help context
(function name, active parameter, comma boundary, label matching and
splitting), the function-hover rule, and word/occurrence lookup. Identifiers
are ASCII letters, digits and `_`, plus every non-ASCII code point. Except for
the legacy fuzzy matcher — which lower-cases per character — Qt's
case-insensitive comparisons (sort, filter ranking, completion overlap) fold
per code point; the common-prefix computation folds as well. Case mapping is
generated once from Qt (`tools/unicode-case`, Qt 6.12.1) into sorted pair
tables in `src/engine/document/unicode_case_tables.inc` covering every code
point whose simple lower/case-folded mapping differs from the input, looked
up by binary search, so the document core stays Qt-free. The engine contract
is per code point; the legacy editor iterated UTF-16 code units, which for
supplementary-plane cased letters maps surrogates to themselves instead
(the differential parity test in `tests/engine/legacy_parity_tests.cpp`
compares the engine against the legacy algorithms for the BMP/emoji corpus
and against `QChar` for every code point's table entry).

`builder::script::CatalogEntry` is an alias for `engine::CompletionCandidate`,
and the script catalog is sorted with the same `engine::sortCompletionsSemantically`.

The BuilderEditor bridge installs `builder::script::dialect().editing` on
every document it creates, so the editor's lifecycle expansion behaves as
before, and `CodeHighlighter` passes that dialect to the tokenizer, coloring
`BlockMarker` spans by marker index (legacy colors for indices 0 and 1) and
`EmphasizedCall` spans with the emphasized-call color. Completion popups are
not yet presented by the editor in this stage.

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
