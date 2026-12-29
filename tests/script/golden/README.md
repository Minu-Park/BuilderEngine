# Script goldens

These files record the expected outputs of the script layer. `tests/engine/script_tests.cpp`
compares the implementation byte-for-byte against every file here.

- Fixtures live in `tests/script/fixtures/` (scripts, compiler logs, and the
  BOM/CRLF document-load sample).
- `tests/script/host/` holds the small host profile used by the script and
  runtime tests, the installed-consumer test and the editor example.

## Intentional differences and normalization

- The generated library carries only BuilderEngine's language helpers and the
  host profile hooks: standard headers, `<coroutine>` when there is a
  lifecycle, host prelude, hoisted includes, log callback, checkpoint, log
  stream and stream aliases, script, then the exported entry points. There is
  no script data model in the wrapper.
- The exported `builder_engine_version` / `builder_engine_build_identity`
  literals change with the configure-time git state, so the goldens record
  `<version>` / `<identity>` placeholders and `BuilderEngineScriptTests`
  normalizes the generated text before comparing.
- `#line` directives around generated `@interactive` parameter declarations
  are a BuilderEngine fix (parameter-line compiler errors map to the script
  line). `BuilderEngineScriptTests` verifies each directive's number, removes
  exactly those lines and shifts the source map back before comparing the
  `.gen.txt` goldens.
- Only parsed parameter lines are commented out: a line becomes an
  `@interactive` parameter only when its default is a numeric (or bool)
  literal in range; other `@interactive` lines stay ordinary code.
- Lifecycle parameter declarations come before the preamble so preamble code
  can use the parameters; generated defaults round-trip exactly at the
  smallest `%g` precision from 6 to 17, declared `float` parameters stay
  `float`, and a separate `#line` maps parameter errors to the parameter name.
- Thread-safe script logging: `cout`/`cerr` keep one buffer per thread behind
  a recursive mutex, `endl` and `std::flush` drain the calling thread's
  buffer, and the end-of-invocation flush drains every thread's buffer as its
  own message while keeping the calling thread's format state.
- The compiler-log fixtures use generated line numbers around
  `userScriptStartLine=181` for `buildlog-script.txt`; previews after a mapped
  location are renumbered to the script line.

## Formats

- `<fixture>.<combo>.gen.txt` — `generateUnifiedSource` output for the single
  remaining variant (`none`): header lines `userScriptStartLine=`,
  `sourceMap=<count>`, one
  `wrapperLine<TAB>wrapperColumnOffset<TAB>sourceColumnStart<TAB>sourceColumnLength`
  row per script line (columns are UTF-8 bytes), then `---TEXT---` and the
  generated source.
- `parameters.<fixture>.txt` — parameter parser rows:
  `varName<TAB>displayName<TAB>min<TAB>max<TAB>default<TAB>decimals<TAB>isBool<TAB>sourceLine<TAB>variableColumn`
  with doubles at `%.17g` and the variable column in UTF-8 bytes.
- `completions.none.txt` — neutral catalog display rows
  (`insert<TAB>annotation<TAB>kind`), semantically sorted.
- `noParameterCompletions.txt` — calls inserted without placing the caret
  between the parentheses, sorted bytewise.
- `reference.none.txt` — neutral `referenceText` verbatim.
- `help.none.txt` — one `<escaped token><TAB><escaped helpHtml>` line per
  catalog token and scope-stripped name plus a few unknowns. Fields are
  escaped (`\\`, `\t`, `\n`, `\r`) so empty help stays visible.
- `dialect.txt` — dialect data: `marker` rows carry the legacy marker colors
  (the engine role fields are checked against the theme-role constants),
  `emphasized` calls in order, `emphasizedCallColor`, and the directive
  fields. The neutral dialect emphasizes only BuilderEngine's own names;
  hosts add their calls through `HostProfile::emphasizedCalls`.
- `buildlog.<clang|msvc>.<mapped|unknown|raw>.txt` — `mapBuildLog` over
  `fixtures/logs/`, serialized as mapped lines, diagnostics
  (`line<TAB>column<TAB>severity<TAB>message`), and `referencedScriptLine`
  per mapped line. `mapped` uses the column offsets of the `buildlog-script`
  fixture generated source; `unknown` uses same-size all-nullopt offsets;
  `raw` uses none.
- `document.txt` — script document extension/filter values, both neutral
  templates between `<<<`/`>>>` markers, `ensureDefaultExtension` /
  `displayBaseName` cases, and `load` results for the BOM/CRLF fixture, a
  missing relative path, and an empty path. Escaping as in `help.*.txt`.
- `generated-symbols.txt` — `<escaped token><TAB><kept 0/1>` for the neutral
  completion filter; "keep" means the completion filter keeps the name.

Columns are UTF-8 bytes.
