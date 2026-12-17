#include "builder/script/language.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace builder::script {
namespace {

// Completion display rows are `insert\tannotation\tkind`, exactly as the PG
// catalog builds them; the semantic sort below mirrors the CE helper
// (legacy/CodeEditor/src/CodeEditor/QCodeEditor.h).

std::string completionInsertTextFromDisplay(const std::string& completion) {
    const std::size_t kindStart = completion.find('\t');
    if (kindStart != std::string::npos) {
        return completion.substr(0, kindStart);
    }
    return completion;
}

std::vector<std::string_view> splitTabs(const std::string& text) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t found = text.find('\t', start);
        if (found == std::string::npos) {
            parts.push_back(std::string_view(text).substr(start));
            break;
        }
        parts.push_back(std::string_view(text).substr(start, found - start));
        start = found + 1;
    }
    return parts;
}

std::string_view completionKindFromDisplay(const std::string& completion) {
    const std::vector<std::string_view> parts = splitTabs(completion);
    return parts.size() >= 3 ? parts.at(2) : std::string_view{};
}

int completionPriority(std::string_view kind) {
    if (kind == "Function" || kind == "Method" || kind == "Constructor") {
        return 0;
    }
    if (kind == "Constant" || kind == "Enum" || kind == "EnumConstant") {
        return 1;
    }
    if (kind == "Class" || kind == "Struct" || kind == "Type" || kind == "Field" || kind == "Property") {
        return 2;
    }
    if (kind == "Variable") {
        return 3;
    }
    if (kind == "Keyword") {
        return 4;
    }
    return 3;
}

// QString::compare(a, b, Qt::CaseInsensitive) for the ASCII insert texts in
// this catalog.
int compareCaseInsensitive(std::string_view left, std::string_view right) {
    const std::size_t common = left.size() < right.size() ? left.size() : right.size();
    for (std::size_t i = 0; i < common; ++i) {
        unsigned char a = static_cast<unsigned char>(left[i]);
        unsigned char b = static_cast<unsigned char>(right[i]);
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<unsigned char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<unsigned char>(b - 'A' + 'a');
        }
        if (a != b) {
            return a < b ? -1 : 1;
        }
    }
    if (left.size() == right.size()) {
        return 0;
    }
    return left.size() < right.size() ? -1 : 1;
}

void sortCompletionsSemantically(std::vector<std::string>* completions) {
    if (!completions) {
        return;
    }
    std::sort(completions->begin(), completions->end(), [](const std::string& left, const std::string& right) {
        const int leftPriority = completionPriority(completionKindFromDisplay(left));
        const int rightPriority = completionPriority(completionKindFromDisplay(right));
        if (leftPriority != rightPriority) {
            return leftPriority < rightPriority;
        }
        const std::string leftInsert = completionInsertTextFromDisplay(left);
        const std::string rightInsert = completionInsertTextFromDisplay(right);
        const int compared = compareCaseInsensitive(leftInsert, rightInsert);
        if (compared != 0) {
            return compared < 0;
        }
        // Case-insensitive equivalents (image()/Image()) are equivalent to
        // the comparator above, so std::sort may order them differently
        // per standard library. Break the tie bytewise for determinism.
        return leftInsert < rightInsert;
    });
}

void replaceAllToken(std::string& text, const std::string& token, const std::string& value) {
    std::size_t pos = 0;
    while ((pos = text.find(token, pos)) != std::string::npos) {
        text.replace(pos, token.size(), value);
        pos += value.size();
    }
}

} // namespace

