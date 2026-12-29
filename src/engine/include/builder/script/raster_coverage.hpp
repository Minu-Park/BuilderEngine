#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace builder::script {

#include "builder/script/raster_coverage_abi.inc"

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

} // namespace builder::script
