#pragma once

#include "builder/script/range_geometry.hpp"

namespace builder::script {

struct RuntimeRangeView;
struct RuntimePointCloudView;
struct RuntimeImageResourceView;
struct RuntimeOriginalInputViewV1;
struct RuntimeFrameView;
struct RuntimeOutputDestinationView;

/**
 * @brief Borrowed geometry companion of the existing selected Range resource.
 *
 * resourceId contains the exact UTF-8 bytes of that Range's resourceId;
 * resourceIdBytes excludes the terminator. No new resource identity is
 * generated here. A companion exists only for a selected Range, and belongs
 * to that particular input invocation or existing synchronous output event.
 * Consumers copy geometry by value if they need to retain its calibration.
 */
struct RuntimeRangeGeometryResourceViewV1
{
    const char* resourceId = nullptr;
    std::uint32_t resourceIdBytes = 0U;
    std::uint32_t reserved = 0U;
    RuntimeRangeGeometryViewV1 geometry;
};

/** Existing original sources and the selected Range's separate geometry. */
struct RuntimeFrameGeometryInputViewV1
{
    const RuntimeOriginalInputViewV1* originals = nullptr;
    const RuntimeRangeGeometryResourceViewV1* rangeGeometry = nullptr;
};

static_assert(std::is_standard_layout_v<RuntimeRangeGeometryResourceViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRangeGeometryResourceViewV1>);
static_assert(offsetof(RuntimeRangeGeometryResourceViewV1, resourceId) == 0U);
static_assert(offsetof(RuntimeRangeGeometryResourceViewV1, resourceIdBytes) == sizeof(const char*));
static_assert(sizeof(void*) != 8U || offsetof(RuntimeRangeGeometryResourceViewV1, geometry) == 16U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeRangeGeometryResourceViewV1) == 72U);
static_assert(std::is_standard_layout_v<RuntimeFrameGeometryInputViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeFrameGeometryInputViewV1>);
static_assert(offsetof(RuntimeFrameGeometryInputViewV1, originals) == 0U);
static_assert(offsetof(RuntimeFrameGeometryInputViewV1, rangeGeometry) == sizeof(const void*));
static_assert(sizeof(void*) != 8U || sizeof(RuntimeFrameGeometryInputViewV1) == 16U);

// Data-only signature declarations for coordinated future implementation.
// These names do not establish exported functions or runtime support yet.
inline constexpr const char* kProcessWithGeometryV1SymbolName = "process_frame_with_geometry_v1";
inline constexpr const char* kSetFrameGeometryOutputCallbackV1SymbolName = "set_script_frame_geometry_output_callback_v1";

/**
 * Same positional input as process_frame_with_sources_v1, with a separate
 * companion in place of its final original-input argument. The companion
 * retains the original-input pointer; all input views are borrowed until
 * the call returns. The existing entry points keep their original signatures.
 */
using RuntimeProcessFrameWithGeometryV1 = std::int32_t (*)(
    const unsigned char* imgData, std::int32_t width, std::int32_t height,
    std::int32_t channels, std::int32_t step,
    std::int32_t pixelFormat, std::int32_t bitsPerPixel, std::int32_t sourceFormat,
    const RuntimeRangeView* rangeView, const RuntimePointCloudView* pointCloudView,
    const RuntimeImageResourceView* images, std::int32_t imageCount,
    const double* params, std::int32_t paramCount,
    const RuntimeFrameGeometryInputViewV1* geometryInput);

/**
 * One companion per existing frame output event, not a second event or
 * output lease. The range companion is null if that frame has no Range.
 * All pointers are borrowed for the synchronous callback only. This does
 * not extend the existing original-input-only contract to original output.
 */
using RuntimeFrameGeometryOutputCallbackV1 = void (*)(
    const RuntimeOutputDestinationView* destination, const RuntimeFrameView* frame,
    const RuntimeRangeGeometryResourceViewV1* rangeGeometry,
    std::uint64_t imageLeaseId, void* userData);

using RuntimeSetFrameGeometryOutputCallbackV1 = void (*)(
    RuntimeFrameGeometryOutputCallbackV1 callback, void* userData);

} // namespace builder::script
