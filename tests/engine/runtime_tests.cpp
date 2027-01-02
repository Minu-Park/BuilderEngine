// Script runtime tests: hand-fixture libraries and real generated script
// libraries (built through BE's own buildScript/generateUnifiedSource path)
// loaded and invoked through builder::script::Runtime. std-only, like
// script_tests; toolchain-dependent cases skip with a printed reason and
// pure value/validation cases always run.
#include "builder/script/build.hpp"
#include "builder/script/host_profile.hpp"
#include "builder/script/runtime.hpp"
#include "script_host.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <atomic>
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

std::vector<RuntimeParameterSpec> specsOf(const std::string& script) {
    std::vector<RuntimeParameterSpec> specs;
    for (const Parameter& parameter : parseParameters(script)) {
        specs.push_back({parameter.displayName, parameter.minValue, parameter.maxValue,
                         parameter.defaultValue, parameter.decimals});
    }
    return specs;
}

HostProfile testHostProfileForDir(const std::string& dir) {
    HostProfile profile;
    profile.interfaceId = script_host::interfaceId;
    profile.includeDirs = {dir};
    profile.prelude = "#include \"script_host.hpp\"\n";
    profile.sources = {dir + "/script_host.cpp"};
    profile.invocationType = "script_host::Input";
    profile.inputDeclaration = "const script_host::Input& in";
    profile.hiddenNamePrefixes = {"script_host", "hostInternal"};
    profile.emphasizedCalls = {"publish", "inspect", "value"};
    profile.scriptTemplate = "// Test host template\nint hostValue = 1; // @interactive\n(void)hostValue;\n";
    profile.completions = {{"publish()", "→ void", "Method"},
                           {"value()", "→ double", "Method"}};
    profile.reference = "Host reference: in.value(index) reads input numbers.";
    return profile;
}

HostProfile testHostProfile() {
    return testHostProfileForDir(std::string(BUILDER_ENGINE_SOURCE_DIR) + "/tests/script/host");
}

// ---------------------------------------------------------------------------
// Hand-written ABI fixture library (compiled with the real toolchain).
// ---------------------------------------------------------------------------

const char* kFixtureSource = R"FIXTURE(
#include "builder/script/runtime.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <stdexcept>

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
#ifndef FIXTURE_INTERFACE_VALUE
#define FIXTURE_INTERFACE_VALUE "runtime-fixture-interface"
#endif

#if defined(_WIN32)
#define FIXTURE_EXPORT __declspec(dllexport)
#else
#define FIXTURE_EXPORT __attribute__((visibility("default")))
#endif

namespace {
using LogCallback = void (*)(const char*, int, void*);
LogCallback logCallback = nullptr;
void* logUserData = nullptr;
const void* hostFunctions = nullptr;
void* hostContext = nullptr;
std::atomic<int> processCalls{0};
std::atomic<int> hostAttachCalls{0};
std::atomic<int> initCalls{0};
std::atomic<int> releaseCalls{0};
std::atomic<int> lastParamCount{0};
std::atomic<int> lastInputBytes{0};
std::atomic<int> lastInputXor{0};
std::atomic<int> depValue{-1};
double lastParam0 = 0.0;

void emitLog(const char* message) {
    if (logCallback) logCallback(message, 0, logUserData);
}
} // namespace

extern "C" {

FIXTURE_EXPORT int fixture_value() { return 42; }

FIXTURE_EXPORT const char* builder_engine_version() { return FIXTURE_VERSION_VALUE; }
#ifndef FIXTURE_NO_IDENTITY
FIXTURE_EXPORT const char* builder_engine_build_identity() { return FIXTURE_IDENTITY_VALUE; }
#endif
#ifndef FIXTURE_NO_INTERFACE
FIXTURE_EXPORT const char* builder_script_interface() { return FIXTURE_INTERFACE_VALUE; }
#endif

FIXTURE_EXPORT void set_script_log_callback(LogCallback callback, void* userData) {
    logCallback = callback;
    logUserData = userData;
}

FIXTURE_EXPORT void set_script_host(const void* functions, void* context) {
    hostFunctions = functions;
    hostContext = context;
    if (functions) {
        ++hostAttachCalls;
        emitLog("host attach");
    } else {
        emitLog("host detach");
    }
}

FIXTURE_EXPORT int fixture_host_attach_calls() { return hostAttachCalls.load(); }
FIXTURE_EXPORT int fixture_host_functions_nonnull() { return hostFunctions != nullptr ? 1 : 0; }
FIXTURE_EXPORT int fixture_host_context_value() {
    return hostContext ? *static_cast<const int*>(hostContext) : -1;
}
FIXTURE_EXPORT int fixture_init_calls() { return initCalls.load(); }
FIXTURE_EXPORT int fixture_release_calls() { return releaseCalls.load(); }
FIXTURE_EXPORT int fixture_process_calls() { return processCalls.load(); }
FIXTURE_EXPORT int fixture_last_param_count() { return lastParamCount.load(); }
FIXTURE_EXPORT double fixture_last_param0() { return lastParam0; }
FIXTURE_EXPORT int fixture_last_input_bytes() { return lastInputBytes.load(); }
FIXTURE_EXPORT int fixture_last_input_xor() { return lastInputXor.load(); }
FIXTURE_EXPORT int fixture_dep_value_seen() { return depValue.load(); }

FIXTURE_EXPORT std::int32_t initialize_script() {
    ++initCalls;
    emitLog("init");
#ifdef FIXTURE_INIT_FAIL
    return 1;
#else
    return 0;
#endif
}

FIXTURE_EXPORT std::int32_t release_script() {
    ++releaseCalls;
    emitLog("release");
    return 0;
}

#ifndef FIXTURE_NO_PROCESS
FIXTURE_EXPORT std::int32_t process_script(const void* input, std::uint64_t inputBytes,
                                           const double* params, std::int32_t paramCount) {
    ++processCalls;
    lastParamCount = paramCount;
    lastParam0 = params && paramCount > 0 ? params[0] : -999.0;
    lastInputBytes = static_cast<int>(inputBytes);
    unsigned char value = 0;
    if (input) {
        const auto* bytes = static_cast<const unsigned char*>(input);
        for (std::uint64_t i = 0; i < inputBytes; ++i) value = static_cast<unsigned char>(value ^ bytes[i]);
    }
    lastInputXor = value;
#if defined(FIXTURE_WITH_DEP)
    depValue = fixture_dep_value();
#endif
    double mode = 0.0;
    if (input && inputBytes >= sizeof(double)) std::memcpy(&mode, input, sizeof(double));
    if (mode == 1.0) return 7;
    if (mode == 2.0) throw std::runtime_error("fixture boom");
    return 0;
}
#endif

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
    std::string noInterfacePath;
    std::string otherInterfacePath;
    std::string noProcessPath;
    std::string depMainPath;
    std::string depDirUtf8;
    std::string depReason;
};