std::vector<CatalogEntry> completions(const Capabilities& capabilities) {
    std::vector<std::string> words = {"@init\tIsolated worker initialization\tKeyword",
        "@endinit\tLifecycle boundary\tKeyword",
        "@release\tIsolated worker shutdown\tKeyword",
        "@endrelease\tLifecycle boundary\tKeyword",
        "@interactive\tSlider annotation\tKeyword",
        "@interactive-range()\tSlider range annotation\tKeyword",
        "get()\t→ Frame\tFunction", "show()\t→ void\tFunction", "showWindow()\t→ void\tFunction",
        "checkpoint()\t→ void\tFunction",
        "imageCount()\t→ int\tMethod", "imageId()\t→ const char*\tMethod",
        "imageName()\t→ const char*\tMethod", "imageGroupId()\t→ const char*\tMethod",
        "addImage()\t→ Frame&\tMethod", "sampleAt()\t→ double\tMethod", "setSample()\t→ void\tMethod",
        "image()\t→ Image\tMethod", "width()\t→ int\tMethod",
        "height()\t→ int\tMethod", "channels()\t→ int\tMethod",
        "data()\t→ const unsigned char*\tMethod", "step()\t→ int\tMethod",
        "stride()\t→ int\tMethod", "pixelFormat()\t→ ImagePixelFormat\tMethod",
        "pixelFormatValue()\t→ int\tMethod", "bitsPerPixel()\t→ int\tMethod",
        "sourceFormat()\t→ int\tMethod", "at()\t→ unsigned char\tMethod", "mutableAt()\t→ unsigned char&\tMethod", "mutableData()\t→ unsigned char*\tMethod", "clone()\t→ Image\tMethod", "create()\t→ Image\tMethod",
        "isValid()\t→ bool\tMethod", "Image()\tNative image wrapper\tConstructor",
        "Frame\tComposite frame wrapper\tClass", "Image\tBuilt-in wrapper\tClass",
        "ImagePixelFormat\tNative pixel format\tEnum", "cout\tScript log stream\tVariable",
        "cerr\tScript error stream\tVariable", "endl\tFlush script log\tConstant"};
    if (capabilities.hasOpenCv) { words.push_back("imageFromMat()\t→ Image\tFunction"); words.push_back("rangeFromMat()\t→ Range\tFunction"); words.push_back("cv::Mat\tOpenCV matrix\tClass"); }
    for (const char* format : {"Mono8", "Mono16", "Mono32", "Mono32Signed", "Mono32Float", "RGB24", "BGR24", "RGBA32", "BGRA32"}) words.push_back(std::string("ImagePixelFormat::") + format + "\tNative pixel format\tEnumConstant");
    words.push_back("range()\t→ Range\tMethod"); words.push_back("pointCloud()\t→ PointCloud\tMethod"); words.push_back("mutableRange()\t→ Range&\tMethod"); words.push_back("mutablePointCloud()\t→ PointCloud&\tMethod"); words.push_back("mutableRgb()\t→ unsigned char*\tMethod"); words.push_back("setImage()\t→ Frame&\tMethod"); words.push_back("setRange()\t→ Frame&\tMethod"); words.push_back("setPointCloud()\t→ Frame&\tMethod");
    words.push_back("Range\tOrganized range wrapper\tClass"); words.push_back("PointCloud\tPoint geometry wrapper\tClass"); words.push_back("LengthUnit\tRange length unit\tEnum"); words.push_back("z()\t→ RangeChannel\tMethod"); words.push_back("x()\t→ RangeChannel\tMethod"); words.push_back("y()\t→ RangeChannel\tMethod"); words.push_back("intensity()\t→ ScalarChannel\tMethod"); words.push_back("confidence()\t→ ScalarChannel\tMethod"); words.push_back("sampleIsValid()\t→ bool\tMethod"); words.push_back("dx()\t→ std::optional<double>\tMethod"); words.push_back("dy()\t→ std::optional<double>\tMethod");
    words.push_back("nativeUnit()\t→ LengthUnit\tMethod"); words.push_back("zScale()\t→ double\tMethod"); words.push_back("zOffset()\t→ double\tMethod"); words.push_back("toPointCloud()\t→ PointCloud\tMethod");
    for (const char* unit : {"Mm", "Um", "Nm"}) words.push_back(std::string("LengthUnit::") + unit + "\tRange length unit\tEnumConstant");
    if (capabilities.hasPcl) { words.push_back("toPcl()\t→ pcl::PointCloud::Ptr\tMethod"); words.push_back("pcl::PointCloud<pcl::PointXYZRGB>::Ptr\tPCL point cloud\tType"); }
    // QStringList::removeDuplicates keeps the first occurrence.
    std::vector<std::string> deduped;
    for (const std::string& word : words) {
        if (std::find(deduped.begin(), deduped.end(), word) == deduped.end()) {
            deduped.push_back(word);
        }
    }
    words = std::move(deduped);
    sortCompletionsSemantically(&words);

    std::vector<CatalogEntry> entries;
    entries.reserve(words.size());
    for (const std::string& word : words) {
        const std::vector<std::string_view> parts = splitTabs(word);
        CatalogEntry entry;
        entry.insertText = std::string(parts.at(0));
        entry.annotation = parts.size() >= 2 ? std::string(parts.at(1)) : std::string();
        entry.kind = parts.size() >= 3 ? std::string(parts.at(2)) : std::string();
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::vector<std::string> noParameterCompletions() {
    // The PG catalog returns a QSet (unordered); the contract returns the
    // same entries sorted so the result is deterministic.
    std::vector<std::string> completions = {"imageCount()", "imageId()", "imageName()", "imageGroupId()", "addImage()", "sampleAt()", "setSample()", "imageFromMat()", "rangeFromMat()", "get()", "image()", "range()", "pointCloud()", "setImage()", "setRange()", "setPointCloud()", "width()", "height()", "channels()", "data()", "at()", "isValid()", "z()", "x()", "y()", "intensity()", "confidence()", "sampleIsValid()", "dx()", "dy()", "nativeUnit()", "zScale()", "zOffset()", "toPointCloud()", "toPcl()", "clone()", "mutableData()", "mutableAt()", "mutableRgb()", "mutableRange()", "mutablePointCloud()"};
    std::sort(completions.begin(), completions.end());
    return completions;
}

std::string helpHtml(std::string_view token, std::string_view /*lineText*/, const Capabilities& capabilities) {
    if (token == "toPcl" && !capabilities.hasPcl) {
        return "<b>Unavailable in this Script Editor session</b><p>This API requires PCL.</p>";
    }
    if (token == "@init" || token == "@release")
        return "<b>Worker lifecycle</b><p>Runs in the script's persistent isolated process under the configured native lifecycle deadline; worker startup, transport and OS cleanup do not consume that budget. A timeout or native crash stops the script and preserves the last successful view. Reapplication or Load creates a fresh worker. Stop and join script-created threads in <code>@release</code>; forced termination cannot undo external effects.</p>";
    if (token == "get") {
        return "<b>Frame get()</b><p>Returns borrowed read-only views of the current invocation input, with stable IDs, names, and groups and zero payload copies. Registration to the primary Range is preserved; links to other omitted ranges become explicitly Unregistered. <code>image()</code> selects the first image; use <code>imageCount()</code> and <code>image(index/id)</code> for other pages. Members: <code>image()</code>, <code>range()</code>, <code>pointCloud()</code>, <code>mutableRange()</code>, <code>mutablePointCloud()</code>, <code>clone()</code>, and <code>isValid()</code>. Each component is empty when absent, and <code>get()</code> preserves the exact input composition the host projected (every image plus the one geometry cohort): it never synthesizes a point cloud from a Range, so publish points derived from a Range only through the explicit <code>range.toPointCloud()</code> conversion. Borrowed views are valid only until this invocation returns and only on the processing thread: call <code>clone()</code> to keep owned data in globals or across frames. Do not call from <code>@init</code>, <code>@release</code>, or an inputless Script Viewer worker.</p>";
    }
    if (token == "checkpoint") {
        return "<b>void checkpoint(const char* label = nullptr)</b><p>Logs total and delta time for the current per-frame call. Overload: <code>checkpoint(const std::string&amp;)</code>. Requires an active input frame.</p>";
    }
    if (token == "Frame") {
        return "<b>class Frame</b><p>Multi-image, range, and point-cloud value. Use <code>imageCount()</code> and <code>image(index/id)</code> to access all images. <code>addImage()</code> appends and <code>setImage()</code> replaces the image collection; snapshot copies are taken only for external buffers and writable-exposed storage, while borrowed input frames publish with no payload copy. Edit the assembled range or point cloud through <code>mutableRange()</code>/<code>mutablePointCloud()</code>; <code>clone()</code> materializes independent owned storage for every component.</p>";
    }
    if (token == "Image") {
        return "<b>class Image</b><p>Native 2D wrapper with strict read/write separation: <code>data()</code> and <code>at(y, x, c)</code> are read-only. A raw-pointer constructor borrows caller storage; placing an Image in a Frame snapshots external or writable-exposed storage. Write through <code>mutableData()</code>/<code>mutableAt()</code> (which detach first), <code>setSample()</code>, <code>Image::create(width, height, format)</code> for owned output, or <code>clone()</code> to keep invocation input across frames. Members: <code>width()</code>, <code>height()</code>, <code>channels()</code>, <code>step()</code>/<code>stride()</code>, <code>pixelFormat()</code>, <code>bitsPerPixel()</code>, <code>sourceFormat()</code>, <code>isValid()</code>, <code>sampleAt(y, x)</code>, and <code>at(y, x, c)</code>.</p>";
    }
    if (token == "Range") {
        return "<b>class Range</b><p>Organized Z with optional X/Y, intensity, confidence, validity masks, and RGB. Channel <code>data()</code> is read-only; copy with <code>Range output = get().range(); float* z = output.z().mutableData(); ... show(output);</code> to edit Range alone (only Z detaches while X/Y/RGB/masks stay shared; publishing the Range alone carries no point cloud), or use <code>frame.mutableRange().z().mutableData()</code> when editing a range inside an assembled multi-component <code>Frame</code>. Each detach affects only that plane. <code>clone()</code> materializes every plane, mask, and RGB buffer. <code>toPointCloud()</code> converts this range on demand to an owned packed XYZ <code>PointCloud</code> in millimeters; publish it with <code>show(range.toPointCloud())</code>.</p>";
    }
    if (token == "PointCloud") {
        return "<b>class PointCloud</b><p>XYZ geometry with optional RGB. <code>data()</code>/<code>rgb()</code> are read-only views. <code>mutableData()</code> detaches packed XYZ (packing strided input) and <code>mutableRgb()</code> detaches only RGB; neither affects the other plane. <code>clone()</code> owns both planes across frames.</p>";
    }
    if (token == "LengthUnit") {
        return "<b>enum class LengthUnit { Mm, Um, Nm }</b>";
    }
    if (token == "show" || token == "showWindow") {
        return "<b>show(value) / show(value, name) / showWindow(value, name)</b><p>Publishes one complete <code>Image</code>, <code>Range</code>, <code>PointCloud</code>, or <code>Frame</code> to a typed destination; the OpenCV and PCL adapters follow the same three forms. Unnamed <code>show(value)</code> takes the next anonymous tab ordinal (1-based, assigned per synchronous invocation and counting only unnamed calls; inputless asynchronous unnamed output uses ordinal 1) and never targets the raw Original. <code>show(value, name)</code> takes that named tab and <code>showWindow(value, name)</code> that named window; the two may share a name. A repeated call to the same named destination replaces its frame. Names are trimmed, nonempty, case-sensitive, and at most 128 UTF-16 code units; <code>Original</code> is reserved for tabs case-insensitively. A blank or otherwise invalid explicit name, or any invalid output, rejects the whole invocation and publishes nothing.</p>";
    }
    if (token == "imageCount" || token == "imageId" || token == "imageName" || token == "imageGroupId") {
        return "<b>Frame image resources</b><p><code>imageCount()</code> returns all images in this revision. <code>imageId(index)</code>, <code>imageName(index)</code>, and <code>imageGroupId(index)</code> retain source identity. TIFF page order is zero-based and stable.</p>";
    }
    if (token == "addImage") {
        return "<b>Frame&amp; addImage(const char* id, const Image&amp; value, const char* name=nullptr, const char* group=nullptr)</b><p>Appends an image: borrowed invocation input and unexposed owned storage are shared with no copy, while external buffers and writable-exposed images are snapshotted once. IDs must be non-empty and unique. <code>setImage()</code> replaces the entire image collection. With OpenCV, <code>addImage(id, mat)</code> and <code>addImage(id, mat, format)</code> copy the matrix into an owned Image once. <code>show(get())</code> republishes all input images.</p>";
    }
    if (token == "sampleAt" || token == "setSample") {
        return "<b>double sampleAt(int y,int x) const; void setSample(int y,int x,double value)</b><p>Typed unpacked Mono8/16/32/Signed/Float sample access. Preserves uint32 and float32 values. Non-finite float samples remain invalid measurements. <code>at()</code> is read-only byte access; write bytes through <code>mutableAt()</code>/<code>mutableData()</code>. <code>setSample()</code> detaches before writing.</p>";
    }
    if (token == "imageFromMat" && capabilities.hasOpenCv) {
        return "<b>Image imageFromMat(const cv::Mat&amp; value)</b> and <b>Image imageFromMat(const cv::Mat&amp; value, ImagePixelFormat format)</b><p>Copies a matrix once into owned storage. The one-argument form accepts the native matrix types (Mono8/16, Mono32Signed/Float, BGR/RGB byte and 16-bit color). The two-argument form also accepts compatible native formats (for example CV_8UC1 as a Bayer format or CV_8UC3 as RGB24/BGR24) and converts CV_64FC1 to Mono32 uint codes, where every value must be finite, integral, and in [0, 4294967295]; invalid input fails the whole invocation.</p>";
    }
    if (token == "rangeFromMat" && capabilities.hasOpenCv) {
        return "<b>Range rangeFromMat(const cv::Mat&amp; value)</b><p>Explicitly interprets CV_32FC1 as a pixel-grid range in millimeters. Only use this when the stored values are calibrated in mm; generic <code>show(cv::Mat)</code> keeps float32 as an image.</p>";
    }
    if (token == "image") {
        return "<b>image(), image(index), image(id)</b><p>Selects the first image, a zero-based page, or a stable resource ID. Keep the owning Frame alive while using references. Unknown indices/IDs on a const Frame return an empty Image.</p>";
    }
    if (token == "range") {
        return "<b>const Range&amp; range() const</b><p>Borrowed organized-range component, valid for this invocation only. Empty when the input has no range. To edit Range alone, copy <code>Range output = get().range()</code> and write via <code>output.z().mutableData()</code> then <code>show(output)</code>; use <code>frame.mutableRange()</code> when editing a range inside an assembled multi-component <code>Frame</code>, or <code>clone()</code> it to keep owned planes.</p>";
    }
    if (token == "pointCloud") {
        return "<b>const PointCloud&amp; pointCloud() const</b><p>Borrowed XYZ component, valid for this invocation only. Empty when the projected cohort has no explicit point cloud: a Range alone never creates one, and the host does not synthesize a point cloud into <code>get()</code> (<code>get()</code> projects the image list and one geometry cohort as before). To publish points derived from a Range, call <code>range.toPointCloud()</code> and show its owned result. Edit an explicit cloud through <code>mutablePointCloud()</code>, or <code>clone()</code> it to keep owned storage.</p>";
    }
    if (token == "data") {
        return "<b>data()</b><p>Strictly read-only views: <code>const unsigned char* Image::data() const</code>, <code>const float* RangeChannel::data() const</code>, and <code>const float* PointCloud::data() const</code>. Write through <code>mutableData()</code>, which detaches only the addressed plane.</p>";
    }
    if (token == "mutableData" || token == "mutableAt" || token == "mutableRgb") {
        return "<b>mutableData() / mutableAt(y, x, c) / mutableRgb()</b><p>Explicit writable access. The first write detaches a private owned copy (packing strided point-cloud XYZ for <code>mutableData()</code>); other planes keep sharing their borrowed storage. Returned pointers must not be used to mutate a value after a copy was published from it: copies and frames snapshot writable-exposed storage.</p>";
    }
    if (token == "mutableRange" || token == "mutablePointCloud") {
        return "<b>mutableRange() / mutablePointCloud()</b><p>Mutable access to the component assembled in an existing <code>Frame</code>, for example <code>frame.mutableRange().z().mutableData()</code> when modifying a multi-component <code>Frame</code> (note that if <code>frame</code> also carries an explicit <code>pointCloud()</code>, replace or update it too; to edit Range alone without publishing a point cloud, copy <code>Range output = get().range(); output.z().mutableData()...; show(output);</code>).</p>";
    }
    if (token == "clone") {
        return "<b>clone()</b><p>Materializes independent owned storage (<code>Image::clone()</code>, <code>Range::clone()</code>, <code>PointCloud::clone()</code>, <code>Frame::clone()</code>). Use it to keep invocation input in globals, pass it to worker threads, or read it in later frames and <code>@release</code>; uncloned borrowed views fail closed after the invocation ends.</p>";
    }
    if (token == "toPointCloud") {
        return "<b>PointCloud toPointCloud() const</b><p>Explicit on-demand conversion of this Range to an owned packed XYZ <code>PointCloud</code> in millimeters (<code>LengthUnit::Mm</code>), in row-major sample order. A sample becomes a point only when <code>sampleIsValid(x, y)</code> holds and its physical X, Y, and Z in millimeters are all finite: explicit paired X/Y planes are converted from <code>nativeUnit()</code>; with no X/Y planes, uniform <code>xOffset() + x * xScale()</code> / <code>yOffset() + y * yScale()</code> metadata is converted from <code>nativeUnit()</code>, and Z uses <code>zScale()</code>/<code>zOffset()</code>. Per-sample RGB is carried when <code>rgbData()</code> is present; intensity and confidence are not exposed. Calibration is carried as <code>double</code>, so coordinates are bit-identical to GraphicsEngine's derived point cloud. The result is owned and survives past this invocation. Returns an empty <code>PointCloud</code> (not an error) when the range is invalid, has pixel-grid geometry, or has no valid samples; calling it does not add a point cloud to <code>get()</code>.</p>";
    }
    if (token == "create") {
        return "<b>static Image Image::create(int width, int height, ImagePixelFormat pixelFormat, int bitsPerPixel = 0, int stride = 0)</b><p>Allocates zero-initialized owned output storage. The channel count and default bits per pixel come from the format; an explicit stride must hold at least one full row.</p>";
    }
    if (token == "sampleIsValid") {
        return "<b>bool sampleIsValid(int x, int y) const</b><p>False for out-of-bounds samples, a zero validity-mask bit, or a non-finite value.</p>";
    }
    if (token == "dx" || token == "dy") {
        const bool isX = token == "dx";
        std::string text = "<b>std::optional&lt;double&gt; %1() const</b><p>Uniform %2 pitch <code>|%3()|</code>, in <code>nativeUnit()</code> for uniform physical geometry. Empty when explicit %2 values exist, the range has fewer than two %4, or the scale is not finite and non-zero.</p>";
        replaceAllToken(text, "%1", std::string(token));
        replaceAllToken(text, "%2", isX ? "X" : "Y");
        replaceAllToken(text, "%3", isX ? "xScale" : "yScale");
        replaceAllToken(text, "%4", isX ? "columns" : "rows");
        return text;
    }
    if (token == "nativeUnit") {
        return "<b>LengthUnit nativeUnit() const</b><p>Length unit of scaled Z: <code>z * zScale() + zOffset()</code>. Each <code>RangeChannel</code> reports the same unit.</p>";
    }
    if (token == "zScale") {
        return "<b>double zScale() const</b><p>Scale from stored Z samples to <code>nativeUnit()</code>; apply <code>zOffset()</code> after scaling.</p>";
    }
    if (token == "zOffset") {
        return "<b>double zOffset() const</b><p>Offset added after <code>zScale()</code> to express Z in <code>nativeUnit()</code>.</p>";
    }
    if (token == "isValid") {
        return "<b>bool isValid() const</b><p>Reports whether this component or frame currently holds usable data.</p>";
    }
    if (token == "toPcl" && capabilities.hasPcl) {
        return "<b>pcl::PointCloud&lt;pcl::PointXYZRGB&gt;::Ptr toPcl() const</b><p>Optional point-cloud view. The PCL <code>show</code>/<code>showWindow</code> adapters accept it directly with the same three destination forms; convert results into an owned <code>PointCloud</code> to keep them beyond this invocation.</p>";
    }
    return {};
}

std::string referenceText(const Capabilities& capabilities) {
    std::string prompt = R"REF(Return only Script Editor source: do not write `main()`, `process_frame()`, exported callbacks, or another wrapper function.

[Execution Contract]
- Script code is inserted inside a generated function or lifecycle coroutine. Do not define namespace-scope/free helper functions; use a local lambda or an inline local callable instead. User `#include` directives are hoisted automatically.
- Without lifecycle markers, the whole script runs once for every input frame.
- Lifecycle markers are standalone, lowercase lines. `@init` ... `@endinit` runs once when the script is loaded. `@release` ... `@endrelease` runs once before unload; it may be used alone or after `@endinit`. No code is allowed after `@endrelease`.
- Declarations/includes before `@init` and objects created inside it remain alive across per-frame calls and are visible to `@release`. Code between `@endinit` and `@release` is the per-frame body.
- Native code runs in one persistent isolated worker per applied script. Frame and lifecycle native execution have separate configured deadlines; worker startup, transport, synchronous output handoff and OS cleanup do not consume those budgets. Timeout or crash stops execution, rejects partial output and preserves the last successful view; recovery requires explicit reapplication or Load. Forced termination cannot undo file/device/network effects.
- `@init` must return promptly. If it starts a worker, `@release` must signal it to stop and join it before returning.
- `get()` and `checkpoint()` require an active input frame; never call them from `@init`, `@release`, or an inputless Script Viewer worker. An inputless Script Viewer should create owned output storage in `@init`, publish from its worker with `show(...)`, then stop/join that worker in `@release`. Borrowed input views from `get()` are valid only until the current invocation returns and only on the processing thread; call `clone()` on an `Image`, `Range`, `PointCloud`, or `Frame` to keep owned data in globals, worker threads, later frames, or `@release`.

[Built-in API]
- `Frame get()` returns the current input frame as borrowed invocation views with zero payload copies. Members: `image()`, `image(index/id)`, `imageCount()`, `imageId(index)`, `imageName(index)`, `imageGroupId(index)`, `range()`, `pointCloud()`, `mutableRange()`, `mutablePointCloud()`, `clone()`, and `isValid()`. `get()` preserves the exact input composition the host projected (every image plus the one geometry cohort) and never synthesizes a point cloud from a Range: `show(get())` republishes exactly those components and reuses the input backing, and points derived from a Range are published only through the explicit `range.toPointCloud()` conversion. `addImage(id,value,name,group)` appends (snapshotting only external or writable-exposed storage); `setImage(value)` replaces all images. Each component is empty when absent; check its `isValid()` before use.
- `Image` is the native 2D wrapper with strict read/write separation. A raw-pointer constructor borrows storage; `addImage()`/`setImage()` snapshot external or writable-exposed images and share borrowed input with no copy. Reads: `data()` (const), `at(y,x,c)` (const byte), `sampleAt(y,x)`. Writes: `mutableData()`, `mutableAt(y,x,c)`, and `setSample(y,x,value)` for Mono8/16/32/Signed/Float; each write detaches a private copy first. Create owned output with `Image::create(width, height, format, bitsPerPixel = 0, stride = 0)` (zero-initialized) or keep input with `clone()`. Members: `width()`, `height()`, `channels()`, `step()`/`stride()`, `pixelFormat()`, `pixelFormatValue()`, `bitsPerPixel()`, `sourceFormat()`, `isValid()`, `bitAlignment()`.
- `ImagePixelFormat` is a scoped enum; check values such as `ImagePixelFormat::Mono8`, `ImagePixelFormat::Mono16`, `ImagePixelFormat::Mono32`, `ImagePixelFormat::Mono32Signed`, `ImagePixelFormat::Mono32Float`, `ImagePixelFormat::BGR24`, or `ImagePixelFormat::BGRA32` before raw byte access. Qt `QImage` is host-side compatibility input and is not available in script source.
- `checkpoint(const char* label = nullptr)` and `checkpoint(const std::string&)` log total and delta time for the current per-frame call.
- `cout`/`cerr` buffer normal/error script-console text; append `endl` to flush (`std::cout`, `std::cerr`, and `std::endl` are also accepted).
- Every payload (`Image`, `Range`, `PointCloud`, `Frame`, and the OpenCV/PCL adapters) has the same three output forms, each publishing one complete frame to one typed destination: `show(value)` takes the next anonymous tab ordinal (1-based within the synchronous invocation, counting only unnamed calls and resetting each invocation; inputless asynchronous unnamed output uses the single default anonymous destination, ordinal 1), `show(value, name)` takes that named tab, and `showWindow(value, name)` takes that independent named window. A named tab and a named window may share a name; a repeated call to the same named destination replaces its frame, keeping first-occurrence order. Names are trimmed, nonempty, case-sensitive, valid UTF-8 within the wire bound, and at most 128 UTF-16 code units after trimming; the tab name `Original` is reserved case-insensitively, and a blank or null explicit name is invalid rather than anonymous (there is no unnamed `showWindow`). Any invalid call rejects the whole invocation and publishes nothing. No destination addresses the raw Original: an unnamed `show` is an anonymous output tab, never the Original.
)REF";

    if (capabilities.hasOpenCv) {
        prompt += R"REF(- OpenCV is enabled. Read images without copying through a non-owning matrix view, e.g. `cv::Mat src(img.height(), img.width(), CV_8UC1, const_cast<unsigned char*>(img.data()), img.stride())` (treat the view as read-only input to OpenCV calls that write a separate destination). Convert a matrix to owned storage once with `imageFromMat(mat)` for native types or `imageFromMat(mat, format)` for compatible explicit formats; CV_64FC1 converts to Mono32 only through the two-argument form and every value must be a finite integral uint32 code. `frame.addImage(id, mat)` / `addImage(id, mat, format)` and `show(mat)` publish images directly, with the same destination forms as every payload: `show(mat)` is anonymous, `show(mat, name)` a named tab, and `showWindow(mat, name)` a named window. `show(CV_32FC1)` remains a generic float image. Use `show(rangeFromMat(mat))` only for explicit calibrated mm depth. Packed, binary, and YUV data require explicit decoding.
)REF";
    } else {
        prompt += R"REF(- OpenCV is disabled in this environment. Do not use `cv::Mat` or OpenCV headers; operate on `Image` directly.
)REF";
    }

    prompt += R"REF(- 3D input is optional per frame. The generated API is always complete; use `Frame::range()` and per-channel `sampleIsValid()` only after checking `get().range().isValid()`. To edit Range alone without publishing a point cloud, copy `Range output = get().range()`, write through `output.z().mutableData()`, and publish with `show(output)` (only Z detaches; X/Y/RGB/masks stay shared). When mutating a range inside an assembled multi-component `Frame`, use `frame.mutableRange().z().mutableData()` (and replace or update `pointCloud()` if needed). Use `clone()` to keep planes across frames.
