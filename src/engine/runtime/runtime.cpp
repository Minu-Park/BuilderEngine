#include "builder/script/runtime.hpp"

#include "runtime/library_loader.hpp"

#include <cstring>
#include <exception>
#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace builder::script {

namespace {

struct SemanticVersion {
    unsigned long long major = 0;
    unsigned long long minor = 0;
    unsigned long long patch = 0;
};

// Strict MAJOR.MINOR.PATCH: exactly three non-empty decimal components and
// nothing else. Oversized components are malformed rather than wrapping.
[[nodiscard]] bool parseSemanticVersion(std::string_view text, SemanticVersion* out) noexcept
{
    unsigned long long parts[3] = {0U, 0U, 0U};
    std::size_t part = 0;
    std::size_t digits = 0;
    unsigned long long value = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : '.';
        if (c == '.') {
            if (digits == 0U || part >= 3U) return false;
            parts[part++] = value;
            value = 0;
            digits = 0;
            continue;
        }
        if (c < '0' || c > '9') return false;
        if (value > 100000000000000000ULL) return false;
        value = value * 10U + static_cast<unsigned long long>(c - '0');
        ++digits;
    }
    if (part != 3U) return false; // the sentinel '.' flushed the last component
    *out = SemanticVersion{parts[0], parts[1], parts[2]};
    return true;
}

} // namespace

bool isCompatible(std::string_view libraryVersion, std::string_view libraryIdentity,
                  std::string_view runtimeVersion, std::string_view runtimeIdentity)
{
    SemanticVersion library{};
    SemanticVersion runtime{};
    if (!parseSemanticVersion(libraryVersion, &library)
        || !parseSemanticVersion(runtimeVersion, &runtime)) {
        return false;
    }
    if (libraryIdentity.empty() || runtimeIdentity.empty()) {
        return false;
    }
    if (runtime.major == 0U) {
        // Pre-1.0: only the exact build that generated the library loads.
        return libraryIdentity == runtimeIdentity;
    }
    // From 1.0.0: same major, library minor not newer than the runtime's;
    // patch and build identity do not take part.
    return library.major == runtime.major && library.minor <= runtime.minor;
}

namespace {

[[nodiscard]] bool destinationFromView(
    const RuntimeOutputDestinationView* view, OutputDestination* out)
{
    if (!view || !out) return false;
    if (view->reserved[0] != 0U || view->reserved[1] != 0U || view->reserved[2] != 0U) return false;
    const auto kind = static_cast<OutputKind>(view->kind);
    if (kind == OutputKind::AnonymousTab) {
        if (view->ordinal != 0U || view->nameByteCount != 0U) return false;
        *out = OutputDestination{OutputKind::AnonymousTab, 0U, {}};
        return true;
    }
    if (kind != OutputKind::NamedTab && kind != OutputKind::WindowNamed) return false;
    if (view->ordinal != 0U || view->name == nullptr || view->nameByteCount == 0U
        || view->nameByteCount > kOutputNameMaxBytes) {
        return false;
    }
    if (!detail::isValidUtf8(std::string_view(view->name, view->nameByteCount))) return false;
    const std::string name(view->name, view->nameByteCount);
    const auto destination = kind == OutputKind::NamedTab
        ? OutputDestination::namedTab(name)
        : OutputDestination::windowNamed(name);
    if (!destination.has_value()) return false;
    *out = *destination;
    return true;
}

[[nodiscard]] bool validInputView(const RuntimeInput& input) noexcept
{
    if (input.images.size()>1024U) return false;
    std::size_t imageBytes=0;
    for(const auto& image : input.images) {
        if(!image.data || image.width<=0 || image.height<=0 || image.stride<=0 || image.pixelFormat<=0
            || !image.id || !*image.id || image.bitAlignment<0 || image.bitAlignment>2
            || static_cast<std::size_t>(image.height)>512U*1024U*1024U/static_cast<std::size_t>(image.stride)) return false;
        const auto bytes=static_cast<std::size_t>(image.height)*image.stride;
        if(imageBytes>512U*1024U*1024U-bytes) return false;
        imageBytes+=bytes;
    }
    if (input.width < 0 || input.height < 0 || input.channels < 0 || input.stride < 0) {
        return false;
    }
    const auto width = static_cast<std::size_t>(input.range.width);
    const auto height = static_cast<std::size_t>(input.range.height);
    if (input.range.width < 0 || input.range.height < 0
        || (width != 0 && height > std::numeric_limits<std::size_t>::max() / width)) {
        return false;
    }
    const std::size_t count = width * height;
    if (count != 0 && !input.range.zValues) {
        return false;
    }
    if ((input.range.xValues == nullptr) != (input.range.yValues == nullptr)) {
        return false;
    }
    if (input.pointCloud.pointCount < 0 || input.pointCloud.pointCount > 0
        && (!input.pointCloud.xyz || input.pointCloud.pointStep < static_cast<int>(sizeof(float) * 3U))) {
        return false;
    }
    if (input.pointCloud.rgb
        && input.pointCloud.rgbByteCount != input.pointCloud.pointCount * 3) return false;
    return true;
}

/** @brief Holds synchronous output state for one process call on this thread. */
class ActiveOutputScope final
{
public:
    ActiveOutputScope(
        const Runtime& runtime, const RuntimeProcessCallbacks& invocationCallbacks,
        std::shared_ptr<detail::LibraryLoader> invocationLoader,
        void (*release)(std::uint64_t)) noexcept
        : callbacks(invocationCallbacks), loader(std::move(invocationLoader)), imageRelease(release),
          _runtime(runtime), _previous(std::exchange(_current, this))
    {}

    ~ActiveOutputScope() { _current = _previous; }

    ActiveOutputScope(const ActiveOutputScope&) = delete;
    ActiveOutputScope& operator=(const ActiveOutputScope&) = delete;

