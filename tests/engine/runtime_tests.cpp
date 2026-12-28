// Script runtime tests: hand-fixture libraries and real generated script
// libraries (built through BE's own buildScript/generateUnifiedSource path)
// loaded and invoked through builder::script::Runtime. std-only, like
// script_tests; toolchain-dependent cases skip with a printed reason and
// pure value/validation cases always run.
#include "builder/script/build.hpp"
#include "builder/script/runtime.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <locale>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace builder::script;
namespace contracts = builder::contracts;
namespace engine = builder::engine;
namespace fs = std::filesystem;

#ifndef BUILDER_ENGINE_SOURCE_DIR
#define BUILDER_ENGINE_SOURCE_DIR "."
#endif
#ifndef BUILDER_ENGINE_GENERATED_INCLUDE_DIR
#define BUILDER_ENGINE_GENERATED_INCLUDE_DIR "."
#endif

namespace {

bool logContains(const std::vector<std::string>& logs, const std::string& needle) {
    return std::any_of(logs.begin(), logs.end(), [&](const std::string& line) {
        return line.find(needle) != std::string::npos;
    });
}

std::string joinedLogs(const std::vector<std::string>& logs) {
    std::string out;
    for (const std::string& line : logs) {
        out += line;
        out += '\n';
    }
    return out;
}

std::optional<std::vector<std::string>> logFields(const std::vector<std::string>& logs,
                                                  const std::string& prefix) {
    for (const std::string& message : logs) {
        if (message.rfind(prefix, 0) != 0) continue;
        std::string rest = message.substr(prefix.size());
        while (!rest.empty() && (rest.back() == '\n' || rest.back() == '\r')) rest.pop_back();
        std::vector<std::string> fields;
        std::size_t start = 0;
        while (true) {
            const std::size_t comma = rest.find(',', start);
            fields.push_back(rest.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        return fields;
    }
    return std::nullopt;
}

double parseLoggedDouble(const std::string& text) {
    std::istringstream stream(text);
    stream.imbue(std::locale::classic());
    double value = 0.0;
    stream >> value;
    return value;
}

bool sameRangeGeometry(const RuntimeRangeGeometryViewV1& left, const RuntimeRangeGeometryViewV1& right) {
    return left.xyCoordinateMode == right.xyCoordinateMode && left.lengthUnit == right.lengthUnit
        && left.xScale == right.xScale && left.yScale == right.yScale
        && left.xOffset == right.xOffset && left.yOffset == right.yOffset
        && left.xRowStep == right.xRowStep && left.yColumnStep == right.yColumnStep;
}

void applyRangeGeometry(RuntimeRangeView& range, const RuntimeRangeGeometryViewV1& geometry) {
    range.xyCoordinateMode = static_cast<std::int32_t>(geometry.xyCoordinateMode);
    range.lengthUnit = static_cast<std::int32_t>(geometry.lengthUnit);
    range.xScale = geometry.xScale;
    range.yScale = geometry.yScale;
    range.xOffset = geometry.xOffset;
    range.yOffset = geometry.yOffset;
}

bool loadOk(Runtime& runtime, const std::string& path, const std::string& symbol,
            const std::vector<RuntimeParameterSpec>& specs = {},
            const std::vector<std::string>& dependencyDirectories = {}) {
    std::string error;
    const bool ok = runtime.loadLibrary(path, dependencyDirectories, symbol, specs, &error);
    if (!ok) {
        std::fprintf(stderr, "loadLibrary(%s, %s) failed: %s\n", path.c_str(), symbol.c_str(), error.c_str());
    }
    return ok;
}

std::vector<RuntimeParameterSpec> specsOf(const std::string& script) {
    std::vector<RuntimeParameterSpec> specs;
    for (const Parameter& parameter : parseParameters(script)) {
        specs.push_back({parameter.displayName, parameter.minValue, parameter.maxValue,
                         parameter.defaultValue, parameter.decimals});
    }
    return specs;
}

// ---------------------------------------------------------------------------
// Hand-written ABI fixture library (compiled with the real toolchain).
// Mirrors the Playground PlaygroundScriptTestFixture symbols, plus range /
// point-cloud / multi-image / lease / async / parameter-pixel emitters.
// ---------------------------------------------------------------------------

const char* kFixtureSource = R"FIXTURE(
#include "builder/script/runtime.hpp"

#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <thread>

using namespace builder::script;

#if defined(FIXTURE_WITH_DEP)
extern "C" int fixture_dep_value();
#endif
#ifndef FIXTURE_VERSION_VALUE
#define FIXTURE_VERSION_VALUE "0.0.0"
#endif
#ifndef FIXTURE_IDENTITY_VALUE
#define FIXTURE_IDENTITY_VALUE "0.0.0+fixture"
#endif

#if defined(_WIN32)
#define FIXTURE_EXPORT __declspec(dllexport)
#else
#define FIXTURE_EXPORT __attribute__((visibility("default")))
#endif

namespace {

using FrameCallback = void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*, std::uint64_t, void*);
using LogCallback = void (*)(const char*, int, void*);

FrameCallback frameCallback = nullptr;
void* frameUserData = nullptr;
LogCallback logCallback = nullptr;
void* logUserData = nullptr;
std::atomic<int> leaseReleases{0};
std::atomic<int> releaseCalls{0};
// Owned by the fixture, never detached: joined in release_script (which
// the Runtime calls without holding its state mutex) and before a new
// spawned thread replaces it, so this object is never destroyed joinable
// and no thread runs this library's code after it unmaps.
std::thread spawnedThread;
const unsigned char kPixels[] = {1U, 2U, 3U, 4U};

void joinSpawnedThread() {
    if (spawnedThread.joinable()) spawnedThread.join();
}

void emitLog(const char* message) {
    if (logCallback) logCallback(message, 0, logUserData);
}

RuntimeOutputDestinationView anonymousDest() {
    return RuntimeOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U};
}

void emit(const RuntimeOutputDestinationView& dest, const RuntimeFrameView& frame, std::uint64_t lease = 0) {
    if (frameCallback) frameCallback(&dest, &frame, lease, frameUserData);
}

void emitImageTo(const RuntimeOutputDestinationView& dest, std::int32_t stride, std::uint64_t lease = 0) {
    RuntimeFrameView frame{};
    frame.presentMask = 1U;
    frame.image.data = kPixels;
    frame.image.width = 2;
    frame.image.height = 2;
    frame.image.channels = 1;
    frame.image.stride = stride;
    frame.image.pixelFormat = 1;
    frame.image.bitsPerPixel = 8;
    emit(dest, frame, lease);
}

void emitImage(std::int32_t stride, std::uint64_t lease = 0) {
    emitImageTo(anonymousDest(), stride, lease);
}

void emitPixel(unsigned char value) {
    static unsigned char pixel = 0;
    pixel = value;
    RuntimeFrameView frame{};
    frame.presentMask = 1U;
    frame.image.data = &pixel;
    frame.image.width = 1;
    frame.image.height = 1;
    frame.image.channels = 1;
    frame.image.stride = 1;
    frame.image.pixelFormat = 1;
    frame.image.bitsPerPixel = 8;
    emit(anonymousDest(), frame);
}

} // namespace

extern "C" {

FIXTURE_EXPORT int playgroundDynamicLoaderFixtureValue() { return 42; }

FIXTURE_EXPORT const char* builder_engine_version() { return FIXTURE_VERSION_VALUE; }
#ifndef FIXTURE_NO_IDENTITY
FIXTURE_EXPORT const char* builder_engine_build_identity() { return FIXTURE_IDENTITY_VALUE; }
#endif

FIXTURE_EXPORT void set_script_log_callback(LogCallback callback, void* userData) {
    logCallback = callback;
    logUserData = userData;
}

FIXTURE_EXPORT void set_script_frame_output_callback(FrameCallback callback, void* userData) {
    frameCallback = callback;
    frameUserData = userData;
}

FIXTURE_EXPORT void release_script_image_output(std::uint64_t leaseId) {
    if (leaseId == 77U) ++leaseReleases;
}

FIXTURE_EXPORT int fixture_lease_releases() { return leaseReleases.load(); }

FIXTURE_EXPORT int fixture_release_calls() { return releaseCalls.load(); }

FIXTURE_EXPORT std::int32_t initialize_script() {
    emitLog("fixture init");
    emitImage(2);
    return 0;
}

FIXTURE_EXPORT std::int32_t release_script() {
    joinSpawnedThread();
    ++releaseCalls;
    emitLog("fixture release");
    return 0;
}

FIXTURE_EXPORT std::int32_t process_frame(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    return 0;
}

FIXTURE_EXPORT std::int32_t process_valid_output(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitImage(2);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_failed_after_output(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitImage(2);
    return 1;
}

FIXTURE_EXPORT std::int32_t process_invalid_output(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitImage(2);
    emitImage(0);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_two_outputs(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitImage(2);
    emitImage(2, 77U);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_throw_after_output(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitImage(2);
    throw std::runtime_error("boom after show");
}

FIXTURE_EXPORT std::int32_t process_param_pixel(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double* params, std::int32_t paramCount) {
    const double value = (params && paramCount > 0) ? params[0] : 0.0;
    emitPixel(static_cast<unsigned char>(value));
    return 0;
}

FIXTURE_EXPORT std::int32_t process_named(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    const RuntimeOutputDestinationView named{2U, {0U, 0U, 0U}, 0U, "named", 5U};
    emitImageTo(named, 2);
    const RuntimeOutputDestinationView window{3U, {0U, 0U, 0U}, 0U, "Win", 3U};
    emitImageTo(window, 2);
    emitImage(2);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_bad_destination(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    RuntimeOutputDestinationView bad = anonymousDest();
    bad.kind = 9U;
    emitImageTo(bad, 2);
    emitImage(2);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_range(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    static const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
    static const float x[] = {10.0F, 20.0F, 30.0F, 40.0F};
    static const float y[] = {100.0F, 200.0F, 300.0F, 400.0F};
    static const unsigned char mask[] = {1U, 1U, 0U, 1U};
    static const unsigned char rgb[] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U};
    RuntimeFrameView frame{};
    frame.presentMask = 2U;
    frame.range.width = 2;
    frame.range.height = 2;
    frame.range.zValues = z;
    frame.range.validMask = mask;
    frame.range.xValues = x;
    frame.range.yValues = y;
    frame.range.rgb = rgb;
    emit(anonymousDest(), frame);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_malformed_range(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    static const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
    static const float x[] = {10.0F, 20.0F, 30.0F, 40.0F};
    RuntimeFrameView frame{};
    frame.presentMask = 2U;
    frame.range.width = 2;
    frame.range.height = 2;
    frame.range.zValues = z;
    frame.range.xValues = x;  // yValues stays null: malformed.
    emit(anonymousDest(), frame);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_malformed_cloud_after_range(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    static const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
    static const float xyz[] = {1.0F, 2.0F, 3.0F};
    static const unsigned char rgb[] = {1U, 2U, 3U};
    RuntimeFrameView frame{};
    frame.presentMask = 2U | 4U;
    frame.range.width = 2;
    frame.range.height = 2;
    frame.range.zValues = z;
    frame.pointCloud.xyz = xyz;
    frame.pointCloud.pointCount = 1;
    frame.pointCloud.pointStep = 12;
    frame.pointCloud.rgb = rgb;
    frame.pointCloud.rgbByteCount = 2;  // three bytes per point: malformed.
    emit(anonymousDest(), frame);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_pointcloud(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    static const float xyz[] = {1.0F, 2.0F, 3.0F, -9.0F, 4.0F, 5.0F, 6.0F, -9.0F};
    static const unsigned char rgb[] = {10U, 20U, 30U, 40U, 50U, 60U};
    RuntimeFrameView frame{};
    frame.presentMask = 4U;
    frame.pointCloud.xyz = xyz;
    frame.pointCloud.pointCount = 2;
    frame.pointCloud.pointStep = 16;
    frame.pointCloud.rgb = rgb;
    frame.pointCloud.rgbByteCount = 6;
    emit(anonymousDest(), frame);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_multi_images(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    static const unsigned char first[] = {11U, 12U, 13U, 14U};
    static const unsigned char second[] = {21U, 22U};
    static RuntimeImageResourceView images[2];
    images[0] = RuntimeImageResourceView{};
    images[0].data = first;
    images[0].width = 2;
    images[0].height = 2;
    images[0].channels = 1;
    images[0].stride = 2;
    images[0].pixelFormat = 1;
    images[0].bitsPerPixel = 8;
    images[0].id = "first";
    images[1] = RuntimeImageResourceView{};
    images[1].data = second;
    images[1].width = 1;
    images[1].height = 2;
    images[1].channels = 1;
    images[1].stride = 1;
    images[1].pixelFormat = 1;
    images[1].bitsPerPixel = 8;
    images[1].id = "second";
    RuntimeFrameView frame{};
    frame.presentMask = 1U;
    frame.images = images;
    frame.imageCount = 2;
    emit(anonymousDest(), frame);
    return 0;
}

// This library was written before RuntimeImageResourceView::significantBits: it does not export
// script_images_carry_significant_bits, and its memory holds an arbitrary value there.
FIXTURE_EXPORT std::int32_t process_undefined_significant_bits(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    static const unsigned char pixel = 61U;
    static RuntimeImageResourceView image;
    image = RuntimeImageResourceView{&pixel, 1, 1, 1, 1, 1, 8, 0, 0, "old", "Old", "", "", 0, -858993460};
    RuntimeFrameView frame{};
    frame.presentMask = 1U;
    frame.images = &image;
    frame.imageCount = 1;
    emit(anonymousDest(), frame);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_lease_image(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitImage(2, 77U);
    return 0;
}

FIXTURE_EXPORT std::int32_t process_spawn_async(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    joinSpawnedThread();
    spawnedThread = std::thread([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        emitImage(2);
    });
    return 0;
}

FIXTURE_EXPORT std::int32_t process_dep_value(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
#if defined(FIXTURE_WITH_DEP)
    emitPixel(static_cast<unsigned char>(fixture_dep_value()));
#else
    emitPixel(0U);
#endif
    return 0;
}

} // extern "C"
)FIXTURE";

const char* kDepSource = R"DEP(
#if defined(_WIN32)
#define DEP_EXPORT __declspec(dllexport)
#else
#define DEP_EXPORT __attribute__((visibility("default")))
#endif
extern "C" DEP_EXPORT int fixture_dep_value() { return 41; }
)DEP";

struct FixtureBuild {
    bool attempted = false;
    bool ok = false;
    std::string reason;
    fs::path dir;
    std::string libPath;
    std::string compatibleIdentityPath;
    std::string mismatchIdentityPath;
    std::string noIdentityPath;
    std::string depMainPath;
    std::string depDirUtf8;
    std::string depReason;  // set when the dependency case cannot run
};

FixtureBuild& fixtureBuild() {
    static FixtureBuild build;
    return build;
}

// Compiles one fixture TU with the real toolchain. Returns the library
// path (UTF-8), or nullopt when no usable toolchain exists (`reason` set,
// no failure counted) or the compile failed (failure counted).
std::optional<std::string> compileFixture(const fs::path& dir, const std::string& sourceName,
                                          const std::string& sourceText,
                                          const std::function<void(engine::CompilePlan&)>& tweak,
                                          std::string* reason) {
    engine::LibraryRegistry registry;
    engine::BuildEnvironment env = engine::detectBuildEnvironment(engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
    const std::string validation = env.validationError();
    if (!validation.empty()) {
        *reason = validation;
        return std::nullopt;
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    writeFile(dir / pathFromUtf8(sourceName), sourceText);
    engine::CompileRequest request;
    request.scratchDir = utf8Path(dir);
    request.sourceFileName = sourceName;
    request.extraIncludeDirs = {std::string(BUILDER_ENGINE_SOURCE_DIR) + "/src/engine/include",
                                std::string(BUILDER_ENGINE_GENERATED_INCLUDE_DIR)};
    std::string error;
    std::optional<engine::CompilePlan> plan = engine::prepareCompile(env, request, &error);
    CHECK(plan.has_value());
    if (!plan) {
        *reason = error;
        return std::nullopt;
    }
    if (tweak) tweak(*plan);
    const engine::CompileOutcome outcome = engine::compile(*plan, engine::CancelToken{}, std::chrono::milliseconds(300000));
    if (!outcome.succeeded()) {
        std::fprintf(stderr, "fixture compile %s failed status=%d exit=%d error=%s\nlog:\n%s\n",
                     sourceName.c_str(), static_cast<int>(outcome.status), outcome.exitCode,
                     outcome.error.c_str(), outcome.log.c_str());
        CHECK(outcome.succeeded());
        *reason = "fixture compile failed: " + outcome.log;
        return std::nullopt;
    }
    return outcome.libraryPath;
}

void insertDefine(engine::CompilePlan& plan, const std::string& definition, bool msvcStyle) {
    const std::string arg = msvcStyle ? "/D" + definition : "-D" + definition;
    plan.arguments.insert(plan.arguments.begin() + 1, arg);
}

bool ensureFixtures() {
    FixtureBuild& build = fixtureBuild();
    if (build.attempted) return build.ok;
    build.attempted = true;
    build.dir = unicodeTempDir("runtime-fixture");

    const auto planIsMsvc = [](const engine::CompilePlan& plan) {
        return plan.compilerPath.find("cl.exe") != std::string::npos
            || plan.compilerPath.find("clang-cl") != std::string::npos;
    };
    const auto versionIdentityDefines = [&planIsMsvc](const std::string& version, const std::string& identity) {
        return [&planIsMsvc, version, identity](engine::CompilePlan& plan) {
            insertDefine(plan, "FIXTURE_VERSION_VALUE=\"" + version + "\"", planIsMsvc(plan));
            insertDefine(plan, "FIXTURE_IDENTITY_VALUE=\"" + identity + "\"", planIsMsvc(plan));
        };
    };

    build.libPath = compileFixture(build.dir, "fixture.cpp", kFixtureSource,
                                   versionIdentityDefines(builder::kVersion, builder::kBuildIdentity),
                                   &build.reason)
                        .value_or("");
    if (build.libPath.empty()) return false;

    build.compatibleIdentityPath = compileFixture(
        build.dir, "fixture_other_build.cpp", kFixtureSource,
        versionIdentityDefines(builder::kVersion, std::string(builder::kBuildIdentity) + "-other-build"),
        &build.reason).value_or("");
    if (build.compatibleIdentityPath.empty()) return false;

    build.mismatchIdentityPath = compileFixture(build.dir, "fixture_mismatch.cpp", kFixtureSource,
                                                versionIdentityDefines("0.0.9",
                                                                       std::string(builder::kBuildIdentity) + "0"),
                                                &build.reason)
                                     .value_or("");
    if (build.mismatchIdentityPath.empty()) return false;

    build.noIdentityPath = compileFixture(build.dir, "fixture_noidentity.cpp", kFixtureSource,
                                          [&planIsMsvc, &versionIdentityDefines](engine::CompilePlan& plan) {
                                              versionIdentityDefines(builder::kVersion, builder::kBuildIdentity)(plan);
                                              insertDefine(plan, "FIXTURE_NO_IDENTITY=1", planIsMsvc(plan));
                                          },
                                          &build.reason)
                               .value_or("");
    if (build.noIdentityPath.empty()) return false;

    // Dependency library in a Korean subdirectory, then the main fixture
    // linked against it. The main library lives in the (already Unicode)
    // fixture dir; the dependency directory argument is Korean too.
    const fs::path depDir = build.dir / pathFromUtf8("의존성 폴더");
    build.depDirUtf8 = utf8Path(depDir);
    std::error_code ec;
    fs::create_directories(depDir, ec);
    const std::string depLibPath = compileFixture(depDir, "fixturedep.cpp", kDepSource, {}, &build.reason)
                                       .value_or("");
    if (depLibPath.empty()) return false;
    engine::LibraryRegistry registry;
    engine::BuildEnvironment env = engine::detectBuildEnvironment(engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
    const std::string suffix = env.sharedLibrarySuffix;
    const fs::path depSourcePath = pathFromUtf8(depLibPath);
    const std::string depFileName = env.isMsvc() ? "fixturedep" + suffix : "libfixturedep" + suffix;
    const fs::path depDest = depDir / pathFromUtf8(depFileName);
    fs::copy_file(depSourcePath, depDest, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
#if defined(_WIN32)
    // The main fixture links against fixturedep.lib. The linker may already
    // have written it under that name; copy only a differently named one.
    fs::path importSource = depSourcePath;
    importSource.replace_extension(".lib");
    const fs::path importDest = depDir / pathFromUtf8("fixturedep.lib");
    if (importSource != importDest && fs::exists(importSource, ec)) {
        fs::copy_file(importSource, importDest, fs::copy_options::overwrite_existing, ec);
        CHECK(!ec);
    }
    CHECK(fs::exists(importDest, ec));
#endif
#if defined(__APPLE__)
    // dyld does not search LC_RPATH for a bare leaf install name, so the
    // copied dependency gets an @rpath install name before the main
    // library links against it. (Linux searches DT_RUNPATH for the bare
    // DT_NEEDED name; Windows uses its DLL search dirs.)
    {
        engine::ProcessSpec spec;
        spec.program = "/usr/bin/install_name_tool";
        spec.arguments = {"-id", "@rpath/" + depFileName, utf8Path(depDest)};
        const engine::ProcessResult result = engine::runProcess(spec);
        if (result.status != engine::ProcessStatus::Exited || result.exitCode != 0) {
            build.depReason = "install_name_tool failed: " + result.standardError;
        }
    }
#endif
    if (build.depReason.empty()) {
        const std::string depDirUtf8 = build.depDirUtf8;
        build.depMainPath = compileFixture(build.dir, "fixture_dep.cpp", kFixtureSource,
                                           [depDirUtf8, &env, &versionIdentityDefines](engine::CompilePlan& plan) {
                                               versionIdentityDefines(builder::kVersion, builder::kBuildIdentity)(plan);
                                               insertDefine(plan, "FIXTURE_WITH_DEP=1", env.isMsvc());
                                               if (env.isMsvc()) {
                                                   for (std::size_t i = 0; i < plan.arguments.size(); ++i) {
                                                       if (plan.arguments[i] == "/link") {
                                                           plan.arguments.insert(plan.arguments.begin() + static_cast<long>(i) + 1,
                                                                                 "/LIBPATH:" + depDirUtf8);
                                                           break;
                                                       }
                                                   }
                                                   for (std::size_t i = 0; i < plan.arguments.size(); ++i) {
                                                       if (plan.arguments[i] == "/OUT:" + plan.outputFileName) {
                                                           plan.arguments.insert(plan.arguments.begin() + static_cast<long>(i),
                                                                                 "fixturedep.lib");
                                                           break;
                                                       }
                                                   }
                                               } else {
                                                   plan.arguments.push_back("-L" + depDirUtf8);
                                                   plan.arguments.push_back("-lfixturedep");
                                                   plan.arguments.push_back("-Wl,-rpath," + depDirUtf8);
                                               }
                                           },
                                           &build.reason)
                                .value_or("");
        if (build.depMainPath.empty()) {
            build.depReason = build.reason;
        }
    }

    build.ok = true;
    return true;
}

bool fixturesUsable(const char* tag) {
    if (!ensureFixtures()) {
        std::fprintf(stderr, "skip %s: %s\n", tag, fixtureBuild().reason.c_str());
        return false;
    }
    return true;
}

// Reads an int counter exported by the fixture through a direct dlopen
// (the test's own handle; the runtime keeps its own mapping alive).
int fixtureCounter(const std::string& libPath, const char* symbol) {
#if defined(_WIN32)
    const HMODULE module = LoadLibraryW(pathFromUtf8(libPath).wstring().c_str());
    if (!module) return -1;
    const auto fn = reinterpret_cast<int (*)()>(GetProcAddress(module, symbol));
    const int value = fn ? fn() : -1;
    FreeLibrary(module);
    return value;
#else
    void* handle = ::dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) return -1;
    const auto fn = reinterpret_cast<int (*)()>(::dlsym(handle, symbol));
    const int value = fn ? fn() : -1;
    ::dlclose(handle);
    return value;
#endif
}

std::string copyLibrary(const std::string& fromUtf8, const fs::path& to) {
    std::error_code ec;
    fs::copy_file(pathFromUtf8(fromUtf8), to, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    return utf8Path(to);
}

// Builds a generated script library through BE's buildScript path.
// nullopt + printed skip reason when the toolchain is unavailable.
std::optional<std::string> buildGenerated(const char* tag, const std::string& script, fs::path* dirOut) {
    const fs::path dir = unicodeTempDir(tag);
    *dirOut = dir;
    engine::LibraryRegistry registry;
    const ScriptEnvironment env = detectScriptEnvironment(engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
    const std::string validation = env.build.validationError();
    if (!validation.empty()) {
        std::fprintf(stderr, "skip generated %s: %s\n", tag, validation.c_str());
        fs::remove_all(dir);
        return std::nullopt;
    }
    ScriptBuildRequest request;
    request.id = contracts::BuildId{7};
    request.document = contracts::DocumentVersion{contracts::DocumentId{3}, 1};
    request.source = script;
    request.scratchDir = utf8Path(dir / "scratch");
    request.timeout = std::chrono::milliseconds(300000);
    const contracts::BuildResult result = buildScript(env, request);
    if (result.status == contracts::BuildStatus::ToolchainUnavailable) {
        std::fprintf(stderr, "skip generated %s: %s\n", tag, result.logUtf8.c_str());
        fs::remove_all(dir);
        return std::nullopt;
    }
    if (result.status != contracts::BuildStatus::Succeeded) {
        std::fprintf(stderr, "generated %s build failed status=%d log:\n%s\n", tag,
                     static_cast<int>(result.status), result.logUtf8.c_str());
        CHECK(result.status == contracts::BuildStatus::Succeeded);
        fs::remove_all(dir);
        return std::nullopt;
    }
    CHECK(!result.artifactPathUtf8.empty());
    return result.artifactPathUtf8;
}

void cleanupDir(const fs::path& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// ---------------------------------------------------------------------------
// Pure value/validation cases (always run).
// ---------------------------------------------------------------------------

void destinationValidation() {
    // Anonymous form.
    CHECK(!OutputDestination::anonymousTab(0).has_value());
    const auto first = OutputDestination::anonymousTab(1);
    CHECK(first.has_value());
    CHECK(first->isValid());
    CHECK(first->displayLabel() == "Output 1");
    const auto twelfth = OutputDestination::anonymousTab(12);
    CHECK(twelfth.has_value() && twelfth->displayLabel() == "Output 12");

    // Length bound counts UTF-16 code units (QString units in Playground).
    CHECK(OutputDestination::namedTab(std::string(127, 'a')).has_value());
    CHECK(OutputDestination::namedTab(std::string(128, 'a')).has_value());
    CHECK(!OutputDestination::namedTab(std::string(129, 'a')).has_value());
    // A supplementary-plane code point (4 UTF-8 bytes) costs 2 units:
    // 126 + emoji = 128 units passes, 127 + emoji = 129 fails (the pair
    // straddles the limit).
    const std::string emoji = "\xF0\x9F\x98\x80";
    CHECK(OutputDestination::namedTab(std::string(126, 'a') + emoji).has_value());
    CHECK(!OutputDestination::namedTab(std::string(127, 'a') + emoji).has_value());
    // BMP non-ASCII: one unit per code point regardless of byte length.
    const std::string hangul = "\xED\x95\x9C";  // U+D55C
    CHECK(OutputDestination::namedTab(hangul + std::string(127, 'a')).has_value());
    CHECK(!OutputDestination::namedTab(hangul + std::string(128, 'a')).has_value());

    // Invalid UTF-8 is rejected outright.
    CHECK(!OutputDestination::namedTab(std::string("\xC3\x28", 2)).has_value());       // bad continuation
    CHECK(!OutputDestination::namedTab(std::string("\xC0\x80", 2)).has_value());       // overlong NUL
    CHECK(!OutputDestination::namedTab(std::string("\xED\xA0\x80", 3)).has_value());   // surrogate
    CHECK(!OutputDestination::namedTab(std::string("\xE2\x82", 2)).has_value());       // truncated
    CHECK(!OutputDestination::namedTab(std::string("a\0b", 3)).has_value());           // embedded NUL
    CHECK(OutputDestination::namedTab("caf\xC3\xA9").has_value());                     // valid é

    // Trimming mirrors QString::trimmed() (Unicode spaces).
    const auto trimmed = OutputDestination::namedTab(" \t Foo \n");
    CHECK(trimmed.has_value());
    CHECK(trimmed.has_value() && trimmed->name == "Foo");
    CHECK(trimmed.has_value() && trimmed->displayLabel() == "Foo");
    CHECK(!OutputDestination::namedTab("   ").has_value());
    CHECK(!OutputDestination::namedTab("").has_value());
    const std::string nbsp = "\xC2\xA0";  // U+00A0 is a QString space
    const auto nbspTrimmed = OutputDestination::namedTab(nbsp + "Bar" + nbsp);
    CHECK(nbspTrimmed.has_value() && nbspTrimmed->name == "Bar");
    // Interior spaces are kept; an untrimmed stored name is invalid.
    CHECK(OutputDestination::namedTab("a b").has_value());
    OutputDestination untrimmed{OutputKind::NamedTab, 0, " x"};
    CHECK(!untrimmed.isValid());

    // Reserved internal tab name, case-insensitive, NamedTab only.
    CHECK(!OutputDestination::namedTab("Original").has_value());
    CHECK(!OutputDestination::namedTab("original").has_value());
    CHECK(!OutputDestination::namedTab("ORIGINAL").has_value());
    CHECK(!OutputDestination::namedTab(" oRiGiNaL ").has_value());
    CHECK(OutputDestination::windowNamed("Original").has_value());
    CHECK(OutputDestination::namedTab("Originals").has_value());

    // Manually assembled invalid values.
    OutputDestination badOrdinal{OutputKind::NamedTab, 5, "x"};
    CHECK(!badOrdinal.isValid());
    OutputDestination badAnonymous{OutputKind::AnonymousTab, 0, "x"};
    CHECK(!badAnonymous.isValid());
    OutputDestination unassigned{OutputKind::AnonymousTab, 0, ""};
    CHECK(unassigned.isUnassignedAnonymous());
    CHECK(!unassigned.isValid());
    CHECK(!first->isUnassignedAnonymous());

    // Byte cap constant and its effect far above the unit bound.
    CHECK(kOutputNameMaxBytes == 65536U);
    CHECK(kOutputNameMaxLength == 128U);
    CHECK(!OutputDestination::namedTab(std::string(70000, 'a')).has_value());

    // Equality and std::hash agree (Playground exposed qHash the same way).
    std::unordered_set<OutputDestination> destinations;
    destinations.insert(*OutputDestination::namedTab("Target"));
    destinations.insert(*OutputDestination::namedTab("Target"));
    destinations.insert(*OutputDestination::namedTab("Other"));
    destinations.insert(*OutputDestination::anonymousTab(2));
    destinations.insert(*OutputDestination::anonymousTab(3));
    CHECK(destinations.size() == 4U);
    CHECK(destinations.count(*OutputDestination::namedTab("Target")) == 1U);
}

void runtimeValueTypes() {
    // Samples: owned form observes the vector, borrowed form the span.
    RuntimeSamples<float> owned;
    owned.owned = {1.0F, 2.0F, 3.0F};
    CHECK(!owned.isBorrowed());
    CHECK(owned.size() == 3U && owned[1] == 2.0F);
    CHECK(owned.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F}));
    const float span[] = {7.0F, 8.0F};
    RuntimeSamples<float> borrowed{std::shared_ptr<const void>{}, span, 2U, {}};
    CHECK(borrowed.isBorrowed());
    CHECK(borrowed.size() == 2U && borrowed.data() == span);
    CHECK(borrowed.toVector() == std::vector<float>({7.0F, 8.0F}));

    // Range / point-cloud validity shapes.
    RuntimeRange range;
    CHECK(!range.isValid());
    range.width = 2;
    range.height = 2;
    range.zValues.owned = {1.0F, 2.0F, 3.0F, 4.0F};
    CHECK(range.isValid());
    range.xValues.owned = {1.0F};  // x without y is invalid
    CHECK(!range.isValid());
    range.yValues.owned = {1.0F, 2.0F, 3.0F, 4.0F};
    CHECK(!range.isValid());  // x size mismatch
    range.xValues.owned.assign(4, 0.0F);
    CHECK(range.isValid());
    range.rgb.owned.assign(11, 0U);  // needs count*3
    CHECK(!range.isValid());

    RuntimePointCloud cloud;
    CHECK(!cloud.isValid());
    cloud.xyz.owned = {1.0F, 2.0F};
    CHECK(!cloud.isValid());  // not a whole point
    cloud.xyz.owned.assign(6, 0.0F);
    CHECK(cloud.isValid());
    cloud.rgb.owned.assign(3, 0U);  // needs one RGB per point
    CHECK(!cloud.isValid());

    // Image view buffer: inline capacity, then spill (Playground worker
    // test pinned kInlineCapacity == 16).
    CHECK(RuntimeImageViewBuffer::kInlineCapacity == 16U);
    RuntimeImageViewBuffer buffer;
    CHECK(buffer.empty() && buffer.data() == nullptr);
    for (int i = 0; i < 20; ++i) {
        RuntimeImageResourceView view{};
        view.width = i;
        buffer.push_back(view);
    }
    CHECK(buffer.size() == 20U);
    CHECK(buffer[0].width == 0 && buffer[16].width == 16 && buffer.back().width == 19);
    RuntimeImageViewBuffer copy = buffer;
    CHECK(copy.size() == 20U && copy[19].width == 19);
    RuntimeImageViewBuffer moved = std::move(copy);
    CHECK(moved.size() == 20U && copy.empty());
    moved.clear();
    CHECK(moved.empty() && moved.data() == nullptr);

    // Failure-code tags.
    CHECK(processFailureCodeName(ProcessFailureCode::None) == nullptr);
    CHECK(std::string(processFailureCodeName(ProcessFailureCode::RuntimeFailed)) == "runtime-failed");
    CHECK(std::string(processFailureCodeName(ProcessFailureCode::OutputRefused)) == "output-refused");

    // Version, build identity and export-name constants.
    CHECK(isCompatible(builder::kVersion, builder::kBuildIdentity,
                       builder::kVersion, builder::kBuildIdentity));
    CHECK(std::string(kProcessSymbolName) == "process_frame");
    CHECK(std::string(kVersionSymbolName) == "builder_engine_version");
    CHECK(std::string(kBuildIdentitySymbolName) == "builder_engine_build_identity");
}

// Check the full compatibility matrix independently of the installed
// Runtime's current version; the fixture load below checks its live behavior.
void compatibilityPredicate() {
    // Pre-1.0 runtime: only an exact build-identity match loads.
    CHECK(isCompatible("0.1.0", "0.1.0+g111111111111", "0.1.0", "0.1.0+g111111111111"));
    CHECK(isCompatible("0.0.0", "0.0.0", "0.0.0", "0.0.0"));
    CHECK(!isCompatible("0.1.0", "0.1.0+g111111111111", "0.1.0", "0.1.0+g222222222222"));
    CHECK(!isCompatible("0.1.0", "0.1.0+g111111111111-dirty", "0.1.0", "0.1.0+g111111111111"));
    CHECK(!isCompatible("0.2.0", "0.2.0+g111111111111", "0.1.0", "0.1.0+g111111111111"));
    CHECK(!isCompatible("0.1.0", "0.1.0+g111111111111", "0.2.0", "0.2.0+g111111111111"));

    // Runtime major >= 1: same major, library minor not newer; patch and
    // build identity are ignored.
    CHECK(isCompatible("1.0.0", "1.0.0+gabc", "1.2.0", "1.2.0+gxyz"));
    CHECK(isCompatible("1.2.9", "library-build", "1.2.0", "runtime-build"));
    CHECK(isCompatible("1.2.0", "1.2.0", "1.2.0", "1.2.0"));
    CHECK(isCompatible("3.1.0", "a", "3.5.2", "b"));
    CHECK(isCompatible("1.9.9", "x", "1.9.0", "y"));
    CHECK(!isCompatible("1.3.0", "1.3.0", "1.2.0", "1.2.0")); // newer minor
    CHECK(!isCompatible("1.3.0", "1.3.0+g111", "1.2.9", "1.2.9+g111")); // newer minor, same patch family
    CHECK(!isCompatible("2.0.0", "2.0.0", "1.9.0", "1.9.0")); // newer major
    CHECK(!isCompatible("2.1.0", "2.1.0", "1.2.0", "1.2.0")); // other major, older minor number
    CHECK(!isCompatible("0.9.0", "0.9.0", "1.0.0", "1.0.0")); // older major

    // Missing or malformed versions and identities never load.
    CHECK(!isCompatible("", "", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("1.2", "1.2", "1.2.0", "1.2.0"));
    CHECK(!isCompatible("1.2.3.4", "1.2.3.4", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("v1.2.3", "v1.2.3", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("1.2.x", "1.2.x", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("1..3", "1..3", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("-1.2.3", "-1.2.3", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("1.2.3 ", "1.2.3", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("1.2.3", "", "1.2.3", "1.2.3"));
    CHECK(!isCompatible("1.2.3", "1.2.3", "1.2", "1.2"));
    CHECK(!isCompatible("1.2.3", "1.2.3", "", ""));
    CHECK(!isCompatible("99999999999999999999.0.0", "x", "1.0.0", "y"));
}

// ---------------------------------------------------------------------------
// Fixture-library cases.
// ---------------------------------------------------------------------------

void fixtureLifecycle() {
    if (!fixturesUsable("fixtureLifecycle")) return;
    const std::string& lib = fixtureBuild().libPath;

    int independentOutputs = 0;
    std::vector<std::string> logs;
    {
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        runtime.setOutputConsumer([&](RuntimeOutput&& output) {
            if (output.destination.isUnassignedAnonymous() && output.frame.image && output.frame.image->isValid()) {
                ++independentOutputs;
            }
        });
        const std::vector<RuntimeParameterSpec> specs = {{"Gain", 0.0, 10.0, 2.0, 1}};
        CHECK(loadOk(runtime, lib, "process_frame", specs));
        CHECK(runtime.parameterSpecs().size() == 1U);
        CHECK(runtime.parameterSpecs()[0].name == "Gain");
        CHECK(runtime.getParameter(0) == 2.0);
        runtime.setParameter(0, 4.5);
        CHECK(runtime.getParameter(0) == 4.5);
        // Bounds / invalid index handling.
        CHECK(runtime.getParameter(-1) == 0.0);
        CHECK(runtime.getParameter(99) == 0.0);
        CHECK(runtime.getParameter(1000000) == 0.0);
        runtime.setParameter(-1, 9.0);
        runtime.setParameter(99, 9.0);
        runtime.setParameter(1000000, 9.0);
        CHECK(runtime.getParameter(0) == 4.5);

        CHECK(runtime.initialize());
        CHECK(runtime.isLoaded());
        CHECK(independentOutputs == 1);
        CHECK(logContains(logs, "fixture init"));

        // A later process call with no output must not inherit the
        // initializer's independent output.
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::OutputRefused;
        CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}, &failed, &code));
        CHECK(!failed);
        CHECK(code == ProcessFailureCode::None);
        CHECK(independentOutputs == 1);

        logs.clear();
        runtime.release();
        CHECK(!runtime.isLoaded());
        CHECK(logContains(logs, "fixture release"));
        // Second release is a no-op (no duplicate @release).
        logs.clear();
        runtime.release();
        CHECK(logs.empty());
        // Processing after release reports failure.
        failed = false;
        CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}, &failed));
        CHECK(failed);
    }

    // Destructor while loaded unloads and frees the path reservation.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_frame"));
        CHECK(runtime.initialize());
        CHECK(runtime.isLoaded());
    }
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_frame"));
        CHECK(runtime.initialize());
    }
}

void sameLibraryOutputIsolation() {
#if defined(__APPLE__) || defined(__linux__)
    if (!fixturesUsable("sameLibraryOutputIsolation")) return;
    const std::string& lib = fixtureBuild().libPath;
    const fs::path alias = pathFromUtf8(lib + ".hardlink");
    fs::create_hard_link(pathFromUtf8(lib), alias);
    const auto aliasPath = utf8Path(alias);
    Runtime second;
    int firstOutputs = 0;
    int secondOutputs = 0;
    second.setOutputConsumer([&](RuntimeOutput&&) { ++secondOutputs; });
    {
        Runtime first;
        first.setOutputConsumer([&](RuntimeOutput&&) { ++firstOutputs; });
        CHECK(loadOk(first, lib, "process_frame"));
        std::string error;
        CHECK(!second.loadLibrary(aliasPath, {}, "process_frame", {}, &error));
        CHECK(error.find("already active") != std::string::npos);
        CHECK(first.initialize());
        CHECK(firstOutputs == 1);
        CHECK(secondOutputs == 0);
        first.release();
        CHECK(!second.loadLibrary(aliasPath, {}, "process_frame", {}, &error));
    }
    CHECK(loadOk(second, aliasPath, "process_frame"));
    CHECK(second.initialize());
    CHECK(secondOutputs == 1);
    second.release();
    fs::remove(alias);
#endif
}

void independentLibrariesLoadDuringConcurrentUnloads() {
    if (!fixturesUsable("independentLibrariesLoadDuringConcurrentUnloads")) return;
    const FixtureBuild& build = fixtureBuild();
    std::atomic<bool> start{false};
    auto repeatedlyLoad = [&](const std::string& library, const char* symbol, bool& success) {
        while (!start.load()) std::this_thread::yield();
        for (int iteration = 0; iteration < 50; ++iteration) {
            Runtime runtime;
            if (!runtime.loadLibrary(library, {}, symbol, {}, nullptr)) {
                success = false;
                return;
            }
            runtime.release();
        }
    };
    bool normal = true;
    bool compatible = true;
    std::thread first(repeatedlyLoad, std::cref(build.libPath), "process_frame", std::ref(normal));
    std::thread second(repeatedlyLoad, std::cref(build.compatibleIdentityPath),
                       "process_valid_output", std::ref(compatible));
    start.store(true);
    first.join();
    second.join();
    CHECK(normal);
    CHECK(compatible);
}

void transactionalLoadAndCompatibility() {
    if (!fixturesUsable("transactionalLoadAndCompatibility")) return;
    const std::string& lib = fixtureBuild().libPath;
    const fs::path dir = fixtureBuild().dir;

    std::string error;
    {
    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, lib, "process_valid_output"));
    CHECK(runtime.initialize());

    const auto processOnce = [&] {
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            if (frame.isValid()) ++delivered;
        };
        const bool published = runtime.process(RuntimeInput{}, callbacks);
        return std::pair<bool, int>{published, delivered};
    };
    { const auto once = processOnce(); CHECK(once.first && once.second == 1); }

    // Empty path / empty symbol.
    CHECK(!runtime.loadLibrary("", {}, "process_frame", {}, &error));
    CHECK(error == "Shared-library path is empty.");
    CHECK(!runtime.loadLibrary(lib, {}, "", {}, &error));
    CHECK(error == "Script process symbol is empty.");
    // Missing process symbol (on a copy: the active path itself stops
    // at the exclusivity reservation before symbol resolution).
    const std::string symbolCopy = copyLibrary(lib, dir / "symbol_probe_fixture.dylib");
    CHECK(!runtime.loadLibrary(symbolCopy, {}, "no_such_symbol", {}, &error));
    CHECK(error.find("not resolved") != std::string::npos);
    // Nonexistent file and invalid file.
    const std::string missing = utf8Path(dir / "missing_lib.dylib");
    CHECK(!runtime.loadLibrary(missing, {}, "process_frame", {}, &error));
    CHECK(!error.empty());
    const fs::path invalidPath = dir / "invalid_lib.bin";
    writeFile(invalidPath, "not a dynamic library");
    CHECK(!runtime.loadLibrary(utf8Path(invalidPath), {}, "process_frame", {}, &error));
    // Incompatible release and missing identity export.
    CHECK(!runtime.loadLibrary(fixtureBuild().mismatchIdentityPath, {}, "process_frame", {}, &error));
    CHECK(error.find("Incompatible generated library") != std::string::npos);
    CHECK(error.find("library version '0.0.9'") != std::string::npos);
    CHECK(error.find(std::string(builder::kBuildIdentity) + "0") != std::string::npos);
    CHECK(error.find(std::string(builder::kBuildIdentity)) != std::string::npos);
    CHECK(!runtime.loadLibrary(fixtureBuild().noIdentityPath, {}, "process_frame", {}, &error));
    CHECK(error.find("does not export builder_engine_build_identity") != std::string::npos);

    // Every failed load above kept the previous library active.
    CHECK(runtime.isLoaded());
    { const auto once = processOnce(); CHECK(once.first && once.second == 1); }

    // The current stable release accepts an actual ABI-compatible library
    // from a different build. Load, initialize and process it, not just probe metadata.
    CHECK(loadOk(runtime, fixtureBuild().compatibleIdentityPath, "process_valid_output"));
    CHECK(runtime.initialize());
    { const auto once = processOnce(); CHECK(once.first && once.second == 1); }
    runtime.release();
    } // main transactional runtime destroyed: its reservation is freed


    // A failed load releases the path reservation: the same path can be
    // fixed up and loaded afterwards (Playground
    // failedDynamicLibraryLoadReleasesPath).
    const std::string recovered = copyLibrary(lib, dir / "recovered_fixture.bin");
    // (copyLibrary wrote over the fingerprinted name only if identical
    // source; here write garbage first, fail, then replace.)
    writeFile(pathFromUtf8(recovered), "not a dynamic library");
    Runtime second;
    CHECK(!second.loadLibrary(recovered, {}, "process_frame", {}, &error));
    CHECK(!error.empty());
    copyLibrary(lib, pathFromUtf8(recovered));
    CHECK(loadOk(second, recovered, "process_valid_output"));
    CHECK(second.initialize());
    second.release();

    // Exclusive ownership: a second runtime cannot take the same path
    // while the first owns it; destruction frees the reservation.
    {
        Runtime first;
        CHECK(loadOk(first, lib, "process_frame"));
        CHECK(first.initialize());
        Runtime rival;
        CHECK(!rival.loadLibrary(lib, {}, "process_frame", {}, &error));
        CHECK(error.find("already active") != std::string::npos);
        first.release();
        // release() keeps the library mapped, so the path stays owned
        // until the runtime is destroyed.
        CHECK(!rival.loadLibrary(lib, {}, "process_frame", {}, &error));
    }
    {
        Runtime scoped;
        CHECK(loadOk(scoped, lib, "process_frame"));
        CHECK(scoped.initialize());
        scoped.release();
    }
}

void failedInvocationsPublishNothing() {
    if (!fixturesUsable("failedInvocationsPublishNothing")) return;
    const std::string& lib = fixtureBuild().libPath;
    struct Case {
        const char* symbol;
        bool published;
        bool failed;
        ProcessFailureCode code;
    };
    const Case cases[] = {
        {"process_valid_output", true, false, ProcessFailureCode::None},
        {"process_failed_after_output", false, true, ProcessFailureCode::RuntimeFailed},
        {"process_invalid_output", false, true, ProcessFailureCode::OutputRefused},
        {"process_throw_after_output", false, true, ProcessFailureCode::RuntimeFailed},
    };
    for (const Case& invocation : cases) {
        // One runtime per symbol: the loader keeps the path exclusive,
        // and each runtime is destroyed before the next load.
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, lib, invocation.symbol));
        CHECK(runtime.initialize());

        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            if (frame.isValid()) ++delivered;
        };
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        const bool published = runtime.process(RuntimeInput{}, callbacks, &failed, &code);
        // The valid image is delivered synchronously before any failure;
        // the return value tells the consumer to discard it, so a failed
        // invocation publishes nothing.
        CHECK(published == invocation.published);
        CHECK(failed == invocation.failed);
        CHECK(code == invocation.code);
        CHECK(delivered == 1);
        if (std::string(invocation.symbol) == "process_invalid_output") {
            CHECK(logContains(logs, "rejected an invalid frame payload"));
        }
        if (std::string(invocation.symbol) == "process_throw_after_output") {
            CHECK(logContains(logs, "Runtime exception: boom after show"));
        }
        runtime.release();
    }
}

void throwingOwnedOutputConsumerRejectsInvocation() {
    if (!fixturesUsable("throwingOwnedOutputConsumerRejectsInvocation")) return;
    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    const auto& lib = fixtureBuild().libPath;
    CHECK(loadOk(runtime, lib, "process_two_outputs"));
    CHECK(runtime.initialize());

    for (const int rejectAt : {1, 2}) {
        int attempted = 0;
        int staged = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            CHECK(frame.isValid());
            if (++attempted == rejectAt) throw std::runtime_error("host failed to stage output");
            ++staged;
        };
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        logs.clear();
        const int releasesBefore = fixtureCounter(lib, "fixture_lease_releases");
        CHECK(!runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(attempted == rejectAt);
        CHECK(staged == rejectAt - 1);
        // The second output owns a lease even when the transaction is already refused.
        CHECK(fixtureCounter(lib, "fixture_lease_releases") == releasesBefore + 1);
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(logContains(logs, "host failed to stage output"));
        CHECK(runtime.isLoaded());
    }

    int outputs = 0;
    RuntimeProcessCallbacks accept;
    accept.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
        if (frame.isValid()) ++outputs;
    };
    bool failed = true;
    ProcessFailureCode code = ProcessFailureCode::OutputRefused;
    const int releasesBefore = fixtureCounter(lib, "fixture_lease_releases");
    CHECK(runtime.process(RuntimeInput{}, accept, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None && outputs == 2);
    CHECK(fixtureCounter(lib, "fixture_lease_releases") == releasesBefore + 1);
    runtime.release();
}

void malformedPayloadsRejected() {
    if (!fixturesUsable("malformedPayloadsRejected")) return;
    const std::string& lib = fixtureBuild().libPath;

    // Malformed range (xValues without yValues) rejects the frame.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, lib, "process_malformed_range"));
        CHECK(runtime.initialize());
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        CHECK(!runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(delivered == 0);
        CHECK(logContains(logs, "rejected an invalid frame payload"));
        runtime.release();
    }

    // The owned and the borrowed-view output refuse the same payload, and the
    // valid component before the malformed one is not copied first.
    for (const bool viewOutput : {false, true}) {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        int storageRequests = 0;
        runtime.setSampleStorageFactory([&](std::size_t, bool) {
            ++storageRequests;
            return RuntimeSampleStorage{};
        });
        CHECK(loadOk(runtime, lib, "process_malformed_cloud_after_range"));
        CHECK(runtime.initialize());
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        if (viewOutput) {
            callbacks.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView&, const RuntimeFrameMetadataOutputViewV1*) {
                ++delivered;
                return true;
            };
        } else {
            callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };
        }
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        CHECK(!runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(delivered == 0);
        CHECK(storageRequests == 0);
        CHECK(logContains(logs, "rejected an invalid frame payload"));
        runtime.release();
    }

    // Invalid destination kind rejects the whole invocation.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, lib, "process_bad_destination"));
        CHECK(runtime.initialize());
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        CHECK(!runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(logContains(logs, "invalid output destination"));
        runtime.release();
    }

    // Invalid input view (point cloud rgb size mismatch) fails before the
    // native call, with no failure code beyond the failed flag.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, lib, "process_valid_output"));
        CHECK(runtime.initialize());
        RuntimeInput input;
        const float xyz[] = {1.0F, 2.0F, 3.0F};
        input.pointCloud.xyz = xyz;
        input.pointCloud.pointCount = 1;
        input.pointCloud.rgb = reinterpret_cast<const unsigned char*>(xyz);
        input.pointCloud.rgbByteCount = 2;  // must be pointCount * 3
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(!runtime.process(input, RuntimeProcessCallbacks{}, &failed, &code));
        CHECK(failed);
        CHECK(code == ProcessFailureCode::None);
        CHECK(logContains(logs, "Invalid script input view."));
        runtime.release();
    }
}

void namedWindowAndTypedOutputs() {
    if (!fixturesUsable("namedWindowAndTypedOutputs")) return;
    const std::string& lib = fixtureBuild().libPath;
    const fs::path dir = fixtureBuild().dir;

    // Named / window / anonymous destinations through the owned path.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_named"));
        CHECK(runtime.initialize());
        std::vector<OutputDestination> destinations;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination& destination, RuntimeFrame&& frame) {
            destinations.push_back(destination);
            CHECK(frame.image && frame.image->isValid());
        };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(destinations.size() == 3U);
        if (destinations.size() == 3U) {
            CHECK(destinations[0] == *OutputDestination::namedTab("named"));
            CHECK(destinations[1] == *OutputDestination::windowNamed("Win"));
            CHECK(destinations[2].isUnassignedAnonymous());
        }
        runtime.release();
    }

    // Range payload.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_range"));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U && outputs[0].range) {
            const RuntimeRange& range = *outputs[0].range;
            CHECK(range.width == 2 && range.height == 2);
            CHECK(range.zValues.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F}));
            CHECK(range.validMask.toVector() == std::vector<unsigned char>({1U, 1U, 0U, 1U}));
            CHECK(range.xValues.toVector() == std::vector<float>({10.0F, 20.0F, 30.0F, 40.0F}));
            CHECK(range.yValues.toVector() == std::vector<float>({100.0F, 200.0F, 300.0F, 400.0F}));
            CHECK(range.rgb.size() == 12U);
        } else {
            CHECK(outputs.size() == 1U && outputs[0].range.has_value());
        }
        runtime.release();
    }

    // Strided point cloud is packed by the owned conversion.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_pointcloud"));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U && outputs[0].pointCloud) {
            CHECK(outputs[0].pointCloud->xyz.toVector()
                  == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F}));
            CHECK(outputs[0].pointCloud->rgb.toVector()
                  == std::vector<unsigned char>({10U, 20U, 30U, 40U, 50U, 60U}));
        } else {
            CHECK(outputs.size() == 1U && outputs[0].pointCloud.has_value());
        }
        runtime.release();
    }

    // Multi-image frame keeps descriptors and payloads.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_multi_images"));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U) {
            const RuntimeFrame& frame = outputs[0];
            CHECK(frame.images.size() == 2U);
            if (frame.images.size() == 2U) {
                CHECK(frame.images[0].descriptor.id == "first");
                CHECK(frame.images[1].descriptor.id == "second");
                CHECK(frame.images[0].image.data()[0] == 11U);
                CHECK(frame.images[1].image.data()[0] == 21U);
                CHECK(frame.images[1].image.width == 1 && frame.images[1].image.height == 2);
            }
        }
        runtime.release();
    }

    // Images of a library that does not know the field read as "unknown", for the owned copy and the view sink.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_undefined_significant_bits"));
        CHECK(runtime.initialize());
        std::vector<std::int32_t> bits;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            for (const auto& image : frame.images) {
                CHECK(image.descriptor.id == "old" && image.image.data()[0] == 61U);
                bits.push_back(image.significantBits);
            }
        };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        callbacks.frameOutput = {};
        callbacks.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView& view, const RuntimeFrameMetadataOutputViewV1*) {
            for (std::int32_t index = 0; index < view.imageCount; ++index)
                bits.push_back(view.images[index].significantBits);
            return true;
        };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(bits == std::vector<std::int32_t>({0, 0}));
        runtime.release();
    }

    // Image lease without a snapshot factory: the lease is released when
    // the consumer drops the frame storage.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_lease_image"));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U) {
            CHECK(fixtureCounter(lib, "fixture_lease_releases") == 0);
            outputs.clear();
            CHECK(fixtureCounter(lib, "fixture_lease_releases") == 1);
        }
        runtime.release();
    }

    // Snapshot factory: copies before returning, lease released at once,
    // independent flag false for synchronous outputs.
    {
        Runtime runtime;
        int factoryCalls = 0;
        std::vector<bool> independentFlags;
        runtime.setImageSnapshotFactory([&](const unsigned char* data, std::size_t size, bool independent) {
            ++factoryCalls;
            independentFlags.push_back(independent);
            auto storage = std::shared_ptr<const std::uint8_t>(new std::uint8_t[size], std::default_delete<std::uint8_t[]>());
            std::memcpy(const_cast<std::uint8_t*>(storage.get()), data, size);
            return storage;
        });
        CHECK(loadOk(runtime, lib, "process_lease_image"));
        CHECK(runtime.initialize());  // initializer image also goes through the factory
        CHECK(factoryCalls == 1);
        CHECK(independentFlags.size() == 1U && independentFlags[0]);  // independent outside process
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(factoryCalls == 2);
        CHECK(independentFlags.size() == 2U && !independentFlags[1]);  // synchronous inside process
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U && outputs[0].image) {
            CHECK(outputs[0].image->data()[0] == 1U && outputs[0].image->data()[3] == 4U);
        }
        // The initializer image carried no lease; the process lease was
        // released by the runtime right after the factory copy.
        CHECK(fixtureCounter(lib, "fixture_lease_releases") == 1);
        runtime.release();
    }
    (void)dir;
}