- `Range` members: `isValid()`, `width()`, `height()`, `z()`, `x()`, `y()`, `intensity()`, `confidence()`, `sampleIsValid(x,y)`, `dx()`, `dy()`, `nativeUnit()`, `zScale()`, `zOffset()`, `toPointCloud()`. `RangeChannel` members: `isValid()`, `width()`, `height()`, `sampleIsValid(x,y)`, `at(x,y)` returning `LengthSample` (`.value`, `.valid`, `.to(LengthUnit)`), `to(LengthUnit)` returning `std::vector<float>`, read-only `data()`, writable `mutableData()`, `scale()`, `offset()`, `nativeUnit()`. There is no `step`, `stride`, `size` or `setSampleInvalid`; samples are row-major, `data()[y * width() + x]`, with no row padding. A sample is valid only when its mask bit is set and its Z value is finite, and the mask is read-only: invalidate a sample by writing `std::numeric_limits<float>::quiet_NaN()` into `z().mutableData()`.
- Range filter example (keep only Z above 15 mm and count what remains): `auto frame = get(); Range out = frame.range(); int kept = 0; if (out.isValid()) { float* z = out.z().mutableData(); for (int y = 0; y < out.height(); ++y) { for (int x = 0; x < out.width(); ++x) { const auto sample = out.z().at(x, y); if (sample.valid && sample.to(LengthUnit::Mm) > 15.0F) ++kept; else z[y * out.width() + x] = std::numeric_limits<float>::quiet_NaN(); } } show(out); } cout << "kept " << kept << endl;`
- `PointCloud output = get().pointCloud()` borrows the invocation input. Write packed XYZ through `output.mutableData()` and RGB through `output.mutableRgb()`; each detaches only its own plane, so XYZ editing leaves RGB sharing the input until `mutableRgb()` is called. Use `clone()` to own both planes across frames, then `show(output)`.
- `get()` projects the image list and one geometry cohort as before, and the host no longer synthesizes a point cloud into it: a Range without an explicit PointCloud peer in that cohort exposes an empty `pointCloud()`. To publish points derived from a Range, call `range.toPointCloud()` on demand and publish its owned result with `show(...)` or `frame.setPointCloud(...)`: packed XYZ in millimeters in row-major order, RGB carried when `rgbData()` is present, intensity/confidence not exposed. A sample becomes a point only when `sampleIsValid(x,y)` holds and its physical X/Y/Z in millimeters are all finite (explicit paired X/Y planes, or uniform `xOffset() + x * xScale()` / `yOffset() + y * yScale()` when no X/Y planes exist, both converted from `nativeUnit()`; Z uses `zScale()`/`zOffset()`). Calibration (`xScale()/xOffset()/zScale()/zOffset()`) is `double`, so coordinates are bit-identical to GraphicsEngine's derived point cloud. It returns an empty `PointCloud` (not an error) for an invalid range, pixel-grid geometry, or no valid samples, and calling it does not add a point cloud to `get()`. Loop the channels manually only for a custom point selection.
- `get()` returns `Frame` by value: keep it in a named variable (`auto frame = get();`) before binding references such as `const auto& range = frame.range();`.
)REF";
    if (capabilities.hasOpenCv) {
        prompt += R"REF(- OpenCV does not change the frame contract; `imageFromMat` copies a matrix into owned storage once, `show(mat)` / `show(mat, name)` / `showWindow(mat, name)` publish the matrix pixels through one host copy to the anonymous, named-tab, or named-window destination, and `frame.addImage(id, mat)` appends an owned image.
)REF";
    }
    if (capabilities.hasPcl) {
        prompt += R"REF(- PCL views are optional; `show(cloud)` / `show(cloud, name)` / `showWindow(cloud, name)` accept a PCL cloud with the same three destination forms, and results kept beyond the invocation are converted into an owned `PointCloud` first.
)REF";
    } else {
        prompt += R"REF(- PCL is disabled. Do not use PCL types or `toPcl()`.
)REF";
    }
    prompt += R"REF(- X/Y geometry is either explicit paired planes or uniform metadata; missing coordinates remain unavailable. `Range::dx()`/`dy()` return `std::optional<double>` uniform pitch and are empty when explicit X/Y values exist.