    [[nodiscard]] static ActiveOutputScope* current(const Runtime& runtime) noexcept
    {
        for (auto* scope = _current; scope; scope = scope->_previous) {
            if (&scope->_runtime == &runtime) return scope;
        }
        return nullptr;
    }

    const RuntimeProcessCallbacks& callbacks;
    const std::shared_ptr<detail::LibraryLoader> loader;
    void (*const imageRelease)(std::uint64_t);
    bool producedOutput = false;
    // A rejected synchronous callback invalidates the whole invocation.
    bool rejected = false;

private:
    inline static thread_local ActiveOutputScope* _current = nullptr;
    const Runtime& _runtime;
    ActiveOutputScope* const _previous;
};

[[nodiscard]] std::size_t imageByteSize(const int height, const int stride)
{
    if (height <= 0 || stride <= 0) {
        return 0;
    }
    const auto heightValue = static_cast<std::size_t>(height);
    const auto strideValue = static_cast<std::size_t>(stride);
    if (heightValue > std::numeric_limits<std::size_t>::max() / strideValue) {
        return 0;
    }
    return heightValue * strideValue;
}

[[nodiscard]] std::size_t alignUp(const std::size_t value, const std::size_t alignment) noexcept
{
    return alignment <= 1U ? value : (value + alignment - 1U) / alignment * alignment;
}

[[nodiscard]] std::shared_ptr<const void> borrowedSpan(
    const RuntimeSampleStorage& block, const std::size_t offset)
{
    return std::shared_ptr<const void>(block.owner, block.data + offset);
}

[[nodiscard]] RuntimeRange makeRuntimeRange(const RuntimeFrameView::Range& view,
    const SampleStorageFactory& storageFactory, const bool independent)
{
    RuntimeRange range;
    range.resourceId=view.resourceId?view.resourceId:"range";
    range.displayName=view.displayName?view.displayName:"Range"; range.groupId=view.groupId?view.groupId:"script.output";
    if (view.width <= 0 || view.height <= 0 || !view.zValues) return range;
    const auto width = static_cast<std::size_t>(view.width);
    const auto height = static_cast<std::size_t>(view.height);
    if (height > std::numeric_limits<std::size_t>::max() / width) return range;
    const auto count = width * height;
    if ((view.xValues == nullptr) != (view.yValues == nullptr)) return {};
    range.width = view.width;
    range.height = view.height;
    range.lengthUnit = static_cast<RuntimeLengthUnit>(view.lengthUnit);
    range.xyCoordinateMode = view.xyCoordinateMode;
    range.xScale = view.xScale; range.yScale = view.yScale; range.zScale = view.zScale;
    range.xOffset = view.xOffset; range.yOffset = view.yOffset; range.zOffset = view.zOffset;
    if (!storageFactory) {
        range.zValues.owned.assign(view.zValues, view.zValues + count);
        if (view.validMask) range.validMask.owned.assign(view.validMask, view.validMask + count);
        if (view.intensityMask) range.intensityMask.owned.assign(view.intensityMask, view.intensityMask + count);
        if (view.confidenceMask) range.confidenceMask.owned.assign(view.confidenceMask, view.confidenceMask + count);
        if (view.intensity) range.intensity.owned.assign(view.intensity, view.intensity + count);
        if (view.confidence) range.confidence.owned.assign(view.confidence, view.confidence + count);
        if (view.xValues) range.xValues.owned.assign(view.xValues, view.xValues + count);
        if (view.yValues) range.yValues.owned.assign(view.yValues, view.yValues + count);
        if (view.rgb && count <= std::numeric_limits<std::size_t>::max() / 3U) {
            range.rgb.owned.assign(view.rgb, view.rgb + count * 3U);
        }
        if (!range.isValid()) range = {};
        return range;
    }
    struct Span { std::size_t offset = 0; std::size_t bytes = 0; };
    // The shared output region caps one block at 1 GiB; bound the layout before aligning it.
    // static: the captureless lambda below reads it (C++17 MSVC rejects a non-static local).
    static constexpr std::size_t maxBlockBytes = 1024ULL * 1024U * 1024U;
    const auto append = [](std::size_t& end, const std::size_t bytes, const std::size_t alignment,
                           Span& span) {
        const auto offset = alignUp(end, alignment);
        if (bytes > maxBlockBytes || offset > maxBlockBytes - bytes) return false;
        span.offset = offset;
        span.bytes = bytes;
        end = offset + bytes;
        return true;
    };
    Span z, x, y, validMask, intensityMask, confidenceMask, intensity, confidence, rgb;
    std::size_t end = 0;
    if (count > maxBlockBytes / sizeof(float)) return {};
    bool fits = append(end, count * sizeof(float), alignof(float), z);
    if (fits && view.xValues) {
        fits = append(end, count * sizeof(float), alignof(float), x)
            && append(end, count * sizeof(float), alignof(float), y);
    }
    if (fits && view.validMask) fits = append(end, count, alignof(unsigned char), validMask);
    if (fits && view.intensityMask) fits = append(end, count, alignof(unsigned char), intensityMask);
    if (fits && view.confidenceMask) fits = append(end, count, alignof(unsigned char), confidenceMask);
    if (fits && view.intensity) fits = append(end, count * sizeof(float), alignof(float), intensity);
    if (fits && view.confidence) fits = append(end, count * sizeof(float), alignof(float), confidence);
    const bool withRgb = view.rgb && count <= std::numeric_limits<std::size_t>::max() / 3U;
    if (fits && withRgb) fits = append(end, count * 3U, alignof(unsigned char), rgb);
    if (!fits) return {};
    const auto block = storageFactory(end, independent);
    if (!block || block.bytes < end) return {};
    std::memcpy(block.data + z.offset, view.zValues, z.bytes);
    if (view.xValues) {
        std::memcpy(block.data + x.offset, view.xValues, x.bytes);
        std::memcpy(block.data + y.offset, view.yValues, y.bytes);
    }
    if (view.validMask) std::memcpy(block.data + validMask.offset, view.validMask, validMask.bytes);
    if (view.intensityMask) std::memcpy(block.data + intensityMask.offset, view.intensityMask, intensityMask.bytes);
    if (view.confidenceMask) std::memcpy(block.data + confidenceMask.offset, view.confidenceMask, confidenceMask.bytes);
    if (view.intensity) std::memcpy(block.data + intensity.offset, view.intensity, intensity.bytes);
    if (view.confidence) std::memcpy(block.data + confidence.offset, view.confidence, confidence.bytes);
    if (withRgb) std::memcpy(block.data + rgb.offset, view.rgb, rgb.bytes);
    range.zValues = {borrowedSpan(block, z.offset), reinterpret_cast<const float*>(block.data + z.offset), count, {}};
    if (view.xValues) {
        range.xValues = {borrowedSpan(block, x.offset), reinterpret_cast<const float*>(block.data + x.offset), count, {}};
        range.yValues = {borrowedSpan(block, y.offset), reinterpret_cast<const float*>(block.data + y.offset), count, {}};
    }
    if (view.validMask) range.validMask = {borrowedSpan(block, validMask.offset),
        block.data + validMask.offset, count, {}};
    if (view.intensityMask) range.intensityMask = {borrowedSpan(block, intensityMask.offset),
        block.data + intensityMask.offset, count, {}};
    if (view.confidenceMask) range.confidenceMask = {borrowedSpan(block, confidenceMask.offset),
        block.data + confidenceMask.offset, count, {}};
    if (view.intensity) range.intensity = {borrowedSpan(block, intensity.offset),
        reinterpret_cast<const float*>(block.data + intensity.offset), count, {}};
    if (view.confidence) range.confidence = {borrowedSpan(block, confidence.offset),
        reinterpret_cast<const float*>(block.data + confidence.offset), count, {}};
    if (withRgb) range.rgb = {borrowedSpan(block, rgb.offset), block.data + rgb.offset, count * 3U, {}};
    if (!range.isValid()) range = {};
    return range;
}

[[nodiscard]] RuntimePointCloud makeRuntimePointCloud(const RuntimeFrameView::PointCloud& view,
    const SampleStorageFactory& storageFactory, const bool independent)
{
    RuntimePointCloud cloud;
    cloud.resourceId=view.resourceId?view.resourceId:"point-cloud";
    cloud.displayName=view.displayName?view.displayName:"Point Cloud"; cloud.groupId=view.groupId?view.groupId:"script.output";
    if (!view.xyz || view.pointCount <= 0 || view.pointStep < static_cast<std::int32_t>(sizeof(float) * 3U)) return cloud;
    const auto count = static_cast<std::size_t>(view.pointCount);
    if (count > std::numeric_limits<std::size_t>::max() / 3U) return cloud;
    const bool withRgb = view.rgb && view.rgbByteCount == static_cast<std::int32_t>(count * 3U);
    if (view.rgb && !withRgb) return {};
    cloud.coordinateUnit = static_cast<RuntimeLengthUnit>(view.coordinateUnit);
    const auto copyXyz = [&](float* destination) {
        for (std::size_t index = 0; index < count; ++index) {
            const auto* point = reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(view.xyz)
                + index * static_cast<std::size_t>(view.pointStep));
            std::copy_n(point, 3U, destination + index * 3U);
        }
    };
    if (!storageFactory) {
        cloud.xyz.owned.resize(count * 3U);
        copyXyz(cloud.xyz.owned.data());
        if (withRgb) cloud.rgb.owned.assign(view.rgb, view.rgb + count * 3U);
        if (!cloud.isValid()) cloud = {};
        return cloud;
    }
    if (count > (1024ULL * 1024U * 1024U) / (3U * sizeof(float))) return {};
    const std::size_t xyzBytes = count * 3U * sizeof(float);
    const std::size_t rgbOffset = alignUp(xyzBytes, alignof(unsigned char));
    const std::size_t total = rgbOffset + (withRgb ? count * 3U : 0U);
    if (total > 1024ULL * 1024U * 1024U) return {};
    const auto block = storageFactory(total, independent);
    if (!block || block.bytes < total) return {};
    copyXyz(reinterpret_cast<float*>(block.data));
    if (withRgb) std::memcpy(block.data + rgbOffset, view.rgb, count * 3U);
    cloud.xyz = {borrowedSpan(block, 0), reinterpret_cast<const float*>(block.data), count * 3U, {}};
    if (withRgb) cloud.rgb = {borrowedSpan(block, rgbOffset), block.data + rgbOffset, count * 3U, {}};
    if (!cloud.isValid()) cloud = {};
    return cloud;
}