void sampleStorageFactoryCases() {
    if (!fixturesUsable("sampleStorageFactoryCases")) return;
    const std::string& lib = fixtureBuild().libPath;

    // One-copy storage: borrowed spans keep the shared block alive.
    {
        Runtime runtime;
        int factoryCalls = 0;
        std::size_t requested = 0;
        bool sawIndependent = true;
        runtime.setSampleStorageFactory([&](std::size_t bytes, bool independent) {
            ++factoryCalls;
            requested = bytes;
            sawIndependent = independent;
            RuntimeSampleStorage block;
            auto storage = std::shared_ptr<void>(new std::uint8_t[bytes], std::default_delete<std::uint8_t[]>());
            block.owner = storage;
            block.data = static_cast<std::uint8_t*>(storage.get());
            block.bytes = bytes;
            return block;
        });
        CHECK(loadOk(runtime, lib, "process_range"));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(factoryCalls == 1);
        CHECK(requested > 0U);
        CHECK(!sawIndependent);
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U && outputs[0].range) {
            const RuntimeRange& range = *outputs[0].range;
            CHECK(range.zValues.isBorrowed());
            CHECK(range.zValues.owner != nullptr);
            CHECK(range.zValues.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F}));
            CHECK(range.rgb.isBorrowed() && range.rgb.size() == 12U);
        }
        runtime.release();
    }

    // Refused block rejects the output with no fallback copy.
    {
        Runtime runtime;
        runtime.setSampleStorageFactory([](std::size_t, bool) { return RuntimeSampleStorage{}; });
        CHECK(loadOk(runtime, lib, "process_range"));
        CHECK(runtime.initialize());
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        CHECK(!runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(delivered == 0);
        runtime.release();
    }

    // Throwing sample storage factory. The hand fixture has no
    // range-with-lease emitter and no range emission from a script
    // thread, so compile a small local fixture for those shapes here.
    {
        const fs::path localDir = fixtureBuild().dir / "throwing-sample-fixture";
        const char* localSource = R"LOCALFIXTURE(
#include "builder/script/runtime.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

using namespace builder::script;

#ifndef FIXTURE_VERSION_VALUE
#define FIXTURE_VERSION_VALUE "0.0.0"
#endif
#ifndef FIXTURE_IDENTITY_VALUE
#define FIXTURE_IDENTITY_VALUE "0.0.0+fixture"
#endif

#if defined(_WIN32)
#define LOCAL_EXPORT __declspec(dllexport)
#else
#define LOCAL_EXPORT __attribute__((visibility("default")))
#endif

namespace {

using FrameCallback = void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*, std::uint64_t, void*);

FrameCallback frameCallback = nullptr;
void* frameUserData = nullptr;
std::atomic<int> leaseReleases{0};
std::atomic<int> releaseCalls{0};
// Owned by the fixture, never detached: joined in release_script (which
// the Runtime calls without holding its state mutex) and before a new
// spawned thread replaces it, so this object is never destroyed joinable
// and no thread runs this library's code after it unmaps.
std::thread spawnedThread;

void joinSpawnedThread() {
    if (spawnedThread.joinable()) spawnedThread.join();
}

const unsigned char kPixels[] = {1U, 2U, 3U, 4U};
const float kZ[] = {1.0F, 2.0F, 3.0F, 4.0F};

RuntimeOutputDestinationView anonymousDest() {
    return RuntimeOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U};
}

void emitRange(std::uint64_t lease, bool withImage) {
    RuntimeFrameView frame{};
    frame.presentMask = withImage ? 3U : 2U;
    if (withImage) {
        frame.image.data = kPixels;
        frame.image.width = 2;
        frame.image.height = 2;
        frame.image.channels = 1;
        frame.image.stride = 2;
        frame.image.pixelFormat = 1;
        frame.image.bitsPerPixel = 8;
    }
    frame.range.width = 2;
    frame.range.height = 2;
    frame.range.zValues = kZ;
    const RuntimeOutputDestinationView dest = anonymousDest();
    if (frameCallback) frameCallback(&dest, &frame, lease, frameUserData);
}

} // namespace

