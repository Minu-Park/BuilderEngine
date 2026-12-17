#pragma once

// Generated-source fragments for the script wrapper (ABI v7). These append
// consecutive segments of the generated source in ABI order; they do not
// flush or touch source maps. The unified source generator owns user-line
// placement and passes the already determined adapter capabilities.

#include <string>

namespace playground::script::codegen {

void emitImageTypes(std::string& out);
void emitGeometryTypes(std::string& out, bool hasPcl);
void emitFrameAndOutputs(std::string& out, bool hasOpenCv, bool hasPcl);

} // namespace playground::script::codegen
