namespace {
enum class LengthUnit { Mm = 0, Um = 1, Nm = 2, Unspecified = 3 };
using RangeGeometryValue = DynamicFilterAbi::RuntimeRangeGeometryViewV1;
// The pure value model attaches only the native calibration of this selected Range.
static bool _dynamicFilterMatchesRangeGeometryValue(const DynamicFilterRangeView& view, const RangeGeometryValue& geometry) {
    using Mode = DynamicFilterAbi::RuntimeRangeGeometryModeV1;
    using Unit = DynamicFilterAbi::RuntimeRangeGeometryUnitV1;
    if (view.xyCoordinateMode != static_cast<int>(geometry.xyCoordinateMode) || view.lengthUnit != static_cast<int>(geometry.lengthUnit)
        || view.xScale != geometry.xScale || view.yScale != geometry.yScale
        || view.xOffset != geometry.xOffset || view.yOffset != geometry.yOffset) return false;
    if (geometry.lengthUnit != Unit::Millimeter && geometry.lengthUnit != Unit::Micrometer
        && geometry.lengthUnit != Unit::Nanometer && geometry.lengthUnit != Unit::Unspecified) return false;
    for (const double coefficient : {geometry.xScale, geometry.yScale, geometry.xOffset, geometry.yOffset, geometry.xRowStep, geometry.yColumnStep})
        if (!std::isfinite(coefficient)) return false;
    const bool hasX = view.xValues != nullptr, hasY = view.yValues != nullptr;
    if (hasX != hasY) return false;
    if (geometry.xyCoordinateMode == Mode::AffinePhysical) {
        const double determinant = geometry.xScale * geometry.yScale - geometry.xRowStep * geometry.yColumnStep;
        return !hasX && std::isfinite(determinant) && determinant != 0.0;
    }
    if (geometry.xRowStep != 0.0 || geometry.yColumnStep != 0.0) return false;
    switch (geometry.xyCoordinateMode) {
    case Mode::PixelGrid: return !hasX && geometry.xScale == 1.0 && geometry.yScale == 1.0 && geometry.xOffset == 0.0 && geometry.yOffset == 0.0;
    case Mode::UniformPhysical: return !hasX && std::abs(geometry.xScale) >= (std::numeric_limits<double>::min)()
        && std::abs(geometry.yScale) >= (std::numeric_limits<double>::min)();
    case Mode::ExplicitXY: return hasX;
    case Mode::AffinePhysical: break;
    }
    return false;
}
static double lengthUnitToMillimeters(LengthUnit unit) { return unit == LengthUnit::Nm ? 1e-6 : (unit == LengthUnit::Um ? 1e-3 : 1.0); }
struct LengthSample { float value = 0.0F; LengthUnit unit = LengthUnit::Mm; double scale = 1.0; double offset = 0.0; bool valid = true; float native() const { return valid ? value : std::numeric_limits<float>::quiet_NaN(); } float to(LengthUnit target) const { if (!valid) return std::numeric_limits<float>::quiet_NaN(); const double calibrated = static_cast<double>(value) * scale + offset; return static_cast<float>(unit == LengthUnit::Unspecified || target == LengthUnit::Unspecified ? calibrated : calibrated * lengthUnitToMillimeters(unit) / lengthUnitToMillimeters(target)); } };
static std::size_t _dynamicFilterCheckedSampleCount(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    const auto w = static_cast<std::size_t>(width);
    const auto h = static_cast<std::size_t>(height);
    if (w > std::numeric_limits<std::size_t>::max() / h) throw std::runtime_error("Range storage size overflow");
    return w * h;
}
class RangeChannel {
public:
    RangeChannel() = default;
    RangeChannel(const float* data, const unsigned char* mask, int width, int height, LengthUnit unit, double scale, double offset)
        : _dataOrigin(data ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _maskOrigin(mask ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _data(data), _mask(mask), _width(width), _height(height), _unit(unit), _scale(scale), _offset(offset) {}
    RangeChannel(std::shared_ptr<float[]> owned, std::shared_ptr<unsigned char[]> ownedMask, int width, int height, LengthUnit unit, double scale, double offset)
        : _dataOrigin(owned ? _dynamicFilterStorageOrigin::Owned : _dynamicFilterStorageOrigin::Empty),
          _maskOrigin(ownedMask ? _dynamicFilterStorageOrigin::Owned : _dynamicFilterStorageOrigin::Empty),
          _dataOwned(std::move(owned)), _maskOwned(std::move(ownedMask)),
          _data(_dataOwned ? _dataOwned.get() : nullptr), _mask(_maskOwned ? _maskOwned.get() : nullptr),
          _width(width), _height(height), _unit(unit), _scale(scale), _offset(offset) {}
    RangeChannel(const RangeChannel& source)
        : _dataOrigin(source._dataOrigin), _maskOrigin(source._maskOrigin), _dataEpoch(source._dataEpoch), _maskEpoch(source._maskEpoch),
          _dynamicFilterWritableExposed(source._dynamicFilterWritableExposed), _dataOwned(source._dataOwned), _maskOwned(source._maskOwned),
          _data(source._data), _mask(source._mask), _width(source._width), _height(source._height), _unit(source._unit), _scale(source._scale), _offset(source._offset) {
        _dynamicFilterRequireBorrow(source._dataEpoch);
        _dynamicFilterRequireBorrow(source._maskEpoch);
        if (source._dataOrigin == _dynamicFilterStorageOrigin::Owned && source._dynamicFilterWritableExposed && source._dataOwned) {
            const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
            if (count > 0) {
                _dataOwned = _dynamicFilterAllocUninitialized<float>(count);
                std::memcpy(_dataOwned.get(), source._data, count * sizeof(float));
                _data = _dataOwned.get();
                _dataOrigin = _dynamicFilterStorageOrigin::Owned;
                _dataEpoch = 0;
                _dynamicFilterWritableExposed = false;
            }
        }
    }
    RangeChannel(RangeChannel&&) noexcept = default;
    RangeChannel& operator=(RangeChannel&&) noexcept = default;
    RangeChannel& operator=(const RangeChannel& source) {
        if (this != &source) {
            RangeChannel copy(source);
            *this = std::move(copy);
        }
        return *this;
    }
    static RangeChannel _dynamicFilterMakeBorrowedChannel(const float* data, const unsigned char* mask, int width, int height,
                                                          LengthUnit unit, double scale, double offset, std::uint64_t epoch, bool borrowedInput) {
        RangeChannel result;
        result._dataOrigin = !data ? _dynamicFilterStorageOrigin::Empty : (borrowedInput ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::ExternalBorrow);
        result._maskOrigin = !mask ? _dynamicFilterStorageOrigin::Empty : (borrowedInput ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::ExternalBorrow);
        result._dataEpoch = borrowedInput ? epoch : 0;
        result._maskEpoch = borrowedInput ? epoch : 0;
        result._data = data;
        result._mask = mask;
        result._width = width;
        result._height = height;
        result._unit = unit;
        result._scale = scale;
        result._offset = offset;
        return result;
    }
    void _dynamicFilterRequireValidBorrow() const {
        _dynamicFilterRequireBorrow(_dataEpoch);
        _dynamicFilterRequireBorrow(_maskEpoch);
    }
    const unsigned char* _dynamicFilterMaskData() const {
        _dynamicFilterRequireBorrow(_maskEpoch);
        return _mask;
    }
    bool _dynamicFilterHasData() const { return _data != nullptr; }
    bool _dynamicFilterHasMask() const { return _mask != nullptr; }
    RangeChannel _dynamicFilterCloneOwned() const {
        _dynamicFilterRequireValidBorrow();
        const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
        std::shared_ptr<float[]> dataOwned;
        std::shared_ptr<unsigned char[]> maskOwned;
        if (_data && count > 0) {
            dataOwned = _dynamicFilterAllocUninitialized<float>(count);
            std::memcpy(dataOwned.get(), _data, count * sizeof(float));
        }
        if (_mask && count > 0) {
            maskOwned = _dynamicFilterAllocUninitialized<unsigned char>(count);
            std::memcpy(maskOwned.get(), _mask, count);
        }
        return RangeChannel(std::move(dataOwned), std::move(maskOwned), _width, _height, _unit, _scale, _offset);
    }
    RangeChannel _dynamicFilterSnapshotChannel() const {
        _dynamicFilterRequireValidBorrow();
        const bool dataNeeds = _dataOrigin == _dynamicFilterStorageOrigin::ExternalBorrow ||
            (_dataOrigin == _dynamicFilterStorageOrigin::Owned && _dynamicFilterWritableExposed);
        const bool maskNeeds = _maskOrigin == _dynamicFilterStorageOrigin::ExternalBorrow;
        if (!dataNeeds && !maskNeeds) return *this;
        RangeChannel result = *this;
        const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
        if (_dataOrigin == _dynamicFilterStorageOrigin::ExternalBorrow && _data && count > 0) {
            auto owned = _dynamicFilterAllocUninitialized<float>(count);
            std::memcpy(owned.get(), _data, count * sizeof(float));
            result._dataOwned = std::move(owned);
            result._data = result._dataOwned.get();
            result._dataOrigin = _dynamicFilterStorageOrigin::Owned;
            result._dataEpoch = 0;
            result._dynamicFilterWritableExposed = false;
        }
        if (maskNeeds && _mask && count > 0) {
            auto owned = _dynamicFilterAllocUninitialized<unsigned char>(count);
            std::memcpy(owned.get(), _mask, count);
            result._maskOwned = std::move(owned);
            result._mask = result._maskOwned.get();
            result._maskOrigin = _dynamicFilterStorageOrigin::Owned;
            result._maskEpoch = 0;
        }
        return result;
    }
    bool isValid() const {
        return _data != nullptr && _width > 0 && _height > 0 &&
            (_dataOrigin != _dynamicFilterStorageOrigin::BorrowedInput || _dynamicFilterBorrowValid(_dataEpoch)) &&
            (_maskOrigin != _dynamicFilterStorageOrigin::BorrowedInput || !_mask || _dynamicFilterBorrowValid(_maskEpoch));
    }
    const float* data() const {
        _dynamicFilterRequireBorrow(_dataEpoch);
        return _data;
    }
    float* mutableData() {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return nullptr;
        if (!(_dataOrigin == _dynamicFilterStorageOrigin::Owned && _dataOwned && _dataOwned.use_count() == 1)) {
            const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
            auto owned = _dynamicFilterAllocUninitialized<float>(count);
            if (count > 0) std::memcpy(owned.get(), _data, count * sizeof(float));
            _dataOwned = std::move(owned);
            _data = _dataOwned.get();
            _dataOrigin = _dynamicFilterStorageOrigin::Owned;
            _dataEpoch = 0;
        }
        _dynamicFilterWritableExposed = true;
        return _dataOwned.get();
    }
    LengthUnit nativeUnit() const { return _unit; }
    double scale() const { return _scale; }
    double offset() const { return _offset; }
    int width() const { return _width; }
    int height() const { return _height; }
    bool sampleIsValid(int x, int y) const {
        _dynamicFilterRequireBorrow(_dataEpoch);
        _dynamicFilterRequireBorrow(_maskEpoch);
        return isValid() && x >= 0 && y >= 0 && x < _width && y < _height && (!_mask || _mask[y * _width + x] != 0) && std::isfinite(_data[y * _width + x]);
    }
    LengthSample at(int x, int y) const {
        _dynamicFilterRequireValidBorrow();
        return {isValid() && x >= 0 && y >= 0 && x < _width && y >= 0 && y < _height ? _data[y * _width + x] : std::numeric_limits<float>::quiet_NaN(), _unit, _scale, _offset, sampleIsValid(x, y)};
    }
    std::vector<float> to(LengthUnit target) const {
        _dynamicFilterRequireValidBorrow();
        std::vector<float> result;
        if (!isValid()) return result;
        const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
        result.resize(count);
        for (int y = 0; y < _height; ++y) for (int x = 0; x < _width; ++x) result[static_cast<std::size_t>(y * _width + x)] = at(x, y).to(target);
        return result;
    }
private:
    _dynamicFilterStorageOrigin _dataOrigin = _dynamicFilterStorageOrigin::Empty;
    _dynamicFilterStorageOrigin _maskOrigin = _dynamicFilterStorageOrigin::Empty;
    std::uint64_t _dataEpoch = 0;
    std::uint64_t _maskEpoch = 0;
    bool _dynamicFilterWritableExposed = false;
    std::shared_ptr<float[]> _dataOwned;
    std::shared_ptr<unsigned char[]> _maskOwned;
    const float* _data = nullptr;
    const unsigned char* _mask = nullptr;
    int _width = 0;
    int _height = 0;
    LengthUnit _unit = LengthUnit::Mm;
    double _scale = 1.0;
    double _offset = 0.0;
};
using ScalarChannel = RangeChannel;
class PointCloud;
class Range {
public:
    Range() = default;
    Range(const float* z, int width, int height, LengthUnit unit = LengthUnit::Mm)
        : _z(z, nullptr, width, height, unit, 1.0F, 0.0F), _width(width), _height(height), _unit(unit) {}
    Range(const float* z, int width, int height, LengthUnit unit, const unsigned char* mask, const unsigned char* intensityMask, const unsigned char* confidenceMask, const float* intensity, const float* confidence, const float* x, const float* y, const unsigned char* rgb, int xyMode, double xScale, double yScale, double zScale, double xOffset, double yOffset, double zOffset)
        : _z(z, mask, width, height, unit, zScale, zOffset), _intensity(intensity, intensityMask, width, height, LengthUnit::Mm, 1.0F, 0.0F), _confidence(confidence, confidenceMask, width, height, LengthUnit::Mm, 1.0F, 0.0F), _x(x, mask, width, height, unit, x ? 1.0F : xScale, x ? 0.0F : xOffset), _y(y, mask, width, height, unit, y ? 1.0F : yScale, y ? 0.0F : yOffset), _width(width), _height(height), _unit(unit), _xyMode(xyMode), _xScale(xScale), _yScale(yScale), _zScale(zScale), _xOffset(xOffset), _yOffset(yOffset), _zOffset(zOffset), _dynamicFilterRgbOrigin(rgb ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty), _rgb(rgb), _xValuesPresent(x != nullptr), _yValuesPresent(y != nullptr) {}
    Range(const Range& source)
        : _z(source._z), _intensity(source._intensity), _confidence(source._confidence), _x(source._x), _y(source._y),
          _width(source._width), _height(source._height), _unit(source._unit), _xyMode(source._xyMode),
          _xScale(source._xScale), _yScale(source._yScale), _zScale(source._zScale),
          _xOffset(source._xOffset), _yOffset(source._yOffset), _zOffset(source._zOffset),
          _geometry(source._geometry),
          _dynamicFilterRgbOrigin(source._dynamicFilterRgbOrigin), _dynamicFilterRgbEpoch(source._dynamicFilterRgbEpoch),
          _dynamicFilterRgbOwned(source._dynamicFilterRgbOwned), _rgb(source._rgb),
          _xValuesPresent(source._xValuesPresent), _yValuesPresent(source._yValuesPresent) {
        _dynamicFilterRequireBorrow(source._dynamicFilterRgbEpoch);
    }
    Range(Range&&) noexcept = default;
    Range& operator=(Range&&) noexcept = default;
    Range& operator=(const Range& source) {
        if (this != &source) {
            Range copy(source);
            *this = std::move(copy);
        }
        return *this;
    }
    static Range _dynamicFilterFromOwnedZ(std::shared_ptr<float[]> z, int width, int height, LengthUnit unit) {
        Range result;
        result._z = RangeChannel(std::move(z), nullptr, width, height, unit, 1.0F, 0.0F);
        result._width = width;
        result._height = height;
        result._unit = unit;
        return result;
    }
    static Range _dynamicFilterFromRangeView(const DynamicFilterRangeView* view, std::uint64_t epoch) {
        return _dynamicFilterFromRangeGeometryValue(view, epoch, std::nullopt);
    }
    // Data-only helper. The supplied geometry belongs to this selected Range and uses its unit.
    // No existing invocation supplies the optional geometry yet.
    static Range _dynamicFilterFromRangeGeometryValue(const DynamicFilterRangeView* view, std::uint64_t epoch,
                                                       const std::optional<RangeGeometryValue>& geometry) {
        if (!view || !view->zValues || view->width <= 0 || view->height <= 0) return Range{};
        if (geometry && !_dynamicFilterMatchesRangeGeometryValue(*view, *geometry)) return Range{};
        const bool borrowed = epoch != 0;
        const auto unit = static_cast<LengthUnit>(view->lengthUnit);
        Range result;
        result._z = RangeChannel::_dynamicFilterMakeBorrowedChannel(view->zValues, view->validMask, view->width, view->height, unit, view->zScale, view->zOffset, epoch, borrowed);
        result._intensity = RangeChannel::_dynamicFilterMakeBorrowedChannel(view->intensity, view->intensityMask, view->width, view->height, LengthUnit::Mm, 1.0F, 0.0F, epoch, borrowed);
        result._confidence = RangeChannel::_dynamicFilterMakeBorrowedChannel(view->confidence, view->confidenceMask, view->width, view->height, LengthUnit::Mm, 1.0F, 0.0F, epoch, borrowed);
        result._x = RangeChannel::_dynamicFilterMakeBorrowedChannel(view->xValues, view->validMask, view->width, view->height, unit, view->xValues ? 1.0F : view->xScale, view->xValues ? 0.0F : view->xOffset, epoch, borrowed);
        result._y = RangeChannel::_dynamicFilterMakeBorrowedChannel(view->yValues, view->validMask, view->width, view->height, unit, view->yValues ? 1.0F : view->yScale, view->yValues ? 0.0F : view->yOffset, epoch, borrowed);
        result._width = view->width;
        result._height = view->height;
        result._unit = unit;
        result._geometry = geometry;
        result._xyMode = view->xyCoordinateMode;
        result._xScale = view->xScale;
        result._yScale = view->yScale;
        result._zScale = view->zScale;
        result._xOffset = view->xOffset;
        result._yOffset = view->yOffset;
        result._zOffset = view->zOffset;
        result._dynamicFilterRgbOrigin = view->rgb ? (borrowed ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::ExternalBorrow) : _dynamicFilterStorageOrigin::Empty;
        result._dynamicFilterRgbEpoch = borrowed ? epoch : 0;
        result._rgb = view->rgb;
        result._xValuesPresent = view->xValues != nullptr;
        result._yValuesPresent = view->yValues != nullptr;
        return result;
    }
    void _dynamicFilterRequireValidBorrow() const {
        _z._dynamicFilterRequireValidBorrow();
        _intensity._dynamicFilterRequireValidBorrow();
        _confidence._dynamicFilterRequireValidBorrow();
        _x._dynamicFilterRequireValidBorrow();
        _y._dynamicFilterRequireValidBorrow();
        _dynamicFilterRequireBorrow(_dynamicFilterRgbEpoch);
    }
    Range _dynamicFilterSnapshotForFrame() const {
        _dynamicFilterRequireValidBorrow();
        Range result;
        result._z = _z._dynamicFilterSnapshotChannel();
        result._intensity = _intensity._dynamicFilterSnapshotChannel();
        result._confidence = _confidence._dynamicFilterSnapshotChannel();
        result._x = _x._dynamicFilterSnapshotChannel();
        result._y = _y._dynamicFilterSnapshotChannel();
        result._width = _width;
        result._height = _height;
        result._unit = _unit;
        result._xyMode = _xyMode;
        result._xScale = _xScale;
        result._yScale = _yScale;
        result._zScale = _zScale;
        result._xOffset = _xOffset;
        result._yOffset = _yOffset;
        result._zOffset = _zOffset;
        result._geometry = _geometry;
        result._xValuesPresent = _xValuesPresent;
        result._yValuesPresent = _yValuesPresent;
        if (_dynamicFilterRgbOrigin == _dynamicFilterStorageOrigin::ExternalBorrow && _rgb && _width > 0 && _height > 0) {
            const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
            if (count > std::numeric_limits<std::size_t>::max() / 3U) throw std::runtime_error("Range RGB storage size overflow");
            auto owned = _dynamicFilterAllocUninitialized<unsigned char>(count * 3U);
            std::memcpy(owned.get(), _rgb, count * 3U);
            result._dynamicFilterRgbOwned = std::move(owned);
            result._rgb = result._dynamicFilterRgbOwned.get();
            result._dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Owned;
            result._dynamicFilterRgbEpoch = 0;
        } else {
            result._dynamicFilterRgbOrigin = _dynamicFilterRgbOrigin;
            result._dynamicFilterRgbEpoch = _dynamicFilterRgbEpoch;
            result._dynamicFilterRgbOwned = _dynamicFilterRgbOwned;
            result._rgb = _rgb;
        }
        return result;
    }
    Range clone() const {
        _dynamicFilterRequireValidBorrow();
        Range result;
        result._z = _z._dynamicFilterCloneOwned();
        result._intensity = _intensity._dynamicFilterCloneOwned();
        result._confidence = _confidence._dynamicFilterCloneOwned();
        result._x = _x._dynamicFilterCloneOwned();
        result._y = _y._dynamicFilterCloneOwned();
        result._width = _width;
        result._height = _height;
        result._unit = _unit;
        result._xyMode = _xyMode;
        result._xScale = _xScale;
        result._yScale = _yScale;
        result._zScale = _zScale;
        result._xOffset = _xOffset;
        result._yOffset = _yOffset;
        result._zOffset = _zOffset;
        result._geometry = _geometry;
        result._xValuesPresent = _xValuesPresent;
        result._yValuesPresent = _yValuesPresent;
        if (_rgb && _width > 0 && _height > 0) {
            const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
            if (count > std::numeric_limits<std::size_t>::max() / 3U) throw std::runtime_error("Range RGB storage size overflow");
            auto owned = _dynamicFilterAllocUninitialized<unsigned char>(count * 3U);
            std::memcpy(owned.get(), _rgb, count * 3U);
            result._dynamicFilterRgbOwned = std::move(owned);
            result._rgb = result._dynamicFilterRgbOwned.get();
            result._dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Owned;
            result._dynamicFilterRgbEpoch = 0;
        }
        return result;
    }
    PointCloud toPointCloud() const;
    bool _dynamicFilterHasZChannel() const { return _z._dynamicFilterHasData() || _z._dynamicFilterHasMask(); }
    bool isValid() const {
        if (!_z.isValid() || _z.width() != _width || _z.height() != _height) return false;
        const auto channelOk = [&](const RangeChannel& channel) {
            const bool hasData = channel._dynamicFilterHasData();
            if (!hasData && !channel._dynamicFilterHasMask()) return true;
            if (channel.width() != _width || channel.height() != _height) return false;
            return !hasData || channel.isValid();
        };
        return channelOk(_x) && channelOk(_y) && channelOk(_intensity) && channelOk(_confidence);
    }
    int width() const { return _width; }
    int height() const { return _height; }
    RangeChannel& z() { return _z; }
    const RangeChannel& z() const { return _z; }
    RangeChannel& x() { return _x; }
    const RangeChannel& x() const { return _x; }
    RangeChannel& y() { return _y; }
    const RangeChannel& y() const { return _y; }
    ScalarChannel& intensity() { return _intensity; }
    const ScalarChannel& intensity() const { return _intensity; }
    ScalarChannel& confidence() { return _confidence; }
    const ScalarChannel& confidence() const { return _confidence; }
    bool sampleIsValid(int x, int y) const { return _z.sampleIsValid(x, y); }
    std::optional<double> dx() const {
        if (_geometry) {
            const auto pitch = DynamicFilterAbi::nativeRangeGridPitch(*_geometry);
            return pitch && _width >= 2 && std::isfinite((*pitch)[0]) && (*pitch)[0] > 0.0 ? std::optional<double>((*pitch)[0]) : std::nullopt;
        }
        return _xyMode != 0 && !_xValuesPresent && _width >= 2 && std::isfinite(_xScale) && _xScale != 0.0F ? std::optional<double>(std::abs(static_cast<double>(_xScale))) : std::nullopt;
    }
    std::optional<double> dy() const {
        if (_geometry) {
            const auto pitch = DynamicFilterAbi::nativeRangeGridPitch(*_geometry);
            return pitch && _height >= 2 && std::isfinite((*pitch)[1]) && (*pitch)[1] > 0.0 ? std::optional<double>((*pitch)[1]) : std::nullopt;
        }
        return _xyMode != 0 && !_yValuesPresent && _height >= 2 && std::isfinite(_yScale) && _yScale != 0.0F ? std::optional<double>(std::abs(static_cast<double>(_yScale))) : std::nullopt;
    }
    std::optional<RangeGeometryValue> geometry() const { return _geometry; }
    std::optional<std::array<double, 2>> preciseNativeXY(int column, int row) const {
        if (!_geometry || column < 0 || row < 0 || column >= _width || row >= _height) return std::nullopt;
        return DynamicFilterAbi::nativeRangeGridXY(*_geometry, column, row);
    }
    std::optional<std::array<double, 2>> nativeXYDisplacement(int columnDelta, int rowDelta) const {
        return _geometry ? DynamicFilterAbi::nativeRangeGridDisplacement(*_geometry, columnDelta, rowDelta) : std::nullopt;
    }
    const unsigned char* rgbData() const {
        _dynamicFilterRequireBorrow(_dynamicFilterRgbEpoch);
        return _rgb;
    }
    LengthUnit nativeUnit() const { return _unit; }
    LengthUnit lengthUnit() const { return _unit; }
    int xyCoordinateMode() const { return _xyMode; }
    double xScale() const { return _xScale; }
    double yScale() const { return _yScale; }
    double zScale() const { return _zScale; }
    double xOffset() const { return _xOffset; }
    double yOffset() const { return _yOffset; }
    double zOffset() const { return _zOffset; }
    const unsigned char* validMaskData() const { return _z._dynamicFilterMaskData(); }
    const unsigned char* intensityMaskData() const { return _intensity._dynamicFilterMaskData(); }
    const unsigned char* confidenceMaskData() const { return _confidence._dynamicFilterMaskData(); }
private:
    RangeChannel _z, _intensity, _confidence, _x, _y;
    int _width = 0;
    int _height = 0;
    LengthUnit _unit = LengthUnit::Mm;
    int _xyMode = 0;
    double _xScale = 1.0, _yScale = 1.0, _zScale = 1.0, _xOffset = 0.0, _yOffset = 0.0, _zOffset = 0.0;
    std::optional<RangeGeometryValue> _geometry;
    _dynamicFilterStorageOrigin _dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Empty;
    std::uint64_t _dynamicFilterRgbEpoch = 0;
    std::shared_ptr<unsigned char[]> _dynamicFilterRgbOwned;
    const unsigned char* _rgb = nullptr;
    bool _xValuesPresent = false;
    bool _yValuesPresent = false;
};
class PointCloud {
public:
    PointCloud() = default;
    PointCloud(const float* xyz, int count, const unsigned char* rgb = nullptr, int rgbByteCount = 0, int coordinateUnit = 0)
        : _dynamicFilterXyzOrigin(xyz ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _dynamicFilterRgbOrigin(rgb ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _xyz(xyz), _count(count), _step(12), _rgb(rgb), _rgbByteCount(rgbByteCount), _coordinateUnit(coordinateUnit) {}
    PointCloud(const float* xyz, int count, int step, const unsigned char* rgb, int rgbByteCount = 0, int coordinateUnit = 0)
        : _dynamicFilterXyzOrigin(xyz ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _dynamicFilterRgbOrigin(rgb ? _dynamicFilterStorageOrigin::ExternalBorrow : _dynamicFilterStorageOrigin::Empty),
          _xyz(xyz), _count(count), _step(step), _rgb(rgb), _rgbByteCount(rgbByteCount), _coordinateUnit(coordinateUnit) {}
    PointCloud(const PointCloud& source)
        : _dynamicFilterXyzOrigin(source._dynamicFilterXyzOrigin), _dynamicFilterXyzEpoch(source._dynamicFilterXyzEpoch),
          _dynamicFilterXyzWritableExposed(source._dynamicFilterXyzWritableExposed), _xyzOwned(source._xyzOwned),
          _dynamicFilterRgbOrigin(source._dynamicFilterRgbOrigin), _dynamicFilterRgbEpoch(source._dynamicFilterRgbEpoch),
          _dynamicFilterRgbWritableExposed(source._dynamicFilterRgbWritableExposed), _rgbOwned(source._rgbOwned),
          _xyz(source._xyz), _count(source._count), _step(source._step), _rgb(source._rgb),
          _rgbByteCount(source._rgbByteCount), _coordinateUnit(source._coordinateUnit) {
        _dynamicFilterRequireBorrow(source._dynamicFilterXyzEpoch);
        _dynamicFilterRequireBorrow(source._dynamicFilterRgbEpoch);
        if (source._dynamicFilterXyzOrigin == _dynamicFilterStorageOrigin::Owned && source._dynamicFilterXyzWritableExposed && source._xyzOwned) {
            _xyzOwned = _dynamicFilterPackXyz(source._xyz, source._count, source._step);
            _xyz = _xyzOwned.get();
            _step = 12;
            _dynamicFilterXyzOrigin = _dynamicFilterStorageOrigin::Owned;
            _dynamicFilterXyzEpoch = 0;
            _dynamicFilterXyzWritableExposed = false;
        }
        if (source._dynamicFilterRgbOrigin == _dynamicFilterStorageOrigin::Owned && source._dynamicFilterRgbWritableExposed && source._rgbOwned && _rgbByteCount > 0) {
            auto owned = _dynamicFilterAllocUninitialized<unsigned char>(static_cast<std::size_t>(_rgbByteCount > 0 ? _rgbByteCount : 0));
            if (_rgbByteCount > 0) std::memcpy(owned.get(), source._rgb, static_cast<std::size_t>(_rgbByteCount));
            _rgbOwned = std::move(owned);
            _rgb = _rgbOwned.get();
            _dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Owned;
            _dynamicFilterRgbEpoch = 0;
            _dynamicFilterRgbWritableExposed = false;
        }
    }
    PointCloud(PointCloud&&) noexcept = default;
    PointCloud& operator=(PointCloud&&) noexcept = default;
    PointCloud& operator=(const PointCloud& source) {
        if (this != &source) {
            PointCloud copy(source);
            *this = std::move(copy);
        }
        return *this;
    }
    static PointCloud _dynamicFilterFromPointCloudView(const DynamicFilterPointCloudView* view, std::uint64_t epoch) {
        if (!view || !view->xyz || view->pointCount <= 0) return PointCloud{};
        const bool borrowed = epoch != 0;
        PointCloud result;
        result._dynamicFilterXyzOrigin = borrowed ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::ExternalBorrow;
        result._dynamicFilterXyzEpoch = borrowed ? epoch : 0;
        result._xyz = view->xyz;
        result._count = view->pointCount;
        result._step = view->pointStep;
        result._dynamicFilterRgbOrigin = view->rgb ? (borrowed ? _dynamicFilterStorageOrigin::BorrowedInput : _dynamicFilterStorageOrigin::ExternalBorrow) : _dynamicFilterStorageOrigin::Empty;
        result._dynamicFilterRgbEpoch = borrowed ? epoch : 0;
        result._rgb = view->rgb;
        result._rgbByteCount = view->rgbByteCount;
        result._coordinateUnit = view->coordinateUnit;
        return result;
    }
    static PointCloud _dynamicFilterMakeOwnedPacked(std::shared_ptr<float[]> xyz, std::shared_ptr<unsigned char[]> rgb, int count, int rgbByteCount, int coordinateUnit) {
        PointCloud result;
        result._dynamicFilterXyzOrigin = xyz ? _dynamicFilterStorageOrigin::Owned : _dynamicFilterStorageOrigin::Empty;
        result._xyzOwned = std::move(xyz);
        result._xyz = result._xyzOwned ? result._xyzOwned.get() : nullptr;
        result._count = count;
        result._step = 12;
        result._dynamicFilterRgbOrigin = rgb ? _dynamicFilterStorageOrigin::Owned : _dynamicFilterStorageOrigin::Empty;
        result._rgbOwned = std::move(rgb);
        result._rgb = result._rgbOwned ? result._rgbOwned.get() : nullptr;
        result._rgbByteCount = rgbByteCount;
        result._coordinateUnit = coordinateUnit;
        return result;
    }
    void _dynamicFilterRequireValidBorrow() const {
        _dynamicFilterRequireBorrow(_dynamicFilterXyzEpoch);
        _dynamicFilterRequireBorrow(_dynamicFilterRgbEpoch);
    }
    PointCloud _dynamicFilterSnapshotForFrame() const {
        _dynamicFilterRequireValidBorrow();
        PointCloud result = *this;
        if (_dynamicFilterXyzOrigin == _dynamicFilterStorageOrigin::ExternalBorrow && _xyz && _count > 0) {
            result._xyzOwned = _dynamicFilterPackXyz(_xyz, _count, _step);
            result._xyz = result._xyzOwned.get();
            result._step = 12;
            result._dynamicFilterXyzOrigin = _dynamicFilterStorageOrigin::Owned;
            result._dynamicFilterXyzEpoch = 0;
            result._dynamicFilterXyzWritableExposed = false;
        }
        if (_dynamicFilterRgbOrigin == _dynamicFilterStorageOrigin::ExternalBorrow && _rgb && _rgbByteCount > 0) {
            auto owned = _dynamicFilterAllocUninitialized<unsigned char>(static_cast<std::size_t>(_rgbByteCount));
            std::memcpy(owned.get(), _rgb, static_cast<std::size_t>(_rgbByteCount));
            result._rgbOwned = std::move(owned);
            result._rgb = result._rgbOwned.get();
            result._dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Owned;
            result._dynamicFilterRgbEpoch = 0;
            result._dynamicFilterRgbWritableExposed = false;
        }
        return result;
    }
    PointCloud clone() const {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return PointCloud{};
        auto xyz = _dynamicFilterPackXyz(_xyz, _count, _step);
        std::shared_ptr<unsigned char[]> rgb;
        if (_rgb && _rgbByteCount > 0) {
            rgb = _dynamicFilterAllocUninitialized<unsigned char>(static_cast<std::size_t>(_rgbByteCount));
            std::memcpy(rgb.get(), _rgb, static_cast<std::size_t>(_rgbByteCount));
        }
        const int clonedRgbByteCount = rgb ? _rgbByteCount : 0;
        return _dynamicFilterMakeOwnedPacked(std::move(xyz), std::move(rgb), _count, clonedRgbByteCount, _coordinateUnit);
    }
    bool isValid() const {
        return _xyz && _count > 0 && _step >= static_cast<int>(sizeof(float) * 3U) &&
            (!_rgb || (_rgbByteCount >= 0 && static_cast<std::size_t>(_rgbByteCount) == static_cast<std::size_t>(_count) * 3U)) &&
            (_dynamicFilterXyzOrigin != _dynamicFilterStorageOrigin::BorrowedInput || _dynamicFilterBorrowValid(_dynamicFilterXyzEpoch)) &&
            (_dynamicFilterRgbOrigin != _dynamicFilterStorageOrigin::BorrowedInput || !_rgb || _dynamicFilterBorrowValid(_dynamicFilterRgbEpoch));
    }
    const float* data() const {
        _dynamicFilterRequireBorrow(_dynamicFilterXyzEpoch);
        return _xyz;
    }
    float* mutableData() {
        _dynamicFilterRequireValidBorrow();
        if (!isValid()) return nullptr;
        if (_dynamicFilterXyzOrigin == _dynamicFilterStorageOrigin::Owned && _xyzOwned && _xyzOwned.use_count() == 1 && _step == 12) {
            _dynamicFilterXyzWritableExposed = true;
            return _xyzOwned.get();
        }
        _xyzOwned = _dynamicFilterPackXyz(_xyz, _count, _step);
        _xyz = _xyzOwned.get();
        _step = 12;
        _dynamicFilterXyzOrigin = _dynamicFilterStorageOrigin::Owned;
        _dynamicFilterXyzEpoch = 0;
        _dynamicFilterXyzWritableExposed = true;
        return _xyzOwned.get();
    }
    const unsigned char* rgb() const {
        _dynamicFilterRequireBorrow(_dynamicFilterRgbEpoch);
        return _rgb;
    }
    unsigned char* mutableRgb() {
        _dynamicFilterRequireValidBorrow();
        if (!isValid() || !_rgb || _rgbByteCount <= 0) return nullptr;
        if (_dynamicFilterRgbOrigin == _dynamicFilterStorageOrigin::Owned && _rgbOwned && _rgbOwned.use_count() == 1) {
            _dynamicFilterRgbWritableExposed = true;
            return _rgbOwned.get();
        }
        auto owned = _dynamicFilterAllocUninitialized<unsigned char>(static_cast<std::size_t>(_rgbByteCount));
        std::memcpy(owned.get(), _rgb, static_cast<std::size_t>(_rgbByteCount));
        _rgbOwned = std::move(owned);
        _rgb = _rgbOwned.get();
        _dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Owned;
        _dynamicFilterRgbEpoch = 0;
        _dynamicFilterRgbWritableExposed = true;
        return _rgbOwned.get();
    }
    int count() const { return _count; }
    int step() const { return _step; }
    int rgbByteCount() const { return _rgbByteCount; }
    int coordinateUnit() const { return _coordinateUnit; }
private:
    friend class Range;
    static std::shared_ptr<float[]> _dynamicFilterPackXyz(const float* xyz, int count, int step) {
        if (!xyz || count <= 0 || step < static_cast<int>(sizeof(float) * 3U))
            throw std::runtime_error("PointCloud storage is invalid");
        const auto total = static_cast<std::size_t>(count) * 3U;
        auto packed = _dynamicFilterAllocUninitialized<float>(total);
        if (step == static_cast<int>(sizeof(float) * 3U)) {
            std::memcpy(packed.get(), xyz, total * sizeof(float));
            return packed;
        }
        for (int i = 0; i < count; ++i) {
            const float* point = reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(xyz) + static_cast<std::size_t>(i) * static_cast<std::size_t>(step));
            std::memcpy(packed.get() + static_cast<std::size_t>(i) * 3U, point, sizeof(float) * 3U);
        }
        return packed;
    }
    _dynamicFilterStorageOrigin _dynamicFilterXyzOrigin = _dynamicFilterStorageOrigin::Empty;
    std::uint64_t _dynamicFilterXyzEpoch = 0;
    bool _dynamicFilterXyzWritableExposed = false;
    std::shared_ptr<float[]> _xyzOwned;
    _dynamicFilterStorageOrigin _dynamicFilterRgbOrigin = _dynamicFilterStorageOrigin::Empty;
    std::uint64_t _dynamicFilterRgbEpoch = 0;
    bool _dynamicFilterRgbWritableExposed = false;
    std::shared_ptr<unsigned char[]> _rgbOwned;
    const float* _xyz = nullptr;
    int _count = 0;
    int _step = 12;
    const unsigned char* _rgb = nullptr;
    int _rgbByteCount = 0;
    int _coordinateUnit = 0;
};

inline PointCloud Range::toPointCloud() const {
    _dynamicFilterRequireValidBorrow();
    if (!isValid() || _xyMode == 0 || !std::isfinite(_zScale) || !std::isfinite(_zOffset)) return PointCloud{};
    if (_xValuesPresent != _yValuesPresent) return PointCloud{};
    const bool explicitXY = _xValuesPresent;
    if (!explicitXY && (!std::isfinite(_xScale) || !std::isfinite(_yScale) || !std::isfinite(_xOffset) || !std::isfinite(_yOffset))) return PointCloud{};
    const auto count = _dynamicFilterCheckedSampleCount(_width, _height);
    if (count > std::numeric_limits<std::size_t>::max() / 3U) throw std::runtime_error("Range toPointCloud storage size overflow");
    // Existing derived PointCloud is Float32. Unknown source units stay native.
    const auto outUnit = _geometry && _unit == LengthUnit::Unspecified ? LengthUnit::Unspecified : LengthUnit::Mm;
    const double unitToMm = lengthUnitToMillimeters(_unit);
    const auto pointAt = [&](const int x, const int y, float& physicalX, float& physicalY, float& physicalZ) {
        if (!sampleIsValid(x, y)) return false;
        physicalZ = _z.at(x, y).to(outUnit);
        if (explicitXY) {
            physicalX = _x.at(x, y).to(outUnit);
            physicalY = _y.at(x, y).to(outUnit);
        } else if (_geometry) {
            const auto xy = preciseNativeXY(x, y);
            if (!xy) return false;
            physicalX = static_cast<float>((*xy)[0] * unitToMm);
            physicalY = static_cast<float>((*xy)[1] * unitToMm);
        } else {
            physicalX = static_cast<float>((static_cast<double>(_xOffset) + static_cast<double>(x) * static_cast<double>(_xScale)) * unitToMm);
            physicalY = static_cast<float>((static_cast<double>(_yOffset) + static_cast<double>(y) * static_cast<double>(_yScale)) * unitToMm);
        }
        return std::isfinite(physicalX) && std::isfinite(physicalY) && std::isfinite(physicalZ);
    };
    std::size_t points = 0;
    for (int y = 0; y < _height; ++y) {
        for (int x = 0; x < _width; ++x) {
            float physicalX = 0.0F, physicalY = 0.0F, physicalZ = 0.0F;
            if (pointAt(x, y, physicalX, physicalY, physicalZ)) ++points;
        }
    }
    if (points == 0) return PointCloud{};
    if (points > static_cast<std::size_t>(std::numeric_limits<int>::max() / 3)) throw std::runtime_error("Range toPointCloud point count is out of range");
    auto xyz = _dynamicFilterAllocUninitialized<float>(points * 3U);
    std::shared_ptr<unsigned char[]> rgb;
    if (_rgb) rgb = _dynamicFilterAllocUninitialized<unsigned char>(points * 3U);
    std::size_t out = 0;
    for (int y = 0; y < _height; ++y) {
        for (int x = 0; x < _width; ++x) {
            float physicalX = 0.0F, physicalY = 0.0F, physicalZ = 0.0F;
            if (!pointAt(x, y, physicalX, physicalY, physicalZ)) continue;
            const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(_width) + static_cast<std::size_t>(x);
            xyz[out * 3U] = physicalX;
            xyz[out * 3U + 1U] = physicalY;
            xyz[out * 3U + 2U] = physicalZ;
            if (rgb) {
                rgb[out * 3U] = _rgb[index * 3U];
                rgb[out * 3U + 1U] = _rgb[index * 3U + 1U];
                rgb[out * 3U + 2U] = _rgb[index * 3U + 2U];
            }
            ++out;
        }
    }
    const int pointCount = static_cast<int>(out);
    const int rgbByteCount = rgb ? static_cast<int>(out * 3U) : 0;
    return PointCloud::_dynamicFilterMakeOwnedPacked(std::move(xyz), std::move(rgb), pointCount, rgbByteCount, static_cast<int>(outUnit));
}

} // namespace