extern "C" {

LOCAL_EXPORT const char* builder_engine_version() { return FIXTURE_VERSION_VALUE; }
LOCAL_EXPORT const char* builder_engine_build_identity() { return FIXTURE_IDENTITY_VALUE; }

LOCAL_EXPORT void set_script_frame_output_callback(FrameCallback callback, void* userData) {
    frameCallback = callback;
    frameUserData = userData;
}

LOCAL_EXPORT void release_script_image_output(std::uint64_t leaseId) {
    if (leaseId == 77U) ++leaseReleases;
}

LOCAL_EXPORT int fixture_lease_releases() { return leaseReleases.load(); }

LOCAL_EXPORT int fixture_release_calls() { return releaseCalls.load(); }

LOCAL_EXPORT std::int32_t initialize_script() { return 0; }
LOCAL_EXPORT std::int32_t release_script() {
    joinSpawnedThread();
    ++releaseCalls;
    return 0;
}

LOCAL_EXPORT std::int32_t process_range_lease(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    emitRange(77U, true);
    return 0;
}

LOCAL_EXPORT std::int32_t process_spawn_range(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) {
    joinSpawnedThread();
    spawnedThread = std::thread([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        emitRange(77U, false);
    });
    return 0;
}

} // extern "C"
)LOCALFIXTURE";
        const auto planIsMsvc = [](const engine::CompilePlan& plan) {
            return plan.compilerPath.find("cl.exe") != std::string::npos
                || plan.compilerPath.find("clang-cl") != std::string::npos;
        };
        const auto localTweak = [&planIsMsvc](engine::CompilePlan& plan) {
            insertDefine(plan, "FIXTURE_VERSION_VALUE=\"" + std::string(builder::kVersion) + "\"", planIsMsvc(plan));
            insertDefine(plan, "FIXTURE_IDENTITY_VALUE=\"" + std::string(builder::kBuildIdentity) + "\"", planIsMsvc(plan));
        };
        std::string localReason;
        const auto localLib = compileFixture(localDir, "throwing_sample_fixture.cpp", localSource,
                                             localTweak, &localReason);
        CHECK(localLib.has_value());
        if (localLib) {
            const std::string& libPath = *localLib;
            std::atomic<int> factoryCalls{0};
            std::atomic<int> delivered{0};
            std::atomic<int> consumerDelivered{0};
            std::atomic<int> callbackFailures{0};
            std::atomic<int> leasesAtFailure{-1};
            const auto throwingFactory = [&factoryCalls](std::size_t, bool) -> RuntimeSampleStorage {
                factoryCalls.fetch_add(1);
                throw std::runtime_error("sample storage failed");
            };
            const auto workingFactory = [](std::size_t bytes, bool) -> RuntimeSampleStorage {
                RuntimeSampleStorage block;
                auto storage = std::shared_ptr<void>(new std::uint8_t[bytes], std::default_delete<std::uint8_t[]>());
                block.owner = storage;
                block.data = static_cast<std::uint8_t*>(storage.get());
                block.bytes = bytes;
                return block;
            };
            const auto logCallback = [&](const std::string& message, bool isError) {
                if (isError && message.find("Script frame callback exception") != std::string::npos) {
                    // The count is the test's wake-up signal, so it follows the
                    // value the woken thread reads.
                    leasesAtFailure.store(fixtureCounter(libPath, "fixture_lease_releases"));
                    callbackFailures.fetch_add(1);
                }
            };
            const auto outputConsumer = [&](RuntimeOutput&&) { consumerDelivered.fetch_add(1); };
            {
                Runtime runtime;
                runtime.setLogCallback(logCallback);
                runtime.setOutputConsumer(outputConsumer);
                runtime.setSampleStorageFactory(throwingFactory);
                CHECK(loadOk(runtime, libPath, "process_range_lease"));
                CHECK(runtime.initialize());

                std::vector<RuntimeFrame> outputs;
                RuntimeProcessCallbacks callbacks;
                callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
                    delivered.fetch_add(1);
                    outputs.push_back(std::move(frame));
                };

                // Synchronous invocation: the throw is contained at the
                // frame boundary and refuses the whole invocation.
                const int leasesBefore = fixtureCounter(libPath, "fixture_lease_releases");
                const int releasesBefore = fixtureCounter(libPath, "fixture_release_calls");
                CHECK(releasesBefore >= 0);
                CHECK(leasesBefore >= 0);
                bool failed = false;
                ProcessFailureCode code = ProcessFailureCode::None;
                bool escaped = false;
                bool produced = false;
                try {
                    produced = runtime.process(RuntimeInput{}, callbacks, &failed, &code);
                } catch (...) {
                    escaped = true;
                }
                CHECK(!escaped && !produced);
                CHECK(failed && code == ProcessFailureCode::OutputRefused);
                CHECK(delivered.load() == 0 && outputs.empty());
                CHECK(factoryCalls.load() == 1);
                CHECK(callbackFailures.load() == 1);
                CHECK(leasesAtFailure.load() == leasesBefore + 1);
                CHECK(fixtureCounter(libPath, "fixture_lease_releases") == leasesBefore + 1);

                // The next invocation works with a working factory.
                runtime.setSampleStorageFactory(workingFactory);
                failed = true;
                code = ProcessFailureCode::RuntimeFailed;
                CHECK(runtime.process(RuntimeInput{}, callbacks, &failed, &code));
                CHECK(!failed && code == ProcessFailureCode::None);
                CHECK(delivered.load() == 1 && outputs.size() == 1U);
                if (outputs.size() == 1U && outputs[0].range) {
                    CHECK(outputs[0].range->zValues.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F}));
                }
                // The delivered image still holds its lease until the
                // consumer drops the frame storage.
                CHECK(fixtureCounter(libPath, "fixture_lease_releases") == leasesBefore + 1);
                outputs.clear();
                CHECK(fixtureCounter(libPath, "fixture_lease_releases") == leasesBefore + 2);

                runtime.release();
                CHECK(fixtureCounter(libPath, "fixture_release_calls") == releasesBefore + 1);
            }

            // Script-thread emission, on a fresh Runtime bound to the
            // spawning entry point (after the synchronous Runtime above
            // was destroyed, releasing the library path reservation):
            // contained, logged, nothing published, the process survives,
            // lease released once.
            {
                Runtime runtime;
                runtime.setLogCallback(logCallback);
                runtime.setOutputConsumer(outputConsumer);
                runtime.setSampleStorageFactory(throwingFactory);
                CHECK(loadOk(runtime, libPath, "process_spawn_range"));
                CHECK(runtime.initialize());
                factoryCalls.store(0);
                callbackFailures.store(0);
                leasesAtFailure.store(-1);
                consumerDelivered.store(0);
                const int leasesBeforeThread = fixtureCounter(libPath, "fixture_lease_releases");
                CHECK(leasesBeforeThread >= 0);
                const int releasesBefore = fixtureCounter(libPath, "fixture_release_calls");
                CHECK(releasesBefore >= 0);
                bool failed = true;
                ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
                CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}, &failed, &code));
                CHECK(!failed); // the synchronous call completed; the thread emission is independent
                CHECK(waitUntil([&] { return callbackFailures.load() >= 1; }, 5000));
                CHECK(callbackFailures.load() == 1);
                CHECK(factoryCalls.load() == 1);
                CHECK(consumerDelivered.load() == 0);
                CHECK(leasesAtFailure.load() == leasesBeforeThread + 1);
                CHECK(fixtureCounter(libPath, "fixture_lease_releases") == leasesBeforeThread + 1);

                // The next thread emission works with a working factory
                // and reaches the output consumer.
                runtime.setSampleStorageFactory(workingFactory);
                failed = true;
                code = ProcessFailureCode::RuntimeFailed;
                CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}, &failed, &code));
                CHECK(!failed);
                CHECK(waitUntil([&] { return consumerDelivered.load() >= 1; }, 5000));
                CHECK(consumerDelivered.load() == 1);
                CHECK(fixtureCounter(libPath, "fixture_lease_releases") == leasesBeforeThread + 2);
                CHECK(fixtureCounter(libPath, "fixture_release_calls") == releasesBefore);
                runtime.release();
                // release_script increments only after joining the spawned
                // thread, so this proves the join ran before release()
                // returned (and before the Runtime is destroyed/unmapped).
                CHECK(fixtureCounter(libPath, "fixture_release_calls") == releasesBefore + 1);
            }
            fs::remove_all(localDir);
        }
    }
}

void asyncOutputsBothPaths() {
    if (!fixturesUsable("asyncOutputsBothPaths")) return;
    const std::string& lib = fixtureBuild().libPath;

    // OutputConsumer path: initialize output plus a thread-emitted output
    // outside any process call, exactly once each.
    {
        Runtime runtime;
        int consumerOutputs = 0;
        runtime.setOutputConsumer([&](RuntimeOutput&& output) {
            if (output.frame.image && output.frame.image->isValid()) ++consumerOutputs;
        });
        CHECK(loadOk(runtime, lib, "process_spawn_async"));
        CHECK(runtime.initialize());
        CHECK(consumerOutputs == 1);
        bool failed = true;
        CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}, &failed));
        CHECK(!failed);  // completed without synchronous output
        CHECK(waitUntil([&] { return consumerOutputs == 2; }, 5000));
        CHECK(consumerOutputs == 2);
        const int releasesBefore = fixtureCounter(lib, "fixture_release_calls");
        CHECK(releasesBefore >= 0);
        runtime.release();
        CHECK(fixtureCounter(lib, "fixture_release_calls") == releasesBefore + 1);
    }

    // View-sink path: the sink makes the single copy and the consumer
    // receives nothing.
    {
        Runtime runtime;
        int consumerOutputs = 0;
        runtime.setOutputConsumer([&](RuntimeOutput&&) { ++consumerOutputs; });
        int sinkOutputs = 0;
        unsigned char copied[4] = {0, 0, 0, 0};
        runtime.setOutputViewSink([&](const OutputDestination& destination, const RuntimeFrameView& view, const RuntimeFrameMetadataOutputViewV1*) {
            if (!destination.isUnassignedAnonymous()) return false;
            if (view.presentMask != 1U || view.imageCount != 0 || !view.image.data) return false;
            std::memcpy(copied, view.image.data, 4);
            ++sinkOutputs;
            return true;
        });
        CHECK(loadOk(runtime, lib, "process_spawn_async"));
        CHECK(runtime.initialize());
        CHECK(sinkOutputs == 1);
        CHECK(consumerOutputs == 0);
        CHECK(copied[0] == 1U && copied[3] == 4U);
        CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}));
        CHECK(waitUntil([&] { return sinkOutputs == 2; }, 5000));
        CHECK(sinkOutputs == 2);
        CHECK(consumerOutputs == 0);
        const int releasesBefore = fixtureCounter(lib, "fixture_release_calls");
        CHECK(releasesBefore >= 0);
        runtime.release();
        CHECK(fixtureCounter(lib, "fixture_release_calls") == releasesBefore + 1);
    }

    // Synchronous view sink: accepting delivers as a view (no owned
    // callback); rejecting fails the invocation as OutputRefused.
    {
        Runtime runtime;
        CHECK(loadOk(runtime, lib, "process_valid_output"));
        CHECK(runtime.initialize());
        int sinkOutputs = 0;
        RuntimeProcessCallbacks accept;
        accept.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView&, const RuntimeFrameMetadataOutputViewV1*) {
            ++sinkOutputs;
            return true;
        };
        bool failed = true;
        CHECK(runtime.process(RuntimeInput{}, accept, &failed));
        CHECK(!failed);
        CHECK(sinkOutputs == 1);

        RuntimeProcessCallbacks reject;
        reject.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView&, const RuntimeFrameMetadataOutputViewV1*) { return false; };
        ProcessFailureCode code = ProcessFailureCode::None;
        CHECK(!runtime.process(RuntimeInput{}, reject, &failed, &code));
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        runtime.release();
    }
}

void throwingBorrowedViewReleasesLease() {
    if (!fixturesUsable("throwingBorrowedViewReleasesLease")) return;
    const auto& lib = fixtureBuild().libPath;
    Runtime runtime;
    CHECK(loadOk(runtime, lib, "process_lease_image"));
    CHECK(runtime.initialize());
    int logAttempts = 0;
    int leasesAtDiagnostic = -1;
    runtime.setLogCallback([&](const std::string&, bool isError) {
        if (isError) {
            ++logAttempts;
            leasesAtDiagnostic = fixtureCounter(lib, "fixture_lease_releases");
            throw std::runtime_error("host logging failed");
        }
    });
    const int before = fixtureCounter(lib, "fixture_lease_releases");
    CHECK(before >= 0);
    RuntimeProcessCallbacks reject;
    reject.frameViewOutput = [](const OutputDestination&, const RuntimeFrameView&, const RuntimeFrameMetadataOutputViewV1*) -> bool {
        throw std::runtime_error("host view sink failed");
    };
    bool failed = false;
    bool escaped = false;
    bool produced = false;
    ProcessFailureCode code = ProcessFailureCode::None;
    try {
        produced = runtime.process(RuntimeInput{}, reject, &failed, &code);
    } catch (...) {
        escaped = true;
    }
    CHECK(!escaped && !produced);
    CHECK(failed && code == ProcessFailureCode::OutputRefused);
    CHECK(logAttempts == 1);
    CHECK(leasesAtDiagnostic == before + 1);
    CHECK(fixtureCounter(lib, "fixture_lease_releases") == before + 1);
    RuntimeProcessCallbacks accept;
    accept.frameViewOutput = [](const OutputDestination&, const RuntimeFrameView&, const RuntimeFrameMetadataOutputViewV1*) { return true; };
    CHECK(runtime.process(RuntimeInput{}, accept, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(fixtureCounter(lib, "fixture_lease_releases") == before + 2);
    runtime.release();
}

void throwingLogCallbackContainedOnRefusal() {
    if (!fixturesUsable("throwingLogCallbackContainedOnRefusal")) return;
    const auto& lib = fixtureBuild().libPath;

    // Synchronous refusal: the second (invalid) show() is refused inside
    // process; the host log callback throws on that diagnostic. The throw
    // is contained at dispatchLog: the refusal result is unchanged and
    // nothing escapes process().
    {
        Runtime runtime;
        std::atomic<int> logAttempts{0};
        runtime.setLogCallback([&](const std::string&, bool isError) {
            if (isError) {
                ++logAttempts;
                throw std::runtime_error("host logging failed");
            }
        });
        CHECK(loadOk(runtime, lib, "process_invalid_output"));
        CHECK(runtime.initialize());
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };
        bool failed = false;
        ProcessFailureCode code = ProcessFailureCode::None;
        bool escaped = false;
        bool produced = false;
        try {
            produced = runtime.process(RuntimeInput{}, callbacks, &failed, &code);
        } catch (...) {
            escaped = true;
        }
        CHECK(!escaped && !produced);
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(delivered == 1);
        CHECK(logAttempts.load() == 1);

        // The runtime is undamaged: with a calm log callback the same
        // refusal is reported cleanly again (the loaded library path stays
        // owned by this runtime, so no reload is attempted here).
        runtime.setLogCallback([](const std::string&, bool) {});
        failed = false;
        code = ProcessFailureCode::None;
        delivered = 0;
        escaped = false;
        produced = true;
        try {
            produced = runtime.process(RuntimeInput{}, callbacks, &failed, &code);
        } catch (...) {
            escaped = true;
        }
        CHECK(!escaped && !produced);
        CHECK(failed && code == ProcessFailureCode::OutputRefused);
        CHECK(delivered == 1);
        runtime.release();
    }

    // Script-thread refusal: a generated script shows an invalid image from
    // a joined worker thread. The throwing log callback must not unwind
    // through the thread (which would terminate the process); the valid
    // show() afterwards still publishes.
    {
        fs::path dir;
        const std::optional<std::string> generated = buildGenerated(
            "runtime-throwing-log-thread",
            "#include <thread>\n"
            "std::thread worker([] { show(Image()); });\n"
            "worker.join();\n"
            "show(Image::create(1, 1, ImagePixelFormat::Mono8));\n",
            &dir);
        if (!generated) return;
        Runtime runtime;
        std::atomic<int> threadLogAttempts{0};
        runtime.setLogCallback([&](const std::string&, bool isError) {
            if (isError) {
                ++threadLogAttempts;
                throw std::runtime_error("host logging failed");
            }
        });
        CHECK(loadOk(runtime, *generated, kProcessSymbolName));
        CHECK(runtime.initialize());
        int outputs = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++outputs; };
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        bool escaped = false;
        bool produced = false;
        try {
            produced = runtime.process(RuntimeInput{}, callbacks, &failed, &code);
        } catch (...) {
            escaped = true;
        }
        CHECK(!escaped && produced);
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(outputs == 1);
        CHECK(threadLogAttempts.load() == 1);
        runtime.release();
        cleanupDir(dir);
    }
}

void parameterSnapshotAndConcurrency() {
    if (!fixturesUsable("parameterSnapshotAndConcurrency")) return;
    const std::string& lib = fixtureBuild().libPath;

    Runtime runtime;
    const std::vector<RuntimeParameterSpec> specs = {{"Gain", 0.0, 100.0, 2.0, 0}};
    CHECK(loadOk(runtime, lib, "process_param_pixel", specs));
    CHECK(runtime.initialize());

    unsigned char pixel = 0;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
        if (frame.image && frame.image->data()) pixel = frame.image->data()[0];
    };

    runtime.setParameter(0, 65.0);
    CHECK(runtime.process(RuntimeInput{}, callbacks));
    CHECK(pixel == 65U);

    // A set from inside the synchronous callback (same thread, during
    // process) applies to the runtime immediately but only the next
    // invocation's snapshot.
    RuntimeProcessCallbacks nested;
    nested.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
        if (frame.image && frame.image->data()) pixel = frame.image->data()[0];
        runtime.setParameter(0, 66.0);
    };
    CHECK(runtime.process(RuntimeInput{}, nested));
    CHECK(pixel == 65U);
    CHECK(runtime.getParameter(0) == 66.0);
    CHECK(runtime.process(RuntimeInput{}, callbacks));
    CHECK(pixel == 66U);

    // Hammering set/get from another thread while processing never
    // corrupts a snapshot: every pixel is one of the written values.
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        double value = 70.0;
        while (!stop.load()) {
            runtime.setParameter(0, value);
            (void)runtime.getParameter(0);
            value = value == 70.0 ? 71.0 : 70.0;
        }
    });
    bool sawUnknown = false;
    for (int i = 0; i < 40; ++i) {
        if (!runtime.process(RuntimeInput{}, callbacks)) sawUnknown = true;
        if (pixel != 66U && pixel != 70U && pixel != 71U) sawUnknown = true;
    }
    stop.store(true);
    writer.join();
    CHECK(!sawUnknown);
    runtime.release();
}

