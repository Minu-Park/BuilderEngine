#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace builder::script {

/** Explicit measurement coverage of a logical raster cell, not numerical validity. */
enum class RuntimeRasterCoverageStateV1 : std::uint32_t
{
    Unknown = 0U,
    Measured = 1U,
    Unavailable = 2U
};

/** A reported region list (including empty, all Unknown) or explicit complete coverage.
 * Complete has no region entries; a Complete report with a nonempty region list is not a valid V1 value.
 */
enum class RuntimeRasterCoverageKindV1 : std::uint32_t
{
    ReportedRegions = 0U,
    Complete = 1U
};

/** Coordinates are logical pixels of the selected image, not bytes or physical units. */
struct RuntimeRasterCoverageRegionViewV1
{
    std::uint64_t column = 0U;
    std::uint64_t row = 0U;
    std::uint64_t width = 0U;
    std::uint64_t height = 0U;
    RuntimeRasterCoverageStateV1 state = RuntimeRasterCoverageStateV1::Unknown;
    std::uint32_t reserved = 0U;
};

/**
 * Separate data-only coverage companion for one existing image resource.
 * Both UTF-8 IDs are exact existing identities; the byte lengths exclude
 * terminators. The authoritative ID names the original source for an exact
 * alias, or the independently reported standalone/derived image itself.
 *
 * The selected image's existing grid is authoritative. No coverage is
 * inferred from its pixels, dimensions, layout, or numerical values.
 * sourcePartIndex is meaningful only when hasSourcePartIndex is 1; zero
 * is a real ordered part index. Region entries are reported disjoint areas;
 * unreported cells are Unknown. Complete requires regionCount == 0; a
 * Complete report with region entries is not a valid V1 value. Complete
 * means an explicit report, not an assertion that numerical values are valid.
 *
 * All references are borrowed for a future matching invocation/callback.
 * This declaration does not implement an entry, callback, or runtime route.
 */
struct RuntimeRasterCoverageResourceViewV1
{
    const char* imageResourceId = nullptr;
    const char* authorityResourceId = nullptr;
    const RuntimeRasterCoverageRegionViewV1* regions = nullptr;
    std::uint32_t imageResourceIdBytes = 0U;
    std::uint32_t authorityResourceIdBytes = 0U;
    std::uint32_t regionCount = 0U;
    std::uint32_t sourcePartIndex = 0U;
    std::uint32_t hasSourcePartIndex = 0U;
    RuntimeRasterCoverageKindV1 kind = RuntimeRasterCoverageKindV1::ReportedRegions;
};

/** Reports for selected existing image IDs. No entry means no coverage assertion. */
struct RuntimeRasterCoverageInputViewV1
{
    const RuntimeRasterCoverageResourceViewV1* reports = nullptr;
    std::uint32_t reportCount = 0U;
    std::uint32_t reserved = 0U;
};

/** Owned C++ metadata only, with no image storage or borrowed pointers.
 * Complete requires regions.empty(), consistent with the borrowed V1 view.
 */
struct RuntimeRasterCoverageValue
{
    std::string imageResourceId;
    std::string authorityResourceId;
    std::optional<std::uint32_t> sourcePartIndex;
    RuntimeRasterCoverageKindV1 kind = RuntimeRasterCoverageKindV1::ReportedRegions;
    std::vector<RuntimeRasterCoverageRegionViewV1> regions;
};

static_assert(std::is_standard_layout_v<RuntimeRasterCoverageRegionViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRasterCoverageRegionViewV1>);
static_assert(sizeof(RuntimeRasterCoverageRegionViewV1) == 40U);
static_assert(offsetof(RuntimeRasterCoverageRegionViewV1, state) == 32U);
static_assert(std::is_standard_layout_v<RuntimeRasterCoverageResourceViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRasterCoverageResourceViewV1>);
static_assert(offsetof(RuntimeRasterCoverageResourceViewV1, imageResourceId) == 0U);
static_assert(offsetof(RuntimeRasterCoverageResourceViewV1, authorityResourceId) == sizeof(const char*));
static_assert(sizeof(void*) != 8U || offsetof(RuntimeRasterCoverageResourceViewV1, imageResourceIdBytes) == 24U);
static_assert(sizeof(void*) != 8U || offsetof(RuntimeRasterCoverageResourceViewV1, kind) == 44U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeRasterCoverageResourceViewV1) == 48U);
static_assert(std::is_standard_layout_v<RuntimeRasterCoverageInputViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRasterCoverageInputViewV1>);
static_assert(offsetof(RuntimeRasterCoverageInputViewV1, reports) == 0U);
static_assert(offsetof(RuntimeRasterCoverageInputViewV1, reportCount) == sizeof(const void*));
static_assert(sizeof(void*) != 8U || sizeof(RuntimeRasterCoverageInputViewV1) == 16U);

} // namespace builder::script
