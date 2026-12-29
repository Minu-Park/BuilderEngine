#include "builder/script/language.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace builder::script {
namespace {

// Completion display rows are `insert\tannotation\tkind`, exactly as the PG
// catalog builds them. The catalog order below mirrors
// engine::sortCompletionsSemantically plus a bytewise tie-break (see
// sortCatalogEntries).

// ASCII case-insensitive comparison for the catalog insert texts, which are
// all ASCII identifiers and @keywords.
int compareAsciiCaseInsensitive(std::string_view left, std::string_view right) {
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

// The catalog order is compared byte-for-byte against the PG goldens, so it
// must not depend on how a standard library orders comparator-equivalent
// elements: image()/Image() compare equal case-insensitively, and std::sort
// may order them differently per standard library (libc++ and MSVC
// disagree). Break such ties bytewise; the engine sort keeps the legacy
// comparator without this tie-break.
void sortCatalogEntries(std::vector<CatalogEntry>* entries) {
    std::stable_sort(entries->begin(), entries->end(),
                     [](const CatalogEntry& left, const CatalogEntry& right) {
                         const int leftPriority = engine::completionKindPriority(left.kind);
                         const int rightPriority = engine::completionKindPriority(right.kind);
                         if (leftPriority != rightPriority) {
                             return leftPriority < rightPriority;
                         }
                         const int compared =
                             compareAsciiCaseInsensitive(left.insertText, right.insertText);
                         if (compared != 0) {
                             return compared < 0;
                         }
                         return left.insertText < right.insertText;
                     });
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

void replaceAllToken(std::string& text, const std::string& token, const std::string& value) {
    std::size_t pos = 0;
    while ((pos = text.find(token, pos)) != std::string::npos) {
        text.replace(pos, token.size(), value);
        pos += value.size();
    }
}

} // namespace

std::vector<CatalogEntry> completions() {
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
    for (const char* format : {"Mono8", "Mono16", "Mono32", "Mono32Signed", "Mono32Float", "RGB24", "BGR24", "RGBA32", "BGRA32", "BGRX32"}) words.push_back(std::string("ImagePixelFormat::") + format + "\tNative pixel format\tEnumConstant");
    words.push_back("getOriginalComponents()\t→ OriginalComponents\tFunction");
    words.push_back("OriginalComponents\tRead-only original source list\tClass");
    words.push_back("OriginalComponent\tRead-only original source component\tClass");
    words.push_back("OriginalAttribute\tRead-only original capture attribute\tClass");
    words.push_back("layoutData()\t→ const unsigned char*\tMethod");
    words.push_back("layoutBytes()\t→ std::uint64_t\tMethod");
    words.push_back("partCount()\t→ std::uint32_t\tMethod");
    words.push_back("partData()\t→ const unsigned char*\tMethod");
    words.push_back("partBytes()\t→ std::uint64_t\tMethod");
    words.push_back("attributeCount()\t→ std::uint32_t\tMethod");
    words.push_back("attribute()\t→ OriginalAttribute\tMethod");
    words.push_back("OriginalAttributeType\tOriginal capture attribute type\tEnum");
    words.push_back("range()\t→ Range\tMethod"); words.push_back("pointCloud()\t→ PointCloud\tMethod"); words.push_back("mutableRange()\t→ Range&\tMethod"); words.push_back("mutablePointCloud()\t→ PointCloud&\tMethod"); words.push_back("mutableRgb()\t→ unsigned char*\tMethod"); words.push_back("setImage()\t→ Frame&\tMethod"); words.push_back("setRange()\t→ Frame&\tMethod"); words.push_back("setPointCloud()\t→ Frame&\tMethod");
    words.push_back("Range\tOrganized range wrapper\tClass"); words.push_back("PointCloud\tPoint geometry wrapper\tClass"); words.push_back("LengthUnit\tRange length unit\tEnum"); words.push_back("z()\t→ RangeChannel\tMethod"); words.push_back("x()\t→ RangeChannel\tMethod"); words.push_back("y()\t→ RangeChannel\tMethod"); words.push_back("intensity()\t→ ScalarChannel\tMethod"); words.push_back("confidence()\t→ ScalarChannel\tMethod"); words.push_back("sampleIsValid()\t→ bool\tMethod"); words.push_back("dx()\t→ std::optional<double>\tMethod"); words.push_back("dy()\t→ std::optional<double>\tMethod");
    words.push_back("nativeUnit()\t→ LengthUnit\tMethod"); words.push_back("zScale()\t→ double\tMethod"); words.push_back("zOffset()\t→ double\tMethod"); words.push_back("toPointCloud()\t→ PointCloud\tMethod");
    words.push_back("geometry()\t→ std::optional<geometry record>\tMethod");
    words.push_back("preciseNativeXY()\t→ std::optional<std::array<double, 2>>\tMethod");
    words.push_back("nativeXYDisplacement()\t→ std::optional<std::array<double, 2>>\tMethod");
    for (const char* unit : {"Mm", "Um", "Nm", "Unspecified"}) words.push_back(std::string("LengthUnit::") + unit + "\tRange length unit\tEnumConstant");
    words.push_back("rasterCoverage()\t→ const RasterCoverage*\tMethod");
    words.push_back("setRasterCoverage()\t→ Frame&\tMethod");
    words.push_back("RasterCoverage\tDeclared raster coverage report\tClass");
    words.push_back("RasterCoverageRegion\tRaster coverage region\tClass");
    words.push_back("RasterCoverageState\tRaster coverage state\tEnum");
    for (const char* state : {"Unknown", "Measured", "Unavailable"})
        words.push_back(std::string("RasterCoverageState::") + state + "\tRaster coverage state\tEnumConstant");
    // QStringList::removeDuplicates keeps the first occurrence.
    std::vector<std::string> deduped;
    for (const std::string& word : words) {
        if (std::find(deduped.begin(), deduped.end(), word) == deduped.end()) {
            deduped.push_back(word);
        }
    }
    words = std::move(deduped);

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
    sortCatalogEntries(&entries);
    return entries;
}

std::vector<std::string> noParameterCompletions() {
    // The PG catalog returns a QSet (unordered); the contract returns the
    // same entries sorted so the result is deterministic.
    std::vector<std::string> completions = {"imageCount()", "imageId()", "imageName()", "imageGroupId()", "addImage()", "sampleAt()", "setSample()", "get()", "getOriginalComponents()", "layoutData()", "layoutBytes()", "partCount()", "partData()", "partBytes()", "attributeCount()", "attribute()", "image()", "range()", "pointCloud()", "setImage()", "setRange()", "setPointCloud()", "width()", "height()", "channels()", "data()", "at()", "isValid()", "z()", "x()", "y()", "intensity()", "confidence()", "sampleIsValid()", "dx()", "dy()", "nativeUnit()", "zScale()", "zOffset()", "geometry()", "toPointCloud()", "clone()", "mutableData()", "mutableAt()", "mutableRgb()", "mutableRange()", "mutablePointCloud()", "rasterCoverage()", "setRasterCoverage()"};
    std::sort(completions.begin(), completions.end());
    return completions;
}

std::string helpHtml(std::string_view token, std::string_view /*lineText*/) {
    if (token == "@init" || token == "@release")
        return "<b>Worker lifecycle</b><p>Runs in the script's persistent isolated process under the configured native lifecycle deadline; worker startup, transport and OS cleanup do not consume that budget. A timeout or native crash stops the script and preserves the last successful view. Reapplication or Load creates a fresh worker. Stop and join script-created threads in <code>@release</code>; forced termination cannot undo external effects.</p>";
    if (token == "get") {
        return "<b>Frame get()</b><p>Returns borrowed read-only views of the current invocation input, with stable IDs, names, and groups and zero payload copies. Registration to the primary Range is preserved; links to other omitted ranges become explicitly Unregistered. <code>image()</code> selects the first image; use <code>imageCount()</code> and <code>image(index/id)</code> for other pages. Members: <code>image()</code>, <code>range()</code>, <code>pointCloud()</code>, <code>mutableRange()</code>, <code>mutablePointCloud()</code>, <code>clone()</code>, and <code>isValid()</code>. Each component is empty when absent, and <code>get()</code> preserves the exact input composition the host projected (every image plus the one geometry cohort): it never synthesizes a point cloud from a Range, so publish points derived from a Range only through the explicit <code>range.toPointCloud()</code> conversion. Borrowed views are valid only until this invocation returns and only on the processing thread: call <code>clone()</code> to keep owned data in globals or across frames. Do not call from <code>@init</code>, <code>@release</code>, or an inputless Script Viewer worker.</p>";
    }
    if (token == "getOriginalComponents" || token == "getOriginalComponents()" || token == "OriginalComponents") {
        return "<b>OriginalComponents getOriginalComponents()</b><p>Returns the current invocation's read-only original source list, with <code>size()</code> and indexing. It is empty when the host or older runtime does not supply originals, and outside an active invocation. Unlike <code>get()</code>, it includes raw-only source components that have no typed image. No sample bytes are copied or decoded. It does not add components to typed <code>show()</code>.</p>";
    }
    if (token == "OriginalComponent" || token == "layoutData" || token == "layoutData()"
        || token == "layoutBytes" || token == "layoutBytes()" || token == "partCount" || token == "partCount()"
        || token == "partData" || token == "partData()" || token == "partBytes" || token == "partBytes()"
        || token == "attributeCount" || token == "attributeCount()" || token == "attribute" || token == "attribute()"
        || token == "OriginalAttribute") {
        return "<b>OriginalComponent</b><p>Read-only invocation-scoped original bytes. <code>id()</code> identifies the source; <code>layoutData()</code>/<code>layoutBytes()</code> give its opaque source-engine layout record; <code>partCount()</code> and <code>partData(index)</code>/<code>partBytes(index)</code> give the ordered immutable source spans. <code>attributeCount()</code> and <code>attribute(index/name)</code> expose actual capture metadata; <code>real()</code>, <code>integer()</code>, <code>boolean()</code> and <code>text()</code> return optional typed values, with exact <code>name()</code> and <code>unit()</code>. Consume the pointers and text views during this processing call only. The view becomes invalid at the invocation boundary; BE does not guess a format, decode the record, or supply an original-component output API.</p>";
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
        return "<b>class Range</b><p>Organized Z with optional X/Y, intensity, confidence, validity masks, and RGB. Channel <code>data()</code> is read-only; copy with <code>Range output = get().range(); float* z = output.z().mutableData(); ... show(output);</code> to edit Range alone (only Z detaches while X/Y/RGB/masks stay shared; publishing the Range alone carries no point cloud), or use <code>frame.mutableRange().z().mutableData()</code> when editing a range inside an assembled multi-component <code>Frame</code>. Each detach affects only that plane. <code>clone()</code> materializes every plane, mask, and RGB buffer. The optional native geometry companion is returned by <code>geometry()</code>; <code>preciseNativeXY()</code> and <code>nativeXYDisplacement()</code> read its binary64 basis. <code>toPointCloud()</code> converts this range on demand to an owned packed XYZ <code>PointCloud</code>; publish it with <code>show(range.toPointCloud())</code>.</p>";
    }
    if (token == "PointCloud") {
        return "<b>class PointCloud</b><p>XYZ geometry with optional RGB. <code>data()</code>/<code>rgb()</code> are read-only views. <code>mutableData()</code> detaches packed XYZ (packing strided input) and <code>mutableRgb()</code> detaches only RGB; neither affects the other plane. <code>clone()</code> owns both planes across frames.</p>";
    }
    if (token == "LengthUnit") {
        return "<b>enum class LengthUnit { Mm, Um, Nm, Unspecified }</b><p>Unspecified preserves bare native coordinates and is not a millimeter claim.</p>";
    }
    if (token == "geometry" || token == "geometry()") {
        return "<b>std::optional geometry() const</b><p>Returns the native geometry companion attached to this selected Range, if any: coordinate mode, native unit, origin and two signed basis vectors in binary64 without sample copies. Empty for legacy inputs without a companion; a companion is never synthesized.</p>";
    }
    if (token == "rasterCoverage" || token == "rasterCoverage()") {
        return "<b>const RasterCoverage* rasterCoverage(int index=0) const</b><p>Returns the declared coverage report for the image at index, or nullptr when absent. Input reports are invocation metadata only; copying or publishing an input frame never turns them into output declarations. A report carries imageResourceId, authorityResourceId, optional sourcePartIndex, complete, and logical-pixel regions (column, row, width, height, state).</p>";
    }
    if (token == "setRasterCoverage" || token == "setRasterCoverage()") {
        return "<b>Frame&amp; setRasterCoverage(int index, const RasterCoverage&amp; report)</b><p>Attaches an explicit coverage declaration to the existing output image at index and throws for an invalid index. The stored imageResourceId and authorityResourceId come from that output image and sourcePartIndex is cleared; complete selects Complete with no regions, otherwise regions are reported logical-pixel areas with RasterCoverageState values. Replacing a report clears stale content, and replacing images clears all attached output coverage.</p>";
    }
    if (token == "RasterCoverage" || token == "RasterCoverageRegion" || token == "RasterCoverageState"
        || token == "RasterCoverageState::Unknown" || token == "RasterCoverageState::Measured"
        || token == "RasterCoverageState::Unavailable") {
        return "<b>RasterCoverage / RasterCoverageRegion / RasterCoverageState</b><p>RasterCoverage holds imageResourceId, authorityResourceId, optional sourcePartIndex, complete, and regions. Each region has column, row, width, height, and state; RasterCoverageState is Unknown, Measured, or Unavailable. Measured does not assert numerical validity.</p>";
    }
    if (token == "preciseNativeXY" || token == "preciseNativeXY()") {
        return "<b>std::optional&lt;std::array&lt;double, 2&gt;&gt; preciseNativeXY(int column, int row) const</b><p>Evaluates the attached native geometry grid at one sample in its declared native unit without Float32 narrowing. Empty when no companion exists or the sample is out of bounds.</p>";
    }
    if (token == "nativeXYDisplacement" || token == "nativeXYDisplacement()") {
        return "<b>std::optional&lt;std::array&lt;double, 2&gt;&gt; nativeXYDisplacement(int columnDelta, int rowDelta) const</b><p>Evaluates a relative grid displacement from the attached native basis without subtracting large absolute origins. Empty when no companion exists.</p>";
    }
    if (token == "show" || token == "showWindow") {
        return "<b>show(value) / show(value, name) / showWindow(value, name)</b><p>Publishes one complete <code>Image</code>, <code>Range</code>, <code>PointCloud</code>, or <code>Frame</code> to a typed destination. Unnamed <code>show(value)</code> takes the next anonymous tab ordinal (1-based, assigned per synchronous invocation and counting only unnamed calls; inputless asynchronous unnamed output uses ordinal 1) and never targets the raw Original. <code>show(value, name)</code> takes that named tab and <code>showWindow(value, name)</code> that named window; the two may share a name. A repeated call to the same named destination replaces its frame. Names are trimmed, nonempty, case-sensitive, and at most 128 UTF-16 code units; <code>Original</code> is reserved for tabs case-insensitively. A blank or otherwise invalid explicit name, or any invalid output, rejects the whole invocation and publishes nothing.</p>";
    }
    if (token == "imageCount" || token == "imageId" || token == "imageName" || token == "imageGroupId") {
        return "<b>Frame image resources</b><p><code>imageCount()</code> returns all images in this revision. <code>imageId(index)</code>, <code>imageName(index)</code>, and <code>imageGroupId(index)</code> retain source identity. TIFF page order is zero-based and stable.</p>";
    }
    if (token == "addImage") {
        return "<b>Frame&amp; addImage(const char* id, const Image&amp; value, const char* name=nullptr, const char* group=nullptr)</b><p>Appends an image: borrowed invocation input and unexposed owned storage are shared with no copy, while external buffers and writable-exposed images are snapshotted once. IDs must be non-empty and unique. <code>setImage()</code> replaces the entire image collection. <code>show(get())</code> republishes all input images.</p>";
    }
    if (token == "sampleAt" || token == "setSample") {
        return "<b>double sampleAt(int y,int x) const; void setSample(int y,int x,double value)</b><p>Reads or writes the one sample of a Mono or Bayer pixel, of 8 to 32 bits and in every <code>packing()</code>, so an image as the camera sent it needs no unpacking. Preserves uint32 and float32 values. Non-finite float samples remain invalid measurements. <code>at()</code> is read-only byte access; write bytes through <code>mutableAt()</code>/<code>mutableData()</code>. <code>setSample()</code> detaches before writing.</p>";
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
        return "<b>PointCloud toPointCloud() const</b><p>Explicit on-demand conversion of this Range to an owned packed XYZ <code>PointCloud</code> in row-major sample order. Known native units convert to millimeters (<code>LengthUnit::Mm</code>); an <code>LengthUnit::Unspecified</code> companion keeps bare native coordinates and an Unspecified unit. A sample becomes a point only when <code>sampleIsValid(x, y)</code> holds and its physical X, Y, and Z are all finite: explicit paired X/Y planes are converted from <code>nativeUnit()</code>; with no X/Y planes, an attached geometry companion provides binary64 X/Y without Float32 narrowing, or legacy uniform <code>xOffset() + x * xScale()</code> / <code>yOffset() + y * yScale()</code> metadata is used; Z uses <code>zScale()</code>/<code>zOffset()</code>. Per-sample RGB is carried when <code>rgbData()</code> is present; intensity and confidence are not exposed. Calibration is carried as <code>double</code>, so coordinates are bit-identical to GraphicsEngine's derived point cloud. The result is owned and survives past this invocation. Returns an empty <code>PointCloud</code> (not an error) when the range is invalid, has pixel-grid geometry, or has no valid samples; calling it does not add a point cloud to <code>get()</code>.</p>";
    }
    if (token == "create") {
        return "<b>static Image Image::create(int width, int height, ImagePixelFormat pixelFormat, int bitsPerPixel = 0, int stride = 0)</b><p>Allocates zero-initialized owned output storage. The channel count and default bits per pixel come from the format; an explicit stride must hold at least one full row.</p>";
    }
    if (token == "sampleIsValid") {
        return "<b>bool sampleIsValid(int x, int y) const</b><p>False for out-of-bounds samples, a zero validity-mask bit, or a non-finite value.</p>";
    }
    if (token == "dx" || token == "dy") {
        const bool isX = token == "dx";
        std::string text = "<b>std::optional&lt;double&gt; %1() const</b><p>%2 pitch in <code>nativeUnit()</code>. With a geometry companion this is the length of the native %2 basis vector; otherwise it is <code>|%3()|</code> for uniform physical geometry. Empty for a pixel grid, when explicit %2 values exist, the range has fewer than two %4, or the pitch is unavailable.</p>";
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
    return {};
}

std::string referenceText() {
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
- `getOriginalComponents()` returns an optional, read-only list of original source components for this processing invocation. Use `size()` and indexed access; each component exposes `id()`, `layoutData()`/`layoutBytes()` (opaque host-engine layout record), `partCount()`, and `partData(index)`/`partBytes(index)` (ordered original byte spans). This includes sources that have no typed image; no bytes are decoded or copied. `attributeCount()` and `attribute(index/name)` expose original capture attributes with exact name/unit and optional typed `real()`, `integer()`, `boolean()`, or `text()` values. Absence is distinct from zero or false. Consume borrowed pointers and text views only within this invocation. When unavailable the list is empty. The typed `get()` and `show()` contracts are unchanged; original source views are input-only.
- `Image` is the native 2D wrapper with strict read/write separation. A raw-pointer constructor borrows storage; `addImage()`/`setImage()` snapshot external or writable-exposed images and share borrowed input with no copy. Reads: `data()` (const), `at(y,x,c)` (const byte, refused when a component is not one byte), `sampleAt(y,x)`. Writes: `mutableData()`, `mutableAt(y,x,c)`, and `setSample(y,x,value)`; `sampleAt()` and `setSample()` work for every Mono and Bayer format in every packing, so a packed camera image needs no unpacking. Each write detaches a private copy first. Create owned output with `Image::create(width, height, format, bitsPerPixel = 0, stride = 0)` (zero-initialized) or keep input with `clone()`. Members: `width()`, `height()`, `channels()`, `step()`/`stride()`, `pixelFormat()`, `pixelFormatValue()`, `bitsPerPixel()`, `sourceFormat()`, `isValid()`, `packing()` (`ImagePacking::Packed`, `LowBits`, `HighBits` or `PackedPairs`: how samples of 10, 12 and 14 bits lie in memory; set it with `setPacking()`). The format and the packing decide the layout; `bitsPerPixel()` is only what the source reported and can be 0. `significantBits()`, `setSignificantBits(bits)`. `significantBits()` is the number of bits of each sample that carry the value, such as 12 for a Mono12 camera image stored as `Mono16`, or 0 when it is unknown; the display takes its brightness range from it. An input image and its copies and clones carry the value of the camera, and `Image::create` starts at 0, so set it on an image that you fill with values of a smaller range.
- `ImagePixelFormat` is a scoped enum; check values such as `ImagePixelFormat::Mono8`, `ImagePixelFormat::Mono16`, `ImagePixelFormat::Mono32`, `ImagePixelFormat::Mono32Signed`, `ImagePixelFormat::Mono32Float`, `ImagePixelFormat::BGR24`, or `ImagePixelFormat::BGRA32` before raw byte access. `ImagePixelFormat::BGRX32` stores B, G, R and an unused X byte (four storage components, 32 bits per pixel; X is not alpha). Qt `QImage` is host-side compatibility input and is not available in script source.
- `checkpoint(const char* label = nullptr)` and `checkpoint(const std::string&)` log total and delta time for the current per-frame call.
- `cout`/`cerr` buffer normal/error script-console text; append `endl` to flush (`std::cout`, `std::cerr`, and `std::endl` are also accepted).
- Every payload (`Image`, `Range`, `PointCloud`, `Frame`) has the same three output forms, each publishing one complete frame to one typed destination: `show(value)` takes the next anonymous tab ordinal (1-based within the synchronous invocation, counting only unnamed calls and resetting each invocation; inputless asynchronous unnamed output uses the single default anonymous destination, ordinal 1), `show(value, name)` takes that named tab, and `showWindow(value, name)` takes that independent named window. A named tab and a named window may share a name; a repeated call to the same named destination replaces its frame, keeping first-occurrence order. Names are trimmed, nonempty, case-sensitive, valid UTF-8 within the wire bound, and at most 128 UTF-16 code units after trimming; the tab name `Original` is reserved case-insensitively, and a blank or null explicit name is invalid rather than anonymous (there is no unnamed `showWindow`). Any invalid call rejects the whole invocation and publishes nothing. No destination addresses the raw Original: an unnamed `show` is an anonymous output tab, never the Original.
)REF";

    prompt += R"REF(- 3D input is optional per frame. The generated API is always complete; use `Frame::range()` and per-channel `sampleIsValid()` only after checking `get().range().isValid()`. To edit Range alone without publishing a point cloud, copy `Range output = get().range()`, write through `output.z().mutableData()`, and publish with `show(output)` (only Z detaches; X/Y/RGB/masks stay shared). When mutating a range inside an assembled multi-component `Frame`, use `frame.mutableRange().z().mutableData()` (and replace or update `pointCloud()` if needed). Use `clone()` to keep planes across frames.
- `Range` members: `isValid()`, `width()`, `height()`, `z()`, `x()`, `y()`, `intensity()`, `confidence()`, `sampleIsValid(x,y)`, `xyCoordinateMode()`, `dx()`, `dy()`, `nativeUnit()`, `zScale()`, `zOffset()`, `geometry()`, `preciseNativeXY(x,y)`, `nativeXYDisplacement(dx,dy)`, `toPointCloud()`. `geometry()` returns the optional native geometry companion (mode, unit, origin and signed basis coefficients in binary64); it is absent for uncalibrated legacy input. `RangeChannel` members: `isValid()`, `width()`, `height()`, `sampleIsValid(x,y)`, `at(x,y)` returning `LengthSample` (`.value`, `.valid`, `.to(LengthUnit)`), `to(LengthUnit)` returning `std::vector<float>`, read-only `data()`, writable `mutableData()`, `scale()`, `offset()`, `nativeUnit()`. There is no `step`, `stride`, `size` or `setSampleInvalid`; samples are row-major, `data()[y * width() + x]`, with no row padding. A sample is valid only when its mask bit is set and its Z value is finite, and the mask is read-only: invalidate a sample by writing `std::numeric_limits<float>::quiet_NaN()` into `z().mutableData()`.
- Range filter example (keep only Z above 15 mm and count what remains): `auto frame = get(); Range out = frame.range(); int kept = 0; if (out.isValid()) { float* z = out.z().mutableData(); for (int y = 0; y < out.height(); ++y) { for (int x = 0; x < out.width(); ++x) { const auto sample = out.z().at(x, y); if (sample.valid && sample.to(LengthUnit::Mm) > 15.0F) ++kept; else z[y * out.width() + x] = std::numeric_limits<float>::quiet_NaN(); } } show(out); } cout << "kept " << kept << endl;`
- `PointCloud output = get().pointCloud()` borrows the invocation input. Write packed XYZ through `output.mutableData()` and RGB through `output.mutableRgb()`; each detaches only its own plane, so XYZ editing leaves RGB sharing the input until `mutableRgb()` is called. Use `clone()` to own both planes across frames, then `show(output)`.
- `get()` projects the image list and one geometry cohort as before, and the host no longer synthesizes a point cloud into it: a Range without an explicit PointCloud peer in that cohort exposes an empty `pointCloud()`. To publish points derived from a Range, call `range.toPointCloud()` on demand and publish its owned result with `show(...)` or `frame.setPointCloud(...)`: packed XYZ in row-major order, RGB carried when `rgbData()` is present, intensity/confidence not exposed. Known native units convert to millimeters; a `LengthUnit::Unspecified` companion keeps bare native coordinates and an Unspecified unit. A sample becomes a point only when `sampleIsValid(x,y)` holds and its physical X/Y/Z are all finite (explicit paired X/Y planes, an attached geometry companion in binary64, or uniform `xOffset() + x * xScale()` / `yOffset() + y * yScale()` when no X/Y planes exist, converted from `nativeUnit()`; Z uses `zScale()`/`zOffset()`). Calibration (`xScale()/xOffset()/zScale()/zOffset()`) is `double`, so coordinates are bit-identical to GraphicsEngine's derived point cloud. It returns an empty `PointCloud` (not an error) for an invalid range, pixel-grid geometry, or no valid samples, and calling it does not add a point cloud to `get()`. Loop the channels manually only for a custom point selection.
- `get()` returns `Frame` by value: keep it in a named variable (`auto frame = get();`) before binding references such as `const auto& range = frame.range();`.
)REF";
    prompt += R"REF(- X/Y geometry is explicit paired planes, uniform metadata, or an attached native geometry companion (including affine grids). `Range::geometry()` returns the optional geometry record in its native unit; `preciseNativeXY(x,y)` and `nativeXYDisplacement(dx,dy)` expose binary64 coordinates and relative displacements without Float32 narrowing. `Range::dx()`/`dy()` return `std::optional<double>` pitch: the native column/row vector lengths when a companion is present, otherwise the uniform scale; they are empty for a pixel grid and when explicit X/Y values exist.
- Range Z samples are stored natively: `z * zScale() + zOffset()` is expressed in `nativeUnit()` (`LengthUnit::Mm`, `LengthUnit::Um`, `LengthUnit::Nm`, or `LengthUnit::Unspecified` for bare native coordinates; Unspecified is never treated as millimeters).
- Raster coverage is explicit per-image metadata for existing image resources. `Frame::rasterCoverage(index=0)` returns the report for that image or `nullptr`; a `RasterCoverage` has `imageResourceId`, `authorityResourceId`, optional `sourcePartIndex`, `complete`, and `regions` (`column`, `row`, `width`, `height`, `state` with `RasterCoverageState::Unknown`, `Measured`, or `Unavailable`). `Frame::setRasterCoverage(index, report)` attaches an explicit output declaration to the existing output image at `index`, always takes the image and authority IDs from that image, clears `sourcePartIndex`, and rejects an invalid index. Input reports and frame copies never become output coverage automatically; replacing a report or replacing images clears stale coverage.
)REF";

