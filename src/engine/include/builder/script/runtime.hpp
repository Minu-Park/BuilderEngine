#pragma once

// Qt-free, transport-agnostic script runtime: generated-library loading
// and invocation, @init/@release lifecycle, parameters, and
// typed outputs/failures, driven by any host with borrowed input views
// and output callbacks. Isolation (worker processes, transport) is host
// policy and stays out of this header; see `docs/architecture.md`.
//
// Ported from Playground `src/Script/Runtime/ScriptRuntime.{h,cpp}`;
// QString became UTF-8 `std::string`. The ABI-facing view structs live
// in runtime_views.inc, which the generated wrapper embeds as well;
// static_asserts below pin their layout.

#include "builder/script/abi.hpp"
#include "builder/script/frame_metadata.hpp"
#include "builder/script/output_destination.hpp"
#include "builder/script/range_geometry.hpp"
#include "builder/version.hpp"

// The native loader is a private implementation detail
// (`src/engine/runtime/library_loader.hpp`, never installed); the
// destructor and methods that touch it live in runtime.cpp, where the
// complete type is visible.
namespace builder::script::detail {
class LibraryLoader;
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace builder::script {

/** @brief Fixed invocation-local failure reasons; no script diagnostics are carried here. */
enum class ProcessFailureCode : std::uint8_t
{
    None = 0,
    RuntimeFailed,
    OutputRefused
};

/** @return A stable tag for a known fault, or nullptr when the reason is unavailable. */
[[nodiscard]] constexpr const char* processFailureCodeName(ProcessFailureCode code) noexcept
{
    switch (code) {
    case ProcessFailureCode::RuntimeFailed: return "runtime-failed";
    case ProcessFailureCode::OutputRefused: return "output-refused";
    case ProcessFailureCode::None: break;
    }
    return nullptr;
}

/**
 * @brief Decides whether a generated library may be loaded by a runtime.
 * @details Pure predicate over the exported semantic versions
 * (`MAJOR.MINOR.PATCH`) and full build identities (`builder::kVersion` /
 * `builder::kBuildIdentity` on the runtime side, the library's own
 * `builder_engine_version` / `builder_engine_build_identity` exports on the
 * library side). Missing (empty) or malformed versions or identities are
 * never compatible. From 1.0.0 onward the rule is: a runtime accepts a
 * library from the same major whose minor is not newer than its own
 * (patch and build identity are ignored). Before 1.0.0 only an exact
 * build-identity match is accepted, because pre-1.0 minors may break
 * anything. `Runtime::loadLibrary` applies this predicate transactionally.
 */
[[nodiscard]] bool isCompatible(std::string_view libraryVersion, std::string_view libraryIdentity,
                                std::string_view runtimeVersion, std::string_view runtimeIdentity);

/** Copies a callback image into consumer-owned storage; independent outputs originate outside a process invocation. */
using ImageSnapshotFactory = std::function<std::shared_ptr<const std::uint8_t>(
    const unsigned char*, std::size_t, bool independent)>;

/**
 * @brief Read-only sample array that is owned privately or borrowed from shared output storage.
 * @details A borrowed array keeps its shared owner alive; `data()` and `size()` observe it in
 *          place. The runtime installs shared storage only for the worker output path; the
 *          embedded runtime keeps the owned form.
 */
template <typename T>
struct RuntimeSamples
{
    std::shared_ptr<const void> owner;
    const T* borrowed = nullptr;
    std::size_t borrowedCount = 0;
    std::vector<T> owned;

    [[nodiscard]] bool isBorrowed() const noexcept { return borrowed != nullptr; }
    [[nodiscard]] bool empty() const noexcept { return size() == 0U; }
    [[nodiscard]] std::size_t size() const noexcept { return borrowed ? borrowedCount : owned.size(); }
    [[nodiscard]] const T* data() const noexcept { return borrowed ? borrowed : owned.data(); }
    [[nodiscard]] const T& operator[](const std::size_t index) const noexcept { return data()[index]; }

    [[nodiscard]] std::vector<T> toVector() const
    {
        return size() == 0U ? std::vector<T>{} : std::vector<T>(data(), data() + size());
    }
};

/**
 * @brief One shared output block for the sample arrays of one callback frame.
 * @details `data` is writable only while the runtime copies each array once; every
 *          returned array keeps `owner` alive. An empty block refuses the output.
 */
struct RuntimeSampleStorage
{
    std::shared_ptr<void> owner;
    std::uint8_t* data = nullptr;
    std::size_t bytes = 0;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return owner != nullptr && data != nullptr && bytes != 0U;
    }
};

/** @brief Copies one callback frame's sample arrays once into shared output storage. */
using SampleStorageFactory = std::function<RuntimeSampleStorage(std::size_t, bool)>;

/** @brief One interactive parameter exposed by a generated script runtime. */
struct RuntimeParameterSpec
{
    std::string name;
    double minValue = 0.0;
    double maxValue = 100.0;
    double defaultValue = 0.0;
    int decimals = 0;
};

/**
 * @brief Owned image payload returned by a generated script.
 *
 * The payload contains only neutral image metadata. Consumers decide how to
 * translate it into their own presentation or processing-frame contract.
 */
struct RuntimeImage
{
    std::shared_ptr<const std::uint8_t> storage;
    std::size_t size = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    int bitsPerPixel = 0;
    int pixelFormat = 0;
    int sourceFormat = 0;