FixtureBuild& fixtureBuild() {
    static FixtureBuild build;
    return build;
}

std::optional<std::string> compileFixture(const fs::path& dir, const std::string& sourceName,
                                          const std::string& sourceText,
                                          const std::vector<std::pair<std::string, std::string>>& defines,
                                          const std::vector<engine::Library>& libraries,
                                          std::string* reason) {
    engine::LibraryRegistry registry;
    engine::BuildEnvironment env = engine::detectBuildEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
    const std::string validation = env.validationError();
    if (!validation.empty()) {
        *reason = validation;
        return std::nullopt;
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::string text;
    for (const auto& [name, value] : defines) {
        text += "#define " + name + " " + value + "\n";
    }
    text += sourceText;
    writeFile(dir / pathFromUtf8(sourceName), text);
    engine::CompileRequest request;
    request.scratchDir = utf8Path(dir);
    request.sourceFileName = sourceName;
    request.extraIncludeDirs = {std::string(BUILDER_ENGINE_SOURCE_DIR) + "/src/engine/include",
                                std::string(BUILDER_ENGINE_GENERATED_INCLUDE_DIR)};
    env.libraries = libraries;
    std::string error;
    std::optional<engine::CompilePlan> plan = engine::prepareCompile(env, request, &error);
    CHECK(plan.has_value());
    if (!plan) {
        *reason = error;
        return std::nullopt;
    }
    const engine::CompileOutcome outcome = engine::compile(*plan, engine::CancelToken{},
                                                           std::chrono::milliseconds(300000));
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

bool ensureFixtures() {
    FixtureBuild& build = fixtureBuild();
    if (build.attempted) return build.ok;
    build.attempted = true;
    build.dir = unicodeTempDir("runtime-fixture");
    const auto versionDefines = [](const std::string& version, const std::string& identity) {
        return std::vector<std::pair<std::string, std::string>>{
            {"FIXTURE_VERSION_VALUE", "\"" + version + "\""},
            {"FIXTURE_IDENTITY_VALUE", "\"" + identity + "\""},
        };
    };

    build.libPath = compileFixture(build.dir, "fixture.cpp", kFixtureSource,
                                   versionDefines(builder::kVersion, builder::kBuildIdentity), {},
                                   &build.reason).value_or("");
    if (build.libPath.empty()) return false;

    build.compatibleIdentityPath = compileFixture(
        build.dir, "fixture_other_build.cpp", kFixtureSource,
        versionDefines(builder::kVersion, std::string(builder::kBuildIdentity) + "-other-build"), {},
        &build.reason).value_or("");
    if (build.compatibleIdentityPath.empty()) return false;

    build.mismatchIdentityPath = compileFixture(
        build.dir, "fixture_mismatch.cpp", kFixtureSource,
        versionDefines("0.0.9", std::string(builder::kBuildIdentity) + "0"), {},
        &build.reason).value_or("");
    if (build.mismatchIdentityPath.empty()) return false;

    build.noIdentityPath = compileFixture(
        build.dir, "fixture_noidentity.cpp", kFixtureSource,
        {{"FIXTURE_VERSION_VALUE", "\"" + std::string(builder::kVersion) + "\""},
         {"FIXTURE_IDENTITY_VALUE", "\"" + std::string(builder::kBuildIdentity) + "\""},
         {"FIXTURE_NO_IDENTITY", "1"}}, {}, &build.reason).value_or("");
    if (build.noIdentityPath.empty()) return false;

    build.noInterfacePath = compileFixture(
        build.dir, "fixture_nointerface.cpp", kFixtureSource,
        {{"FIXTURE_VERSION_VALUE", "\"" + std::string(builder::kVersion) + "\""},
         {"FIXTURE_IDENTITY_VALUE", "\"" + std::string(builder::kBuildIdentity) + "\""},
         {"FIXTURE_NO_INTERFACE", "1"}}, {}, &build.reason).value_or("");
    if (build.noInterfacePath.empty()) return false;

    build.otherInterfacePath = compileFixture(
        build.dir, "fixture_otherinterface.cpp", kFixtureSource,
        {{"FIXTURE_VERSION_VALUE", "\"" + std::string(builder::kVersion) + "\""},
         {"FIXTURE_IDENTITY_VALUE", "\"" + std::string(builder::kBuildIdentity) + "\""},
         {"FIXTURE_INTERFACE_VALUE", "\"other-interface\""}}, {}, &build.reason).value_or("");
    if (build.otherInterfacePath.empty()) return false;

    build.noProcessPath = compileFixture(
        build.dir, "fixture_noprocess.cpp", kFixtureSource,
        {{"FIXTURE_VERSION_VALUE", "\"" + std::string(builder::kVersion) + "\""},
         {"FIXTURE_IDENTITY_VALUE", "\"" + std::string(builder::kBuildIdentity) + "\""},
         {"FIXTURE_NO_PROCESS", "1"}}, {}, &build.reason).value_or("");
    if (build.noProcessPath.empty()) return false;

    const fs::path depDir = build.dir / pathFromUtf8("의존성 폴더");
    build.depDirUtf8 = utf8Path(depDir);
    std::error_code ec;
    fs::create_directories(depDir, ec);
    const std::string depLibPath = compileFixture(depDir, "fixturedep.cpp", kDepSource, {}, {}, &build.reason)
                                       .value_or("");
    if (depLibPath.empty()) return false;
    engine::LibraryRegistry registry;
    engine::BuildEnvironment env = engine::detectBuildEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
    const std::string suffix = env.sharedLibrarySuffix;
    const fs::path depSourcePath = pathFromUtf8(depLibPath);
    const std::string depFileName = env.isMsvc() ? "fixturedep" + suffix : "libfixturedep" + suffix;
    const fs::path depDest = depDir / pathFromUtf8(depFileName);
    fs::copy_file(depSourcePath, depDest, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
#if defined(_WIN32)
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
        engine::Library depLibrary;
        depLibrary.id = "FixtureDep";
        depLibrary.displayName = "Fixture dependency";
        depLibrary.includeDir = utf8Path(build.dir);
        depLibrary.libraryDir = utf8Path(depDir);
        depLibrary.runtimeDir = utf8Path(depDir);
        depLibrary.libraries = {"fixturedep"};
        depLibrary.available = true;
        build.depMainPath = compileFixture(
            build.dir, "fixture_dep.cpp", kFixtureSource,
            {{"FIXTURE_VERSION_VALUE", "\"" + std::string(builder::kVersion) + "\""},
             {"FIXTURE_IDENTITY_VALUE", "\"" + std::string(builder::kBuildIdentity) + "\""},
             {"FIXTURE_WITH_DEP", "1"}},
            {depLibrary}, &build.reason).value_or("");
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

double fixtureDouble(const std::string& libPath, const char* symbol) {
#if defined(_WIN32)
    const HMODULE module = LoadLibraryW(pathFromUtf8(libPath).wstring().c_str());
    if (!module) return -1.0;
    const auto fn = reinterpret_cast<double (*)()>(GetProcAddress(module, symbol));
    const double value = fn ? fn() : -1.0;
    FreeLibrary(module);
    return value;
#else
    void* handle = ::dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) return -1.0;
    const auto fn = reinterpret_cast<double (*)()>(::dlsym(handle, symbol));
    const double value = fn ? fn() : -1.0;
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

const char* kFixtureInterface = "runtime-fixture-interface";

HostInterface fixtureHost(std::vector<std::string>* logs = nullptr) {
    HostInterface host;
    host.id = kFixtureInterface;
    static int context = 123;
    static const int functions = 1;
    host.functions = &functions;
    host.context = &context;
    (void)logs;
    return host;
}

std::optional<std::string> buildGenerated(const char* tag, const std::string& script, fs::path* dirOut,
                                          const HostProfile& host = {}) {
    const fs::path dir = unicodeTempDir(tag);
    *dirOut = dir;
    engine::LibraryRegistry registry;
    const ScriptEnvironment env = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, host);
    const std::string validation = env.build.validationError();
    if (!validation.empty()) {
        std::fprintf(stderr, "skip generated %s: %s\n", tag, validation.c_str());
        CHECK(removeTempDir(dir));
        return std::nullopt;
    }
    ScriptBuildRequest request;
    request.id = contracts::BuildId{7};
    request.document = contracts::DocumentVersion{contracts::DocumentId{3}, 1};
    request.source = script;
    request.scratchDir = utf8Path(dir / "scratch");
    request.reuseDir = utf8Path(dir / "reuse");
    request.timeout = std::chrono::milliseconds(300000);
    const contracts::BuildResult result = buildScript(env, request);
    if (result.status == contracts::BuildStatus::ToolchainUnavailable) {
        std::fprintf(stderr, "skip generated %s: %s\n", tag, result.logUtf8.c_str());
        CHECK(removeTempDir(dir));
        return std::nullopt;
    }
    if (result.status != contracts::BuildStatus::Succeeded) {
        std::fprintf(stderr, "generated %s build failed status=%d log:\n%s\n", tag,
                     static_cast<int>(result.status), result.logUtf8.c_str());
        CHECK(result.status == contracts::BuildStatus::Succeeded);
        CHECK(removeTempDir(dir));
        return std::nullopt;
    }
    CHECK(!result.artifactPathUtf8.empty());
    return result.artifactPathUtf8;
}

void cleanupDir(const fs::path& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
}

struct HostState {
    std::vector<double> published;
    std::vector<std::string>* events = nullptr;
    bool fail = false;
    int failCalls = 0;
    int inlineCalls = 0;
    int attachCalls = 0;
    int detachCalls = 0;
};

void hostAttachEvent(int attached, void* context) {
    auto* state = static_cast<HostState*>(context);
    if (!state) return;
    if (attached) {
        ++state->attachCalls;
        if (state->events) state->events->push_back("attach");
    } else {
        ++state->detachCalls;
        if (state->events) state->events->push_back("detach");
    }
}

void hostPublish(double value, void* context) {
    static_cast<HostState*>(context)->published.push_back(value);
}

int hostFail(void* context) {
    auto* state = static_cast<HostState*>(context);
    ++state->failCalls;
    return state->fail ? 1 : 0;
}

const void* hostInlineAddress(void* context) {
    ++static_cast<HostState*>(context)->inlineCalls;
    return script_host::inlineStaticObjectAddress();
}

// Host functions must outlive the library; keep one table per state lifetime.
struct HostTable {
    HostState state;
    script_host::Functions functions{&hostPublish, &hostFail, &hostInlineAddress, &hostAttachEvent};
    HostInterface host;

    HostTable() {
        host.id = script_host::interfaceId;
        host.functions = &functions;
        host.context = &state;
    }
};

// ---------------------------------------------------------------------------
// Pure value/validation cases (always run).
// ---------------------------------------------------------------------------

void compatibilityPredicate() {
    CHECK(isCompatible("0.1.0", "0.1.0+g111111111111", "0.1.0", "0.1.0+g111111111111"));
    CHECK(isCompatible("0.0.0", "0.0.0", "0.0.0", "0.0.0"));
    CHECK(!isCompatible("0.1.0", "0.1.0+g111111111111", "0.1.0", "0.1.0+g222222222222"));
    CHECK(!isCompatible("0.1.0", "0.1.0+g111111111111-dirty", "0.1.0", "0.1.0+g111111111111"));
    CHECK(!isCompatible("0.2.0", "0.2.0+g111111111111", "0.1.0", "0.1.0+g111111111111"));
    CHECK(!isCompatible("0.1.0", "0.1.0+g111111111111", "0.2.0", "0.2.0+g111111111111"));

    CHECK(isCompatible("1.0.0", "1.0.0+gabc", "1.2.0", "1.2.0+gxyz"));
    CHECK(isCompatible("1.2.9", "library-build", "1.2.0", "runtime-build"));
    CHECK(isCompatible("1.2.0", "1.2.0", "1.2.0", "1.2.0"));
    CHECK(isCompatible("3.1.0", "a", "3.5.2", "b"));
    CHECK(isCompatible("1.9.9", "x", "1.9.0", "y"));
    CHECK(!isCompatible("1.3.0", "1.3.0", "1.2.0", "1.2.0"));
    CHECK(!isCompatible("1.3.0", "1.3.0+g111", "1.2.9", "1.2.9+g111"));
    CHECK(!isCompatible("2.0.0", "2.0.0", "1.9.0", "1.9.0"));
    CHECK(!isCompatible("2.1.0", "2.1.0", "1.2.0", "1.2.0"));
    CHECK(!isCompatible("0.9.0", "0.9.0", "1.0.0", "1.0.0"));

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
    CHECK(std::string(kProcessSymbolName) == "process_script");
    CHECK(std::string(kVersionSymbolName) == "builder_engine_version");
    CHECK(std::string(kBuildIdentitySymbolName) == "builder_engine_build_identity");
    CHECK(std::string(kInterfaceSymbolName) == "builder_script_interface");
}

// ---------------------------------------------------------------------------
// Fixture-library cases.
// ---------------------------------------------------------------------------

void fixtureLifecycle() {
    if (!fixturesUsable("fixtureLifecycle")) return;
    const std::string& lib = fixtureBuild().libPath;

    std::vector<std::string> logs;
    int context = 123;
    HostInterface host = fixtureHost();
    host.context = &context;
    {
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        const std::vector<RuntimeParameterSpec> specs = {{"Gain", 0.0, 10.0, 2.0, 1}};
        std::string error;
        CHECK(runtime.loadLibrary(lib, {}, specs, host, &error));
        CHECK(error.empty());
        CHECK(runtime.parameterSpecs().size() == 1U);
        CHECK(runtime.getParameter(0) == 2.0);
        runtime.setParameter(0, 4.5);
        CHECK(runtime.getParameter(0) == 4.5);
        CHECK(runtime.getParameter(-1) == 0.0);
        CHECK(runtime.getParameter(99) == 0.0);
        runtime.setParameter(-1, 9.0);
        runtime.setParameter(99, 9.0);
        CHECK(runtime.getParameter(0) == 4.5);
        CHECK(!runtime.isLoaded());

        // Load order: log callback, then set_script_host; @init only later.
        CHECK(fixtureCounter(lib, "fixture_host_attach_calls") == 1);
        CHECK(fixtureCounter(lib, "fixture_host_functions_nonnull") == 1);
        CHECK(fixtureCounter(lib, "fixture_host_context_value") == 123);
        CHECK(logs.size() == 1U && logs[0] == "host attach");

        CHECK(runtime.initialize());
        CHECK(runtime.isLoaded());
        CHECK(fixtureCounter(lib, "fixture_init_calls") == 1);
        CHECK(logs.size() == 2U && logs[1] == "init");

        const unsigned char bytes[] = {4U, 5U, 6U};
        CHECK(runtime.process(bytes, sizeof(bytes)) == ProcessStatus::Completed);
        CHECK(fixtureCounter(lib, "fixture_process_calls") == 1);
        CHECK(fixtureCounter(lib, "fixture_last_param_count") == 1);
        CHECK(fixtureDouble(lib, "fixture_last_param0") == 4.5);
        CHECK(fixtureCounter(lib, "fixture_last_input_bytes") == 3);
        CHECK(fixtureCounter(lib, "fixture_last_input_xor") == (4 ^ 5 ^ 6));

        const double failureMode = 1.0;
        CHECK(runtime.process(&failureMode, sizeof(failureMode)) == ProcessStatus::Failed);
        const double throwMode = 2.0;
        logs.clear();
        CHECK(runtime.process(&throwMode, sizeof(throwMode)) == ProcessStatus::Failed);
        CHECK(logContains(logs, "Runtime exception: fixture boom"));
        CHECK(runtime.isLoaded());

        logs.clear();
        runtime.release();
        CHECK(!runtime.isLoaded());
        CHECK(fixtureCounter(lib, "fixture_release_calls") == 1);
        CHECK(logs.size() == 1U && logs[0] == "release");
        logs.clear();
        runtime.release();
        CHECK(logs.empty());
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Failed);
    }
    {
        Runtime runtime;
        CHECK(runtime.loadLibrary(lib, {}, {}, host));
        CHECK(runtime.initialize());
        CHECK(runtime.isLoaded());
    }
    {
        Runtime runtime;
        CHECK(runtime.loadLibrary(lib, {}, {}, host));
        CHECK(runtime.initialize());
    }
}

void initFailureFixture() {
    if (!fixturesUsable("initFailureFixture")) return;
    const fs::path dir = fixtureBuild().dir / "init-fail";
    std::string reason;
    const std::string path = compileFixture(
        dir, "fixture_init_fail.cpp", kFixtureSource,
        {{"FIXTURE_VERSION_VALUE", "\"" + std::string(builder::kVersion) + "\""},
         {"FIXTURE_IDENTITY_VALUE", "\"" + std::string(builder::kBuildIdentity) + "\""},
         {"FIXTURE_INIT_FAIL", "1"}}, {}, &reason).value_or("");
    if (path.empty()) {
        std::fprintf(stderr, "skip initFailureFixture: %s\n", reason.c_str());
        return;
    }
    std::vector<std::string> logs;
    Runtime runtime;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    HostInterface host = fixtureHost();
    CHECK(runtime.loadLibrary(path, {}, {}, host));
    CHECK(!runtime.initialize());
    CHECK(!runtime.isLoaded());
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Failed);
    runtime.release();
    cleanupDir(dir);
}

void exclusivePathAndRecovery() {
    if (!fixturesUsable("exclusivePathAndRecovery")) return;
    const std::string& lib = fixtureBuild().libPath;
    const fs::path dir = fixtureBuild().dir;
    const std::string recovered = copyLibrary(lib, dir / "recovered_fixture.bin");
    writeFile(pathFromUtf8(recovered), "not a dynamic library");
    std::string error;
    {
        Runtime second;
        HostInterface host = fixtureHost();
        CHECK(!second.loadLibrary(recovered, {}, {}, host, &error));
        CHECK(!error.empty());
    }
    copyLibrary(lib, pathFromUtf8(recovered));
    {
        Runtime second;
        HostInterface host = fixtureHost();
        CHECK(second.loadLibrary(recovered, {}, {}, host, &error));
        CHECK(second.initialize());
        second.release();
    }
    {
        Runtime first;
        HostInterface host = fixtureHost();
        CHECK(first.loadLibrary(lib, {}, {}, host, &error));
        CHECK(first.initialize());
        Runtime rival;
        CHECK(!rival.loadLibrary(lib, {}, {}, host, &error));
        CHECK(error.find("already active") != std::string::npos);
        first.release();
        CHECK(!rival.loadLibrary(lib, {}, {}, host, &error));
    }
    {
        Runtime scoped;
        HostInterface host = fixtureHost();
        CHECK(scoped.loadLibrary(lib, {}, {}, host, &error));
        CHECK(scoped.initialize());
        scoped.release();
    }
}

void sameLibraryAliasIsExclusive() {
#if defined(__APPLE__) || defined(__linux__)
    if (!fixturesUsable("sameLibraryAliasIsExclusive")) return;
    const std::string& lib = fixtureBuild().libPath;
    const fs::path alias = pathFromUtf8(lib + ".hardlink");
    fs::create_hard_link(pathFromUtf8(lib), alias);
    const auto aliasPath = utf8Path(alias);
    std::string error;
    {
        Runtime first;
        HostInterface host = fixtureHost();
        CHECK(first.loadLibrary(lib, {}, {}, host, &error));
        Runtime second;
        CHECK(!second.loadLibrary(aliasPath, {}, {}, host, &error));
        CHECK(error.find("already active") != std::string::npos);
    }
    Runtime second;
    HostInterface host = fixtureHost();
    CHECK(second.loadLibrary(aliasPath, {}, {}, host, &error));
    fs::remove(alias);
#endif
}

void independentLibrariesLoadDuringConcurrentUnloads() {
    if (!fixturesUsable("independentLibrariesLoadDuringConcurrentUnloads")) return;
    const FixtureBuild& build = fixtureBuild();
    std::atomic<bool> start{false};
    auto repeatedlyLoad = [&](const std::string& library, bool& success) {
        while (!start.load()) std::this_thread::yield();
        HostInterface host = fixtureHost();
        for (int iteration = 0; iteration < 50; ++iteration) {
            Runtime runtime;
            if (!runtime.loadLibrary(library, {}, {}, host, nullptr)) {
                success = false;
                return;
            }
            runtime.release();
        }
    };
    bool normal = true;
    bool compatible = true;
    std::thread first(repeatedlyLoad, std::cref(build.libPath), std::ref(normal));
    std::thread second(repeatedlyLoad, std::cref(build.compatibleIdentityPath), std::ref(compatible));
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
    HostInterface host = fixtureHost();
    {
        std::vector<std::string> logs;
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(runtime.loadLibrary(lib, {}, {}, host));
        CHECK(runtime.initialize());
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        const int calls = fixtureCounter(lib, "fixture_process_calls");
        CHECK(calls >= 1);

        CHECK(!runtime.loadLibrary("", {}, {}, host, &error));
        CHECK(error == "Shared-library path is empty.");
        const std::string missing = utf8Path(dir / "missing_lib.dylib");
        CHECK(!runtime.loadLibrary(missing, {}, {}, host, &error));
        CHECK(!error.empty());
        const fs::path invalidPath = dir / "invalid_lib.bin";
        writeFile(invalidPath, "not a dynamic library");
        CHECK(!runtime.loadLibrary(utf8Path(invalidPath), {}, {}, host, &error));

        CHECK(!runtime.loadLibrary(fixtureBuild().noProcessPath, {}, {}, host, &error));
        CHECK(error.find("process_script") != std::string::npos);
        CHECK(error.find("not resolved") != std::string::npos);

        CHECK(!runtime.loadLibrary(fixtureBuild().noIdentityPath, {}, {}, host, &error));
        CHECK(error.find("does not export builder_engine_build_identity") != std::string::npos);

        CHECK(!runtime.loadLibrary(fixtureBuild().noInterfacePath, {}, {}, host, &error));
        CHECK(error.find("does not export builder_script_interface") != std::string::npos);

        CHECK(!runtime.loadLibrary(fixtureBuild().otherInterfacePath, {}, {}, host, &error));
        CHECK(error.find("other-interface") != std::string::npos);
        CHECK(error.find(kFixtureInterface) != std::string::npos);

        CHECK(!runtime.loadLibrary(fixtureBuild().mismatchIdentityPath, {}, {}, host, &error));
        CHECK(error.find("Incompatible generated library") != std::string::npos);
        CHECK(error.find("library version '0.0.9'") != std::string::npos);
        CHECK(error.find(std::string(builder::kBuildIdentity) + "0") != std::string::npos);
        CHECK(error.find(std::string(builder::kBuildIdentity)) != std::string::npos);

        // Every failed load above kept the previous library active.
        CHECK(runtime.isLoaded());
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        CHECK(fixtureCounter(lib, "fixture_process_calls") == calls + 1);

        CHECK(runtime.loadLibrary(fixtureBuild().compatibleIdentityPath, {}, {}, host));
        CHECK(runtime.initialize());
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        runtime.release();
    }
}

void parameterSnapshotsAndConcurrency() {
    if (!fixturesUsable("parameterSnapshotsAndConcurrency")) return;
    const std::string& lib = fixtureBuild().libPath;
    Runtime runtime;
    HostInterface host = fixtureHost();
    const std::vector<RuntimeParameterSpec> specs = {{"Gain", 0.0, 100.0, 2.0, 0}};
    CHECK(runtime.loadLibrary(lib, {}, specs, host));
    CHECK(runtime.initialize());

    runtime.setParameter(0, 65.0);
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
    CHECK(fixtureDouble(lib, "fixture_last_param0") == 65.0);

    // Hammering set/get from another thread while processing never corrupts a
    // snapshot: every observed value is one of the written ones.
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
        if (runtime.process(nullptr, 0) != ProcessStatus::Completed) sawUnknown = true;
        const double value = fixtureDouble(lib, "fixture_last_param0");
        if (value != 65.0 && value != 70.0 && value != 71.0) sawUnknown = true;
    }
    stop.store(true);
    writer.join();
    CHECK(!sawUnknown);
    runtime.release();
}

