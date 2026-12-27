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

int main() { return 0; }
