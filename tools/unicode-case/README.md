# Unicode case-mapping table generator

Generates `src/engine/document/unicode_case_tables.inc`: for every code point
U+0000..U+10FFFF whose Qt simple case mapping differs from the input, a sorted
`(code point, mapped code point)` pair, using the `char32_t` overloads of
Qt's lower-case and case-folded mappings. The document core stays Qt-free and
looks the pairs up by binary search.

This is a standalone project. It is not part of the default BuilderEngine
build and is never added with `add_subdirectory` from the root project.

Generated with Qt 6.12.1 (Homebrew, `/opt/homebrew`). From the repository root:

```sh
cmake -S tools/unicode-case -B /tmp/unicode-case-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/opt/homebrew
cmake --build /tmp/unicode-case-build --parallel 4
/tmp/unicode-case-build/unicode-case-generator src/engine/document/unicode_case_tables.inc
```

On other platforms, point `CMAKE_PREFIX_PATH` at the Qt prefix used to build
and run the generator and adjust the executable path.