void unicodePathAndDependency() {
    if (!fixturesUsable("unicodePathAndDependency")) return;
    const FixtureBuild& build = fixtureBuild();
    if (build.depMainPath.empty()) {
        std::fprintf(stderr, "skip unicodePathAndDependency: %s\n", build.depReason.c_str());
        return;
    }
    Runtime runtime;
    HostInterface host = fixtureHost();
    CHECK(runtime.loadLibrary(build.depMainPath, {build.depDirUtf8}, {}, host));
    CHECK(runtime.initialize());
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
    CHECK(fixtureCounter(build.depMainPath, "fixture_dep_value_seen") == 41);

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

void throwingLogCallbackContained() {
    if (!fixturesUsable("throwingLogCallbackContained")) return;
    const std::string& lib = fixtureBuild().libPath;
    Runtime runtime;
    HostInterface host = fixtureHost();
    CHECK(runtime.loadLibrary(lib, {}, {}, host));
    CHECK(runtime.initialize());
    int errors = 0;
    runtime.setLogCallback([&](const std::string&, bool isError) {
        if (isError) {
            ++errors;
            throw std::runtime_error("host logging failed");
        }
    });
    const double throwMode = 2.0;
    bool escaped = false;
    ProcessStatus status = ProcessStatus::Completed;
    try {
        status = runtime.process(&throwMode, sizeof(throwMode));
    } catch (...) {
        escaped = true;
    }
    CHECK(!escaped);
    CHECK(status == ProcessStatus::Failed);
    CHECK(errors == 1);
    runtime.setLogCallback([](const std::string&, bool) {});
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
    runtime.release();
}

// ---------------------------------------------------------------------------
// Generated-script cases.
// ---------------------------------------------------------------------------

const char* kHostScript = R"SCRIPT(
#include <stdexcept>
int gain = 2; // @interactive-range(0, 10)
@init
cout << "init" << endl;
@endinit
const double first = in.value(0);
if (in.fail()) {
    throw std::runtime_error("host requested failure");
}
in.publish(first * gain);
@release
cout << "release" << endl;
@endrelease
)SCRIPT";