void independentOutputStaysWithItsRuntime(const std::string& lib, const std::string& innerLib) {
    int outerOutputs = 0;
    int independentOutputs = 0;
    bool innerInitialized = false;
    Runtime outer;
    Runtime inner;
    CHECK(loadOk(outer, lib, "process_valid_output"));
    CHECK(loadOk(inner, innerLib, "process_valid_output"));
    CHECK(outer.initialize());

    inner.setOutputConsumer([&](RuntimeOutput&& output) {
        CHECK(output.destination.isUnassignedAnonymous());
        CHECK(output.frame.image && output.frame.image->isValid());
        ++independentOutputs;
    });
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination& destination, RuntimeFrame&& frame) {
        CHECK(destination.isUnassignedAnonymous());
        CHECK(frame.image && frame.image->isValid());
        // The fixture emits one output during initialize(). It belongs
        // to inner, even on the thread currently processing outer.
        if (++outerOutputs == 1) innerInitialized = inner.initialize();
    };

    bool failed = true;
    ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
    CHECK(outer.process(RuntimeInput{}, callbacks, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(innerInitialized && inner.isLoaded());
    CHECK(outerOutputs == 1);
    CHECK(independentOutputs == 1);
}

void nestedOutputScopeRestored() {
    if (!fixturesUsable("nestedOutputScopeRestored")) return;
    const std::string& lib = fixtureBuild().libPath;
    const fs::path dir = fixtureBuild().dir;
    const std::string innerLib = copyLibrary(lib, dir / "inner_fixture_copy.dylib");
    independentOutputStaysWithItsRuntime(lib, innerLib);

    for (const bool outerRejects : {false, true}) {
        Runtime outer;
        Runtime inner;
        std::vector<std::string> outerLogs;
        std::vector<std::string> innerLogs;
        outer.setLogCallback([&](const std::string& message, bool) { outerLogs.push_back(message); });
        inner.setLogCallback([&](const std::string& message, bool) { innerLogs.push_back(message); });

        const char* outerSymbol = outerRejects ? "process_invalid_output" : "process_two_outputs";
        const char* innerSymbol = outerRejects ? "process_valid_output" : "process_invalid_output";
        CHECK(loadOk(outer, lib, outerSymbol));
        CHECK(loadOk(inner, innerLib, innerSymbol));
        CHECK(outer.initialize());
        CHECK(inner.initialize());

        int innerDelivered = 0;
        RuntimeProcessCallbacks innerCallbacks;
        innerCallbacks.frameViewOutput = [&](const OutputDestination& destination, const RuntimeFrameView& frame, const RuntimeFrameMetadataOutputViewV1*) {
            if (!destination.isUnassignedAnonymous() || frame.image.width != 2 || frame.image.stride != 2) {
                return false;
            }
            ++innerDelivered;
            return true;
        };

        int outerDelivered = 0;
        bool innerPublished = false;
        bool innerFailed = false;
        RuntimeProcessCallbacks outerCallbacks;
        outerCallbacks.frameOutput = [&](const OutputDestination& destination, RuntimeFrame&& frame) {
            CHECK(destination.isUnassignedAnonymous());
            CHECK(frame.image && frame.image->isValid());
            if (++outerDelivered == 1) {
                innerPublished = inner.process(RuntimeInput{}, innerCallbacks, &innerFailed);
            }
        };

        bool outerFailed = false;
        CHECK(outer.process(RuntimeInput{}, outerCallbacks, &outerFailed) == !outerRejects);
        CHECK(outerFailed == outerRejects);
        CHECK(outerDelivered == (outerRejects ? 1 : 2));
        CHECK(innerPublished == outerRejects);
        CHECK(innerFailed == !outerRejects);
        CHECK(innerDelivered == 1);
        const std::string diagnostic = "rejected an invalid frame payload";
        CHECK(logContains(outerLogs, diagnostic) == outerRejects);
        CHECK(logContains(innerLogs, diagnostic) == !outerRejects);
        outer.release();
        inner.release();
    }
}

void unicodePathAndDependency() {
    if (!fixturesUsable("unicodePathAndDependency")) return;
    const FixtureBuild& build = fixtureBuild();
    if (build.depMainPath.empty()) {
        std::fprintf(stderr, "skip unicodePathAndDependency: %s\n", build.depReason.c_str());
        return;
    }
    // Every fixture library already lives under the Korean/emoji/space
    // unicodeTempDir; the dependency test additionally passes a Korean
    // dependency directory and requires the loader to register it.
    Runtime runtime;
    CHECK(loadOk(runtime, build.depMainPath, "process_dep_value", {}, {build.depDirUtf8}));
    CHECK(runtime.initialize());
    unsigned char pixel = 0;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
        if (frame.image && frame.image->data()) pixel = frame.image->data()[0];
    };
    CHECK(runtime.process(RuntimeInput{}, callbacks));
    CHECK(pixel == 41U);

    // The dependency directory was prepended to PATH by the loader (in
    // canonical spelling; on Windows the temporary directory may be an
    // 8.3 short path such as RUNNER~1, so compare canonical forms). On
    // Windows read the wide environment: the narrow one goes through the
    // ANSI code page, which cannot hold every character of the directory.
#if defined(_WIN32)
    std::wstring widePath(32767, L'\0');
    const DWORD pathLength = GetEnvironmentVariableW(L"PATH", widePath.data(),
                                                     static_cast<DWORD>(widePath.size()));
    CHECK(pathLength > 0U && pathLength < widePath.size());
    widePath.resize(pathLength < widePath.size() ? pathLength : 0U);
    const std::string pathEnv = utf8Path(fs::path(widePath));
#else
    const char* pathValue = std::getenv("PATH");
    CHECK(pathValue != nullptr);
    const std::string pathEnv = pathValue ? pathValue : "";
#endif
    {
        std::error_code ec;
        const fs::path canonicalDep = fs::canonical(pathFromUtf8(build.depDirUtf8), ec);
        const std::string expectedDir = ec ? build.depDirUtf8 : utf8Path(canonicalDep);
        CHECK(pathEnv.find(build.depDirUtf8) != std::string::npos ||
              pathEnv.find(expectedDir) != std::string::npos);
    }
    runtime.release();
}

// ---------------------------------------------------------------------------
// Generated-script cases (real BE buildScript libraries).
// ---------------------------------------------------------------------------

const char* kPublishScript = R"SCRIPT(
#include <stdexcept>
int mode = 0; // @interactive-range(0, 3)
int frames = 0;
@init
cout << "init ran" << endl;
@endinit
++frames;
if (mode == 2) return;
const Frame frame = get();
const PointCloud& cloud = frame.pointCloud();
if (!cloud.isValid() || cloud.count() != 2 || cloud.rgbByteCount() != 6) {
    throw std::runtime_error("point cloud input mismatch");
}
if (mode == 3) {
    show(cloud, "named");
    return;
}
show(cloud);
if (mode == 1) throw std::runtime_error("boom after show");
@release
cout << "release ran after " << frames << " frames" << endl;
@endrelease
)SCRIPT";

void generatedPublishOnlyCompleted() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-publish", kPublishScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName, specsOf(kPublishScript)));
    CHECK(runtime.parameterSpecs().size() == 1U);
    CHECK(runtime.getParameter(0) == 0.0);

    std::vector<OutputDestination> destinations;
    std::vector<RuntimeFrame> outputs;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination& destination, RuntimeFrame&& frame) {
        destinations.push_back(destination);
        outputs.push_back(std::move(frame));
    };

    const std::vector<float> xyz = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F};
    const std::vector<unsigned char> rgb = {10U, 20U, 30U, 40U, 50U, 60U};
    RuntimeInput input;
    input.pointCloud.xyz = xyz.data();
    input.pointCloud.pointCount = 2;
    input.pointCloud.rgb = rgb.data();
    input.pointCloud.rgbByteCount = static_cast<std::int32_t>(rgb.size());

    const auto invoke = [&](double mode, bool* failed, ProcessFailureCode* code) {
        runtime.setParameter(0, mode);
        destinations.clear();
        outputs.clear();
        logs.clear();
        return runtime.process(input, callbacks, failed, code);
    };

    CHECK(runtime.initialize());
    CHECK(logContains(logs, "init ran"));
    CHECK(runtime.isLoaded());

    bool failed = true;
    ProcessFailureCode code = ProcessFailureCode::OutputRefused;
    // Point-cloud input reaches the script with the shared view layout intact.
    CHECK(invoke(0.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(outputs.size() == 1U);
    CHECK(destinations.front().isUnassignedAnonymous());
    CHECK(outputs.front().pointCloud.has_value());
    if (outputs.front().pointCloud) {
        CHECK(outputs.front().pointCloud->xyz.toVector() == xyz);
        CHECK(outputs.front().pointCloud->rgb.toVector() == rgb);
    }

    // An exception after show() fails the whole invocation (RuntimeFailed)
    // and reports what() through the log callback; the synchronous output
    // was delivered but must be discarded by the consumer.
    CHECK(!invoke(1.0, &failed, &code));
    CHECK(failed && code == ProcessFailureCode::RuntimeFailed);
    CHECK(logContains(logs, "Script exception: boom after show"));

    // An early `return;` completes without output and without failure.
    CHECK(!invoke(2.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(outputs.empty());
    CHECK(logs.empty());

    CHECK(invoke(3.0, &failed, &code));
    CHECK(destinations.size() == 1U);
    if (destinations.size() == 1U) {
        CHECK(destinations.front() == *OutputDestination::namedTab("named"));
    }

    logs.clear();
    runtime.release();
    CHECK(logContains(logs, "release ran after 4 frames"));
    cleanupDir(dir);
}

void generatedReloadPreservesOnlyValidParameters() {
    const std::string body = R"SCRIPT(
auto image = get().image().clone();
image.mutableAt(0, 0) = static_cast<unsigned char>(level);
image.mutableAt(0, 1) = static_cast<unsigned char>(other);
show(image);
)SCRIPT";
    const std::string before = "int level = 1; // @interactive-range(0, 10)\n"
                               "int other = 1; // @interactive-range(0, 10)\n" + body;
    const std::string after = "int level = 2; // @interactive-range(0, 4)\n"
                              "int other = 2; // @interactive-range(0, 4)\n" + body;
    fs::path oldDir, newDir;
    const auto oldLibrary = buildGenerated("runtime-before-reload", before, &oldDir);
    const auto newLibrary = buildGenerated("runtime-after-reload", after, &newDir);
    if (oldLibrary && newLibrary) {
        Runtime runtime;
        CHECK(loadOk(runtime, *oldLibrary, kProcessSymbolName, specsOf(before)));
        CHECK(runtime.initialize());
        runtime.setParameter(0, 8);
        runtime.setParameter(1, 3);
        CHECK(loadOk(runtime, *newLibrary, kProcessSymbolName, specsOf(after)));
        CHECK(runtime.initialize());
        CHECK(runtime.getParameter(0) == 2);
        CHECK(runtime.getParameter(1) == 3);
        std::array<unsigned char, 2> samples{};
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            const auto* image = frame.image ? &*frame.image
                : !frame.images.empty() ? &frame.images.front().image : nullptr;
            if (image && image->isValid()) {
                std::copy_n(image->data(), samples.size(), samples.begin());
            }
        };
        const unsigned char original[] = {1U, 1U};
        RuntimeInput input;
        input.imageData = original;
        input.width = 2;
        input.height = 1;
        input.channels = 1;
        input.stride = 2;
        input.pixelFormat = 1;
        input.bitsPerPixel = 8;
        CHECK(runtime.process(input, callbacks));
        CHECK(samples[0] == 2);
        CHECK(samples[1] == 3);
        runtime.release();
    }
    if (!oldDir.empty()) cleanupDir(oldDir);
    if (!newDir.empty()) cleanupDir(newDir);
}

const char* kEchoScript = R"SCRIPT(
#include <stdexcept>
int mode = 0; // @interactive-range(0, 3)
auto frame = get();
if (mode == 0) {
    const Image& image = frame.image();
    if (!image.isValid()) throw std::runtime_error("image input invalid");
    show(image.clone());
} else if (mode == 1) {
    const Range& range = frame.range();
    if (!range.isValid()) throw std::runtime_error("range input invalid");
    show(range.clone());
} else if (mode == 2) {
    const PointCloud& cloud = frame.pointCloud();
    if (!cloud.isValid()) throw std::runtime_error("point cloud input invalid");
    show(cloud.clone());
} else {
    if (frame.imageCount() < 2) throw std::runtime_error("second image missing");
    const Image& image = frame.image(1);
    if (!image.isValid()) throw std::runtime_error("second image invalid");
    show(image.clone());
}
)SCRIPT";

void generatedEchoInputs() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-echo", kEchoScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName, specsOf(kEchoScript)));
    CHECK(runtime.initialize());

    std::vector<RuntimeFrame> outputs;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
    const RuntimeInput* currentInput = nullptr;
    const auto invoke = [&](double mode) {
        runtime.setParameter(0, mode);
        outputs.clear();
        logs.clear();
        return runtime.process(*currentInput, callbacks);
    };

    // Image input echo.
    const unsigned char pixels[] = {9U, 8U, 7U, 6U};
    RuntimeInput imageInput;
    imageInput.imageData = pixels;
    imageInput.width = 2;
    imageInput.height = 2;
    imageInput.channels = 1;
    imageInput.stride = 2;
    imageInput.pixelFormat = 1;
    imageInput.bitsPerPixel = 8;

    // Range input echo.
    const float z[] = {5.0F, 6.0F};
    const unsigned char mask[] = {1U, 0U};
    RuntimeInput rangeInput;
    rangeInput.range.width = 2;
    rangeInput.range.height = 1;
    rangeInput.range.zValues = z;
    rangeInput.range.validMask = mask;

    // Point-cloud input echo.
    const float xyz[] = {1.0F, 2.0F, 3.0F};
    RuntimeInput cloudInput;
    cloudInput.pointCloud.xyz = xyz;
    cloudInput.pointCloud.pointCount = 1;

    // Multi-image resource views; the script shows the second one.
    const unsigned char first[] = {31U};
    const unsigned char second[] = {32U, 33U};
    RuntimeInput multiInput;
    {
        RuntimeImageResourceView view{};
        view.data = first;
        view.width = 1;
        view.height = 1;
        view.channels = 1;
        view.stride = 1;
        view.pixelFormat = 1;
        view.bitsPerPixel = 8;
        view.id = "first-image";
        multiInput.images.push_back(view);
        view.data = second;
        view.width = 2;
        view.height = 1;
        view.stride = 2;
        view.id = "second-image";
        multiInput.images.push_back(view);
    }

    currentInput = &imageInput;
    CHECK(invoke(0.0));
    CHECK(outputs.size() == 1U);
    if (outputs.size() == 1U && !outputs[0].images.empty()) {
        // A resource image shows as a one-image frame (images[0]).
        const RuntimeImageResource& shown = outputs[0].images[0];
        CHECK(shown.descriptor.id == "image");
        CHECK(shown.image.width == 2 && shown.image.height == 2);
        CHECK(shown.image.data()[0] == 9U && shown.image.data()[3] == 6U);
    } else {
        CHECK(outputs.size() == 1U && outputs[0].image.has_value());
    }

    currentInput = &rangeInput;
    CHECK(invoke(1.0));
    CHECK(outputs.size() == 1U);
    if (outputs.size() == 1U && outputs[0].range) {
        CHECK(outputs[0].range->zValues.toVector() == std::vector<float>({5.0F, 6.0F}));
        CHECK(outputs[0].range->validMask.toVector() == std::vector<unsigned char>({1U, 0U}));
    } else {
        CHECK(outputs.size() == 1U && outputs[0].range.has_value());
    }

    currentInput = &cloudInput;
    CHECK(invoke(2.0));
    CHECK(outputs.size() == 1U);
    if (outputs.size() == 1U && outputs[0].pointCloud) {
        CHECK(outputs[0].pointCloud->xyz.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F}));
    } else {
        CHECK(outputs.size() == 1U && outputs[0].pointCloud.has_value());
    }

    currentInput = &multiInput;
    CHECK(invoke(3.0));
    CHECK(outputs.size() == 1U);
    if (outputs.size() == 1U && !outputs[0].images.empty()) {
        const RuntimeImageResource& shown = outputs[0].images[0];
        CHECK(shown.descriptor.id == "image");  // clone() shows as a fresh resource
        CHECK(shown.image.width == 2 && shown.image.data()[0] == 32U);
    } else {
        CHECK(outputs.size() == 1U && outputs[0].image.has_value());
    }

    runtime.release();
    cleanupDir(dir);
}

void originalSourcesAreOptionalAndInvocationScoped() {
    const char* script = R"SCRIPT(
OriginalComponent previous;
OriginalAttribute priorAttribute;
@init
cout << "init-count=" << getOriginalComponents().size() << endl;
@endinit
auto sources = getOriginalComponents();
cout << "count=" << sources.size() << " previous=" << previous.isValid() << endl;
if (sources.size() == 1U) {
    auto component = sources[0];
    cout << component.id() << " layout=" << component.layoutBytes()
         << " parts=" << component.partCount() << " data=" << int(component.partData(0)[0])
         << "," << int(component.partData(1)[0]) << endl;
    const auto scale = component.attribute("Scan3dCoordinateScale[CoordinateC]");
    const auto invalid = component.attribute("Scan3dInvalidDataFlag[CoordinateC]");
    const auto counter = component.attribute("EncoderValue");
    const auto mode = component.attribute("Scan3dOutputMode");
    cout << "attributes=" << component.attributeCount() << " metadata="
         << (scale.real() == 0.125 && scale.unit() == "mm" && !scale.integer()
             && component.attribute("Scan3dCoordinateScale[CoordinateA]").real() == 0.0
             && invalid.boolean().has_value() && invalid.boolean() == false
             && !component.attribute("Unknown").boolean()
             && counter.integer() == -9007199254740993LL && mode.text() == "CalibratedC"
             && !component.attribute("Unknown").isValid()
             && component.attribute(0U).name() == scale.name()) << endl;
    priorAttribute = scale;
    previous = component;
}
cout << "prior-attr=" << priorAttribute.isValid() << endl;
show(Image::create(2, 1, ImagePixelFormat::Mono8));
@release
cout << "release-count=" << getOriginalComponents().size() << " previous=" << previous.isValid() << endl;
@endrelease
)SCRIPT";
    fs::path dir;
    const auto generated = buildGenerated("runtime-original-sources", script, &dir);
    if (!generated) return;
    Runtime runtime;
    std::string log;
    runtime.setLogCallback([&](const std::string& message, bool) { log += message; });
    CHECK(loadOk(runtime, *generated, kProcessSymbolName));
    CHECK(runtime.initialize());
    CHECK(log.find("init-count=0") != std::string::npos);
    const unsigned char layout[] = {0x01, 0x02, 0x03};
    const unsigned char first[] = {17, 18};
    const unsigned char second[] = {41, 42, 43};
    const RuntimeOriginalPartViewV1 parts[] = {{first, sizeof(first)}, {second, sizeof(second)}};
    using AttributeType = RuntimeOriginalAttributeTypeV1;
    const RuntimeOriginalAttributeViewV1 attributes[] = {
        {"Scan3dCoordinateScale[CoordinateC]", "mm", nullptr, 0, 0.125, sizeof("Scan3dCoordinateScale[CoordinateC]") - 1U, 2U, 0U, AttributeType::Real},
        {"Scan3dCoordinateScale[CoordinateA]", "mm", nullptr, 0, 0.0, sizeof("Scan3dCoordinateScale[CoordinateA]") - 1U, 2U, 0U, AttributeType::Real},
        {"Scan3dInvalidDataFlag[CoordinateC]", nullptr, nullptr, 0, 0.0, sizeof("Scan3dInvalidDataFlag[CoordinateC]") - 1U, 0U, 0U, AttributeType::Boolean},
        {"EncoderValue", nullptr, nullptr, -9007199254740993LL, 0.0, sizeof("EncoderValue") - 1U, 0U, 0U, AttributeType::Integer},
        {"Scan3dOutputMode", nullptr, "CalibratedC", 0, 0.0, sizeof("Scan3dOutputMode") - 1U, 0U, sizeof("CalibratedC") - 1U, AttributeType::Text},
    };
    const RuntimeOriginalComponentViewV1 component{"raw-0", layout, sizeof(layout), parts, 2U, attributes, 5U};
    const RuntimeOriginalInputViewV1 originals{&component, 1U};
    RuntimeInput typed;
    RuntimeProcessCallbacks callbacks;
    int shown = 0;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++shown; };
    CHECK(runtime.processWithSources(typed, originals, callbacks));
    CHECK(shown == 1 && log.find("count=1 previous=0") != std::string::npos);
    CHECK(log.find("raw-0 layout=3 parts=2 data=17,41") != std::string::npos);
    CHECK(log.find("attributes=5 metadata=1") != std::string::npos);
    CHECK(log.find("prior-attr=1") != std::string::npos);
    log.clear();
    CHECK(runtime.process(typed, callbacks));
    CHECK(shown == 2 && log.find("count=0 previous=0") != std::string::npos);
    CHECK(log.find("prior-attr=0") != std::string::npos);
    runtime.release();
    CHECK(log.find("release-count=0 previous=0") != std::string::npos);
    std::string reason;
    const char* old = R"FIXTURE(
#include "builder/script/runtime.hpp"
#include "builder/version.hpp"
#if defined(_WIN32)
#define OLD_EXPORT extern "C" __declspec(dllexport)
#else
#define OLD_EXPORT extern "C" __attribute__((visibility("default")))
#endif
using namespace builder::script;
OLD_EXPORT const char* builder_engine_version() { return "1.0.0"; }
OLD_EXPORT const char* builder_engine_build_identity() { return "1.0.0+old-fixture"; }
OLD_EXPORT std::int32_t initialize_script() { return 0; }
OLD_EXPORT std::int32_t release_script() { return 0; }
static int calls = 0;
OLD_EXPORT int old_calls() { return calls; }
OLD_EXPORT std::int32_t process_frame(const unsigned char*, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*, const RuntimeImageResourceView*,
    std::int32_t, const double*, std::int32_t) { ++calls; return 0; }
)FIXTURE";
    const auto legacyDir = dir / "legacy";
    const auto legacy = compileFixture(legacyDir, "old.cpp", old, {}, &reason);
    CHECK(legacy.has_value());
    if (legacy) {
        CHECK(loadOk(runtime, *legacy, kProcessSymbolName));
        CHECK(runtime.initialize());
        bool failed = true;
        CHECK(!runtime.processWithSources(typed, originals, callbacks, &failed));
        CHECK(!failed && fixtureCounter(*legacy, "old_calls") == 1);
        runtime.release();
    }
    cleanupDir(dir);
}

const char* kSignificantBitsScript = R"SCRIPT(
int mode = 0; // @interactive-range(0, 5)
auto frame = get();
const Image& input = frame.image();
cout << input.significantBits() << endl;
if (mode == 0) {
    show(frame);
} else if (mode == 1) {
    Image changed = input;
    changed.setSample(0, 0, 7);
    show(changed);
} else if (mode == 2) {
    Image assigned;
    assigned = input.clone();
    Image moved = std::move(assigned);
    show(moved);
} else if (mode == 3) {
    show(input.clone().setSignificantBits(14));
} else if (mode == 4) {
    show(Image::create(2, 1, ImagePixelFormat::Mono16));
} else {
    show(input.clone().setSignificantBits(33));
}
)SCRIPT";

/** The depth of a Mono12 image stored as Mono16 goes into the script and comes out with every form of the image. */
void significantBitsTravelThroughAScript() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-significant-bits", kSignificantBitsScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::string log;
    runtime.setLogCallback([&](const std::string& message, bool) { log += message; });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName, specsOf(kSignificantBitsScript)));
    CHECK(runtime.initialize());

    const std::uint16_t samples[] = {4095U, 100U};
    RuntimeInput input;
    RuntimeImageResourceView view{};
    view.data = reinterpret_cast<const unsigned char*>(samples);
    view.width = 2;
    view.height = 1;
    view.channels = 1;
    view.stride = 4;
    view.pixelFormat = 5; // ImagePixelFormat::Mono16
    view.bitsPerPixel = 16;
    view.id = "mono12";
    view.significantBits = 12;
    input.images.push_back(view);

    std::vector<std::int32_t> shown;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
        for (const auto& image : frame.images) shown.push_back(image.significantBits);
    };
    const auto invoke = [&](double mode) {
        runtime.setParameter(0, mode);
        shown.clear();
        log.clear();
        return runtime.process(input, callbacks);
    };
    const std::pair<double, std::int32_t> expected[] = {{0.0, 12}, {1.0, 12}, {2.0, 12}, {3.0, 14}, {4.0, 0}};
    for (const auto& [mode, bits] : expected) {
        CHECK(invoke(mode));
        CHECK(shown == std::vector<std::int32_t>({bits}));
        CHECK(log.find("12") != std::string::npos);
    }
    // More bits than any sample has refuses the output, as an invalid bit alignment does.
    CHECK(!invoke(5.0));
    CHECK(shown.empty());
    input.images.back().significantBits = -1;
    CHECK(!invoke(0.0));

    runtime.release();
    cleanupDir(dir);
}

