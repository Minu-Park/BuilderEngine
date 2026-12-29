#include "builder/script/frame_metadata.hpp"
#include "builder/script/range_geometry_abi.hpp"
#include "builder/script/range_geometry_data.hpp"
#include "builder/script/runtime.hpp"

#include <type_traits>
#include <utility>

using namespace builder::script;
using Mode = RuntimeRangeGeometryModeV1;
using Unit = RuntimeRangeGeometryUnitV1;

static_assert(sizeof(void*) != 8U || sizeof(RuntimeRangeView) == 160U);
static_assert(sizeof(void*) != 8U || offsetof(RuntimeRangeView, resourceId) == 136U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeFrameView) == 280U);
static_assert(static_cast<std::int32_t>(Mode::PixelGrid) == 0);
static_assert(static_cast<std::int32_t>(Mode::UniformPhysical) == 1);
static_assert(static_cast<std::int32_t>(Mode::ExplicitXY) == 2);
static_assert(static_cast<std::int32_t>(Mode::AffinePhysical) == 3);
static_assert(static_cast<std::int32_t>(Unit::Millimeter) == 0);
static_assert(static_cast<std::int32_t>(Unit::Micrometer) == 1);
static_assert(static_cast<std::int32_t>(Unit::Nanometer) == 2);
static_assert(static_cast<std::int32_t>(Unit::Unspecified) == 3);
static_assert(sizeof(RuntimeLengthUnit) == sizeof(std::uint8_t));
static_assert(static_cast<std::uint8_t>(RuntimeLengthUnit::Millimeter) == 0U);
static_assert(static_cast<std::uint8_t>(RuntimeLengthUnit::Micrometer) == 1U);
static_assert(static_cast<std::uint8_t>(RuntimeLengthUnit::Nanometer) == 2U);
static_assert(static_cast<std::uint8_t>(RuntimeLengthUnit::Unspecified) == 3U);
static_assert(std::is_same_v<decltype(RuntimeRange::geometry), std::optional<RuntimeRangeGeometryViewV1>>);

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

// Actual borrowed companion shape, separate from the unchanged range/frame views.
constexpr char selectedRangeId[] = "range.calibrated";
constexpr float selectedDepth[] = {1.0F, 2.0F, 3.0F, 4.0F};
constexpr RuntimeRangeView selectedRange = [] {
    RuntimeRangeView range;
    range.width = range.height = 2;
    range.zValues = selectedDepth;
    range.resourceId = selectedRangeId;
    // Only the new geometry-aware route carries the true native codes 3/3.
    range.xyCoordinateMode = static_cast<std::int32_t>(unspecified.xyCoordinateMode);
    range.lengthUnit = static_cast<std::int32_t>(unspecified.lengthUnit);
    range.xScale = unspecified.xScale;
    range.yScale = unspecified.yScale;
    range.xOffset = unspecified.xOffset;
    range.yOffset = unspecified.yOffset;
    range.zScale = 2.0;
    range.zOffset = 0.5;
    return range;
}();
constexpr RuntimeFrameView selectedFrame = [] {
    RuntimeFrameView frame;
    frame.range = selectedRange;
    frame.presentMask = 2U;
    return frame;
}();
constexpr RuntimeOriginalInputViewV1 originals{};
constexpr RuntimeRangeGeometryResourceViewV1 resourceGeometry{
    selectedRangeId, sizeof(selectedRangeId) - 1U, 0U, unspecified};
constexpr RuntimeFrameMetadataInputViewV1 inputGeometry{&originals, &resourceGeometry, nullptr};
constexpr RuntimeFrameMetadataInputViewV1 noRange{&originals, nullptr, nullptr};
static_assert(inputGeometry.originals == &originals && inputGeometry.rangeGeometry == &resourceGeometry
    && !inputGeometry.rasterCoverage);
static_assert(inputGeometry.rangeGeometry->resourceId == selectedRange.resourceId
    && inputGeometry.rangeGeometry->resourceIdBytes == sizeof(selectedRangeId) - 1U
    && inputGeometry.rangeGeometry->geometry.xRowStep == unspecified.xRowStep);