[[nodiscard]] std::shared_ptr<const std::uint8_t> copyImageStorage(
    const unsigned char* source,
    const std::size_t size)
{
    if (!source || size == 0) {
        return {};
    }
    std::shared_ptr<const std::uint8_t> storage(
        new std::uint8_t[size],
        std::default_delete<std::uint8_t[]>());
    std::memcpy(const_cast<std::uint8_t*>(storage.get()), source, size);
    return storage;
}

// Owns one script image lease until it is released exactly once or
// transferred (to makeRuntimeImage, or from there to the image storage
// deleter). The destructor never unwinds into the script.
class ImageLeaseGuard final
{
public:
    using ReleaseFunction = void (*)(std::uint64_t);

    ImageLeaseGuard(const std::uint64_t leaseId, ReleaseFunction release) noexcept
        : _leaseId(leaseId), _release(release)
    {}

    ~ImageLeaseGuard() { releaseNow(); }

    ImageLeaseGuard(const ImageLeaseGuard&) = delete;
    ImageLeaseGuard& operator=(const ImageLeaseGuard&) = delete;

    ImageLeaseGuard(ImageLeaseGuard&& other) noexcept
        : _leaseId(other._leaseId), _release(other._release)
    {
        other.dismiss();
    }
    ImageLeaseGuard& operator=(ImageLeaseGuard&&) = delete;

