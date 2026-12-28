// Ordinary data-only contract. No entry, dispatch, runtime or generated script.
#ifdef NDEBUG
#undef NDEBUG
#endif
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
    return 0;
}