static_assert(selectedRange.xyCoordinateMode == 3 && selectedRange.lengthUnit == 3);
static_assert(selectedRange.xyCoordinateMode == static_cast<std::int32_t>(resourceGeometry.geometry.xyCoordinateMode)
    && selectedRange.lengthUnit == static_cast<std::int32_t>(resourceGeometry.geometry.lengthUnit)
    && selectedRange.xScale == resourceGeometry.geometry.xScale
    && selectedRange.yScale == resourceGeometry.geometry.yScale
    && selectedRange.xOffset == resourceGeometry.geometry.xOffset
    && selectedRange.yOffset == resourceGeometry.geometry.yOffset);
static_assert(selectedFrame.range.resourceId == resourceGeometry.resourceId
    && selectedFrame.range.zValues == selectedDepth
    && selectedFrame.range.zScale == 2.0 && selectedFrame.range.zOffset == 0.5);
static_assert(noRange.originals == &originals && !noRange.rangeGeometry && !noRange.rasterCoverage);
constexpr RuntimeRangeGeometryViewV1 ownedGeometry = inputGeometry.rangeGeometry->geometry;
static_assert(ownedGeometry.yColumnStep == unspecified.yColumnStep && ownedGeometry.lengthUnit == unspecified.lengthUnit);

// A genuine legacy Range uses only its own existing native mode/unit domain.
// It does not require a fabricated companion or a relabeled affine range.
constexpr RuntimeRangeView legacyRange = [] {
    RuntimeRangeView range;
    range.width = range.height = 2;
    range.zValues = selectedDepth;
    range.resourceId = "range.uniform";
    range.xyCoordinateMode = static_cast<std::int32_t>(uniform.xyCoordinateMode);
    range.lengthUnit = static_cast<std::int32_t>(uniform.lengthUnit);
    range.xScale = uniform.xScale;
    range.yScale = uniform.yScale;
    range.xOffset = uniform.xOffset;
    range.yOffset = uniform.yOffset;
    return range;
}();
static_assert(legacyRange.xyCoordinateMode == 1 && legacyRange.lengthUnit == 0);
static_assert(legacyRange.xScale == uniform.xScale && legacyRange.yScale == uniform.yScale);
using ExpectedMetadataProcess = std::int32_t (*)(const unsigned char*, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*, const RuntimeImageResourceView*,
    std::int32_t, const double*, std::int32_t, const RuntimeFrameMetadataInputViewV1*);
using ExpectedMetadataOutput = void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*,
    const RuntimeFrameMetadataOutputViewV1*, std::uint64_t, void*);
static_assert(std::is_same_v<RuntimeProcessFrameWithMetadataV1, ExpectedMetadataProcess>);
static_assert(std::is_same_v<RuntimeFrameMetadataOutputCallbackV1, ExpectedMetadataOutput>);
static_assert(std::is_same_v<RuntimeSetFrameMetadataOutputCallbackV1,
    void (*)(ExpectedMetadataOutput, void*)>);
static_assert(std::string_view(kProcessWithMetadataV1SymbolName) == "process_frame_with_metadata_v1");
static_assert(std::string_view(kSetFrameMetadataOutputCallbackV1SymbolName)
    == "set_script_frame_metadata_output_callback_v1");

// Borrowed projection is available from live lvalue owners only. The
// compile-time checks do not construct or dereference any temporary view.
template <typename T, typename = void>
struct CanViewRuntimeRangeGeometry : std::false_type {};
template <typename T>
struct CanViewRuntimeRangeGeometry<T, std::void_t<decltype(viewRuntimeRangeGeometry(std::declval<T>()))>>
    : std::true_type {};
static_assert(CanViewRuntimeRangeGeometry<RuntimeRange&>::value);
static_assert(CanViewRuntimeRangeGeometry<const RuntimeRange&>::value);
static_assert(!CanViewRuntimeRangeGeometry<RuntimeRange&&>::value);
static_assert(!CanViewRuntimeRangeGeometry<const RuntimeRange&&>::value);

int rangeGeometryWrapperValueTests();
int imageFormatValueTests();
int rasterCoverageValueTests();
int rasterCoverageWrapperTests();

