#include "script/wrapper_codegen.hpp"

#include <string>

namespace playground::script::codegen {

void emitFrameAndOutputs(std::string& out) {
    // A Frame owns every logical image resource of the current revision. The first
    // resource is stored inline so the one-image get() path allocates no vector storage.
    out += R"GEN(class Frame {
public:
    struct ImageResource { std::string id,displayName,groupId,registeredResourceId; int registration=0; Image value; };
    Frame()=default;
    Frame(const unsigned char* data,int width,int height,int channels,int step,ImagePixelFormat format=ImagePixelFormat::Unknown,int bits=0,int source=0,
          const DynamicFilterRangeView* range=nullptr,const DynamicFilterPointCloudView* points=nullptr,std::uint64_t epoch=0)
        : _range(Range::_dynamicFilterFromRangeView(range,epoch)),
          _pointCloud(PointCloud::_dynamicFilterFromPointCloudView(points,epoch)) {
        if(range) { _rangeId=range->resourceId?range->resourceId:"range"; _rangeName=range->displayName?range->displayName:"Range"; _rangeGroup=range->groupId?range->groupId:"script.output"; }
        if(points) { _pointId=points->resourceId?points->resourceId:"point-cloud"; _pointName=points->displayName?points->displayName:"Point Cloud"; _pointGroup=points->groupId?points->groupId:"script.output"; }
        if(data) {
            Image image = epoch!=0 ? Image::_dynamicFilterBorrowedInput(data,width,height,channels,step,format,bits,source,0,epoch)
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
)GEN";
    out += R"GEN(    const char* rangeId() const { return _rangeId.c_str(); } const char* rangeName() const { return _rangeName.c_str(); } const char* rangeGroupId() const { return _rangeGroup.c_str(); }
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
            result._dynamicFilterAppendResource(ImageResource{
                resource->id,resource->displayName,resource->groupId,
                resource->registeredResourceId,resource->registration,
                resource->value.clone()});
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
    std::string _rangeId="range",_rangeName="Range",_rangeGroup="script.output",_pointId="point-cloud",_pointName="Point Cloud",_pointGroup="script.output";
    bool _hasInlineImage = false;
    ImageResource _inlineImage;
    std::vector<ImageResource> _extraImages;
    Range _range;
    PointCloud _pointCloud;
};
)GEN";

    // Setup helper APIs
    out += "static const unsigned char* _imgData = nullptr;\n";
    out += "static int _width = 0;\n";
    out += "static int _height = 0;\n";
    out += "static int _channels = 0;\n";
    out += "static int _step = 0;\n";
    out += "static ImagePixelFormat _pixelFormat = ImagePixelFormat::Unknown;\n";
    out += "static int _bitsPerPixel = 0;\n";
    out += "static int _sourceFormat = 0;\n";
    out += "static DynamicFilterRangeView _rangeView;\n";
    out += "static DynamicFilterPointCloudView _pointCloudView;\n";
    out += "static const DynamicFilterImageResourceView* _inputImages=nullptr; static std::int32_t _inputImageCount=0;\n";
    out += R"GEN(class DynamicFilterInvocationScope {
public:
    DynamicFilterInvocationScope(const unsigned char* imgData,std::int32_t width,std::int32_t height,std::int32_t channels,std::int32_t step,
                                 std::int32_t pixelFormat,std::int32_t bitsPerPixel,std::int32_t sourceFormat,
                                 const DynamicFilterRangeView* rangeView,const DynamicFilterPointCloudView* pointCloudView,
                                 const DynamicFilterImageResourceView* images,std::int32_t imageCount) {
        std::uint64_t epoch = _dynamicFilterEpochCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        if (epoch == 0) epoch = _dynamicFilterEpochCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        _inputImages = images;
        _inputImageCount = imageCount;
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

)GEN";