    [[nodiscard]] const std::uint8_t* data() const noexcept
    {
        return storage.get();
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        return data() != nullptr
            && size > 0
            && width > 0
            && height > 0
            && stride > 0
            && pixelFormat != 0;
    }
};

/** @brief Length units used by neutral organized range payloads. */
enum class RuntimeLengthUnit : std::uint8_t
{
    Millimeter = 0,
    Micrometer = 1,
    Nanometer = 2,
    Unspecified = 3 // Owned geometry-aware data only; legacy C views retain their 0..2 domain.
};

#include "builder/script/runtime_views.inc"

/** @brief Organized range payload emitted by a generated script. */
struct RuntimeRange
{
    std::string resourceId, displayName, groupId;
    RuntimeSamples<float> zValues;
    RuntimeSamples<unsigned char> validMask;
    RuntimeSamples<unsigned char> intensityMask;
    RuntimeSamples<unsigned char> confidenceMask;
    RuntimeSamples<float> intensity;
    RuntimeSamples<float> confidence;
    RuntimeSamples<float> xValues;
    RuntimeSamples<float> yValues;
    RuntimeSamples<unsigned char> rgb;
    int width = 0;
    int height = 0;
    RuntimeLengthUnit lengthUnit = RuntimeLengthUnit::Millimeter;
    int xyCoordinateMode = 0;
    double xScale = 1.0;
    double yScale = 1.0;
    double zScale = 1.0;
    double xOffset = 0.0;
    double yOffset = 0.0;
    double zOffset = 0.0;

    // Optional native calibration retained by value in this C++ owned payload.
    // A present record belongs to resourceId and matches the selected range's
    // native mode, unit, X/Y scales and offsets. Z calibration and arrays keep
    // their existing shared unit and sample owners. No new C view, invocation,
    // callback or legacy projection is introduced by this member alone.
    std::optional<RuntimeRangeGeometryViewV1> geometry;

    [[nodiscard]] bool isValid() const noexcept
    {
        return width > 0 && height > 0
            && zValues.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height)
            && (validMask.empty() || validMask.size() == zValues.size())
            && (intensityMask.empty() || intensityMask.size() == zValues.size())
            && (confidenceMask.empty() || confidenceMask.size() == zValues.size())
            && (intensity.empty() || intensity.size() == zValues.size())
            && (confidence.empty() || confidence.size() == zValues.size())
            && (xValues.empty() == yValues.empty())
            && (xValues.empty() || xValues.size() == zValues.size())
            && (yValues.empty() || yValues.size() == zValues.size())
            && (rgb.empty() || rgb.size() == zValues.size() * 3U);
    }
};

/** @brief Point geometry emitted by a generated script. */
struct RuntimePointCloud
{
    std::string resourceId, displayName, groupId;
    RuntimeSamples<float> xyz;
    RuntimeSamples<unsigned char> rgb;
    RuntimeLengthUnit coordinateUnit = RuntimeLengthUnit::Millimeter;

    [[nodiscard]] bool isValid() const noexcept
    {
        return xyz.size() >= 3U
            && xyz.size() % 3U == 0U
            && (rgb.empty() || rgb.size() == (xyz.size() / 3U) * 3U);
    }
};