// Ordinary owned values only: no Runtime instance, callback, or script execution.
int ownedRangeGeometryValueTests()
{
    RuntimeRange legacy;
    legacy.resourceId = "range.uniform";
    legacy.width = legacy.height = 2;
    legacy.zValues.owned = {1.0F, 2.0F, 3.0F, 4.0F};
    legacy.lengthUnit = RuntimeLengthUnit::Millimeter;
    legacy.xyCoordinateMode = static_cast<int>(Mode::UniformPhysical);
    legacy.xScale = uniform.xScale;
    legacy.yScale = uniform.yScale;
    legacy.xOffset = uniform.xOffset;
    legacy.yOffset = uniform.yOffset;
    const RuntimeRange legacyCopy = legacy;
    if (!legacyCopy.isValid() || legacyCopy.geometry || legacyCopy.lengthUnit != RuntimeLengthUnit::Millimeter
        || legacyCopy.zValues[3] != 4.0F || viewRuntimeRangeGeometry(legacyCopy)) return 1;

    // A geometry-aware owned output value retains the same borrowed sample owner,
    // without manufacturing X/Y planes or changing its native Z unit/calibration.
    auto source = std::make_shared<const std::array<float, 4>>(std::array<float, 4>{1.0F, 2.0F, 3.0F, 4.0F});
    std::weak_ptr<const std::array<float, 4>> lifetime = source;
    const float* samples = source->data();
    RuntimeRange range;
    range.resourceId = "range.calibrated";
    range.displayName = "Calibrated Range";
    range.groupId = "capture";
    range.width = range.height = 2;
    range.zValues.owner = source;
    range.zValues.borrowed = samples;
    range.zValues.borrowedCount = source->size();
    range.validMask.owned = {1U, 1U, 0U, 1U};
    range.lengthUnit = RuntimeLengthUnit::Unspecified;
    range.xyCoordinateMode = static_cast<int>(unspecified.xyCoordinateMode);
    range.xScale = unspecified.xScale;
    range.yScale = unspecified.yScale;
    range.xOffset = unspecified.xOffset;
    range.yOffset = unspecified.yOffset;
    range.zScale = 2.0;
    range.zOffset = 0.5;
    {
        const std::string selectedId = range.resourceId;
        RuntimeRangeView selected;
        selected.resourceId = selectedId.c_str();
        selected.xyCoordinateMode = range.xyCoordinateMode;
        selected.lengthUnit = static_cast<std::int32_t>(range.lengthUnit);
        selected.xScale = range.xScale;
        selected.yScale = range.yScale;
        selected.xOffset = range.xOffset;
        selected.yOffset = range.yOffset;
        selected.zScale = range.zScale;
        selected.zOffset = range.zOffset;
        selected.zValues = samples;
        const RuntimeRangeGeometryResourceViewV1 companion{
            selectedId.data(), static_cast<std::uint32_t>(selectedId.size()), 0U, unspecified};
        if (!retainRuntimeRangeGeometry(range, selected, companion)
            || !range.geometry || range.geometry->xRowStep != unspecified.xRowStep
            || range.geometry->yColumnStep != unspecified.yColumnStep) return 2;
    } // No borrowed selected ID or companion is retained in the owned value.
    if (!range.isValid() || !range.geometry || range.zValues.data() != samples
        || !range.xValues.empty() || !range.yValues.empty()) return 2;

    RuntimeFrame frame;
    frame.range = range;
    const auto destination = OutputDestination::namedTab("Calibrated");
    if (!destination) return 3;
    RuntimeOutput output{*destination, std::move(frame)};
    // Only the copied frame's geometry value and its existing sample owner remain.
    range.geometry.reset();
    range.zValues = {};
    source.reset();
    const auto& retained = *output.frame.range;
    if (!output.destination.isValid() || output.destination.name != "Calibrated"
        || !output.frame.isValid() || !retained.geometry || lifetime.expired()
        || retained.resourceId != "range.calibrated" || retained.displayName != "Calibrated Range"
        || retained.groupId != "capture" || retained.zValues.data() != samples
        || retained.zValues[3] != 4.0F || retained.validMask[2] != 0U
        || retained.lengthUnit != RuntimeLengthUnit::Unspecified || retained.xyCoordinateMode != 3
        || retained.zScale != 2.0 || retained.zOffset != 0.5
        || retained.xScale != retained.geometry->xScale || retained.yScale != retained.geometry->yScale
        || retained.xOffset != retained.geometry->xOffset || retained.yOffset != retained.geometry->yOffset
        || !retained.xValues.empty() || !retained.yValues.empty()) return 3;
    const auto projected = viewRuntimeRangeGeometry(retained);
    if (!projected || projected->resourceId != retained.resourceId.data()
        || projected->resourceIdBytes != retained.resourceId.size()
        || std::string_view(projected->resourceId, projected->resourceIdBytes) != retained.resourceId
        || projected->geometry.xRowStep != unspecified.xRowStep
        || projected->geometry.yColumnStep != unspecified.yColumnStep) return 4;
    const auto nativeXY = nativeRangeGridXY(projected->geometry, 1, 1);
    if (!nativeXY || (*nativeXY)[0] != 1000000000000.25 || (*nativeXY)[1] != -1000000000000.5
        || retained.geometry->xyCoordinateMode != Mode::AffinePhysical
        || retained.geometry->lengthUnit != Unit::Unspecified
        || retained.geometry->xRowStep != unspecified.xRowStep
        || retained.geometry->yColumnStep != unspecified.yColumnStep) return 4;
    frame.range.reset();
    output.frame.range.reset();
    if (!lifetime.expired()) return 5;

    // A second ordinary selected Range has its own UTF-8 identity, explicit
    // sample coordinates and native unit. Retaining geometry does not replace
    // these separately owned sample arrays or the preceding affine value.
    RuntimeRange explicitRange;
    explicitRange.resourceId = "range-\xC2\xB5";
    explicitRange.width = explicitRange.height = 2;
    explicitRange.zValues.owned = {1.0F, 2.0F, 3.0F, 4.0F};
    explicitRange.xValues.owned = {0.0F, 0.25F, 0.125F, 0.375F};
    explicitRange.yValues.owned = {0.0F, 0.125F, 0.5F, 0.625F};
    explicitRange.lengthUnit = RuntimeLengthUnit::Nanometer;
    explicitRange.xyCoordinateMode = static_cast<int>(explicitXY.xyCoordinateMode);
    explicitRange.xScale = explicitXY.xScale;
    explicitRange.yScale = explicitXY.yScale;
    explicitRange.xOffset = explicitXY.xOffset;
    explicitRange.yOffset = explicitXY.yOffset;
    RuntimeRangeView explicitView;
    explicitView.resourceId = explicitRange.resourceId.c_str();
    explicitView.xyCoordinateMode = explicitRange.xyCoordinateMode;
    explicitView.lengthUnit = static_cast<std::int32_t>(explicitRange.lengthUnit);
    explicitView.xScale = explicitRange.xScale;
    explicitView.yScale = explicitRange.yScale;
    explicitView.xOffset = explicitRange.xOffset;
    explicitView.yOffset = explicitRange.yOffset;
    explicitView.width = explicitRange.width;
    explicitView.height = explicitRange.height;
    explicitView.zValues = explicitRange.zValues.data();
    explicitView.xValues = explicitRange.xValues.data();
    explicitView.yValues = explicitRange.yValues.data();
    const RuntimeRangeGeometryResourceViewV1 explicitCompanion{
        explicitRange.resourceId.data(), static_cast<std::uint32_t>(explicitRange.resourceId.size()), 0U, explicitXY};
    if (!explicitRange.isValid() || !retainRuntimeRangeGeometry(explicitRange, explicitView, explicitCompanion)
        || explicitRange.xValues.data() != explicitView.xValues
        || explicitRange.yValues.data() != explicitView.yValues
        || explicitRange.zValues.data() != explicitView.zValues) return 6;
    const auto explicitProjection = viewRuntimeRangeGeometry(explicitRange);
    if (!explicitProjection || explicitProjection->resourceId != explicitRange.resourceId.data()
        || explicitProjection->resourceIdBytes != explicitRange.resourceId.size()
        || explicitProjection->geometry.xyCoordinateMode != Mode::ExplicitXY
        || explicitProjection->geometry.lengthUnit != Unit::Nanometer
        || explicitRange.xValues[3] != 0.375F || explicitRange.yValues[3] != 0.625F) return 6;
    return 0;
}