const char* kWrapperSafetyScript = R"SCRIPT(
#include <stdexcept>
int mode = 0; // @interactive-range(0, 13)
if (mode == 0) {
    float xyz[6] = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F};
    unsigned char rgb[6] = {10U, 20U, 30U, 40U, 50U, 60U};
    PointCloud cloud(xyz, 2, rgb, 6);
    PointCloud cloned = cloud.clone();
    cout << "clonedValid=" << (cloned.isValid() ? 1 : 0) << " rgbBytes=" << cloned.rgbByteCount() << endl;
    show(cloned);
} else if (mode == 1) {
    unsigned char parent[16];
    for (int i = 0; i < 16; ++i) parent[i] = 0xEEU;
    parent[0] = 10U; parent[1] = 11U; parent[2] = 12U;
    parent[8] = 20U; parent[9] = 21U; parent[10] = 22U;
    Image image(parent, 3, 2, 1, 8, ImagePixelFormat::Mono8, 8);
    show(image);
} else if (mode == 2) {
    unsigned char parent[16];
    for (int i = 0; i < 16; ++i) parent[i] = 0xEEU;
    parent[0] = 10U; parent[1] = 11U; parent[2] = 12U;
    parent[8] = 20U; parent[9] = 21U; parent[10] = 22U;
    Image image(parent, 3, 2, 1, 8, ImagePixelFormat::Mono8, 8);
    Image cloned = image.clone();
    cout << "cloneValid=" << (cloned.isValid() ? 1 : 0) << endl;
    show(cloned);
} else if (mode == 3) {
    unsigned char parent[16];
    for (int i = 0; i < 16; ++i) parent[i] = 0xEEU;
    parent[0] = 10U; parent[1] = 11U; parent[2] = 12U;
    parent[8] = 20U; parent[9] = 21U; parent[10] = 22U;
    Image image(parent, 3, 2, 1, 8, ImagePixelFormat::Mono8, 8);
    image.mutableAt(0, 0) = 99U;
    show(image);
} else if (mode == 4) {
    float z[16];
    for (int i = 0; i < 16; ++i) z[i] = static_cast<float>(i + 1);
    float intensity[16];
    for (int i = 0; i < 16; ++i) intensity[i] = 777.0F;
    intensity[0] = 5.0F; intensity[1] = 6.0F; intensity[2] = 7.0F; intensity[3] = 8.0F;
    Range range(z, 4, 4);
    range.intensity() = RangeChannel(intensity, nullptr, 2, 2, LengthUnit::Mm, 1.0, 0.0);
    cout << "rangeValid=" << (range.isValid() ? 1 : 0) << endl;
    show(range);
} else if (mode == 5) {
    float z[16];
    for (int i = 0; i < 16; ++i) z[i] = static_cast<float>(i + 1);
    float intensity[16];
    for (int i = 0; i < 16; ++i) intensity[i] = 777.0F;
    intensity[0] = 5.0F; intensity[1] = 6.0F; intensity[2] = 7.0F; intensity[3] = 8.0F;
    Range range(z, 4, 4);
    range.intensity() = RangeChannel(intensity, nullptr, 2, 2, LengthUnit::Mm, 1.0, 0.0);
    Frame frame;
    Image image = Image::create(2, 1, ImagePixelFormat::Mono8);
    image.mutableAt(0, 0) = 42U;
    image.mutableAt(0, 1) = 43U;
    frame.setImage(image);
    frame.setRange(range);
    cout << "frameRangeValid=" << (frame.range().isValid() ? 1 : 0) << endl;
    show(frame);
} else if (mode == 6) {
    float z[4] = {1.0F, 2.0F, 3.0F, 4.0F};
    float intensity[4] = {5.0F, 6.0F, 7.0F, 8.0F};
    Range range(z, 2, 2);
    range.intensity() = RangeChannel(intensity, nullptr, 2, 2, LengthUnit::Mm, 1.0, 0.0);
    cout << "rangeValid=" << (range.isValid() ? 1 : 0) << endl;
    show(range);
} else if (mode == 7) {
    Frame frame;
    Image image = Image::create(2, 1, ImagePixelFormat::Mono8);
    image.mutableAt(0, 0) = 42U;
    image.mutableAt(0, 1) = 43U;
    frame.setImage(image);
    show(frame);
} else if (mode == 8) {
    unsigned char parent[16];
    for (int i = 0; i < 16; ++i) parent[i] = 0xEEU;
    parent[0] = 10U; parent[1] = 11U; parent[2] = 12U;
    parent[8] = 20U; parent[9] = 21U; parent[10] = 22U;
    Frame frame(parent, 3, 2, 1, 8, ImagePixelFormat::Mono8, 8);
    show(frame);
} else if (mode == 9) {
    unsigned char parent[32];
    for (int i = 0; i < 32; ++i) parent[i] = 0xEEU;
    for (int i = 0; i < 25; ++i) parent[i] = static_cast<unsigned char>(i);
    Image image(parent, 3, 2, 3, 16, ImagePixelFormat::RGB24, 8);
    show(image);
} else if (mode == 10) {
    unsigned char parent[16];
    for (int i = 0; i < 16; ++i) parent[i] = static_cast<unsigned char>(100 + i);
    Image image(parent, 3, 2, 1, 8, ImagePixelFormat::Unknown, 0);
    Image cloned = image.clone();
    bool complete = cloned.isValid() && cloned.data() != nullptr;
    if (complete) {
        for (int i = 0; i < 16; ++i) complete = complete && cloned.data()[i] == parent[i];
    }
    cout << "unknownCloneComplete=" << (complete ? 1 : 0) << endl;
    show(Image::create(1, 1, ImagePixelFormat::Mono8));
} else if (mode == 11) {
    const float z[4] = {1.0F, 2.0F, 3.0F, 4.0F};
    const auto range = [&](int xyMode) {
        return Range(z, 2, 2, LengthUnit::Mm, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                     nullptr, xyMode, 0.5, 0.25, 1.0, 0.0, 0.0, 0.0);
    };
    const Range pixels = range(0);
    const Range physical = range(1);
    cout << "pixelPitch=" << (pixels.dx() || pixels.dy() ? 1 : 0)
         << " physicalPitch=" << physical.dx().value_or(0.0) << "," << physical.dy().value_or(0.0) << endl;
    show(Image::create(1, 1, ImagePixelFormat::Mono8));
} else if (mode == 12) {
    // Two rows of three samples, 8 bytes apart; nothing is readable after the last sample.
    const auto add = [](Frame& frame, const char* id, ImagePacking packing, std::size_t rowBytes) {
        std::vector<unsigned char> source(8U + rowBytes);
        for (std::size_t i = 0; i < source.size(); ++i) source[i] = static_cast<unsigned char>(i + 1U);
        Image image(source.data(), 3, 2, 1, 8, ImagePixelFormat::Mono10);
        frame.addImage(id, image.setPacking(packing));
    };
    Frame frame;
    add(frame, "packed", ImagePacking::Packed, 4U);
    add(frame, "low", ImagePacking::LowBits, 6U);
    add(frame, "high", ImagePacking::HighBits, 6U);
    add(frame, "pairs", ImagePacking::PackedPairs, 5U);
    show(frame);
} else if (mode == 13) {
    // Codes 0x123, 0xABC and 0xF0F as cameras send them, in the smallest buffer.
    const auto reads = [](ImagePacking packing, std::vector<unsigned char> bytes) {
        Image image(bytes.data(), 3, 1, 1, static_cast<int>(bytes.size()), ImagePixelFormat::Mono12);
        image.setPacking(packing);
        return image.sampleAt(0, 0) == 0x123 && image.sampleAt(0, 1) == 0xABC && image.sampleAt(0, 2) == 0xF0F;
    };
    const bool layouts = reads(ImagePacking::Packed, {0x23, 0xC1, 0xAB, 0x0F, 0x0F})
        && reads(ImagePacking::LowBits, {0x23, 0x01, 0xBC, 0x0A, 0x0F, 0x0F})
        && reads(ImagePacking::HighBits, {0x30, 0x12, 0xC0, 0xAB, 0xF0, 0xF0})
        && reads(ImagePacking::PackedPairs, {0x12, 0xC3, 0xAB, 0xF0, 0x0F});
    // A written sample keeps its neighbors in every format and packing.
    bool written = true;
    int cases = 0;
    const std::pair<ImagePixelFormat, int> formats[] = {
        {ImagePixelFormat::Mono10, 10}, {ImagePixelFormat::Mono12, 12}, {ImagePixelFormat::Mono14, 14},
        {ImagePixelFormat::BayerRG10, 10}, {ImagePixelFormat::BayerGB12, 12}, {ImagePixelFormat::BayerBG14, 14},
        {ImagePixelFormat::BayerGR8, 8}, {ImagePixelFormat::BayerRG16, 16}};
    for (const auto& [format, bits] : formats)
        for (const ImagePacking packing : {ImagePacking::Packed, ImagePacking::LowBits, ImagePacking::HighBits, ImagePacking::PackedPairs}) {
            if (packing == ImagePacking::PackedPairs && bits == 14) continue;
            Image image = Image::create(5, 2, format, bits, 11);
            image.setPacking(packing);
            const int top = (1 << bits) - 1;
            for (const int first : {top, 1}) {
                const auto code = [&](int y, int x) { return (first + 37 * x + 101 * y) & top; };
                for (int y = 0; y < 2; ++y) for (int x : {4, 0, 3, 1, 2}) image.setSample(y, x, code(y, x));
                for (int y = 0; y < 2; ++y) for (int x = 0; x < 5; ++x) written = written && image.sampleAt(y, x) == code(y, x);
            }
            try { image.setSample(0, 0, top + 1); written = false; } catch (const std::out_of_range&) {}
            ++cases;
        }
    // A color pixel is not one number, and 14 bits do not come in pairs.
    int refused = 0;
    for (const ImagePixelFormat format : {ImagePixelFormat::RGB24, ImagePixelFormat::BiColorRGBG8, ImagePixelFormat::Mono14}) {
        Image image = Image::create(2, 1, format, 32, 8);
        try { image.setPacking(ImagePacking::PackedPairs).sampleAt(0, 0); } catch (const std::runtime_error&) { ++refused; }
    }
    // Bytes are components only in formats that say so, whatever number of bits the source reported.
    // The number of channels that a script passes does not change that either.
    const auto byteAccess = [](ImagePixelFormat format, ImagePacking packing, int reported, int channels) {
        unsigned char bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        Image image(bytes, 2, 1, channels, 8, format, reported);
        image.setPacking(packing);
        int allowed = 0;
        try { allowed += image.at(0, 1) == bytes[image.channels()]; } catch (const std::runtime_error&) {}
        try { image.mutableAt(0, 1) = 9; allowed += image.at(0, 1) == 9; } catch (const std::runtime_error&) {}
        return allowed;
    };
    bool bytesOnly = true;
    for (const int reported : {0, 8, 12, 16}) for (const int channels : {0, 1, 2, 4}) {
        for (const ImagePacking packing : {ImagePacking::Packed, ImagePacking::LowBits, ImagePacking::HighBits, ImagePacking::PackedPairs})
            for (const ImagePixelFormat format : {ImagePixelFormat::Mono12, ImagePixelFormat::BayerRG10})
                bytesOnly = bytesOnly && byteAccess(format, packing, reported, channels) == 0;
        for (const ImagePixelFormat format : {ImagePixelFormat::Mono16, ImagePixelFormat::Binary, ImagePixelFormat::YCbCr422_8})
            bytesOnly = bytesOnly && byteAccess(format, ImagePacking::Packed, reported, channels) == 0;
        for (const ImagePixelFormat format : {ImagePixelFormat::Mono8, ImagePixelFormat::BayerGB8, ImagePixelFormat::BGR24, ImagePixelFormat::BiColorRGBG8})
            bytesOnly = bytesOnly && byteAccess(format, ImagePacking::Packed, reported, channels) == 2;
    }
    // A row that is too short for its samples is refused, although the reported bits would fit.
    try { Image(std::vector<unsigned char>(8).data(), 4, 1, 1, 6, ImagePixelFormat::Mono12, 8).setPacking(ImagePacking::LowBits).clone(); bytesOnly = false; }
    catch (const std::runtime_error&) {}
    const std::pair<ImagePixelFormat, int> tooFewBits[] = {{ImagePixelFormat::Mono16, 8}, {ImagePixelFormat::Mono16, 9}, {ImagePixelFormat::Mono12, 10}};
    for (const auto& [format, bits] : tooFewBits)
        try { Image::create(1, 1, format, bits, 2); bytesOnly = false; } catch (const std::invalid_argument&) {}
    // No byte after the last pixel of a borrowed image is read; the copy has zeros there.
    unsigned char borrowed[8] = {1, 2, 0, 0, 3, 4, 5, 6};
    const Image binary = Image(borrowed, 16, 2, 1, 4, ImagePixelFormat::Binary).clone();
    bytesOnly = bytesOnly && binary.data()[5] == 4 && binary.data()[6] == 0 && binary.data()[7] == 0;
    // A script cannot reach past a row with a channel that the format does not have.
    for (const ImagePixelFormat format : {ImagePixelFormat::Mono8, ImagePixelFormat::Unknown}) {
        Image narrow(borrowed, 4, 2, 4, 4, format, 8);
        try { narrow.mutableAt(1, 3, 3) = 1; bytesOnly = false; } catch (const std::exception&) {}
    }
    cout << "layouts=" << layouts << " written=" << written << " cases=" << cases << " refused=" << refused << " bytesOnly=" << bytesOnly << endl;
    show(Image::create(1, 1, ImagePixelFormat::Mono8));
} else {
    const Frame frame = get();
    const Image& image = frame.image();
    if (!image.isValid()) throw std::runtime_error("borrowed image input invalid");
    show(image.clone());
}
)SCRIPT";

const char* kWrapperEndlScript = R"SCRIPT(
#include <sstream>
#include <stdexcept>
std::ostringstream stream;
stream << "a" << std::endl << "b";
std::ostringstream bare;
bare << "y" << endl;
std::ostringstream other;
other << "x";
endl(other);
std::endl(other);
cout << "ostr=[" << stream.str() << "]" << endl;
cout << "ostr2=[" << other.str() << "]" << endl;
cout << "bare=[" << bare.str() << "]" << endl;
cout << "log-line" << endl;
std::cout << "std-log" << std::endl;
cerr << "err-line" << endl;
if (stream.str() != "a\nb") throw std::runtime_error("ostream endl mismatch");
if (other.str() != "x\n\n") throw std::runtime_error("callable endl mismatch");
if (bare.str() != "y\n") throw std::runtime_error("bare endl mismatch");
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT";

void generatedWrapperPayloadSafety() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-wrapper-safety", kWrapperSafetyScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName, specsOf(kWrapperSafetyScript)));
    CHECK(runtime.initialize());

    std::vector<RuntimeFrame> outputs;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) { outputs.push_back(std::move(frame)); };
    const auto invoke = [&](double mode, bool* failed, ProcessFailureCode* code) {
        runtime.setParameter(0, mode);
        outputs.clear();
        logs.clear();
        return runtime.process(RuntimeInput{}, callbacks, failed, code);
    };
    const auto shownImage = [&]() -> const RuntimeImage* {
        if (outputs.size() != 1U) return nullptr;
        if (!outputs[0].images.empty()) return &outputs[0].images[0].image;
        return outputs[0].image ? &*outputs[0].image : nullptr;
    };
    const auto checkPaddedImage = [&](unsigned char firstPixel) {
        const RuntimeImage* image = shownImage();
        CHECK(image && image->isValid() && image->width == 3 && image->height == 2 && image->stride == 8);
        CHECK(image && image->size == 16U);
        if (image && image->size >= 16U && image->data()) {
            const unsigned char* data = image->data();
            CHECK(data[0] == firstPixel && data[1] == 11U && data[2] == 12U);
            CHECK(data[8] == 20U && data[9] == 21U && data[10] == 22U);
            // The readable extent ends at (height-1)*step + minRowBytes = 11;
            // published tail bytes must be zero, not the 0xEE sentinel that
            // follows the last row inside the test-owned parent allocation.
            CHECK(data[11] == 0U && data[12] == 0U && data[13] == 0U && data[14] == 0U && data[15] == 0U);
        }
    };

    bool failed = true;
    ProcessFailureCode code = ProcessFailureCode::OutputRefused;

    // Coloured PointCloud clone: valid, RGB preserved, and publishes.
    CHECK(invoke(0.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(logContains(logs, "clonedValid=1"));
    CHECK(logContains(logs, "rgbBytes=6"));
    CHECK(outputs.size() == 1U && outputs[0].pointCloud.has_value());
    if (outputs.size() == 1U && outputs[0].pointCloud) {
        CHECK(outputs[0].pointCloud->xyz.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F}));
        CHECK(outputs[0].pointCloud->rgb.toVector() == std::vector<unsigned char>({10U, 20U, 30U, 40U, 50U, 60U}));
    }

    // Padded borrowed image shown directly.
    CHECK(invoke(1.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    checkPaddedImage(10U);

    // Padded borrowed image through clone().
    CHECK(invoke(2.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(logContains(logs, "cloneValid=1"));
    checkPaddedImage(10U);

    // Padded borrowed image through mutableAt() detach.
    CHECK(invoke(3.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    checkPaddedImage(99U);

    // Mismatched intensity channel: range invalid, show(Range) refused.
    CHECK(!invoke(4.0, &failed, &code));
    CHECK(failed && code == ProcessFailureCode::OutputRefused);
    CHECK(outputs.empty());
    CHECK(logContains(logs, "rangeValid=0"));
    CHECK(logContains(logs, "show() rejected an invalid frame payload"));

    // Mismatched range inside a Frame: whole frame refused, not dropped.
    CHECK(!invoke(5.0, &failed, &code));
    CHECK(failed && code == ProcessFailureCode::OutputRefused);
    CHECK(outputs.empty());
    CHECK(logContains(logs, "frameRangeValid=0"));
    CHECK(logContains(logs, "show() rejected an invalid frame payload"));

    // Matching channels still publish.
    CHECK(invoke(6.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(logContains(logs, "rangeValid=1"));
    CHECK(outputs.size() == 1U && outputs[0].range.has_value());
    if (outputs.size() == 1U && outputs[0].range) {
        CHECK(outputs[0].range->zValues.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F}));
        CHECK(outputs[0].range->intensity.toVector() == std::vector<float>({5.0F, 6.0F, 7.0F, 8.0F}));
    }

    // A Frame with no range at all still publishes as before.
    CHECK(invoke(7.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(outputs.size() == 1U);
    if (outputs.size() == 1U) {
        const RuntimeImage* image = shownImage();
        CHECK(image && image->size == 2U && image->data()[0] == 42U && image->data()[1] == 43U);
    }

    // Padded borrowed image shown through a directly constructed Frame.
    CHECK(invoke(8.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    checkPaddedImage(10U);

    // RGB24 with per-channel bits=8: the format-default and channel row
    // sizes (9 bytes) keep the complete last row; only the bytes past the
    // readable extent (25..31) are zeroed.
    CHECK(invoke(9.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    {
        const RuntimeImage* image = shownImage();
        CHECK(image && image->isValid() && image->width == 3 && image->height == 2 && image->stride == 16);
        CHECK(image && image->size == 32U);
        if (image && image->size >= 32U && image->data()) {
            const unsigned char* data = image->data();
            bool complete = true;
            for (int i = 0; i < 25; ++i) complete = complete && data[i] == static_cast<unsigned char>(i);
            CHECK(complete);
            CHECK(data[25] == 0U && data[31] == 0U);
        }
    }

    // Unknown format with bits=0: the row size cannot be known, so clone
    // keeps the complete step*height data instead of guessing an extent.
    // (Checked in-script because the runtime refuses Unknown-format images.)
    CHECK(invoke(10.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(logContains(logs, "unknownCloneComplete=1"));

    // The scales of a pixel grid are no pitch.
    CHECK(invoke(11.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(logContains(logs, "pixelPitch=0 physicalPitch=0.5,0.25"));

    // The packing decides how much of the last row belongs to the image, and it reaches the output.
    CHECK(invoke(12.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(outputs.size() == 1U && outputs[0].images.size() == 4U);
    if (outputs.size() == 1U && outputs[0].images.size() == 4U) {
        const std::size_t rowBytes[] = {4U, 6U, 6U, 5U};
        for (std::size_t index = 0; index < 4U; ++index) {
            const RuntimeImageResource& resource = outputs[0].images[index];
            CHECK(resource.packing == static_cast<std::int32_t>(index));
            CHECK(resource.image.size == 16U && resource.image.data());
            if (resource.image.size != 16U || !resource.image.data()) continue;
            for (std::size_t i = 0; i < 16U; ++i) {
                const std::size_t end = 8U + rowBytes[index];
                CHECK(resource.image.data()[i] == (i < end ? i + 1U : 0U));
            }
        }
    }

    // Samples of 10, 12 and 14 bits are read and written where they lie.
    CHECK(invoke(13.0, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(logContains(logs, "layouts=1 written=1 cases=30 refused=3 bytesOnly=1"));

    // BorrowedInput memory is guaranteed to span step*height, so cloning it
    // keeps the last row's padding bytes as the old full copy did.
    {
        unsigned char borrowed[16];
        for (int i = 0; i < 16; ++i) borrowed[i] = static_cast<unsigned char>(50 + i);
        RuntimeInput borrowedInput;
        borrowedInput.imageData = borrowed;
        borrowedInput.width = 3;
        borrowedInput.height = 2;
        borrowedInput.channels = 1;
        borrowedInput.stride = 8;
        borrowedInput.pixelFormat = 1;
        borrowedInput.bitsPerPixel = 8;
        runtime.setParameter(0, 14.0);
        outputs.clear();
        logs.clear();
        CHECK(runtime.process(borrowedInput, callbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        const RuntimeImage* image = shownImage();
        CHECK(image && image->isValid() && image->size == 16U);
        if (image && image->size >= 16U && image->data()) {
            const unsigned char* data = image->data();
            bool complete = true;
            for (int i = 0; i < 16; ++i) complete = complete && data[i] == static_cast<unsigned char>(50 + i);
            CHECK(complete);
        }
    }

    runtime.release();
    cleanupDir(dir);

    // std::endl into an ostringstream compiles and behaves alongside cout << endl.
    fs::path endlDir;
    const std::optional<std::string> endlLib = buildGenerated("runtime-wrapper-endl", kWrapperEndlScript, &endlDir);
    if (!endlLib) return;
    Runtime endlRuntime;
    std::vector<std::string> endlLogs;
    endlRuntime.setLogCallback([&](const std::string& message, bool) { endlLogs.push_back(message); });
    CHECK(loadOk(endlRuntime, *endlLib, kProcessSymbolName));
    CHECK(endlRuntime.initialize());
    int endlOutputs = 0;
    RuntimeProcessCallbacks endlCallbacks;
    endlCallbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++endlOutputs; };
    CHECK(endlRuntime.process(RuntimeInput{}, endlCallbacks));
    CHECK(endlOutputs == 1);
    CHECK(logContains(endlLogs, "ostr=[a\nb]"));
    CHECK(logContains(endlLogs, "ostr2=[x\n\n]"));
    CHECK(logContains(endlLogs, "bare=[y\n]"));
    CHECK(logContains(endlLogs, "log-line"));
    CHECK(logContains(endlLogs, "std-log"));
    CHECK(logContains(endlLogs, "err-line"));
    endlRuntime.release();
    cleanupDir(endlDir);
}

const char* kWrapperFlushScript = R"SCRIPT(
#include <iomanip>
#include <sstream>
std::ostringstream normal;
normal << "ordinary" << std::flush;
if (normal.str() != "ordinary") throw std::runtime_error("ostream flush changed");
std::cout << "first" << std::flush;
std::cerr << "error" << std::flush;
checkpoint("after-explicit-flush");
cout << std::flush;
cerr << std::flush;
cout << std::hex << 255 << std::flush;
cout << std::dec << std::setw(3) << 7 << std::flush;
cout << "endl" << endl;
cout << "member";
cout.flush();
cout << "tail";
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT";

void generatedWrapperFlush() {
    fs::path dir;
    const auto lib = buildGenerated("runtime-wrapper-flush", kWrapperFlushScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::pair<std::string, bool>> logs;
    runtime.setLogCallback([&](const std::string& message, bool isError) {
        logs.emplace_back(message, isError);
    });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName));
    CHECK(runtime.initialize());
    int outputs = 0;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++outputs; };
    CHECK(runtime.process(RuntimeInput{}, callbacks));
    CHECK(outputs == 1);
    // checkpoint logs immediately, so it is an ordering witness independent
    // of the Runtime's end-of-invocation flush and staged frame publication.
    CHECK(logs.size() == 8);
    if (logs.size() == 8) {
        CHECK(logs[0].first == "first" && !logs[0].second);
        CHECK(logs[1].first == "error" && logs[1].second);
        CHECK(logs[2].first.find("[checkpoint] after-explicit-flush:") == 0 && !logs[2].second);
        CHECK(logs[3].first == "ff" && !logs[3].second);
        CHECK(logs[4].first == "  7" && !logs[4].second);
        CHECK(logs[5].first == "endl" && !logs[5].second);
        CHECK(logs[6].first == "member" && !logs[6].second);
        CHECK(logs[7].first == "tail" && !logs[7].second);
    }
    runtime.release();
    cleanupDir(dir);
}

void generatedLiteralIncludes() {
    const char* scripts[] = {
        R"SCRIPT(
/* The next line is example text, not an include.
#include "not_there.hpp"
*/
#include <sstream>
std::ostringstream stream;
stream << "comment preserved";
cout << stream.str() << endl;
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT",
        R"SCRIPT(
const std::string text = R"example(first
#include "not_there.hpp"
  last
)example";
if (text != "first\n#include \"not_there.hpp\"\n  last\n") throw std::runtime_error("raw text differs");
cout << "raw include preserved" << endl;
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT",
        R"SCRIPT(
const std::string preamble = R"example(first
  second

third
)example";
@init
const std::string initialized = R"example(init
  body
)example";
@endinit
const std::string frame = R"example(frame
  body
)example";
if (preamble != "first\n  second\n\nthird\n"
    || initialized != "init\n  body\n" || frame != "frame\n  body\n")
    throw std::runtime_error("raw text differs");
cout << "raw indentation preserved" << endl;
show(Image::create(1, 1, ImagePixelFormat::Mono8));
@release
const std::string released = R"example(release
  body
)example";
if (released != "release\n  body\n") throw std::runtime_error("release raw text differs");
cout << "release preserved" << endl;
@endrelease
)SCRIPT",
        R"SCRIPT(
#include <iomanip> /* example:
#include "not_there.hpp"
*/
#include <sstream>
std::ostringstream value;
value << std::setw(3) << 7;
if (value.str() != "  7") throw std::runtime_error("header not available");
cout << "include trailing block comment preserved" << endl;
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT",
        R"SCRIPT(
#include <iomanip> // example: \
#include "not_there.hpp"
#include <sstream>
std::ostringstream value;
value << std::setw(3) << 7;
if (value.str() != "  7") throw std::runtime_error("header not available");
cout << "include spliced line comment preserved" << endl;
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT"
    };
    const char* expected[] = {"comment preserved", "raw include preserved", "raw indentation preserved",
                              "include trailing block comment preserved", "include spliced line comment preserved"};
    for (std::size_t i = 0; i < std::size(scripts); ++i) {
        fs::path dir;
        const auto lib = buildGenerated("runtime-literal-includes", scripts[i], &dir);
        if (!lib) continue;
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool isError) {
            CHECK(!isError);
            logs.push_back(message);
        });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName));
        CHECK(runtime.initialize());
        int outputs = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++outputs; };
        CHECK(runtime.process(RuntimeInput{}, callbacks));
        CHECK(outputs == 1);
        CHECK(logContains(logs, expected[i]));
        runtime.release();
        if (i == 2U) CHECK(logContains(logs, "release preserved"));
        cleanupDir(dir);
    }
}

const char* kThreadedLogScript = R"SCRIPT(
#include <thread>
#include <vector>
static int calls = 0;
++calls;
if (calls == 1) {
    const auto worker = [](int t) {
        for (int i = 0; i < 40; ++i) {
            cout << "t" << t << ":" << i << endl;
        }
        cerr << "e" << t << endl;
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back(worker, t);
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    std::thread tailWorker([] { cout << "worker-tail"; });
    tailWorker.join();
    cout << std::hex << 255 << endl;
    cout << 16 << endl;
    cout << "main-tail";
} else {
    cout << 255 << endl;
}
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT";

void generatedThreadedLogLines() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-threaded-log", kThreadedLogScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::mutex logMutex;
    std::vector<std::string> logs;
    std::vector<std::string> errorLogs;
    runtime.setLogCallback([&](const std::string& message, bool isError) {
        std::lock_guard<std::mutex> lock(logMutex);
        (isError ? errorLogs : logs).push_back(message);
    });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName));
    CHECK(runtime.initialize());

    int outputs = 0;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++outputs; };
    CHECK(runtime.process(RuntimeInput{}, callbacks));
    CHECK(outputs == 1);

    std::vector<std::string> threaded;
    std::vector<std::string> tails;
    bool sawHex = false;
    bool sawHexDigit = false;
    {
        std::lock_guard<std::mutex> lock(logMutex);
        for (const std::string& message : logs) {
            if (message.rfind("t", 0) == 0 && message.find(':') != std::string::npos) {
                threaded.push_back(message);
            } else if (message == "worker-tail" || message == "main-tail") {
                tails.push_back(message);
            } else if (message == "ff") {
                sawHex = true;
            } else if (message == "10") {
                sawHexDigit = true;
            } else {
                std::fprintf(stderr, "unexpected log message: '%s'\n", message.c_str());
                CHECK(false);
            }
        }
    }
    // Every thread line arrives whole: the received set equals the written
    // set exactly, with no merged or split fragments.
    std::vector<std::string> expected;
    for (int t = 0; t < 4; ++t) {
        for (int i = 0; i < 40; ++i) {
            expected.push_back("t" + std::to_string(t) + ":" + std::to_string(i));
        }
    }
    std::sort(threaded.begin(), threaded.end());
    std::sort(expected.begin(), expected.end());
    CHECK(threaded == expected);
    {
        std::lock_guard<std::mutex> lock(logMutex);
        std::vector<std::string> errors = errorLogs;
        std::sort(errors.begin(), errors.end());
        CHECK(errors == std::vector<std::string>({"e0", "e1", "e2", "e3"}));
    }
    // Text written without endl by a joined worker (and by the calling
    // thread) arrives at the end, each as its own message.
    std::sort(tails.begin(), tails.end());
    CHECK(tails == std::vector<std::string>({"main-tail", "worker-tail"}));
    // std::hex was set on the calling thread and persists within the call.
    CHECK(sawHex);
    CHECK(sawHexDigit);

    // ... and across invocations on the same calling thread.
    {
        std::lock_guard<std::mutex> lock(logMutex);
        logs.clear();
    }
    CHECK(runtime.process(RuntimeInput{}, callbacks));
    {
        std::lock_guard<std::mutex> lock(logMutex);
        CHECK(logs.size() == 1U && logs[0] == "ff");
    }
    runtime.release();
    cleanupDir(dir);
}

const char* kInitFailureScript = R"SCRIPT(
#include <stdexcept>
@init
throw std::runtime_error("init boom");
@endinit
show(Image::create(1, 1, ImagePixelFormat::Mono8));
)SCRIPT";

void generatedInitFailure() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-init-fail", kInitFailureScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName));
    CHECK(!runtime.initialize());
    CHECK(!runtime.isLoaded());
    CHECK(logContains(logs, "init boom"));
    bool failed = false;
    CHECK(!runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{}, &failed));
    CHECK(failed);
    runtime.release();
    cleanupDir(dir);
}

// The generated defaults equal what the compiler makes of the same literals.
const char* kLiteralDefaultsScript = R"SCRIPT(
double rounded = 16777217.0f; // @interactive
double tenth = 0.1f; // @interactive
double wide = 0.1L; // @interactive
float single = 0.1f; // @interactive
int whole = 16777217.0f; // @interactive
double wrapped = -5u; // @interactive
int wrappedInt = -5u; // @interactive
double plain = 16777217.0; // @interactive
@init
const double roundedLiteral = 16777217.0f;
const double tenthLiteral = 0.1f;
const double wideLiteral = 0.1L;
const float singleLiteral = 0.1f;
const int wholeLiteral = 16777217.0f;
const double wrappedLiteral = -5u;
const int wrappedIntLiteral = -5u;
const double plainLiteral = 16777217.0;
cout << "defaults " << (rounded == roundedLiteral) << (tenth == tenthLiteral) << (wide == wideLiteral)
     << (single == singleLiteral) << (whole == wholeLiteral) << (wrapped == wrappedLiteral)
     << (wrappedInt == wrappedIntLiteral) << (plain == plainLiteral) << endl;
@endinit
show(get().pointCloud());
)SCRIPT";

