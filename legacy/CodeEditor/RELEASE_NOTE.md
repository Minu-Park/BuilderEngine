# CodeEditor Release Note

## Unreleased

- Avoid copying completion symbols when filtering and ranking popup suggestions.
- Avoid a second source-line lookup per clangd highlighting token while retaining diagnostic positions.
- Avoid rescanning unchanged text when moving the caret between occurrences of the same identifier.
- Retain the verbose QtTest report in the CTest build tree.
- Derive the wrapped-block test width from the editor font so the wrap check holds under any offscreen font database.

## v0.2.1 (2026-11-13)

- Use `Q_OS_MACOS` for macOS library detection to avoid deprecated-macro warnings with Qt 6.12.

- Consumers can configure compiler, language-server and app-local Windows SDK locations through `CodeEditor/ToolPaths.h`; tool discovery no longer assumes a consumer directory layout.
- Document `WindowsToolchain::detect()` as the supported Windows query for MSVC and Windows SDK availability, so consumers report the same state the compile service uses.
- Add `CodeEditorTools::Paths::toolchainInstallHint`. The missing-toolchain compile error ends with this consumer guidance instead of assuming that a setup program installs the SDK; without a hint it shows the Microsoft download link.

## v0.2.0 (2026-10-08)

- Remove the opt-in `CodeEditor::PlaygroundAdapter` target and the `CODEEDITOR_BUILD_PLAYGROUND_ADAPTER` option. Script wrapper generation, script runtime, catalogs, and script documents now belong to the consumer.
- Add `CodeEditorDialect` and `QCodeEditor::setDialect()`. A consumer injects block markers, emphasized calls, and comment directives; without a dialect the editor is a plain C++ editor.
- Lifecycle markers, helper-call colors, and the slider directive are no longer built in. Consumers supply them through the dialect and their completion catalog.
- Compiled library and MSVC batch names follow the source file base name instead of a fixed `dynamic_filter` name.

## 0.1.1

- Keep the generated Frame, Range, and PointCloud API complete for every script session. Completion and analysis no longer guess 2D vs 3D from the active input.
- Own Script Editor completions, hover HTML, and copied AI prompt text in one catalog so they match the generated wrappers, including `get()`, `checkpoint()`, and `Image::toMat()`.
- Remove leftover clangd filtering of `surface`, unused `supports3D` compile/language-service plumbing, and the script `Surface` API. Triangle meshes stay on GraphicsFrame for display; Script ABI v4 exposes Image, Range, PointCloud, and Frame only.

## 0.1.0

- Replace legacy depth/disparity/profile helpers with the versioned Frame/Range/PointCloud 3D contract, per-channel validity masks, calibrated Z output, and synchronous range-output copies.
- Keep generated Range and PointCloud wrappers self-contained and compile-checked, including deep-owned mutable Range copies, mask access, owned channel matrices, and uniform pitch metadata.
- Keep neutral `show(Range)` and `show(PointCloud)` definitions link-safe when a script is compiled in a 2D session; callbacks still fail closed when no 3D sink is available.
- Script ABI v3 now publishes one validated atomic `Frame` snapshot through fixed-width neutral views. `Frame` owns image, range, point-cloud, and surface composition with chainable setters; named outputs carry the complete frame.
- Detect optional adapters from standard headers in any validated registry entry, so custom library IDs and display names remain valid.
- Remove generated OpenCV/PCL preprocessor gates; adapter declarations are emitted directly from validated capabilities.
- Rename the generic script profile from `OpenCV Script` to `C++ Script`.

- Highlight `@init` and `@release` lifecycle blocks with blue/violet line backgrounds and marker colors distinct from helper functions.
- Add a reusable Qt C++ editor widget with gutter, wrap, soft tabs, completion, hover/signature overlays, and diagnostic decoration.
- Keep fallback completions and built-in hover HTML on a consumer catalog/provider boundary.
- Expose `CodeEditorLanguageService` as the optional analysis backend without bundling a compiler or language server.
- Report Qt discovery, library, and test-target state through `[CodeEditor]` configure messages.
- Own the library registry, clangd process, and C++ shared-library compile service. Consumers still supply wrapper source and load the resulting library.
- Add the opt-in `CodeEditor::PlaygroundAdapter` target for Playground document, wrapper, catalog, language-service, and dynamic-library integration while keeping the core editor API consumer-neutral.
- Add `PlaygroundScriptProfile` and neutral `ScriptRuntime` ownership for generated-DLL lifecycle and ABI output payloads; hosts translate the runtime contract into their own processing pipeline.
- Keep the optional adapter's wrapper, document, language-service, and generated-library lifecycle tests in this repository so standalone validation covers every module-owned target.
- Read only the canonical `CodeEditor/Libraries` registry namespace and resolve clangd from the current packaged or direct-build layout without predecessor-layout fallbacks.
- Keep an empty registry settings path process-local instead of sharing a temporary INI file across consumers.
- Fix the GNU/Clang compile plan to pass `-std=c++20` instead of the MSVC-style `/std:c++20` spelling, and de-duplicate include directories merged from the environment and the request.
- Report asynchronous compiler start failures through the normal compile-finished signal so consumers do not remain in a pending build state.
