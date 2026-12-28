#pragma once

#include "builder/script/range_geometry_abi.hpp"
#include "builder/script/raster_coverage.hpp"

namespace builder::script {

/**
 * @brief Composed ordinary metadata views for existing selected frame resources.
 * @note Each pointer is independently optional and borrows the existing
 *       metadata authority. The original source table is input-only. The
 *       selected Range retains its native unit and basis; coverage reports
 *       retain their own selected image and authority identities. Absence of
 *       a coverage report is not an explicit Unknown or Complete report.
 *       No new samples, ownership, or resource identities are introduced.
 *       This is a data declaration, not a callable entry or runtime route.
 */
struct RuntimeFrameMetadataInputViewV1
{
    const RuntimeOriginalInputViewV1* originals = nullptr;
    const RuntimeRangeGeometryResourceViewV1* rangeGeometry = nullptr;
    const RuntimeRasterCoverageInputViewV1* rasterCoverage = nullptr;
};

/**
 * @brief Explicit metadata for existing selected output frame resources.
 * @note Originals remain input-only. The existing coverage table shape is
 *       reused as a collection of reports for output's own selected images;
 *       this does not propagate any input report to a derived image. A
 *       newly reported output has its own authority and existing identity.
 *       The pointers borrow existing owned values; absent metadata remains
 *       absent. No new event, lease, callback or runtime route is declared.
 */
struct RuntimeFrameMetadataOutputViewV1
{
    const RuntimeRangeGeometryResourceViewV1* rangeGeometry = nullptr;
    const RuntimeRasterCoverageInputViewV1* rasterCoverage = nullptr;
};

static_assert(std::is_standard_layout_v<RuntimeFrameMetadataInputViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeFrameMetadataInputViewV1>);
static_assert(offsetof(RuntimeFrameMetadataInputViewV1, originals) == 0U);
static_assert(offsetof(RuntimeFrameMetadataInputViewV1, rangeGeometry) == sizeof(const void*));
static_assert(offsetof(RuntimeFrameMetadataInputViewV1, rasterCoverage) == 2U * sizeof(const void*));
static_assert(sizeof(void*) != 8U || sizeof(RuntimeFrameMetadataInputViewV1) == 24U);
static_assert(std::is_standard_layout_v<RuntimeFrameMetadataOutputViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeFrameMetadataOutputViewV1>);
static_assert(offsetof(RuntimeFrameMetadataOutputViewV1, rangeGeometry) == 0U);
static_assert(offsetof(RuntimeFrameMetadataOutputViewV1, rasterCoverage) == sizeof(const void*));
static_assert(sizeof(void*) != 8U || sizeof(RuntimeFrameMetadataOutputViewV1) == 16U);

} // namespace builder::script