    [[nodiscard]] std::uint64_t leaseId() const noexcept { return _leaseId; }
    [[nodiscard]] ReleaseFunction releaseFunction() const noexcept { return _release; }

    void releaseNow() noexcept
    {
        if (_leaseId != 0U && _release) {
            const auto release = _release;
            const std::uint64_t leaseId = _leaseId;
            dismiss();
            try {
                release(leaseId);
            } catch (...) {
            }
        }
    }

    void dismiss() noexcept
    {
        _leaseId = 0U;
        _release = nullptr;
    }

private:
    std::uint64_t _leaseId;
    ReleaseFunction _release;
};

[[nodiscard]] RuntimeImage makeRuntimeImage(
    const unsigned char* data,
    const int width,
    const int height,
    const int stride,
    const int pixelFormat,
    const int bitsPerPixel,
    const int sourceFormat,
    ImageLeaseGuard leaseGuard,
    const std::shared_ptr<detail::LibraryLoader>& leaseLoader,
    const ImageSnapshotFactory& snapshotFactory,
    const bool independent)
{
    RuntimeImage image;
    const std::size_t size = imageByteSize(height, stride);
    if (!data || width <= 0 || height <= 0 || stride <= 0 || size == 0 || pixelFormat == 0) {
        leaseGuard.releaseNow();
        return image;
    }

    if (snapshotFactory) {
        try { image.storage = snapshotFactory(data, size, independent); }
        catch (...) { image.storage.reset(); }
        leaseGuard.releaseNow();
    } else if (leaseGuard.leaseId() != 0U && leaseGuard.releaseFunction() && leaseLoader) {
        const auto loader = leaseLoader;
        const auto release = leaseGuard.releaseFunction();
        const std::uint64_t leaseId = leaseGuard.leaseId();
        try {
            image.storage = std::shared_ptr<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(data),
                [loader, release, leaseId](const std::uint8_t*) {
                    release(leaseId);
                });
        } catch (...) {
            // A failed shared_ptr construction invokes the deleter, which
            // already released the lease; do not release it again.
            leaseGuard.dismiss();
            throw;
        }
        leaseGuard.dismiss(); // ownership transferred to the storage deleter
    } else {
        // May throw (bad_alloc); the guard releases the lease exactly once
        // while unwinding out of this function.
        image.storage = copyImageStorage(data, size);
        // Copy when the runtime lease cannot keep the generated library
        // mapped until the consumer releases it.
        leaseGuard.releaseNow();
    }
    image.size = size;
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.bitsPerPixel = bitsPerPixel;
    image.pixelFormat = pixelFormat;
    image.sourceFormat = sourceFormat;
    return image;
}

/**
 * Shape check of one output view, equivalent to the validation the owned-copy conversion performs
 * (same bounds, same rejections), without reading or copying any sample.
 */
[[nodiscard]] bool validOutputView(const RuntimeFrameView& view) noexcept
{
    constexpr std::size_t kMaxImageBytes = 512U * 1024U * 1024U;
    if ((view.presentMask & ~7U) != 0U || view.presentMask == 0U) return false;
    if (view.imageCount < 0 || view.imageCount > 1024 || (view.imageCount != 0 && !view.images)) return false;
    if (view.imageCount > 0 && (view.presentMask & 1U) == 0U) return false;
    const auto validImage = [](const unsigned char* data, const std::int32_t width, const std::int32_t height,
                               const std::int32_t stride, const std::int32_t pixelFormat) {
        return data != nullptr && width > 0 && height > 0 && stride > 0 && pixelFormat != 0
            && imageByteSize(height, stride) != 0;
    };
    if ((view.presentMask & 1U) != 0U) {
        if (view.imageCount > 0) {
            std::size_t totalBytes = 0;
            for (std::int32_t index = 0; index < view.imageCount; ++index) {
                const auto& value = view.images[index];
                if (value.height <= 0 || value.stride <= 0
                    || static_cast<std::size_t>(value.height) > kMaxImageBytes / static_cast<std::size_t>(value.stride)) {
                    return false;
                }
                const auto bytes = static_cast<std::size_t>(value.height) * static_cast<std::size_t>(value.stride);
                if (totalBytes > kMaxImageBytes - bytes) return false;
                totalBytes += bytes;
                if (!value.id || !*value.id || value.bitAlignment < 0 || value.bitAlignment > 2
                    || value.registration < 0 || value.registration > 3) {
                    return false;
                }
                for (std::int32_t earlier = 0; earlier < index; ++earlier) {
                    if (std::strcmp(view.images[earlier].id, value.id) == 0) return false;
                }
                if (!validImage(value.data, value.width, value.height, value.stride, value.pixelFormat)) return false;
            }
        } else if (!validImage(view.image.data, view.image.width, view.image.height, view.image.stride,
                               view.image.pixelFormat)) {
            return false;
        }
    }
    if ((view.presentMask & 2U) != 0U) {
        const auto& range = view.range;
        if (range.width <= 0 || range.height <= 0 || !range.zValues) return false;
        const auto width = static_cast<std::size_t>(range.width);
        if (static_cast<std::size_t>(range.height) > std::numeric_limits<std::size_t>::max() / width) return false;
        if ((range.xValues == nullptr) != (range.yValues == nullptr)) return false;
    }
    if ((view.presentMask & 4U) != 0U) {
        const auto& cloud = view.pointCloud;
        if (!cloud.xyz || cloud.pointCount <= 0 || cloud.pointStep < static_cast<std::int32_t>(sizeof(float) * 3U)) {
            return false;
        }
        if (cloud.rgb && cloud.rgbByteCount != static_cast<std::int64_t>(cloud.pointCount) * 3) return false;
    }
    return true;
}

} // namespace

