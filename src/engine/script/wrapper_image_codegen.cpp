#include "script/wrapper_codegen.hpp"

#include <string>

namespace playground::script::codegen {

void emitImageTypes(std::string& out) {
    // Core Image data structure for pure C++ operations
    out += "enum class ImagePixelFormat {\n";
    out += "    Unknown = 0,\n";
    out += "    Mono8,\n";
    out += "    Mono10Packed,\n";
    out += "    Mono12Packed,\n";
    out += "    Mono14Packed,\n";
    out += "    Mono16,\n";
    out += "    Mono32,\n";
    out += "    Binary,\n";
    out += "    RGB24,\n";
    out += "    BGR24,\n";
    out += "    YCbCr422_8,\n";
    out += "    YCbCr422_8_CbYCrY,\n";
    out += "    RGBA32,\n";
    out += "    RGB30,\n";
    out += "    RGB48,\n";
    out += "    BGR48,\n";
    out += "    RGB10Packed,\n";
    out += "    RGB12Packed,\n";
    out += "    RGB14Packed,\n";
    out += "    BGR10Packed,\n";
    out += "    BGR12Packed,\n";
    out += "    BGR14Packed,\n";
    out += "    RGBA10Packed,\n";
    out += "    RGBA12Packed,\n";
    out += "    RGBA14Packed,\n";
    out += "    RGBA64,\n";
    out += "    BGRA32,\n";
    out += "    BGRA10Packed,\n";
    out += "    BGRA12Packed,\n";
    out += "    BGRA14Packed,\n";
    out += "    BGRA64,\n";
    out += "    RGBX32,\n";
    out += "    RGBX10Packed,\n";
    out += "    RGBX12Packed,\n";
    out += "    RGBX14Packed,\n";
    out += "    RGBX64,\n";
    out += "    BayerGR8,\n";
    out += "    BayerGR10,\n";
    out += "    BayerGR12,\n";
    out += "    BayerGR14,\n";
    out += "    BayerGR16,\n";
    out += "    BayerRG8,\n";
    out += "    BayerRG10,\n";
    out += "    BayerRG12,\n";
    out += "    BayerRG14,\n";
    out += "    BayerRG16,\n";
    out += "    BayerGB8,\n";
    out += "    BayerGB10,\n";
    out += "    BayerGB12,\n";
    out += "    BayerGB14,\n";
    out += "    BayerGB16,\n";
    out += "    BayerBG8,\n";
    out += "    BayerBG10,\n";
    out += "    BayerBG12,\n";
    out += "    BayerBG14,\n";
    out += "    BayerBG16,\n";
    out += "    BiColorRGBG8,\n";
    out += "    BiColorRGBG10,\n";
    out += "    BiColorRGBG12,\n";
    out += "    BiColorGRGB8,\n";
    out += "    BiColorGRGB10,\n";
    out += "    BiColorGRGB12,\n";
    out += "    BiColorBGRG8,\n";
    out += "    BiColorBGRG10,\n";
    out += "    BiColorBGRG12,\n";
    out += "    BiColorGBGR8,\n";
    out += "    BiColorGBGR10,\n";
    out += "    BiColorGBGR12,\n";
    out += "    Raw,\n";
    out += "    Jpeg,\n";
    out += "    Mono32Signed,\n";
    out += "    Mono32Float\n";
    out += "};\n\n";
    out += "int defaultChannelsForPixelFormat(ImagePixelFormat format) {\n";
    out += "    switch (format) {\n";
    out += "    case ImagePixelFormat::RGB24:\n";
    out += "    case ImagePixelFormat::BGR24:\n";
    out += "    case ImagePixelFormat::RGB30:\n";
    out += "    case ImagePixelFormat::RGB48:\n";
    out += "    case ImagePixelFormat::BGR48:\n";
    out += "    case ImagePixelFormat::RGB10Packed:\n";
    out += "    case ImagePixelFormat::RGB12Packed:\n";
    out += "    case ImagePixelFormat::RGB14Packed:\n";
    out += "    case ImagePixelFormat::BGR10Packed:\n";
    out += "    case ImagePixelFormat::BGR12Packed:\n";
    out += "    case ImagePixelFormat::BGR14Packed:\n";
    out += "        return 3;\n";
    out += "    case ImagePixelFormat::RGBA32:\n";
    out += "    case ImagePixelFormat::RGBA10Packed:\n";
    out += "    case ImagePixelFormat::RGBA12Packed:\n";
    out += "    case ImagePixelFormat::RGBA14Packed:\n";
    out += "    case ImagePixelFormat::RGBA64:\n";
    out += "    case ImagePixelFormat::BGRA32:\n";
    out += "    case ImagePixelFormat::BGRA10Packed:\n";
    out += "    case ImagePixelFormat::BGRA12Packed:\n";
    out += "    case ImagePixelFormat::BGRA14Packed:\n";
    out += "    case ImagePixelFormat::BGRA64:\n";
    out += "    case ImagePixelFormat::RGBX32:\n";
    out += "    case ImagePixelFormat::RGBX10Packed:\n";
    out += "    case ImagePixelFormat::RGBX12Packed:\n";
    out += "    case ImagePixelFormat::RGBX14Packed:\n";
    out += "    case ImagePixelFormat::RGBX64:\n";
    out += "        return 4;\n";
    out += "    default:\n";
    out += "        return 1;\n";
    out += "    }\n";
    out += "}\n\n";
    out += R"GEN(enum class _dynamicFilterStorageOrigin : std::uint8_t { Empty = 0, BorrowedInput, ExternalBorrow, Owned };

template <typename T>
static std::shared_ptr<T[]> _dynamicFilterAllocUninitialized(std::size_t count) {
    return std::shared_ptr<T[]>(new T[count]);
}

static int _dynamicFilterDefaultBitsPerPixel(ImagePixelFormat format) {
    switch (format) {
    case ImagePixelFormat::Mono8:
    case ImagePixelFormat::BayerGR8:
    case ImagePixelFormat::BayerRG8:
    case ImagePixelFormat::BayerGB8:
    case ImagePixelFormat::BayerBG8:
    case ImagePixelFormat::Raw:
        return 8;
    case ImagePixelFormat::Mono16:
    case ImagePixelFormat::BayerGR16:
    case ImagePixelFormat::BayerRG16:
    case ImagePixelFormat::BayerGB16:
    case ImagePixelFormat::BayerBG16:
        return 16;
    case ImagePixelFormat::Mono32:
    case ImagePixelFormat::Mono32Signed:
    case ImagePixelFormat::Mono32Float:
        return 32;
    case ImagePixelFormat::RGB24:
    case ImagePixelFormat::BGR24:
        return 24;
    case ImagePixelFormat::RGBA32:
    case ImagePixelFormat::BGRA32:
    case ImagePixelFormat::RGBX32:
        return 32;
    case ImagePixelFormat::RGB48:
    case ImagePixelFormat::BGR48:
        return 48;
    case ImagePixelFormat::RGBA64:
    case ImagePixelFormat::BGRA64:
    case ImagePixelFormat::RGBX64:
        return 64;
    default:
        return 0;
    }
}

static std::size_t _dynamicFilterMinRowBytes(int width, int channels, ImagePixelFormat format, int bitsPerPixel) {
    if (width <= 0) return 0;
    const int resolvedBits = bitsPerPixel > 0 ? bitsPerPixel : _dynamicFilterDefaultBitsPerPixel(format);
    if (resolvedBits > 0) {
        const auto bits = static_cast<std::size_t>(width) * static_cast<std::size_t>(resolvedBits);
        return (bits + 7U) / 8U;
    }
    const auto perPixel = channels > 0 ? static_cast<std::size_t>(channels) : std::size_t{1};
    return static_cast<std::size_t>(width) * perPixel;
}

class Image {
)GEN";
    out += R"GEN(public:
    Image() = default;
    Image(const unsigned char* data, int width, int height, int channels, int step,
          ImagePixelFormat pixelFormat = ImagePixelFormat::Unknown,
          int bitsPerPixel = 0, int sourceFormat = 0)
        : _dynamicFilterOrigin(data ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _data(data), _width(width), _height(height),
          _channels(channels > 0 ? channels : defaultChannelsForPixelFormat(pixelFormat)), _step(step),
          _pixelFormat(pixelFormat), _bitsPerPixel(bitsPerPixel), _sourceFormat(sourceFormat) {}

    Image(const Image& source)
        : _dynamicFilterOrigin(source._dynamicFilterOrigin), _storage(source._storage), _data(source._data),
          _width(source._width), _height(source._height), _channels(source._channels), _step(source._step),
          _pixelFormat(source._pixelFormat), _bitsPerPixel(source._bitsPerPixel), _sourceFormat(source._sourceFormat),
          _bitAlignment(source._bitAlignment), _dynamicFilterEpoch(source._dynamicFilterEpoch),
          _dynamicFilterWritableExposed(source._dynamicFilterWritableExposed) {
        _dynamicFilterRequireBorrow(source._dynamicFilterEpoch);
        if (source._dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && source._dynamicFilterWritableExposed && source._storage) {
            _storage = _dynamicFilterCopyReadableStorage(source._dynamicFilterOrigin, source._data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel);
            _data = _storage.get();
            _dynamicFilterWritableExposed = false;
        }
    }
    Image(Image&&) noexcept = default;
    Image& operator=(Image&&) noexcept = default;
    Image& operator=(const Image& source) {
        if (this != &source) {
            Image copy(source);
            _dynamicFilterSwap(copy);
        }
        return *this;
    }

    static Image create(int width, int height, ImagePixelFormat pixelFormat, int bitsPerPixel = 0, int stride = 0) {
        if (width <= 0 || height <= 0) throw std::invalid_argument("Image::create requires positive dimensions");
        const int channels = defaultChannelsForPixelFormat(pixelFormat);
        int bits = bitsPerPixel;
        if (bits == 0) {
            bits = _dynamicFilterDefaultBitsPerPixel(pixelFormat);
            if (bits <= 0) throw std::invalid_argument("Image::create requires a known unpacked pixel format");
        }
        if (bits <= 0) throw std::invalid_argument("Image::create requires positive bitsPerPixel");
        std::size_t minRowBytes = 0;
        if (stride == 0) {
            if (bits % 8 != 0) throw std::invalid_argument("Image::create cannot derive a stride for packed formats; pass stride explicitly");
            minRowBytes = static_cast<std::size_t>(width) * (static_cast<std::size_t>(bits) / 8U);
        } else {
            minRowBytes = _dynamicFilterMinRowBytes(width, channels, pixelFormat, bits);
            if (stride < 0 || static_cast<std::size_t>(stride) < minRowBytes)
                throw std::invalid_argument("Image::create stride is smaller than the minimum row size");
        }
        if (minRowBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::invalid_argument("Image::create stride overflows int");
        const int resolvedStride = stride == 0 ? static_cast<int>(minRowBytes) : stride;
        if (resolvedStride <= 0) throw std::invalid_argument("Image::create requires a positive stride");
        if (static_cast<std::size_t>(height) > (512U * 1024U * 1024U) / static_cast<std::size_t>(resolvedStride))
            throw std::runtime_error("Image::create exceeds the storage limit");
        const auto total = static_cast<std::size_t>(height) * static_cast<std::size_t>(resolvedStride);
        Image result;
        result._dynamicFilterOrigin = _dynamicFilterStorageOrigin::Owned;
        result._storage = std::shared_ptr<unsigned char[]>(new unsigned char[total]());
        result._data = result._storage.get();
        result._width = width;
        result._height = height;
        result._channels = channels;
        result._step = resolvedStride;
        result._pixelFormat = pixelFormat;
        result._bitsPerPixel = bits;
        result._dynamicFilterWritableExposed = false;
        return result;
    }

    static Image _dynamicFilterBorrowedInput(const unsigned char* data, int width, int height, int channels, int step,
                                             ImagePixelFormat pixelFormat, int bitsPerPixel, int sourceFormat,
                                             int bitAlignment, std::uint64_t epoch) {
        Image result;
        result._dynamicFilterOrigin = data ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::Empty;
        result._data = data;
        result._width = width;
        result._height = height;
        result._channels = channels > 0 ? channels : defaultChannelsForPixelFormat(pixelFormat);
        result._step = step;
        result._pixelFormat = pixelFormat;
        result._bitsPerPixel = bitsPerPixel;
        result._sourceFormat = sourceFormat;
        result._bitAlignment = bitAlignment;
        result._dynamicFilterEpoch = epoch;
        return result;
    }

    static Image _dynamicFilterMakeOwnedUninitialized(int width, int height, int channels, int step,
                                                      ImagePixelFormat pixelFormat, int bitsPerPixel,
                                                      int sourceFormat, int bitAlignment) {
        const auto total = _dynamicFilterStorageBytes(width, height, step);
        Image result;
        result._dynamicFilterOrigin = _dynamicFilterStorageOrigin::Owned;
        result._storage = _dynamicFilterAllocUninitialized<unsigned char>(total);
        result._data = result._storage.get();
        result._width = width;
        result._height = height;
        result._channels = channels;
        result._step = step;
        result._pixelFormat = pixelFormat;
        result._bitsPerPixel = bitsPerPixel;
        result._sourceFormat = sourceFormat;
        result._bitAlignment = bitAlignment;
        result._dynamicFilterWritableExposed = false;
        return result;
    }

    unsigned char* _dynamicFilterOwnedWritePtr() { return _storage.get(); }

    void _dynamicFilterRequireValidBorrow() const { _dynamicFilterRequireBorrow(_dynamicFilterEpoch); }

    Image _dynamicFilterSnapshotForFrame() const {
        _dynamicFilterRequireValidBorrow();
        if (_dynamicFilterOrigin == _dynamicFilterStorageOrigin::ExternalBorrow ||
            (_dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && _dynamicFilterWritableExposed))
            return clone();
        return *this;
    }

    bool _dynamicFilterNeedsEmitSnapshot() const {
        if (_dynamicFilterOrigin != _dynamicFilterStorageOrigin::ExternalBorrow || !_data
            || _width <= 0 || _height <= 0 || _step <= 0) return false;
        return _dynamicFilterBorrowedRowExtent(_width, _channels, _step, _pixelFormat, _bitsPerPixel) < static_cast<std::size_t>(_step);
    }

)GEN";
    out += R"GEN(    const unsigned char* data() const {
        _dynamicFilterRequireValidBorrow();
        return _data;
    }
    unsigned char* mutableData() {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return nullptr;
        _dynamicFilterRequireStride(_dynamicFilterMinRowBytes(_width, _channels, _pixelFormat, _bitsPerPixel));
        if (_dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && _storage && _storage.use_count() == 1) {
            _dynamicFilterWritableExposed = true;
            return _storage.get();
        }
        _storage = _dynamicFilterCopyReadableStorage(_dynamicFilterOrigin, _data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel);
        _data = _storage.get();
        _dynamicFilterOrigin = _dynamicFilterStorageOrigin::Owned;
        _dynamicFilterEpoch = 0;
        _dynamicFilterWritableExposed = true;
        return _storage.get();
    }
    unsigned char at(int y, int x, int c = 0) const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) throw std::out_of_range("Image::at on an invalid image");
        if (_bitsPerPixel > _channels * 8) throw std::runtime_error("at() is byte access; use sampleAt/setSample for wide scalars");
        if (y < 0 || x < 0 || c < 0 || y >= _height || x >= _width || c >= _channels)
            throw std::out_of_range("Image::at index out of range");
        _dynamicFilterRequireStride(_dynamicFilterMinRowBytes(_width, _channels, _pixelFormat, _bitsPerPixel));
        const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(_step) +
            static_cast<std::size_t>(x) * static_cast<std::size_t>(_channels) + static_cast<std::size_t>(c);
        if (offset >= static_cast<std::size_t>(_height) * static_cast<std::size_t>(_step))
            throw std::out_of_range("Image::at index out of range");
        return _data[offset];
    }
    unsigned char& mutableAt(int y, int x, int c = 0) {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) throw std::out_of_range("Image::mutableAt on an invalid image");
        if (_bitsPerPixel > _channels * 8) throw std::runtime_error("mutableAt() is byte access; use sampleAt/setSample for wide scalars");
        if (y < 0 || x < 0 || c < 0 || y >= _height || x >= _width || c >= _channels)
            throw std::out_of_range("Image::mutableAt index out of range");
        _dynamicFilterRequireStride(_dynamicFilterMinRowBytes(_width, _channels, _pixelFormat, _bitsPerPixel));
        _dynamicFilterDetach();
        _dynamicFilterWritableExposed = true;
        return _storage[static_cast<std::size_t>(y) * static_cast<std::size_t>(_step) +
            static_cast<std::size_t>(x) * static_cast<std::size_t>(_channels) + static_cast<std::size_t>(c)];
    }
    int bitAlignment() const { return _bitAlignment; }
    Image& setBitAlignment(int value) { _bitAlignment = value; return *this; }
    double sampleAt(int y, int x) const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return std::numeric_limits<double>::quiet_NaN();
        if (y < 0 || x < 0 || y >= _height || x >= _width) return std::numeric_limits<double>::quiet_NaN();
        std::size_t sampleBytes = 0;
        if (_pixelFormat == ImagePixelFormat::Mono8) sampleBytes = 1;
        else if (_pixelFormat == ImagePixelFormat::Mono16) sampleBytes = 2;
        else if (_pixelFormat == ImagePixelFormat::Mono32 || _pixelFormat == ImagePixelFormat::Mono32Signed ||
                 _pixelFormat == ImagePixelFormat::Mono32Float) sampleBytes = 4;
        else throw std::runtime_error("sampleAt requires an unpacked monochrome image");
        _dynamicFilterRequireStride(static_cast<std::size_t>(_width) * sampleBytes);
        const unsigned char* row = _data + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
        if (_pixelFormat == ImagePixelFormat::Mono8) return row[x];
        if (_pixelFormat == ImagePixelFormat::Mono16) { std::uint16_t v; std::memcpy(&v, row + x * 2, 2); return v; }
        if (_pixelFormat == ImagePixelFormat::Mono32) { std::uint32_t v; std::memcpy(&v, row + x * 4, 4); return v; }
        if (_pixelFormat == ImagePixelFormat::Mono32Signed) { std::int32_t v; std::memcpy(&v, row + x * 4, 4); return v; }
        if (_pixelFormat == ImagePixelFormat::Mono32Float) { float v; std::memcpy(&v, row + x * 4, 4); return v; }
        throw std::runtime_error("sampleAt requires an unpacked monochrome image");
    }
    void setSample(int y, int x, double value) {
        _dynamicFilterRequireValidBorrow();
        if (!isValid() || y < 0 || x < 0 || y >= _height || x >= _width) throw std::out_of_range("Image sample index");
        std::size_t sampleBytes = 0;
        if (_pixelFormat == ImagePixelFormat::Mono8) sampleBytes = 1;
        else if (_pixelFormat == ImagePixelFormat::Mono16) sampleBytes = 2;
        else if (_pixelFormat == ImagePixelFormat::Mono32 || _pixelFormat == ImagePixelFormat::Mono32Signed ||
                 _pixelFormat == ImagePixelFormat::Mono32Float) sampleBytes = 4;
        else throw std::out_of_range("Unsupported image format or sample range");
        _dynamicFilterRequireStride(static_cast<std::size_t>(_width) * sampleBytes);
        if (_pixelFormat == ImagePixelFormat::Mono32Float) {
            if (std::isfinite(value) && std::abs(value) > std::numeric_limits<float>::max()) throw std::out_of_range("float32 sample");
            _dynamicFilterDetach();
            unsigned char* row = _storage.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
            const float v = static_cast<float>(value); std::memcpy(row + static_cast<std::size_t>(x) * 4U, &v, 4); return;
        }
        if (!std::isfinite(value) || value != std::trunc(value)) throw std::out_of_range("Integral sample required");
        if (_pixelFormat == ImagePixelFormat::Mono8) {
            if (value < 0 || value > 255) throw std::out_of_range("Unsupported image format or sample range");
            _dynamicFilterDetach();
            unsigned char* row = _storage.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
            row[x] = static_cast<unsigned char>(value);
            return;
        }
        if (_pixelFormat == ImagePixelFormat::Mono16) {
            if (value < 0 || value > 65535) throw std::out_of_range("Unsupported image format or sample range");
            _dynamicFilterDetach();
            unsigned char* row = _storage.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
            const std::uint16_t v = static_cast<std::uint16_t>(value); std::memcpy(row + static_cast<std::size_t>(x) * 2U, &v, 2);
            return;
        }
        if (_pixelFormat == ImagePixelFormat::Mono32) {
            if (value < 0 || value > 4294967295.0) throw std::out_of_range("Unsupported image format or sample range");
            _dynamicFilterDetach();
            unsigned char* row = _storage.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
            const std::uint32_t v = static_cast<std::uint32_t>(value); std::memcpy(row + static_cast<std::size_t>(x) * 4U, &v, 4);
            return;
        }
        if (_pixelFormat == ImagePixelFormat::Mono32Signed) {
            if (value < -2147483648.0 || value > 2147483647.0) throw std::out_of_range("Unsupported image format or sample range");
            _dynamicFilterDetach();
            unsigned char* row = _storage.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
            const std::int32_t v = static_cast<std::int32_t>(value); std::memcpy(row + static_cast<std::size_t>(x) * 4U, &v, 4);
            return;
        }
        throw std::out_of_range("Unsupported image format or sample range");
    }
)GEN";
    out += R"GEN(    Image clone() const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return Image{};
        _dynamicFilterRequireStride(_dynamicFilterMinRowBytes(_width, _channels, _pixelFormat, _bitsPerPixel));
        auto storage = _dynamicFilterCopyReadableStorage(_dynamicFilterOrigin, _data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel);
        Image result;
        result._dynamicFilterOrigin = _dynamicFilterStorageOrigin::Owned;
        result._storage = std::move(storage);
        result._data = result._storage.get();
        result._width = _width;
        result._height = _height;
        result._channels = _channels;
        result._step = _step;
        result._pixelFormat = _pixelFormat;
        result._bitsPerPixel = _bitsPerPixel;
        result._sourceFormat = _sourceFormat;
        result._bitAlignment = _bitAlignment;
        result._dynamicFilterEpoch = 0;
        result._dynamicFilterWritableExposed = false;
        return result;
    }
    int width() const { return _width; }
    int height() const { return _height; }
    int channels() const { return _channels; }
    int step() const { return _step; }
    int stride() const { return _step; }
    ImagePixelFormat pixelFormat() const { return _pixelFormat; }
    int pixelFormatValue() const { return static_cast<int>(_pixelFormat); }
    int bitsPerPixel() const { return _bitsPerPixel; }
    int sourceFormat() const { return _sourceFormat; }
    bool isValid() const {
        return _data != nullptr && _width > 0 && _height > 0 &&
            (_dynamicFilterOrigin != _dynamicFilterStorageOrigin::BorrowedInput || _dynamicFilterBorrowValid(_dynamicFilterEpoch));
    }