/** @brief Owned identity of an image resource, independent of viewer titles. */
struct RuntimeResourceDescriptor
{
    std::string id, displayName, groupId, registeredResourceId;
    std::int32_t registration = 0;
};

/** @brief One owned output image and its stable identity. */
struct RuntimeImageResource
{
    RuntimeResourceDescriptor descriptor;
    RuntimeImage image;
    std::int32_t packing = 0;
    std::int32_t significantBits = 0; // Bits of each sample that carry the value; 0 is unknown.
};

/** @brief One atomic owned frame snapshot emitted by a generated script. */
struct RuntimeFrame
{
    std::optional<RuntimeImage> image;
    std::vector<RuntimeImageResource> images;
    std::optional<RuntimeRange> range;
    std::optional<RuntimePointCloud> pointCloud;
    /** Owned raster coverage reports for selected output images; empty means no assertion. */
    std::vector<RuntimeRasterCoverageValue> rasterCoverage;

    [[nodiscard]] bool isValid() const noexcept
    {
        return (!images.empty() && std::all_of(images.begin(), images.end(), [](const auto& value) { return value.image.isValid() && !value.descriptor.id.empty(); }))
            || (image && image->isValid())
            || (range && range->isValid())
            || (pointCloud && pointCloud->isValid());
    }
};

/**
 * @brief Bounded invocation-local image-resource view buffer.
 * @details Stores up to `kInlineCapacity` views inline so warm per-frame dispatch allocates nothing
 *          on the heap; larger batches (up to the runtime 1024-image ceiling) spill into an owned vector.
 */
class RuntimeImageViewBuffer final
{
public:
    static constexpr std::size_t kInlineCapacity = 16U;
    using value_type = RuntimeImageResourceView;
    using iterator = RuntimeImageResourceView*;
    using const_iterator = const RuntimeImageResourceView*;

    RuntimeImageViewBuffer() noexcept = default;
    RuntimeImageViewBuffer(const RuntimeImageViewBuffer& other)
    {
        assignFrom(other);
    }
    RuntimeImageViewBuffer(RuntimeImageViewBuffer&& other) noexcept
    {
        moveFrom(std::move(other));
    }
    RuntimeImageViewBuffer& operator=(const RuntimeImageViewBuffer& other)
    {
        if (this != &other) assignFrom(other);
        return *this;
    }
    RuntimeImageViewBuffer& operator=(RuntimeImageViewBuffer&& other) noexcept
    {
        if (this != &other) moveFrom(std::move(other));
        return *this;
    }
    RuntimeImageViewBuffer& operator=(std::initializer_list<RuntimeImageResourceView> init)
    {
        clear();
        for (const auto& item : init) push_back(item);
        return *this;
    }

    void clear() noexcept
    {
        _size = 0U;
        _overflow.clear();
    }

    void push_back(const RuntimeImageResourceView& item)
    {
        if (_size < kInlineCapacity && _overflow.empty()) {
            _inlineStorage[_size++] = item;
            return;
        }
        if (_overflow.empty()) {
            _overflow.assign(_inlineStorage.begin(), _inlineStorage.begin() + static_cast<std::ptrdiff_t>(_size));
        }
        _overflow.push_back(item);
        ++_size;
    }

    [[nodiscard]] bool empty() const noexcept { return _size == 0U; }
    [[nodiscard]] std::size_t size() const noexcept { return _size; }
    [[nodiscard]] const RuntimeImageResourceView* data() const noexcept
    {
        if (_size == 0U) return nullptr;
        return _overflow.empty() ? _inlineStorage.data() : _overflow.data();
    }
    [[nodiscard]] RuntimeImageResourceView* data() noexcept
    {
        if (_size == 0U) return nullptr;
        return _overflow.empty() ? _inlineStorage.data() : _overflow.data();
    }
    [[nodiscard]] const_iterator begin() const noexcept { return data(); }
    [[nodiscard]] const_iterator end() const noexcept { return data() ? data() + _size : nullptr; }
    [[nodiscard]] iterator begin() noexcept { return data(); }
    [[nodiscard]] iterator end() noexcept { return data() ? data() + _size : nullptr; }
    [[nodiscard]] RuntimeImageResourceView& back() noexcept { return data()[_size - 1U]; }
    [[nodiscard]] const RuntimeImageResourceView& back() const noexcept { return data()[_size - 1U]; }
    [[nodiscard]] RuntimeImageResourceView& operator[](const std::size_t index) noexcept { return data()[index]; }
    [[nodiscard]] const RuntimeImageResourceView& operator[](const std::size_t index) const noexcept
    {
        return data()[index];
    }

private:
    void assignFrom(const RuntimeImageViewBuffer& other)
    {
        _size = other._size;
        if (other._overflow.empty()) {
            _overflow.clear();
            for (std::size_t i = 0; i < _size; ++i) _inlineStorage[i] = other._inlineStorage[i];
        } else {
            _overflow = other._overflow;
        }
    }