Runtime::Runtime() = default;

Runtime::~Runtime()
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);
    releaseCurrentLibrary();
}

bool Runtime::isLoaded() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _func != nullptr && _lifecycleInitialized && !_lifecycleFailed;
}

std::vector<RuntimeParameterSpec> Runtime::parameterSpecs() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _specs;
}

double Runtime::getParameter(const int index) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (index >= 0 && index < static_cast<int>(_paramValues.size())) {
        return _paramValues[static_cast<std::size_t>(index)];
    }
    return 0.0;
}

void Runtime::setParameter(const int index, const double value)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (index >= 0 && index < static_cast<int>(_paramValues.size())) {
        _paramValues[static_cast<std::size_t>(index)] = value;
    }
}

void Runtime::setLogCallback(LogCallback callback)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _logCallback = std::move(callback);
}

void Runtime::setImageSnapshotFactory(ImageSnapshotFactory factory)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _imageSnapshotFactory = std::move(factory);
}

void Runtime::setSampleStorageFactory(SampleStorageFactory factory)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _sampleStorageFactory = std::move(factory);
}

void Runtime::setOutputConsumer(OutputConsumer consumer)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _outputConsumer = std::move(consumer);
}

void Runtime::setOutputViewSink(FrameViewSink sink)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _outputViewSink = std::move(sink);
}

bool Runtime::loadLibrary(
    const std::string& path,
    const std::vector<std::string>& dependencyDirectories,
    const std::string& processSymbol,
    const std::vector<RuntimeParameterSpec>& specs,
    std::string* error)
{
    if (detail::trimUtf8(path).empty()) {
        if (error) {
            *error = "Shared-library path is empty.";
        }
        return false;
    }
    if (detail::trimUtf8(processSymbol).empty()) {
        if (error) {
            *error = "Script process symbol is empty.";
        }
        return false;
    }

    std::string loadError;
    auto loader = detail::LibraryLoader::load(path, dependencyDirectories, &loadError);
    if (!loader) {
        if (error) {
            *error = loadError.empty()
                ? "Failed to load generated script library."
                : loadError;
        }
        return false;
    }

    void* processFunc = loader->resolve(processSymbol.c_str());
    if (!processFunc) {
        if (error) {
            *error = "Entry point '" + processSymbol + "' not resolved in library.";
        }
        return false;
    }

    void* logSetupFunc = loader->resolve("set_script_log_callback");
    void* initializeFunc = loader->resolve("initialize_script");
    void* releaseFunc = loader->resolve("release_script");
    void* frameOutputSetupFunc = loader->resolve("set_script_frame_output_callback");
    void* imageReleaseFunc = loader->resolve("release_script_image_output");
    void* versionFunc = loader->resolve(kVersionSymbolName);
    if (!versionFunc) {
        if (error) {
            *error = "The library does not export builder_engine_version; expected version '"
                + std::string(builder::kVersion) + "' (build identity '"
                + std::string(builder::kBuildIdentity) + "').";
        }
        return false;
    }
    void* buildIdentityFunc = loader->resolve(kBuildIdentitySymbolName);
    if (!buildIdentityFunc) {
        if (error) {
            *error = "The library does not export builder_engine_build_identity; expected build identity '"
                + std::string(builder::kBuildIdentity) + "'.";
        }
        return false;
    }
    const char* libraryVersionPtr = reinterpret_cast<VersionFunc>(versionFunc)();
    const char* libraryIdentityPtr = reinterpret_cast<BuildIdentityFunc>(buildIdentityFunc)();
    const std::string_view libraryVersion = libraryVersionPtr != nullptr ? libraryVersionPtr : "";
    const std::string_view libraryIdentity = libraryIdentityPtr != nullptr ? libraryIdentityPtr : "";
    if (!isCompatible(libraryVersion, libraryIdentity, builder::kVersion, builder::kBuildIdentity)) {
        if (error) {
            SemanticVersion parsed{};
            if (!parseSemanticVersion(libraryVersion, &parsed)) {
                *error = "The library reports a malformed builder_engine_version '"
                    + std::string(libraryVersionPtr != nullptr ? libraryVersionPtr : "(null)")
                    + "'; expected MAJOR.MINOR.PATCH (runtime version '"
                    + std::string(builder::kVersion) + "').";
            } else {
                *error = "Incompatible generated library: library version '"
                    + std::string(libraryVersion) + "' (build identity '"
                    + std::string(libraryIdentity) + "') is not compatible with runtime version '"
                    + std::string(builder::kVersion) + "' (build identity '"
                    + std::string(builder::kBuildIdentity) + "').";
            }
        }
        return false;
    }

    std::unique_lock<std::mutex> executionLock(_executionMutex);
    releaseCurrentLibrary();

    std::lock_guard<std::mutex> lock(_mutex);
    _loader = std::move(loader);
    _func = reinterpret_cast<ProcessFrameFunc>(processFunc);
    _versionFunc = reinterpret_cast<VersionFunc>(versionFunc);
    _buildIdentityFunc = reinterpret_cast<BuildIdentityFunc>(buildIdentityFunc);
    _initializeFunc = reinterpret_cast<InitializeScriptFunc>(initializeFunc);
    _releaseFunc = reinterpret_cast<ReleaseScriptFunc>(releaseFunc);
    _setLogCallback = reinterpret_cast<SetScriptLogCallbackFunc>(logSetupFunc);
    _setFrameOutputCallback = reinterpret_cast<SetScriptFrameOutputCallbackFunc>(frameOutputSetupFunc);
    _releaseImageOutput = reinterpret_cast<ReleaseScriptImageOutputFunc>(imageReleaseFunc);
    _lifecycleNeedsRelease = _loader != nullptr;
    _lifecycleInitialized = false;
    _lifecycleFailed = false;

    const std::vector<RuntimeParameterSpec> oldSpecs = _specs;
    _specs = specs;
    std::vector<double> newValues(specs.size(), 0.0);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        bool found = false;
        for (std::size_t j = 0; j < oldSpecs.size(); ++j) {
            if (oldSpecs[j].name == specs[i].name && j < _paramValues.size()) {
                const auto value = _paramValues[j];
                if (value >= specs[i].minValue && value <= specs[i].maxValue) {
                    newValues[i] = value;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            newValues[i] = specs[i].defaultValue;
        }
    }
    _paramValues = std::move(newValues);

    if (_setLogCallback) {
        _setLogCallback(&Runtime::dispatchScriptLog, this);
    }
    if (_setFrameOutputCallback) {
        _setFrameOutputCallback(&Runtime::dispatchScriptFrame, this);
    }
    return true;
}

bool Runtime::initialize()
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);

    InitializeScriptFunc initializeFunc = nullptr;
    LogCallback logCallback;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_func || _lifecycleFailed) {
            return false;
        }
        if (_lifecycleInitialized) {
            return true;
        }
        initializeFunc = _initializeFunc;
        logCallback = _logCallback;
        _lifecycleNeedsRelease = true;
    }

    if (!initializeFunc) {
        std::lock_guard<std::mutex> lock(_mutex);
        _lifecycleInitialized = true;
        return true;
    }

    try {
        // The generated entry point catches script exceptions itself, reports
        // the reason through the log callback, and returns a failure status.
        if (initializeFunc() == kStatusOk) {
            std::lock_guard<std::mutex> lock(_mutex);
            _lifecycleInitialized = true;
            return true;
        }
    } catch (const std::exception& exception) {
        if (logCallback) {
            logCallback(std::string("Script initialization exception: ") + exception.what(), true);
        }
    } catch (...) {
        if (logCallback) {
            logCallback("Unknown exception caught during script initialization.", true);
        }
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _lifecycleInitialized = false;
    _lifecycleFailed = true;
    return false;
}