void generatedLiteralDefaultsMatchCompiler() {
    CHECK(parseParameters(kLiteralDefaultsScript).size() == 7U); // all but `wrapped`
    fs::path dir;
    const std::optional<std::string> lib =
        buildGenerated("runtime-literal-defaults", kLiteralDefaultsScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName));
    CHECK(runtime.initialize());
    if (!logContains(logs, "defaults 11111111")) {
        for (const std::string& log : logs) std::fprintf(stderr, "literal defaults: %s\n", log.c_str());
    }
    CHECK(logContains(logs, "defaults 11111111"));
    runtime.release();
    cleanupDir(dir);
}

// Each parameter variable has the type the script line declares, at the
// default and after a slider change, with and without a lifecycle.
const char* kParameterTypesBody = R"SCRIPT(
{
    static const auto kind = [](auto value) {
        return std::is_same_v<decltype(value), float> ? "float"
            : std::is_same_v<decltype(value), double> ? "double"
            : std::is_same_v<decltype(value), int> ? "int" : "bool";
    };
    cout << "types " << kind(single) << " " << kind(wide) << " " << kind(whole) << " " << kind(flag)
         << " default " << (single == 0.1f) << " changed " << (single == 0.3f) << endl;
}
)SCRIPT";

void generatedParameterTypesMatchDeclarations() {
    const std::string declarations =
        "#include <type_traits>\n"
        "float single = 0.1f; // @interactive\n"
        "double wide = 0.1; // @interactive\n"
        "int whole = 1; // @interactive\n"
        "bool flag = true; // @interactive\n";
    for (const bool lifecycle : {false, true}) {
        const std::string script =
            declarations + (lifecycle ? "@init\n@endinit\n" : "") + kParameterTypesBody;
        fs::path dir;
        const std::optional<std::string> lib =
            buildGenerated(lifecycle ? "runtime-types-lifecycle" : "runtime-types", script, &dir);
        if (!lib) return;
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, specsOf(script)));
        CHECK(runtime.initialize());
        runtime.setParameter(0, static_cast<double>(0.1f));
        runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{});
        CHECK(logContains(logs, "types float double int bool default 1 changed 0"));
        runtime.setParameter(0, 0.3);
        runtime.process(RuntimeInput{}, RuntimeProcessCallbacks{});
        CHECK(logContains(logs, "types float double int bool default 0 changed 1"));
        runtime.release();
        cleanupDir(dir);
    }
}

const char* kLifecycleSurvivesScript = R"SCRIPT(
#include <stdexcept>
int frames = 0;
@init
cout << "init ran" << endl;
@endinit
++frames;
if (frames == 1) throw std::runtime_error("first frame fails");
const Frame frame = get();
show(frame.pointCloud());
@release
cout << "release ran after " << frames << " frames" << endl;
@endrelease
)SCRIPT";

void generatedLifecycleSurvivesException() {
    fs::path dir;
    const std::optional<std::string> lib = buildGenerated("runtime-lifecycle", kLifecycleSurvivesScript, &dir);
    if (!lib) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName));
    CHECK(runtime.initialize());
    CHECK(logContains(logs, "init ran"));

    const float xyz[] = {1.0F, 2.0F, 3.0F};
    RuntimeInput input;
    input.pointCloud.xyz = xyz;
    input.pointCloud.pointCount = 1;

    int outputs = 0;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++outputs; };

    logs.clear();
    bool failed = false;
    ProcessFailureCode code = ProcessFailureCode::None;
    CHECK(!runtime.process(input, callbacks, &failed, &code));
    CHECK(failed && code == ProcessFailureCode::RuntimeFailed);
    CHECK(logContains(logs, "Script exception: first frame fails"));

    // The lifecycle survives the failed invocation and keeps processing.
    CHECK(runtime.process(input, callbacks));
    CHECK(outputs == 1);
    CHECK(runtime.isLoaded());

    logs.clear();
    runtime.release();
    CHECK(logContains(logs, "release ran after 2 frames"));
    cleanupDir(dir);
}

struct DirectGeometryOutputCapture {
    int legacyCalls = 0;
    int metadataCalls = 0;
    bool hasRangeGeometry = false;
    RuntimeRangeGeometryViewV1 geometry{};
    std::string geometryResourceId;
};

void directGeometryLogCallback(const char* message, int, void* userData) {
    if (auto* logs = static_cast<std::vector<std::string>*>(userData)) {
        logs->push_back(message ? message : "");
    }
}

void directGeometryLegacyCallback(
    const RuntimeOutputDestinationView*, const RuntimeFrameView*, std::uint64_t, void* userData) {
    ++static_cast<DirectGeometryOutputCapture*>(userData)->legacyCalls;
}

void directGeometryMetadataCallback(
    const RuntimeOutputDestinationView*, const RuntimeFrameView*,
    const RuntimeFrameMetadataOutputViewV1* metadata, std::uint64_t, void* userData) {
    auto* capture = static_cast<DirectGeometryOutputCapture*>(userData);
    ++capture->metadataCalls;
    if (metadata && metadata->rangeGeometry) {
        capture->hasRangeGeometry = true;
        capture->geometry = metadata->rangeGeometry->geometry;
        if (metadata->rangeGeometry->resourceId) {
            capture->geometryResourceId.assign(metadata->rangeGeometry->resourceId,
                                               metadata->rangeGeometry->resourceIdBytes);
        }
    }
}

const char* kRangeGeometryRouteScript = R"SCRIPT(
#include <cstdio>
int publish = 0; // @interactive-range(0, 3)
auto printNumber = [](double value) {
    char text[64];
    std::snprintf(text, sizeof(text), "%.17g", value);
    cout << text;
};
cout << "user-code-ran" << endl;
auto frame = get();
const Range& input = frame.range();
if (!input.isValid()) throw std::runtime_error("range input invalid");
cout << "type=" << input.xyCoordinateMode() << "," << static_cast<int>(input.nativeUnit()) << endl;
cout << "z="; printNumber(input.zScale()); cout << ","; printNumber(input.zOffset()); cout << endl;
const auto geometry = input.geometry();
if (geometry) {
    cout << "geometry=" << static_cast<int>(geometry->xyCoordinateMode) << ","
         << static_cast<int>(geometry->lengthUnit) << ",";
    printNumber(geometry->xScale); cout << ",";
    printNumber(geometry->yScale); cout << ",";
    printNumber(geometry->xOffset); cout << ",";
    printNumber(geometry->yOffset); cout << ",";
    printNumber(geometry->xRowStep); cout << ",";
    printNumber(geometry->yColumnStep); cout << endl;
} else {
    cout << "geometry=none" << endl;
}
const auto point = input.preciseNativeXY(1, 1);
if (point) {
    cout << "point="; printNumber((*point)[0]); cout << ","; printNumber((*point)[1]); cout << endl;
} else {
    cout << "point=none" << endl;
}
if (publish == 0) {
    show(input);
} else if (publish == 1) {
    show(frame);
} else if (publish == 2) {
    show(frame.range());
} else {
    show(frame);
    show(frame.range());
    show(frame.range(), "NamedRange");
    show(frame, "NamedFrame");
}
)SCRIPT";

void rangeGeometryScriptRoute() {
    fs::path dir;
    const std::optional<std::string> lib =
        buildGenerated("runtime-range-geometry-route", kRangeGeometryRouteScript, &dir);
    if (!lib) return;
    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *lib, kProcessSymbolName, specsOf(kRangeGeometryRouteScript)));
    CHECK(runtime.initialize());

    static const float inputZ[] = {1.5F, -2.25F, 0.0F, 4.0F};
    static const unsigned char inputMask[] = {1U, 1U, 0U, 1U};
    static const float inputX[] = {10.0F, 12.0F, 10.0F, 12.5F};
    static const float inputY[] = {20.0F, 20.0F, 23.0F, 23.5F};

    const auto makeInput = [](const RuntimeRangeGeometryViewV1& geometry, const bool withGeometry) {
        RuntimeInput input;
        input.range.width = 2;
        input.range.height = 2;
        input.range.zValues = inputZ;
        input.range.validMask = inputMask;
        input.range.resourceId = "range.calibrated";
        applyRangeGeometry(input.range, geometry);
        input.range.zScale = 2.0;
        input.range.zOffset = 0.5;
        if (geometry.xyCoordinateMode == RuntimeRangeGeometryModeV1::ExplicitXY) {
            input.range.xValues = inputX;
            input.range.yValues = inputY;
        }
        if (withGeometry) input.rangeGeometry = geometry;
        return input;
    };

    std::vector<RuntimeFrame> outputs;
    std::vector<OutputDestination> destinations;
    RuntimeProcessCallbacks callbacks;
    callbacks.frameOutput = [&](const OutputDestination& destination, RuntimeFrame&& frame) {
        destinations.push_back(destination);
        outputs.push_back(std::move(frame));
    };

    const auto invoke = [&](const RuntimeInput& input, const double publish) {
        runtime.setParameter(0, publish);
        logs.clear();
        outputs.clear();
        destinations.clear();
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        const bool published = runtime.process(input, callbacks, &failed, &code);
        CHECK(published);
        CHECK(!failed);
        CHECK(code == ProcessFailureCode::None);
    };
    const auto checkLoggedGeometry = [&](const RuntimeRangeGeometryViewV1& expected) {
        const auto fields = logFields(logs, "geometry=");
        CHECK(fields && fields->size() == 8U);
        if (fields && fields->size() == 8U) {
            CHECK(std::stoi((*fields)[0]) == static_cast<int>(expected.xyCoordinateMode));
            CHECK(std::stoi((*fields)[1]) == static_cast<int>(expected.lengthUnit));
            CHECK(parseLoggedDouble((*fields)[2]) == expected.xScale);
            CHECK(parseLoggedDouble((*fields)[3]) == expected.yScale);
            CHECK(parseLoggedDouble((*fields)[4]) == expected.xOffset);
            CHECK(parseLoggedDouble((*fields)[5]) == expected.yOffset);
            CHECK(parseLoggedDouble((*fields)[6]) == expected.xRowStep);
            CHECK(parseLoggedDouble((*fields)[7]) == expected.yColumnStep);
        }
    };
    const auto checkLoggedType = [&](const int mode, const int unit) {
        const auto fields = logFields(logs, "type=");
        CHECK(fields && fields->size() == 2U);
        if (fields && fields->size() == 2U) {
            CHECK(std::stoi((*fields)[0]) == mode);
            CHECK(std::stoi((*fields)[1]) == unit);
        }
    };
    const auto checkLoggedZ = [&](const double scale, const double offset) {
        const auto fields = logFields(logs, "z=");
        CHECK(fields && fields->size() == 2U);
        if (fields && fields->size() == 2U) {
            CHECK(parseLoggedDouble((*fields)[0]) == scale);
            CHECK(parseLoggedDouble((*fields)[1]) == offset);
        }
    };

    const RuntimeRangeGeometryViewV1 affineMicrometers{
        RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Micrometer,
        -2.0, 3.0, 1.0e9 + 0.125, -1.0e9 - 0.25, 0.5, -0.75};

    // (a) Affine micrometers with a large origin and non-zero cross terms.
    {
        const RuntimeInput input = makeInput(affineMicrometers, true);
        invoke(input, 0.0);
        CHECK(outputs.size() == 1U);
        checkLoggedType(3, 1);
        checkLoggedZ(2.0, 0.5);
        checkLoggedGeometry(affineMicrometers);
        const auto point = logFields(logs, "point=");
        CHECK(point && point->size() == 2U);
        if (point && point->size() == 2U) {
            CHECK(parseLoggedDouble((*point)[0]) == 999999998.625);
            CHECK(parseLoggedDouble((*point)[1]) == -999999998.0);
        }
        CHECK(outputs.size() == 1U && outputs[0].range.has_value());
        if (outputs.size() == 1U && outputs[0].range.has_value()) {
            const RuntimeRange& range = *outputs[0].range;
            CHECK(range.resourceId == "range");
            CHECK(range.xyCoordinateMode == 3);
            CHECK(range.lengthUnit == RuntimeLengthUnit::Micrometer);
            CHECK(range.xScale == affineMicrometers.xScale);
            CHECK(range.yScale == affineMicrometers.yScale);
            CHECK(range.xOffset == affineMicrometers.xOffset);
            CHECK(range.yOffset == affineMicrometers.yOffset);
            CHECK(range.zScale == 2.0);
            CHECK(range.zOffset == 0.5);
            CHECK(range.zValues.toVector() == std::vector<float>({1.5F, -2.25F, 0.0F, 4.0F}));
            CHECK(range.validMask.toVector() == std::vector<unsigned char>({1U, 1U, 0U, 1U}));
            CHECK(range.xValues.empty() && range.yValues.empty());
            CHECK(range.geometry.has_value());
            if (range.geometry) CHECK(sameRangeGeometry(*range.geometry, affineMicrometers));
        }
    }

    // (b) Unspecified stays Unspecified in both directions.
    {
        const RuntimeRangeGeometryViewV1 unspecified{
            RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Unspecified,
            0.5, -1.25, 10.0, -20.0, 1.5, -0.25};
        const RuntimeInput input = makeInput(unspecified, true);
        invoke(input, 0.0);
        CHECK(outputs.size() == 1U);
        checkLoggedType(3, 3);
        checkLoggedGeometry(unspecified);
        const auto point = logFields(logs, "point=");
        CHECK(point && point->size() == 2U);
        if (point && point->size() == 2U) {
            CHECK(parseLoggedDouble((*point)[0]) == 12.0);
            CHECK(parseLoggedDouble((*point)[1]) == -21.5);
        }
        CHECK(outputs.size() == 1U && outputs[0].range.has_value());
        if (outputs.size() == 1U && outputs[0].range.has_value()) {
            const RuntimeRange& range = *outputs[0].range;
            CHECK(range.lengthUnit == RuntimeLengthUnit::Unspecified);
            CHECK(range.xyCoordinateMode == 3);
            CHECK(range.geometry.has_value());
            if (range.geometry) CHECK(sameRangeGeometry(*range.geometry, unspecified));
        }
    }

    // (c) Frame, show(Range) and named outputs each carry the companion with their own ID.
    {
        const RuntimeInput input = makeInput(affineMicrometers, true);
        invoke(input, 3.0);
        CHECK(outputs.size() == 4U);
        CHECK(destinations.size() == 4U);
        if (outputs.size() == 4U && destinations.size() == 4U) {
            CHECK(destinations[0].isUnassignedAnonymous());
            CHECK(destinations[1].isUnassignedAnonymous());
            CHECK(destinations[2] == *OutputDestination::namedTab("NamedRange"));
            CHECK(destinations[3] == *OutputDestination::namedTab("NamedFrame"));
            const char* expectedIds[] = {"range.calibrated", "range", "range", "range.calibrated"};
            for (std::size_t index = 0; index < 4U; ++index) {
                CHECK(outputs[index].range.has_value());
                if (!outputs[index].range.has_value()) continue;
                const RuntimeRange& range = *outputs[index].range;
                CHECK(range.resourceId == expectedIds[index]);
                CHECK(range.lengthUnit == RuntimeLengthUnit::Micrometer);
                CHECK(range.xyCoordinateMode == 3);
                CHECK(range.geometry.has_value());
                if (range.geometry) CHECK(sameRangeGeometry(*range.geometry, affineMicrometers));
            }
        }
    }

    // (d) Legacy modes still behave as before, with and without a companion.
    {
        const RuntimeRangeGeometryViewV1 pixelGrid{
            RuntimeRangeGeometryModeV1::PixelGrid, RuntimeRangeGeometryUnitV1::Millimeter,
            1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
        const RuntimeRangeGeometryViewV1 uniform{
            RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Micrometer,
            0.5, -0.25, 10.0, -20.0, 0.0, 0.0};
        const RuntimeRangeGeometryViewV1 explicitXy{
            RuntimeRangeGeometryModeV1::ExplicitXY, RuntimeRangeGeometryUnitV1::Nanometer,
            1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
        const auto runLegacyCase = [&](const RuntimeRangeGeometryViewV1& geometry, const bool withGeometry) {
            const RuntimeInput input = makeInput(geometry, withGeometry);
            invoke(input, 0.0);
            CHECK(outputs.size() == 1U);
            CHECK(destinations.size() == 1U);
            checkLoggedType(static_cast<int>(geometry.xyCoordinateMode), static_cast<int>(geometry.lengthUnit));
            checkLoggedZ(2.0, 0.5);
            CHECK(outputs.size() == 1U && outputs[0].range.has_value());
            if (outputs.size() != 1U || !outputs[0].range.has_value()) return;
            const RuntimeRange& range = *outputs[0].range;
            CHECK(range.xyCoordinateMode == static_cast<int>(geometry.xyCoordinateMode));
            CHECK(range.lengthUnit == static_cast<RuntimeLengthUnit>(geometry.lengthUnit));
            CHECK(range.zValues.toVector() == std::vector<float>({1.5F, -2.25F, 0.0F, 4.0F}));
            if (withGeometry) {
                CHECK(range.geometry.has_value());
                if (range.geometry) CHECK(sameRangeGeometry(*range.geometry, geometry));
                checkLoggedGeometry(geometry);
            } else {
                CHECK(!range.geometry.has_value());
                const auto fields = logFields(logs, "geometry=");
                CHECK(fields && fields->size() == 1U && (*fields)[0] == "none");
                const auto point = logFields(logs, "point=");
                CHECK(point && point->size() == 1U && (*point)[0] == "none");
            }
            if (geometry.xyCoordinateMode == RuntimeRangeGeometryModeV1::ExplicitXY) {
                CHECK(range.xValues.toVector() == std::vector<float>({10.0F, 12.0F, 10.0F, 12.5F}));
                CHECK(range.yValues.toVector() == std::vector<float>({20.0F, 20.0F, 23.0F, 23.5F}));
            }
        };
        runLegacyCase(pixelGrid, false);
        runLegacyCase(pixelGrid, true);
        runLegacyCase(uniform, false);
        runLegacyCase(uniform, true);
        runLegacyCase(explicitXy, false);
        runLegacyCase(explicitXy, true);
    }

    // (e) Input refusals happen before user code runs.
    {
        const auto expectRefused = [&](const RuntimeInput& input, const char* reason) {
            runtime.setParameter(0, 0.0);
            logs.clear();
            outputs.clear();
            destinations.clear();
            bool failed = false;
            ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
            const bool published = runtime.process(input, callbacks, &failed, &code);
            CHECK(!published);
            CHECK(failed);
            CHECK(code == ProcessFailureCode::None);
            CHECK(outputs.empty());
            CHECK(destinations.empty());
            CHECK(logContains(logs, reason));
            CHECK(!logContains(logs, "user-code-ran"));
        };
        {
            const RuntimeInput input = makeInput(affineMicrometers, false);
            expectRefused(input, "requires geometry metadata");
        }
        {
            const RuntimeRangeGeometryViewV1 unspecifiedUniform{
                RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Unspecified,
                0.5, 0.25, 10.0, 20.0, 0.0, 0.0};
            const RuntimeInput input = makeInput(unspecifiedUniform, false);
            expectRefused(input, "requires geometry metadata");
        }
        const RuntimeRangeGeometryViewV1 uniform{
            RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Micrometer,
            0.5, 0.25, 10.0, 20.0, 0.0, 0.0};
        const auto expectMismatch = [&](const RuntimeRangeGeometryViewV1& geometry) {
            RuntimeInput input = makeInput(uniform, false);
            input.rangeGeometry = geometry;
            expectRefused(input, "does not match the selected Range or is not usable");
        };
        {
            auto geometry = uniform;
            geometry.xyCoordinateMode = RuntimeRangeGeometryModeV1::PixelGrid;
            expectMismatch(geometry);
            geometry = uniform;
            geometry.lengthUnit = RuntimeRangeGeometryUnitV1::Millimeter;
            expectMismatch(geometry);
            geometry = uniform;
            geometry.xScale = 0.75;
            expectMismatch(geometry);
            geometry = uniform;
            geometry.yScale = 0.5;
            expectMismatch(geometry);
            geometry = uniform;
            geometry.xOffset = 11.0;
            expectMismatch(geometry);
            geometry = uniform;
            geometry.yOffset = 21.0;
            expectMismatch(geometry);
        }
        {
            const RuntimeRangeGeometryViewV1 affine{
                RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Micrometer,
                1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
            {
                auto bad = affine;
                bad.xRowStep = std::numeric_limits<double>::infinity();
                RuntimeInput input = makeInput(affine, false);
                input.rangeGeometry = bad;
                expectRefused(input, "does not match the selected Range or is not usable");
            }
            {
                auto bad = affine;
                bad.xRowStep = 1.0;
                bad.yColumnStep = 1.0;
                RuntimeInput input = makeInput(affine, false);
                input.rangeGeometry = bad;
                expectRefused(input, "does not match the selected Range or is not usable");
            }
            {
                RuntimeInput input = makeInput(affine, false);
                input.range.xValues = inputX;
                input.range.yValues = inputY;
                input.rangeGeometry = affine;
                expectRefused(input, "does not match the selected Range or is not usable");
            }
        }
        {
            auto bad = uniform;
            bad.xRowStep = 0.5;
            RuntimeInput input = makeInput(uniform, false);
            input.rangeGeometry = bad;
            expectRefused(input, "does not match the selected Range or is not usable");
        }
        {
            const RuntimeRangeGeometryViewV1 zeroScale{
                RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Micrometer,
                0.0, 0.25, 10.0, 20.0, 0.0, 0.0};
            RuntimeInput input = makeInput(zeroScale, false);
            input.rangeGeometry = zeroScale;
            expectRefused(input, "does not match the selected Range or is not usable");
        }
        {
            const RuntimeRangeGeometryViewV1 explicitNoPlanes{
                RuntimeRangeGeometryModeV1::ExplicitXY, RuntimeRangeGeometryUnitV1::Micrometer,
                1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
            RuntimeInput input = makeInput(explicitNoPlanes, false);
            input.range.xValues = nullptr;
            input.range.yValues = nullptr;
            input.rangeGeometry = explicitNoPlanes;
            expectRefused(input, "does not match the selected Range or is not usable");
        }
        {
            const RuntimeRangeGeometryViewV1 badGrid{
                RuntimeRangeGeometryModeV1::PixelGrid, RuntimeRangeGeometryUnitV1::Millimeter,
                2.0, 1.0, 0.0, 0.0, 0.0, 0.0};
            RuntimeInput input = makeInput(badGrid, false);
            input.rangeGeometry = badGrid;
            expectRefused(input, "does not match the selected Range or is not usable");
        }
    }

    runtime.release();
    cleanupDir(dir);
}

void rangeGeometryOldLibraryCompatibility() {
    if (!fixturesUsable("rangeGeometryOldLibraryCompatibility")) return;
    const fs::path dir = unicodeTempDir("runtime-range-geometry-old");
    const char* source = R"FIXTURE(
#include "builder/script/runtime.hpp"

using namespace builder::script;

#ifndef OLD_VERSION_VALUE
#define OLD_VERSION_VALUE "0.0.0"
#endif
#ifndef OLD_IDENTITY_VALUE
#define OLD_IDENTITY_VALUE "0.0.0+old"
#endif

#if defined(_WIN32)
#define OLD_EXPORT extern "C" __declspec(dllexport)
#else
#define OLD_EXPORT extern "C" __attribute__((visibility("default")))
#endif

static int calls = 0;

OLD_EXPORT const char* builder_engine_version() { return OLD_VERSION_VALUE; }
OLD_EXPORT const char* builder_engine_build_identity() { return OLD_IDENTITY_VALUE; }
OLD_EXPORT std::int32_t initialize_script() { return 0; }
OLD_EXPORT std::int32_t release_script() { return 0; }
OLD_EXPORT int old_calls() { return calls; }
OLD_EXPORT std::int32_t process_frame(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double*, std::int32_t) { ++calls; return 0; }
)FIXTURE";
    const auto planIsMsvc = [](const engine::CompilePlan& plan) {
        return plan.compilerPath.find("cl.exe") != std::string::npos
            || plan.compilerPath.find("clang-cl") != std::string::npos;
    };
    const auto tweak = [&planIsMsvc](engine::CompilePlan& plan) {
        insertDefine(plan, "OLD_VERSION_VALUE=\"" + std::string(builder::kVersion) + "\"", planIsMsvc(plan));
        insertDefine(plan, "OLD_IDENTITY_VALUE=\"" + std::string(builder::kBuildIdentity) + "\"", planIsMsvc(plan));
    };
    std::string reason;
    const auto legacy = compileFixture(dir, "old_geometry.cpp", source, tweak, &reason);
    CHECK(legacy.has_value());
    if (!legacy) return;

    Runtime runtime;
    std::vector<std::string> logs;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(loadOk(runtime, *legacy, kProcessSymbolName));
    CHECK(runtime.initialize());
    RuntimeProcessCallbacks callbacks;
    int delivered = 0;
    callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };

    static const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
    const RuntimeRangeGeometryViewV1 uniform{
        RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Micrometer,
        0.5, 0.25, 10.0, 20.0, 0.0, 0.0};
    RuntimeInput legacyDomain;
    legacyDomain.range.width = 2;
    legacyDomain.range.height = 2;
    legacyDomain.range.zValues = z;
    legacyDomain.range.resourceId = "range.old";
    applyRangeGeometry(legacyDomain.range, uniform);

    bool failed = true;
    ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
    CHECK(!runtime.process(legacyDomain, callbacks, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(delivered == 0 && fixtureCounter(*legacy, "old_calls") == 1);

    // A legacy-domain Range with geometry still uses the existing entry unchanged.
    legacyDomain.rangeGeometry = uniform;
    failed = true;
    code = ProcessFailureCode::RuntimeFailed;
    logs.clear();
    CHECK(!runtime.process(legacyDomain, callbacks, &failed, &code));
    CHECK(!failed && code == ProcessFailureCode::None);
    CHECK(delivered == 0 && fixtureCounter(*legacy, "old_calls") == 2);
    CHECK(!logContains(logs, "does not support the Range geometry metadata route"));

    // Affine input needs the new exports and must not reach the old entry point.
    const RuntimeRangeGeometryViewV1 affine{
        RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Micrometer,
        1.0, 1.0, 0.0, 0.0, 0.5, 0.25};
    RuntimeInput affineInput = legacyDomain;
    applyRangeGeometry(affineInput.range, affine);
    affineInput.rangeGeometry = affine;
    failed = false;
    code = ProcessFailureCode::RuntimeFailed;
    logs.clear();
    CHECK(!runtime.process(affineInput, callbacks, &failed, &code));
    CHECK(failed && code == ProcessFailureCode::None);
    CHECK(delivered == 0 && fixtureCounter(*legacy, "old_calls") == 2);
    CHECK(logContains(logs, "does not support the Range geometry metadata route"));

    affineInput.rangeGeometry.reset();
    failed = false;
    code = ProcessFailureCode::RuntimeFailed;
    logs.clear();
    CHECK(!runtime.process(affineInput, callbacks, &failed, &code));
    CHECK(failed && code == ProcessFailureCode::None);
    CHECK(fixtureCounter(*legacy, "old_calls") == 2);
    CHECK(logContains(logs, "requires geometry metadata"));

    runtime.release();
    cleanupDir(dir);
}

void rangeGeometryOutputValidation() {
    if (!fixturesUsable("rangeGeometryOutputValidation")) return;
    const fs::path dir = unicodeTempDir("runtime-range-geometry-output");
    const char* source = R"FIXTURE(
#include "builder/script/runtime.hpp"

#include <cstdint>

using namespace builder::script;

#ifndef FIXTURE_VERSION_VALUE
#define FIXTURE_VERSION_VALUE "0.0.0"
#endif
#ifndef FIXTURE_IDENTITY_VALUE
#define FIXTURE_IDENTITY_VALUE "0.0.0+fixture"
#endif

#if defined(_WIN32)
#define FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
#define FIXTURE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

using LegacyCallback = void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*, std::uint64_t, void*);
using MetadataCallback = void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*, const RuntimeFrameMetadataOutputViewV1*, std::uint64_t, void*);

LegacyCallback legacyCallback = nullptr;
void* legacyUserData = nullptr;
MetadataCallback metadataCallback = nullptr;
void* metadataUserData = nullptr;

const float kZ[] = {1.0F, 2.0F, 3.0F, 4.0F};
const unsigned char kPixels[] = {1U, 2U, 3U, 4U};
const char kRangeId[] = "range.out";
const char kOtherId[] = "range.other";

RuntimeOutputDestinationView anonymousDest() {
    return RuntimeOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U};
}

RuntimeRangeGeometryViewV1 affineGeometry() {
    return RuntimeRangeGeometryViewV1{
        RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Micrometer,
        1.0, 1.0, 1.0e9 + 0.125, -2.0, 0.5, 0.25};
}

void fillRange(RuntimeRangeView& range, const RuntimeRangeGeometryViewV1& geometry, const char* id) {
    range.width = 2;
    range.height = 2;
    range.zValues = kZ;
    range.resourceId = id;
    range.xyCoordinateMode = static_cast<std::int32_t>(geometry.xyCoordinateMode);
    range.lengthUnit = static_cast<std::int32_t>(geometry.lengthUnit);
    range.xScale = geometry.xScale;
    range.yScale = geometry.yScale;
    range.xOffset = geometry.xOffset;
    range.yOffset = geometry.yOffset;
    range.zScale = 2.0;
    range.zOffset = 0.5;
}

void emitVariant(const int variant) {
    const RuntimeOutputDestinationView dest = anonymousDest();
    RuntimeFrameView frame{};
    frame.presentMask = 2U;
    if (variant == 4) {
        fillRange(frame.range, affineGeometry(), kRangeId);
        if (legacyCallback) legacyCallback(&dest, &frame, 0, legacyUserData);
        return;
    }
    if (variant == 6) {
        frame.presentMask = 1U;
        frame.image.data = kPixels;
        frame.image.width = 2;
        frame.image.height = 2;
        frame.image.channels = 1;
        frame.image.stride = 2;
        frame.image.pixelFormat = 1;
        frame.image.bitsPerPixel = 8;
        const auto geometry = affineGeometry();
        RuntimeRangeGeometryResourceViewV1 companion{
            kRangeId, static_cast<std::uint32_t>(sizeof(kRangeId) - 1U), 0U, geometry};
        RuntimeFrameMetadataOutputViewV1 metadata{&companion, nullptr};
        if (metadataCallback) metadataCallback(&dest, &frame, &metadata, 0, metadataUserData);
        return;
    }
    if (variant == 5) {
        const RuntimeRangeGeometryViewV1 uniform{
            RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Micrometer,
            0.5, 0.25, 10.0, 20.0, 0.0, 0.0};
        fillRange(frame.range, uniform, kRangeId);
        if (metadataCallback) metadataCallback(&dest, &frame, nullptr, 0, metadataUserData);
        return;
    }
    const auto geometry = affineGeometry();
    fillRange(frame.range, geometry, kRangeId);
    RuntimeFrameMetadataOutputViewV1 metadata{};
    RuntimeRangeGeometryResourceViewV1 companion{
        kRangeId, static_cast<std::uint32_t>(sizeof(kRangeId) - 1U), 0U, geometry};
    if (variant == 0) {
        metadata.rangeGeometry = &companion;
    } else if (variant == 1) {
        metadata.rangeGeometry = nullptr;
    } else if (variant == 2) {
        companion.resourceId = kOtherId;
        companion.resourceIdBytes = static_cast<std::uint32_t>(sizeof(kOtherId) - 1U);
        metadata.rangeGeometry = &companion;
    } else if (variant == 3) {
        companion.geometry.xRowStep = 1.0;
        companion.geometry.yColumnStep = 1.0;
        metadata.rangeGeometry = &companion;
    }
    if (metadataCallback) metadataCallback(&dest, &frame, &metadata, 0, metadataUserData);
}

} // namespace

