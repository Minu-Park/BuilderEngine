#pragma once

// Generated-library export names shared between the wrapper codegen
// (`builder/script/build.hpp`, `src/engine/script/wrapper_codegen.cpp`) and
// the runtime loader (`builder/script/runtime.hpp`). This header is
// deliberately tiny and dependency-free so the runtime public header never
// pulls in build/language/toolchain declarations. The version and build
// identity values themselves live in the generated `builder/version.hpp`;
// the wrapper emits them as literals under these export names.

namespace builder::script {

// Exported per-invocation entry point name in generated libraries.
inline constexpr const char* kProcessSymbolName = "process_script";

// Exported host interface identity (`const char* ()`).
inline constexpr const char* kInterfaceSymbolName = "builder_script_interface";

// Exported semantic-version entry point (`const char* ()`, "MAJOR.MINOR.PATCH").
inline constexpr const char* kVersionSymbolName = "builder_engine_version";

// Exported full build-identity entry point (`const char* ()`),
// e.g. "0.1.0+g<12-hex>" or the plain version outside a git checkout.
inline constexpr const char* kBuildIdentitySymbolName = "builder_engine_build_identity";

// Exported callback setup entry points.
inline constexpr const char* kLogCallbackSymbolName = "set_script_log_callback";
inline constexpr const char* kHostSymbolName = "set_script_host";
inline constexpr const char* kInitializeSymbolName = "initialize_script";
inline constexpr const char* kReleaseSymbolName = "release_script";

} // namespace builder::script
