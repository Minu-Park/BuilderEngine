namespace {

class Frame {
public:
    struct ImageResource {
        std::string id,displayName,groupId,registeredResourceId;
        int registration=0;
        Image value;
        std::optional<RasterCoverage> outputCoverage;
        std::optional<RasterCoverage> inputCoverage;
        std::shared_ptr<const void> _dynamicFilterBinding;
    };
    Frame()=default;
    Frame(const Frame& other)
        : _rangeId(other._rangeId),_rangeName(other._rangeName),_rangeGroup(other._rangeGroup),
          _pointId(other._pointId),_pointName(other._pointName),_pointGroup(other._pointGroup),
          _hasInlineImage(other._hasInlineImage),_inlineImage(other._inlineImage),
          _extraImages(other._extraImages),_range(other._range),_pointCloud(other._pointCloud) {
        _dynamicFilterRebaseCoverage(other);
    }
    Frame& operator=(const Frame& other) {
        if(this!=&other) {
            Frame copy(other);
            *this=std::move(copy);
        }
        return *this;
    }
    Frame(Frame&&) noexcept=default;
    Frame& operator=(Frame&&) noexcept=default;
    Frame(const unsigned char* data,int width,int height,int channels,int step,ImagePixelFormat format=ImagePixelFormat::Unknown,int bits=0,int source=0,
          const DynamicFilterRangeView* range=nullptr,const DynamicFilterPointCloudView* points=nullptr,std::uint64_t epoch=0,
          const std::optional<RangeGeometryValue>& rangeGeometry=std::nullopt)
        : _range(Range::_dynamicFilterFromRangeGeometryValue(range,epoch,rangeGeometry)),
          _pointCloud(PointCloud::_dynamicFilterFromPointCloudView(points,epoch)) {
        if(range) { _rangeId=range->resourceId?range->resourceId:"range"; _rangeName=range->displayName?range->displayName:"Range"; _rangeGroup=range->groupId?range->groupId:"script.output"; }
        if(points) { _pointId=points->resourceId?points->resourceId:"point-cloud"; _pointName=points->displayName?points->displayName:"Point Cloud"; _pointGroup=points->groupId?points->groupId:"script.output"; }
        if(data) {
            Image image = epoch!=0 ? Image::_dynamicFilterBorrowedInput(data,width,height,channels,step,format,bits,source,ImagePacking::Packed,0,epoch)
                                   : Image(data,width,height,channels,step,format,bits,source);
            _dynamicFilterAppendResource(ImageResource{"image","Image","script.output","",0,image});
        }
    }
    const ImageResource* _dynamicFilterResourceAt(int index) const {
        if(index<0) return nullptr;
        if(index==0) return _hasInlineImage ? &_inlineImage : nullptr;
        const int extra=index-1;
        return extra < static_cast<int>(_extraImages.size()) ? &_extraImages[static_cast<std::size_t>(extra)] : nullptr;
    }
    ImageResource* _dynamicFilterResourceAt(int index) {
        if(index<0) return nullptr;
        if(index==0) return _hasInlineImage ? &_inlineImage : nullptr;
        const int extra=index-1;
        return extra < static_cast<int>(_extraImages.size()) ? &_extraImages[static_cast<std::size_t>(extra)] : nullptr;
    }
    Frame& _dynamicFilterAppendResource(ImageResource resource) {
        if(!_hasInlineImage) {
            _inlineImage=std::move(resource);
            _hasInlineImage=true;
        } else {
            _extraImages.push_back(std::move(resource));
        }
        return *this;
    }
    const Image& image() const { return image(0); }
    const Image& image(int index) const {
        const auto* resource=_dynamicFilterResourceAt(index);
        static const Image empty;
        return resource ? resource->value : empty;
    }
    Image& image(int index) {
        auto* resource=_dynamicFilterResourceAt(index);
        if(!resource) throw std::out_of_range("Image resource index");
        return resource->value;
    }
    const Image& image(const char* id) const {
        for(int index=0; index<imageCount(); ++index) {
            const auto* resource=_dynamicFilterResourceAt(index);
            if(id && resource && resource->id==id) return resource->value;
        }
        static const Image empty;
        return empty;
    }
    int imageCount() const { return (_hasInlineImage?1:0)+static_cast<int>(_extraImages.size()); }
    const char* imageId(int index) const { const auto* r=_dynamicFilterResourceAt(index); return r ? r->id.c_str() : ""; }
    const char* imageName(int index) const { const auto* r=_dynamicFilterResourceAt(index); return r ? r->displayName.c_str() : ""; }
    const char* imageGroupId(int index) const { const auto* r=_dynamicFilterResourceAt(index); return r ? r->groupId.c_str() : ""; }
    Frame& addImage(const char* id,const Image& value,const char* name=nullptr,const char* group=nullptr,const char* registered=nullptr,int registration=0) {
        ImageResource resource{id?id:"",name?name:"Image",group?group:"",registered?registered:"",registration,value._dynamicFilterSnapshotForFrame()};
        return _dynamicFilterAppendResource(std::move(resource));
    }
    Frame& setImage(const Image& value) {
        Image snapshot=value._dynamicFilterSnapshotForFrame();
        _hasInlineImage=false;
        _inlineImage=ImageResource{};
        _extraImages.clear();
        return _dynamicFilterAppendResource(ImageResource{"image","Image","script.output","",0,std::move(snapshot)});
    }
    static void _dynamicFilterBindImage(ImageResource& resource) {
        resource._dynamicFilterBinding=std::make_shared<const unsigned char>(0);
        resource.value._dynamicFilterBinding=resource._dynamicFilterBinding;
    }
    static bool _dynamicFilterCoverageBound(const ImageResource& resource) {
        return resource._dynamicFilterBinding && resource.value._dynamicFilterBinding==resource._dynamicFilterBinding;
    }
    const RasterCoverage* rasterCoverage(int index=0) const {
        const auto* resource=_dynamicFilterResourceAt(index);
        if(!resource || !_dynamicFilterCoverageBound(*resource)) return nullptr;
        if(resource->outputCoverage) return &*resource->outputCoverage;
        if(resource->inputCoverage) return &*resource->inputCoverage;
        return nullptr;
    }
    Frame& setRasterCoverage(int index,const RasterCoverage& report) {
        auto* resource=_dynamicFilterResourceAt(index);
        if(!resource) throw std::out_of_range("Raster coverage image resource index");
        RasterCoverage own;
        own.imageResourceId=resource->id;
        own.authorityResourceId=resource->id;
        own.complete=report.complete;
        own.regions=report.regions;
        resource->outputCoverage=std::move(own);
        _dynamicFilterBindImage(*resource);
        return *this;
    }
    const char* rangeId() const { return _rangeId.c_str(); } const char* rangeName() const { return _rangeName.c_str(); } const char* rangeGroupId() const { return _rangeGroup.c_str(); }
    const char* pointCloudId() const { return _pointId.c_str(); } const char* pointCloudName() const { return _pointName.c_str(); } const char* pointCloudGroupId() const { return _pointGroup.c_str(); }
    const Range& range() const { return _range; }
    Range& mutableRange() { return _range; }
    const PointCloud& pointCloud() const { return _pointCloud; }
    PointCloud& mutablePointCloud() { return _pointCloud; }
    Frame& setRange(const Range& value) { _range=value._dynamicFilterSnapshotForFrame(); return *this; }
    Frame& setPointCloud(const PointCloud& value) { _pointCloud=value._dynamicFilterSnapshotForFrame(); return *this; }
    void _dynamicFilterRequireValidBorrow() const {
        for(int index=0; index<imageCount(); ++index) {
            const auto* resource=_dynamicFilterResourceAt(index);
            if(resource) resource->value._dynamicFilterRequireValidBorrow();
        }
        _range._dynamicFilterRequireValidBorrow();
        _pointCloud._dynamicFilterRequireValidBorrow();
    }
    Frame clone() const {
        _dynamicFilterRequireValidBorrow();
        Frame result;
        result._rangeId=_rangeId; result._rangeName=_rangeName; result._rangeGroup=_rangeGroup;
        result._pointId=_pointId; result._pointName=_pointName; result._pointGroup=_pointGroup;
        result._range=_range.clone();
        result._pointCloud=_pointCloud.clone();
        for(int index=0; index<imageCount(); ++index) {
            const auto* resource=_dynamicFilterResourceAt(index);
            ImageResource copy{
                resource->id,resource->displayName,resource->groupId,
                resource->registeredResourceId,resource->registration,
                resource->value.clone()};
            if(resource->outputCoverage && _dynamicFilterCoverageBound(*resource)) {
                copy.outputCoverage=resource->outputCoverage;
                _dynamicFilterBindImage(copy);
            }
            result._dynamicFilterAppendResource(std::move(copy));
        }
        return result;
    }
    bool isValid() const {
        for(int index=0; index<imageCount(); ++index) {
            const auto* resource=_dynamicFilterResourceAt(index);
            if(resource && resource->value.isValid()) return true;
        }
        return _range.isValid() || _pointCloud.isValid();
    }
private:
    void _dynamicFilterRebaseCoverage(const Frame& source) {
        for(int index=0; index<imageCount(); ++index) {
            auto* resource=_dynamicFilterResourceAt(index);
            const auto* original=source._dynamicFilterResourceAt(index);
            if(!resource) continue;
            resource->inputCoverage.reset();
            if(original && original->outputCoverage && _dynamicFilterCoverageBound(*original)) {
                _dynamicFilterBindImage(*resource);
            } else {
                resource->outputCoverage.reset();
                resource->value._dynamicFilterBinding.reset();
                resource->_dynamicFilterBinding.reset();
            }
        }
    }
    std::string _rangeId="range",_rangeName="Range",_rangeGroup="script.output",_pointId="point-cloud",_pointName="Point Cloud",_pointGroup="script.output";
    bool _hasInlineImage = false;
    ImageResource _inlineImage;
    std::vector<ImageResource> _extraImages;
    Range _range;
    PointCloud _pointCloud;
};
static const unsigned char* _imgData = nullptr;
static int _width = 0;
static int _height = 0;
static int _channels = 0;
static int _step = 0;
static ImagePixelFormat _pixelFormat = ImagePixelFormat::Unknown;
static int _bitsPerPixel = 0;
static int _sourceFormat = 0;
static DynamicFilterRangeView _rangeView;
static DynamicFilterPointCloudView _pointCloudView;
static const DynamicFilterImageResourceView* _inputImages=nullptr; static std::int32_t _inputImageCount=0;
// Thread-local invocation state, never set outside the existing RAII invocation boundary.
static thread_local const DynamicFilterOriginalInputView* _inputOriginals = nullptr;
static thread_local std::optional<DynamicFilterRangeGeometryResourceView> _inputRangeGeometry;
static thread_local std::vector<RasterCoverage> _dynamicFilterInputRasterCoverage;

/** Read-only source-engine capture metadata for the current invocation. */
class OriginalAttribute {
public:
    OriginalAttribute() = default;
    [[nodiscard]] bool isValid() const noexcept { return _view && _dynamicFilterBorrowValid(_epoch); }
    [[nodiscard]] std::string_view name() const noexcept { return isValid() ? std::string_view(_view->name, _view->nameBytes) : std::string_view{}; }
    [[nodiscard]] std::string_view unit() const noexcept { return isValid() && _view->unitBytes ? std::string_view(_view->unit, _view->unitBytes) : std::string_view{}; }
    [[nodiscard]] std::optional<OriginalAttributeType> type() const noexcept { return isValid() ? std::optional<OriginalAttributeType>(_view->type) : std::nullopt; }
    [[nodiscard]] std::optional<double> real() const noexcept { return type() == OriginalAttributeType::Real ? std::optional<double>(_view->real) : std::nullopt; }
    [[nodiscard]] std::optional<std::int64_t> integer() const noexcept { return type() == OriginalAttributeType::Integer ? std::optional<std::int64_t>(_view->integer) : std::nullopt; }
    [[nodiscard]] std::optional<bool> boolean() const noexcept { return type() == OriginalAttributeType::Boolean ? std::optional<bool>(_view->integer != 0) : std::nullopt; }
    [[nodiscard]] std::optional<std::string_view> text() const noexcept {
        if (type() != OriginalAttributeType::Text) return std::nullopt;
        return _view->textBytes ? std::string_view(_view->text, _view->textBytes) : std::string_view{};
    }
private:
    friend class OriginalComponent;
    OriginalAttribute(const DynamicFilterOriginalAttributeView* view, std::uint64_t epoch) : _view(view), _epoch(epoch) {}
    const DynamicFilterOriginalAttributeView* _view = nullptr;
    std::uint64_t _epoch = 0U;
};

class OriginalComponent {
public:
    OriginalComponent() = default;
    [[nodiscard]] bool isValid() const noexcept { return _view && _dynamicFilterBorrowValid(_epoch); }
    [[nodiscard]] const char* id() const noexcept { return isValid() ? _view->id : ""; }
    [[nodiscard]] const unsigned char* layoutData() const noexcept { return isValid() ? _view->layoutRecord : nullptr; }
    [[nodiscard]] std::uint64_t layoutBytes() const noexcept { return isValid() ? _view->layoutRecordBytes : 0U; }
    [[nodiscard]] std::uint32_t partCount() const noexcept { return isValid() ? _view->partCount : 0U; }
    [[nodiscard]] const unsigned char* partData(std::uint32_t index) const noexcept {
        return index < partCount() ? _view->parts[index].data : nullptr;
    }
    [[nodiscard]] std::uint64_t partBytes(std::uint32_t index) const noexcept {
        return index < partCount() ? _view->parts[index].byteCount : 0U;
    }
    [[nodiscard]] std::uint32_t attributeCount() const noexcept { return isValid() ? _view->attributeCount : 0U; }
    [[nodiscard]] OriginalAttribute attribute(std::uint32_t index) const noexcept {
        return index < attributeCount() ? OriginalAttribute(&_view->attributes[index], _epoch) : OriginalAttribute{};
    }
    [[nodiscard]] OriginalAttribute attribute(std::string_view name) const noexcept {
        for (std::uint32_t index = 0U; index < attributeCount(); ++index) {
            auto value = attribute(index);
            if (value.name() == name) return value;
        }
        return {};
    }
private:
    friend class OriginalComponents;
    OriginalComponent(const DynamicFilterOriginalComponentView* view, std::uint64_t epoch) : _view(view), _epoch(epoch) {}
    const DynamicFilterOriginalComponentView* _view = nullptr;
    std::uint64_t _epoch = 0U;
};

class OriginalComponents {
public:
    [[nodiscard]] std::uint32_t size() const noexcept {
        return _view && _dynamicFilterBorrowValid(_epoch) ? _view->componentCount : 0U;
    }
    [[nodiscard]] OriginalComponent operator[](std::uint32_t index) const noexcept {
        return index < size() ? OriginalComponent(&_view->components[index], _epoch) : OriginalComponent{};
    }
private:
    friend OriginalComponents getOriginalComponents() noexcept;
    OriginalComponents(const DynamicFilterOriginalInputView* view, std::uint64_t epoch) : _view(view), _epoch(epoch) {}
    const DynamicFilterOriginalInputView* _view;
    std::uint64_t _epoch;
};

/** Borrowed original byte views, valid only in the current invocation. */
inline OriginalComponents getOriginalComponents() noexcept {
    return OriginalComponents(_inputOriginals, _dynamicFilterThreadActiveEpoch);
}
class DynamicFilterInvocationScope {
public:
    DynamicFilterInvocationScope(const unsigned char* imgData,std::int32_t width,std::int32_t height,std::int32_t channels,std::int32_t step,
                                 std::int32_t pixelFormat,std::int32_t bitsPerPixel,std::int32_t sourceFormat,
                                 const DynamicFilterRangeView* rangeView,const DynamicFilterPointCloudView* pointCloudView,
                                 const DynamicFilterImageResourceView* images,std::int32_t imageCount,
                                 const DynamicFilterOriginalInputView* originals = nullptr,
                                 const DynamicFilterRangeGeometryResourceView* rangeGeometry = nullptr,
                                 const DynamicFilterRasterCoverageInputView* rasterCoverage = nullptr) {
        std::uint64_t epoch = _dynamicFilterEpochCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        if (epoch == 0) epoch = _dynamicFilterEpochCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        // Finish the potentially throwing copy before publishing any borrowed input.
        _dynamicFilterInputRasterCoverage = _dynamicFilterCopyRasterCoverageInput(rasterCoverage);
        _inputImages = images;
        _inputImageCount = imageCount;
        _inputOriginals = originals;
        _inputRangeGeometry.reset();
        if (rangeGeometry) _inputRangeGeometry = *rangeGeometry;
        _imgData = imgData;
        _width = width;
        _height = height;
        _channels = channels;
        _step = step;
        _pixelFormat = static_cast<ImagePixelFormat>(pixelFormat);
        _bitsPerPixel = bitsPerPixel;
        _sourceFormat = sourceFormat;
        _rangeView = rangeView ? *rangeView : DynamicFilterRangeView{};
        _pointCloudView = pointCloudView ? *pointCloudView : DynamicFilterPointCloudView{};
        _dynamicFilterThreadActiveEpoch = epoch;
    }
    ~DynamicFilterInvocationScope() {
        _dynamicFilterThreadActiveEpoch = 0;
        _inputImages = nullptr;
        _inputImageCount = 0;
        _inputOriginals = nullptr;
        _inputRangeGeometry.reset();
        _dynamicFilterInputRasterCoverage.clear();
        _imgData = nullptr;
        _width = 0;
        _height = 0;
        _channels = 0;
        _step = 0;
        _pixelFormat = ImagePixelFormat::Unknown;
        _bitsPerPixel = 0;
        _sourceFormat = 0;
        _rangeView = {};
        _pointCloudView = {};
    }
    DynamicFilterInvocationScope(const DynamicFilterInvocationScope&) = delete;
    DynamicFilterInvocationScope& operator=(const DynamicFilterInvocationScope&) = delete;
    DynamicFilterInvocationScope(DynamicFilterInvocationScope&&) = delete;
    DynamicFilterInvocationScope& operator=(DynamicFilterInvocationScope&&) = delete;
};

Frame get() {
    const std::uint64_t epoch = _dynamicFilterCurrentEpoch();
    std::optional<RangeGeometryValue> rangeGeometry;
    if (_inputRangeGeometry) rangeGeometry = _inputRangeGeometry->geometry;
    Frame result(nullptr,0,0,0,0,ImagePixelFormat::Unknown,0,0,&_rangeView,&_pointCloudView,epoch,rangeGeometry);
    if (_inputImageCount > 0) {
        for (std::int32_t index=0; index<_inputImageCount; ++index) {
            const auto& value=_inputImages[index];
            Image image=Image::_dynamicFilterBorrowedInput(value.data,value.width,value.height,value.channels,value.stride,
                static_cast<ImagePixelFormat>(value.pixelFormat),value.bitsPerPixel,value.sourceFormat,static_cast<ImagePacking>(value.packing),value.significantBits,epoch);
            result._dynamicFilterAppendResource(Frame::ImageResource{
                value.id?value.id:"", value.displayName?value.displayName:"Image",
                value.groupId?value.groupId:"", value.registeredResourceId?value.registeredResourceId:"",
                value.registration, image});
        }
    } else if (_imgData) {
        Image image=Image::_dynamicFilterBorrowedInput(_imgData,_width,_height,_channels,_step,_pixelFormat,_bitsPerPixel,_sourceFormat,ImagePacking::Packed,0,epoch);
        result._dynamicFilterAppendResource(Frame::ImageResource{"image","Image","script.output","",0,image});
    }
    if(!_dynamicFilterInputRasterCoverage.empty()) {
        for(int index=0; index<result.imageCount(); ++index) {
            auto* resource=result._dynamicFilterResourceAt(index);
            if(!resource) continue;
            for(const auto& report : _dynamicFilterInputRasterCoverage) {
                if(report.imageResourceId==resource->id) {
                    resource->inputCoverage=report;
                    Frame::_dynamicFilterBindImage(*resource);
                    break;
                }
            }
        }
    }
    return result;
}

static DynamicFilterRangeView _dynamicFilterRangeViewFor(const Range& range,const char* id,const char* name,const char* group) {
    DynamicFilterRangeView view;
    if (range.isValid()) {
        view={range.width(),range.height(),range.z().data(),range.validMaskData(),range.intensityMaskData(),range.confidenceMaskData(),
            range.intensity().data(),range.confidence().data(),range.x().data(),range.y().data(),range.rgbData(),
            static_cast<std::int32_t>(range.lengthUnit()),range.xyCoordinateMode(),range.xScale(),range.yScale(),range.zScale(),
            range.xOffset(),range.yOffset(),range.zOffset(),id,name,group};
    }
    return view;
}
static DynamicFilterPointCloudView _dynamicFilterPointCloudViewFor(const PointCloud& pointCloud,const char* id,const char* name,const char* group) {
    DynamicFilterPointCloudView view;
    if (pointCloud.isValid()) {
        view={pointCloud.data(),pointCloud.rgb(),pointCloud.count(),pointCloud.step(),pointCloud.rgbByteCount(),
            pointCloud.coordinateUnit(),id,name,group};
    }
    return view;
}
static void _dynamicFilterRangeGeometryFor(const Range& range,const DynamicFilterRangeView& view,
    DynamicFilterRangeGeometryResourceView& storage,
    const DynamicFilterRangeGeometryResourceView*& companion) {
    companion=nullptr;
    const auto geometry=range.geometry();
    if (!geometry || !view.resourceId) return;
    storage.resourceId=view.resourceId;
    storage.resourceIdBytes=static_cast<std::uint32_t>(std::strlen(view.resourceId));
    storage.reserved=0U;
    storage.geometry=*geometry;
    companion=&storage;
}
static void _dynamicFilterEmitFrame(const DynamicFilterOutputDestinationView& destination,
    const DynamicFilterFrameView& view,
    const DynamicFilterRangeGeometryResourceView* rangeGeometry,
    const DynamicFilterRasterCoverageInputView* rasterCoverage = nullptr) {
    if (_dynamicFilterFrameMetadataOutputCallback) {
        DynamicFilterFrameMetadataOutputView metadata{};
        metadata.rangeGeometry=rangeGeometry;
        metadata.rasterCoverage=rasterCoverage;
        const DynamicFilterFrameMetadataOutputView* metadataPtr=(rangeGeometry || rasterCoverage) ? &metadata : nullptr;
        _dynamicFilterFrameMetadataOutputCallback(&destination,&view,metadataPtr,0,_dynamicFilterFrameMetadataOutputUserData);
        return;
    }
    if (!_dynamicFilterFrameOutputCallback) return;
    if (rasterCoverage) throw std::runtime_error("Raster coverage requires the frame metadata output callback");
    const bool rangePresent=(view.presentMask & 2U) != 0U;
    const int rangeMode=rangePresent ? view.range.xyCoordinateMode : -1;
    const int rangeUnit=rangePresent ? view.range.lengthUnit : -1;
    const int geometryMode=rangeGeometry ? static_cast<int>(rangeGeometry->geometry.xyCoordinateMode) : -1;
    const int geometryUnit=rangeGeometry ? static_cast<int>(rangeGeometry->geometry.lengthUnit) : -1;
    constexpr int affineMode=static_cast<int>(DynamicFilterAbi::RuntimeRangeGeometryModeV1::AffinePhysical);
    constexpr int unspecifiedUnit=static_cast<int>(DynamicFilterAbi::RuntimeRangeGeometryUnitV1::Unspecified);
    if (rangeMode==affineMode || rangeUnit==unspecifiedUnit || geometryMode==affineMode || geometryUnit==unspecifiedUnit) {
        throw std::runtime_error("Range geometry requires the frame metadata output callback");
    }
    _dynamicFilterFrameOutputCallback(&destination,&view,0,_dynamicFilterFrameOutputUserData);
}
void publishFrame(const Frame& frame,const DynamicFilterOutputDestinationView& destination) {
    if (!_dynamicFilterFrameMetadataOutputCallback && !_dynamicFilterFrameOutputCallback) return;
    frame._dynamicFilterRequireValidBorrow();
    std::array<DynamicFilterImageResourceView,16> stackImages{};
    std::vector<DynamicFilterImageResourceView> heapImages;
    const int count=frame.imageCount();
    DynamicFilterImageResourceView* images=stackImages.data();
    if (count>16) {
        heapImages.resize(static_cast<std::size_t>(count));
        images=heapImages.data();
    }
    std::vector<Image> emitSnapshots;
    for (int index=0; index<count; ++index) {
        const auto* resource=frame._dynamicFilterResourceAt(index);
        const auto& image=resource->value;
        const Image* published=&image;
        if (image._dynamicFilterNeedsEmitSnapshot()) {
            emitSnapshots.push_back(image.clone());
            published=&emitSnapshots.back();
        }
        // The view stores the allocation pointer, not the Image object, so a
        // snapshot stays valid for the callback even if the vector grows.
        images[index]={published->data(),published->width(),published->height(),published->channels(),published->step(),published->pixelFormatValue(),
            published->bitsPerPixel(),published->sourceFormat(),static_cast<std::int32_t>(published->packing()),
            resource->id.c_str(),resource->displayName.c_str(),resource->groupId.c_str(),resource->registeredResourceId.c_str(),
            resource->registration,published->significantBits()};
    }
    DynamicFilterFrameView view;
    if (count>0) { view.presentMask|=1U; view.images=images; view.imageCount=count; }
    if (frame.range().isValid()) { view.presentMask|=2U; view.range=_dynamicFilterRangeViewFor(frame.range(),frame.rangeId(),frame.rangeName(),frame.rangeGroupId()); }
    else if (frame.range()._dynamicFilterHasZChannel()) { view.presentMask|=2U; }
    if (frame.pointCloud().isValid()) { view.presentMask|=4U; view.pointCloud=_dynamicFilterPointCloudViewFor(frame.pointCloud(),frame.pointCloudId(),frame.pointCloudName(),frame.pointCloudGroupId()); }
    DynamicFilterRangeGeometryResourceView rangeGeometryStorage;
    const DynamicFilterRangeGeometryResourceView* rangeGeometry=nullptr;
    if ((view.presentMask & 2U)!=0U && frame.range().isValid())
        _dynamicFilterRangeGeometryFor(frame.range(),view.range,rangeGeometryStorage,rangeGeometry);
    std::vector<DynamicFilterRasterCoverageRegionView> rasterCoverageRegions;
    std::vector<DynamicFilterRasterCoverageResourceView> rasterCoverageReports;
    std::size_t rasterCoverageRegionCount=0U;
    for (int index=0; index<count; ++index) {
        const auto* resource=frame._dynamicFilterResourceAt(index);
        if (resource && resource->outputCoverage && frame._dynamicFilterCoverageBound(*resource)) rasterCoverageRegionCount+=resource->outputCoverage->regions.size();
    }
    rasterCoverageRegions.reserve(rasterCoverageRegionCount);
    for (int index=0; index<count; ++index) {
        const auto* resource=frame._dynamicFilterResourceAt(index);
        if (!resource || !resource->outputCoverage || !frame._dynamicFilterCoverageBound(*resource)) continue;
        const auto& report=*resource->outputCoverage;
        const std::size_t regionStart=rasterCoverageRegions.size();
        for (const auto& region : report.regions) {
            DynamicFilterRasterCoverageRegionView regionView{};
            regionView.column=region.column;
            regionView.row=region.row;
            regionView.width=region.width;
            regionView.height=region.height;
            regionView.state=static_cast<DynamicFilterRasterCoverageState>(region.state);
            regionView.reserved=0U;
            rasterCoverageRegions.push_back(regionView);
        }
        DynamicFilterRasterCoverageResourceView reportView{};
        reportView.imageResourceId=resource->id.c_str();
        reportView.authorityResourceId=resource->id.c_str();
        reportView.imageResourceIdBytes=static_cast<std::uint32_t>(resource->id.size());
        reportView.authorityResourceIdBytes=static_cast<std::uint32_t>(resource->id.size());
        reportView.regions=report.regions.empty() ? nullptr : rasterCoverageRegions.data()+regionStart;
        reportView.regionCount=static_cast<std::uint32_t>(report.regions.size());
        reportView.sourcePartIndex=0U;
        reportView.hasSourcePartIndex=0U;
        reportView.kind=report.complete ? DynamicFilterRasterCoverageKind::Complete : DynamicFilterRasterCoverageKind::ReportedRegions;
        rasterCoverageReports.push_back(reportView);
    }
    DynamicFilterRasterCoverageInputView rasterCoverageTable{};
    const DynamicFilterRasterCoverageInputView* rasterCoverage=nullptr;
    if (!rasterCoverageReports.empty()) {
        rasterCoverageTable.reports=rasterCoverageReports.data();
        rasterCoverageTable.reportCount=static_cast<std::uint32_t>(rasterCoverageReports.size());
        rasterCoverageTable.reserved=0U;
        rasterCoverage=&rasterCoverageTable;
    }
    _dynamicFilterEmitFrame(destination,view,rangeGeometry,rasterCoverage);
}
static void _dynamicFilterEmitImage(const Image& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameMetadataOutputCallback && !_dynamicFilterFrameOutputCallback) return;
    Image snapshot;
    const Image* published=&value;
    if (value._dynamicFilterNeedsEmitSnapshot()) {
        snapshot=value.clone();
        published=&snapshot;
    }
    DynamicFilterImageResourceView imageView{published->data(),published->width(),published->height(),published->channels(),published->step(),
        published->pixelFormatValue(),published->bitsPerPixel(),published->sourceFormat(),static_cast<std::int32_t>(published->packing()),
        "image","Image","script.output",nullptr,0,published->significantBits()};
    DynamicFilterFrameView view;
    view.presentMask=1U;
    view.images=&imageView;
    view.imageCount=1;
    _dynamicFilterEmitFrame(destination,view,nullptr);
}
void show(const Image& value) { _dynamicFilterEmitImage(value,_dynamicFilterAnonymousDestination()); }
void show(const Image& value,const char* name) { _dynamicFilterEmitImage(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const Image& value,const char* name) { _dynamicFilterEmitImage(value,_dynamicFilterNamedDestination(3U,name)); }
static void _dynamicFilterEmitRange(const Range& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameMetadataOutputCallback && !_dynamicFilterFrameOutputCallback) return;
    DynamicFilterFrameView view;
    DynamicFilterRangeGeometryResourceView rangeGeometryStorage;
    const DynamicFilterRangeGeometryResourceView* rangeGeometry=nullptr;
    if (value.isValid()) {
        view.presentMask=2U;
        view.range=_dynamicFilterRangeViewFor(value,"range","Range","script.output");
        _dynamicFilterRangeGeometryFor(value,view.range,rangeGeometryStorage,rangeGeometry);
    }
    else if (value._dynamicFilterHasZChannel()) { view.presentMask=2U; }
    _dynamicFilterEmitFrame(destination,view,rangeGeometry);
}
void show(const Range& value) { _dynamicFilterEmitRange(value,_dynamicFilterAnonymousDestination()); }
void show(const Range& value,const char* name) { _dynamicFilterEmitRange(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const Range& value,const char* name) { _dynamicFilterEmitRange(value,_dynamicFilterNamedDestination(3U,name)); }
static void _dynamicFilterEmitPointCloud(const PointCloud& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameMetadataOutputCallback && !_dynamicFilterFrameOutputCallback) return;
    DynamicFilterFrameView view;
    if (value.isValid()) { view.presentMask=4U; view.pointCloud=_dynamicFilterPointCloudViewFor(value,"point-cloud","Point Cloud","script.output"); }
    _dynamicFilterEmitFrame(destination,view,nullptr);
}
void show(const PointCloud& value) { _dynamicFilterEmitPointCloud(value,_dynamicFilterAnonymousDestination()); }
void show(const PointCloud& value,const char* name) { _dynamicFilterEmitPointCloud(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const PointCloud& value,const char* name) { _dynamicFilterEmitPointCloud(value,_dynamicFilterNamedDestination(3U,name)); }
void show(const Frame& value) { publishFrame(value,_dynamicFilterAnonymousDestination()); }
void show(const Frame& value,const char* name) { publishFrame(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const Frame& value,const char* name) { publishFrame(value,_dynamicFilterNamedDestination(3U,name)); }

} // namespace

#define cout _dynamicFilterCout
#define cerr _dynamicFilterCerr
#define endl DynamicFilterLogEndl{}