    out += R"GEN(Frame get() {
    const std::uint64_t epoch = _dynamicFilterCurrentEpoch();
    Frame result(nullptr,0,0,0,0,ImagePixelFormat::Unknown,0,0,&_rangeView,&_pointCloudView,epoch);
    if (_inputImageCount > 0) {
        for (std::int32_t index=0; index<_inputImageCount; ++index) {
            const auto& value=_inputImages[index];
            Image image=Image::_dynamicFilterBorrowedInput(value.data,value.width,value.height,value.channels,value.stride,
                static_cast<ImagePixelFormat>(value.pixelFormat),value.bitsPerPixel,value.sourceFormat,value.bitAlignment,epoch);
            result._dynamicFilterAppendResource(Frame::ImageResource{
                value.id?value.id:"", value.displayName?value.displayName:"Image",
                value.groupId?value.groupId:"", value.registeredResourceId?value.registeredResourceId:"",
                value.registration, image});
        }
    } else if (_imgData) {
        Image image=Image::_dynamicFilterBorrowedInput(_imgData,_width,_height,_channels,_step,_pixelFormat,_bitsPerPixel,_sourceFormat,0,epoch);
        result._dynamicFilterAppendResource(Frame::ImageResource{"image","Image","script.output","",0,image});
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
void publishFrame(const Frame& frame,const DynamicFilterOutputDestinationView& destination) {
    if (!_dynamicFilterFrameOutputCallback) return;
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
    if (count>0) emitSnapshots.reserve(static_cast<std::size_t>(count));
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
            published->bitsPerPixel(),published->sourceFormat(),published->bitAlignment(),
            resource->id.c_str(),resource->displayName.c_str(),resource->groupId.c_str(),resource->registeredResourceId.c_str(),
            resource->registration};
    }
    DynamicFilterFrameView view;
    if (count>0) { view.presentMask|=1U; view.images=images; view.imageCount=count; }
    if (frame.range().isValid()) { view.presentMask|=2U; view.range=_dynamicFilterRangeViewFor(frame.range(),frame.rangeId(),frame.rangeName(),frame.rangeGroupId()); }
    else if (frame.range()._dynamicFilterHasZChannel()) { view.presentMask|=2U; }
    if (frame.pointCloud().isValid()) { view.presentMask|=4U; view.pointCloud=_dynamicFilterPointCloudViewFor(frame.pointCloud(),frame.pointCloudId(),frame.pointCloudName(),frame.pointCloudGroupId()); }
    _dynamicFilterFrameOutputCallback(&destination,&view,0,_dynamicFilterFrameOutputUserData);
}
static void _dynamicFilterEmitImage(const Image& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameOutputCallback) return;
    Image snapshot;
    const Image* published=&value;
    if (value._dynamicFilterNeedsEmitSnapshot()) {
        snapshot=value.clone();
        published=&snapshot;
    }
    DynamicFilterImageResourceView imageView{published->data(),published->width(),published->height(),published->channels(),published->step(),
        published->pixelFormatValue(),published->bitsPerPixel(),published->sourceFormat(),published->bitAlignment(),
        "image","Image","script.output",nullptr,0};
    DynamicFilterFrameView view;
    view.presentMask=1U;
    view.images=&imageView;
    view.imageCount=1;
    _dynamicFilterFrameOutputCallback(&destination,&view,0,_dynamicFilterFrameOutputUserData);
}
void show(const Image& value) { _dynamicFilterEmitImage(value,_dynamicFilterAnonymousDestination()); }
void show(const Image& value,const char* name) { _dynamicFilterEmitImage(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const Image& value,const char* name) { _dynamicFilterEmitImage(value,_dynamicFilterNamedDestination(3U,name)); }
static void _dynamicFilterEmitRange(const Range& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameOutputCallback) return;
    DynamicFilterFrameView view;
    if (value.isValid()) { view.presentMask=2U; view.range=_dynamicFilterRangeViewFor(value,"range","Range","script.output"); }
    else if (value._dynamicFilterHasZChannel()) { view.presentMask=2U; }
    _dynamicFilterFrameOutputCallback(&destination,&view,0,_dynamicFilterFrameOutputUserData);
}
void show(const Range& value) { _dynamicFilterEmitRange(value,_dynamicFilterAnonymousDestination()); }
void show(const Range& value,const char* name) { _dynamicFilterEmitRange(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const Range& value,const char* name) { _dynamicFilterEmitRange(value,_dynamicFilterNamedDestination(3U,name)); }
static void _dynamicFilterEmitPointCloud(const PointCloud& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameOutputCallback) return;
    DynamicFilterFrameView view;
    if (value.isValid()) { view.presentMask=4U; view.pointCloud=_dynamicFilterPointCloudViewFor(value,"point-cloud","Point Cloud","script.output"); }
    _dynamicFilterFrameOutputCallback(&destination,&view,0,_dynamicFilterFrameOutputUserData);
}
void show(const PointCloud& value) { _dynamicFilterEmitPointCloud(value,_dynamicFilterAnonymousDestination()); }
void show(const PointCloud& value,const char* name) { _dynamicFilterEmitPointCloud(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const PointCloud& value,const char* name) { _dynamicFilterEmitPointCloud(value,_dynamicFilterNamedDestination(3U,name)); }
void show(const Frame& value) { publishFrame(value,_dynamicFilterAnonymousDestination()); }
void show(const Frame& value,const char* name) { publishFrame(value,_dynamicFilterNamedDestination(2U,name)); }
void showWindow(const Frame& value,const char* name) { publishFrame(value,_dynamicFilterNamedDestination(3U,name)); }

)GEN";

    out += "} // namespace\n\n";
    // The endl manipulator must work with the log streams above and with any
    // std::basic_ostream. DynamicFilterLogEndl itself is defined before the
    // anonymous namespace, so the callable manipulator lives here at global
    // scope and converts to DynamicFilterLogEndl for the log-stream overload.
    out += R"GEN(struct DynamicFilterLogEndlManipulator {
    template <typename CharT, typename Traits>
    std::basic_ostream<CharT, Traits>& operator()(std::basic_ostream<CharT, Traits>& stream) const {
        stream.put(static_cast<CharT>('\n'));
        stream.flush();
        return stream;
    }
    operator ::DynamicFilterLogEndl() const { return ::DynamicFilterLogEndl{}; }
};
template <typename CharT, typename Traits>
std::basic_ostream<CharT, Traits>& operator<<(std::basic_ostream<CharT, Traits>& stream, ::DynamicFilterLogEndl) {
    stream.put(static_cast<CharT>('\n'));
    stream.flush();
    return stream;
}
inline DynamicFilterLogStream& operator<<(DynamicFilterLogStream& stream, DynamicFilterLogEndlManipulator) {
    return stream << ::DynamicFilterLogEndl{};
}
namespace std {
    using DynamicFilterLogEndlManipulator = ::DynamicFilterLogEndlManipulator;
}

)GEN";
    out += "#define cout _dynamicFilterCout\n";
    out += "#define cerr _dynamicFilterCerr\n";
    out += "#define endl DynamicFilterLogEndlManipulator{}\n\n";
}

} // namespace playground::script::codegen
