// Compile the actual self-contained wrapper fragments as ordinary C++ value
// types and exercise the raster coverage process/callback metadata route.
// No generated script, runtime library or host callback validation is used.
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
#include "script/wrapper/raster_coverage.hpp"
#include "script/wrapper/frame.hpp"

namespace {

struct CallbackCapture
{
    int metadataCalls = 0;
    int legacyCalls = 0;
    bool hasMetadata = false;
    bool hasRangeGeometry = false;
    bool hasCoverage = false;
    std::string rangeId;
    DynamicFilterAbi::RuntimeRangeGeometryViewV1 geometry{};
    struct Report
    {
        std::string imageId;
        std::string authorityId;
        std::int32_t hasPart = 0;
        std::uint32_t part = 0U;
        DynamicFilterAbi::RuntimeRasterCoverageKindV1 kind =
            DynamicFilterAbi::RuntimeRasterCoverageKindV1::ReportedRegions;
        std::vector<DynamicFilterAbi::RuntimeRasterCoverageRegionViewV1> regions;
    };
    std::vector<Report> reports;

    void clearEvent()
    {
        hasMetadata = false;
        hasRangeGeometry = false;
        hasCoverage = false;
        rangeId.clear();
        geometry = {};
        reports.clear();
    }
};

void legacyCallback(const DynamicFilterOutputDestinationView*, const DynamicFilterFrameView*,
    std::uint64_t, void* userData)
{
    ++static_cast<CallbackCapture*>(userData)->legacyCalls;
}

void metadataCallback(const DynamicFilterOutputDestinationView*,
    const DynamicFilterFrameView*, const DynamicFilterFrameMetadataOutputView* metadata,
    std::uint64_t, void* userData)
{
    auto* capture = static_cast<CallbackCapture*>(userData);
    ++capture->metadataCalls;
    if (!metadata) return;
    capture->hasMetadata = true;
    if (metadata->rangeGeometry) {
        capture->hasRangeGeometry = true;
        capture->geometry = metadata->rangeGeometry->geometry;
        if (metadata->rangeGeometry->resourceId)
            capture->rangeId.assign(metadata->rangeGeometry->resourceId,
                metadata->rangeGeometry->resourceIdBytes);
    }
    if (!metadata->rasterCoverage) return;
    capture->hasCoverage = true;
    const auto& table = *metadata->rasterCoverage;
    if (!table.reports && table.reportCount != 0U) return;
    capture->reports.reserve(table.reportCount);
    for (std::uint32_t i = 0U; i < table.reportCount; ++i) {
        const auto& view = table.reports[i];
        CallbackCapture::Report report;
        if (view.imageResourceId)
            report.imageId.assign(view.imageResourceId, view.imageResourceIdBytes);
        if (view.authorityResourceId)
            report.authorityId.assign(view.authorityResourceId, view.authorityResourceIdBytes);
        report.hasPart = static_cast<std::int32_t>(view.hasSourcePartIndex);
        report.part = view.sourcePartIndex;
        report.kind = view.kind;
        if (!view.regions && view.regionCount != 0U) continue;
        report.regions.reserve(view.regionCount);
        for (std::uint32_t regionIndex = 0U; regionIndex < view.regionCount; ++regionIndex)
            report.regions.push_back(view.regions[regionIndex]);
        capture->reports.push_back(std::move(report));
    }
}

void installCallbacks(CallbackCapture& capture, const bool metadata, const bool legacy)
{
    _dynamicFilterFrameMetadataOutputCallback = metadata ? &metadataCallback : nullptr;
    _dynamicFilterFrameMetadataOutputUserData = &capture;
    _dynamicFilterFrameOutputCallback = legacy ? &legacyCallback : nullptr;
    _dynamicFilterFrameOutputUserData = &capture;
}

} // namespace