private:
    static std::size_t _dynamicFilterBorrowedRowExtent(int width, int channels, int step, ImagePixelFormat pixelFormat, int bitsPerPixel) {
        if (step <= 0) return 0;
        if (pixelFormat == ImagePixelFormat::Unknown && bitsPerPixel <= 0) return static_cast<std::size_t>(step);
        std::size_t extent = _dynamicFilterMinRowBytes(width, channels, pixelFormat, bitsPerPixel);
        const auto byFormatDefault = _dynamicFilterMinRowBytes(width, channels, pixelFormat, 0);
        if (byFormatDefault > extent) extent = byFormatDefault;
        const auto byChannels = width > 0 ? static_cast<std::size_t>(width) * static_cast<std::size_t>(channels > 0 ? channels : 1) : std::size_t{0};
        if (byChannels > extent) extent = byChannels;
        const auto stride = static_cast<std::size_t>(step);
        return extent < stride ? extent : stride;
    }
    static std::shared_ptr<unsigned char[]> _dynamicFilterCopyReadableStorage(_dynamicFilterStorageOrigin origin, const unsigned char* data, int width, int height, int channels, int step, ImagePixelFormat pixelFormat, int bitsPerPixel) {
        const auto total = _dynamicFilterStorageBytes(width, height, step);
        auto storage = _dynamicFilterAllocUninitialized<unsigned char>(total);
        if (total == 0) return storage;
        if (!data) { std::memset(storage.get(), 0, total); return storage; }
        std::size_t copyBytes = total;
        if (origin == _dynamicFilterStorageOrigin::ExternalBorrow) {
            const auto extent = _dynamicFilterBorrowedRowExtent(width, channels, step, pixelFormat, bitsPerPixel);
            const auto readable = static_cast<std::size_t>(height - 1) * static_cast<std::size_t>(step) + extent;
            copyBytes = readable < total ? readable : total;
        }
        if (copyBytes > 0) std::memcpy(storage.get(), data, copyBytes);
        if (copyBytes < total) std::memset(storage.get() + copyBytes, 0, total - copyBytes);
        return storage;
    }
    static std::size_t _dynamicFilterStorageBytes(int width, int height, int step) {
        if (width <= 0 || height <= 0 || step <= 0) throw std::runtime_error("Invalid image storage size");
        const auto strideBytes = static_cast<std::size_t>(step);
        if (static_cast<std::size_t>(height) > (512U * 1024U * 1024U) / strideBytes) throw std::runtime_error("Invalid image storage size");
        return static_cast<std::size_t>(height) * strideBytes;
    }
    void _dynamicFilterRequireStride(std::size_t minRowBytes) const {
        if (_step <= 0 || static_cast<std::size_t>(_step) < minRowBytes) throw std::runtime_error("Invalid image stride");
    }
    void _dynamicFilterDetach() {
        if (_dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && _storage && _storage.use_count() == 1) return;
        _storage = _dynamicFilterCopyReadableStorage(_dynamicFilterOrigin, _data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel);
        _data = _storage.get();
        _dynamicFilterOrigin = _dynamicFilterStorageOrigin::Owned;
        _dynamicFilterEpoch = 0;
        _dynamicFilterWritableExposed = false;
    }
    void _dynamicFilterSwap(Image& other) noexcept {
        using std::swap;
        swap(_dynamicFilterOrigin, other._dynamicFilterOrigin);
        swap(_storage, other._storage);
        swap(_data, other._data);
        swap(_width, other._width);
        swap(_height, other._height);
        swap(_channels, other._channels);
        swap(_step, other._step);
        swap(_pixelFormat, other._pixelFormat);
        swap(_bitsPerPixel, other._bitsPerPixel);
        swap(_sourceFormat, other._sourceFormat);
        swap(_bitAlignment, other._bitAlignment);
        swap(_dynamicFilterEpoch, other._dynamicFilterEpoch);
        swap(_dynamicFilterWritableExposed, other._dynamicFilterWritableExposed);
    }
    _dynamicFilterStorageOrigin _dynamicFilterOrigin = _dynamicFilterStorageOrigin::Empty;
    std::shared_ptr<unsigned char[]> _storage;
    const unsigned char* _data = nullptr;
    int _width = 0;
    int _height = 0;
    int _channels = 0;
    int _step = 0;
    ImagePixelFormat _pixelFormat = ImagePixelFormat::Unknown;
    int _bitsPerPixel = 0;
    int _sourceFormat = 0;
    int _bitAlignment = 0;
    std::uint64_t _dynamicFilterEpoch = 0;
    bool _dynamicFilterWritableExposed = false;
};
)GEN";
    out += "\n";
}

} // namespace playground::script::codegen