// Two ordinary calibrated Range selections and a subsequent calibration
// revision remain separate values. No borrowed identities are fabricated.
int selectedRangeGeometryValueTests()
{
    auto makeRange = [](const std::string& id, const RuntimeRangeGeometryViewV1& geometry) {
        RuntimeRange result;
        result.resourceId = id;
        result.width = result.height = 2;
        result.zValues.owned = {1.0F, 2.0F, 3.0F, 4.0F};
        result.lengthUnit = static_cast<RuntimeLengthUnit>(geometry.lengthUnit);
        result.xyCoordinateMode = static_cast<std::int32_t>(geometry.xyCoordinateMode);
        result.xScale = geometry.xScale;
        result.yScale = geometry.yScale;
        result.xOffset = geometry.xOffset;
        result.yOffset = geometry.yOffset;
        result.geometry = geometry;
        return result;
    };
    auto makeView = [](const RuntimeRange& range) {
        RuntimeRangeView view;
        view.resourceId = range.resourceId.c_str();
        view.width = range.width;
        view.height = range.height;
        view.zValues = range.zValues.data();
        view.lengthUnit = static_cast<std::int32_t>(range.lengthUnit);
        view.xyCoordinateMode = range.xyCoordinateMode;
        view.xScale = range.xScale; view.yScale = range.yScale;
        view.xOffset = range.xOffset; view.yOffset = range.yOffset;
        return view;
    };
    auto first = makeRange("range.depth", affine);
    auto second = makeRange("range.depth.detail", affine);
    const auto firstView = makeView(first);
    const auto secondView = makeView(second);
    const auto firstGeometry = viewRuntimeRangeGeometry(first);
    const auto secondGeometry = viewRuntimeRangeGeometry(second);
    if (!firstGeometry || !secondGeometry || !first.isValid() || !second.isValid()) return 1;
    if (!retainRuntimeRangeGeometry(first, firstView, *firstGeometry)
        || !retainRuntimeRangeGeometry(second, secondView, *secondGeometry)) return 2;
    const auto firstXY = nativeRangeGridXY(*first.geometry, 1, 1);
    const auto secondXY = nativeRangeGridXY(*second.geometry, 1, 1);
    if (!firstXY || !secondXY || *firstXY != *secondXY) return 3;
    // The other ordinary selection has a different actual identity but the
    // same calibration; it does not replace this selected Range's record.
    if (retainRuntimeRangeGeometry(first, firstView, *secondGeometry)
        || !first.geometry || nativeRangeGridXY(*first.geometry, 1, 1) != firstXY) return 4;
    const auto sameLength = makeRange("range.other", affine);
    const auto sameLengthGeometry = viewRuntimeRangeGeometry(sameLength);
    if (!sameLengthGeometry || !sameLength.isValid()
        || retainRuntimeRangeGeometry(first, firstView, *sameLengthGeometry)
        || !first.geometry || nativeRangeGridXY(*first.geometry, 1, 1) != firstXY) return 4;
    auto nextCalibration = affine;
    nextCalibration.xOffset += 1.0;
    auto revised = makeRange(first.resourceId, nextCalibration);
    const auto revisedView = makeView(revised);
    const auto revisedGeometry = viewRuntimeRangeGeometry(revised);
    if (!revisedGeometry || !revised.isValid()
        || !retainRuntimeRangeGeometry(revised, revisedView, *revisedGeometry)) return 5;
    // The matching resource has a different valid calibration revision; the
    // older owned value does not adopt it while its own native tuple is held.
    if (retainRuntimeRangeGeometry(first, firstView, *revisedGeometry)
        || !first.geometry || nativeRangeGridXY(*first.geometry, 1, 1) != firstXY
        || !revised.geometry || nativeRangeGridXY(*revised.geometry, 1, 1) == firstXY) return 6;
    return 0;
}

