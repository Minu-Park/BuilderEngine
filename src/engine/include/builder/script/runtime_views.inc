// The view structs of the generated-library C ABI: the only definition, shared
// by builder/script/runtime.hpp and the generated script source, which embeds
// this text. Each includer supplies the enclosing namespace, <cstdint> and the
// ABI rules in docs/architecture.md ("Version compatibility contract").

/**
 * @brief Borrowed, C-layout organized range view.
 * @note Used for process input and frame output.
 */
struct RuntimeRangeView
{
    std::int32_t width = 0;
    std::int32_t height = 0;
    const float* zValues = nullptr;
    const unsigned char* validMask = nullptr;
    const unsigned char* intensityMask = nullptr;
    const unsigned char* confidenceMask = nullptr;
    const float* intensity = nullptr;
    const float* confidence = nullptr;
    const float* xValues = nullptr;
    const float* yValues = nullptr;
    const unsigned char* rgb = nullptr;
    std::int32_t lengthUnit = 0; // RuntimeLengthUnit
    std::int32_t xyCoordinateMode = 0;
    double xScale = 1.0;
    double yScale = 1.0;
    double zScale = 1.0;
    double xOffset = 0.0;
    double yOffset = 0.0;
    double zOffset = 0.0;
    const char* resourceId = nullptr;
    const char* displayName = nullptr;
    const char* groupId = nullptr;
};

/**
 * @brief Borrowed unorganized point geometry view.
 * @note Used for process input and frame output.
 */
struct RuntimePointCloudView
{
    const float* xyz = nullptr;
    const unsigned char* rgb = nullptr;
    std::int32_t pointCount = 0;
    std::int32_t pointStep = static_cast<std::int32_t>(sizeof(float) * 3U);
    std::int32_t rgbByteCount = 0;
    std::int32_t coordinateUnit = 0;
    const char* resourceId = nullptr;
    const char* displayName = nullptr;
    const char* groupId = nullptr;
};

/** @brief Fixed-layout borrowed image resource with exact sample metadata. */
struct RuntimeImageResourceView
{
    const unsigned char* data = nullptr;
    std::int32_t width = 0, height = 0, channels = 0, stride = 0, pixelFormat = 0, bitsPerPixel = 0, sourceFormat = 0;
    std::int32_t packing = 0;
    const char* id = nullptr;
    const char* displayName = nullptr;
    const char* groupId = nullptr;
    const char* registeredResourceId = nullptr;
    std::int32_t registration = 0;
    /**
     * @brief Bits of each sample that carry the value, such as 12 for a Mono12 image stored as Mono16; 0 is unknown.
     * @note Fills the former tail padding, so the size of the struct is that of 1.0.0. A library written before this
     *       field leaves it undefined; see kImageSignificantBitsSymbolName.
     */
    std::int32_t significantBits = 0;
};

/** Versioned optional read-only original source input. No existing view layout changes. */
struct RuntimeOriginalPartViewV1
{
    const unsigned char* data = nullptr;
    std::uint64_t byteCount = 0U;
};

/** Generic capture attributes supplied by the source engine; no calibration model is defined here. */
enum class RuntimeOriginalAttributeTypeV1 : std::uint8_t { Real = 0U, Integer = 1U, Boolean = 2U, Text = 3U };

struct RuntimeOriginalAttributeViewV1
{
    const char* name = nullptr;
    const char* unit = nullptr;
    const char* text = nullptr;
    std::int64_t integer = 0;
    double real = 0.0;
    std::uint32_t nameBytes = 0U;
    std::uint32_t unitBytes = 0U;
    std::uint32_t textBytes = 0U;
    RuntimeOriginalAttributeTypeV1 type = RuntimeOriginalAttributeTypeV1::Real;
};

struct RuntimeOriginalComponentViewV1
{
    const char* id = nullptr;
    // Opaque descriptor owned and encoded by the source engine (not an ABI-native struct).
    const unsigned char* layoutRecord = nullptr;
    std::uint64_t layoutRecordBytes = 0U;
    const RuntimeOriginalPartViewV1* parts = nullptr;
    std::uint32_t partCount = 0U;
    const RuntimeOriginalAttributeViewV1* attributes = nullptr;
    std::uint32_t attributeCount = 0U;
};

struct RuntimeOriginalInputViewV1
{
    const RuntimeOriginalComponentViewV1* components = nullptr;
    std::uint32_t componentCount = 0U;
};

/** @brief Fixed-width C ABI view for one atomic frame callback. */
struct RuntimeFrameView
{
    struct Image
    {
        const unsigned char* data = nullptr;
        std::int32_t width = 0;
        std::int32_t height = 0;
        std::int32_t channels = 0;
        std::int32_t stride = 0;
        std::int32_t pixelFormat = 0;
        std::int32_t bitsPerPixel = 0;
        std::int32_t sourceFormat = 0;
    } image;
    /** Same layout as the process-input range view. */
    using Range = RuntimeRangeView;
    /** Same layout as the process-input point-cloud view. */
    using PointCloud = RuntimePointCloudView;
    Range range;
    PointCloud pointCloud;
    std::uint32_t presentMask = 0;
    const RuntimeImageResourceView* images = nullptr;
    std::int32_t imageCount = 0;
};

/**
 * @brief Bounded fixed-width destination descriptor carried across the C ABI.
 * @details `kind` is an OutputKind value. Anonymous destinations carry
 *          ordinal zero here (the invocation collector assigns the ordinal)
 *          and no name bytes. Named destinations carry bounded UTF-8 name
 *          bytes without a required NUL terminator; `nameByteCount` is the
 *          exact byte count and may be zero only for anonymous destinations.
 */
struct RuntimeOutputDestinationView
{
    std::uint8_t kind = 0;
    std::uint8_t reserved[3] = {};
    std::uint32_t ordinal = 0;
    const char* name = nullptr;
    std::uint32_t nameByteCount = 0;
};