void generatedHostInputAndPublish() {
    fs::path dir;
    const auto lib = buildGenerated("runtime-host-input", kHostScript, &dir, testHostProfile());
    if (!lib) return;

    std::vector<std::string> logs;
    HostTable table;
    Runtime runtime;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(runtime.loadLibrary(*lib, {}, specsOf(kHostScript), table.host));
    CHECK(runtime.initialize());
    CHECK(logContains(logs, "init"));
    runtime.setParameter(0, 3.0);

    double input = 2.5;
    CHECK(runtime.process(&input, sizeof(input)) == ProcessStatus::Completed);
    CHECK(table.state.published.size() == 1U && table.state.published[0] == 7.5);

    table.state.fail = true;
    logs.clear();
    CHECK(runtime.process(&input, sizeof(input)) == ProcessStatus::Failed);
    CHECK(logContains(logs, "Script exception: host requested failure"));
    CHECK(table.state.published.size() == 1U);

    table.state.fail = false;
    input = 4.0;
    CHECK(runtime.process(&input, sizeof(input)) == ProcessStatus::Completed);
    CHECK(table.state.published.size() == 2U && table.state.published[1] == 12.0);

    logs.clear();
    runtime.release();
    CHECK(logContains(logs, "release"));
    logs.clear();
    runtime.release();
    CHECK(logs.empty());
    cleanupDir(dir);
}