FIXTURE_EXPORT const char* builder_engine_version() { return FIXTURE_VERSION_VALUE; }
FIXTURE_EXPORT const char* builder_engine_build_identity() { return FIXTURE_IDENTITY_VALUE; }
FIXTURE_EXPORT void set_script_frame_output_callback(LegacyCallback callback, void* userData) {
    legacyCallback = callback;
    legacyUserData = userData;
}
FIXTURE_EXPORT void set_script_frame_metadata_output_callback_v1(MetadataCallback callback, void* userData) {
    metadataCallback = callback;
    metadataUserData = userData;
}
FIXTURE_EXPORT std::int32_t initialize_script() {
    emitVariant(0);
    emitVariant(5);
    return 0;
}
FIXTURE_EXPORT std::int32_t release_script() { return 0; }
FIXTURE_EXPORT std::int32_t process_geometry_output(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double* params, std::int32_t paramCount) {
    emitVariant(params && paramCount > 0 ? static_cast<int>(params[0]) : 0);
    return 0;
}
)FIXTURE";
    const auto planIsMsvc = [](const engine::CompilePlan& plan) {
        return plan.compilerPath.find("cl.exe") != std::string::npos
            || plan.compilerPath.find("clang-cl") != std::string::npos;
    };
    const auto tweak = [&planIsMsvc](engine::CompilePlan& plan) {
        insertDefine(plan, "FIXTURE_VERSION_VALUE=\"" + std::string(builder::kVersion) + "\"", planIsMsvc(plan));
        insertDefine(plan, "FIXTURE_IDENTITY_VALUE=\"" + std::string(builder::kBuildIdentity) + "\"", planIsMsvc(plan));
    };
    std::string reason;
    const auto lib = compileFixture(dir, "geometry_output_fixture.cpp", source, tweak, &reason);
    CHECK(lib.has_value());
    if (!lib) return;
    const RuntimeRangeGeometryViewV1 affine{
        RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Micrometer,
        1.0, 1.0, 1.0e9 + 0.125, -2.0, 0.5, 0.25};
    RuntimeParameterSpec spec;
    spec.name = "variant";
    spec.minValue = 0.0;
    spec.maxValue = 10.0;
    spec.defaultValue = 0.0;
    spec.decimals = 0;
    const auto checkSinkCompanion = [&](const RuntimeFrameView& view,
                                        const RuntimeFrameMetadataOutputViewV1* metadata) {
        CHECK(metadata != nullptr);
        if (!metadata) return false;
        CHECK(metadata->rasterCoverage == nullptr);
        CHECK(metadata->rangeGeometry != nullptr);
        if (!metadata->rangeGeometry) return false;
        const RuntimeRangeGeometryResourceViewV1& companion = *metadata->rangeGeometry;
        CHECK(companion.resourceId != nullptr);
        if (companion.resourceId) {
            CHECK(companion.resourceIdBytes == static_cast<std::uint32_t>(sizeof("range.out") - 1U));
            CHECK(std::string_view(companion.resourceId, companion.resourceIdBytes) == "range.out");
        }
        CHECK(companion.geometry.xyCoordinateMode == RuntimeRangeGeometryModeV1::AffinePhysical);
        CHECK(companion.geometry.lengthUnit == RuntimeRangeGeometryUnitV1::Micrometer);
        CHECK(companion.geometry.xScale == affine.xScale);
        CHECK(companion.geometry.yScale == affine.yScale);
        CHECK(companion.geometry.xOffset == affine.xOffset);
        CHECK(companion.geometry.yOffset == affine.yOffset);
        CHECK(companion.geometry.xRowStep == affine.xRowStep);
        CHECK(companion.geometry.yColumnStep == affine.yColumnStep);
        CHECK(view.range.xyCoordinateMode == 3);
        CHECK(view.range.lengthUnit == 1);
        CHECK(view.range.resourceId != nullptr && std::string_view(view.range.resourceId) == "range.out");
        return true;
    };

    // The independent initialize outputs reach the owned consumer with geometry.
    {
        Runtime runtime;
        std::vector<RuntimeOutput> consumed;
        runtime.setOutputConsumer([&](RuntimeOutput&& output) { consumed.push_back(std::move(output)); });
        CHECK(loadOk(runtime, *lib, "process_geometry_output", {spec}));
        CHECK(runtime.initialize());
        CHECK(consumed.size() == 2U);
        if (consumed.size() == 2U && consumed[0].frame.range.has_value()) {
            const RuntimeRange& range = *consumed[0].frame.range;
            CHECK(range.resourceId == "range.out");
            CHECK(range.xyCoordinateMode == 3);
            CHECK(range.lengthUnit == RuntimeLengthUnit::Micrometer);
            CHECK(range.zScale == 2.0 && range.zOffset == 0.5);
            CHECK(range.zValues.toVector() == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F}));
            CHECK(range.geometry.has_value());
            if (range.geometry) CHECK(sameRangeGeometry(*range.geometry, affine));
        } else {
            CHECK(false);
        }
        if (consumed.size() == 2U && consumed[1].frame.range.has_value()) {
            const RuntimeRange& range = *consumed[1].frame.range;
            CHECK(range.resourceId == "range.out");
            CHECK(range.xyCoordinateMode == 1);
            CHECK(range.lengthUnit == RuntimeLengthUnit::Micrometer);
            CHECK(!range.geometry.has_value());
        } else {
            CHECK(false);
        }
        runtime.release();
    }

    // The async view sink receives the companion, and null metadata for a legacy Range.
    {
        Runtime runtime;
        int sinkCalls = 0;
        bool firstCompanionOk = false;
        bool secondMetadataNull = false;
        runtime.setOutputViewSink([&](const OutputDestination&, const RuntimeFrameView& view,
                                      const RuntimeFrameMetadataOutputViewV1* metadata) {
            ++sinkCalls;
            if (sinkCalls == 1) {
                firstCompanionOk = checkSinkCompanion(view, metadata);
            } else if (sinkCalls == 2) {
                secondMetadataNull = metadata == nullptr
                    && view.range.xyCoordinateMode == 1 && view.range.lengthUnit == 1;
            }
            return true;
        });
        CHECK(loadOk(runtime, *lib, "process_geometry_output", {spec}));
        CHECK(runtime.initialize());
        CHECK(sinkCalls == 2);
        CHECK(firstCompanionOk);
        CHECK(secondMetadataNull);
        runtime.release();
    }

    // Synchronous output validation and the synchronous view sink.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, "process_geometry_output", {spec}));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            outputs.push_back(std::move(frame));
        };
        const auto runVariant = [&](const int variant, const bool expectSuccess, const char* logNeedle) {
            runtime.setParameter(0, static_cast<double>(variant));
            logs.clear();
            outputs.clear();
            bool failed = false;
            ProcessFailureCode code = ProcessFailureCode::None;
            const bool published = runtime.process(RuntimeInput{}, callbacks, &failed, &code);
            if (expectSuccess) {
                CHECK(published);
                CHECK(!failed);
                CHECK(code == ProcessFailureCode::None);
                CHECK(outputs.size() == 1U);
            } else {
                CHECK(!published);
                CHECK(failed);
                CHECK(code == ProcessFailureCode::OutputRefused);
                CHECK(outputs.empty());
                if (logNeedle) CHECK(logContains(logs, logNeedle));
            }
        };
        runVariant(0, true, nullptr);
        if (outputs.size() == 1U && outputs[0].range.has_value()) {
            const RuntimeRange& range = *outputs[0].range;
            CHECK(range.geometry.has_value());
            if (range.geometry) CHECK(sameRangeGeometry(*range.geometry, affine));
        }
        runVariant(1, false, "rejected an invalid frame payload");
        runVariant(2, false, "rejected an invalid frame payload");
        runVariant(3, false, "rejected an invalid frame payload");
        runVariant(4, false, "rejected an invalid frame payload");
        runVariant(5, true, nullptr);
        if (outputs.size() == 1U && outputs[0].range.has_value()) {
            CHECK(!outputs[0].range->geometry.has_value());
            CHECK(outputs[0].range->xyCoordinateMode == 1);
            CHECK(outputs[0].range->lengthUnit == RuntimeLengthUnit::Micrometer);
        }
        runVariant(6, false, "rejected an invalid frame payload");

        int sinkCalls = 0;
        bool sinkCompanionOk = false;
        bool sinkLegacyNull = false;
        RuntimeProcessCallbacks sinkCallbacks;
        sinkCallbacks.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView& view,
                                            const RuntimeFrameMetadataOutputViewV1* metadata) {
            ++sinkCalls;
            if (metadata) sinkCompanionOk = checkSinkCompanion(view, metadata);
            else sinkLegacyNull = view.range.xyCoordinateMode == 1 && view.range.lengthUnit == 1;
            return true;
        };
        runtime.setParameter(0, 0.0);
        logs.clear();
        sinkCalls = 0;
        sinkCompanionOk = false;
        sinkLegacyNull = false;
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, sinkCallbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(sinkCalls == 1);
        CHECK(sinkCompanionOk);
        CHECK(!sinkLegacyNull);

        runtime.setParameter(0, 5.0);
        logs.clear();
        sinkCalls = 0;
        sinkCompanionOk = false;
        sinkLegacyNull = false;
        failed = true;
        code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, sinkCallbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(sinkCalls == 1);
        CHECK(!sinkCompanionOk);
        CHECK(sinkLegacyNull);

        for (const int variant : {1, 2, 3}) {
            runtime.setParameter(0, static_cast<double>(variant));
            logs.clear();
            sinkCalls = 0;
            sinkCompanionOk = false;
            sinkLegacyNull = false;
            failed = false;
            code = ProcessFailureCode::None;
            CHECK(!runtime.process(RuntimeInput{}, sinkCallbacks, &failed, &code));
            CHECK(failed && code == ProcessFailureCode::OutputRefused);
            CHECK(sinkCalls == 0);
            CHECK(logContains(logs, "rejected an invalid frame payload"));
        }
        runtime.release();
    }

    cleanupDir(dir);
}

void rasterCoverageRuntimeValidation() {
    if (!fixturesUsable("rasterCoverageRuntimeValidation")) return;
    const fs::path dir = unicodeTempDir("runtime-raster-coverage");
    const char* source = R"FIXTURE(
#include "builder/script/runtime.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

using namespace builder::script;

#ifndef FIXTURE_VERSION_VALUE
#define FIXTURE_VERSION_VALUE "0.0.0"
#endif
#ifndef FIXTURE_IDENTITY_VALUE
#define FIXTURE_IDENTITY_VALUE "0.0.0+fixture"
#endif

#if defined(_WIN32)
#define FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
#define FIXTURE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

using State = RuntimeRasterCoverageStateV1;
using Kind = RuntimeRasterCoverageKindV1;
using MetadataCallback = void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*,
                                  const RuntimeFrameMetadataOutputViewV1*, std::uint64_t, void*);

MetadataCallback metadataCallback = nullptr;
void* metadataUserData = nullptr;
std::atomic<int> processCalls{0};

RuntimeOutputDestinationView anonymousDest() {
    return RuntimeOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U};
}

const char* const kA = "a";
const char* const kB = "b";
const char* const kC = "c";
const char* const kImage = "image";
const char* const kOther = "other";
const char* const kZ = "z";

void fillImage(RuntimeImageResourceView& image, const unsigned char* data, int width, int height,
               int stride, const char* id) {
    image = RuntimeImageResourceView{};
    image.data = data;
    image.width = width;
    image.height = height;
    image.channels = 1;
    image.stride = stride;
    image.pixelFormat = 1;
    image.bitsPerPixel = 8;
    image.id = id;
}

void emitVariant(int variant) {
    const RuntimeOutputDestinationView dest = anonymousDest();
    static const unsigned char pixelsA[] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U};
    static const unsigned char pixelsB[] = {13U, 14U, 15U, 16U};
    static const unsigned char pixelsC[] = {17U, 18U, 19U, 20U};
    static const RuntimeRasterCoverageRegionViewV1 manyRegions[257]{};
    RuntimeImageResourceView images[3]{};
    fillImage(images[0], pixelsA, 4, 3, 4, kA);
    fillImage(images[1], pixelsB, 2, 2, 2, kB);
    fillImage(images[2], pixelsC, 2, 2, 2, kC);
    RuntimeFrameView frame{};
    frame.presentMask = 1U;
    frame.images = images;
    frame.imageCount = 3;
    if (variant == 1) {
        frame.images = nullptr;
        frame.imageCount = 0;
        frame.image.data = pixelsB;
        frame.image.width = 2;
        frame.image.height = 2;
        frame.image.channels = 1;
        frame.image.stride = 2;
        frame.image.pixelFormat = 1;
        frame.image.bitsPerPixel = 8;
    }
    if (variant == 31) {
        frame.images = nullptr;
        frame.imageCount = 0;
        frame.image.data = pixelsB;
        frame.image.width = 2;
        frame.image.height = 2;
        frame.image.channels = 1;
        frame.image.stride = 2;
        frame.image.pixelFormat = 1;
        frame.image.bitsPerPixel = 8;
        if (metadataCallback) metadataCallback(&dest, &frame, nullptr, 0, metadataUserData);
        return;
    }
    RuntimeRasterCoverageRegionViewV1 regions[3]{};
    regions[0] = RuntimeRasterCoverageRegionViewV1{0U, 0U, 2U, 2U, State::Measured, 0U};
    regions[1] = RuntimeRasterCoverageRegionViewV1{2U, 0U, 2U, 1U, State::Unavailable, 0U};
    regions[2] = RuntimeRasterCoverageRegionViewV1{0U, 2U, 4U, 1U, State::Unknown, 0U};
    RuntimeRasterCoverageRegionViewV1 overlapRegions[2]{};
    overlapRegions[0] = RuntimeRasterCoverageRegionViewV1{0U, 0U, 2U, 2U, State::Measured, 0U};
    overlapRegions[1] = RuntimeRasterCoverageRegionViewV1{1U, 1U, 1U, 1U, State::Unavailable, 0U};
    RuntimeRasterCoverageResourceViewV1 reports[4]{};
    reports[0] = RuntimeRasterCoverageResourceViewV1{
        kA, kA, regions, 1U, 1U, 3U, 0U, 0U, Kind::ReportedRegions};
    reports[1] = RuntimeRasterCoverageResourceViewV1{
        kB, kB, nullptr, 1U, 1U, 0U, 0U, 0U, Kind::Complete};
    reports[2] = RuntimeRasterCoverageResourceViewV1{
        kC, kC, nullptr, 1U, 1U, 0U, 0U, 0U, Kind::ReportedRegions};
    reports[3] = reports[0];
    RuntimeRasterCoverageInputViewV1 table{reports, 3U, 0U};
    const auto emit = [&](const RuntimeRangeGeometryResourceViewV1* geometry) {
        RuntimeFrameMetadataOutputViewV1 metadata{geometry, &table};
        if (metadataCallback) metadataCallback(&dest, &frame, &metadata, 0, metadataUserData);
    };

    if (variant == 1) {
        reports[0] = RuntimeRasterCoverageResourceViewV1{
            kImage, kImage, nullptr, 5U, 5U, 0U, 0U, 0U, Kind::Complete};
        table = RuntimeRasterCoverageInputViewV1{reports, 1U, 0U};
        emit(nullptr);
        return;
    }
    if (variant == 2) { table.reserved = 1U; emit(nullptr); return; }
    if (variant == 3) { table.reports = nullptr; emit(nullptr); return; }
    if (variant == 4) { table.reportCount = 4U; emit(nullptr); return; }
    if (variant == 5) { reports[0].imageResourceId = nullptr; emit(nullptr); return; }
    if (variant == 6) { reports[0].imageResourceIdBytes = 0U; emit(nullptr); return; }
    if (variant == 7) { reports[0].authorityResourceId = nullptr; emit(nullptr); return; }
    if (variant == 8) {
        reports[0].authorityResourceId = kOther;
        reports[0].authorityResourceIdBytes = 5U;
        emit(nullptr);
        return;
    }
    if (variant == 9) {
        reports[0].imageResourceId = kZ;
        reports[0].imageResourceIdBytes = 1U;
        reports[0].authorityResourceId = kZ;
        reports[0].authorityResourceIdBytes = 1U;
        emit(nullptr);
        return;
    }
    if (variant == 10) { reports[1] = reports[0]; table.reportCount = 2U; emit(nullptr); return; }
    if (variant == 11) {
        reports[0].hasSourcePartIndex = 1U;
        reports[0].sourcePartIndex = 0U;
        emit(nullptr);
        return;
    }
    if (variant == 12) { reports[0].kind = static_cast<Kind>(2U); emit(nullptr); return; }
    if (variant == 13) {
        reports[0].kind = Kind::Complete;
        reports[0].regionCount = 1U;
        emit(nullptr);
        return;
    }
    if (variant == 14) {
        reports[0].regionCount = 257U;
        reports[0].regions = manyRegions;
        emit(nullptr);
        return;
    }
    if (variant == 15) { reports[0].regionCount = 1U; reports[0].regions = nullptr; emit(nullptr); return; }
    if (variant == 16) { regions[0].reserved = 1U; emit(nullptr); return; }
    if (variant == 17) { regions[0].state = static_cast<State>(3U); emit(nullptr); return; }
    if (variant == 18) { regions[0].width = 0U; emit(nullptr); return; }
    if (variant == 19) { regions[0].height = 0U; emit(nullptr); return; }
    if (variant == 20) { regions[0].column = 3U; regions[0].width = 2U; emit(nullptr); return; }
    if (variant == 21) { regions[0].row = 2U; regions[0].height = 2U; emit(nullptr); return; }
    if (variant == 22) {
        regions[0].column = 4U;
        regions[0].width = ~std::uint64_t{0};
        emit(nullptr);
        return;
    }
    if (variant == 23) {
        reports[0].regions = overlapRegions;
        reports[0].regionCount = 2U;
        emit(nullptr);
        return;
    }
    if (variant == 24) { reports[0].authorityResourceIdBytes = 0U; emit(nullptr); return; }
    if (variant == 25) {
        frame.presentMask = 3U;
        static const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
        frame.range.width = 2;
        frame.range.height = 2;
        frame.range.zValues = z;
        frame.range.resourceId = "range.out";
        frame.range.xyCoordinateMode = 1;
        frame.range.lengthUnit = 0;
        frame.range.xScale = 1.0;
        frame.range.yScale = 1.0;
        frame.range.xOffset = 0.0;
        frame.range.yOffset = 0.0;
        const RuntimeRangeGeometryViewV1 geometry{
            RuntimeRangeGeometryModeV1::UniformPhysical, RuntimeRangeGeometryUnitV1::Millimeter,
            1.0, 1.0, 0.0, 0.0, 0.0, 0.0};
        const RuntimeRangeGeometryResourceViewV1 companion{"range.out", 9U, 0U, geometry};
        reports[0] = RuntimeRasterCoverageResourceViewV1{
            kA, kA, nullptr, 1U, 1U, 0U, 0U, 0U, Kind::Complete};
        table.reportCount = 1U;
        emit(&companion);
        return;
    }
    emit(nullptr);
}

} // namespace

