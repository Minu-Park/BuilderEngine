# Script equivalence goldens

These files record the expected outputs of the original Playground script
sources, recorded byte-for-byte, except that the `.gen.txt` files hold
BuilderEngine's current generated text (see the intentional differences
below). `tests/engine/script_tests.cpp` compares the Qt-free
BuilderEngine implementation against every file here.

- Source: `Minu-Park/Playground` at `42edb7220c7c9b5fbfb60e5acc355193d94e2017`
  (the PG checkout the port was taken from), plus `Minu-Park/CodeEditor` at
  `dcca47b7d5403e6927a362833659d2b468011e32` for the CE headers and semantic
  completion sort.
- Fixtures live in `tests/script/fixtures/` (scripts, compiler logs, and
  the BOM/CRLF document-load sample).

The original outputs were recorded once and are not regenerated: the
generator was removed (see `docs/provenance.md`), and running it again would
drop the intentional differences below from the `.gen.txt` goldens. After an
intentional wrapper-text change, refresh those files from the test's own
serialized comparable output (`serializeGenerated` over the normalized
generated source).

## Intentional differences checked by the test

- The exported `builder_engine_version` / `builder_engine_build_identity`
  literals change with the configure-time git state, so the goldens record
  `<version>` / `<identity>` placeholders and `BuilderEngineScriptTests` normalizes the
  generated text before comparing.
- `#line` directives around generated `@interactive` parameter declarations
  are a BuilderEngine fix (parameter-line compiler errors map to the script
  line). `BuilderEngineScriptTests` verifies each directive's number, removes exactly
  those lines and shifts the source map back before comparing with the
  `.gen.txt` goldens.
- Payload-safety and `endl` changes in the wrapper library text: the RGB
  byte count survives `PointCloud::clone()`, copies from borrowed padded
  images stop at the readable row extent and zero the tail,
  `Range::isValid()` requires matching channel dimensions (and frames
  carrying an inconsistent range are refused instead of silently dropping
  it), and `DynamicFilterLogEndl` works with any `std::basic_ostream` as
  well as the log streams. These change the generated wrapper text and its
  line numbers, so the `.gen.txt` goldens record BuilderEngine's output.
- Only parsed parameter lines are commented out: a line becomes an
  `@interactive` parameter only when its default is a numeric (or bool)
  literal in range; only those lines are commented out and replaced by the
  generated declaration, while other `@interactive` lines stay in the
  generated source as ordinary code with no slider.
- Lifecycle parameter declarations come before the preamble: with `@init`,
  the generated declarations are emitted before everything before `@init`,
  so preamble code can use the parameters.
- Round-trip defaults: generated parameter defaults round-trip exactly,
  emitted at the smallest `%g` precision from 6 to 17 that parses back to
  the same double.
- Declared `float` parameters: the generated variable is a `float` with a
  `static_cast<float>`, where Playground generated a `double`.
- Thread-safe script logging: `cout`/`cerr` keep one buffer per thread
  behind a recursive mutex (no `thread_local`, so the library still
  unloads), `endl` and `std::flush` flush only the calling thread's buffer, and the
  end-of-invocation flush drains every thread's buffer as its own message
  (dropping other threads' entries, keeping the caller's format state).
  The log callback pair is read and written together under a mutex
  through `_dynamicFilterCurrentLogCallback` /
  `_dynamicFilterSetLogCallback`, used by the log streams, `checkpoint`
  and `_dynamicFilterReportException`. These change the generated wrapper
  text and its line numbers, so the `.gen.txt` goldens record
  BuilderEngine's output.
- Shared view structs: the wrapper embeds `builder/script/runtime_views.inc`
  in `namespace DynamicFilterAbi` and names those structs through
  `DynamicFilter*View` aliases instead of declaring its own copies, and each
  wrapper header closes the unnamed namespace it opens.
- Optional original source input: the separate `process_frame_with_sources_v1`
  export and invocation-scoped `getOriginalComponents()` wrapper add code and
  source-map lines, including generic original capture attributes, without changing the existing `process_frame` signature
  or its typed view layouts. Refresh the generated text and relocate the
  compiler log fixture's user-script lines to the corresponding source lines.