    prompt += R"REF(- Output ownership: `show(Image)` preserves native metadata. Every shown image resource is snapshotted safely before callback return; raw values, IDs, groups, and bit alignment are retained. Rendering remains on the GUI thread. Inputless worker submission uses a synchronous ordered FIFO with backpressure and no frame dropping.
- Interactive parameters: append `// @interactive` or `// @interactive-range(min, max)` to an `int`, `double`, `float`, or `bool` declaration.

)REF";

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

Dialect dialect() {
    // Worker containment changes execution, not the marker grammar.
    // Colors stay with the editor theme; roles name the theme tokens.
    Dialect result;
    result.editing.blockMarkers = {
        {"@init", "@endinit", "script.lifecycle.init"},
        {"@release", "@endrelease", "script.lifecycle.release"}};
    result.editing.emphasizedCalls = {"get", "getOriginalComponents", "checkpoint", "show", "showWindow", "imageCount", "addImage", "sampleAt", "setSample", "clone", "toPointCloud", "geometry", "preciseNativeXY", "nativeXYDisplacement", "rasterCoverage", "setRasterCoverage", "mutableData", "mutableAt", "mutableRgb", "mutableRange", "mutablePointCloud"};
    result.editing.emphasizedCallRole = "script.call.emphasized";

    CommentDirective interactive;
    interactive.token = "@interactive";
    interactive.highlightPattern = "@interactive(?:-range)?(?:\\([^)]*\\))?";
    interactive.argumentPrefix = "@interactive-range(";
    interactive.tabExpansion = "-range()";
    interactive.tabExpansionCursorOffset = -1;
    result.editing.commentDirectives = {interactive};
    result.editing.noParameterCompletions = noParameterCompletions();
    return result;
}

} // namespace builder::script
