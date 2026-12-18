# Provenance

BuilderEngine started as a fresh repository without imported history
(owner decision on Minu-Park/Playground#1053, P1). Instead of carrying the
history of its sources, each imported file records the exact source commit
below. Use those commits to trace a line back to its original history.

## Imported sources

| Destination | Source repository | Source commit | Notes |
| --- | --- | --- | --- |
| `legacy/CodeEditor/` | `Minu-Park/CodeEditor` | `dcca47b7d5403e6927a362833659d2b468011e32` (v0.2.1, 2026-12-16) | Verbatim `git archive` of `CMakeLists.txt`, `README.md`, `RELEASE_NOTE.md`, `src/`, `tests/`. Reference and regression baseline only. |
| `src/engine/platform/library_registry.cpp` | `Minu-Park/CodeEditor` `src/CodeEditor/LibraryRegistry.cpp` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed (QObject signals became `LibraryRegistry::setChangeHandler` plus `revision()`). INI keys renamed to the BuilderEngine keys in the pre-integration cleanup (the legacy CodeEditor keys are neither read nor migrated). |
| `src/engine/include/builder/engine/toolchain.hpp` (registry declarations) | `Minu-Park/CodeEditor` `src/CodeEditor/LibraryRegistry.h` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed (public types are Qt-free std values). |
| `src/engine/include/builder/engine/toolchain.hpp` (`ToolPaths`) | `Minu-Park/CodeEditor` `src/CodeEditor/ToolPaths.h` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed (hosts pass `ToolPaths` explicitly instead of `QCoreApplication` dynamic properties). |
| `src/engine/platform/build.cpp` | `Minu-Park/CodeEditor` `src/CodeEditor/BuildService.cpp` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed (the owned `QProcess` became `compile()` over `runProcess`). |
| `src/engine/include/builder/engine/toolchain.hpp` (build declarations) | `Minu-Park/CodeEditor` `src/CodeEditor/BuildService.h` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed. |
| `src/engine/platform/toolchain_windows.cpp` | `Minu-Park/CodeEditor` `src/CodeEditor/WindowsToolchain.cpp` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed (tool choices come from `ToolPaths`; the vswhere probe runs through `runProcess`). |
| `src/engine/include/builder/engine/toolchain.hpp` (Windows toolchain declarations) | `Minu-Park/CodeEditor` `src/CodeEditor/WindowsToolchain.h` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt Core kept behind the platform layer; singleton/app-properties removed. |
| `src/engine/platform/language_service.cpp` | `Minu-Park/CodeEditor` `src/CodeEditor/ClangdLanguageService.cpp` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; Qt JSON kept inside the platform layer, std types at the boundary. The owned `QProcess` became the private `LspSession`, the 20 ms semantic-token `QTimer` and all debounce were dropped (the editor debounces), and callbacks replace signals. `compile_flags.txt` now comes from the `BuildEnvironment` snapshot plus `extraIncludeDirs`; clangd discovery is `ToolPaths.languageServer`, else PATH (no application-directory probing). |
| `src/engine/include/builder/engine/language.hpp` (service declarations) | `Minu-Park/CodeEditor` `src/CodeEditor/ClangdLanguageService.h` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved as a Qt-free std API. `SourceMapEntry`/`AnalysisDocument` mirror the CE source-map types with UTF-8 byte columns (`wrapperColumnOffset` is the wrapper column of `sourceColumnStart`). |
| `src/engine/include/builder/engine/language.hpp` (result types) | `Minu-Park/CodeEditor` `src/CodeEditor/LanguageService.h` | `dcca47b7d5403e6927a362833659d2b468011e32` | Moved; `DiagnosticItem`/`SemanticToken` and the completion/signature/hover payloads became revision-carrying result structs (`contracts::Diagnostic`, `SemanticToken`, `Completion`, `SignatureHelp`, `Hover`) instead of signal arguments. |

Playground itself is the consumer reference at
`Minu-Park/Playground@42edb7220c7c` (CodeEditor gitlink `dcca47b7`,
GraphicsEngine gitlink `d1d43124`). P1 imported no Playground file. P2c
moves the script language/build core (below); the Script Editor UI stays in
Playground.

## Playground script layer (P2c)

Each file below was ported to Qt-free C++ (std types only; QString,
QRegularExpression and QTextStream replaced by hand-written scanning); the
logic and structure of the original stay recognizable. Equivalence is
checked byte-for-byte by goldens generated from the original PG code
(`tools/script-golden`, `tests/script/golden`).

| Destination | Source file (`Minu-Park/Playground` `42edb7220c7c9b5fbfb60e5acc355193d94e2017`) | Notes |
| --- | --- | --- |
| `src/engine/script/parameter_parser.cpp`, `Parameter` in `src/engine/include/builder/script/language.hpp` | `src/Script/Compile/ParameterParser.cpp` / `.h` | Ported to Qt-free C++; equivalence checked by goldens. Columns are UTF-8 bytes (PG used UTF-16). |
| `src/engine/script/wrapper_codegen.cpp` | `src/Script/Compile/ScriptWrapperCodegen.cpp` (+ `generateUnifiedSource` in `DynamicProcessingCompiler`) | Ported to Qt-free C++; equivalence checked by goldens. |
| `src/engine/script/wrapper_image_codegen.cpp` | `src/Script/Compile/ScriptWrapperImageCodegen.cpp` | Ported to Qt-free C++; equivalence checked by goldens. Emitted literals unchanged. |
| `src/engine/script/wrapper_geometry_codegen.cpp` | `src/Script/Compile/ScriptWrapperGeometryCodegen.cpp` | Ported to Qt-free C++; equivalence checked by goldens. Emitted literals unchanged. |
| `src/engine/script/wrapper_frame_codegen.cpp` | `src/Script/Compile/ScriptWrapperFrameCodegen.cpp` | Ported to Qt-free C++; equivalence checked by goldens. Emitted literals unchanged. |
| `src/engine/script/wrapper_codegen.hpp` | `src/Script/Compile/ScriptWrapperCodegen.h` | Internal fragment declarations; `QTextStream` became `std::string`. |
| `src/engine/script/build_log.cpp` | `src/Script/Compile/ScriptBuildLog.cpp` / `.h` | Ported to Qt-free C++ (hand-written location/severity scanning); equivalence checked by goldens. |
| `src/engine/script/script_build.cpp` | `src/Script/Compile/DynamicProcessingCompiler.cpp` / `.h` (`prepareUnifiedBuild`, `configurationId`, capability detection) | Ported to Qt-free C++; hosts pass `ToolchainDefaults`/extra include dirs instead of PG build-time defines, and the registry is an argument instead of a singleton. `configurationId` is `environmentFingerprint` salted with the full build identity (originally ABI 7 and the capabilities; both replaced in the pre-integration cleanup). Equivalence checked by goldens. |
| `src/engine/script/script_document.cpp` | `src/Script/Language/ScriptDocument.cpp` / `.h` | Ported to Qt-free C++; equivalence checked by goldens. |
| `src/engine/script/workspace.cpp`, `ScriptWorkspace` in `src/engine/include/builder/script/workspace.hpp` | `src/Script/ScriptDocumentStore.cpp` / `.h` | Ported to Qt-free C++ (P4c1): the QString text copies became native `engine::Document`s (one undo history for editor, host API and agents; `documentEdited` replaces the widget's edit forwarding), `QSaveFile` became a temp-file-plus-rename atomic write over `std::filesystem`, QUuid became a `std::random_device`-seeded generator, and the `stateChanged` signal became a change handler. Message texts, revision rules and neighbor selection are unchanged; the PG store tests are ported to `tests/engine/workspace_tests.cpp`. |
| `Capabilities` in `src/engine/include/builder/script/language.hpp` | `src/Script/Language/PlaygroundEditorCapabilities.h` | Moved as a plain value type. |
| `src/engine/script/script_catalog.cpp` | `src/Script/Language/ScriptEditorCatalog.cpp` / `.h` | Ported to Qt-free C++; the editor `install()` step and QColor values are not engine data (roles replace colors). Equivalence checked by goldens. The CE semantic sort helper lives in the engine (`engine::sortCompletionsSemantically`, P4b below) and is used here. The AI prompt wrapper (`aiPromptText`, with its editor button and clipboard copy) was removed on 2026-12-18 by owner decision on Minu-Park/Playground#1053 because Playground's AI Chat replaces it; `referenceText` is kept for the `processing.reference` API. |
| `src/engine/script/script_analysis.cpp` | `src/Script/Language/ScriptLanguageService.cpp` / `.h` (completion filter, analysis document builder) | The QObject service class is replaced by `engine::LanguageService` plus these adapters; the generated-name filter logic is unchanged. Equivalence checked by goldens. |
| `src/engine/script/script_internal.hpp` | (helper) | Qt behaviour the PG sources relied on (trimming, `toDouble`, stream double formatting), in std form. |
| `document` templates, `kProcessSymbolName` in `src/engine/include/builder/script/language.hpp` / `build.hpp` | `src/Script/Language/PlaygroundScriptProfile.cpp` / `.h`, `ScriptDocument` templates | Profile name and `includeDirs()` have no engine equivalent: hosts pass include directories through `ToolchainDefaults`/extra dirs. Equivalence checked by goldens. |

## Editing dialect and completion assistance (P4b)

| Destination | Source (`Minu-Park/CodeEditor` `QCodeEditor.h`, `dcca47b7`) | Notes |
| --- | --- | --- |
| `src/engine/document/dialect.cpp`, `EditingDialect` in `src/engine/include/builder/engine/dialect.hpp` | `CodeEditorDialect`, `CodeEditorBlockMarker`, `CodeEditorCommentDirective` (lines ~261-345) | Header-only legacy structs became the Qt-free `EditingDialect` with the same lookup semantics; colors became theme-token `role` strings. |
| `src/engine/document/completion.cpp`, declarations in `src/engine/include/builder/engine/completion.hpp` | `completionPriority` / `sortCompletionsSemantically` / `defaultCompletionWords` (~61-148), `FuzzyFilterProxyModel` (~817-893), the `completionsReady` position check (~1047-1090), `keyPressEvent` completion rules (~1608-1888), `expandCommonCompletionPrefix` / `textUnderCursor` (~2304-2391), parentheses/function-name/signature/hover helpers (~2472-2930), occurrence highlighting (~1380-1415) | Ported to Qt-free functions over UTF-8 byte offsets. Qt's case-insensitive compare folds per code point; the legacy fuzzy matcher lower-cases per character. Parity with the legacy editor is checked by `tests/engine/legacy_parity_tests.cpp` (only built with `BUILDER_ENGINE_BUILD_LEGACY`). |
| Dialect commands in `src/engine/document/document.cpp`, dialect token spans in `src/engine/document/tokenizer.cpp` | `expandBlockMarker` (~2169-2211), `insertCompletion` / `moveDirectiveIntoComment` (~2213-2470), highlighter dialect rules (~440-505) | `cmdEnter` marker expansion, `cmdCommitCompletion`, `cmdMoveDirectiveIntoComment` and `cmdApplyExpansion` replace the previous hard-coded `@init`/`@release` handling; tokenizer `BlockMarker`/`EmphasizedCall` spans come from the document dialect. |
| `src/engine/document/unicode_case_tables.inc`, `tools/unicode-case/` | Generated with Qt 6.12.1 (Homebrew `/opt/homebrew`) `QChar::toLower` / `QChar::toCaseFolded` (`char32_t` overloads) | Sorted pair tables for every code point whose simple mapping differs from the input; the generator is a standalone project (see `tools/unicode-case/README.md`) and is not part of the default build. |

## Language presentation (P4b2)

| Destination | Source (`Minu-Park/CodeEditor` `QCodeEditor.h`, `dcca47b7`) | Notes |
| --- | --- | --- |
| `src/editor/LanguageClient.cpp` (diagnostics/semantic delivery, 20 ms token request, 150 ms render debounce, invalidation clearing) | `setLanguageService` handlers (~1012-1173), render-debounce timer (~981-989) | Signals became the Qt-free service callbacks marshaled to the GUI thread by the client; revision mapping and dropping replace the legacy position checks. Completion/signature/hover arrive as variant-map signals for the next stage's UI. |
| `src/editor/CodePalette.cpp` (legacy light-theme anchors) | `CppHighlighter` colors (~363-505) and semantic colors (~568-592) | Colors became derived palette roles (see the table in `docs/architecture.md`); dark surfaces lighten the anchors. |
| `src/editor/CodeHighlighter.cpp` (semantic-token overlay rules, directive pattern) | `CppHighlighter::highlightBlock` semantic overlay (~551-598), directive rules (~492-505) | Same override rules over the native tokenizer spans; only changed blocks rehighlight. |
| `src/editor/CodeDecorations.cpp`, `CodeGutter.cpp` (marker/current/error/occurrence presentation) | `highlightCurrentLine` (~1267-1421), gutter painting (~1423-1495) | ExtraSelections became a painted item behind the text over visible rows only; marker regions come from native `Document::lineMarkerRegion` and occurrences from the engine word helpers over the visible lines. |
| `CodeDocumentBridge` (`.`/`>` routing, queued directive move) | `keyPressEvent` end (~1722-1884) | `.`/`>` ran native `cmdMemberAccess` with the script resolver; after ordinary inserted text the bridge queues `cmdMoveDirectiveIntoComment` once, as the legacy editor ran it at the end of `keyPressEvent`. The member-access correction (which existed only for built-in library types) was removed in the pre-integration cleanup; `.`/`>` are ordinary typing again. |

## Assistance presentation (P4b3)

| Destination | Source (`Minu-Park/CodeEditor` `QCodeEditor.h`, `dcca47b7`) | Notes |
| --- | --- | --- |
| `src/editor/CodeEditorView.qml` (completion popup, signature-help overlay, hover tooltip, key routing) | `CompletionItemDelegate` (~612-815), `setLanguageService` handlers (~1012-1134), `event()` ToolTip handling (~1543-1606), `keyPressEvent` (~1608-1888), `insertCompletion` / `commitCurrentCompletion` / `expandCommonCompletionPrefix` / `showCompleterAtCursor` (~2213-2362), hover/signature helpers (~2578-2930), cursor-hover timer (500 ms), mouse-hover lockout (2 s), tooltip timeout (60 s) | Widgets/QCompleter/QToolTip became local Qt Quick items styled from palette roles. Decisions delegate to the Qt-free engine (`engine/completion.hpp`) through `CodeDocumentBridge` helpers and the `LanguageClient` request APIs; QML only routes keys and presents. The signature label is not hidden by the completion popup (the legacy widgets were independent). Clangd hover markdown renders through a minimal subset (fences dropped, inline code, line breaks); built-in help HTML renders as rich text. |
| `src/editor/CodePalette.cpp` (completion-kind roles) | `CompletionItemDelegate::completionColor` anchors (~771-812) | Kind colors became derived palette roles (function/class/variable/constant/keyword anchors, annotation = `disabledText` muted base role); emphasized/marker names keep their dialect colors. |
| `CodeDocumentBridge` assistance helpers, pending Tab expansion, forwarded client completion/signature/hover signals, `assistRowsExamined` counter | `keyPressEvent` completion branches, `registerExpansion` (~2657-2671), cursor-hover probe (~2682-2740) | One-line delegations to the engine functions above plus `script::completions()`/`helpHtml()`; candidate filtering is counted over the candidate list only. The local catalog was capability-dependent at import; the capabilities and their catalog/help entries were removed in the pre-integration cleanup. |
| `tests/editor/assist_presentation_tests.cpp`, `BuilderEngineWorkCounterTests` extension | Legacy behavior cases in the handlers above | Offscreen `QQuickView` tests port the popup/signature/hover contract; real clangd where the client is involved (a missing clangd fails); the work counter adds closed-popup/catalog assistance rows at 1k/10k lines. |

## Script runtime (P3a)

Ported from Playground at `42edb7220c7c9b5fbfb60e5acc355193d94e2017`
(also Playground `main` `fd3905dc` for these files; recorded on
Minu-Park/Playground#1053). The worker, frame-node and transport code
(`ScriptLiveWorker`, `ScriptFrameNode`, `IsolatedScriptFrameNode`,
`ScriptFramePlaneProtocol`, `ScriptImageTest*`, `ScriptExecutionBudget`,
`ScriptScratch`, `ScriptOutputSupport`) intentionally stays in
Playground: isolation is host policy, and the host worker will link
`BuilderEngine::Runtime` in P3b.

| Destination | Source file (`Minu-Park/Playground` `42edb7220c7c9b5fbfb60e5acc355193d94e2017`) | Notes |
| --- | --- | --- |
| `src/engine/include/builder/script/runtime.hpp`, `src/engine/runtime/runtime.cpp` | `src/Script/Runtime/ScriptRuntime.h` / `.cpp` | Ported to Qt-free C++ in namespace `builder::script` (the `Script` prefix is dropped where the namespace carries it: `Runtime`, `RuntimeInput`, `RuntimeFrame`, ...). QString became UTF-8 `std::string`, QStringList became `std::vector<std::string>`; the log callback takes UTF-8 text. Logic, bounds, messages and callback semantics are unchanged (the `%1` message formats became concatenation with identical text). `ProcessFailureCode` and `processFailureCodeName` (was `ScriptProcessFailure.h`) live in `runtime.hpp`. The generated-wrapper ABI structs keep their exact field order/types; `static_assert`s in the header pin the offsets the wrapper codegen (`wrapper_*codegen.cpp`) depends on. |
| `src/engine/include/builder/script/output_destination.hpp` | `src/Script/ScriptOutputDestination.h` | `OutputDestination`/`OutputKind` with the same validity rules. The 128 bound still counts UTF-16 code units (supplementary-plane code points count 2, so a surrogate pair straddling the limit is rejected), plus the 65536-byte cap enforced on ABI names in the runtime. Deviation: names are `std::string`, so invalid UTF-8 is rejected outright (a QString Playground name could not be invalid UTF-8 either; it was built by `QString::fromUtf8`). Trimming follows the `QChar::isSpace` set; the reserved-name comparison folds ASCII/Latin-1 capitals, which is exact against the ASCII reserved word `Original`. `std::hash<OutputDestination>` replaces `qHash`. The UTF-8 helpers are header-local so the header stays self-contained (the Runtime target does not link the document core that owns `builder/engine/utf.hpp`); they implement the same counting and strict validation the runtime previously applied. |
| `src/engine/include/builder/script/abi.hpp` | `kProcessSymbolName` in BE `builder/script/build.hpp` | Split out so `runtime.hpp` includes no build/language/toolchain header; holds the generated-library export names (`process_frame`, `builder_engine_version`, `builder_engine_build_identity`). The integer script ABI version that stood here originally was removed in the pre-integration cleanup and replaced by the generated `builder/version.hpp` version/build identity plus `builder::script::isCompatible`. |
| generated `builder/version.hpp` (from `cmake/version.hpp.in`) | (new) | Written for BuilderEngine in the pre-integration cleanup: carries the CMake project version and the configure-time build identity (version plus git commit, `-dirty` when dirty) into both the wrapper codegen and the Runtime through this generated header only. |
| `src/engine/runtime/library_loader.{hpp,cpp}` | `src/Script/Runtime/DynamicLibraryLoader.h` / `.cpp` | QLibrary replaced by `dlopen`/`dlsym`/`dlclose` (`RTLD_LAZY\|RTLD_LOCAL`) on POSIX and `LoadLibraryW`/`GetProcAddress`/`FreeLibrary` on Windows (UTF-8 to wide conversion for every path, and wide to UTF-8 for every `std::filesystem` result, never the ANSI code page). Preserved: the process-wide exclusive canonical-path reservation (duplicate loads fail with the same "already active" message; a failed load releases the reservation), serialized `PATH` prepending of existing dependency directories on all platforms, and on Windows the one-time `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS \| LOAD_LIBRARY_SEARCH_USER_DIRS)` plus persistent `AddDllDirectory` registrations. Deviations: load error text is the OS loader's (`dlerror` / `FormatMessage`) instead of QLibrary's `errorString()` wording; the duplicate/failure warnings go to stderr with the same `[DynamicLibraryLoader]` prefix instead of `qWarning()`; canonical keys come from `std::filesystem::canonical`/`weakly_canonical` (case-folded on Windows) and `PATH` de-duplication folds case with `towlower` (Windows) / ASCII (POSIX) instead of QString folding, and cleaned absolute paths may resolve an existing symlinked prefix (`weakly_canonical`). Windows uses plain `LoadLibraryW` like QLibrary, so dependency resolution follows the same process search order: registered user directories after a host supplied dependency directories, the standard order (including `PATH`) before that; a dependency merely sitting next to the library is not searched, as before. |
| (not moved) `ScriptParameterState.h` | `src/Script/ScriptParameterState.h` | The runtime does not need it: it depends on Playground's `ParsedParameter`, whose BE equivalent is `builder::script::Parameter`. Hosts pair an index with a `Parameter` and a value themselves. |

## Code written for BuilderEngine

These files are new code written for this repository. They grew out of the
#1053 feasibility spikes, which were never published; the evidence for those
spikes is recorded in the #1053 comments.

`src/editor/` and `tests/editor/` (P4a) come from the unpublished Spike A
scratch repository at `baa622d` (`spike-a/editor`, `spike-a/tests`,
`spike-a/apps/common/DocGen.h`). Only names changed: the `builder::engine`
namespace, the BuilderEngine targets and the public Engine headers.

| Path | Origin |
| --- | --- |
| `src/contracts/` | New in P1. |
| `src/engine/document/`, `src/engine/include/builder/engine/` | Spike A native document core (revision-checked edits, undo coalescing, native editing commands, UTF-8/UTF-16 mapping, tokenizer). |
| `src/engine/platform/` | Gate 4 platform layer (process groups with cancellation and timeout, clangd JSON-RPC session). |
| `src/engine/script/` | P2c script language/build core, ported from Playground (see the P2c table above). |
| `tools/script-golden/`, `tests/script/` | P2c golden generator and fixtures/goldens recorded from the original PG sources. |
| `tests/engine/` | Spike A core tests and Gate 4 platform tests; script golden/compile tests in `script_tests.cpp`. |
| `tests/policy/`, `tests/consumer/`, `cmake/` | New in P1. |

## Updating legacy sources

`legacy/CodeEditor/` is not edited in place. If a later CodeEditor commit must
be compared, re-import it with `git archive <commit>` and update the commit in
the table above in the same change.