const char* kVisibilityScript = R"SCRIPT(
const void* source = script_host::additionalSourceInlineStaticAddress();
const void* script = script_host::inlineStaticObjectAddress();
const void* host = in.hostInlineStaticAddress();
in.publish(source != host ? 1.0 : 0.0);
in.publish(script != host ? 1.0 : 0.0);
)SCRIPT";

void hiddenVisibilitySeparatesInlineStatics() {
    fs::path dir;
    const auto lib = buildGenerated("runtime-visibility", kVisibilityScript, &dir, testHostProfile());
    if (!lib) return;
    HostTable table;
    Runtime runtime;
    CHECK(runtime.loadLibrary(*lib, {}, {}, table.host));
    CHECK(runtime.initialize());
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
    CHECK(table.state.inlineCalls == 1);
    CHECK(table.state.published.size() == 2U);
    if (table.state.published.size() == 2U) {
        CHECK(table.state.published[0] == 1.0);
        CHECK(table.state.published[1] == 1.0);
    }
    runtime.release();
    cleanupDir(dir);
}

void generatedHostAttachLifecycle() {
    const char* scriptA = R"SCRIPT(
@init
cout << "A init" << endl;
@endinit
in.publish(1.0);
@release
cout << "A release" << endl;
@endrelease
)SCRIPT";
    const char* scriptB = R"SCRIPT(