    void moveFrom(RuntimeImageViewBuffer&& other) noexcept
    {
        _size = other._size;
        if (other._overflow.empty()) {
            _overflow.clear();
            for (std::size_t i = 0; i < _size; ++i) _inlineStorage[i] = other._inlineStorage[i];
        } else {
            _overflow = std::move(other._overflow);
        }
        other._size = 0U;
    }

    std::array<RuntimeImageResourceView, kInlineCapacity> _inlineStorage{};
    std::vector<RuntimeImageResourceView> _overflow;
    std::size_t _size = 0U;
};

/**
 * @brief Read-only frame view passed to one generated script invocation.
 * @note Pointers remain owned by the consumer for the duration of `process`.
 */
struct RuntimeInput
{
    const unsigned char* imageData = nullptr;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t channels = 0;
    std::int32_t stride = 0;
    std::int32_t pixelFormat = 0;
    std::int32_t bitsPerPixel = 0;
    std::int32_t sourceFormat = 0;

    RuntimeRangeView range;
    RuntimePointCloudView pointCloud;
    RuntimeImageViewBuffer images;
    /** Optional native geometry companion of the selected `range` resource. */
    std::optional<RuntimeRangeGeometryViewV1> rangeGeometry;
    /** Optional selected-image raster coverage reports; empty means no assertion. */
    std::vector<RuntimeRasterCoverageValue> rasterCoverage;
};

// Layout pins for the ABI-facing view structs. The generated wrapper embeds
// the same definitions, so both sides always agree within one build; these
// asserts catch a change that would break libraries built by another version.
static_assert(std::is_standard_layout_v<RuntimeRangeView>);
static_assert(std::is_standard_layout_v<RuntimePointCloudView>);
static_assert(std::is_standard_layout_v<RuntimeImageResourceView>);
static_assert(std::is_standard_layout_v<RuntimeFrameView>);
static_assert(std::is_standard_layout_v<RuntimeOutputDestinationView>);
static_assert(offsetof(RuntimeRangeView, width) == 0U);
static_assert(offsetof(RuntimeRangeView, height) == sizeof(std::int32_t));
static_assert(offsetof(RuntimeRangeView, zValues) % alignof(const float*) == 0U);
static_assert(offsetof(RuntimeRangeView, xScale) % alignof(double) == 0U);
static_assert(offsetof(RuntimeRangeView, xScale) == offsetof(RuntimeRangeView, xyCoordinateMode) + sizeof(std::int32_t)
    + (alignof(double) - (offsetof(RuntimeRangeView, xyCoordinateMode) + sizeof(std::int32_t)) % alignof(double)) % alignof(double));
static_assert(sizeof(RuntimeRangeView::zOffset) == sizeof(double));
static_assert(offsetof(RuntimeRangeView, resourceId) % alignof(const char*) == 0U);
static_assert(offsetof(RuntimeRangeView, resourceId) > offsetof(RuntimeRangeView, zOffset));
static_assert(offsetof(RuntimePointCloudView, xyz) == 0U);
static_assert(offsetof(RuntimePointCloudView, rgb) == sizeof(const float*));
static_assert(offsetof(RuntimePointCloudView, pointCount) == 2U * sizeof(const void*));
static_assert(offsetof(RuntimePointCloudView, resourceId) % alignof(const char*) == 0U);
static_assert(offsetof(RuntimeImageResourceView, data) == 0U);
static_assert(offsetof(RuntimeImageResourceView, width) == sizeof(const unsigned char*));
static_assert(offsetof(RuntimeImageResourceView, id)
    == sizeof(const unsigned char*) + 8U * sizeof(std::int32_t));
static_assert(offsetof(RuntimeImageResourceView, registration) % alignof(std::int32_t) == 0U);
static_assert(offsetof(RuntimeImageResourceView, significantBits)
    == offsetof(RuntimeImageResourceView, registration) + sizeof(std::int32_t));
