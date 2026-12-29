enum class ImagePixelFormat {
    Unknown = 0,
    Mono8,
    Mono10,
    Mono12,
    Mono14,
    Mono16,
    Mono32,
    Binary,
    RGB24,
    BGR24,
    YCbCr422_8,
    YCbCr422_8_CbYCrY,
    RGBA32,
    RGB48,
    BGR48,
    RGB10,
    RGB12,
    RGB14,
    BGR10,
    BGR12,
    BGR14,
    RGBA10,
    RGBA12,
    RGBA14,
    RGBA64,
    BGRA32,
    BGRA10,
    BGRA12,
    BGRA14,
    BGRA64,
    RGBX32,
    RGBX10,
    RGBX12,
    RGBX14,
    RGBX64,
    BayerGR8,
    BayerGR10,
    BayerGR12,
    BayerGR14,
    BayerGR16,
    BayerRG8,
    BayerRG10,
    BayerRG12,
    BayerRG14,
    BayerRG16,
    BayerGB8,
    BayerGB10,
    BayerGB12,
    BayerGB14,
    BayerGB16,
    BayerBG8,
    BayerBG10,
    BayerBG12,
    BayerBG14,
    BayerBG16,
    BiColorRGBG8,
    BiColorRGBG10,
    BiColorRGBG12,
    BiColorGRGB8,
    BiColorGRGB10,
    BiColorGRGB12,
    BiColorBGRG8,
    BiColorBGRG10,
    BiColorBGRG12,
    BiColorGBGR8,
    BiColorGBGR10,
    BiColorGBGR12,
    Raw,
    Jpeg,
    Mono32Signed,
    Mono32Float,
    BGRX32 = 71  // B, G, R, unused X byte; X is not alpha.
};

// How samples of 10, 12 and 14 bits lie in memory; every other depth is Packed.
enum class ImagePacking {
    Packed = 0,  // without gaps, lowest bit first (GenICam Mono12p)
    LowBits,     // in the low bits of 16-bit words
    HighBits,    // in the high bits of 16-bit words
    PackedPairs  // two samples in three bytes (GigE Vision Mono12Packed)
};

inline int defaultChannelsForPixelFormat(ImagePixelFormat format) {
    switch (format) {
    case ImagePixelFormat::RGB24:
    case ImagePixelFormat::BGR24:
    case ImagePixelFormat::RGB48:
    case ImagePixelFormat::BGR48:
    case ImagePixelFormat::RGB10:
    case ImagePixelFormat::RGB12:
    case ImagePixelFormat::RGB14:
    case ImagePixelFormat::BGR10:
    case ImagePixelFormat::BGR12:
    case ImagePixelFormat::BGR14:
        return 3;
    case ImagePixelFormat::RGBA32:
    case ImagePixelFormat::RGBA10:
    case ImagePixelFormat::RGBA12:
    case ImagePixelFormat::RGBA14:
    case ImagePixelFormat::RGBA64:
    case ImagePixelFormat::BGRA32:
    case ImagePixelFormat::BGRA10:
    case ImagePixelFormat::BGRA12:
    case ImagePixelFormat::BGRA14:
    case ImagePixelFormat::BGRA64:
    case ImagePixelFormat::RGBX32:
    case ImagePixelFormat::BGRX32:
    case ImagePixelFormat::RGBX10:
    case ImagePixelFormat::RGBX12:
    case ImagePixelFormat::RGBX14:
    case ImagePixelFormat::RGBX64:
        return 4;
    case ImagePixelFormat::BiColorRGBG8:
    case ImagePixelFormat::BiColorRGBG10:
    case ImagePixelFormat::BiColorRGBG12:
    case ImagePixelFormat::BiColorGRGB8:
    case ImagePixelFormat::BiColorGRGB10:
    case ImagePixelFormat::BiColorGRGB12:
    case ImagePixelFormat::BiColorBGRG8:
    case ImagePixelFormat::BiColorBGRG10:
    case ImagePixelFormat::BiColorBGRG12:
    case ImagePixelFormat::BiColorGBGR8:
    case ImagePixelFormat::BiColorGBGR10:
    case ImagePixelFormat::BiColorGBGR12:
        return 2;
    default:
        return 1;
    }
}

