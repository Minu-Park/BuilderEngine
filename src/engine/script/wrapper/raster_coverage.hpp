namespace {
enum class RasterCoverageState : std::uint32_t { Unknown=0U, Measured=1U, Unavailable=2U };
struct RasterCoverageRegion {
    std::uint64_t column=0U;
    std::uint64_t row=0U;
    std::uint64_t width=0U;
    std::uint64_t height=0U;
    RasterCoverageState state=RasterCoverageState::Unknown;
};
struct RasterCoverage {
    std::string imageResourceId;
    std::string authorityResourceId;
    std::optional<std::uint32_t> sourcePartIndex;
    bool complete=false;
    std::vector<RasterCoverageRegion> regions;
};
static std::string _dynamicFilterRasterCoverageText(const char* data,std::uint32_t bytes) {
    return data && bytes!=0U ? std::string(data,bytes) : std::string();
}
static std::vector<RasterCoverage> _dynamicFilterCopyRasterCoverageInput(const DynamicFilterRasterCoverageInputView* input) {
    std::vector<RasterCoverage> result;
    if(!input || !input->reports || input->reportCount==0U) return result;
    result.reserve(input->reportCount);
    for(std::uint32_t index=0; index<input->reportCount; ++index) {
        const auto& source=input->reports[index];
        if(source.kind!=DynamicFilterRasterCoverageKind::ReportedRegions && source.kind!=DynamicFilterRasterCoverageKind::Complete) continue;
        if(!source.regions && source.regionCount!=0U) continue;
        RasterCoverage report;
        report.imageResourceId=_dynamicFilterRasterCoverageText(source.imageResourceId,source.imageResourceIdBytes);
        report.authorityResourceId=_dynamicFilterRasterCoverageText(source.authorityResourceId,source.authorityResourceIdBytes);
        if(source.hasSourcePartIndex!=0U) report.sourcePartIndex=source.sourcePartIndex;
        report.complete=source.kind==DynamicFilterRasterCoverageKind::Complete;
        report.regions.reserve(source.regionCount);
        for(std::uint32_t regionIndex=0; regionIndex<source.regionCount; ++regionIndex) {
            const auto& sourceRegion=source.regions[regionIndex];
            RasterCoverageRegion region;
            region.column=sourceRegion.column;
            region.row=sourceRegion.row;
            region.width=sourceRegion.width;
            region.height=sourceRegion.height;
            region.state=static_cast<RasterCoverageState>(sourceRegion.state);
            report.regions.push_back(region);
        }
        result.push_back(std::move(report));
    }
    return result;
}
} // namespace