// An image list is an array, so the size is part of the layout: it must stay that of 1.0.0.
static_assert(sizeof(void*) != 8U || sizeof(RuntimeImageResourceView) == 80U);
static_assert(std::is_standard_layout_v<RuntimeOriginalPartViewV1>);
static_assert(std::is_standard_layout_v<RuntimeOriginalAttributeViewV1>);
static_assert(std::is_standard_layout_v<RuntimeOriginalComponentViewV1>);
static_assert(std::is_standard_layout_v<RuntimeOriginalInputViewV1>);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeOriginalPartViewV1) == 16U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeOriginalAttributeViewV1) == 56U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeOriginalComponentViewV1) == 56U);
static_assert(sizeof(void*) != 8U || sizeof(RuntimeOriginalInputViewV1) == 16U);
static_assert(offsetof(RuntimeFrameView, range) == sizeof(RuntimeFrameView::Image));
static_assert(offsetof(RuntimeFrameView, pointCloud) == offsetof(RuntimeFrameView, range) + sizeof(RuntimeRangeView));
static_assert(offsetof(RuntimeFrameView, presentMask) == offsetof(RuntimeFrameView, pointCloud) + sizeof(RuntimePointCloudView));
static_assert(offsetof(RuntimeFrameView, images) % alignof(const RuntimeImageResourceView*) == 0U);
static_assert(offsetof(RuntimeFrameView, imageCount) == offsetof(RuntimeFrameView, images) + sizeof(const RuntimeImageResourceView*));
static_assert(offsetof(RuntimeOutputDestinationView, ordinal) == 4U);
static_assert(offsetof(RuntimeOutputDestinationView, name) == 8U);
static_assert(offsetof(RuntimeOutputDestinationView, nameByteCount) == 8U + sizeof(const char*));

/** @brief One asynchronous output event emitted outside a process call. */
struct RuntimeOutput
{
    OutputDestination destination;
    RuntimeFrame frame;
};

/**
 * @brief Receives one validated output frame view before the runtime copies anything.
 * @details The view's pointers stay valid only until the sink returns, so the sink writes the samples
 *          once into storage it owns, or references storage it recognizes. Returning false rejects the
 *          frame; the sink reports why through its own diagnostic. `metadata` is null when the frame has
 *          neither Range geometry nor raster coverage and is borrowed until the sink returns; otherwise
 *          its `rangeGeometry` is the validated companion of `view.range` and its `rasterCoverage`
 *          contains validated reports for selected output image IDs. A sink must read
 *          `metadata->rangeGeometry` when `view.range` uses mode 3 or unit 3, and must return false for
 *          metadata it cannot represent.
 */
using FrameViewSink = std::function<bool(
    const OutputDestination& destination, const RuntimeFrameView& view,
    const RuntimeFrameMetadataOutputViewV1* metadata)>;

/** @brief Consumer callbacks used while a generated script processes a frame. */
struct RuntimeProcessCallbacks
{
    std::function<void(const OutputDestination&, RuntimeFrame&&)> frameOutput;
    /** When set, synchronous outputs go to this sink as views and `frameOutput` is not used. */
    FrameViewSink frameViewOutput;
};

/**
 * @brief Owns one generated script library and exposes a neutral runtime API.
 *
 * This class has no dependency on a host pipeline or renderer. A consumer
 * supplies frame views and translates output events into its own data model.
 */
class Runtime final
{
public:
    using LogCallback = std::function<void(const std::string&, bool)>;
    using OutputConsumer = std::function<void(RuntimeOutput&&)>;

    /** Creates an empty runtime with no loaded library. */
    Runtime();

    /** Releases lifecycle callbacks and unloads any owned library. */
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    /** @return true when a library is loaded and its lifecycle is initialized. */
    [[nodiscard]] bool isLoaded() const;

    /** @return A thread-safe snapshot of the current interactive parameters. */
    [[nodiscard]] std::vector<RuntimeParameterSpec> parameterSpecs() const;

    /** @param index Parameter index. @return Current value or zero when invalid. */
    [[nodiscard]] double getParameter(int index) const;

    /** @param index Parameter index. @param value New parameter value. */
    void setParameter(int index, double value);