@init
cout << "B init" << endl;
@endinit
in.publish(2.0);
@release
cout << "B release" << endl;
@endrelease
)SCRIPT";
    fs::path dirA, dirB;
    const auto libA = buildGenerated("runtime-attach-a", scriptA, &dirA, testHostProfile());
    const auto libB = buildGenerated("runtime-attach-b", scriptB, &dirB, testHostProfile());
    if (!libA || !libB) {
        if (!dirA.empty()) cleanupDir(dirA);
        if (!dirB.empty()) cleanupDir(dirB);
        return;
    }
    std::vector<std::string> events;
    HostTable table;
    table.state.events = &events;
    {
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { events.push_back(message); });
        const std::vector<RuntimeParameterSpec> specs = specsOf(scriptA);
        CHECK(runtime.loadLibrary(*libA, {}, specs, table.host));
        CHECK(table.state.attachCalls == 1 && table.state.detachCalls == 0);
        CHECK(runtime.initialize());
        const double input = 0.0;
        CHECK(runtime.process(&input, sizeof(input)) == ProcessStatus::Completed);

        // Replacing the library releases A, detaches the host and attaches B.
        CHECK(runtime.loadLibrary(*libB, {}, specs, table.host));
        CHECK(table.state.attachCalls == 2 && table.state.detachCalls == 1);
        CHECK(events == std::vector<std::string>({"attach", "A init", "A release", "detach", "attach"}));
        CHECK(runtime.initialize());
        runtime.release();
        CHECK(table.state.detachCalls == 1);
        CHECK(events.size() >= 2U && events[events.size() - 1] == "B release");
    }
    // Destruction closes B: the null host call comes after @release.
    CHECK(table.state.attachCalls == 2 && table.state.detachCalls == 2);
    CHECK(events.size() >= 2U && events[events.size() - 2] == "B release"
          && events[events.size() - 1] == "detach");
    cleanupDir(dirA);
    cleanupDir(dirB);
}

