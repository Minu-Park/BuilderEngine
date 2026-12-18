#pragma once

// Generated-source fragments for the script wrapper (ABI v7). These append
// consecutive segments of the generated source in ABI order; they do not
// flush or touch source maps. The unified source generator owns user-line
// placement.

#include <string>

namespace playground::script::codegen {

void emitImageTypes(std::string& out);
void emitGeometryTypes(std::string& out);
void emitFrameAndOutputs(std::string& out);

} // namespace playground::script::codegen
