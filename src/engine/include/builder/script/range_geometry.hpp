#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace builder::script {

/** Stable coordinate modes of the separate, versioned range geometry record. */
enum class RuntimeRangeGeometryModeV1 : std::int32_t
{
    PixelGrid = 0,
    UniformPhysical = 1,
    ExplicitXY = 2,
    AffinePhysical = 3
};

/** Native unit of the geometry; Unspecified is not a millimeter claim. */
enum class RuntimeRangeGeometryUnitV1 : std::int32_t
{
    Millimeter = 0,
    Micrometer = 1,
    Nanometer = 2,
    Unspecified = 3
};

/**
 * @brief Data-only companion to the unchanged RuntimeRangeView for one range resource.
 *
 * For AffinePhysical, P(column,row) = (xOffset,yOffset)
 * + column*(xScale,yColumnStep) + row*(xRowStep,yScale).
 * UniformPhysical uses the same equation with zero cross terms.
 * PixelGrid and ExplicitXY have no calibrated grid basis in this record.
 * All six values are in the declared native unit; Z calibration and sample
 * storage remain in the range view. Unspecified preserves bare numbers.
 * This is not an extension of any existing invocation or output callback.
 */
struct RuntimeRangeGeometryViewV1
{
    RuntimeRangeGeometryModeV1 xyCoordinateMode = RuntimeRangeGeometryModeV1::PixelGrid;
    RuntimeRangeGeometryUnitV1 lengthUnit = RuntimeRangeGeometryUnitV1::Unspecified;
    double xScale = 1.0;
    double yScale = 1.0;
    double xOffset = 0.0;
    double yOffset = 0.0;
    double xRowStep = 0.0;
    double yColumnStep = 0.0;
};

static_assert(std::is_standard_layout_v<RuntimeRangeGeometryViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRangeGeometryViewV1>);
static_assert(offsetof(RuntimeRangeGeometryViewV1, xyCoordinateMode) == 0U);
static_assert(offsetof(RuntimeRangeGeometryViewV1, lengthUnit) == 4U);
static_assert(offsetof(RuntimeRangeGeometryViewV1, xScale) == 8U);
static_assert(offsetof(RuntimeRangeGeometryViewV1, yColumnStep) == 48U);
static_assert(sizeof(RuntimeRangeGeometryViewV1) == 56U);

/** Evaluate a calibrated grid coordinate in native units, without conversion or sample copies. */
[[nodiscard]] constexpr std::optional<std::array<double, 2>> nativeRangeGridXY(
    const RuntimeRangeGeometryViewV1& geometry, const std::int32_t column,
    const std::int32_t row) noexcept
{
    using Mode = RuntimeRangeGeometryModeV1;
    if (geometry.xyCoordinateMode != Mode::UniformPhysical
        && geometry.xyCoordinateMode != Mode::AffinePhysical) {
        return std::nullopt;
    }
    const bool affine = geometry.xyCoordinateMode == Mode::AffinePhysical;
    return std::array<double, 2>{
        geometry.xOffset + static_cast<double>(column) * geometry.xScale
            + (affine ? static_cast<double>(row) * geometry.xRowStep : 0.0),
        geometry.yOffset + static_cast<double>(row) * geometry.yScale
            + (affine ? static_cast<double>(column) * geometry.yColumnStep : 0.0)
    };
}

} // namespace builder::script