void Runtime::release()
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);
    releaseLifecycle();
}

bool Runtime::process(
    const RuntimeInput& input,
    const RuntimeProcessCallbacks& callbacks,
    bool* failed,
    ProcessFailureCode* failureCode)
{
    if (failed) *failed = false;
    if (failureCode) *failureCode = ProcessFailureCode::None;
    const auto markFailed = [failed, failureCode](ProcessFailureCode code = ProcessFailureCode::None) {
        if (failed) *failed = true;
        if (failureCode) *failureCode = code;
    };
    std::unique_lock<std::mutex> executionLock(_executionMutex);

    ProcessFrameFunc activeFunc = nullptr;
    std::shared_ptr<detail::LibraryLoader> activeLoader;
    void (*imageRelease)(std::uint64_t) = nullptr;
    std::array<double, 16> inlineValues{};
    std::vector<double> overflowValues;
    const double* valuePtr = nullptr;
    std::size_t valueCount = 0U;
    LogCallback logCallback;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        activeFunc = _func;
        if (!_lifecycleInitialized || _lifecycleFailed) {
            markFailed();
            return false;
        }
        activeLoader = _loader;
        imageRelease = reinterpret_cast<void (*)(std::uint64_t)>(_releaseImageOutput);
        valueCount = _paramValues.size();
        if (valueCount <= inlineValues.size()) {
            std::copy_n(_paramValues.data(), valueCount, inlineValues.data());
            valuePtr = valueCount == 0U ? nullptr : inlineValues.data();
        } else {
            overflowValues = _paramValues;
            valuePtr = overflowValues.data();
        }
        logCallback = _logCallback;
    }

    if (!activeFunc) {
        markFailed();
        return false;
    }
    if (!validInputView(input)) {
        markFailed();
        if (logCallback) {
            logCallback("Invalid script input view.", true);
        }
        return false;
    }

    bool scriptProducedOutput = false;
    bool callingNative = false;
    try {
        RuntimeProcessCallbacks callbackCopy = callbacks;
        ActiveOutputScope outputScope(*this, callbackCopy, activeLoader, imageRelease);
        callingNative = true;
        const std::int32_t status = activeFunc(
            input.imageData,
            input.width,
            input.height,
            input.channels,
            input.stride,
            input.pixelFormat,
            input.bitsPerPixel,
            input.sourceFormat,
            &input.range,
            &input.pointCloud,
            input.images.empty() ? nullptr : input.images.data(), static_cast<std::int32_t>(input.images.size()),
            valuePtr,
            static_cast<std::int32_t>(valueCount));
        callingNative = false;
        // A failed or rejected invocation publishes nothing. If both happen,
        // the explicit native failure takes precedence.
        if (status != kStatusOk) {
            markFailed(ProcessFailureCode::RuntimeFailed);
        } else if (outputScope.rejected) {
            markFailed(ProcessFailureCode::OutputRefused);
        }
        scriptProducedOutput = status == kStatusOk
            && !outputScope.rejected
            && outputScope.producedOutput;
    } catch (const std::exception& exception) {
        markFailed(callingNative ? ProcessFailureCode::RuntimeFailed : ProcessFailureCode::None);
        if (logCallback) {
            logCallback(std::string("Runtime exception: ") + exception.what(), true);
        }
    } catch (...) {
        markFailed(callingNative ? ProcessFailureCode::RuntimeFailed : ProcessFailureCode::None);
        if (logCallback) {
            logCallback("Unknown runtime exception caught during execution.", true);
        }
    }
    return scriptProducedOutput;
}

