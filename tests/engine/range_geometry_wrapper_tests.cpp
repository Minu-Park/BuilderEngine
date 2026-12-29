// Compile the actual self-contained wrapper fragments as ordinary C++ value types.
// No generated script, invocation, runtime library or callback is required.
#include "script/wrapper/std_headers.hpp"
namespace DynamicFilterAbi {
#include "builder/script/runtime_views.inc"
#include "builder/script/range_geometry.inc"
#include "builder/script/range_geometry_abi.inc"
#include "builder/script/raster_coverage_abi.inc"
#include "builder/script/frame_metadata.inc"
}
#include "script/wrapper/frame_views.hpp"
#include "script/wrapper/borrow.hpp"
#include "script/wrapper/image.hpp"
#include "script/wrapper/geometry.hpp"

using Mode = DynamicFilterAbi::RuntimeRangeGeometryModeV1;
using Unit = DynamicFilterAbi::RuntimeRangeGeometryUnitV1;

int rangeGeometryWrapperValueTests()
{
    const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
    const unsigned char valid[] = {1U, 1U, 0U, 1U};
    DynamicFilterRangeView view;
    view.width = view.height = 2;
    view.zValues = z;
    view.validMask = valid;
    view.zScale = 2.0;
    view.zOffset = 0.5;
    const RangeGeometryValue descriptor{Mode::AffinePhysical, Unit::Unspecified,
        0.0, 0.0, 10.0, 20.0, -1.5, 0.25};
    const auto setNativeTuple = [&view](const RangeGeometryValue& value) {
        view.xyCoordinateMode = static_cast<int>(value.xyCoordinateMode);
        view.lengthUnit = static_cast<int>(value.lengthUnit);
        view.xScale = value.xScale;
        view.yScale = value.yScale;
        view.xOffset = value.xOffset;
        view.yOffset = value.yOffset;
    };
    setNativeTuple(descriptor);
    const auto range = Range::_dynamicFilterFromRangeGeometryValue(&view, 0U, descriptor);
    const auto xy = range.preciseNativeXY(1, 1);
    const auto displacement = range.nativeXYDisplacement(1, 1);
    if (!range.isValid() || range.lengthUnit() != LengthUnit::Unspecified
        || !range.dx() || *range.dx() != 0.25 || !range.dy() || *range.dy() != 1.5
        || !xy || (*xy)[0] != 8.5 || (*xy)[1] != 20.25
        || !displacement || (*displacement)[0] != -1.5 || (*displacement)[1] != 0.25) return 1;

    // Copy, assignment, owned clone and frame snapshot retain the value descriptor.
    Range assigned;
    assigned = range;
    const Range copied(range);
    const auto clone = range.clone();
    const auto snapshot = range._dynamicFilterSnapshotForFrame();
    for (const auto* item : {&range, &copied, &clone, &snapshot, static_cast<const Range*>(&assigned)}) {
        const auto geometry = item->geometry();
        const auto point = item->preciseNativeXY(1, 1);
        if (!geometry || geometry->lengthUnit != Unit::Unspecified
            || geometry->xRowStep != -1.5 || geometry->yColumnStep != 0.25
            || !point || (*point)[0] != 8.5 || (*point)[1] != 20.25
            || item->z().at(1, 1).native() != 4.0F || item->sampleIsValid(0, 1)) return 2;
    }

    // Derived Float32 PointCloud preserves geometry, mask, and honest unspecified unit.
    const auto cloud = clone.toPointCloud();
    if (!cloud.isValid() || cloud.count() != 3 || cloud.coordinateUnit() != static_cast<int>(Unit::Unspecified)) return 3;
    const float expected[] = {10.0F, 20.0F, 2.5F, 10.0F, 20.25F, 4.5F, 8.5F, 20.25F, 8.5F};
    for (int i = 0; i < 9; ++i) if (cloud.data()[i] != expected[i]) return 4;

    // Same calibrated basis in actual micrometers derives the existing mm output.
    auto micrometers = descriptor;
    micrometers.lengthUnit = Unit::Micrometer;
    setNativeTuple(micrometers);
    const auto physical = Range::_dynamicFilterFromRangeGeometryValue(&view, 0U, micrometers).toPointCloud();
    if (!physical.isValid() || physical.coordinateUnit() != static_cast<int>(Unit::Millimeter)
        || std::abs(physical.data()[6] - 0.0085F) > 1e-8F
        || std::abs(physical.data()[7] - 0.02025F) > 1e-8F
        || std::abs(physical.data()[8] - 0.0085F) > 1e-8F) return 5;

    // Genuine legacy uniform input still uses its old diagonal geometry and mm output.
    const RangeGeometryValue uniform{Mode::UniformPhysical, Unit::Millimeter, -2.0, 3.0, 10.0, 20.0, 0.0, 0.0};
    setNativeTuple(uniform);
    const auto legacy = Range::_dynamicFilterFromRangeView(&view, 0U);
    if (legacy.geometry() || !legacy.dx() || *legacy.dx() != 2.0 || !legacy.dy() || *legacy.dy() != 3.0) return 6;
    const auto legacyCloud = legacy.toPointCloud();
    if (!legacyCloud.isValid() || legacyCloud.count() != 3 || legacyCloud.coordinateUnit() != 0
        || legacyCloud.data()[6] != 8.0F || legacyCloud.data()[7] != 23.0F || legacyCloud.data()[8] != 8.5F) return 7;

    // The same genuine uniform tuple is also a normal geometry-aware value.
    const auto calibrated = Range::_dynamicFilterFromRangeGeometryValue(&view, 0U, uniform);
    const auto uniformXY = calibrated.preciseNativeXY(1, 1);
    if (!calibrated.isValid() || !uniformXY || (*uniformXY)[0] != 8.0 || (*uniformXY)[1] != 23.0
        || !calibrated.dx() || *calibrated.dx() != 2.0 || !calibrated.dy() || *calibrated.dy() != 3.0) return 8;

    // PixelGrid carries its real unit but has no physical basis or derived point cloud.
    const RangeGeometryValue grid{Mode::PixelGrid, Unit::Unspecified};
    setNativeTuple(grid);
    const auto pixels = Range::_dynamicFilterFromRangeGeometryValue(&view, 0U, grid);
    if (!pixels.isValid() || !pixels.geometry() || pixels.preciseNativeXY(1, 1) || pixels.dx() || pixels.dy()
        || pixels.toPointCloud().isValid() || pixels.lengthUnit() != LengthUnit::Unspecified) return 9;

    // Explicit paired X/Y samples remain the authoritative native coordinates.
    const RangeGeometryValue explicitGeometry{Mode::ExplicitXY, Unit::Millimeter};
    const float x[] = {10.0F, 12.0F, 10.0F, 12.5F};
    const float y[] = {20.0F, 20.0F, 23.0F, 23.5F};
    setNativeTuple(explicitGeometry);
    view.xValues = x;
    view.yValues = y;
    const auto explicitRange = Range::_dynamicFilterFromRangeGeometryValue(&view, 0U, explicitGeometry);
    const auto explicitCloud = explicitRange.toPointCloud();
    if (!explicitRange.isValid() || !explicitRange.geometry() || explicitRange.preciseNativeXY(1, 1)
        || explicitRange.dx() || explicitRange.dy() || !explicitCloud.isValid() || explicitCloud.count() != 3
        || explicitCloud.coordinateUnit() != static_cast<int>(Unit::Millimeter)
        || explicitCloud.data()[6] != 12.5F || explicitCloud.data()[7] != 23.5F || explicitCloud.data()[8] != 8.5F) return 10;
    return 0;
}