FIXTURE_EXPORT const char* builder_engine_version() { return FIXTURE_VERSION_VALUE; }
FIXTURE_EXPORT const char* builder_engine_build_identity() { return FIXTURE_IDENTITY_VALUE; }
FIXTURE_EXPORT void set_script_frame_metadata_output_callback_v1(
    MetadataCallback callback, void* userData) {
    metadataCallback = callback;
    metadataUserData = userData;
}
FIXTURE_EXPORT int fixture_process_calls() { return processCalls.load(); }
FIXTURE_EXPORT std::int32_t initialize_script() { return 0; }
FIXTURE_EXPORT std::int32_t release_script() { return 0; }
FIXTURE_EXPORT std::int32_t process_frame(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double* params, std::int32_t paramCount) {
    ++processCalls;
    emitVariant(params && paramCount > 0 ? static_cast<int>(params[0]) : 0);
    return 0;
}
FIXTURE_EXPORT std::int32_t process_frame_with_metadata_v1(
    const unsigned char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
    std::int32_t, std::int32_t, std::int32_t,
    const RuntimeRangeView*, const RuntimePointCloudView*,
    const RuntimeImageResourceView*, std::int32_t,
    const double* params, std::int32_t paramCount,
    const RuntimeFrameMetadataInputViewV1* metadata) {
    ++processCalls;
    const int variant = params && paramCount > 0 ? static_cast<int>(params[0]) : 0;
    if (variant == 30) {
        if (!metadata || !metadata->rasterCoverage) return 1;
        const auto& table = *metadata->rasterCoverage;
        if (table.reserved != 0U || table.reportCount != 2U || !table.reports) return 1;
        const auto& first = table.reports[0];
        if (!first.imageResourceId || first.imageResourceIdBytes != 5U
            || std::memcmp(first.imageResourceId, "first", 5U) != 0) return 1;
        if (!first.authorityResourceId || first.authorityResourceIdBytes != 6U
            || std::memcmp(first.authorityResourceId, "source", 6U) != 0) return 1;
        if (first.hasSourcePartIndex != 1U || first.sourcePartIndex != 0U) return 1;
        if (first.kind != Kind::ReportedRegions || first.regionCount != 2U || !first.regions) return 1;
        if (first.regions[0].column != 0U || first.regions[0].row != 0U
            || first.regions[0].width != 2U || first.regions[0].height != 2U
            || first.regions[0].state != State::Measured || first.regions[0].reserved != 0U) return 1;
        if (first.regions[1].column != 2U || first.regions[1].row != 0U
            || first.regions[1].width != 1U || first.regions[1].height != 2U
            || first.regions[1].state != State::Unavailable || first.regions[1].reserved != 0U) return 1;
        const auto& second = table.reports[1];
        if (!second.imageResourceId || second.imageResourceIdBytes != 6U
            || std::memcmp(second.imageResourceId, "second", 6U) != 0) return 1;
        if (!second.authorityResourceId || second.authorityResourceIdBytes != 6U
            || std::memcmp(second.authorityResourceId, "second", 6U) != 0) return 1;
        if (second.hasSourcePartIndex != 0U || second.kind != Kind::Complete
            || second.regionCount != 0U || second.regions != nullptr) return 1;
        emitVariant(0);
        return 0;
    }
    if (variant == 31) {
        if (!metadata || metadata->rasterCoverage != nullptr) return 1;
        emitVariant(31);
        return 0;
    }
    emitVariant(variant);
    return 0;
}
)FIXTURE";
    const auto planIsMsvc = [](const engine::CompilePlan& plan) {
        return plan.compilerPath.find("cl.exe") != std::string::npos
            || plan.compilerPath.find("clang-cl") != std::string::npos;
    };
    const auto tweak = [&planIsMsvc](engine::CompilePlan& plan) {
        insertDefine(plan, "FIXTURE_VERSION_VALUE=\"" + std::string(builder::kVersion) + "\"", planIsMsvc(plan));
        insertDefine(plan, "FIXTURE_IDENTITY_VALUE=\"" + std::string(builder::kBuildIdentity) + "\"", planIsMsvc(plan));
    };
    std::string reason;
    const auto lib = compileFixture(dir, "raster_coverage_fixture.cpp", source, tweak, &reason);
    CHECK(lib.has_value());
    if (!lib) {
        cleanupDir(dir);
        return;
    }

    RuntimeParameterSpec spec;
    spec.name = "variant";
    spec.minValue = 0.0;
    spec.maxValue = 100.0;
    spec.defaultValue = 0.0;
    spec.decimals = 0;

    std::array<unsigned char, 6> firstPixels{1U, 2U, 3U, 4U, 5U, 6U};
    std::array<unsigned char, 4> secondPixels{7U, 8U, 9U, 10U};
    RuntimeInput validInput;
    {
        RuntimeImageResourceView first{};
        first.data = firstPixels.data();
        first.width = 3;
        first.height = 2;
        first.channels = 1;
        first.stride = 3;
        first.pixelFormat = 1;
        first.bitsPerPixel = 8;
        first.id = "first";
        RuntimeImageResourceView second{};
        second.data = secondPixels.data();
        second.width = 2;
        second.height = 2;
        second.channels = 1;
        second.stride = 2;
        second.pixelFormat = 1;
        second.bitsPerPixel = 8;
        second.id = "second";
        validInput.images.push_back(first);
        validInput.images.push_back(second);
        RuntimeRasterCoverageValue firstCoverage;
        firstCoverage.imageResourceId = "first";
        firstCoverage.authorityResourceId = "source";
        firstCoverage.sourcePartIndex = 0U;
        firstCoverage.kind = RuntimeRasterCoverageKindV1::ReportedRegions;
        firstCoverage.regions.push_back(RuntimeRasterCoverageRegionViewV1{
            0U, 0U, 2U, 2U, RuntimeRasterCoverageStateV1::Measured, 0U});
        firstCoverage.regions.push_back(RuntimeRasterCoverageRegionViewV1{
            2U, 0U, 1U, 2U, RuntimeRasterCoverageStateV1::Unavailable, 0U});
        validInput.rasterCoverage.push_back(firstCoverage);
        RuntimeRasterCoverageValue secondCoverage;
        secondCoverage.imageResourceId = "second";
        secondCoverage.authorityResourceId = "second";
        secondCoverage.kind = RuntimeRasterCoverageKindV1::Complete;
        validInput.rasterCoverage.push_back(secondCoverage);
    }

    const auto checkVariant0Frame = [](const RuntimeFrame& frame) {
        CHECK(frame.images.size() == 3U);
        CHECK(frame.rasterCoverage.size() == 3U);
        if (frame.rasterCoverage.size() != 3U) return;
        const auto& a = frame.rasterCoverage[0];
        CHECK(a.imageResourceId == "a" && a.authorityResourceId == "a");
        CHECK(!a.sourcePartIndex.has_value());
        CHECK(a.kind == RuntimeRasterCoverageKindV1::ReportedRegions);
        CHECK(a.regions.size() == 3U);
        if (a.regions.size() == 3U) {
            CHECK(a.regions[0].column == 0U && a.regions[0].row == 0U
                && a.regions[0].width == 2U && a.regions[0].height == 2U
                && a.regions[0].state == RuntimeRasterCoverageStateV1::Measured
                && a.regions[0].reserved == 0U);
            CHECK(a.regions[1].column == 2U && a.regions[1].row == 0U
                && a.regions[1].width == 2U && a.regions[1].height == 1U
                && a.regions[1].state == RuntimeRasterCoverageStateV1::Unavailable);
            CHECK(a.regions[2].column == 0U && a.regions[2].row == 2U
                && a.regions[2].width == 4U && a.regions[2].height == 1U
                && a.regions[2].state == RuntimeRasterCoverageStateV1::Unknown);
        }
        const auto& b = frame.rasterCoverage[1];
        CHECK(b.imageResourceId == "b" && b.authorityResourceId == "b");
        CHECK(!b.sourcePartIndex.has_value());
        CHECK(b.kind == RuntimeRasterCoverageKindV1::Complete && b.regions.empty());
        const auto& c = frame.rasterCoverage[2];
        CHECK(c.imageResourceId == "c" && c.authorityResourceId == "c");
        CHECK(!c.sourcePartIndex.has_value());
        CHECK(c.kind == RuntimeRasterCoverageKindV1::ReportedRegions && c.regions.empty());
    };

    // Input coverage is borrowed synchronously through the metadata route and
    // output coverage reaches the owned snapshot with all fields copied.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, {spec}));
        CHECK(runtime.initialize());
        int callsBefore = fixtureCounter(*lib, "fixture_process_calls");
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination& destination, RuntimeFrame&& frame) {
            CHECK(destination.isUnassignedAnonymous());
            outputs.push_back(std::move(frame));
        };
        runtime.setParameter(0, 30.0);
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(validInput, callbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(fixtureCounter(*lib, "fixture_process_calls") == callsBefore + 1);
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U) checkVariant0Frame(outputs.front());
        runtime.release();
    }

    // The borrowed synchronous sink receives the validated metadata table.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, {spec}));
        CHECK(runtime.initialize());
        int sinkCalls = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView& view,
                                        const RuntimeFrameMetadataOutputViewV1* metadata) {
            ++sinkCalls;
            CHECK(metadata != nullptr);
            if (!metadata) return false;
            CHECK(metadata->rangeGeometry == nullptr);
            CHECK(metadata->rasterCoverage != nullptr);
            if (!metadata->rasterCoverage) return false;
            const auto& table = *metadata->rasterCoverage;
            CHECK(table.reserved == 0U && table.reportCount == 3U && table.reports != nullptr);
            if (table.reportCount != 3U || !table.reports) return false;
            const auto& a = table.reports[0];
            CHECK(a.imageResourceId != nullptr && a.imageResourceIdBytes == 1U
                && std::memcmp(a.imageResourceId, "a", 1U) == 0);
            CHECK(a.authorityResourceId != nullptr && a.authorityResourceIdBytes == 1U
                && std::memcmp(a.authorityResourceId, "a", 1U) == 0);
            CHECK(a.hasSourcePartIndex == 0U && a.kind == RuntimeRasterCoverageKindV1::ReportedRegions);
            CHECK(a.regionCount == 3U && a.regions != nullptr);
            CHECK(table.reports[1].kind == RuntimeRasterCoverageKindV1::Complete
                && table.reports[1].regionCount == 0U);
            CHECK(table.reports[2].kind == RuntimeRasterCoverageKindV1::ReportedRegions
                && table.reports[2].regionCount == 0U);
            CHECK(view.images != nullptr && view.imageCount == 3);
            return true;
        };
        runtime.setParameter(0, 0.0);
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(sinkCalls == 1);
        runtime.release();
    }

    // A legacy single output image has the implicit "image" identity, and
    // absent input coverage keeps the existing metadata-null behavior.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, {spec}));
        CHECK(runtime.initialize());
        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            outputs.push_back(std::move(frame));
        };
        runtime.setParameter(0, 1.0);
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(outputs.size() == 1U && outputs.front().images.empty()
            && outputs.front().image.has_value());
        if (outputs.size() == 1U) {
            CHECK(outputs.front().rasterCoverage.size() == 1U);
            if (outputs.front().rasterCoverage.size() == 1U) {
                const auto& report = outputs.front().rasterCoverage.front();
                CHECK(report.imageResourceId == "image" && report.authorityResourceId == "image");
                CHECK(!report.sourcePartIndex.has_value());
                CHECK(report.kind == RuntimeRasterCoverageKindV1::Complete && report.regions.empty());
            }
        }

        runtime.setParameter(0, 31.0);
        outputs.clear();
        logs.clear();
        failed = true;
        code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(outputs.size() == 1U && outputs.front().rasterCoverage.empty());
        runtime.release();
    }

    // Range geometry and raster coverage share one metadata companion.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, {spec}));
        CHECK(runtime.initialize());
        int sinkCalls = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView& view,
                                        const RuntimeFrameMetadataOutputViewV1* metadata) {
            ++sinkCalls;
            CHECK(metadata != nullptr && metadata->rangeGeometry != nullptr
                && metadata->rasterCoverage != nullptr);
            if (!metadata || !metadata->rangeGeometry || !metadata->rasterCoverage) return false;
            CHECK(metadata->rangeGeometry->resourceIdBytes == 9U
                && std::memcmp(metadata->rangeGeometry->resourceId, "range.out", 9U) == 0);
            CHECK(metadata->rasterCoverage->reportCount == 1U
                && metadata->rasterCoverage->reports != nullptr
                && metadata->rasterCoverage->reports[0].kind == RuntimeRasterCoverageKindV1::Complete);
            CHECK(view.presentMask == 3U && view.imageCount == 3);
            return true;
        };
        runtime.setParameter(0, 25.0);
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, callbacks, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(sinkCalls == 1);

        std::vector<RuntimeFrame> outputs;
        RuntimeProcessCallbacks owned;
        owned.frameOutput = [&](const OutputDestination&, RuntimeFrame&& frame) {
            outputs.push_back(std::move(frame));
        };
        failed = true;
        code = ProcessFailureCode::RuntimeFailed;
        CHECK(runtime.process(RuntimeInput{}, owned, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        CHECK(outputs.size() == 1U);
        if (outputs.size() == 1U) {
            CHECK(outputs.front().range.has_value() && outputs.front().range->geometry.has_value());
            CHECK(outputs.front().rasterCoverage.size() == 1U);
            if (outputs.front().rasterCoverage.size() == 1U) {
                CHECK(outputs.front().rasterCoverage.front().imageResourceId == "a");
                CHECK(outputs.front().rasterCoverage.front().kind == RuntimeRasterCoverageKindV1::Complete);
            }
        }
        runtime.release();
    }

    // Malformed output coverage rejects the complete frame before either sink
    // or owned copy observes it.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, {spec}));
        CHECK(runtime.initialize());
        int sinkCalls = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameViewOutput = [&](const OutputDestination&, const RuntimeFrameView&,
                                        const RuntimeFrameMetadataOutputViewV1*) {
            ++sinkCalls;
            return true;
        };
        for (const int variant : {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
                                  15, 16, 17, 18, 19, 20, 21, 22, 23, 24}) {
            runtime.setParameter(0, static_cast<double>(variant));
            logs.clear();
            sinkCalls = 0;
            bool failed = false;
            ProcessFailureCode code = ProcessFailureCode::None;
            CHECK(!runtime.process(RuntimeInput{}, callbacks, &failed, &code));
            CHECK(failed && code == ProcessFailureCode::OutputRefused);
            CHECK(sinkCalls == 0);
            CHECK(logContains(logs, "rejected an invalid frame payload"));
        }
        runtime.release();
    }

    // Malformed input coverage is rejected before the generated library runs.
    {
        Runtime runtime;
        std::vector<std::string> logs;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(loadOk(runtime, *lib, kProcessSymbolName, {spec}));
        CHECK(runtime.initialize());
        int delivered = 0;
        RuntimeProcessCallbacks callbacks;
        callbacks.frameOutput = [&](const OutputDestination&, RuntimeFrame&&) { ++delivered; };
        runtime.setParameter(0, 30.0);
        const auto expectInputRejected = [&](const RuntimeInput& input) {
            const int before = fixtureCounter(*lib, "fixture_process_calls");
            logs.clear();
            delivered = 0;
            bool failed = false;
            ProcessFailureCode code = ProcessFailureCode::None;
            CHECK(!runtime.process(input, callbacks, &failed, &code));
            CHECK(failed && code == ProcessFailureCode::None);
            CHECK(delivered == 0);
            CHECK(fixtureCounter(*lib, "fixture_process_calls") == before);
            CHECK(logContains(logs, "Invalid script input raster coverage"));
        };

        RuntimeInput input = validInput;
        input.rasterCoverage[1].imageResourceId = "first";
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].imageResourceId = "missing";
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].regions[1].column = 3U;
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].regions[1].column = 1U;
        input.rasterCoverage[0].regions[1].width = 1U;
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].regions[0].state = static_cast<RuntimeRasterCoverageStateV1>(7U);
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].regions[0].reserved = 1U;
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[1].kind = RuntimeRasterCoverageKindV1::Complete;
        input.rasterCoverage[1].regions.push_back(RuntimeRasterCoverageRegionViewV1{
            0U, 0U, 1U, 1U, RuntimeRasterCoverageStateV1::Measured, 0U});
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].regions.assign(257U, RuntimeRasterCoverageRegionViewV1{
            0U, 0U, 1U, 1U, RuntimeRasterCoverageStateV1::Measured, 0U});
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].kind = static_cast<RuntimeRasterCoverageKindV1>(9U);
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].authorityResourceId.clear();
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage[0].regions[0].width = 0U;
        expectInputRejected(input);

        input = validInput;
        input.rasterCoverage.push_back(input.rasterCoverage.front());
        expectInputRejected(input);
        runtime.release();
    }

    // Older libraries without metadata exports keep processing with the
    // legacy entry point and simply do not receive coverage metadata.
    {
        Runtime legacy;
        CHECK(loadOk(legacy, fixtureBuild().libPath, kProcessSymbolName, {}));
        CHECK(legacy.initialize());
        bool failed = true;
        ProcessFailureCode code = ProcessFailureCode::RuntimeFailed;
        CHECK(!legacy.process(validInput, RuntimeProcessCallbacks{}, &failed, &code));
        CHECK(!failed && code == ProcessFailureCode::None);
        legacy.release();
    }

    cleanupDir(dir);
}

void generatedGeometryRequiresMetadataCallback() {
    fs::path dir;
    const std::optional<std::string> lib =
        buildGenerated("runtime-range-geometry-legacy-callback", kRangeGeometryRouteScript, &dir);
    if (!lib) return;
#if defined(_WIN32)
    const HMODULE module = LoadLibraryW(pathFromUtf8(*lib).wstring().c_str());
    if (!module) {
        CHECK(module != nullptr);
        cleanupDir(dir);
        return;
    }
    const auto lookup = [module](const char* name) -> void* {
        return reinterpret_cast<void*>(GetProcAddress(module, name));
    };
#else
    void* const module = ::dlopen(lib->c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        CHECK(module != nullptr);
        cleanupDir(dir);
        return;
    }
    const auto lookup = [module](const char* name) -> void* { return ::dlsym(module, name); };
#endif
    using SetLog = void (*)(void (*)(const char*, int, void*), void*);
    using SetLegacy = void (*)(void (*)(const RuntimeOutputDestinationView*, const RuntimeFrameView*,
                                        std::uint64_t, void*), void*);
    const auto setLog = reinterpret_cast<SetLog>(lookup("set_script_log_callback"));
    const auto setLegacy = reinterpret_cast<SetLegacy>(lookup("set_script_frame_output_callback"));
    const auto setMetadata = reinterpret_cast<RuntimeSetFrameMetadataOutputCallbackV1>(
        lookup(kSetFrameMetadataOutputCallbackV1SymbolName));
    const auto process = reinterpret_cast<RuntimeProcessFrameWithMetadataV1>(
        lookup(kProcessWithMetadataV1SymbolName));
    CHECK(lookup(kProcessWithSourcesSymbolName) != nullptr);
    CHECK(setLog && setLegacy && setMetadata && process);
    if (setLog && setLegacy && setMetadata && process) {
        static const char rangeId[] = "direct.range";
        static const float z[] = {1.0F, 2.0F, 3.0F, 4.0F};
        const RuntimeRangeGeometryViewV1 geometry{
            RuntimeRangeGeometryModeV1::AffinePhysical, RuntimeRangeGeometryUnitV1::Micrometer,
            1.0, 1.0, 1.0e9 + 0.125, -2.0, 0.5, 0.25};
        RuntimeRangeView range{};
        range.width = 2;
        range.height = 2;
        range.zValues = z;
        range.resourceId = rangeId;
        applyRangeGeometry(range, geometry);
        RuntimeRangeGeometryResourceViewV1 companion{
            rangeId, static_cast<std::uint32_t>(sizeof(rangeId) - 1U), 0U, geometry};
        RuntimeFrameMetadataInputViewV1 metadata{nullptr, &companion, nullptr};

        std::vector<std::string> logs;
        DirectGeometryOutputCapture capture;
        setLog(&directGeometryLogCallback, &logs);
        setLegacy(&directGeometryLegacyCallback, &capture);
        setMetadata(nullptr, nullptr);
        const std::int32_t legacyStatus = process(
            nullptr, 0, 0, 0, 0, 0, 0, 0, &range, nullptr, nullptr, 0, nullptr, 0, &metadata);
        CHECK(legacyStatus != 0);
        CHECK(capture.legacyCalls == 0 && capture.metadataCalls == 0);
        CHECK(logContains(logs, "Range geometry requires the frame metadata output callback"));

        logs.clear();
        capture = DirectGeometryOutputCapture{};
        setMetadata(&directGeometryMetadataCallback, &capture);
        const std::int32_t metadataStatus = process(
            nullptr, 0, 0, 0, 0, 0, 0, 0, &range, nullptr, nullptr, 0, nullptr, 0, &metadata);
        CHECK(metadataStatus == 0);
        CHECK(capture.legacyCalls == 0 && capture.metadataCalls == 1);
        CHECK(capture.hasRangeGeometry && sameRangeGeometry(capture.geometry, geometry));
        CHECK(capture.geometryResourceId == "range");
    }
#if defined(_WIN32)
    FreeLibrary(module);
#else
    ::dlclose(module);
#endif
    cleanupDir(dir);
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--literal-includes") {
        generatedLiteralIncludes();
        return g_failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--wrapper-flush") {
        generatedWrapperFlush();
        return g_failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--original-sources") {
        originalSourcesAreOptionalAndInvocationScoped();
        return g_failures == 0 ? 0 : 1;
    }
    destinationValidation();
    runtimeValueTypes();
    fixtureLifecycle();
    compatibilityPredicate();
    sameLibraryOutputIsolation();
    independentLibrariesLoadDuringConcurrentUnloads();
    transactionalLoadAndCompatibility();
    failedInvocationsPublishNothing();
    throwingOwnedOutputConsumerRejectsInvocation();
    malformedPayloadsRejected();
    namedWindowAndTypedOutputs();
    sampleStorageFactoryCases();
    asyncOutputsBothPaths();
    throwingBorrowedViewReleasesLease();
    throwingLogCallbackContainedOnRefusal();
    parameterSnapshotAndConcurrency();
    nestedOutputScopeRestored();
    unicodePathAndDependency();
    generatedPublishOnlyCompleted();
    generatedEchoInputs();
    rangeGeometryScriptRoute();
    rangeGeometryOldLibraryCompatibility();
    rangeGeometryOutputValidation();
    rasterCoverageRuntimeValidation();
    generatedGeometryRequiresMetadataCallback();
    significantBitsTravelThroughAScript();
    originalSourcesAreOptionalAndInvocationScoped();
    generatedWrapperPayloadSafety();
    generatedWrapperFlush();
    generatedLiteralIncludes();
    generatedReloadPreservesOnlyValidParameters();
    generatedInitFailure();
    generatedLifecycleSurvivesException();
    generatedThreadedLogLines();
    generatedLiteralDefaultsMatchCompiler();
    generatedParameterTypesMatchDeclarations();

    if (fixtureBuild().attempted) {
        cleanupDir(fixtureBuild().dir);
    }
    if (g_failures != 0) {
        std::fprintf(stderr, "runtime_tests: %d failure(s)\n", g_failures);
    }
    return g_failures == 0 ? 0 : 1;
}
