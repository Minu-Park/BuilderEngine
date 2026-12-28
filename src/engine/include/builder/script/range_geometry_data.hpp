#pragma once

#include "builder/script/range_geometry_abi.hpp"
#include "builder/script/runtime.hpp"

#include <limits>
#include <optional>
#include <string_view>

namespace builder::script {
namespace detail {

/** The owned and borrowed Range values describe the same usable native geometry. */
template <typename Range>
[[nodiscard]] inline bool matchesNativeRangeGeometry(
    const Range& range, const RuntimeRangeGeometryViewV1& geometry) noexcept
{
    if constexpr (std::is_pointer_v<decltype(range.xValues)>) {
        return runtimeRangeGeometryMatchesSelectedRange(
            geometry, range.xyCoordinateMode, range.lengthUnit,
            range.xScale, range.yScale, range.xOffset, range.yOffset,
            range.xValues != nullptr, range.yValues != nullptr);
    } else {
        return runtimeRangeGeometryMatchesSelectedRange(
            geometry, range.xyCoordinateMode, static_cast<std::int32_t>(range.lengthUnit),
            range.xScale, range.yScale, range.xOffset, range.yOffset,
            !range.xValues.empty(), !range.yValues.empty());
    }
}

} // namespace detail

/**
 * @brief Retain the selected Range's separate geometry in an existing owned value.
 * @note Pure C++ data assembly only. The ordinary owned and borrowed Range
 *       values already carry the same resource ID and native XY tuple. Copy
 *       only the optional geometry, retaining neither a borrowed ID nor a
 *       view. Dimensions, sample owners, masks and Z calibration are unchanged.
 */
[[nodiscard]] inline bool retainRuntimeRangeGeometry(
    RuntimeRange& owned, const RuntimeRangeView& view,
    const RuntimeRangeGeometryResourceViewV1& companion) noexcept
{
    if (owned.resourceId.empty() || !view.resourceId || owned.resourceId != view.resourceId
        || !companion.resourceId || companion.resourceIdBytes != owned.resourceId.size()
        || std::string_view(companion.resourceId, companion.resourceIdBytes) != owned.resourceId
        || !detail::matchesNativeRangeGeometry(view, companion.geometry)
        || !detail::matchesNativeRangeGeometry(owned, companion.geometry)) return false;
    owned.geometry = companion.geometry;
    return true;
}

/**
 * @brief Form a temporary companion from an existing owned Range value.
 * @note The geometry is copied by value; the ID is borrowed from that same
 *       Range and remains usable only while its string remains alive and
 *       unchanged. Ownership through a temporary is not supported. Legacy
 *       values without geometry return no companion.
 */
[[nodiscard]] inline std::optional<RuntimeRangeGeometryResourceViewV1>
viewRuntimeRangeGeometry(const RuntimeRange& owned) noexcept
{
    if (!owned.geometry || owned.resourceId.empty()
        || owned.resourceId.size() > (std::numeric_limits<std::uint32_t>::max)()
        || !detail::matchesNativeRangeGeometry(owned, *owned.geometry)) return std::nullopt;
    return RuntimeRangeGeometryResourceViewV1{
        owned.resourceId.data(), static_cast<std::uint32_t>(owned.resourceId.size()), 0U,
        *owned.geometry};
}

// A borrowed identity cannot outlive a temporary owner. This also rejects
// const temporaries; ordinary lvalue owners retain the documented lifetime.
std::optional<RuntimeRangeGeometryResourceViewV1>
viewRuntimeRangeGeometry(RuntimeRange&&) = delete;
std::optional<RuntimeRangeGeometryResourceViewV1>
viewRuntimeRangeGeometry(const RuntimeRange&&) = delete;

} // namespace builder::script