// Use the real wrapper's ordinary format classification without any image data or runtime.
int imageFormatValueTests()
{
    static_assert(static_cast<int>(ImagePixelFormat::BGR24) == 9);
    static_assert(static_cast<int>(ImagePixelFormat::BGRA32) == 25);
    static_assert(static_cast<int>(ImagePixelFormat::RGBX32) == 30);
    static_assert(static_cast<int>(ImagePixelFormat::Mono32Float) == 70);
    static_assert(static_cast<int>(ImagePixelFormat::BGRX32) == 71);
    if (defaultChannelsForPixelFormat(ImagePixelFormat::BGRX32) != 4
        || _dynamicFilterDefaultBitsPerPixel(ImagePixelFormat::BGRX32) != 32
        || _dynamicFilterStoredBitsPerPixel(ImagePixelFormat::BGRX32, ImagePacking::Packed, 0) != 32
        || _dynamicFilterChannels(ImagePixelFormat::BGRX32, 4) != 4
        || _dynamicFilterSingleSampleBits(ImagePixelFormat::BGRX32) != 0) return 1;
    if (defaultChannelsForPixelFormat(ImagePixelFormat::BGR24) != 3
        || _dynamicFilterDefaultBitsPerPixel(ImagePixelFormat::BGR24) != 24
        || defaultChannelsForPixelFormat(ImagePixelFormat::RGBX32) != 4
        || _dynamicFilterDefaultBitsPerPixel(ImagePixelFormat::RGBX32) != 32
        || defaultChannelsForPixelFormat(ImagePixelFormat::BGRA32) != 4
        || _dynamicFilterDefaultBitsPerPixel(ImagePixelFormat::BGRA32) != 32) return 2;
    return 0;
}