void Runtime::detachCallbacksLocked()
{
    if (_setLogCallback) {
        _setLogCallback(nullptr, nullptr);
    }
    if (_setFrameOutputCallback) {
        _setFrameOutputCallback(nullptr, nullptr);
    }
}

void Runtime::releaseCurrentLibrary()
{
    releaseLifecycle();

    std::lock_guard<std::mutex> lock(_mutex);
    detachCallbacksLocked();
    _loader.reset();
    _func = nullptr;
    _versionFunc = nullptr;
    _buildIdentityFunc = nullptr;
    _initializeFunc = nullptr;
    _releaseFunc = nullptr;
    _setLogCallback = nullptr;
    _setFrameOutputCallback = nullptr;
    _releaseImageOutput = nullptr;
    _lifecycleNeedsRelease = false;
    _lifecycleInitialized = false;
    _lifecycleFailed = false;
}

void Runtime::releaseLifecycle()
{
    ReleaseScriptFunc releaseFunc = nullptr;
    LogCallback logCallback;
    bool shouldRelease = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        shouldRelease = _lifecycleNeedsRelease;
        _lifecycleNeedsRelease = false;
        _lifecycleInitialized = false;
        _lifecycleFailed = false;
        releaseFunc = _releaseFunc;
        logCallback = _logCallback;
    }

    if (!shouldRelease || !releaseFunc) {
        return;
    }

    try {
        // A failure status means `@release` threw. The generated entry point
        // has already reported the reason and ended the lifecycle.
        static_cast<void>(releaseFunc());
    } catch (const std::exception& exception) {
        if (logCallback) {
            logCallback(std::string("Script release exception: ") + exception.what(), true);
        }
    } catch (...) {
        if (logCallback) {
            logCallback("Unknown exception caught during script release.", true);
        }
    }
}

void Runtime::dispatchAsyncOutput(RuntimeOutput&& output)
{
    OutputConsumer consumer;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        consumer = _outputConsumer;
    }
    if (!consumer) {
        return;
    }

    try {
        consumer(std::move(output));
    } catch (const std::exception& exception) {
        dispatchLog("Asynchronous script output exception: ", exception.what(), true);
    } catch (...) {
        dispatchLog("Unknown asynchronous script output exception.", true);
    }
}

void Runtime::dispatchLog(const std::string_view message, const bool isError) noexcept
{
    try {
        LogCallback callback;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            callback = _logCallback;
        }
        if (callback) {
            callback(std::string(message), isError);
        }
    } catch (...) {
    }
}

void Runtime::dispatchLog(const std::string_view prefix, const std::string_view detail,
                          const bool isError) noexcept
{
    try {
        std::string message(prefix);
        message.append(detail);
        dispatchLog(message, isError);
    } catch (...) {
    }
}

void Runtime::dispatchScriptLog(
    const char* message,
    const int isError,
    void* userData)
{
    auto* self = static_cast<Runtime*>(userData);
    if (!self || !message || message[0] == '\0') {
        return;
    }
    // Generated code calls this through a C function pointer; dispatchLog
    // is noexcept, so logging never unwinds into the script.
    self->dispatchLog(std::string_view(message), isError != 0);
}

