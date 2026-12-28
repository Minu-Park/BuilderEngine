// Ordinary data-only contract. No entry, dispatch, runtime or generated script.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "builder/script/frame_metadata.hpp"
#include "builder/script/range_geometry_data.hpp"
#include "builder/script/raster_coverage.hpp"
#include "builder/script/range_geometry_abi.hpp"
#include "builder/script/runtime.hpp"

#include <array>
#include <cassert>
#include <string_view>

using namespace builder::script;
using State = RuntimeRasterCoverageStateV1;
using Kind = RuntimeRasterCoverageKindV1;

static_assert(static_cast<std::uint32_t>(State::Unknown) == 0U);
static_assert(static_cast<std::uint32_t>(State::Measured) == 1U);
static_assert(static_cast<std::uint32_t>(State::Unavailable) == 2U);
static_assert(static_cast<std::uint32_t>(Kind::ReportedRegions) == 0U);
static_assert(static_cast<std::uint32_t>(Kind::Complete) == 1U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeImageResourceView) == 80U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeRangeView) == 160U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeFrameView) == 280U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeRangeGeometryResourceViewV1) == 72U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeFrameGeometryInputViewV1) == 16U);

int rasterCoverageValueTests()
{
    constexpr std::array<std::uint8_t, 10> pixels{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
    RuntimeImageResourceView image;
    image.id = "image";
    image.width = 5;
    image.height = 2;
    image.data = pixels.data();
    RuntimeOriginalComponentViewV1 original;
    original.id = "native";

    RuntimeRasterCoverageValue report{
        image.id, original.id, 0U, Kind::ReportedRegions,
        {{0, 0, 2, 2, State::Measured}, {2, 0, 1, 2, State::Unavailable},
         {3, 0, 1, 1, State::Unknown}}
    };
    const auto copied = report;
    assert(copied.sourcePartIndex == 0U && copied.regions.size() == 3U);
    assert(copied.imageResourceId == image.id && copied.authorityResourceId == original.id);
    assert(copied.regions[0].state == State::Measured && copied.regions[0].width == 2U);
    assert(copied.regions[1].state == State::Unavailable && copied.regions[1].column == 2U);
    assert(copied.regions[2].state == State::Unknown && copied.regions[2].column == 3U);

    // Normal borrowed projections of known existing owned metadata. No runtime
    // route or parser is used; the input table is independent of old ABI views.
    const RuntimeRasterCoverageResourceViewV1 view{
        report.imageResourceId.data(), report.authorityResourceId.data(), report.regions.data(),
        static_cast<std::uint32_t>(report.imageResourceId.size()),
        static_cast<std::uint32_t>(report.authorityResourceId.size()),
        static_cast<std::uint32_t>(report.regions.size()), *report.sourcePartIndex, 1U, report.kind};
    const RuntimeRasterCoverageInputViewV1 selected{&view, 1U, 0U};
    assert(selected.reports == &view && selected.reportCount == 1U);
    assert(std::string_view(view.imageResourceId, view.imageResourceIdBytes) == image.id);
    assert(std::string_view(view.authorityResourceId, view.authorityResourceIdBytes) == original.id);
    assert(view.hasSourcePartIndex == 1U && view.sourcePartIndex == 0U);
    assert(view.regions == report.regions.data() && view.regionCount == 3U);
    assert(image.data == pixels.data());

    const std::optional<RuntimeRasterCoverageValue> absent;
    assert(!absent);
    const RuntimeRasterCoverageValue complete{"derived", "derived", std::nullopt, Kind::Complete, {}};
    const RuntimeRasterCoverageValue unknown{"unknown", "unknown", std::nullopt, Kind::ReportedRegions, {}};
    assert(complete.kind == Kind::Complete && complete.regions.empty() && !complete.sourcePartIndex);
    assert(unknown.kind == Kind::ReportedRegions && unknown.regions.empty() && !unknown.sourcePartIndex);
    const RuntimeRasterCoverageResourceViewV1 completeView{
        complete.imageResourceId.data(), complete.authorityResourceId.data(), nullptr,
        7U, 7U, 0U, 0U, 0U, Kind::Complete};
    const RuntimeRasterCoverageResourceViewV1 unknownView{
        unknown.imageResourceId.data(), unknown.authorityResourceId.data(), nullptr,
        7U, 7U, 0U, 0U, 0U, Kind::ReportedRegions};
    const std::array<RuntimeRasterCoverageResourceViewV1, 3> reports{view, completeView, unknownView};
    const RuntimeRasterCoverageInputViewV1 table{reports.data(), 3U, 0U};
    assert(table.reportCount == 3U && table.reports[1].kind == Kind::Complete
        && table.reports[1].regionCount == 0U
        && table.reports[2].kind == Kind::ReportedRegions && table.reports[2].regionCount == 0U);
    assert(table.reports[1].hasSourcePartIndex == 0U && table.reports[2].hasSourcePartIndex == 0U);
    assert(!absent && pixels.front() == 0 && pixels[7] == 255);

    // One normal selected frame can carry originals, affine Range geometry
    // and image coverage at the same time, without another sample owner.
    const RuntimeOriginalPartViewV1 part{pixels.data(), pixels.size()};
    original.parts = &part;
    original.partCount = 1U;
    const RuntimeOriginalInputViewV1 originals{&original, 1U};
    const RuntimeRangeGeometryViewV1 nativeGeometry{
        RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Unspecified,
        0.0, 0.0, 17.0, -6.25, -1.5, 0.25};
    RuntimeRange range;
    range.resourceId = "range";
    range.width = range.height = 2;
    range.lengthUnit = RuntimeLengthUnit::Unspecified;
    range.xyCoordinateMode = static_cast<std::int32_t>(nativeGeometry.xyCoordinateMode);
    range.xScale = nativeGeometry.xScale;
    range.yScale = nativeGeometry.yScale;
    range.xOffset = nativeGeometry.xOffset;
    range.yOffset = nativeGeometry.yOffset;
    range.zValues.owned = {10.0F, 11.0F, 12.0F, 13.0F};
    RuntimeRangeView selectedRange;
    selectedRange.resourceId = range.resourceId.c_str();
    selectedRange.width = range.width;
    selectedRange.height = range.height;
    selectedRange.zValues = range.zValues.data();
    selectedRange.lengthUnit = static_cast<std::int32_t>(range.lengthUnit);
    selectedRange.xyCoordinateMode = range.xyCoordinateMode;
    selectedRange.xScale = range.xScale;
    selectedRange.yScale = range.yScale;
    selectedRange.xOffset = range.xOffset;
    selectedRange.yOffset = range.yOffset;
    const RuntimeRangeGeometryResourceViewV1 geometry{
        range.resourceId.data(), static_cast<std::uint32_t>(range.resourceId.size()), 0U, nativeGeometry};
    assert(range.isValid() && retainRuntimeRangeGeometry(range, selectedRange, geometry));
    const auto inputGeometry = viewRuntimeRangeGeometry(range);
    assert(inputGeometry);
    const RuntimeFrameMetadataInputViewV1 combined{&originals, &*inputGeometry, &selected};
    assert(combined.originals == &originals && combined.originals->components == &original);
    assert(combined.originals->components->parts == &part && part.data == image.data);
    assert(combined.rangeGeometry == &*inputGeometry
           && std::string_view(combined.rangeGeometry->resourceId, combined.rangeGeometry->resourceIdBytes)
               == selectedRange.resourceId);
    const auto xy = nativeRangeGridXY(combined.rangeGeometry->geometry, 1, 1);
    assert(xy && (*xy)[0] == 15.5 && (*xy)[1] == -6.0);
    assert(combined.rasterCoverage == &selected && selected.reports == &view
           && view.sourcePartIndex == 0U && view.hasSourcePartIndex == 1U);
    assert(selectedRange.zValues == range.zValues.data() && image.data == pixels.data());

    const RuntimeFrameMetadataInputViewV1 noCoverage{&originals, &*inputGeometry, nullptr};
    const RuntimeFrameMetadataInputViewV1 coverageOnly{nullptr, nullptr, &selected};
    const RuntimeFrameMetadataInputViewV1 empty;
    assert(noCoverage.originals == combined.originals && noCoverage.rangeGeometry == combined.rangeGeometry
           && !noCoverage.rasterCoverage);
    assert(!coverageOnly.originals && !coverageOnly.rangeGeometry && coverageOnly.rasterCoverage == &selected);
    assert(!empty.originals && !empty.rangeGeometry && !empty.rasterCoverage);

    // Output coverage is independently reported for its own selected image
    // resources; no input coverage or original-input table is carried over.
    const auto ownedOutputRange = range;
    const auto outputGeometry = viewRuntimeRangeGeometry(ownedOutputRange);
    assert(outputGeometry && outputGeometry->resourceId == ownedOutputRange.resourceId.data());
    const RuntimeFrameMetadataOutputViewV1 outputWithoutCoverage{&*outputGeometry, nullptr};
    assert(outputWithoutCoverage.rangeGeometry == &*outputGeometry && !outputWithoutCoverage.rasterCoverage);
    const std::array<RuntimeRasterCoverageResourceViewV1, 2> outputReports{completeView, unknownView};
    const RuntimeRasterCoverageInputViewV1 outputTable{outputReports.data(), 2U, 0U};
    const RuntimeFrameMetadataOutputViewV1 reportedOutput{&*outputGeometry, &outputTable};
    constexpr std::array<std::uint8_t, 4> derivedPixels{1, 2, 3, 4};
    constexpr std::array<std::uint8_t, 4> unknownPixels{5, 6, 7, 8};
    auto ownImage = [](const RuntimeRasterCoverageValue& metadata,
                       const std::array<std::uint8_t, 4>& samples) {
        RuntimeImageResourceView value;
        value.id = metadata.imageResourceId.c_str();
        value.width = value.height = 2;
        value.channels = 1;
        value.stride = 2;
        value.bitsPerPixel = 8;
        value.data = samples.data();
        return value;
    };
    const std::array<RuntimeImageResourceView, 2> outputImages{
        ownImage(complete, derivedPixels), ownImage(unknown, unknownPixels)};
    RuntimeFrameView outputFrame;
    outputFrame.range = selectedRange;
    outputFrame.range.resourceId = ownedOutputRange.resourceId.c_str();
    outputFrame.range.zValues = ownedOutputRange.zValues.data();
    outputFrame.images = outputImages.data();
    outputFrame.imageCount = static_cast<std::int32_t>(outputImages.size());
    outputFrame.presentMask = 3U;
    assert(reportedOutput.rasterCoverage == &outputTable && outputTable.reports != selected.reports);
    assert(reportedOutput.rangeGeometry->resourceId == outputFrame.range.resourceId
           && outputFrame.range.zValues == ownedOutputRange.zValues.data());
    assert(outputFrame.imageCount == 2 && outputFrame.images[0].data == derivedPixels.data()
           && outputFrame.images[1].data == unknownPixels.data());
    for (std::size_t i = 0; i < outputImages.size(); ++i)
        assert(std::string_view(outputReports[i].imageResourceId, outputReports[i].imageResourceIdBytes)
               == outputFrame.images[i].id);
    assert(std::string_view(outputReports[0].imageResourceId, outputReports[0].imageResourceIdBytes) == "derived");
    assert(std::string_view(outputReports[0].authorityResourceId, outputReports[0].authorityResourceIdBytes) == "derived");
    assert(outputReports[0].kind == Kind::Complete && outputReports[0].regionCount == 0U);
    assert(std::string_view(outputReports[1].imageResourceId, outputReports[1].imageResourceIdBytes) == "unknown");
    assert(outputReports[1].kind == Kind::ReportedRegions && outputReports[1].regionCount == 0U);
    assert(nativeRangeGridXY(reportedOutput.rangeGeometry->geometry, 1, 1) == xy);
    return 0;
}
