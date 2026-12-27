#include "builder/script/range_geometry.hpp"

// Include the very same fixed view definitions embedded by existing wrappers.
namespace legacy {
#include "builder/script/runtime_views.inc"
}

using namespace builder::script;
using Mode = RuntimeRangeGeometryModeV1;
using Unit = RuntimeRangeGeometryUnitV1;

static_assert(sizeof(void*) != 8U || sizeof(legacy::RuntimeRangeView) == 160U);
static_assert(sizeof(void*) != 8U || offsetof(legacy::RuntimeRangeView, resourceId) == 136U);
static_assert(sizeof(void*) != 8U || sizeof(legacy::RuntimeFrameView) == 280U);
static_assert(static_cast<std::int32_t>(Mode::PixelGrid) == 0);
static_assert(static_cast<std::int32_t>(Mode::UniformPhysical) == 1);
static_assert(static_cast<std::int32_t>(Mode::ExplicitXY) == 2);
static_assert(static_cast<std::int32_t>(Mode::AffinePhysical) == 3);
static_assert(static_cast<std::int32_t>(Unit::Millimeter) == 0);
static_assert(static_cast<std::int32_t>(Unit::Micrometer) == 1);
static_assert(static_cast<std::int32_t>(Unit::Nanometer) == 2);
static_assert(static_cast<std::int32_t>(Unit::Unspecified) == 3);

constexpr RuntimeRangeGeometryViewV1 uniform{Mode::UniformPhysical, Unit::Millimeter,
    0.25, -0.5, 10.0, 20.0, 0.0, 0.0};
constexpr auto uniformPoint = nativeRangeGridXY(uniform, 3, 2);
static_assert(uniformPoint && (*uniformPoint)[0] == 10.75 && (*uniformPoint)[1] == 19.0);

// A rotated/reflected native grid with nonzero origin and both cross terms.
constexpr RuntimeRangeGeometryViewV1 affine{Mode::AffinePhysical, Unit::Micrometer,
    -2.0, 3.0, 1000.125, -50.25, 0.5, -0.75};
constexpr auto affineOrigin = nativeRangeGridXY(affine, 0, 0);
constexpr auto affinePoint = nativeRangeGridXY(affine, 3, 2);
static_assert(affineOrigin && (*affineOrigin)[0] == 1000.125 && (*affineOrigin)[1] == -50.25);
static_assert(affinePoint && (*affinePoint)[0] == 995.125 && (*affinePoint)[1] == -46.5);

constexpr RuntimeRangeGeometryViewV1 unspecified{Mode::AffinePhysical, Unit::Unspecified,
    0.0, 0.0, 1000000000000.125, -1000000000000.25, 0.125, -0.25};
constexpr auto unspecifiedPoint = nativeRangeGridXY(unspecified, 2, 3);
static_assert(unspecifiedPoint && (*unspecifiedPoint)[0] == 1000000000000.5
    && (*unspecifiedPoint)[1] == -1000000000000.75);
static_assert(unspecified.lengthUnit == Unit::Unspecified);
static_assert(!nativeRangeGridXY(RuntimeRangeGeometryViewV1{}, 2, 3));
constexpr RuntimeRangeGeometryViewV1 explicitXY{Mode::ExplicitXY, Unit::Nanometer};
static_assert(!nativeRangeGridXY(explicitXY, 2, 3));

// 90-degree rotation: neither diagonal measures the actual pitch.
constexpr RuntimeRangeGeometryViewV1 rotated{Mode::AffinePhysical, Unit::Micrometer,
    0.0, 0.0, 1.0e16, -1.0e16, -1.5, 0.25};
constexpr auto basis = nativeRangeGridBasis(rotated);
static_assert(basis && basis->column[0] == 0.0 && basis->column[1] == 0.25
    && basis->row[0] == -1.5 && basis->row[1] == 0.0);
constexpr auto relative = nativeRangeGridDisplacement(rotated, 2, 1);
static_assert(relative && (*relative)[0] == -1.5 && (*relative)[1] == 0.5);
static_assert(!nativeRangeGridBasis(explicitXY));
static_assert(!nativeRangeGridDisplacement(RuntimeRangeGeometryViewV1{}, 2, 1));

// Ordinary value copy retains all coefficients and the explicit native unit.
constexpr auto copied = unspecified;
static_assert(copied.xyCoordinateMode == unspecified.xyCoordinateMode
    && copied.lengthUnit == unspecified.lengthUnit
    && copied.xScale == unspecified.xScale && copied.yScale == unspecified.yScale
    && copied.xOffset == unspecified.xOffset && copied.yOffset == unspecified.yOffset
    && copied.xRowStep == unspecified.xRowStep && copied.yColumnStep == unspecified.yColumnStep);
// Float32 point-cloud output is not a lossless copy of native affine geometry.
constexpr auto adjacentPoint = nativeRangeGridXY(unspecified, 2, 4);
static_assert(adjacentPoint && (*adjacentPoint)[0] != (*unspecifiedPoint)[0]);
static_assert(static_cast<float>((*adjacentPoint)[0]) == static_cast<float>((*unspecifiedPoint)[0]));

int main()
{
    const auto rotatedPitch = nativeRangeGridPitch(rotated);
    const auto uniformPitch = nativeRangeGridPitch(uniform);
    const auto skewPitch = nativeRangeGridPitch(affine);
    if (!rotatedPitch || (*rotatedPitch)[0] != 0.25 || (*rotatedPitch)[1] != 1.5) return 1;
    if (!uniformPitch || (*uniformPitch)[0] != 0.25 || (*uniformPitch)[1] != 0.5) return 2;
    if (!skewPitch || std::abs((*skewPitch)[0] - std::sqrt(4.5625)) > 1e-12
        || std::abs((*skewPitch)[1] - std::sqrt(9.25)) > 1e-12) return 3;
    if (nativeRangeGridPitch(explicitXY) || nativeRangeGridPitch(RuntimeRangeGeometryViewV1{})) return 4;
    return 0;
}