void Runtime::dispatchScriptFrame(
    const RuntimeOutputDestinationView* destinationView,
    const RuntimeFrameView* view,
    const std::uint64_t leaseId,
    void* userData)
{
    auto* self = static_cast<Runtime*>(userData);
    if (!self) return;
    auto* const invocation = ActiveOutputScope::current(*self);
    // A previous refusal already invalidated this transaction. Do not stage
    // more owned frames or views, but still return any lease to the script.
    if (invocation && invocation->rejected) {
        if (leaseId && invocation->imageRelease) invocation->imageRelease(leaseId);
        return;
    }
    const bool independent = !invocation;
    ImageSnapshotFactory snapshotFactory;
    SampleStorageFactory sampleStorageFactory;
    FrameViewSink asyncViewSink;
    {
        std::lock_guard<std::mutex> lock(self->_mutex);
        snapshotFactory = self->_imageSnapshotFactory;
        sampleStorageFactory = self->_sampleStorageFactory;
        if (independent) asyncViewSink = self->_outputViewSink;
    }
    std::shared_ptr<detail::LibraryLoader> loader = invocation ? invocation->loader : nullptr;
    void (*releaseImage)(std::uint64_t) = invocation ? invocation->imageRelease : nullptr;
    if (independent) {
        std::lock_guard<std::mutex> lock(self->_mutex);
        loader = self->_loader;
        releaseImage = reinterpret_cast<void (*)(std::uint64_t)>(self->_releaseImageOutput);
    }
    if (!view) {
        if (leaseId && releaseImage) releaseImage(leaseId);
        if (invocation) invocation->rejected = true;
        return;
    }
    OutputDestination destination;
    if (!destinationFromView(destinationView, &destination)) {
        if (leaseId && releaseImage) releaseImage(leaseId);
        if (invocation) {
            invocation->rejected = true;
            self->dispatchLog(
                "show() rejected an invalid output destination; this invocation publishes no output.",
                true);
        } else {
            self->dispatchLog("show() rejected an invalid output destination.", true);
        }
        return;
    }
    const auto reportCallbackFailure = [self, invocation](const char* detail) noexcept {
        if (invocation) invocation->rejected = true;
        // dispatchLog is noexcept: diagnostics never replace the refusal
        // or unwind into the script.
        if (detail) {
            self->dispatchLog("Script frame callback exception: ", detail, true);
        } else {
            self->dispatchLog("Unknown script frame callback exception.", true);
        }
    };
    const FrameViewSink& viewSink = invocation ? invocation->callbacks.frameViewOutput : asyncViewSink;
    if (viewSink) {
        // The sink performs the one copy (or references recognized storage) before the script's memory
        // can change, so no owned intermediate is built here.
        const bool valid = validOutputView(*view);
        bool accepted = false;
        if (valid) {
            try {
                accepted = viewSink(destination, *view);
            } catch (const std::exception& exception) {
                if (leaseId && releaseImage) releaseImage(leaseId);
                reportCallbackFailure(exception.what());
                return;
            } catch (...) {
                if (leaseId && releaseImage) releaseImage(leaseId);
                reportCallbackFailure(nullptr);
                return;
            }
        }
        if (leaseId && releaseImage) releaseImage(leaseId);
        if (accepted) {
            if (invocation) invocation->producedOutput = true;
            return;
        }
        if (invocation) invocation->rejected = true;
        if (!valid) {
            self->dispatchLog(
                invocation
                    ? "show() rejected an invalid frame payload; this invocation publishes no output."
                    : "show() rejected an invalid frame payload.",
                true);
        }
        return;
    }
    // Every component declared in presentMask must validate. A malformed
    // component rejects the complete frame; inside a synchronous invocation it
    // also rejects every other output of that invocation.
    bool malformed = (view->presentMask & ~7U) != 0U
        || (view->imageCount > 0 && (view->presentMask & 1U) == 0U);
    RuntimeFrame outputFrame;
    ImageLeaseGuard frameLeaseGuard(leaseId, releaseImage);
    // Building the owned frame can throw (a sample storage factory, or
    // bad_alloc in a copy). Contain it at this boundary like the view-sink
    // path: refuse the output, publish nothing partial, and never unwind
    // into the script (on a script thread that would terminate).
    try {
        if(view->imageCount<0 || view->imageCount>1024 || (view->imageCount && !view->images)) malformed=true;
        if ((view->presentMask & 1U) != 0U && view->imageCount>0 && !malformed) {
            std::vector<std::string> ids;
            std::size_t copiedBytes=0;
            for(std::int32_t index=0;index<view->imageCount;++index) {
                const auto& value=view->images[index];
                RuntimeImageResource resource;
                if(value.height<=0 || value.stride<=0 || static_cast<std::size_t>(value.height)>512U*1024U*1024U/static_cast<std::size_t>(value.stride)) { malformed=true; break; }
                const auto byteCount=static_cast<std::size_t>(value.height)*value.stride;
                if(copiedBytes>512U*1024U*1024U-byteCount) { malformed=true; break; }
                copiedBytes+=byteCount;
                if(!value.id || !*value.id || value.bitAlignment<0 || value.bitAlignment>2 || value.registration<0 || value.registration>3
                    || std::find(ids.begin(),ids.end(),value.id)!=ids.end()) { malformed=true; break; }
                resource.descriptor={value.id,value.displayName?value.displayName:"",value.groupId?value.groupId:"",value.registeredResourceId?value.registeredResourceId:"",value.registration};
                ids.push_back(resource.descriptor.id); resource.bitAlignment=value.bitAlignment;
                resource.image = makeRuntimeImage(
                    value.data, value.width, value.height, value.stride, value.pixelFormat, value.bitsPerPixel,
                    value.sourceFormat, ImageLeaseGuard(0, releaseImage), loader, snapshotFactory, independent);
                if(!resource.image.isValid()) { malformed=true; break; }
                outputFrame.images.push_back(std::move(resource));
            }
            frameLeaseGuard.releaseNow();
        } else if ((view->presentMask & 1U) != 0U && view->imageCount==0) {
            outputFrame.image = makeRuntimeImage(view->image.data, view->image.width, view->image.height,
                view->image.stride, view->image.pixelFormat, view->image.bitsPerPixel,
                view->image.sourceFormat, std::move(frameLeaseGuard), loader, snapshotFactory, independent);
            if (!outputFrame.image->isValid()) {
                outputFrame.image.reset();
                malformed = true;
            }
        } else {
            frameLeaseGuard.releaseNow();
        }
        if ((view->presentMask & 2U) != 0U) {
            auto range = makeRuntimeRange(view->range, sampleStorageFactory, independent);
            if (range.isValid()) {
                outputFrame.range = std::move(range);
            } else {
                malformed = true;
            }
        }
        if ((view->presentMask & 4U) != 0U) {
            auto cloud = makeRuntimePointCloud(view->pointCloud, sampleStorageFactory, independent);
            if (cloud.isValid()) {
                outputFrame.pointCloud = std::move(cloud);
            } else {
                malformed = true;
            }
        }
    } catch (const std::exception& exception) {
        frameLeaseGuard.releaseNow();
        outputFrame = RuntimeFrame{}; // discard any partial frame (releases a transferred lease)
        reportCallbackFailure(exception.what());
        return;
    } catch (...) {
        frameLeaseGuard.releaseNow();
        outputFrame = RuntimeFrame{};
        reportCallbackFailure(nullptr);
        return;
    }
    if (malformed || !outputFrame.isValid()) {
        if (invocation) {
            invocation->rejected = true;
            self->dispatchLog(
                "show() rejected an invalid frame payload; this invocation publishes no output.",
                true);
        } else {
            self->dispatchLog("show() rejected an invalid frame payload.", true);
        }
        return;
    }
    try {
        if (invocation) {
            if (invocation->callbacks.frameOutput) {
                invocation->callbacks.frameOutput(destination, std::move(outputFrame));
            }
            invocation->producedOutput = true;
        } else {
            RuntimeOutput output;
            output.destination = destination;
            output.frame = std::move(outputFrame);
            self->dispatchAsyncOutput(std::move(output));
        }
    } catch (const std::exception& exception) {
        reportCallbackFailure(exception.what());
    } catch (...) {
        reportCallbackFailure(nullptr);
    }
}

} // namespace builder::script
