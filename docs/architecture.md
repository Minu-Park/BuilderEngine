# Architecture

Design authority: Minu-Park/Playground#1053. This page records the boundaries
that the build enforces today.

## Stages

- **Stage 1 (authoring):** document and edit commands, language and catalog,
  build and toolchain, clangd, and the BuilderEditor Qt Quick editor.
- **Stage 2 (execution):** the Qt-free runtime in this repository
  (`BuilderEngine::Runtime`, see [Script runtime](#script-runtime)),
  plus the host-owned isolation/worker/transport in Playground. The
  worker stays in Playground and links the Runtime later (P3b); it
  starts after the GraphicsEngine v2 transport
  (Minu-Park/Playground#1048) is settled.

## Targets

| Target | Kind | Qt | Installed |
| --- | --- | --- | --- |
| `BuilderEngine::Contracts` | Header-only interface: text, edit, result, diagnostic and build contracts | None | Yes |
| `builder_engine_document` | Object library: document, undo, editing commands (editing dialect), UTF mapping, tokenizer, completion assistance | None | Inside `BuilderEngine::Engine` |
| `builder_engine_script` | Object library: script document format, `@interactive` parameters, catalog/dialect, wrapper codegen, build planning, compiler-log mapping, clangd analysis adapters | None | Inside `BuilderEngine::Engine` |
| `builder_engine_runtime` | Object library: generated-library loader and invocation, `@init`/`@release` lifecycle, parameters, typed outputs/failures (`builder/script/runtime.hpp`, `builder/script/output_destination.hpp`, `builder/script/abi.hpp`, generated `builder/version.hpp`) | None | Inside `BuilderEngine::Runtime` |
| `builder_engine_platform` | Object library: processes, clangd session and language service, toolchain (library registry, Windows toolchain, build) (private headers) | Qt Core, private | Inside `BuilderEngine::Engine` |
| `BuilderEngine::Runtime` | Static library `libBuilderEngineRuntime.a` | None | Yes |
| `BuilderEngine::Engine` | Static library `libBuilderEngine.a`; links `BuilderEngine::Runtime` PUBLIC (the runtime objects exist only in the Runtime archive) | Qt Core as a link-only dependency | Yes |
| `BuilderEngine::Editor` | Static library `libBuilderEditor.a` and the `Builder.Editor 1.0` static QML module (BuilderEditor); built only with `BUILDER_ENGINE_BUILD_EDITOR=ON` | Qt Gui, Qml, Quick | Not yet |
| `BuilderEngineScriptEditorHost` | Opt-in Widgets host example mounting `ScriptEditorView` (MDI, dialogs, background toolchain/clangd); built only with `BUILDER_ENGINE_BUILD_EDITOR` + `BUILDER_ENGINE_BUILD_EXAMPLES` | Qt Widgets, QuickWidgets | No |

Public headers (`builder/contracts/*`, `builder/engine/*`) include no Qt
header. Consumers compile against them without a Qt include directory. The
installed package still needs Qt Core at link time, because the platform layer
uses `QProcess` and Qt JSON.

Embedding with `add_subdirectory`: every target and ctest name is
BuilderEngine-prefixed (`BuilderEngineDocumentTests` and so on), so a
parent build cannot collide with them. `BUILDER_ENGINE_BUILD_EXAMPLES`
defaults OFF;
`BUILDER_ENGINE_BUILD_TESTS` may be set ON by the parent. The
`BuilderEngineParentProject` test configures a throwaway parent that
add_subdirectory()s this project with tests ON next to its own
`document_tests` target and verifies configure, build and ctest
discovery.

## Enforced rules

`cmake/BuilderEngineDependencyPolicy.cmake` walks each target's transitive
link closure once all targets exist and fails configuration on a violation.

| Policy | Applies to | Forbids |
| --- | --- | --- |
| `ALL` | Contracts, document core, script core, runtime core and `BuilderEngine::Runtime` | Any Qt target, Qt include directory, or other engine object/static target (the Runtime closure is Contracts, Threads and the platform loader only) |
| `GUI` | Engine | Qt Gui, Widgets, Quick, Qml, QuickWidgets, QuickControls2, OpenGL; BuilderEditor |
| `EDITOR` | BuilderEditor and its QML plugin | Qt Widgets, QuickWidgets, OpenGLWidgets |
| Every policy | All of the above | Playground targets (including the PlaygroundUI SDK), GraphicsViewer, VTK |

The tests check each rule:

- `BuilderEnginePolicyHeadersQtFree` compiles every public and platform header with no Qt on the include path.
- `BuilderEnginePolicySourcesQtFree` rejects Qt includes and Qt macros in the contracts, the document core, the script core (`src/engine/script`) and the runtime (`src/engine/runtime`).
- `BuilderEnginePolicyRejectsRuntimeQtLink` configures a project that links `Qt6::Core` into `BuilderEngine::Runtime` and expects the policy error.
- `BuilderEnginePolicyRejectsGuiLink` configures a project that links `Qt6::Gui` into the Engine and expects the policy error. With the editor enabled, `BuilderEnginePolicyRejectsEditorWidgets` and `BuilderEnginePolicyRejectsEditorSdkLink` do the same for `Qt6::Widgets` and `Playground::UIQml` linked into the editor.
- `BuilderEngineInstalledConsumer` installs the package, moves the prefix to a path with a space and non-ASCII characters, then builds and runs a fresh consumer. The consumer sees only that prefix and Qt. The test fails if an installed file or the consumer cache refers to the source tree, the build tree or the original prefix.

## Toolchain

`builder/engine/toolchain.hpp` is the public toolchain API: the host-owned
`LibraryRegistry`, Windows MSVC/SDK detection, build-environment detection,
compile planning (`prepareCompile`), compilation (`compile`, over
`runProcess`) and `environmentFingerprint`. It moved from the legacy CodeEditor
registry, tool paths, Windows toolchain and build service (see
`docs/provenance.md`); the Qt Core logic stays in `builder_engine_platform`
behind std types. There is no process-wide singleton and no
`QCoreApplication` dynamic property: hosts pass `ToolPaths` explicitly, and
the engine never probes a host install layout. Compile plans for GNU-style
drivers pass configured libraries after the source so the linker can resolve
symbols from static archives. The order of the configured libraries is
preserved. Link validation accepts exactly the files the linker would find
for the normalized name (one leading `-l` stripped; POSIX
`lib<name>.dylib`/`.tbd`/`.a` on macOS and `lib<name>.so`/`.a` on Linux,
Windows `<name>.lib`), while the Windows runtime DLL check keeps its
version-suffix wildcard. A header-only entry (`libraries` empty) may leave
`libraryDir` (and `runtimeDir` on Windows) empty; a configured directory
must still exist. Registry changes are reported through
`LibraryRegistry::setChangeHandler` and counted by `LibraryRegistry::revision()`.
On Windows, detection records an incomplete clang-cl toolchain in
`BuildEnvironment::toolchainError`, composed from the real `ToolPaths`
(including any app-local `windowsSdk` and the `toolchainInstallHint`);
`validationError()` returns it verbatim after the compiler-path checks and
before library validation, without re-running detection. A hand-assembled
clang-cl environment with no system include directories and no recorded
error keeps the fixed generic message. `toolchainError` is not part of
`environmentFingerprint`: an environment carrying it is never compiled, and
installing the missing component changes the detected include and library
directories, so the fingerprint changes with the repair. `cl.exe` runs from a
generated UTF-8 batch file that selects code page 65001, so non-ASCII paths
reach the compiler and its log is UTF-8. A compiler started from a console
leaves that console on 65001.

Threading: `LibraryRegistry` is not synchronized and belongs to one owner
thread. Detection, validation and `compile()` may block (file system,
`vswhere`, compiler) and must run on a worker thread, never a UI thread.

Settings keys: persistence uses the BuilderEngine INI keys
(`BuilderEngine/Libraries/List`, `BuilderEngine/Libraries/<id>/...`,
`BuilderEngine/LastBrowseDirectory`, same `;`/`|` separators). The legacy
CodeEditor keys are neither read nor migrated; before 1.0 there are no
legacy compatibility paths. A failed write leaves the entries in memory and
its reason in `LibraryRegistry::saveError()`, which the host should show; the
next successful write clears it.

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
requests with `Unavailable`, then closes clangd and joins its threads. It may
run inside one of these callbacks (not inside the `DocumentBuilder`): the
callbacks still queued then run nested in that one, before the destructor
returns, and the dispatcher thread ends when it returns. A
clangd crash completes pending requests with `Unavailable` and moves the
service to `Failed`. State transitions are decided and their callbacks
enqueued under the same critical section, so callback order always equals
state order; a process that dies during `start()` makes `start()` fail
instead of reporting `Ready`. The service keeps no timers (the legacy 20 ms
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
registry. `configurationId` is `environmentFingerprint` salted with the full
build identity (`builder::kBuildIdentity`). The fingerprint preserves the
compiler's configured library order because header and link search precedence
can change the artifact. Any BuilderEngine change
rebuilds cached scripts; load-time compatibility is separate (see
[Script runtime](#script-runtime)).

The C++ library the wrapper puts in front of a script (`Image`, `Range`,
`PointCloud`, `Frame`, `show`, `checkpoint`, script logging and the exported
entry points) is written as headers in `src/engine/script/wrapper/`.
`cmake/EmbedWrapperHeaders.cmake` turns them into string constants at build
time, so a generated script still needs no installed header.
`wrapper_codegen.cpp` appends them in a fixed order and writes only the parts
that depend on the script: user lines, parameters, `process_frame` and the
lifecycle body. Standalone lifecycle markers and interactive parameter declarations
share lexical line-state handling: a marker inside a C++ block comment or raw
string is ordinary source text, not a lifecycle separator. Include hoisting
uses the same lexical state. When a literal include opens a comment spanning
following rows, only the header directive is relocated and the comment remains
in the script body. Continuation rows inside block comments, spliced line comments or raw
strings retain their original indentation and source-map columns. The test target `BuilderEngineWrapperHeaders` compiles the
headers directly, so an error names the header line. To add a header, list it
in `BUILDER_ENGINE_WRAPPER_HEADERS` and declare it in `wrapper_codegen.hpp`.

The view structs that cross the C ABI are defined once, in
`builder/script/runtime_views.inc`. `runtime.hpp` includes it in
`builder::script`; the wrapper embeds the same text in
`namespace DynamicFilterAbi` and uses it through `DynamicFilter*View`
aliases. The separate namespace keeps a script that includes the real
`runtime.hpp` valid, and completion hides those names.

The wrapper lifts literal user includes to file scope. In the leading
include-only prologue, it moves balanced conditional groups as complete
units, including nested branches and continued conditions. Blank lines
and line comments can appear in these groups, even with a literal `/*` in a
line comment. Real block comments are outside this include-only recognition. The compiler,
not the generator, evaluates the guards. Compiler diagnostics in these
groups map back to the original script lines. Keep conditional includes
in this prologue, separate from executable script code or macro definitions.

Script workspace: `builder/script/workspace.hpp` (`ScriptWorkspace`) owns the
open script documents, the selection, file persistence and build state,
independent of any editor. It is a Qt-free port of the Playground
`ScriptDocumentStore` (see `docs/provenance.md`), with one structural change:
each document's text is a native `engine::Document` instead of a copied
QString, so the editor, the host API and agents edit the same text and share
one undo history. Workspace create and replace normalize CRLF pairs and lone CR to LF
so native edits share the editor’s visible positions; identical normalized
text does not create an undo step or a new revision. Import alone does not
rewrite a source file or change the existing file-loader semantics (which drop
lone CR); explicit workspace saves write the canonical text.
`replaceText` applies one native undo step over the smallest
changed range (UTF-8 boundaries preserved); editors report direct native
edits through `documentEdited`, which compares native revisions in O(1) when
nothing changed. Store revisions advance on every text change, save and
build-state transition, and the change handler runs once after each completed
change, never mid-change. `modified` compares the live text with the kept
save baseline (lengths first, then bytes), so undoing back to the saved text
clears it. Saves are atomic: symlinks are followed to the real target, a
temporary file in the target's directory is written (on POSIX with an existing
target's permission bits, applied before the content) and then renamed over
the target, never replacing a link itself; a failed save leaves the target
untouched with no temporary file behind. Import refuses a file that is not
valid UTF-8 or cannot be read to its end, because editing and saving it would
damage the script. Every document carries the
workspace dialect (`dialect().editing` unless the host supplies one).

Script build: `buildScript` plans, writes and compiles one script on the
calling worker thread and returns exactly one `BuildResult` carrying the
request id and document version and `configurationId(environment)`.
`Succeeded` requires exit 0 with an existing artifact (its path is then the
only `artifactPathUtf8`); compiler errors or a crash are `Failed` (after a
crash or a failure without output, the first line of `logUtf8` gives the
signal, exception code or exit code),
cancellation and timeout map to `Cancelled` and `TimedOut`. A request
already cancelled at admission returns without touching its scratch directory.
The generated source is written through a handle that child processes do not
inherit, so a tool started at the same moment, such as clangd, cannot keep the
file open and block the compiler on Windows.
Environment validation, planning or compiler-start failures are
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

Only a declaration whose default is a numeric literal (decimal, hex, binary
or octal, with digit separators and suffixes; true/false/1/0 for bool)
becomes a parameter, and only that line is replaced by the generated
declaration. Any other `@interactive` line (a `const` declaration, an
expression or name default) stays in the generated source as ordinary code
with no slider. For `int`, the literal must also fit in `int` after
truncation. The bounds of an `int` or `float` parameter are clamped to the
range of that type, so the generated `static_cast` can never go out of range.
The generated variable has the declared type, so overload resolution, `auto`
and `sizeof` in the script match the written declaration.
The default has the value the compiler gives the written declaration: a
literal is rounded to the type its suffix names, then truncated for an `int`
declaration or rounded to `float` for a `float` declaration. A default this cannot reproduce, such as a negated unsigned
literal in a `double`, stays ordinary code.
Generated defaults round-trip exactly: the emitted text is the smallest
`%g` precision from 6 to 17 that parses back to the same
double. Editor precision counts fractional places after expanding a decimal
exponent; `2e-4` and `0.0002` therefore give the same four-place display and
step. Explicit range endpoints may require more places, with the existing
two-place minimum for non-integer numeric parameters. With `@init`, the
declarations are emitted before the preamble (everything before `@init`), so
preamble code can use the parameters.

An `@interactive` line with code before its `// @interactive` comment that
does not become a parameter is reported instead of silently staying
ordinary code: `findParameterIssues` (sharing the one classification with
`parseParameters`, so a line is never both) names the reason — unsupported
type or qualifier, a non-ASCII variable name, a non-literal default, an
`int` value out of range, a missing `;`, or an unrecognized declaration —
and `buildScript` turns each issue into a `Warning` diagnostic with source
`"script"` over the whole script line plus one mapped-style log line, on
succeeding and failing builds alike, bounded by `maxLogBytes` and without
changing the build status. A line that is only a comment, lies inside a
block comment, or carries the marker inside a string literal is not an
issue, and a declaration inside a block comment or raw string is not a
parameter. Both are tracked across lines.

The code was ported from Playground `src/Script/Compile` and
`src/Script/Language` at `42edb7220c7c` (see `docs/provenance.md`); columns
are UTF-8 bytes where PG used UTF-16 QString columns. Equivalence is proven
by goldens recorded from the original PG code:

- `tests/script/fixtures/` holds the script/log fixtures.
- `tests/script/golden/` holds the recorded outputs. How they were recorded
  and how to update them is in `tests/script/golden/README.md`.
- `BuilderEngineScriptTests` compares the implementation byte-for-byte with every
  golden and compiles the generated source into a shared library in a
  Unicode scratch directory, checking the exported version and
  build-identity symbols. The
  generated source carries no built-in library helper families: users
  register any library themselves and convert to the native types.

## Script runtime

`builder/script/runtime.hpp` (`builder::script::Runtime`) owns one
generated script library and runs it in-process: transactional library
load, the `@init`/`@release` lifecycle, `@interactive` parameters, and
typed outputs (`RuntimeFrame`: image, image resources, organized range,
point cloud) with typed failures (`ProcessFailureCode`). It is Qt-free
and transport-agnostic: any host calls it with borrowed input views and
output callbacks. Isolation is host policy and stays out of the engine
(owner decision on Minu-Park/Playground#1053, P3a): the worker process,
frame transport and budgets (`ScriptLiveWorker`, `ScriptFrameNode`,
`ScriptFramePlaneProtocol`, `ScriptImageTest*` in Playground) remain
host code and will later link this Runtime (P3b). The runtime never
links or includes the document, script-language/build, platform (Qt
Core) or editor code; `BuilderEngine::Runtime` links only
`BuilderEngine::Contracts`, Threads and `${CMAKE_DL_LIBS}`, and
`BuilderEngine::Engine` exposes it by linking the Runtime target
PUBLIC (its objects exist once, in the Runtime archive). The legacy exported
symbol names live in `builder/script/abi.hpp`, the optional geometry metadata
export names and callback types in `builder/script/frame_metadata.hpp`, and the
version/build identity values in the generated `builder/version.hpp`, so this header
includes no build/language/toolchain declaration and the Runtime target
links no script codegen or build objects.

Ownership and failure semantics (unchanged from Playground):

- `loadLibrary` is transactional: the candidate library is mapped,
  its process symbol resolved, and its exported version
  (`builder_engine_version`) and build identity
  (`builder_engine_build_identity`) checked with
  `builder::script::isCompatible` against the Runtime's compiled-in
  `builder::kVersion` / `builder::kBuildIdentity` before the previous
  library is released. A failed load — missing file, missing symbol,
  missing export, malformed version, or an incompatible
  version/identity — leaves the previous library, parameters and
  lifecycle untouched and reports the reason in `error` (UTF-8),
  naming both the library's and the runtime's version and identity
  for an incompatibility. On success, parameter values carry over by
  name from the previous specs; new names start at their defaults.

Version compatibility contract: the version is the release version
(the CMake `project(BuilderEngine VERSION ...)`, released as the
matching `vX.Y.Z` git tag) and the build identity is that version plus
the configure-time source commit (`1.0.0+g<12-hex>`, `-dirty` for a
dirty tree) or the plain version outside a git checkout. Before 1.0.0
a runtime accepts only a library whose build identity matches its own
exactly. From 1.0.0 onward, within one major the generated-wrapper /
Runtime interface may change only additively: exported symbols, the
field order and types of the shared view structs, the callback table
and failure semantics. A new minor may add optional exports that older
libraries lack and the Runtime must tolerate their absence; patch
releases change neither side. An image list crosses the interface as an
array, so `RuntimeImageResourceView` keeps its size: `significantBits`
fills its former tail padding, the export
`script_images_carry_significant_bits` announces it, and the Runtime
reads it as 0 (unknown) from a library without that export. Any
breaking change bumps the major, and such a library is then rejected
by older-major runtimes. This contract governs loading an
already-built library only:
`configurationId` always salts with the full build identity, so the
generator rebuilds after any BuilderEngine change.

Affine range geometry data contract (version 1): the separate public header
`builder/script/range_geometry.hpp` defines `RuntimeRangeGeometryViewV1`
(56 bytes), without widening `RuntimeRangeView` or `RuntimeFrameView`.
It preserves the coordinate mode and native unit (including Unspecified),
origin and two signed basis vectors using six binary64 values. For affine
geometry the native point is `(xOffset,yOffset) + column*(xScale,yColumnStep)
+ row*(xRowStep,yScale)`; `nativeRangeGridXY` evaluates uniform or affine
bases without unit conversion. `nativeRangeGridBasis` exposes the two
signed vectors, `nativeRangeGridPitch` returns their Euclidean lengths,
and `nativeRangeGridDisplacement` evaluates a relative displacement
without subtracting large absolute coordinates. PixelGrid and ExplicitXY
do not supply a calibrated basis. The geometry record is a value copy
(no referenced samples); copying it preserves the native unit and all
coefficients. This record relates to one range resource; its Z
calibration and sample storage remain separate. The existing Float32
point-cloud output cannot represent all binary64 native coordinates and
must not be treated as an exact substitute for this record. Legacy
consumers must not receive it as a uniform grid or interpret an unknown
unit as millimeters.

The geometry-aware route uses the optional generated-library exports in
`builder/script/frame_metadata.hpp`: `process_frame_with_metadata_v1` keeps
the positional input arguments of `process_frame_with_sources_v1` and takes
`RuntimeFrameMetadataInputViewV1` as its final argument (originals,
Range geometry and raster coverage, each nullable), and
`set_script_frame_metadata_output_callback_v1` installs one output callback
with the legacy destination, frame and lease plus an optional
`RuntimeFrameMetadataOutputViewV1` after the frame. The metadata callback is
called instead of the legacy callback, never in addition, so one publication
is still one event. `process_frame_with_sources_v1` and `process_frame` keep
their exact signatures and forward to the metadata implementation. The input
companion retains `RuntimeOriginalInputViewV1` and an optional
`RuntimeRangeGeometryResourceViewV1` for the existing selected Range; the
resource ID bytes identify exactly that Range, excluding a terminator. The
companion is not another event or storage allocation, and does not add
original-source output. The borrowed identity and views last only for the
invocation or output callback. Geometry and image coverage are independent.
A frame can carry either, both, or neither.

The geometry-aware route retains the selected `RuntimeRangeView`'s exact
native `xyCoordinateMode` and `lengthUnit`, including code 3 for AffinePhysical
and Unspecified respectively. The matching companion has the same selected
resource ID, mode, unit, scales and offsets; it supplies the additional cross
terms without changing Z calibration or its unit. A Range carrying either new
code requires a matching geometry companion and a consumer of the metadata
route. The existing `process_frame`, `process_frame_with_sources_v1` and
legacy frame output callback continue to carry only legacy mode/unit codes
0..2. The Runtime refuses the new codes before user code when the companion is
missing, mismatched or unusable, or when the loaded library lacks the metadata
exports; a legacy-domain Range with geometry on an old library still uses the
existing entry points unchanged. Nothing falls back by relabeling affine data
as a uniform grid or unspecified units as millimeters. `dx()`, `dy()` and
`toPointCloud()` do not interpret affine mode without the matching geometry
companion, and do not convert Unspecified as though it were mm. The shared
pure rule `runtimeRangeGeometryMatchesSelectedRange` in `range_geometry.inc`
is used by the wrapper and Runtime for the finite, mode-shape and tuple checks.

The wrapper value model shares the same native geometry math as the public
header. Its separate value constructor attaches a geometry descriptor to one
Range without synthesizing X/Y sample arrays. The companion uses the selected
Range's native unit, which also governs Z; attaching it does not reinterpret
that existing Z unit. The pure value factory associates only equal
mode/unit/scales/offsets and the mode's normal finite basis or paired X/Y
shape, using the shared usability rule. It does not replace the selected
Range's metadata or invent a fallback geometry. The invocation scope stores
the input companion by value and `get()` attaches it to the selected Range;
`geometry()` copies the record, `preciseNativeXY()` and
`nativeXYDisplacement()` read the attached basis without narrowing, and `dx()`
and `dy()` use column/row vector lengths when the companion is present,
preserving their existing diagonal behavior otherwise. Copy, clone and frame
snapshot preserve the record with the component samples and masks. A derived
Float32 point cloud retains the existing millimeter output for known units,
but an Unspecified companion produces native bare coordinates and an
Unspecified unit. Every Range output path (`show(Frame)`, `show(Range)` and
their named/window forms) supplies a companion with the exact output Range
view resource ID when the Range has geometry. If the published Range needs a
companion (mode 3 or unit 3) and only the legacy output callback is installed,
the wrapper fails that publication rather than relabeling or dropping the
geometry.

The neutral C++ `RuntimeRange` owned payload retains an optional
`RuntimeRangeGeometryViewV1` by value. `RuntimeLengthUnit::Unspecified` (3)
is available in that owned model; the fixed C views and legacy callback route
retain the 0..2 domain above. A present geometry value belongs to
`RuntimeRange::resourceId` and matches the native mode, unit, X/Y scales and
offsets already stored on that resource. The existing Z calibration and array
owners are not replaced. Output validation accepts mode/unit code 3 only with
a matching usable companion, and retains the companion with
`retainRuntimeRangeGeometry` so `RuntimeRange::geometry` reaches the owned
consumer. `RuntimeFrame` and its `RuntimeOutput` value preserve the optional
record when copied or moved, without creating X/Y arrays. Both output view
sink paths receive the same validated companion through an optional borrowed
`RuntimeFrameMetadataOutputViewV1` pointer after the frame view; it is null
when the frame has none, and a sink must read `metadata->rangeGeometry` when
`view.range` uses mode 3 or unit 3 and return false for metadata it cannot
represent.

`builder/script/range_geometry_data.hpp` supplies ordinary C++ value assembly
for the selected Range: `retainRuntimeRangeGeometry` copies the matching
borrowed companion's calibration into the existing owned value, while
`viewRuntimeRangeGeometry` forms a temporary companion whose identity is
borrowed from that same owned Range. Both preserve the existing native tuple,
Z calibration, samples and masks; the temporary view does not outlive its
owned identity. Legacy values without geometry remain unchanged. These
helpers use the shared usability rule and do not change the fixed C ABI.

Raster coverage data contract (version 1): the separate public header
`builder/script/raster_coverage.hpp` declares an optional companion for
existing selected image resources, without changing their fixed C views.
Each report identifies both the exact selected image and the existing
authoritative source or independently derived resource by their UTF-8 ID
bytes (lengths exclude a terminator). An optional ordered source part index
distinguishes an actual part zero from an absent part association.
No report means no coverage assertion. An explicit Complete report and
an explicit empty ReportedRegions description (all Unknown) are distinct.
Complete requires an empty region list (borrowed regionCount zero and an
empty owned regions vector); a Complete report containing region entries
is invalid. A region list contains at most 256 nonempty, disjoint rectangles
within the selected image. Cells outside all reported regions are Unknown.
Each region uses logical pixel coordinates and the explicit Unknown,
Measured or Unavailable state; Measured does not assert numerical validity.
The selected image's existing grid, sample storage and calibration remain
authoritative. The host supplies the source engine's typed facts; BE
does not decode a separate coverage record or infer coverage from samples.

The fixed-layout borrowed region, resource report and input table views
are respectively 40, 48 and 16 bytes on the supported 64-bit ABI. They
borrow existing IDs and report values only; no extra sample array or
output event. An owning C++ `RuntimeRasterCoverageValue` retains the
IDs, optional part and report values by copy. Borrowed views must not
outlive their owner. `RuntimeInput::rasterCoverage` supplies the input reports.
The wrapper exposes each report through `Frame::rasterCoverage(index)`.
Keep the frame alive and its image collection unchanged while using the returned pointer. A missing report
returns null. A report with `complete == false` and no regions explicitly
describes an all-Unknown grid.

Use `Frame::setRasterCoverage(index, report)` to declare coverage for an
existing output image. The output image itself is authoritative and has
no source part association. Showing an input frame does not implicitly
declare output coverage. Assigning another image through `frame.image(index)`
invalidates the previous report for that slot even if the dimensions match.
Reading the image or editing its pixels in place keeps the report. Declare
coverage again after replacing an image. The Runtime validates report identities and
geometry before delivery. An owned `RuntimeFrame::rasterCoverage` snapshot
retains the reports after the callback returns.

The separate `builder/script/frame_metadata.hpp` composes the existing
three metadata authorities for ordinary selected input frame data: original
source table, selected Range geometry, and selected image coverage reports.
Each pointer is independently optional; the existing owned geometry and
coverage values keep their identities and ownership. It defines the
implemented optional exports `process_frame_with_metadata_v1` and
`set_script_frame_metadata_output_callback_v1`: the input view carries
originals, selected Range geometry and image coverage. The output view
carries selected Range geometry and explicitly declared output image
coverage. Original sources remain input-only. These
additive borrowed data shapes are 24 and 16 bytes respectively on the
supported 64-bit ABI, without widening any previously declared fixed view.
`FrameViewSink` receives the optional `RuntimeFrameMetadataOutputViewV1*`
after the frame view on both synchronous and asynchronous paths, after the
same validation as the owned copy; the pointer is null when the frame has no
metadata and borrowed until the sink returns.

Optional original-source input (version 1): a separate
`process_frame_with_sources_v1` export accepts the unchanged legacy input
plus `RuntimeOriginalInputViewV1`. Runtime uses the metadata export when
present, otherwise `process_frame_with_sources_v1` when present, otherwise the
existing `process_frame` export with the original argument list. The existing
`RuntimeInput`, `RuntimeFrameView` and the 80-byte `RuntimeImageResourceView`
retain their layout; `RuntimeInput` adds an optional selected Range geometry
field alongside the selected Range view. A host supplies ordered
read-only part byte spans and an opaque source-engine layout record; BE
neither defines nor translates source format identities. Each source also carries
its actual source-engine capture attributes as a borrowed named scalar list
(real, signed integer, boolean or text; unit and exact qualified name preserved).
`OriginalComponent::attributeCount()` / `attribute(index/name)` expose the
list; typed accessors return an empty optional when missing or of another type,
not a fabricated zero or false. Qualified names are host-provided, with no
inferred part or selector association. `getOriginalComponents()`
provides invocation-scoped views, empty outside the invocation or on an
older runtime. This is input-only: typed `show()` and output callbacks
retain their existing contract. The final integrated product 1.0 contract
includes this optional input extension in its pinned BuilderEngine source
snapshot. It is identified by the exact source commit and full build
identity; the existing standalone `v1.0.0` tag is immutable and does not
contain this export. This source integration does not establish a new
standalone release or alter the released-build compatibility policy:
a subsequent standalone tagged release containing the new optional export
requires an approved additive minor version.

  `initialize()` runs `@init` once with the defaults written in the
  script, unaffected by slider values; a failure status or exception logs
  through the log callback, returns false, and `isLoaded()` stays
  false until a later successful load/initialize.
- `process` is one output transaction: borrowed input views
  (`RuntimeInput`: image, range, optional selected-Range geometry, point
  cloud, up to 1024 image resources) must stay valid for the call. It
  returns true only when the invocation completed and emitted at least one
  valid output. A native failure status reports `failed=true` with
  `ProcessFailureCode::RuntimeFailed`; a rejected synchronous output
  (malformed payload, invalid destination, refused view sink, refused
  sample storage, or exception in the synchronous owned-frame consumer)
  reports `OutputRefused`; an invalid input view or Range geometry fails
  before the native call with `failed=true`, code `None`, and a logged
  reason. Synchronous outputs already delivered through the callbacks belong
  to the failed invocation and must be discarded by the consumer: a failed
  invocation publishes nothing. After an output is refused, later
  synchronous outputs in that invocation are not delivered to either
  callback path; any associated leases are still returned.
- Outputs are validated against the destination rules (UTF-16-unit
  name bound 128, 65536-byte wire bound, trimmed names, reserved
  `Original` tab name) and one set of shape rules, shared by the view
  sink and the owned copy and checked before anything is copied; one
  malformed component rejects the whole frame, and
  inside a synchronous invocation every other output with it. Range output
  validation accepts mode/unit code 3 only with a matching usable companion;
  a legacy-domain Range keeps its optional companion through the metadata
  callback, and a rejected output invalidates the invocation as before.
- `release()` runs `@release` once without unloading; repeat calls
  are no-ops. The destructor releases the lifecycle, detaches the
  library callbacks and unloads the library.

Threading and callbacks: one execution mutex serializes `loadLibrary`,
`initialize`, `release` and `process` per Runtime, and the parameter
values are snapshotted at the start of each `process` call, so
`setParameter`/`getParameter` (bounds- and index-checked, invalid
indices read 0 and writes are ignored) are safe to call from any
thread, including from inside an output callback during `process`.
Synchronous outputs arrive on the `process` caller's thread through
`frameOutput` (owned frames) or, when `frameViewOutput` is set, through the
view sink as borrowed `RuntimeFrameView`s plus an optional borrowed
`RuntimeFrameMetadataOutputViewV1*` that stay valid only until the sink
returns — the sink performs the single copy (or references recognized storage);
a refused sink rejects the output. Outputs emitted outside a `process` call on
the same Runtime (from `@init` or script threads) are independent, even if
another Runtime is processing on the calling thread. They go to the output
view sink when one is set (again a single copy, no owned intermediate, with the
same optional metadata pointer), otherwise as owned `RuntimeOutput`s to the
output consumer. Log callbacks receive UTF-8
text and may arrive from script threads; hosts marshal to their UI
thread. The generated script's `cout`/`cerr` keep one buffer per thread
behind a recursive mutex (never `thread_local`, so hot reload still
unloads the library): `endl`, `std::flush` and the stream's `flush()` method drain only the calling
thread's buffer,
so one line from one thread is one message, and the end-of-invocation
flush drains every thread's buffer as its own message — text a joined
worker wrote without `endl` is delivered there, other threads' entries
are dropped, and the calling thread's entry (with its format flags,
such as `std::hex`) persists. The callback pair behind the log streams,
`checkpoint` and exception reporting is read and written together under
a mutex, and the host callback runs after the text is taken out under
the lock. Optional factories change storage, never semantics: the image
snapshot factory copies callback images (releasing any image lease
immediately), the sample storage factory supplies one-copy shared
blocks for range/point-cloud arrays and a refused block rejects that
output with no fallback. Without a snapshot factory an image lease
keeps the generated library mapped until the consumer drops the last
reference to the image storage.

The private loader (`src/engine/runtime/library_loader.cpp`, a port of
Playground `DynamicLibraryLoader` without Qt) reserves each canonical
library path and native mapping exclusively process-wide (including path aliases
that the OS resolves to the same mapping). A duplicate load fails with an
"already active" error, and a failed load releases its own reservation. Native
open and close are serialized with occupancy updates so a recycled handle cannot
collide with a previous mapping's reservation. The loader
prepends existing dependency directories to `PATH` under a lock on
every platform, and on Windows registers them persistently with
`AddDllDirectory` (with `SetDefaultDllDirectories` configured once).
The `PATH` change is process-wide and stays after the library is unloaded.
Library loading does not need it: Windows resolves dependencies through the
registered directories, and `dlopen` does not read `PATH`. It is there for
script libraries that start helper programs or call `SearchPath`. A host that
must keep its own environment runs scripts in a separate process.
Mapping is `dlopen`/`dlsym`/`dlclose` (`RTLD_LAZY|RTLD_LOCAL`) on
POSIX and plain `LoadLibraryW` (the process search order, as QLibrary)
plus `GetProcAddress`/`FreeLibrary` on Windows, with UTF-8 to wide path
conversion in both directions (never the ANSI code page). See `docs/provenance.md` for the recorded
deviations (error texts are the OS loader's, not QLibrary's).

`BuilderEngineRuntimeTests` builds real generated libraries through `buildScript`
and hand-written fixtures through the same toolchain path, then
exercises the cases above plus a direct `isCompatible` table (the
>= 1 branches are unreachable through a real load while the runtime
itself is 0.x); toolchain-dependent cases skip with a printed reason,
pure value/validation cases always run.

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
- The code surface carries the shared `Ui.VerticalScrollBar` as the
  Flickable's vertical scrollbar (`codeEditorVerticalScrollBar`, also exposed
  as `verticalScrollBar`), and reserves a constant right gutter up front
  (`scrollBarGutter`, `SPACE_CONTENT` + `SPACE_TIGHT` = 16 DIP: the
  12 DIP scrollbar track plus a 4 DIP breathing gap from the text,
  applied as the `TextEdit` `rightPadding`) whether the bar is shown or
  hidden, so entering overflow never rewraps text or shifts layout.
  `CodeDocumentBridge.viewportWidth` already subtracts both paddings, so
  the gutter's wrapped continuation lines, the decorations' full-width
  rows and the `TextEdit` wrap width stay synchronized. The console in
  `ScriptEditorView` follows the same fixed-gutter invariant: its rows
  reserve the scrollbar track constant (a `SPACE_CONTENT` right inset
  plus the bar's width) instead of toggling width on scrollbar
  visibility, and the console `ListView` viewport fills its pane flush
  (like the code editor's Flickable) so both `Ui.VerticalScrollBar`s
  share the same 4 DIP top/bottom padding from their pane edges and the
  same 4 DIP right padding; its `SPACE_ROW` Flickable content margins
  keep the 8 DIP text inset, and the scrollbar's own bottom padding
  plus the card border keep the thumb clear of the console card's
  rounded corners.
- The host mount gives Tab and Backtab to the QML focus item first
  (`QQuickWidget`, editor-first Tab routing): because `QQuickWidget`
  consumes Tab/Backtab in `QWidget::event` for focus traversal instead of
  delivering the key, the host forwards them to the QQuick window while
  the code surface has active focus (see [Host mounting](#host-mounting-qquickwidget)).

The editor imports `Playground.UI 1.0` and takes colors and fonts from
`Ui.Theme`, but it never links the SDK. The host composition (Playground, the
Workbench, or the tests) links `Playground::UIQml` once and owns the single
static `Playground.UI` plugin and theme authority.

| Test | Checks |
| --- | --- |
| `BuilderEngineBridgeTests` | Typing, deletion, paste, IME preedit and commit (Hangul, a surrogate pair, a combining mark), external edits, undo/redo, document switching, hanging indent and gutter mapping, narrow viewports |
| `BuilderEngineWorkCounterTests` | Per-keystroke and per-command work at 1k and 10k lines, counted on editor-owned counters and the view's `QTextDocument`: blocks reported changed to the `TextEdit`, hanging-indent blocks recomputed, highlighted blocks, UTF-16 units forwarded, decoration lines examined (marker classification and occurrence scanning, per keystroke and per caret move), completion-assistance rows examined (none with the popup closed, the constant local catalog with the `'@'` popup open), resyncs and full reloads. Counts must match across sizes and stay within the touched or visible lines. Qt scene-graph glyph-node counts are logged only, because they depend on the font atlas and the render loop. No wall-clock or memory thresholds |
| `BuilderEngineThemeAuthorityTests` | Two QML engines resolve the same `Ui.Theme` revision; a palette change reaches both editors; the toolbar icons resolve from the SDK |
| `BuilderEngineLanguagePresentationTests` | Real-clangd diagnostics (UTF-16 ranges after Korean/emoji, wave underline, error line and gutter color), semantic tokens, stale-revision dropping, invalidation clearing, hover/completion request signals, visible-only decorations, live palette recolor, severity underline colors over unchanged syntax colors, member-access and directive keys, clangd-crash restart recovery (resync without an edit, old-service results dropped, attempt limit, no retry when clangd is missing, destruction during a pending restart), and off-GUI-thread teardown with in-flight requests |
| `BuilderEngineAssistPresentationTests` | Completion popup (catalog/language filtering, navigation, Tab common-prefix growth then commit, Enter commit with caret inside `()` and a signature request, `'@'` marker commit as one undo, directive commit plus Tab expansion inside `()`, fuzzy typed-prefix deletion, stale/unfocused results not shown, hidden with Enter back in the editor once nothing matches, mouse click commit, Backtab hide-then-outdent, shared surface/radius/font parity with tight tooltip height, popup clamping inside a short editor, and symbol priority over a long eliding template annotation), signature overlay (label matching, bold active parameter, comma boundary, `)` hides), hover tooltips (error and warning diagnostics, built-in `'@'`/call help, clangd hover, 2 s keyboard lockout), completion palette roles, and teardown with an open popup/pending request. Real clangd where the client is involved; a missing clangd fails |
| `BuilderEngineBridgeAttachedTests` | Host-owned documents in the bridge: slot APIs ignored while attached, `coreEdited` exactly once per change (typing, commands, undo/redo, completion commit, pending expansion, directive move, external edit) and never for projection-only work, `currentDocumentChanged` on attach/detach/switch, per-document selection and diagnostics, build diagnostics merged with language diagnostics and cleared by a text change or a stale revision, `revealLine` clamping, host-edit sync only on revision change, and the language client following attach switches |
| `BuilderEngineScriptEditorModelTests` | The script editor model over the bridge: initial untitled document, new/select/remove (final document refused), typing and undo reaching the workspace, per-document selection restore, host `replaceText` re-projection, removal attaching the neighbor before destroying the old document, save status, `documentsChanged` only on list changes, open/save with temp files, `saveAsRequested` for untitled documents, the bounded console (one insertion per build result, no reset), click-to-source reveal, and parameter clamping. Build slots skip without a detected compiler |
| `BuilderEngineBuildClientTests` | Real-toolchain builds through `BuildClient` and the model: success marks the document built and fills parameters, failure yields line-numbered console lines and compiler diagnostics on the bridge with `canBuild` restored, an edit during the build makes the result stale (no build-state change, no diagnostics), saving unchanged source while building still applies the result, cancel reports `Cancelled`, mid-build destruction returns promptly and delivers nothing afterwards, and `start` is refused while building or without an environment |
| `BuilderEngineScriptEditorViewTests` | The `ScriptEditorView` composition loaded offscreen: model/bridge binding and typing reaching the workspace, toolbar states (build enablement, load-toggle glyph/tooltip, limits and load requests), the document combo (`*` marker, activation switching, delete enablement), page tabs in the integrated header row with the right-aligned execution toolbar (no overlap at the 380 DIP minimum width, half-pill flush on the full-width header rule), the surface frame radius token with the outer `SPACE_CONTENT` inset and the flush inner border clearing the rounded corners (rendered corner pixels on both pages and with the console open, also at double scale in the Hidpi entry), the status bar (caret Ln/Col, save status, clangd state through the bridge's `languageState`), save/open `errorOccurred` reporting, the console as a separate rounded card below the editor frame under the outer splitter (collapsed zero-gap full-height editor card, first-build reveal at about 132 px, transparent header inheriting the card surface with title/Clear/Close, theme-role row colors in the caption mono face with wrapped long lines, page-switch preservation, Clear and Close behavior, double-click reveal returning to Code Editor and focusing the editor), the parameters grid (bool CheckBox toggle intent, numeric field and slider synchronization, clamping, decimal steps) over a real build, live theme changes for the view frame and the parameter slider, and the fixed scrollbar gutters (the code editor's constant `rightPadding` and the console rows' constant text width before and after overflow, both vertical scrollbars hidden when their content fits and shown when it overflows, and the editor frame's and console card's outer corners staying on the sentinel backdrop with both scrollbars visible and scrolled to the bottom, also at double scale in the Hidpi entry). Build slots skip without a detected compiler |
| `BuilderEngineScriptEditorViewTestsHidpi` | The same binary's frame-corner slots under `QT_SCALE_FACTOR=2` (set before `QApplication` through the ctest ENVIRONMENT): the editor frame's and console card's outer corner pixels stay on the sentinel backdrop at the doubled pixel size, including with both fixed-gutter scrollbars visible and scrolled to the bottom |
| `BuilderEngineMountTests` | The `QQuickWidget` mount proof in a Widgets host (`QApplication`, design system installed by the host, `QMainWindow` + `QMdiArea` subwindows in `SizeRootObjectToView` mode, host `QAction` shortcuts): focus delegation on show/click and sibling round-trip keeping caret/selection, editor-first Tab/Backtab with the host forwarding shim, Tab walking the QML controls to the chain end at the editor, `ShortcutOverride` routing (editor-owned Ctrl+Z/Y/A/C/V reach the editor; host-only Ctrl+Shift+B and Ctrl+S trigger the host `QAction` while the editor keeps focus), resize on a 10k-line document with no full-load/resync and visible-bounded indent/decoration work, two independent MDI subwindows (documents, undo, console; switching focus; closing one destroys only its view), prompt shutdown destroying the host window during a real build and with a `LanguageClient` attached (no delivery after destruction), live theme recolor of both mounted views, the accessible tree (toolbar buttons by name, `Script views` page tabs, `Script documents` combo, `Script editor` text), and a mounted 100k-line document whose open counters are recorded and whose per-key/caret work stays bounded (no full load/resync). Build and language slots skip without a toolchain/clangd |
| `BuilderEngineMountTestsHidpi` | The same binary's HiDPI slot under `QT_SCALE_FACTOR=2` (set before `QApplication` through the ctest ENVIRONMENT): `grabFramebuffer` is non-empty at the doubled pixel size and logical geometry is unchanged. The slot skips at DPR < 2 in the plain entry |
| `BuilderEngineEditorStaticPluginRegistration` | The test binary has exactly one `Playground.UI` static plugin registration, and the editor archive has no PlaygroundUI symbols |

### Language presentation

`LanguageClient` (`src/editor/LanguageClient.h`, C++ only, not
QML-instantiable) owns one `engine::LanguageService` for one
`CodeDocumentBridge`. The host constructs it with
`LanguageService::Options` minus callbacks (the client installs its own),
attaches it with `CodeDocumentBridge::setLanguageClient`, and calls
`start()`; without a client the QML view works unchanged. The bridge
notifies the client after every edit. Document sync sends the full text
with a service revision mapped monotonically from (document slot, native
revision), coalesced to at most once per event-loop turn and flushed
before any request; switching documents sends the new document.
`onAnalysisInvalidated` clears diagnostics and semantic tokens
immediately. After each published analysis the client requests semantic
tokens after 20 ms and applies diagnostics and tokens to the highlighter
after a 150 ms render debounce (the legacy cadence), rehighlighting only
blocks whose ranges changed. Completion, signature-help and hover
requests are exposed as C++ APIs whose results arrive through GUI-thread
signals (`completionReady`, `signatureHelpReady`, `hoverReady` as
variant maps); the bridge re-emits them for the QML presentation
described under [Completion, signature help and hover](#completion-signature-help-and-hover).

Threading: a dedicated worker thread per service generation owns the
service — `start()` (which blocks on clangd `initialize`), every
`setDocument` (so the document builder never runs on the GUI thread),
every request and the destructor run there. The GUI thread never blocks
on clangd. Service callbacks arrive on the service's internal thread and
are marshaled with
`QMetaObject::invokeMethod(<client context>, ..., Qt::QueuedConnection)`,
so nothing is delivered after the client is destroyed. The client
destructor signals the worker to destroy the service and detaches from
the thread, returning promptly; the service is destroyed on the worker
thread. Every delivered result is dropped unless its service revision is
the current mapped revision for the bridge's current document slot;
byte ranges convert through the native document (`byteToUtf16`).

Crash recovery: the client restarts the service itself when clangd dies
after reaching Ready. The state stays `Failed` with a detail announcing
the scheduled restart, then goes through `Starting` to `Ready`; at most
3 consecutive attempts run, after about 1 s, 2 s and 4 s, and the counter
resets once a service has stayed Ready for 60 s. A start that never
reached Ready (clangd missing, `initialize` failure or timeout) stays
`Failed` without retries; inside a restart sequence such a failure
consumes one attempt. Each attempt uses a fresh Core and worker built
from a fresh copy of the base options; the old generation is retired
exactly like destruction (non-blocking, GUI thread never waits).
Deliveries carry their source Core and are dropped when it is no longer
current, service revisions stay monotonic across restarts, and on the
new Ready the current document is resynchronized even if it did not
change, so diagnostics and tokens return without an edit. Requests made
while the service is down complete as `Unavailable`. Destroying the
client cancels a pending restart.

Presentation follows the legacy editor: a wave underline over each
diagnostic range in its severity color (a `QSyntaxHighlighter` format,
never a document edit) that keeps the syntax and semantic colors of the
text below it, the most severe diagnostic winning where ranges overlap,
plus a soft error-line background and the error color in the gutter for
errors only, semantic tokens overlaid on the lexical
highlighting by the `CppHighlighter` type rules, and `CodeDecorations`
(full-width backgrounds for the visible rows behind the text) for
block-marker regions (native `lineMarkerRegion`, earlier markers win),
the current line (unless read-only), error lines and caret-word
occurrences computed only over the visible lines with the engine
`wordAt`/`wordOccurrences`. The gutter additionally bolds the current
line number and paints marker/error row backgrounds. The bridge keeps a
per-document diagnostics list (UTF-16 ranges, severity, message) with
`diagnosticAt(position)` for tooltips.

The editor palette (`CodePalette`) derives every editor color from
`Ui.Theme` base roles; the view binds the base roles and live theme
changes re-apply without reloading text. Neutral roles map directly;
hue roles use the legacy QCodeEditor colors as light-theme anchors and
are lightened on dark surfaces (surface relative luminance < 0.5).
Semantic tokens use the marker semantic anchors noted below.

| Editor role | Derivation |
| --- | --- |
| Keyword, string, number, preprocessor, function call, namespace/type | Legacy anchors `#1E3A8A`, `#B56917`, `#B45309`, `#097969`, `#2B5B84`, `#115E59` (keyword/function/namespace/preprocessor bold); lightened on dark surfaces |
| Emphasized call | Legacy `#E5007D`, bold; lightened on dark |
| Comment, gutter line number | `secondaryText` |
| Comment directive | Comment color, bold (`CommentDirective::highlightPattern`) |
| Marker 0 accent / line, marker 1 accent / line | `#2563EB` / `#EFF6FF`, `#7C3AED` / `#F5F3FF`; accents lightened on dark, line backgrounds become a dark tint of the accent (`surface` blended 28% toward it). Further marker indices rotate the marker-0 hue |
| Semantic class/type/namespace/enum | `#115E59`, bold; lightened on dark |
| Semantic function/method | `#2B5B84`, bold (emphasized calls use the emphasized color); lightened on dark |
| Semantic enumConstant/macro | `#9F1239`, bold; lightened on dark |
| Completion function/method/constructor | `#2B5B84`; lightened on dark |
| Completion class/struct | `#115E59`; lightened on dark |
| Completion variable/field/property | `#334155`; lightened on dark |
| Completion constant/enum | `#9F1239`; lightened on dark |
| Completion keyword | `#1E3A8A`; lightened on dark |
| Completion annotation | `disabledText` (muted base role; the legacy delegate's `#94A3B8` anchor) |
| Current line | `surface` tinted 55% toward `hover` (fallback `itemHover`) |
| Word occurrence | `selection` at 35% alpha |
| Error line background | `surface` tinted 16% toward `error` |
| Error underline, gutter error number | `error` |
| Warning underline | `warning` |
| Information and hint underline | `secondaryText` |
| Gutter current number | `selectionAccent`, bold |
| Gutter continuation `\|` | `disabledText` |

### Completion, signature help and hover

The QML view presents the three assistance surfaces; every decision is the
engine's. `CodeDocumentBridge` exposes the Qt-free helpers from
`builder/engine/completion.hpp` (`classifyKeystroke`, `explicitCompletion`,
`filterCompletions`, `commonCompletionPrefix`, `completionStillApplies`,
`completionFilterPrefix`, `functionNameBeforeCaret`, `activeParameter`,
`isAtSignatureCommaBoundary`, `signatureMatches`, `splitSignature`,
`isFunctionCallNameAt`, `isFunctionHoverDocumentation`, `wordAt`), the local
catalog, built-in help, commits and the pending Tab expansion, and re-emits
the language client's result signals. QML routes keys and draws; it does not
re-implement these rules. Positions cross the bridge in UTF-16 units.

Completion popup: a local list on the shared `surface`/`border` fill with
the `CONTROL_RADIUS` corner and a `Ui.VerticalScrollBar`, positioned below
the cursor (cursor rectangle + 4 px) or above it when the space below
cannot hold the natural height and the space above is larger, with its
height clamped to the available side and always inside the code editor
viewport (never over the host status bar); resizing the editor while it is
open repositions it. Width follows the row contents clamped to 200..340 px
(and to the viewport minus the scrollbar gutter), with the annotation
contribution capped so one long template signature cannot widen the popup
unboundedly. Rows are at least `CONTROL_HEIGHT` tall and show the insert
text (bold for function/method/constructor kinds, `()` endings and `'@'`
names; colored by kind from the completion palette roles, with emphasized
calls and block markers in their dialect colors) at `FONT_BODY` and the
right-aligned muted annotation at `FONT_COMPACT`. The symbol always has
layout priority: it keeps its full width (or at least 65% of the row's
inner width for a very long symbol) and the annotation takes the remaining
width and elides on the right, behind a constant right gutter reserved for
the scrollbar, so a long annotation can never crush the symbol name out of
view. The selected row is a rounded `selection` pill inset by
`SPACE_TIGHT`, a merely hovered row gets the same pill in `itemHover`
without stealing the keyboard selection, and unselected rows are
transparent so the popup corners stay clean. Up/Down/PageUp/PageDown
navigate (first row selected on every new result set),
Enter/Return/Tab commit, Esc hides, Backtab hides and then outdents, a
mouse click commits the clicked row, and losing focus hides it. Ordinary keystrokes are classified after the `TextEdit` applies them:
`'('` requests argument completion, member access (`.`/`->` suffix) requests
immediately (the client has no debounce, so the engine's immediate action is
a direct request after a document-sync flush), other triggers request the
language client, and a result is shown only while the editor has focus and
`completionStillApplies` holds for its request offset. An open popup follows
the word at the caret without waiting for that result: every such keystroke
filters its rows again, and it hides when the word ends, when no row matches
or when a result that applies is empty, so Enter/Tab never commit a row of an
earlier word. The filter prefix is
the text under the caret when the caret moved past the request offset, else
`completionFilterPrefix` of the stored request prefix. `'@'` prefixes show
the local catalog (`mergeCompletions(cppKeywordCompletions(),
script::completions())`, cached in the bridge) only when the language client
is absent or ready (`canShowFallbackCompletions`); without any client,
Ctrl+Space/Alt+Space shows the catalog, with a ready client it requests, and
otherwise it hides. (Deliberate deviation: the legacy Ctrl+Space `'@'`
branch bypassed the initialized check; here the gate above applies to every
`'@'` trigger, per the P4b3 contract.) Tab on an open popup first grows the
common prefix (`commonCompletionPrefix`, at least two visible rows) and only
then commits. Committing runs `Document::cmdCommitCompletion` with the
current filter prefix as the typed prefix; a `requestSignatureHelp` commit
clears the signature cache and requests signature help, and an armed
directive expansion is stored in the bridge and applied by the next Tab at
the unchanged anchor (`cmdApplyExpansion`); any non-Tab key clears it (the
explicit-completion shortcut returns before that clearing, as in the legacy
editor). Per-keystroke work stays bounded: filtering runs over the candidate
list only (`assistRowsExamined` counts those rows; zero with the popup
closed, the constant catalog size per catalog keystroke, independent of
document size).

Signature help: a viewport-width label on the shared `surface` fill with
the shared border and `CONTROL_RADIUS` corner, at the viewport's left edge
directly above the cursor line, its text inset by `SPACE_ROW`/`SPACE_TIGHT`
and its height hugging the wrapped text. It shows only while inside parentheses with a cached
label that `signatureMatches` the `functionNameBeforeCaret`, with the active
parameter bold from `splitSignature` (`activeParameter` commas at depth 1).
Typing `'('` clears the cache and requests, `','` inside parentheses
re-shows and requests, `')'` hides and clears, and the caret paths mirror
the legacy cursor handler (leaving parentheses hides; a comma boundary
re-shows and requests; a word under the caret hides). The popup does not
hide the label: the legacy editor kept the completer popup and the signature
label independent (below vs above the cursor line), and so does this
presentation.

Hover: a local tooltip surface matching the shared Playground tooltip
design (`surface` fill, shared border width, `CONTROL_RADIUS` corner, UI
font at `FONT_BODY`, `SPACE_ROW`/`LAYOUT_COMPACT_INSET` padding; inline
``code`` spans still render monospace) whose height tightly hugs the
wrapped text and which flips above the anchor and clamps inside the code
editor viewport when it would overflow (60 s maximum, hidden on typing,
caret moves and focus loss). Cursor hover fires after 500 ms of caret idle (and never
while the completion popup is open): a diagnostic at the caret first
(the most severe one, as `Error: <message>` in the error-underline color,
`Warning: <message>` in `warningText`, or `Note:`/`Hint:` in the text
color), then the signature comma
boundary, then built-in help from `script::helpHtml` for the word token
(including a preceding `'@'`), then the language-client hover with the
legacy suppression rules (mouse requests are dropped inside the 2 s
keyboard lockout; function names inside call parentheses and function
documentation inside parentheses yield to signature help). Mouse hover over
text follows the same probe after 500 ms of mouse stillness (the legacy
editor relied on Qt's ToolTip event timing; the delay is local here) and is
suppressed by the same lockout. Built-in help HTML and diagnostics render as
rich text; clangd hover text (markdown or plain from the engine) renders
through a documented minimal subset — code fences dropped, inline ``code``
spans as `<tt>`, line breaks preserved, everything else escaped plain text.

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
`noParameterCompletions()`).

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
supplementary-plane cased letters maps surrogates to themselves instead.

`builder::script::CatalogEntry` is an alias for `engine::CompletionCandidate`,
and the script catalog is sorted with the same `engine::sortCompletionsSemantically`.

The BuilderEditor bridge installs `builder::script::dialect().editing` on
every document it creates, so the editor's lifecycle expansion behaves as
before, and `CodeHighlighter` passes that dialect to the tokenizer, coloring
`BlockMarker` spans by marker index (legacy colors for indices 0 and 1) and
`EmphasizedCall` spans with the emphasized-call color. The completion popup,
signature help and hover tooltips are presented as described under
[Completion, signature help and hover](#completion-signature-help-and-hover);
the local catalog and built-in help there are the fixed script catalog:
there are no library-dependent entries.

### Host-owned documents, builds and the script editor model

`CodeDocumentBridge` can present a host-owned `engine::Document` (for
example a `builder::script::ScriptWorkspace` document) instead of its own
slots: `attachDocument` makes it the authority for every API, the slot APIs
are ignored while attached, and `detachDocument` returns to the current
slot. Selections and diagnostics are remembered per `DocumentId` across
switches (`engine::Workspace` ids are unique per process, so the bridge's own
documents and host-owned ones never share an id), `coreEdited` is emitted once after every change made through the
bridge (never for projection-only work), and `currentDocumentChanged` on
attach, detach and slot switch. `syncAttachedDocument` re-projects only
when the host changed the text outside the bridge (the native revision
moved). Build diagnostics are a separate per-document set
(`applyBuildDiagnostics`, accepted only at the built revision) presented
together with the language client's diagnostics in the gutter, decorations,
wave underlines and `diagnosticAt`; a text change of that document clears
them. `revealLine` moves the caret to a logical line for click-to-source.

`BuildClient` (C++ only, like `LanguageClient`) runs one
`script::buildScript` at a time on a worker thread with a cancel token and
marshals `finished` to the GUI thread exactly once per started build, never
after destruction; the destructor cancels and retires the worker through
the shared `WorkerRetirement` helper.

`ScriptEditorModel` owns one `ScriptWorkspace` and one `BuildClient`: it
attaches the workspace's current document to the bridge the QML view sets,
forwards `coreEdited` to `ScriptWorkspace::documentEdited`, and re-syncs on
workspace changes. `ScriptWorkspace::remove()` destroys the document only after
its change handler has returned; the model attaches the newly selected document
there and `forgetDocument`s the removed id, so the bridge never sees a destroyed
document whoever removes it. Builds capture
{document, native version, store revision, source}, log the mapped compiler
lines plus a status line into the bounded console (`ScriptConsoleModel`, a
list model with `kConsoleLimit` rows: one row insertion per build result and
row removals for trimming, never a reset per line),
confirm success through the revision-checked `markBuildSucceeded`, require
a rebuild after failures, apply build diagnostics at the built revision,
and fill `parameters` from the built source. A changed compiler configuration
makes all previously built open documents buildable again; reapplying the
same configuration does not invalidate their builds. A result started before
a configuration change still reaches the host and
console, but does not update the current model's build state, diagnostics, or
parameters. Since workspace and presentation notifications are synchronous,
the editor also checks the live configuration again before applying parameters
or diagnostics. Build admission stays closed during these completion updates and
reopens before the final build state and result notifications. Console lines
reference their build's document for click-to-source
(`revealConsoleLine`). `documentsChanged`
is emitted only when the document list projection, the current index or the
save status changes, not on every keystroke.

`ScriptEditorView` (QML, `Builder.Editor`) composes the model over one
embedded `CodeEditorView`: it binds a host-assigned `model` (creating its own
by default) and sets the model's `bridge` to the embedded editor's bridge, so
editor-first Tab handling inside the code surface is unchanged while the
toolbar stays keyboard-reachable outside it. One rounded surface frame,
inset by `SPACE_CONTENT` inside the view, holds an integrated header row:
the left-aligned page tabs and, at the right end of the same row, the
icon-only execution toolbar (build gated on `canBuild`, the load/unload
state toggle naming the next command, limits at the far right). The
header's 1 px `border` rule spans the full inner width at the bottom of
the row, so the selected tab's 3 px half-pill sits flush on it as with
native `QTabBar` — there is no usage banner, no separate toolbar row and
no second inset frame. The load button uses paired glyphs with hover
preview. Only the model confirms a load or unload, so a refused request
keeps its previous state. The frame radius is `CONTROL_RADIUS`, matching
the native `QFrame#ProcessingEditorSurface` radius; its inner layout sits
flush inside the 1 px border, the header is taller than the corner radius
and the code page keeps the file-bar margins and rule below it, so
children never paint over the corners or the border. The code page carries
the file toolbar (document combo with the `*` modified marker,
new/delete/open/save), the editor, a 22 DIP status bar (caret Ln/Col from the
text caret, `C++`, `saveStatus`, and the clangd state from the bridge's
read-only `languageState`, empty without a client). A root-level vertical
`Ui.SplitView` (`ProcessingEditorSplitter`, inset by `SPACE_CONTENT`) splits
that editor card from a separate rounded console card below it
(`ProcessingConsoleContainer`, the splitter's second pane), so the console
sits outside both pages and switching pages preserves its visibility,
content, scroll and height. The console starts collapsed
(`secondCollapsed`, about the editor card filling the whole inset height
with no handle gap) and reveals about 132 px on the first build (32 DIP
header plus about 100 DIP of log area; drag minima 140/84 DIP). The console
card carries a transparent header (`ProcessingConsoleHeader`, inheriting the
card surface) with the `Console Logs` title, a borderless Clear action that
clears the model console, and a compact Close glyph that collapses the card
again; console rows take their colors from `Ui.Theme` roles by style, use
the caption mono face with long lines wrapped (never elided), auto-scroll on append,
and double-click reveals the referenced line, returns to Code Editor when
invoked from Interactive Parameters, and focuses the editor. The parameters page is a grid over `model.parameters`
with no group title or border: bools are caller-owned `Ui.CheckBox`es
(`toggleIntent` calls `setParameterValue`), numerics pair a label and a
`Ui.NumericField` (int mode at zero decimals) with the module-local
`ParameterSlider` (caller-owned `value`, `valueRequested` on drag/keys,
steps quantized and clamped to the same decimal precision as the field's
Up/Down steps, styled only from theme roles), and
an empty build shows a `secondaryText` hint instead. Save and open failures
are reported through the view's `errorOccurred(title, message)` signal for the
host to present; dialogs themselves stay with the host (`requestOpen`,
`saveAsRequested`). Opening a file already in this editor selects the existing
buffer, including its unsaved edits, rather than creating another independently
savable copy. The lower-level workspace import still creates a fresh document
when a caller explicitly requests one.

### Host mounting (QQuickWidget)

A Widgets host mounts `ScriptEditorView` as a `QQuickWidget` in
`SizeRootObjectToView` mode (one per MDI subwindow is the reference
composition proven by `BuilderEngineMountTests`; the runnable miniature is
`examples/script-editor-host`). The host installs the design system and
links `Playground::UIQml` once, then owns the model, the dialogs and
execution requests. Three focus/keyboard facts are part of the mount
contract, all verified by `BuilderEngineMountTests` offscreen:

- **Initial focus delegates to the code surface.** `ScriptEditorView` is
  a `FocusScope` with `focus: true` chaining to the embedded
  `CodeEditorView` (`focus: true`) and its `TextEdit` (`focus: true`,
  `activeFocusOnTab: true`), so showing/focusing the `QQuickWidget`
  activates the editor; clicking the surface and returning from a sibling
  widget restore it with caret and selection preserved
  (`persistentSelection`).
- **Tab needs one host forwarding rule.** `QQuickWidget` handles
  Tab/Backtab in `QWidget::event` as focus traversal
  (`focusNextPrevChild` walks the QML tab chain) and never delivers the
  key to the `TextEdit`, whose `Keys` handler indents/outdents. The host
  therefore forwards Tab/Backtab to the QQuick window while the code
  surface is the active focus item (a 15-line `event()` override in both
  `BuilderEngineMountTests` and the example). Outside the code surface the widget's
  traversal runs: Tab walks the QML controls (page tabs, load toggle,
  limits, document combo, new/load/save) and ends
  at the editor; the outer splitter is the editor card's ancestor after
  the editor pane in the chain (and hidden while the console is collapsed),
  so it is not visited on the way to the editor. From inside, Tab/Backtab stay indent/outdent by owner
  decision (editor-first), so keyboard focus does not leave the
  `QQuickWidget` with Tab once the editor is focused - a mouse click or
  a programmatic focus change leaves it. There is no Tab exit from the
  widget to the next sibling; hosts that want a keyboard escape hatch
  (for example Ctrl+Tab) must add one themselves. Offscreen tests cannot
  prove real IME/activation behaviour; see the hand-check list in
  `examples/script-editor-host/README.md`.
- **Shortcuts claim through `ShortcutOverride`.** `QQuickWidget` forwards
  `QEvent::ShortcutOverride` to the QML scene: editor-owned sequences
  (Ctrl+Z, Ctrl+Y, Ctrl+A, Ctrl+C/V, ...) are accepted there and reach
  the editor untouched by host `QAction`s; unaccepted sequences keep
  their host meaning while the editor has focus. Ctrl+S is *not* claimed
  by the editor, so a host save action bound to Ctrl+S fires in the
  mounted view - hosts wire it to `ScriptEditorModel::saveCurrent`
  (with the save dialog on `saveAsRequested`).

Lifecycle follows the subwindow/widget: each subwindow carries its own
view, model, documents, undo history and console; closing it destroys
only its view. Destroying the host window during a running build or
with a `LanguageClient` attached returns promptly (the build/language
workers cancel and retire, joining at application exit) and nothing is
delivered after destruction. The editor text is exposed to assistive
technology as an `EditableText` named “Script editor” carrying the
document text; toolbar buttons take their accessible names from their
tooltips, the page tabs from the `Script views` tab list.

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
