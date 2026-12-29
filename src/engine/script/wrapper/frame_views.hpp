using DynamicFilterRangeView = DynamicFilterAbi::RuntimeRangeView;
using DynamicFilterPointCloudView = DynamicFilterAbi::RuntimePointCloudView;
using DynamicFilterImageResourceView = DynamicFilterAbi::RuntimeImageResourceView;
using DynamicFilterOriginalAttributeView = DynamicFilterAbi::RuntimeOriginalAttributeViewV1;
using OriginalAttributeType = DynamicFilterAbi::RuntimeOriginalAttributeTypeV1;
using DynamicFilterOriginalComponentView = DynamicFilterAbi::RuntimeOriginalComponentViewV1;
using DynamicFilterOriginalInputView = DynamicFilterAbi::RuntimeOriginalInputViewV1;
using DynamicFilterRangeGeometryResourceView = DynamicFilterAbi::RuntimeRangeGeometryResourceViewV1;
using DynamicFilterRasterCoverageState = DynamicFilterAbi::RuntimeRasterCoverageStateV1;
using DynamicFilterRasterCoverageKind = DynamicFilterAbi::RuntimeRasterCoverageKindV1;
using DynamicFilterRasterCoverageRegionView = DynamicFilterAbi::RuntimeRasterCoverageRegionViewV1;
using DynamicFilterRasterCoverageResourceView = DynamicFilterAbi::RuntimeRasterCoverageResourceViewV1;
using DynamicFilterRasterCoverageInputView = DynamicFilterAbi::RuntimeRasterCoverageInputViewV1;
using DynamicFilterFrameMetadataInputView = DynamicFilterAbi::RuntimeFrameMetadataInputViewV1;
using DynamicFilterFrameMetadataOutputView = DynamicFilterAbi::RuntimeFrameMetadataOutputViewV1;
using DynamicFilterFrameView = DynamicFilterAbi::RuntimeFrameView;
using DynamicFilterOutputDestinationView = DynamicFilterAbi::RuntimeOutputDestinationView;
static DynamicFilterOutputDestinationView _dynamicFilterAnonymousDestination() { return DynamicFilterOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U}; }
static DynamicFilterOutputDestinationView _dynamicFilterNamedDestination(std::uint8_t kind, const char* name) { DynamicFilterOutputDestinationView view; view.kind=kind; view.ordinal=0; view.name=name; view.nameByteCount=name ? static_cast<std::uint32_t>(std::strlen(name)) : 0U; return view; }
using DynamicFilterFrameOutputCallback = void (*)(const DynamicFilterOutputDestinationView*, const DynamicFilterFrameView*, std::uint64_t, void*);
static DynamicFilterFrameOutputCallback _dynamicFilterFrameOutputCallback = nullptr;
static void* _dynamicFilterFrameOutputUserData = nullptr;
using DynamicFilterFrameMetadataOutputCallback = void (*)(const DynamicFilterOutputDestinationView*, const DynamicFilterFrameView*, const DynamicFilterFrameMetadataOutputView*, std::uint64_t, void*);
static DynamicFilterFrameMetadataOutputCallback _dynamicFilterFrameMetadataOutputCallback = nullptr;
static void* _dynamicFilterFrameMetadataOutputUserData = nullptr;