    /** @param callback Receives runtime log text (UTF-8) and its error flag. */
    void setLogCallback(LogCallback callback);

    /** @param consumer Receives owned output events from lifecycle worker threads. */
    void setOutputConsumer(OutputConsumer consumer);

    /**
     * Routes outputs emitted outside a process call to @p sink as views with the same optional metadata
     * view as synchronous frame output sinks. While it is set, such outputs skip the owned-copy
     * conversion and `setOutputConsumer`; the sink owns the single copy.
     */
    void setOutputViewSink(FrameViewSink sink);

    /** Installs callback snapshot storage before loading; the factory must preserve bytes before returning. */
    void setImageSnapshotFactory(ImageSnapshotFactory factory);

    /**
     * Installs one-copy storage for callback 3D sample arrays. Without it the runtime copies
     * arrays into owned memory. A refused block rejects that output; there is no fallback.
     */
    void setSampleStorageFactory(SampleStorageFactory factory);

    /**
     * Loads a generated library transactionally and installs its generated
     * callbacks. The library is accepted only when its exported version and
     * build identity are compatible with this runtime's compiled-in
     * `builder::kVersion` / `builder::kBuildIdentity` (see `isCompatible`);
     * a rejected load leaves the previous library untouched. On success, a same-name
     * parameter retains its previous value only if it fits the new range; otherwise
     * the replacement definition's default is used.
     * @param path Shared-library path (UTF-8).
     * @param dependencyDirectories Runtime dependency directories.
     * @param processSymbol Exported per-frame function name.
     * @param specs Interactive parameter definitions.
     * @param error Optional failure detail.
     * @return true when the new library and entry point were installed.
     */
    bool loadLibrary(
        const std::string& path,
        const std::vector<std::string>& dependencyDirectories,
        const std::string& processSymbol,
        const std::vector<RuntimeParameterSpec>& specs,
        std::string* error = nullptr);

    /**
     * Runs the generated `@init` lifecycle and activates processing.
     * @return false when `@init` reported a failure; the script explains it through the log callback.
     */
    bool initialize();

    /** Runs the generated `@release` lifecycle without unloading the library. */
    void release();

    /**
     * Invokes the generated per-frame function as one output transaction.
     * @param input Borrowed input views valid for the call duration. The optional
     *        `input.rangeGeometry` describes `input.range` when present.
     * @param callbacks Output callbacks that translate synchronous events.
     * @param failed Optional caller-owned flag; true when this invocation failed
     *        rather than intentionally producing no output.
     * @param failureCode Optional fixed reason for a native failure or rejected synchronous output;
     *        other cases leave it unset (None).
     * @return true when the invocation completed and emitted at least one valid output.
     * @note Returns false when the script reports a failure (for example an
     *       exception) or emits a malformed payload. Synchronous outputs already
     *       delivered through `callbacks` are still delivered synchronously;
     *       the caller must discard them: a failed invocation publishes nothing.
     */
    bool process(
        const RuntimeInput& input,
        const RuntimeProcessCallbacks& callbacks,
        bool* failed = nullptr,
        ProcessFailureCode* failureCode = nullptr);