void generatedInterfaceMismatchKeepsPrevious() {
    fs::path dirA, dirB;
    HostProfile profileA = testHostProfile();
    HostProfile profileB = profileA;
    profileB.interfaceId = "other-script-host-interface";
    const auto libA = buildGenerated("runtime-interface-a", kHostScript, &dirA, profileA);
    const auto libB = buildGenerated("runtime-interface-b", kHostScript, &dirB, profileB);
    if (!libA || !libB) {
        if (!dirA.empty()) cleanupDir(dirA);
        if (!dirB.empty()) cleanupDir(dirB);
        return;
    }
    HostTable table;
    Runtime runtime;
    CHECK(runtime.loadLibrary(*libA, {}, specsOf(kHostScript), table.host));
    CHECK(runtime.initialize());
    double input = 1.0;
    CHECK(runtime.process(&input, sizeof(input)) == ProcessStatus::Completed);
    CHECK(table.state.published.size() == 1U);

    std::string error;
    CHECK(!runtime.loadLibrary(*libB, {}, specsOf(kHostScript), table.host, &error));
    CHECK(error.find(profileB.interfaceId) != std::string::npos);
    CHECK(error.find(script_host::interfaceId) != std::string::npos);
    CHECK(runtime.isLoaded());
    input = 2.0;
    CHECK(runtime.process(&input, sizeof(input)) == ProcessStatus::Completed);
    CHECK(table.state.published.size() == 2U && table.state.published[1] == 4.0);
    runtime.release();
    cleanupDir(dirA);
    cleanupDir(dirB);
}

void generatedLifecycleAndFailures() {
    const char* lifecycleScript = R"SCRIPT(
#include <stdexcept>
int calls = 0;
@init
cout << "init ran" << endl;
@endinit
++calls;
if (calls == 1) throw std::runtime_error("first invocation fails");
cout << "completed " << calls << endl;
@release
cout << "release ran after " << calls << " invocations" << endl;
@endrelease
)SCRIPT";
    fs::path dir;
    const auto lib = buildGenerated("runtime-lifecycle", lifecycleScript, &dir);
    if (lib) {
        std::vector<std::string> logs;
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(runtime.loadLibrary(*lib, {}, {}, HostInterface{}));
        CHECK(runtime.initialize());
        CHECK(logContains(logs, "init ran"));
        logs.clear();
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Failed);
        CHECK(logContains(logs, "Script exception: first invocation fails"));
        CHECK(runtime.isLoaded());
        logs.clear();
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        CHECK(logContains(logs, "completed 2"));
        logs.clear();
        runtime.release();
        CHECK(logContains(logs, "release ran after 2 invocations"));
        cleanupDir(dir);
    }

    const char* initFailureScript = R"SCRIPT(
#include <stdexcept>
@init
throw std::runtime_error("init boom");
@endinit
int value = 1; (void)value;
)SCRIPT";
    fs::path failDir;
    const auto failLib = buildGenerated("runtime-init-fail", initFailureScript, &failDir);
    if (failLib) {
        std::vector<std::string> logs;
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(runtime.loadLibrary(*failLib, {}, {}, HostInterface{}));
        CHECK(!runtime.initialize());
        CHECK(!runtime.isLoaded());
        CHECK(logContains(logs, "init boom"));
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Failed);
        runtime.release();
        cleanupDir(failDir);
    }
}

void generatedReloadPreservesOnlyValidParameters() {
    const std::string before =
        "int level = 1; // @interactive-range(0, 10)\n"
        "int other = 1; // @interactive-range(0, 10)\n"
        "(void)(level + other);\n";
    const std::string after =
        "int level = 2; // @interactive-range(0, 4)\n"
        "int other = 2; // @interactive-range(0, 4)\n"
        "(void)(level + other);\n";
    fs::path oldDir, newDir;
    const auto oldLibrary = buildGenerated("runtime-before-reload", before, &oldDir);
    const auto newLibrary = buildGenerated("runtime-after-reload", after, &newDir);
    if (oldLibrary && newLibrary) {
        Runtime runtime;
        CHECK(runtime.loadLibrary(*oldLibrary, {}, specsOf(before), HostInterface{}));
        CHECK(runtime.initialize());
        runtime.setParameter(0, 8);
        runtime.setParameter(1, 3);
        CHECK(runtime.loadLibrary(*newLibrary, {}, specsOf(after), HostInterface{}));
        CHECK(runtime.initialize());
        CHECK(runtime.getParameter(0) == 2);
        CHECK(runtime.getParameter(1) == 3);
        runtime.release();
    }
    if (!oldDir.empty()) cleanupDir(oldDir);
    if (!newDir.empty()) cleanupDir(newDir);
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
)SCRIPT";

void generatedWrapperFlush() {
    fs::path dir;
    const auto lib = buildGenerated("runtime-wrapper-flush", kWrapperFlushScript, &dir);
    if (!lib) return;
    std::vector<std::pair<std::string, bool>> logs;
    Runtime runtime;
    runtime.setLogCallback([&](const std::string& message, bool isError) {
        logs.emplace_back(message, isError);
    });
    CHECK(runtime.loadLibrary(*lib, {}, {}, HostInterface{}));
    CHECK(runtime.initialize());
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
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
)SCRIPT",
        R"SCRIPT(