enum class _dynamicFilterStorageOrigin : std::uint8_t { Empty = 0, BorrowedInput, ExternalBorrow, Owned };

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
    case ImagePixelFormat::Binary:
        return 1;
    case ImagePixelFormat::YCbCr422_8:
    case ImagePixelFormat::YCbCr422_8_CbYCrY:
        return 16;
    case ImagePixelFormat::RGB24:
    case ImagePixelFormat::BGR24:
        return 24;
    case ImagePixelFormat::RGBA32:
    case ImagePixelFormat::BGRA32:
    case ImagePixelFormat::RGBX32:
    case ImagePixelFormat::BGRX32:
        return 32;
    case ImagePixelFormat::RGB48:
    case ImagePixelFormat::BGR48:
        return 48;
    case ImagePixelFormat::BiColorRGBG8:
    case ImagePixelFormat::BiColorGRGB8:
    case ImagePixelFormat::BiColorBGRG8:
    case ImagePixelFormat::BiColorGBGR8:
        return 16;
    case ImagePixelFormat::RGBA64:
    case ImagePixelFormat::BGRA64:
    case ImagePixelFormat::RGBX64:
        return 64;
    default:
        return 0;
    }
}

// Bits of one sample that takes neither whole bytes nor whole words; 0 for every other format.
static int _dynamicFilterPartialSampleBits(ImagePixelFormat format) {
    switch (format) {
    case ImagePixelFormat::Mono10: case ImagePixelFormat::RGB10: case ImagePixelFormat::BGR10:
    case ImagePixelFormat::RGBA10: case ImagePixelFormat::BGRA10: case ImagePixelFormat::RGBX10:
    case ImagePixelFormat::BayerGR10: case ImagePixelFormat::BayerRG10: case ImagePixelFormat::BayerGB10: case ImagePixelFormat::BayerBG10:
    case ImagePixelFormat::BiColorRGBG10: case ImagePixelFormat::BiColorGRGB10: case ImagePixelFormat::BiColorBGRG10: case ImagePixelFormat::BiColorGBGR10:
        return 10;
    case ImagePixelFormat::Mono12: case ImagePixelFormat::RGB12: case ImagePixelFormat::BGR12:
    case ImagePixelFormat::RGBA12: case ImagePixelFormat::BGRA12: case ImagePixelFormat::RGBX12:
    case ImagePixelFormat::BayerGR12: case ImagePixelFormat::BayerRG12: case ImagePixelFormat::BayerGB12: case ImagePixelFormat::BayerBG12:
    case ImagePixelFormat::BiColorRGBG12: case ImagePixelFormat::BiColorGRGB12: case ImagePixelFormat::BiColorBGRG12: case ImagePixelFormat::BiColorGBGR12:
        return 12;
    case ImagePixelFormat::Mono14: case ImagePixelFormat::RGB14: case ImagePixelFormat::BGR14:
    case ImagePixelFormat::RGBA14: case ImagePixelFormat::BGRA14: case ImagePixelFormat::RGBX14:
    case ImagePixelFormat::BayerGR14: case ImagePixelFormat::BayerRG14: case ImagePixelFormat::BayerGB14: case ImagePixelFormat::BayerBG14:
        return 14;
    default:
        return 0;
    }
}

// Bits from one pixel to the next. The reported number describes the source and counts only for a format of unknown size.
static int _dynamicFilterStoredBitsPerPixel(ImagePixelFormat format, ImagePacking packing, int reportedBits) {
    int bits = _dynamicFilterPartialSampleBits(format);
    if (bits == 0) {
        bits = _dynamicFilterDefaultBitsPerPixel(format);
        return bits != 0 ? bits : reportedBits;
    }
    if (packing == ImagePacking::LowBits || packing == ImagePacking::HighBits) bits = 16;
    else if (packing == ImagePacking::PackedPairs) bits = 12;
    return bits * defaultChannelsForPixelFormat(format);
}

// Components of one pixel. The given number counts only for a format of unknown size.
static int _dynamicFilterChannels(ImagePixelFormat format, int given) {
    const bool known = _dynamicFilterStoredBitsPerPixel(format, ImagePacking::Packed, 0) != 0;
    return known || given <= 0 ? defaultChannelsForPixelFormat(format) : given;
}