- Range Z samples are stored natively: `z * zScale() + zOffset()` is expressed in `nativeUnit()` (`LengthUnit::Mm`, `LengthUnit::Um`, or `LengthUnit::Nm`).
)REF";

    prompt += R"REF(- Output ownership: `show(Image)` preserves native metadata. Every shown image resource is snapshotted safely before callback return; raw values, IDs, groups, and bit alignment are retained. Rendering remains on the GUI thread. Inputless worker submission uses a synchronous ordered FIFO with backpressure and no frame dropping.
- Interactive parameters: append `// @interactive` or `// @interactive-range(min, max)` to an `int`, `double`, `float`, or `bool` declaration.

)REF";

    if (capabilities.hasOpenCv) {
        prompt += R"REF([Example: OpenCV Adapter]
using namespace cv;
int blurSize = 5; // @interactive-range(1, 21)
if (blurSize % 2 == 0) blurSize++;

auto img = get().image();
if (!img.isValid()) return;
Mat gray;
if (img.pixelFormat() == ImagePixelFormat::Mono8) {
    gray = Mat(img.height(), img.width(), CV_8UC1, const_cast<unsigned char*>(img.data()), img.stride());
} else if (img.pixelFormat() == ImagePixelFormat::BGR24) {
    Mat bgr(img.height(), img.width(), CV_8UC3, const_cast<unsigned char*>(img.data()), img.stride());
    cvtColor(bgr, gray, COLOR_BGR2GRAY);
} else {
    return;
}
Mat blurred, edges;
GaussianBlur(gray, blurred, Size(blurSize, blurSize), 0);

double thresh = 50.0; // @interactive-range(10.0, 150.0)
Canny(blurred, edges, thresh, thresh * 3);
show(edges);

)REF";
    }

    prompt += R"REF([Example: Preserve a TIFF stack]
