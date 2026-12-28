/**
 * @brief Borrowed geometry companion of the existing selected Range resource.
 *
 * resourceId contains the exact UTF-8 bytes of that Range's resourceId;
 * resourceIdBytes excludes the terminator. No new resource identity is
 * generated here. A companion exists only for a selected Range, and belongs
 * to that particular input invocation or existing synchronous output event.
 * Consumers copy geometry by value if they need to retain its calibration.
 *
 * The selected RuntimeRangeView carries the true native xyCoordinateMode and
 * lengthUnit, including AffinePhysical (3) and Unspecified (3). Its mode, unit,
 * X/Y scales and offsets must match this companion; the unit also governs the
 * existing Z calibration. The companion adds the cross terms, not a substitute
 * unit or diagonal basis. An input or output carrying either of these new
 * codes requires a matching companion and the frame metadata route.
 */
struct RuntimeRangeGeometryResourceViewV1
{
    const char* resourceId = nullptr;
    std::uint32_t resourceIdBytes = 0U;
    std::uint32_t reserved = 0U;
    RuntimeRangeGeometryViewV1 geometry;
};

static_assert(std::is_standard_layout_v<RuntimeRangeGeometryResourceViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRangeGeometryResourceViewV1>);
static_assert(offsetof(RuntimeRangeGeometryResourceViewV1, resourceId) == 0U);
static_assert(offsetof(RuntimeRangeGeometryResourceViewV1, resourceIdBytes) == sizeof(const char*));
static_assert(sizeof(void*) != 8U || offsetof(RuntimeRangeGeometryResourceViewV1, geometry) == 16U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeRangeGeometryResourceViewV1) == 72U);