int sharedGeometryUsabilityRuleTests()
{
    if (!runtimeRangeGeometryMatchesSelectedRange(
            affine, static_cast<std::int32_t>(affine.xyCoordinateMode),
            static_cast<std::int32_t>(affine.lengthUnit),
            affine.xScale, affine.yScale, affine.xOffset, affine.yOffset, false, false)) return 1;
    if (!runtimeRangeGeometryMatchesSelectedRange(
            unspecified, static_cast<std::int32_t>(unspecified.xyCoordinateMode),
            static_cast<std::int32_t>(unspecified.lengthUnit),
            unspecified.xScale, unspecified.yScale, unspecified.xOffset, unspecified.yOffset, false, false)) return 1;
    // Tuple mismatches and unusable shapes are all rejected by the shared rule.
    if (runtimeRangeGeometryMatchesSelectedRange(
            affine, static_cast<std::int32_t>(affine.xyCoordinateMode),
            static_cast<std::int32_t>(affine.lengthUnit),
            affine.xScale, affine.yScale, affine.xOffset, affine.yOffset + 1.0, false, false)) return 2;
    if (runtimeRangeGeometryMatchesSelectedRange(
            affine, static_cast<std::int32_t>(affine.xyCoordinateMode),
            static_cast<std::int32_t>(affine.lengthUnit),
            affine.xScale, affine.yScale, affine.xOffset, affine.yOffset, true, true)) return 2;
    auto singular = affine;
    singular.xScale = 1.0;
    singular.yScale = 1.0;
    singular.xRowStep = 1.0;
    singular.yColumnStep = 1.0;
    if (runtimeRangeGeometryMatchesSelectedRange(
            singular, static_cast<std::int32_t>(singular.xyCoordinateMode),
            static_cast<std::int32_t>(singular.lengthUnit),
            singular.xScale, singular.yScale, singular.xOffset, singular.yOffset, false, false)) return 3;
    auto infinite = affine;
    infinite.yColumnStep = std::numeric_limits<double>::infinity();
    if (runtimeRangeGeometryMatchesSelectedRange(
            infinite, static_cast<std::int32_t>(infinite.xyCoordinateMode),
            static_cast<std::int32_t>(infinite.lengthUnit),
            infinite.xScale, infinite.yScale, infinite.xOffset, infinite.yOffset, false, false)) return 3;
    auto crossTerm = uniform;
    crossTerm.xRowStep = 0.5;
    if (runtimeRangeGeometryMatchesSelectedRange(
            crossTerm, static_cast<std::int32_t>(crossTerm.xyCoordinateMode),
            static_cast<std::int32_t>(crossTerm.lengthUnit),
            crossTerm.xScale, crossTerm.yScale, crossTerm.xOffset, crossTerm.yOffset, false, false)) return 4;
    if (!runtimeRangeGeometryMatchesSelectedRange(
            uniform, static_cast<std::int32_t>(uniform.xyCoordinateMode),
            static_cast<std::int32_t>(uniform.lengthUnit),
            uniform.xScale, uniform.yScale, uniform.xOffset, uniform.yOffset, false, false)) return 4;
    auto zeroScale = uniform;
    zeroScale.xScale = 0.0;
    if (runtimeRangeGeometryMatchesSelectedRange(
            zeroScale, static_cast<std::int32_t>(zeroScale.xyCoordinateMode),
            static_cast<std::int32_t>(zeroScale.lengthUnit),
            zeroScale.xScale, zeroScale.yScale, zeroScale.xOffset, zeroScale.yOffset, false, false)) return 5;
    constexpr RuntimeRangeGeometryViewV1 grid{
        Mode::PixelGrid, Unit::Millimeter, 1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
    if (!runtimeRangeGeometryMatchesSelectedRange(grid, 0, 0, 1.0, 1.0, 0.0, 0.0, false, false)) return 6;
    if (runtimeRangeGeometryMatchesSelectedRange(grid, 0, 0, 1.0, 1.0, 0.0, 0.0, true, true)) return 6;
    constexpr RuntimeRangeGeometryViewV1 explicitValue{Mode::ExplicitXY, Unit::Nanometer, 1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
    if (!runtimeRangeGeometryMatchesSelectedRange(explicitValue, 2, 2, 1.0, 1.0, 0.0, 0.0, true, true)) return 7;
    if (runtimeRangeGeometryMatchesSelectedRange(explicitValue, 2, 2, 1.0, 1.0, 0.0, 0.0, false, false)) return 7;
    if (runtimeRangeGeometryMatchesSelectedRange(explicitValue, 2, 2, 1.0, 1.0, 0.0, 0.0, true, false)) return 7;
    return 0;
}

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
    const int wrapperResult = rangeGeometryWrapperValueTests();
    if (wrapperResult != 0) return 4 + wrapperResult;
    const int ownedResult = ownedRangeGeometryValueTests();
    if (ownedResult != 0) return 14 + ownedResult;
    const int selectedResult = selectedRangeGeometryValueTests();
    if (selectedResult != 0) return 24 + selectedResult;
    const int usabilityResult = sharedGeometryUsabilityRuleTests();
    if (usabilityResult != 0) return 31 + usabilityResult;
    const int coverageResult = rasterCoverageValueTests();
    if (coverageResult != 0) return 41 + coverageResult;
    const int coverageWrapperResult = rasterCoverageWrapperTests();
    if (coverageWrapperResult != 0) return 80 + coverageWrapperResult;
    const int imageResult = imageFormatValueTests();
    return imageResult == 0 ? 0 : 120 + imageResult;
}
