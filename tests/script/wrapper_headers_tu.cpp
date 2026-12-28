// Compiles the script wrapper headers directly, in generated-source order, so
// an error is reported at its line in the header instead of in the generated
// script. Keep the order in step with src/engine/script/wrapper_codegen.hpp.
#include "script/wrapper/std_headers.hpp"

#include <coroutine>

#include "script/wrapper/log_callback.hpp"
namespace DynamicFilterAbi {
#include "builder/script/runtime_views.inc"
#include "builder/script/range_geometry.inc"
#include "builder/script/range_geometry_abi.inc"
#include "builder/script/raster_coverage_abi.inc"
#include "builder/script/frame_metadata.inc"
}
#include "script/wrapper/frame_views.hpp"
#include "script/wrapper/checkpoint.hpp"
#include "script/wrapper/log_stream.hpp"
#include "script/wrapper/borrow.hpp"
#include "script/wrapper/image.hpp"
#include "script/wrapper/geometry.hpp"
#include "script/wrapper/raster_coverage.hpp"
#include "script/wrapper/frame.hpp"
#include "script/wrapper/lifecycle_task.hpp"

DynamicFilterScriptTask runDynamicFilterScript() { co_return; }

extern "C" {
#include "script/wrapper/exports.hpp"
#include "script/wrapper/lifecycle_entry_points.hpp"
}
