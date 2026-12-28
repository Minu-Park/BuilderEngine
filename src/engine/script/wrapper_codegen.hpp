#pragma once

// The C++ library text of the generated script source. It is written as
// ordinary headers in src/engine/script/wrapper/ and embedded at build time
// (cmake/EmbedWrapperHeaders.cmake); the unified source generator appends
// them in the order below and owns user-line placement.
//
// The headers are fragments of one translation unit: each one relies on the
// ones before it, and they carry no include guard because the generated
// source contains their text, not an #include. Their text is also what
// clangd and the compiler see, so a line added to a header moves the
// generated line numbers (see tests/script/golden/README.md).

#include <string_view>

namespace builder::script::codegen::wrapper {

extern const std::string_view std_headers;
extern const std::string_view log_callback;
// builder/script/runtime_views.inc, inside a namespace of its own.
extern const std::string_view runtime_views;
extern const std::string_view range_geometry;
extern const std::string_view range_geometry_abi;
extern const std::string_view raster_coverage_abi;
extern const std::string_view frame_metadata;
extern const std::string_view frame_views;
extern const std::string_view checkpoint;
extern const std::string_view log_stream;
extern const std::string_view borrow;
extern const std::string_view image;
extern const std::string_view geometry;
extern const std::string_view raster_coverage;
extern const std::string_view frame;
// Only with @init/@release.
extern const std::string_view lifecycle_task;
// Inside the generated extern "C" block.
extern const std::string_view exports;
extern const std::string_view lifecycle_entry_points;

} // namespace builder::script::codegen::wrapper
