#include "script/wrapper_codegen.hpp"

#include <string>

namespace playground::script::codegen {

void emitFrameAndOutputs(std::string& out, bool hasOpenCv, bool hasPcl) {
    // A Frame owns every logical image resource of the current revision. The first
    // resource is stored inline so the one-image get() path allocates no vector storage.
    if (hasOpenCv) {
        out += "Image imageFromMat(const cv::Mat& input);\n";
        out += "Image imageFromMat(const cv::Mat& input, ImagePixelFormat format);\n";
    }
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
    if (hasOpenCv) {
        out += R"GEN(    Frame& addImage(const char* id,const cv::Mat& value,const char* name=nullptr,const char* group=nullptr,const char* registered=nullptr,int registration=0) {
        return addImage(id,imageFromMat(value),name,group,registered,registration);
    }
    Frame& addImage(const char* id,const cv::Mat& value,ImagePixelFormat format,const char* name=nullptr,const char* group=nullptr,const char* registered=nullptr,int registration=0) {
        return addImage(id,imageFromMat(value,format),name,group,registered,registration);
    }
    Frame& setImage(const cv::Mat& value) { return setImage(imageFromMat(value)); }
    Frame& setImage(const cv::Mat& value,ImagePixelFormat format) { return setImage(imageFromMat(value,format)); }
)GEN";
    }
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
    for (int index=0; index<count; ++index) {
        const auto* resource=frame._dynamicFilterResourceAt(index);
        const auto& image=resource->value;
        images[index]={image.data(),image.width(),image.height(),image.channels(),image.step(),image.pixelFormatValue(),
            image.bitsPerPixel(),image.sourceFormat(),image.bitAlignment(),
            resource->id.c_str(),resource->displayName.c_str(),resource->groupId.c_str(),resource->registeredResourceId.c_str(),
            resource->registration};
    }
    DynamicFilterFrameView view;
    if (count>0) { view.presentMask|=1U; view.images=images; view.imageCount=count; }
    if (frame.range().isValid()) { view.presentMask|=2U; view.range=_dynamicFilterRangeViewFor(frame.range(),frame.rangeId(),frame.rangeName(),frame.rangeGroupId()); }
    if (frame.pointCloud().isValid()) { view.presentMask|=4U; view.pointCloud=_dynamicFilterPointCloudViewFor(frame.pointCloud(),frame.pointCloudId(),frame.pointCloudName(),frame.pointCloudGroupId()); }
    _dynamicFilterFrameOutputCallback(&destination,&view,0,_dynamicFilterFrameOutputUserData);
}
static void _dynamicFilterEmitImage(const Image& value,const DynamicFilterOutputDestinationView& destination) {
    value._dynamicFilterRequireValidBorrow();
    if (!_dynamicFilterFrameOutputCallback) return;
    DynamicFilterImageResourceView imageView{value.data(),value.width(),value.height(),value.channels(),value.step(),
        value.pixelFormatValue(),value.bitsPerPixel(),value.sourceFormat(),value.bitAlignment(),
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

    if (hasOpenCv) {
        out += R"GEN(ImagePixelFormat nativeFormatForMatType(int matType) {
    switch (matType) {
    case CV_8UC1: return ImagePixelFormat::Mono8;
    case CV_16UC1: return ImagePixelFormat::Mono16;
    case CV_32FC1: return ImagePixelFormat::Mono32Float;
    case CV_32SC1: return ImagePixelFormat::Mono32Signed;
    case CV_8UC3: return ImagePixelFormat::BGR24;
    case CV_16UC3: return ImagePixelFormat::BGR48;
    case CV_8UC4: return ImagePixelFormat::BGRA32;
    case CV_16UC4: return ImagePixelFormat::BGRA64;
    default: return ImagePixelFormat::Unknown;
    }
}
static void _dynamicFilterCopyMatRowsTight(const cv::Mat& input, unsigned char* destination, std::size_t rowBytes) {
    if (input.isContinuous() && (input.rows == 1 || input.step[0] == rowBytes)) {
        std::memcpy(destination, input.data, static_cast<std::size_t>(input.rows) * rowBytes);
        return;
    }
    for (int y = 0; y < input.rows; ++y)
        std::memcpy(destination + static_cast<std::size_t>(y) * rowBytes, input.ptr(y), rowBytes);
}
static Image _dynamicFilterImageFromNativeMat(const cv::Mat& input, ImagePixelFormat format) {
    if (input.dims != 2 || input.rows <= 0 || input.cols <= 0)
        throw std::runtime_error("imageFromMat: expected non-empty 2D matrix");
    const auto rowBytes = static_cast<std::size_t>(input.cols) * input.elemSize();
    if (rowBytes == 0 || rowBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()) || input.step[0] < rowBytes)
        throw std::runtime_error("imageFromMat: matrix stride is out of range");
    if (static_cast<std::size_t>(input.rows) > (512U * 1024U * 1024U) / rowBytes)
        throw std::runtime_error("imageFromMat: image exceeds storage limit");
    const int bitsPerPixel = static_cast<int>(input.elemSize()) * 8;
    Image result = Image::_dynamicFilterMakeOwnedUninitialized(input.cols, input.rows, input.channels(),
        static_cast<int>(rowBytes), format, bitsPerPixel, 0, 0);
    _dynamicFilterCopyMatRowsTight(input, result._dynamicFilterOwnedWritePtr(), rowBytes);
    return result;
}
Image imageFromMat(const cv::Mat& input) {
    if (input.empty() || !input.data || input.dims != 2 || input.rows <= 0 || input.cols <= 0)
        throw std::runtime_error("imageFromMat: empty matrix");
    const ImagePixelFormat format = nativeFormatForMatType(input.type());
    if (format == ImagePixelFormat::Unknown)
        throw std::runtime_error("imageFromMat: unsupported matrix type; use imageFromMat(mat, ImagePixelFormat::Mono32) for exact uint32 doubles");
    return _dynamicFilterImageFromNativeMat(input, format);
}
Image imageFromMat(const cv::Mat& input, ImagePixelFormat format) {
    if (input.empty() || !input.data || input.dims != 2 || input.rows <= 0 || input.cols <= 0)
        throw std::runtime_error("imageFromMat: empty matrix");
    if (format == ImagePixelFormat::Mono32 && input.type() == CV_64FC1) {
        if (input.cols > std::numeric_limits<int>::max() / 4)
            throw std::runtime_error("imageFromMat: image exceeds storage limit");
        const auto step = static_cast<std::size_t>(input.cols) * 4U;
        if (static_cast<std::size_t>(input.rows) > (512U * 1024U * 1024U) / step)
            throw std::runtime_error("imageFromMat: image exceeds storage limit");
        Image result = Image::_dynamicFilterMakeOwnedUninitialized(input.cols, input.rows, 1,
            static_cast<int>(step), format, 32, 0, 0);
        unsigned char* destination = result._dynamicFilterOwnedWritePtr();
        for (int y = 0; y < input.rows; ++y) {
            for (int x = 0; x < input.cols; ++x) {
                const double value = input.at<double>(y, x);
                if (!std::isfinite(value) || value < 0 || value > 4294967295.0 || value != std::trunc(value))
                    throw std::runtime_error("imageFromMat: sample is not an exact uint32 code");
                const std::uint32_t code = static_cast<std::uint32_t>(value);
                std::memcpy(destination + static_cast<std::size_t>(y) * step + static_cast<std::size_t>(x) * 4U, &code, sizeof(code));
            }
        }
        return result;
    }
    bool compatible = false;
    switch (input.type()) {
    case CV_8UC1:
        compatible = format == ImagePixelFormat::Mono8 || format == ImagePixelFormat::BayerGR8 ||
            format == ImagePixelFormat::BayerRG8 || format == ImagePixelFormat::BayerGB8 ||
            format == ImagePixelFormat::BayerBG8 || format == ImagePixelFormat::Raw;
        break;
    case CV_16UC1:
        compatible = format == ImagePixelFormat::Mono16 || format == ImagePixelFormat::BayerGR16 ||
            format == ImagePixelFormat::BayerRG16 || format == ImagePixelFormat::BayerGB16 ||
            format == ImagePixelFormat::BayerBG16;
        break;
    case CV_32SC1:
        compatible = format == ImagePixelFormat::Mono32Signed;
        break;
    case CV_32FC1:
        compatible = format == ImagePixelFormat::Mono32Float;
        break;
    case CV_8UC3:
        compatible = format == ImagePixelFormat::RGB24 || format == ImagePixelFormat::BGR24;
        break;
    case CV_16UC3:
        compatible = format == ImagePixelFormat::RGB48 || format == ImagePixelFormat::BGR48;
        break;
    case CV_8UC4:
        compatible = format == ImagePixelFormat::RGBA32 || format == ImagePixelFormat::BGRA32 ||
            format == ImagePixelFormat::RGBX32;
        break;
    case CV_16UC4:
        compatible = format == ImagePixelFormat::RGBA64 || format == ImagePixelFormat::BGRA64 ||
            format == ImagePixelFormat::RGBX64;
        break;
    default:
        break;
    }
    if (!compatible)
        throw std::runtime_error("imageFromMat: pixel format does not match the matrix type");
    return _dynamicFilterImageFromNativeMat(input, format);
}
Range rangeFromMat(const cv::Mat& input) {
    if (input.empty() || !input.data || input.dims != 2 || input.rows <= 0 || input.cols <= 0 || input.type() != CV_32FC1)
        throw std::runtime_error("rangeFromMat: expected non-empty CV_32FC1 calibrated in mm");
    const auto width = static_cast<std::size_t>(input.cols);
    const auto height = static_cast<std::size_t>(input.rows);
    if (height > (512U * 1024U * 1024U) / (width * sizeof(float)))
        throw std::runtime_error("rangeFromMat: image exceeds storage limit");
    const auto count = width * height;
    auto values = _dynamicFilterAllocUninitialized<float>(count);
    if (input.isContinuous() && (input.rows == 1 || input.step[0] == width * sizeof(float))) {
        std::memcpy(values.get(), input.data, count * sizeof(float));
    } else {
        for (int y = 0; y < input.rows; ++y)
            std::memcpy(values.get() + static_cast<std::size_t>(y) * width, input.ptr(y), width * sizeof(float));
    }
    return Range::_dynamicFilterFromOwnedZ(std::move(values), input.cols, input.rows, LengthUnit::Mm);
}
static void _dynamicFilterEmitMat(const cv::Mat& result, const DynamicFilterOutputDestinationView& destination) {
    if (result.empty() || !result.data || result.dims != 2 || result.rows <= 0 || result.cols <= 0)
        throw std::runtime_error("show(cv::Mat): empty input");
    const ImagePixelFormat format = nativeFormatForMatType(result.type());
    if (format == ImagePixelFormat::Unknown)
        throw std::runtime_error("show(cv::Mat): unsupported pixel type; use imageFromMat(mat, ImagePixelFormat::Mono32) for exact uint32 doubles");
    const int bitsPerPixel = static_cast<int>(result.elemSize()) * 8;
    const auto minRowBytes = static_cast<std::size_t>(result.cols) * result.elemSize();
    const std::size_t step = result.step[0];
    if (step < minRowBytes || step > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("show(cv::Mat): matrix stride is out of range");
    if (!result.isContinuous() || (result.rows > 1 && step != minRowBytes)) {
        _dynamicFilterEmitImage(_dynamicFilterImageFromNativeMat(result, format), destination);
        return;
    }
    if (static_cast<std::size_t>(result.rows) > (512U * 1024U * 1024U) / minRowBytes)
        throw std::runtime_error("show(cv::Mat): image exceeds storage limit");
    if (!_dynamicFilterFrameOutputCallback) return;
    DynamicFilterImageResourceView imageView{result.data, result.cols, result.rows, result.channels(),
        static_cast<int>(minRowBytes), static_cast<int>(format), bitsPerPixel, 0, 0,
        "image", "Image", "script.output", nullptr, 0};
    DynamicFilterFrameView view;
    view.presentMask = 1U;
    view.images = &imageView;
    view.imageCount = 1;
    _dynamicFilterFrameOutputCallback(&destination, &view, 0, _dynamicFilterFrameOutputUserData);
}
void show(const cv::Mat& result) { _dynamicFilterEmitMat(result, _dynamicFilterAnonymousDestination()); }
void show(const cv::Mat& result, const char* name) { _dynamicFilterEmitMat(result, _dynamicFilterNamedDestination(2U, name)); }
void showWindow(const cv::Mat& result, const char* name) { _dynamicFilterEmitMat(result, _dynamicFilterNamedDestination(3U, name)); }

)GEN";
    }

    if (hasPcl) {
        out += R"GEN(static void _dynamicFilterEmitPclCloud(pcl::PointCloud<pcl::PointXYZRGB>::Ptr cloud, const DynamicFilterOutputDestinationView& destination) {
    if (!cloud || cloud->points.empty()) return;
    if (cloud->points.size() > static_cast<std::size_t>(std::numeric_limits<int>::max() / 3))
        throw std::runtime_error("show(pcl::PointCloud): point count is out of range");
    const auto count = cloud->points.size();
    auto xyz = _dynamicFilterAllocUninitialized<float>(count * 3U);
    auto rgb = _dynamicFilterAllocUninitialized<unsigned char>(count * 3U);
    for (std::size_t i = 0; i < count; ++i) {
        xyz[i * 3U] = cloud->points[i].x;
        xyz[i * 3U + 1U] = cloud->points[i].y;
        xyz[i * 3U + 2U] = cloud->points[i].z;
        rgb[i * 3U] = cloud->points[i].r;
        rgb[i * 3U + 1U] = cloud->points[i].g;
        rgb[i * 3U + 2U] = cloud->points[i].b;
    }
    if (!_dynamicFilterFrameOutputCallback) return;
    DynamicFilterFrameView view;
    view.presentMask = 4U;
    view.pointCloud = {xyz.get(), rgb.get(), static_cast<std::int32_t>(count), 12,
        static_cast<std::int32_t>(count * 3U), 0, "point-cloud", "Point Cloud", "script.output"};
    _dynamicFilterFrameOutputCallback(&destination, &view, 0, _dynamicFilterFrameOutputUserData);
}
void show(pcl::PointCloud<pcl::PointXYZRGB>::Ptr cloud) { _dynamicFilterEmitPclCloud(cloud, _dynamicFilterAnonymousDestination()); }
void show(pcl::PointCloud<pcl::PointXYZRGB>::Ptr cloud, const char* name) { _dynamicFilterEmitPclCloud(cloud, _dynamicFilterNamedDestination(2U, name)); }
void showWindow(pcl::PointCloud<pcl::PointXYZRGB>::Ptr cloud, const char* name) { _dynamicFilterEmitPclCloud(cloud, _dynamicFilterNamedDestination(3U, name)); }
)GEN";
    }

    out += "} // namespace\n\n";
    out += "#define cout _dynamicFilterCout\n";
    out += "#define cerr _dynamicFilterCerr\n";
    out += "#define endl DynamicFilterLogEndl{}\n\n";
}

} // namespace playground::script::codegen
