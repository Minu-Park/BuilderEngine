struct DynamicFilterOutputDestinationView { std::uint8_t kind=0; std::uint8_t reserved[3]={}; std::uint32_t ordinal=0; const char* name=nullptr; std::uint32_t nameByteCount=0; };
static DynamicFilterOutputDestinationView _dynamicFilterAnonymousDestination() { return DynamicFilterOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U}; }
static DynamicFilterOutputDestinationView _dynamicFilterNamedDestination(std::uint8_t kind, const char* name) { DynamicFilterOutputDestinationView view; view.kind=kind; view.ordinal=0; view.name=name; view.nameByteCount=name ? static_cast<std::uint32_t>(std::strlen(name)) : 0U; return view; }
using DynamicFilterFrameOutputCallback = void (*)(const DynamicFilterOutputDestinationView*, const struct DynamicFilterFrameView*, std::uint64_t, void*);
static DynamicFilterFrameOutputCallback _dynamicFilterFrameOutputCallback = nullptr;
static void* _dynamicFilterFrameOutputUserData = nullptr;
struct DynamicFilterRangeView { std::int32_t width = 0; std::int32_t height = 0; const float* zValues = nullptr; const unsigned char* validMask = nullptr; const unsigned char* intensityMask = nullptr; const unsigned char* confidenceMask = nullptr; const float* intensity = nullptr; const float* confidence = nullptr; const float* xValues = nullptr; const float* yValues = nullptr; const unsigned char* rgb = nullptr; std::int32_t lengthUnit = 0; std::int32_t xyCoordinateMode = 0; double xScale = 1.0; double yScale = 1.0; double zScale = 1.0; double xOffset = 0.0; double yOffset = 0.0; double zOffset = 0.0; const char* resourceId=nullptr; const char* displayName=nullptr; const char* groupId=nullptr; };
struct DynamicFilterPointCloudView { const float* xyz = nullptr; const unsigned char* rgb = nullptr; std::int32_t pointCount = 0; std::int32_t pointStep = 12; std::int32_t rgbByteCount = 0; std::int32_t coordinateUnit = 0; const char* resourceId=nullptr; const char* displayName=nullptr; const char* groupId=nullptr; };
struct DynamicFilterImageResourceView {
    const unsigned char* data=nullptr;
    std::int32_t width=0,height=0,channels=0,stride=0,pixelFormat=0,bitsPerPixel=0,sourceFormat=0,bitAlignment=0;
    const char* id=nullptr; const char* displayName=nullptr; const char* groupId=nullptr; const char* registeredResourceId=nullptr;
    std::int32_t registration=0;
};
struct DynamicFilterFrameView {
    struct Image { const unsigned char* data=nullptr; std::int32_t width=0,height=0,channels=0,stride=0,pixelFormat=0,bitsPerPixel=0,sourceFormat=0; } image;
    DynamicFilterRangeView range; DynamicFilterPointCloudView pointCloud; std::uint32_t presentMask=0;
    const DynamicFilterImageResourceView* images=nullptr; std::int32_t imageCount=0;
};
