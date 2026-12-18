#pragma once

// Script ABI constants shared between the wrapper codegen
// (`builder/script/build.hpp`, `src/engine/script/wrapper_codegen.cpp`) and
// the runtime loader (`builder/script/runtime.hpp`). This header is
// deliberately tiny and dependency-free so the runtime public header never
// pulls in build/language/toolchain declarations.
//
// The generated wrapper emits these values as literals (the ABI version
// function returns 7 and the per-frame entry point is `process_frame`);
// keep the literals and these constants in sync. `runtime_tests` verifies
// a freshly generated library against both.

namespace builder::script {

// Exact generated-library ABI version accepted by the runtime.
inline constexpr int kScriptAbiVersion = 7;

// Exported per-frame entry point name in generated libraries.
inline constexpr const char* kProcessSymbolName = "process_frame";

} // namespace builder::script
