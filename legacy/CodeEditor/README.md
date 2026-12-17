# CodeEditor

CodeEditor is a standalone Qt 6 C++ editor with optional clangd analysis and shared-library compilation. It does not own a consumer script ABI, script dialect, or pipeline loader; a consumer injects its dialect, catalog, and wrapper source.

## Capabilities

- Line gutter, four-column soft tabs, hanging-indent wrap, and current-line highlighting.
- Fuzzy completion popup with semantic sort of display rows (`insert\tannotation\tkind`).
- `LibraryRegistry` for user-configured include/link/runtime paths.
- `ClangdLanguageService` for completion, signature help, hover, diagnostics, and semantic tokens.
- `CppBuildService` to compile a consumer-written translation unit against the registry.
- Consumer-injected fallback completions and built-in hover HTML.
- Consumer-injected `CodeEditorDialect`: block marker pairs with line backgrounds and closer insertion, emphasized calls, and comment directives with Tab expansion.

The widget remains functionally usable when a consumer theme is not installed.

## Requirements

- CMake 3.21 or newer and a C++17 compiler.
- Qt 6.4 or newer with Widgets.
- Qt Test only when `CODEEDITOR_BUILD_TESTS=ON`.

## Integration

```cmake
add_subdirectory(path/to/CodeEditor CodeEditor-build)
target_link_libraries(consumer PRIVATE CodeEditor::CodeEditor)
```

```cpp
#include "CodeEditor/QCodeEditor.h"
#include "CodeEditor/LibraryRegistry.h"
#include "CodeEditor/ClangdLanguageService.h"
#include "CodeEditor/BuildService.h"

LibraryRegistry::instance()->initialize(settingsFilePath);

QCodeEditor editor;
editor.setDialect(consumerDialect);              // optional script dialect
editor.setCompletionCatalog(consumerCompletions); // dialect keywords and API rows
ClangdLanguageService languageService;
languageService.setDocumentBuilder(/* consumer document/source-map builder */);
languageService.configure(extraIncludeDirs, scratchDir);
editor.setLanguageService(&languageService);
```

Pass an explicit INI path when persistence is required. An empty settings path
keeps the registry and last-browse state process-local and starts empty on each
`initialize()` call.

`CppBuildService` compiles an already-written translation unit. The library is
named after the source file, for example `unit.cpp` becomes `libunit_<ms>.dylib`
or `unit_<ms>.dll`. The consumer loads the library and owns its ABI.

## Validation

Configure `CODEEDITOR_BUILD_TESTS=ON` and run `CodeEditorTests` with the offscreen Qt platform. The tests exercise the dialect hooks with a neutral test dialect and check that the editor stays plain C++ without one. Automated tests do not replace a visible check of popup placement or font rendering.

CTest also stores verbose QtTest output in `Testing/QtTest/CodeEditorTests.txt` under the top-level build directory.

Consumers may call `CodeEditorTools::configure()` from `CodeEditor/ToolPaths.h` on the application thread before creating services. Absolute compiler/language-server paths and an optional Windows SDK package directory are supplied by the consumer; the module does not infer consumer installation layouts.

`Paths::toolchainInstallHint` is optional consumer guidance. When MSVC or a Windows SDK is missing, the compile error lists the missing components and ends with that hint; without one it ends with the neutral Microsoft download link.

On Windows, consumers may call `WindowsToolchain::detect()` from `CodeEditor/WindowsToolchain.h` to report whether the MSVC toolchain and a Windows SDK are available, for example before offering to install them. It uses the same discovery as the compile service and is not cached, so a later build sees a newly installed prerequisite. It runs `vswhere` synchronously with a five-second bound; call it off the GUI thread.