- Affine Range geometry and metadata route: the generated wrapper embeds the
  same `builder/script/range_geometry.inc`, `range_geometry_abi.inc` and
  `frame_metadata.inc` data and native basis operations as the public headers.
  The optional Range geometry value is retained by copy, clone and snapshot,
  attached to the selected Range from the invocation companion, and published
  with the exact output Range ID. The generated library exports
  `process_frame_with_metadata_v1` and
  `set_script_frame_metadata_output_callback_v1`; the existing
  `process_frame_with_sources_v1` and `process_frame` keep their signatures and
  forward to the metadata implementation. The wrapper text moves user-script
  physical lines by 165 from the previous recorded text; hoisted include lines
  are unchanged. The diagnostic input fixtures follow those line numbers
  without changing their expected mapped output.
- Significant bits of images: `Image::significantBits()` /
  `setSignificantBits()`, the field of the image resource view that carries
  them, and the `script_images_carry_significant_bits` export. They add lines
  before the user script, so the line numbers in `fixtures/logs` moved too.

## Formats

- `<fixture>.<combo>.gen.txt` — `generateUnifiedSource` output for the single
  remaining variant (`none`): header lines
  `userScriptStartLine=`, `sourceMap=<count>`, one
  `wrapperLine<TAB>wrapperColumnOffset<TAB>sourceColumnStart<TAB>sourceColumnLength`
  row per script line (columns converted to UTF-8 bytes by the generator),
  then `---TEXT---` and the generated source verbatim (BuilderEngine's
  current wrapper text, including the intentional differences above).
- `parameters.<fixture>.txt` — `ParameterParser::parseCode` rows:
  `varName<TAB>displayName<TAB>min<TAB>max<TAB>default<TAB>decimals<TAB>isBool<TAB>sourceLine<TAB>variableColumn`
  with doubles at `%.17g` and the variable column in UTF-8 bytes.
- `completions.none.txt` — catalog display rows
  (`insert<TAB>annotation<TAB>kind`), semantically sorted by CE.
- `noParameterCompletions.txt` — the PG `QSet` contents, sorted bytewise
  (the PG set is unordered; the BE contract returns the sorted list).
- `reference.none.txt` — `referenceText` verbatim.
- `help.none.txt` — one `<escaped token><TAB><escaped helpHtml>` line per
  token. Tokens are the completion names (call
  and scope stripped), every raw insert text, and a few unknowns. Fields are
  escaped (`\\`, `\t`, `\n`, `\r`) so empty help stays visible.
- `dialect.txt` — PG dialect data without the editor applying colors:
  `marker` rows carry the marker colors as hex (the BE `role` fields are
  the contract constants mapped from those colors, checked in the test),
  then `emphasized` calls in order, `emphasizedCallColor`, and the
  `directive` fields.
- `buildlog.<clang|msvc>.<mapped|unknown|raw>.txt` — `ScriptBuildLog::map`
  over `fixtures/logs/`, serialized as mapped lines, diagnostics
  (`line<TAB>column<TAB>severity<TAB>message`), and `referencedScriptLine`
  per mapped line. `mapped` uses the column offsets of the
  `buildlog-script` fixture generated source; `unknown` uses same-size
  all-nullopt offsets; `raw` uses none. The logged generated line numbers
  are built around `userScriptStartLine=2015` for that fixture.
- `document.txt` — `ScriptDocument` extension/filter values, both templates
  between `<<<`/`>>>` markers, `ensureDefaultExtension`/`displayBaseName`
  cases, and `load` results for the BOM/CRLF fixture, a missing relative
  path, and an empty path. Escaping as in `help.*.txt`.
- `generated-symbols.txt` — `<escaped token><TAB><kept 0/1>` for the PG
  service completion filter (recorded through a probe subclass in the
  generator; the filter verdict is "keep" = not a generated name).

Columns are UTF-8 bytes in these files. PG expresses the parameter/source
-map columns in UTF-16 code units; the generator converts them (only
parameter lines differ, and only before non-ASCII text).
