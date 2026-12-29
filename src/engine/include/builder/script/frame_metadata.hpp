#pragma once

#include "builder/script/range_geometry_abi.hpp"
#include "builder/script/raster_coverage.hpp"

namespace builder::script {

struct RuntimeOriginalInputViewV1;
struct RuntimeRangeView;
struct RuntimePointCloudView;
struct RuntimeImageResourceView;
struct RuntimeFrameView;
struct RuntimeOutputDestinationView;

#include "builder/script/frame_metadata.inc"

/** Optional generated-library process export carrying frame metadata input. */
inline constexpr const char* kProcessWithMetadataV1SymbolName = "process_frame_with_metadata_v1";
/** Optional generated-library setter for the single metadata-aware output event. */
inline constexpr const char* kSetFrameMetadataOutputCallbackV1SymbolName = "set_script_frame_metadata_output_callback_v1";

/**
 * @brief Same positional input as process_frame_with_sources_v1 with a composed metadata view.
 * @note The selected Range keeps its own native mode, unit, Z calibration and
 *       samples; the optional rangeGeometry companion supplies the matching
 *       XY geometry. The optional rasterCoverage companion carries validated
 *       reports for selected input image IDs.
 */
using RuntimeProcessFrameWithMetadataV1 = std::int32_t (*)(
    const unsigned char* imgData, std::int32_t width, std::int32_t height,
    std::int32_t channels, std::int32_t step,
    std::int32_t pixelFormat, std::int32_t bitsPerPixel, std::int32_t sourceFormat,
    const RuntimeRangeView* rangeView, const RuntimePointCloudView* pointCloudView,
    const RuntimeImageResourceView* images, std::int32_t imageCount,
    const double* params, std::int32_t paramCount,
    const RuntimeFrameMetadataInputViewV1* metadataInput);

/**
 * @brief One metadata companion per existing frame output event.
 * @note The callback is called instead of the legacy frame output callback
 *       when installed, never in addition. The companion is null when the
 *       output has neither Range geometry nor raster coverage. Pointers are
 *       borrowed for the synchronous callback only; the geometry is a value
 *       record and raster coverage carries validated selected-image reports.
 */
using RuntimeFrameMetadataOutputCallbackV1 = void (*)(
    const RuntimeOutputDestinationView* destination, const RuntimeFrameView* frame,
    const RuntimeFrameMetadataOutputViewV1* metadata,
    std::uint64_t imageLeaseId, void* userData);

using RuntimeSetFrameMetadataOutputCallbackV1 = void (*)(
    RuntimeFrameMetadataOutputCallbackV1 callback, void* userData);

} // namespace builder::script