    /** Optional original-component input; absent legacy export still uses process_frame unchanged.
     * Selected Range geometry comes from `input.rangeGeometry`. All descriptors and part bytes are
     * borrowed for the invocation only. */
    bool processWithSources(
        const RuntimeInput& input,
        const RuntimeOriginalInputViewV1& originals,
        const RuntimeProcessCallbacks& callbacks,
        bool* failed = nullptr,
        ProcessFailureCode* failureCode = nullptr);

private:
    /** Status returned by generated entry points on success; other values report failure. */
    static constexpr std::int32_t kStatusOk = 0;
    using ProcessFrameFunc = std::int32_t (*) (
        const unsigned char* imgData, std::int32_t width, std::int32_t height,
        std::int32_t channels, std::int32_t step,
        std::int32_t pixelFormat, std::int32_t bitsPerPixel, std::int32_t sourceFormat,
        const RuntimeRangeView* rangeView,
        const RuntimePointCloudView* pointCloudView,
        const RuntimeImageResourceView* images, std::int32_t imageCount,
        const double* params, std::int32_t paramCount);
    using ProcessWithSourcesFunc = std::int32_t (*) (
        const unsigned char* imgData, std::int32_t width, std::int32_t height,
        std::int32_t channels, std::int32_t step,
        std::int32_t pixelFormat, std::int32_t bitsPerPixel, std::int32_t sourceFormat,
        const RuntimeRangeView* rangeView, const RuntimePointCloudView* pointCloudView,
        const RuntimeImageResourceView* images, std::int32_t imageCount,
        const double* params, std::int32_t paramCount, const RuntimeOriginalInputViewV1* originals);
    using ProcessWithMetadataFunc = RuntimeProcessFrameWithMetadataV1;
    using VersionFunc = const char* (*)();
    using BuildIdentityFunc = const char* (*)();
    using InitializeScriptFunc = std::int32_t (*)();
    using ReleaseScriptFunc = std::int32_t (*)();
    using ScriptLogCallbackFunc = void (*)(const char* message, int isError, void* userData);
    using SetScriptLogCallbackFunc = void (*)(ScriptLogCallbackFunc callback, void* userData);
    using ScriptFrameOutputCallbackFunc = void (*) (
        const RuntimeOutputDestinationView* destination, const RuntimeFrameView* frame,
        std::uint64_t imageLeaseId, void* userData);
    using SetScriptFrameOutputCallbackFunc = void (*)(ScriptFrameOutputCallbackFunc callback, void* userData);
    using ScriptFrameMetadataOutputCallbackFunc = RuntimeFrameMetadataOutputCallbackV1;
    using SetScriptFrameMetadataOutputCallbackFunc = RuntimeSetFrameMetadataOutputCallbackV1;
    using ReleaseScriptImageOutputFunc = void (*)(std::uint64_t leaseId);

    void detachCallbacksLocked();
    void releaseCurrentLibrary();
    void releaseLifecycle();
    void dispatchAsyncOutput(RuntimeOutput&& output);
    // Never throws: a throwing host log callback (or a failed allocation
    // here) must not unwind into the script or replace a refusal result.
    void dispatchLog(std::string_view message, bool isError) noexcept;
    void dispatchLog(std::string_view prefix, std::string_view detail, bool isError) noexcept;
    void dispatchScriptFrameImpl(
        const RuntimeOutputDestinationView* destination,
        const RuntimeFrameView* frame,
        const RuntimeFrameMetadataOutputViewV1* metadata,
        std::uint64_t imageLeaseId,
        void* userData);

    static void dispatchScriptLog(const char* message, int isError, void* userData);
    static void dispatchScriptFrame(
        const RuntimeOutputDestinationView* destination,
        const RuntimeFrameView* frame,
        std::uint64_t imageLeaseId,
        void* userData);
    static void dispatchScriptFrameMetadata(
        const RuntimeOutputDestinationView* destination,
        const RuntimeFrameView* frame,
        const RuntimeFrameMetadataOutputViewV1* metadata,
        std::uint64_t imageLeaseId,
        void* userData);

    std::shared_ptr<detail::LibraryLoader> _loader;
    ProcessFrameFunc _func = nullptr;
    ProcessWithSourcesFunc _funcWithSources = nullptr;
    ProcessWithMetadataFunc _funcWithMetadata = nullptr;
    VersionFunc _versionFunc = nullptr;
    BuildIdentityFunc _buildIdentityFunc = nullptr;
    InitializeScriptFunc _initializeFunc = nullptr;
    ReleaseScriptFunc _releaseFunc = nullptr;
    SetScriptLogCallbackFunc _setLogCallback = nullptr;
    SetScriptFrameOutputCallbackFunc _setFrameOutputCallback = nullptr;
    SetScriptFrameMetadataOutputCallbackFunc _setFrameMetadataOutputCallback = nullptr;
    ReleaseScriptImageOutputFunc _releaseImageOutput = nullptr;
    bool _writesSignificantBits = false; // The library exports kImageSignificantBitsSymbolName.
    std::vector<RuntimeParameterSpec> _specs;
    std::vector<double> _paramValues;
    LogCallback _logCallback;
    OutputConsumer _outputConsumer;
    FrameViewSink _outputViewSink;
    ImageSnapshotFactory _imageSnapshotFactory;
    SampleStorageFactory _sampleStorageFactory;
    mutable std::mutex _mutex;
    std::mutex _executionMutex;
    bool _lifecycleNeedsRelease = false;
    bool _lifecycleInitialized = false;
    bool _lifecycleFailed = false;
};

} // namespace builder::script
