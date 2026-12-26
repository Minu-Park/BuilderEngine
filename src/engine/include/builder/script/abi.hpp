#pragma once

// Generated-library export names shared between the wrapper codegen
// (`builder/script/build.hpp`, `src/engine/script/wrapper_codegen.cpp`) and
// the runtime loader (`builder/script/runtime.hpp`). This header is
// deliberately tiny and dependency-free so the runtime public header never
// pulls in build/language/toolchain declarations. The version and build
// identity values themselves live in the generated `builder/version.hpp`;
// the wrapper emits them as literals under these export names.

namespace builder::script {

// Exported per-frame entry point name in generated libraries.
inline constexpr const char* kProcessSymbolName = "process_frame";
// Optional separate ABI entry point; absence means the existing typed input contract only.
inline constexpr const char* kProcessWithSourcesSymbolName = "process_frame_with_sources_v1";

// Exported semantic-version entry point (`const char* ()`, "MAJOR.MINOR.PATCH").
inline constexpr const char* kVersionSymbolName = "builder_engine_version";

// Exported full build-identity entry point (`const char* ()`),
// e.g. "0.1.0+g<12-hex>" or the plain version outside a git checkout.
inline constexpr const char* kBuildIdentitySymbolName = "builder_engine_build_identity";

// Optional export (`std::int32_t ()`). A library that has it writes
// `RuntimeImageResourceView::significantBits` of its output images. The runtime
// reads the field of any other library as 0.
inline constexpr const char* kImageSignificantBitsSymbolName = "script_images_carry_significant_bits";

} // namespace builder::script
