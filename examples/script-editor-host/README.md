# Script editor host example

A minimal Qt Widgets host that mounts the Qt Quick `ScriptEditorView`
(QML module `Builder.Editor`) through `QQuickWidget`, one editor per MDI
subwindow. It exists so the owner can hand-check what offscreen tests
cannot: IME composition, assistive-technology names, true HiDPI rendering
and real MDI focus. The automated mount proof is `BuilderEngineMountTests`
(`tests/editor/mount_tests.cpp`); the host wiring here is the reference
composition described under "Host mounting" in `docs/architecture.md`.

## Build and run

The example is opt-in and not installed. It needs the editor
(`BUILDER_ENGINE_BUILD_EDITOR=ON`, which also resolves Qt Gui/Qml/Quick)
and the PlaygroundUI SDK on `CMAKE_PREFIX_PATH` (the host links
`Playground::UI` once, like the real host and the editor tests).

macOS (from the repository root, adjusting the SDK prefix to where your
PlaygroundUI install lives):

```sh
cmake -S . -B build-editor \
  -DBUILDER_ENGINE_BUILD_EDITOR=ON \
  -DBUILDER_ENGINE_BUILD_EXAMPLES=ON \
  -DCMAKE_PREFIX_PATH="/opt/homebrew;<sdk-prefix>"
cmake --build build-editor --parallel 4
./build-editor/examples/script-editor-host/BuilderEngineScriptEditorHost
```

Windows (x64 developer prompt, Ninja, Qt 6 MSVC kit):

```bat
cmake -S . -B build-editor -G Ninja ^
  -DBUILDER_ENGINE_BUILD_EDITOR=ON ^
  -DBUILDER_ENGINE_BUILD_EXAMPLES=ON ^
  -DCMAKE_PREFIX_PATH="<qt-prefix>;<sdk-prefix>"
cmake --build build-editor --parallel 4
build-editor\examples\script-editor-host\BuilderEngineScriptEditorHost.exe
```

Offscreen smoke (also registered as the `BuilderEngineScriptEditorHostSmoke` ctest):

```sh
QT_QPA_PLATFORM=offscreen ./BuilderEngineScriptEditorHost --smoke
```

`--smoke` opens one editor and quits after the first frames. Toolchain
and clangd detection run on a background thread at startup; the status
bar reports what was found, and a `LanguageClient` is attached to each
editor when clangd is on PATH. `File > New Editor` (Ctrl+N) opens another
subwindow; each subwindow has its own model, documents, undo history and
console. Closing a subwindow destroys its view and model.

## What to check by hand

- **IME composition.** Type Korean (한글) and Japanese text in the code
  surface: the composing (preedit) syllables/kana stay underlined in the
  editor only, nothing reaches the document or the status bar until you
  commit, and the committed text lands at the caret with one undo step.
  Switch between Korean/Japanese and Latin input mid-line; check that
  composition around a selection replaces the selection on commit.
- **Assistive technology.** With VoiceOver (macOS, Cmd+F5) or Narrator
  (Windows, Win+Ctrl+Enter) on, Tab/click through the mounted view and
  listen for: “Copy AI Guide Prompt to Clipboard”, “Build in Script
  Editor”, “Load script”/“Unload script”, “Script execution limits”,
  “New Script”, “Script views” with “Code Editor” / “Interactive
  Parameters” tabs, “Script documents” combo, and the editor itself as
  “Script editor” with its text. Report any control announced by glyph
  name or not at all.
- **HiDPI.** On a 2x (macOS Retina) or 150% (Windows scaling) display,
  confirm the editor text and toolbar icons are sharp, layout does not
  change size, and resizing stays smooth. Compare with
  `QT_SCALE_FACTOR=2` offscreen grab size from `BuilderEngineMountTestsHidpi`.
- **MDI focus.** Open two editors, type in each, and switch subwindows by
  click and by title bar: typing, caret and undo stay in the active
  subwindow only. Close one subwindow while a build is running in it.
- **Tab and shortcuts.** In the code surface, Tab indents (soft 4-column
  stop) and Shift+Tab outdents; focus never leaves the editor by Tab
  (owner decision, editor-first). On a toolbar button, Tab walks the
  QML controls in order and ends at the editor. Ctrl+Z/Ctrl+Y/Ctrl+A/
  Ctrl+C/Ctrl+V act in the editor; Ctrl+Shift+B and Ctrl+S trigger the
  host actions (this example wires Ctrl+S to save the active editor —
  the editor does not claim Ctrl+S). Note the known limitation: once the
  editor has keyboard focus there is no Tab/Backtab exit from the
  `QQuickWidget` (mouse click elsewhere leaves it); report if a keyboard
  escape hatch (for example Ctrl+Tab to the next widget) is wanted.
- **Theme.** Switch the host palette (the real host's theme action) and
  confirm every mounted editor recolors without reloading text.