int rasterCoverageWrapperTests()
{
    const unsigned char pixels[] = {1U, 2U, 3U, 4U};
    DynamicFilterImageResourceView images[2];
    for (int index = 0; index < 2; ++index) {
        images[index].data = pixels;
        images[index].width = 2;
        images[index].height = 2;
        images[index].channels = 1;
        images[index].stride = 2;
        images[index].pixelFormat = static_cast<int>(ImagePixelFormat::Mono8);
        images[index].bitsPerPixel = 8;
        images[index].sourceFormat = 0;
        images[index].significantBits = 8;
    }
    images[0].id = "alias";
    images[0].displayName = "Alias";
    images[0].groupId = "capture";
    images[1].id = "other";
    images[1].displayName = "Other";
    images[1].groupId = "capture";

    const float rangeZ[] = {1.0F, 2.0F, 3.0F, 4.0F};
    DynamicFilterRangeView rangeView;
    rangeView.width = 2;
    rangeView.height = 2;
    rangeView.zValues = rangeZ;
    rangeView.xyCoordinateMode = static_cast<int>(DynamicFilterAbi::RuntimeRangeGeometryModeV1::UniformPhysical);
    rangeView.lengthUnit = static_cast<int>(DynamicFilterAbi::RuntimeRangeGeometryUnitV1::Millimeter);
    rangeView.xScale = rangeView.yScale = 1.0;
    rangeView.resourceId = "range.in";
    rangeView.displayName = "Input Range";
    rangeView.groupId = "capture";
    const DynamicFilterAbi::RuntimeRangeGeometryResourceViewV1 inputGeometry{
        "range.in", static_cast<std::uint32_t>(sizeof("range.in") - 1U), 0U,
        DynamicFilterAbi::RuntimeRangeGeometryViewV1{
            DynamicFilterAbi::RuntimeRangeGeometryModeV1::UniformPhysical,
            DynamicFilterAbi::RuntimeRangeGeometryUnitV1::Millimeter,
            1.0, 1.0, 0.0, 0.0, 0.0, 0.0}};

    std::string aliasId = "alias";
    std::string authorityId = "source";
    std::vector<DynamicFilterAbi::RuntimeRasterCoverageRegionViewV1> inputRegions{
        {0U, 0U, 2U, 1U, DynamicFilterAbi::RuntimeRasterCoverageStateV1::Measured, 0U},
        {0U, 1U, 1U, 1U, DynamicFilterAbi::RuntimeRasterCoverageStateV1::Unavailable, 0U}};
    const DynamicFilterAbi::RuntimeRasterCoverageResourceViewV1 inputReport{
        aliasId.c_str(), authorityId.c_str(), inputRegions.data(),
        static_cast<std::uint32_t>(aliasId.size()),
        static_cast<std::uint32_t>(authorityId.size()),
        static_cast<std::uint32_t>(inputRegions.size()), 0U, 1U,
        DynamicFilterAbi::RuntimeRasterCoverageKindV1::ReportedRegions};
    const std::string otherId = "other";
    const DynamicFilterAbi::RuntimeRasterCoverageResourceViewV1 completeInputReport{
        otherId.c_str(), otherId.c_str(), nullptr,
        static_cast<std::uint32_t>(otherId.size()),
        static_cast<std::uint32_t>(otherId.size()), 0U, 0U, 0U,
        DynamicFilterAbi::RuntimeRasterCoverageKindV1::Complete};
    const DynamicFilterAbi::RuntimeRasterCoverageResourceViewV1 inputReports[]{inputReport, completeInputReport};
    const DynamicFilterAbi::RuntimeRasterCoverageInputViewV1 inputCoverage{inputReports, 2U, 0U};

    DynamicFilterInvocationScope inputScope(nullptr, 0, 0, 0, 0, 0, 0, 0,
        &rangeView, nullptr, images, 2, nullptr, &inputGeometry, &inputCoverage);
    // The scope copies input coverage values before returning; later borrowed
    // input mutation does not change what get() exposes.
    aliasId = "changed";
    authorityId = "changed";
    inputRegions.clear();

    Frame inputFrame = get();
    if (inputFrame.rasterCoverage(-1) != nullptr || inputFrame.rasterCoverage(2) != nullptr) return 1;
    const RasterCoverage* firstInput = inputFrame.rasterCoverage();
    if (!firstInput || firstInput->imageResourceId != "alias" || firstInput->authorityResourceId != "source"
        || !firstInput->sourcePartIndex || *firstInput->sourcePartIndex != 0U
        || firstInput->complete || firstInput->regions.size() != 2U) return 2;
    if (firstInput->regions[0].column != 0U || firstInput->regions[0].row != 0U
        || firstInput->regions[0].width != 2U || firstInput->regions[0].height != 1U
        || firstInput->regions[0].state != RasterCoverageState::Measured
        || firstInput->regions[1].state != RasterCoverageState::Unavailable) return 3;
    const RasterCoverage* secondInput = inputFrame.rasterCoverage(1);
    if (!secondInput || secondInput->imageResourceId != "other" || secondInput->authorityResourceId != "other"
        || secondInput->sourcePartIndex || !secondInput->complete || !secondInput->regions.empty()) return 4;

    // Copies and clones preserve explicit declarations but never turn input
    // reports into readable or published output declarations.
    Frame copiedInput = inputFrame;
    Frame clonedInput = inputFrame.clone();
    if (copiedInput.rasterCoverage(0) != nullptr || clonedInput.rasterCoverage(0) != nullptr) return 5;

    CallbackCapture capture;
    installCallbacks(capture, true, true);
    const DynamicFilterOutputDestinationView destination = _dynamicFilterAnonymousDestination();
    publishFrame(inputFrame, destination);
    if (capture.metadataCalls != 1 || capture.legacyCalls != 0 || !capture.hasMetadata
        || !capture.hasRangeGeometry || capture.hasCoverage || !capture.reports.empty()) return 6;

    RasterCoverage report;
    report.imageResourceId = "ignored-image";
    report.authorityResourceId = "ignored-authority";
    report.sourcePartIndex = 9U;
    report.complete = false;
    report.regions = {
        {0U, 0U, 2U, 1U, RasterCoverageState::Measured},
        {0U, 1U, 1U, 1U, RasterCoverageState::Unavailable}};
    Frame output = inputFrame;
    // Input coverage was dropped by the copy; add it back only to verify the
    // explicit output declaration still wins and uses its own authority.
    if (output.rasterCoverage(0) != nullptr) return 7;
    output.setRasterCoverage(0, report);
    const RasterCoverage* attached = output.rasterCoverage(0);
    if (!attached || attached->imageResourceId != "alias" || attached->authorityResourceId != "alias"
        || attached->sourcePartIndex || attached->complete || attached->regions.size() != 2U) return 8;
    capture.clearEvent();
    capture.metadataCalls = 0;
    capture.legacyCalls = 0;
    publishFrame(output, destination);
    if (capture.metadataCalls != 1 || capture.legacyCalls != 0 || !capture.hasMetadata
        || !capture.hasRangeGeometry || capture.rangeId != "range.in"
        || !capture.hasCoverage || capture.reports.size() != 1U) return 9;
    const auto& published = capture.reports[0];
    if (published.imageId != "alias" || published.authorityId != "alias"
        || published.hasPart != 0 || published.part != 0U
        || published.kind != DynamicFilterAbi::RuntimeRasterCoverageKindV1::ReportedRegions
        || published.regions.size() != 2U) return 10;
    if (published.regions[0].column != 0U || published.regions[0].row != 0U
        || published.regions[0].width != 2U || published.regions[0].height != 1U
        || published.regions[0].state != DynamicFilterAbi::RuntimeRasterCoverageStateV1::Measured
        || published.regions[0].reserved != 0U
        || published.regions[1].state != DynamicFilterAbi::RuntimeRasterCoverageStateV1::Unavailable) return 11;

    // Attaching on another image indexes the matching image resource.
    RasterCoverage complete;
    complete.complete = true;
    output.setRasterCoverage(1, complete);
    capture.clearEvent();
    capture.metadataCalls = 0;
    publishFrame(output, destination);
    if (!capture.hasCoverage || capture.reports.size() != 2U
        || capture.reports[1].imageId != "other" || capture.reports[1].authorityId != "other"
        || capture.reports[1].kind != DynamicFilterAbi::RuntimeRasterCoverageKindV1::Complete
        || !capture.reports[1].regions.empty()) return 12;

    // Replacing a report clears its old regions and kind; an empty reported
    // list remains an explicit all-Unknown report.
    RasterCoverage emptyReport;
    emptyReport.complete = false;
    output.setRasterCoverage(0, emptyReport);
    capture.clearEvent();
    capture.metadataCalls = 0;
    publishFrame(output, destination);
    if (!capture.hasCoverage || capture.reports.size() != 2U
        || capture.reports[0].kind != DynamicFilterAbi::RuntimeRasterCoverageKindV1::ReportedRegions
        || !capture.reports[0].regions.empty()) return 13;

    // Invalid image indices are rejected without changing existing coverage.
    bool rejectedNegative = false;
    try { output.setRasterCoverage(-1, report); } catch (const std::out_of_range&) { rejectedNegative = true; }
    bool rejectedBeyond = false;
    try { output.setRasterCoverage(2, report); } catch (const std::out_of_range&) { rejectedBeyond = true; }
    if (!rejectedNegative || !rejectedBeyond || output.rasterCoverage(0) == nullptr
        || output.rasterCoverage(0)->complete || !output.rasterCoverage(0)->regions.empty()) return 14;

    // Clones preserve explicit declarations, while replacing the image
    // collection clears stale explicit coverage.
    Frame clonedOutput = output.clone();
    if (!clonedOutput.rasterCoverage(0) || !clonedOutput.rasterCoverage(1)) return 15;
    Frame replaced;
    replaced.addImage("old", Image::create(2, 2, ImagePixelFormat::Mono8));
    replaced.setRasterCoverage(0, complete);
    if (replaced.rasterCoverage(0) == nullptr) return 16;
    replaced.setImage(Image::create(2, 2, ImagePixelFormat::Mono8));
    if (replaced.rasterCoverage(0) != nullptr) return 16;
    capture.clearEvent();
    capture.metadataCalls = 0;
    publishFrame(replaced, destination);
    if (capture.metadataCalls != 1 || capture.legacyCalls != 0 || capture.hasMetadata
        || capture.hasRangeGeometry || capture.hasCoverage) return 17;

    // Setting an output image from an input image does not carry input
    // coverage either.
    Frame imageOnly = inputFrame;
    imageOnly.setImage(inputFrame.image(0));
    capture.clearEvent();
    capture.metadataCalls = 0;
    publishFrame(imageOnly, destination);
    if (capture.metadataCalls != 1 || capture.legacyCalls != 0 || !capture.hasMetadata
        || !capture.hasRangeGeometry || capture.hasCoverage) return 20;

    // Coverage without Range geometry still reaches the metadata callback with
    // exactly one report and a null geometry companion.
    Frame coverageOnly;
    coverageOnly.addImage("coverage-only", Image::create(2, 2, ImagePixelFormat::Mono8));
    coverageOnly.setRasterCoverage(0, complete);
    capture.clearEvent();
    capture.metadataCalls = 0;
    publishFrame(coverageOnly, destination);
    if (capture.metadataCalls != 1 || capture.legacyCalls != 0 || !capture.hasMetadata
        || capture.hasRangeGeometry || !capture.hasCoverage || capture.reports.size() != 1U
        || capture.reports[0].imageId != "coverage-only"
        || capture.reports[0].authorityId != "coverage-only"
        || capture.reports[0].kind != DynamicFilterAbi::RuntimeRasterCoverageKindV1::Complete) return 18;

    // A mutable reference may be retained across a declaration. Reading or
    // editing pixels keeps the report, but assigning a different image clears it.
    Image& slot = inputFrame.image(0);
    if (slot.at(0, 0) != 1U || !inputFrame.rasterCoverage(0)) return 21;
    slot.mutableAt(0, 0) = 7U;
    if (slot.at(0, 0) != 7U || !inputFrame.rasterCoverage(0)) return 22;
    const Image sameSize = Image::create(2, 2, ImagePixelFormat::Mono8);
    slot = sameSize;
    if (inputFrame.rasterCoverage(0) || !inputFrame.rasterCoverage(1)) return 23;

    // Old regions could still fit an unrelated grid, or invalidate a smaller
    // one. Neither replacement may publish them or affect the second image.
    inputFrame.setRasterCoverage(1, complete);
    for (const bool smaller : {false, true}) {
        inputFrame.setRasterCoverage(0, report);
        slot.setSample(0, 0, 9.0);
        if (!inputFrame.rasterCoverage(0)) return 24;
        if (smaller) slot = Image::create(1, 1, ImagePixelFormat::Mono8);
        else slot = sameSize;
        const Frame copied = inputFrame;
        const Frame cloned = inputFrame.clone();
        for (const Frame* frame : {static_cast<const Frame*>(&inputFrame), &copied, &cloned}) {
            if (frame->rasterCoverage(0) || !frame->rasterCoverage(1)) return 25;
            capture.clearEvent();
            capture.metadataCalls = 0;
            publishFrame(*frame, destination);
            if (capture.metadataCalls != 1 || capture.legacyCalls != 0 || !capture.hasRangeGeometry
                || capture.reports.size() != 1U || capture.reports[0].imageId != "other") return 26;
        }
    }
    inputFrame.setRasterCoverage(0, complete);
    capture.clearEvent();
    publishFrame(inputFrame, destination);
    if (capture.reports.size() != 2U || capture.reports[0].imageId != "alias"
        || capture.reports[0].authorityId != "alias" || capture.reports[0].hasPart) return 27;

    // The legacy callback cannot represent explicit coverage; refuse instead of
    // silently dropping it or emitting a second event.
    installCallbacks(capture, false, true);
    bool rejectedLegacy = false;
    try { publishFrame(coverageOnly, destination); }
    catch (const std::runtime_error& error) {
        rejectedLegacy = std::string(error.what()).find("Raster coverage requires the frame metadata output callback")
            != std::string::npos;
    }
    if (!rejectedLegacy || capture.legacyCalls != 0) return 19;
    installCallbacks(capture, false, false);
    return 0;
}