// Bits of the one sample of a Mono or Bayer pixel; 0 for formats whose pixel is not one number.
static int _dynamicFilterSingleSampleBits(ImagePixelFormat format) {
    if (defaultChannelsForPixelFormat(format) != 1) return 0;
    switch (format) {
    case ImagePixelFormat::Raw:
    case ImagePixelFormat::Jpeg:
    case ImagePixelFormat::Binary:
    case ImagePixelFormat::YCbCr422_8:
    case ImagePixelFormat::YCbCr422_8_CbYCrY:
        return 0;
    default: {
        const int bits = _dynamicFilterPartialSampleBits(format);
        return bits != 0 ? bits : _dynamicFilterDefaultBitsPerPixel(format);
    }
    }
}

// Reads one sample of 10, 12 or 14 bits, and only the bytes that hold it.
static unsigned _dynamicFilterReadPartialSample(const unsigned char* row, std::size_t x, int bits, ImagePacking packing) {
    const unsigned mask = (1U << bits) - 1U;
    if (packing == ImagePacking::LowBits || packing == ImagePacking::HighBits) {
        const unsigned word = row[2U * x] | (static_cast<unsigned>(row[2U * x + 1U]) << 8U);
        return packing == ImagePacking::LowBits ? word & mask : word >> (16 - bits);
    }
    if (packing == ImagePacking::PackedPairs) {
        const unsigned char* pair = row + x / 2U * 3U;
        const unsigned low = (x % 2U ? pair[1] >> 4U : pair[1]) & (mask >> 8U);
        return (static_cast<unsigned>(pair[x % 2U ? 2 : 0]) << (bits - 8)) | low;
    }
    const std::size_t bit = x * static_cast<std::size_t>(bits);
    const int shift = static_cast<int>(bit % 8U);
    unsigned value = 0;
    for (int byte = 0; byte * 8 < shift + bits; ++byte)
        value |= static_cast<unsigned>(row[bit / 8U + static_cast<std::size_t>(byte)]) << (8 * byte);
    return (value >> shift) & mask;
}

// Writes one sample of 10, 12 or 14 bits and keeps the bits of its neighbors.
static void _dynamicFilterWritePartialSample(unsigned char* row, std::size_t x, int bits, ImagePacking packing, unsigned value) {
    if (packing == ImagePacking::LowBits || packing == ImagePacking::HighBits) {
        const unsigned word = packing == ImagePacking::LowBits ? value : value << (16 - bits);
        row[2U * x] = static_cast<unsigned char>(word);
        row[2U * x + 1U] = static_cast<unsigned char>(word >> 8U);
        return;
    }
    if (packing == ImagePacking::PackedPairs) {
        unsigned char* pair = row + x / 2U * 3U;
        const unsigned mask = ((1U << bits) - 1U) >> 8U;
        const unsigned shift = x % 2U ? 4U : 0U;
        pair[x % 2U ? 2 : 0] = static_cast<unsigned char>(value >> (bits - 8));
        pair[1] = static_cast<unsigned char>((pair[1] & ~(mask << shift)) | ((value & mask) << shift));
        return;
    }
    const std::size_t bit = x * static_cast<std::size_t>(bits);
    const int shift = static_cast<int>(bit % 8U);
    const unsigned mask = ((1U << bits) - 1U) << shift;
    for (int byte = 0; byte * 8 < shift + bits; ++byte) {
        unsigned char& target = row[bit / 8U + static_cast<std::size_t>(byte)];
        target = static_cast<unsigned char>((target & ~(mask >> (8 * byte))) | ((value << shift) >> (8 * byte)));
    }
}

static std::size_t _dynamicFilterRowBytes(int width, int bitsPerPixel) {
    return (static_cast<std::size_t>(width) * static_cast<std::size_t>(bitsPerPixel) + 7U) / 8U;
}

static std::size_t _dynamicFilterMinRowBytes(int width, int channels, ImagePixelFormat format, ImagePacking packing, int reportedBits) {
    if (width <= 0) return 0;
    const int bits = _dynamicFilterStoredBitsPerPixel(format, packing, reportedBits);
    if (bits > 0) return _dynamicFilterRowBytes(width, bits);
    const auto perPixel = channels > 0 ? static_cast<std::size_t>(channels) : std::size_t{1};
    return static_cast<std::size_t>(width) * perPixel;
}