Frame frame = get();
for (int i=0; i<frame.imageCount(); ++i) { const Image& image=frame.image(i); /* use image.sampleAt(y,x) */ }
show(frame);

[Example: Native Image Script]
auto img = get().image();
if (img.isValid() && img.bitsPerPixel() == img.channels() * 8) {
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            for (int c = 0; c < img.channels(); ++c) {
                img.mutableAt(y, x, c) = 255 - img.at(y, x, c);
            }
        }
    }
}
show(img);
[Example: Keep input across frames]
@init
Image saved;
@endinit
auto img = get().image();
if (img.isValid()) saved = img.clone();
if (saved.isValid()) show(saved);
)REF";

    return prompt;
}

std::string aiPromptText(const Capabilities& capabilities) {
    // The persona line and the no-task reply exist only for a prompt pasted into a chat; the reference between them is what an API reader needs.
    return "You are an AI generating C++ code for the Playground Script Editor.\n"
        + referenceText(capabilities)
        + "\n---\n"
        "If no specific task is provided below, do NOT generate any code yet. Just reply with: \"Playground C++ Script environment loaded. What would you like to process?\"\n"
        "If a specific task IS provided below, follow the active capability rules above and generate only the requested script source.\n";
}

Dialect dialect() {
    // Worker containment changes execution, not the ABI v7 marker grammar.
    // Colors stay with the editor theme; roles name the theme tokens.
    Dialect result;
    result.blockMarkers = {
        {"@init", "@endinit", "script.lifecycle.init"},
        {"@release", "@endrelease", "script.lifecycle.release"}};
    result.emphasizedCalls = {"get", "checkpoint", "show", "showWindow", "imageCount", "addImage", "sampleAt", "setSample", "imageFromMat", "rangeFromMat", "clone", "toPointCloud", "mutableData", "mutableAt", "mutableRgb", "mutableRange", "mutablePointCloud"};
    result.emphasizedCallRole = "script.call.emphasized";

    CommentDirective interactive;
    interactive.token = "@interactive";
    interactive.highlightPattern = "@interactive(?:-range)?(?:\\([^)]*\\))?";
    interactive.argumentPrefix = "@interactive-range(";
    interactive.tabExpansion = "-range()";
    interactive.tabExpansionCursorOffset = -1;
    result.commentDirectives = {interactive};
    result.memberAccessTypes = {"cv::Mat"};
    return result;
}

} // namespace builder::script