const std::string text = R"example(first
#include "not_there.hpp"
  last
)example";
if (text != "first\n#include \"not_there.hpp\"\n  last\n") throw std::runtime_error("raw text differs");
cout << "raw include preserved" << endl;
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
const std::string body = R"example(body
  body
)example";
if (preamble != "first\n  second\n\nthird\n"
    || initialized != "init\n  body\n" || body != "body\n  body\n")
    throw std::runtime_error("raw text differs");
cout << "raw indentation preserved" << endl;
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
)SCRIPT",
        R"SCRIPT(
#include <iomanip> // example: \
#include "not_there.hpp"
#include <sstream>
std::ostringstream value;
value << std::setw(3) << 7;
if (value.str() != "  7") throw std::runtime_error("header not available");
cout << "include spliced line comment preserved" << endl;
)SCRIPT"
    };
    const char* expected[] = {"comment preserved", "raw include preserved", "raw indentation preserved",
                              "include trailing block comment preserved", "include spliced line comment preserved"};
    for (std::size_t i = 0; i < std::size(scripts); ++i) {
        fs::path dir;
        const auto lib = buildGenerated("runtime-literal-includes", scripts[i], &dir);
        if (!lib) continue;
        std::vector<std::string> logs;
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool isError) {
            CHECK(!isError);
            logs.push_back(message);
        });
        CHECK(runtime.loadLibrary(*lib, {}, {}, HostInterface{}));
        CHECK(runtime.initialize());
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        CHECK(logContains(logs, expected[i]));
        runtime.release();
        if (i == 2U) CHECK(logContains(logs, "release preserved"));
        cleanupDir(dir);
    }
}

const char* kThreadedLogScript = R"SCRIPT(
#include <thread>
#include <vector>
#include <stdexcept>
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
)SCRIPT";

void generatedThreadedLogLines() {
    fs::path dir;
    const auto lib = buildGenerated("runtime-threaded-log", kThreadedLogScript, &dir);
    if (!lib) return;
    std::mutex logMutex;
    std::vector<std::string> logs;
    std::vector<std::string> errorLogs;
    Runtime runtime;
    runtime.setLogCallback([&](const std::string& message, bool isError) {
        std::lock_guard<std::mutex> lock(logMutex);
        (isError ? errorLogs : logs).push_back(message);
    });
    CHECK(runtime.loadLibrary(*lib, {}, {}, HostInterface{}));
    CHECK(runtime.initialize());
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);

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
    std::sort(tails.begin(), tails.end());
    CHECK(tails == std::vector<std::string>({"main-tail", "worker-tail"}));
    CHECK(sawHex);
    CHECK(sawHexDigit);
    {
        std::lock_guard<std::mutex> lock(logMutex);
        logs.clear();
    }
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
    {
        std::lock_guard<std::mutex> lock(logMutex);
        CHECK(logs.size() == 1U && logs[0] == "ff");
    }
    runtime.release();
    cleanupDir(dir);
}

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
(void)(rounded + tenth + wide + single + whole + wrapped + wrappedInt + plain);
)SCRIPT";

void generatedLiteralDefaultsMatchCompiler() {
    CHECK(parseParameters(kLiteralDefaultsScript).size() == 7U);
    fs::path dir;
    const auto lib = buildGenerated("runtime-literal-defaults", kLiteralDefaultsScript, &dir);
    if (!lib) return;
    std::vector<std::string> logs;
    Runtime runtime;
    runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
    CHECK(runtime.loadLibrary(*lib, {}, {}, HostInterface{}));
    CHECK(runtime.initialize());
    CHECK(logContains(logs, "defaults 11111111"));
    runtime.release();
    cleanupDir(dir);
}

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
        const auto lib = buildGenerated(lifecycle ? "runtime-types-lifecycle" : "runtime-types", script, &dir);
        if (!lib) return;
        std::vector<std::string> logs;
        Runtime runtime;
        runtime.setLogCallback([&](const std::string& message, bool) { logs.push_back(message); });
        CHECK(runtime.loadLibrary(*lib, {}, specsOf(script), HostInterface{}));
        CHECK(runtime.initialize());
        runtime.setParameter(0, static_cast<double>(0.1f));
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        CHECK(logContains(logs, "types float double int bool default 1 changed 0"));
        runtime.setParameter(0, 0.3);
        CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
        CHECK(logContains(logs, "types float double int bool default 0 changed 1"));
        runtime.release();
        cleanupDir(dir);
    }
}

void neutralDefaultTemplateRuns() {
    const std::string script = document::defaultTemplate();
    fs::path dir;
    const auto lib = buildGenerated("runtime-default-template", script, &dir);
    if (!lib) return;
    Runtime runtime;
    CHECK(runtime.loadLibrary(*lib, {}, {}, HostInterface{}));
    CHECK(runtime.initialize());
    CHECK(runtime.process(nullptr, 0) == ProcessStatus::Completed);
    runtime.release();
    cleanupDir(dir);
}

} // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    compatibilityPredicate();
    fixtureLifecycle();
    initFailureFixture();
    exclusivePathAndRecovery();
    sameLibraryAliasIsExclusive();
    independentLibrariesLoadDuringConcurrentUnloads();
    transactionalLoadAndCompatibility();
    parameterSnapshotsAndConcurrency();
    unicodePathAndDependency();
    throwingLogCallbackContained();
    generatedHostInputAndPublish();
    generatedHostAttachLifecycle();
    hiddenVisibilitySeparatesInlineStatics();
    generatedInterfaceMismatchKeepsPrevious();
    generatedLifecycleAndFailures();
    generatedReloadPreservesOnlyValidParameters();
    generatedWrapperFlush();
    generatedLiteralIncludes();
    generatedThreadedLogLines();
    generatedLiteralDefaultsMatchCompiler();
    generatedParameterTypesMatchDeclarations();
    neutralDefaultTemplateRuns();

    if (fixtureBuild().attempted) {
        cleanupDir(fixtureBuild().dir);
    }
    if (g_failures != 0) {
        std::fprintf(stderr, "runtime_tests: %d failure(s)\n", g_failures);
    }
    return g_failures == 0 ? 0 : 1;
}