namespace { class Frame; }
class Image {
public:
    Image() = default;
    Image(const unsigned char* data, int width, int height, int channels, int step,
          ImagePixelFormat pixelFormat = ImagePixelFormat::Unknown,
          int bitsPerPixel = 0, int sourceFormat = 0)
        : _dynamicFilterOrigin(data ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _data(data), _width(width), _height(height),
          _channels(_dynamicFilterChannels(pixelFormat, channels)), _step(step),
          _pixelFormat(pixelFormat), _bitsPerPixel(bitsPerPixel), _sourceFormat(sourceFormat) { _dynamicFilterResolveLayout(); }

    Image(const Image& source)
        : _dynamicFilterOrigin(source._dynamicFilterOrigin), _storage(source._storage), _data(source._data),
          _width(source._width), _height(source._height), _channels(source._channels), _step(source._step),
          _pixelFormat(source._pixelFormat), _bitsPerPixel(source._bitsPerPixel), _sourceFormat(source._sourceFormat),
          _packing(source._packing), _storedBits(source._storedBits), _minRowBytes(source._minRowBytes),
          _significantBits(source._significantBits), _dynamicFilterEpoch(source._dynamicFilterEpoch),
          _dynamicFilterWritableExposed(source._dynamicFilterWritableExposed) {
        _dynamicFilterRequireBorrow(source._dynamicFilterEpoch);
        if (source._dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && source._dynamicFilterWritableExposed && source._storage) {
            _storage = _dynamicFilterCopyReadableStorage(source._dynamicFilterOrigin, source._data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel, _packing);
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
        if (bits < _dynamicFilterStoredBitsPerPixel(pixelFormat, ImagePacking::Packed, bits))
            throw std::invalid_argument("Image::create bitsPerPixel is smaller than a pixel of the format");
        const std::size_t minRowBytes = _dynamicFilterRowBytes(width, bits);
        if (stride == 0 && bits % 8 != 0)
            throw std::invalid_argument("Image::create cannot derive a stride for packed formats; pass stride explicitly");
        if (stride != 0 && (stride < 0 || static_cast<std::size_t>(stride) < minRowBytes))
            throw std::invalid_argument("Image::create stride is smaller than the minimum row size");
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
        result._dynamicFilterResolveLayout();
        result._dynamicFilterWritableExposed = false;
        return result;
    }

    static Image _dynamicFilterBorrowedInput(const unsigned char* data, int width, int height, int channels, int step,
                                             ImagePixelFormat pixelFormat, int bitsPerPixel, int sourceFormat,
                                             ImagePacking packing, int significantBits, std::uint64_t epoch) {
        Image result;
        result._dynamicFilterOrigin = data ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::Empty;
        result._data = data;
        result._width = width;
        result._height = height;
        result._channels = _dynamicFilterChannels(pixelFormat, channels);
        result._step = step;
        result._pixelFormat = pixelFormat;
        result._bitsPerPixel = bitsPerPixel;
        result._sourceFormat = sourceFormat;
        result._packing = packing;
        result._dynamicFilterResolveLayout();
        result._significantBits = significantBits;
        result._dynamicFilterEpoch = epoch;
        return result;
    }

    static Image _dynamicFilterMakeOwnedUninitialized(int width, int height, int channels, int step,
                                                      ImagePixelFormat pixelFormat, int bitsPerPixel,
                                                      int sourceFormat, ImagePacking packing) {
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
        result._packing = packing;
        result._dynamicFilterResolveLayout();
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
        return _dynamicFilterBorrowedRowExtent(_width, _channels, _step, _pixelFormat, _bitsPerPixel, _packing) < static_cast<std::size_t>(_step);
    }

    const unsigned char* data() const {
        _dynamicFilterRequireValidBorrow();
        return _data;
    }
    unsigned char* mutableData() {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return nullptr;
        _dynamicFilterRequireStride();
        if (_dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && _storage && _storage.use_count() == 1) {
            _dynamicFilterWritableExposed = true;
            return _storage.get();
        }
        _storage = _dynamicFilterCopyReadableStorage(_dynamicFilterOrigin, _data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel, _packing);
        _data = _storage.get();
        _dynamicFilterOrigin = _dynamicFilterStorageOrigin::Owned;
        _dynamicFilterEpoch = 0;
        _dynamicFilterWritableExposed = true;
        return _storage.get();
    }
    unsigned char at(int y, int x, int c = 0) const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) throw std::out_of_range("Image::at on an invalid image");
        _dynamicFilterRequireByteComponents("at");
        if (y < 0 || x < 0 || c < 0 || y >= _height || x >= _width || c >= _channels)
            throw std::out_of_range("Image::at index out of range");
        _dynamicFilterRequireStride();
        const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(_step) +
            static_cast<std::size_t>(x) * static_cast<std::size_t>(_channels) + static_cast<std::size_t>(c);
        if (offset >= static_cast<std::size_t>(_height) * static_cast<std::size_t>(_step))
            throw std::out_of_range("Image::at index out of range");
        return _data[offset];
    }
    unsigned char& mutableAt(int y, int x, int c = 0) {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) throw std::out_of_range("Image::mutableAt on an invalid image");
        _dynamicFilterRequireByteComponents("mutableAt");
        if (y < 0 || x < 0 || c < 0 || y >= _height || x >= _width || c >= _channels)
            throw std::out_of_range("Image::mutableAt index out of range");
        _dynamicFilterRequireStride();
        _dynamicFilterDetach();
        _dynamicFilterWritableExposed = true;
        return _storage[static_cast<std::size_t>(y) * static_cast<std::size_t>(_step) +
            static_cast<std::size_t>(x) * static_cast<std::size_t>(_channels) + static_cast<std::size_t>(c)];
    }
    ImagePacking packing() const { return _packing; }
    Image& setPacking(ImagePacking value) { _packing = value; _dynamicFilterResolveLayout(); return *this; }
    int significantBits() const { return _significantBits; }
    Image& setSignificantBits(int value) { _significantBits = value; return *this; }
    double sampleAt(int y, int x) const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return std::numeric_limits<double>::quiet_NaN();
        if (y < 0 || x < 0 || y >= _height || x >= _width) return std::numeric_limits<double>::quiet_NaN();
        const int bits = _dynamicFilterRequireSingleSample("sampleAt");
        const unsigned char* row = _data + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
        const auto column = static_cast<std::size_t>(x);
        if (bits == 8) return row[column];
        if (bits == 16) { std::uint16_t v; std::memcpy(&v, row + column * 2U, 2); return v; }
        if (bits < 16) return _dynamicFilterReadPartialSample(row, column, bits, _packing);
        if (_pixelFormat == ImagePixelFormat::Mono32Signed) { std::int32_t v; std::memcpy(&v, row + column * 4U, 4); return v; }
        if (_pixelFormat == ImagePixelFormat::Mono32Float) { float v; std::memcpy(&v, row + column * 4U, 4); return v; }
        std::uint32_t v; std::memcpy(&v, row + column * 4U, 4); return v;
    }
    void setSample(int y, int x, double value) {
        _dynamicFilterRequireValidBorrow();
        if (!isValid() || y < 0 || x < 0 || y >= _height || x >= _width) throw std::out_of_range("Image sample index");
        const int bits = _dynamicFilterRequireSingleSample("setSample");
        if (_pixelFormat == ImagePixelFormat::Mono32Float) {
            if (std::isfinite(value) && std::abs(value) > std::numeric_limits<float>::max()) throw std::out_of_range("float32 sample");
        } else {
            if (!std::isfinite(value) || value != std::trunc(value)) throw std::out_of_range("Integral sample required");
            const bool negative = _pixelFormat == ImagePixelFormat::Mono32Signed;
            const double range = std::ldexp(1.0, negative ? bits - 1 : bits);
            if (value < (negative ? -range : 0.0) || value > range - 1.0) throw std::out_of_range("Sample value out of range");
        }
        _dynamicFilterDetach();
        unsigned char* row = _storage.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(_step);
        const auto column = static_cast<std::size_t>(x);
        if (bits == 8) row[column] = static_cast<unsigned char>(value);
        else if (bits == 16) { const auto v = static_cast<std::uint16_t>(value); std::memcpy(row + column * 2U, &v, 2); }
        else if (bits < 16) _dynamicFilterWritePartialSample(row, column, bits, _packing, static_cast<unsigned>(value));
        else if (_pixelFormat == ImagePixelFormat::Mono32Float) { const auto v = static_cast<float>(value); std::memcpy(row + column * 4U, &v, 4); }
        else if (_pixelFormat == ImagePixelFormat::Mono32Signed) { const auto v = static_cast<std::int32_t>(value); std::memcpy(row + column * 4U, &v, 4); }
        else { const auto v = static_cast<std::uint32_t>(value); std::memcpy(row + column * 4U, &v, 4); }
    }
    Image clone() const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return Image{};
        _dynamicFilterRequireStride();
        auto storage = _dynamicFilterCopyReadableStorage(_dynamicFilterOrigin, _data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel, _packing);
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
        result._packing = _packing;
        result._dynamicFilterResolveLayout();
        result._significantBits = _significantBits;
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
    static std::size_t _dynamicFilterBorrowedRowExtent(int width, int channels, int step, ImagePixelFormat pixelFormat, int bitsPerPixel, ImagePacking packing) {
        if (step <= 0) return 0;
        if (pixelFormat == ImagePixelFormat::Unknown && bitsPerPixel <= 0) return static_cast<std::size_t>(step);
        const auto extent = _dynamicFilterMinRowBytes(width, channels, pixelFormat, packing, bitsPerPixel);
        const auto stride = static_cast<std::size_t>(step);
        return extent < stride ? extent : stride;
    }
    static std::shared_ptr<unsigned char[]> _dynamicFilterCopyReadableStorage(_dynamicFilterStorageOrigin origin, const unsigned char* data, int width, int height, int channels, int step, ImagePixelFormat pixelFormat, int bitsPerPixel, ImagePacking packing) {
        const auto total = _dynamicFilterStorageBytes(width, height, step);
        auto storage = _dynamicFilterAllocUninitialized<unsigned char>(total);
        if (total == 0) return storage;
        if (!data) { std::memset(storage.get(), 0, total); return storage; }
        std::size_t copyBytes = total;
        if (origin == _dynamicFilterStorageOrigin::ExternalBorrow) {
            const auto extent = _dynamicFilterBorrowedRowExtent(width, channels, step, pixelFormat, bitsPerPixel, packing);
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
    int _dynamicFilterRequireSingleSample(const char* call) const {
        const int bits = _dynamicFilterSingleSampleBits(_pixelFormat);
        if (bits == 0 || (_packing == ImagePacking::PackedPairs && bits == 14))
            throw std::runtime_error(std::string(call) + " requires a monochrome or Bayer image");
        _dynamicFilterRequireStride();
        return bits;
    }
    void _dynamicFilterRequireByteComponents(const char* call) const {
        if (_storedBits > 0 && _storedBits != _channels * 8)
            throw std::runtime_error(std::string(call) + "() is byte access; use sampleAt/setSample for wide scalars");
    }
    void _dynamicFilterRequireStride() const {
        if (_step <= 0 || static_cast<std::size_t>(_step) < _minRowBytes) throw std::runtime_error("Invalid image stride");
    }
    // Every access checks the layout, so it is worked out once.
    void _dynamicFilterResolveLayout() {
        _storedBits = _dynamicFilterStoredBitsPerPixel(_pixelFormat, _packing, _bitsPerPixel);
        _minRowBytes = _dynamicFilterMinRowBytes(_width, _channels, _pixelFormat, _packing, _bitsPerPixel);
    }
    void _dynamicFilterDetach() {
        if (_dynamicFilterOrigin == _dynamicFilterStorageOrigin::Owned && _storage && _storage.use_count() == 1) return;
        _storage = _dynamicFilterCopyReadableStorage(_dynamicFilterOrigin, _data, _width, _height, _channels, _step, _pixelFormat, _bitsPerPixel, _packing);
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
        swap(_packing, other._packing);
        swap(_storedBits, other._storedBits);
        swap(_minRowBytes, other._minRowBytes);
        swap(_significantBits, other._significantBits);
        swap(_dynamicFilterEpoch, other._dynamicFilterEpoch);
        swap(_dynamicFilterWritableExposed, other._dynamicFilterWritableExposed);
        swap(_dynamicFilterBinding, other._dynamicFilterBinding);
    }
    friend Frame;
    // A standalone Image copy has no frame slot. Moves transfer the binding with the image.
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
    ImagePacking _packing = ImagePacking::Packed;
    int _storedBits = 0;
    std::size_t _minRowBytes = 0;
    int _significantBits = 0;
    std::uint64_t _dynamicFilterEpoch = 0;
    bool _dynamicFilterWritableExposed = false;
    std::shared_ptr<const void> _dynamicFilterBinding;
};
