#pragma once

// Qt-free, transport-agnostic script runtime: generated-library loading
// and invocation, @init/@release lifecycle, parameters and logging.
// BuilderEngine passes the host's bytes and function table through and
// knows the meaning of neither; isolation and transport stay with the host.
// See `docs/architecture.md`.

#include "builder/script/abi.hpp"
#include "builder/version.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// The native loader is a private implementation detail
// (`src/engine/runtime/library_loader.hpp`, never installed); the
// destructor and methods that touch it live in runtime.cpp, where the
// complete type is visible.
namespace builder::script::detail {
class LibraryLoader;
}

namespace builder::script {

/**
 * @brief Decides whether a generated library may be loaded by a runtime.
 * @details Pure predicate over the exported semantic versions
 * (`MAJOR.MINOR.PATCH`) and full build identities (`builder::kVersion` /
 * `builder::kBuildIdentity` on the runtime side, the library's own
 * `builder_engine_version` / `builder_engine_build_identity` exports on the
 * library side). Missing (empty) or malformed versions or identities are
 * never compatible. From 1.0.0 onward the rule is: a runtime accepts a
 * library from the same major whose minor is not newer than its own
 * (patch and build identity are ignored). Before 1.0.0 only an exact
 * build-identity match is accepted, because pre-1.0 minors may break
 * anything. `Runtime::loadLibrary` applies this predicate transactionally.
 */
[[nodiscard]] bool isCompatible(std::string_view libraryVersion, std::string_view libraryIdentity,
                                std::string_view runtimeVersion, std::string_view runtimeIdentity);

/** @brief One interactive parameter exposed by a generated script runtime. */
struct RuntimeParameterSpec
{
    std::string name;
    double minValue = 0.0;
    double maxValue = 100.0;
    double defaultValue = 0.0;
    int decimals = 0;
};

/** @brief The host's part of a script library: an interface id and an opaque C function table. */
struct HostInterface
{
    std::string id;                  // must equal the id the library reports
    const void* functions = nullptr; // both valid until the library is closed
    void* context = nullptr;
};

/** @brief Result of one script invocation. What the script published is known only to the host. */
enum class ProcessStatus : std::uint8_t { Completed, Failed };

/**
 * @brief Owns one generated script library and exposes a neutral runtime API.
 *
 * The runtime knows the script lifecycle, parameters and log callback; the
 * host's bytes and function table pass through untouched.
 */
class Runtime final
{
public:
    using LogCallback = std::function<void(const std::string&, bool)>;

    /** Creates an empty runtime with no loaded library. */
    Runtime();

    /** Releases lifecycle callbacks and unloads any owned library. */
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    /** @return true when a library is loaded and its lifecycle is initialized. */
    [[nodiscard]] bool isLoaded() const;

    /** @return A thread-safe snapshot of the current interactive parameters. */
    [[nodiscard]] std::vector<RuntimeParameterSpec> parameterSpecs() const;

    /** @param index Parameter index. @return Current value or zero when invalid. */
    [[nodiscard]] double getParameter(int index) const;

    /** @param index Parameter index. @param value New parameter value. */
    void setParameter(int index, double value);

    /** @param callback Receives runtime log text (UTF-8) and its error flag. */
    void setLogCallback(LogCallback callback);

    /**
     * Loads a generated library transactionally and installs its generated
     * callbacks. The library is accepted only when its exported version and
     * build identity are compatible with this runtime's compiled-in
     * `builder::kVersion` / `builder::kBuildIdentity` (see `isCompatible`)
     * and its `builder_script_interface` equals `host.id`; a rejected load
     * leaves the previous library untouched. On success the log callback is
     * installed, then `set_script_host` is called with `host.functions` and
     * `host.context`; `initialize()` runs the lifecycle later. After
     * `@release` returns and before the library is closed (replacement or
     * destruction), `set_script_host` is called again with two null pointers. A same-name
     * parameter retains its previous value only if it fits the new range;
     * otherwise the replacement definition's default is used.
     * @param path Shared-library path (UTF-8).
     * @param dependencyDirectories Runtime dependency directories.
     * @param specs Interactive parameter definitions.
     * @param host Host interface id and function table.
     * @param error Optional failure detail.
     * @return true when the new library was installed.
     */
    bool loadLibrary(
        const std::string& path,
        const std::vector<std::string>& dependencyDirectories,
        const std::vector<RuntimeParameterSpec>& specs,
        const HostInterface& host,
        std::string* error = nullptr);

    /**
     * Runs the generated `@init` lifecycle and activates processing.
     * @return false when `@init` reported a failure; the script explains it through the log callback.
     */
    bool initialize();

    /** Runs the generated `@release` lifecycle without unloading the library. */
    void release();

    /**
     * Invokes the generated `process_script` entry point.
     * @param input Host-owned input bytes for this invocation; may be null when
     *        inputBytes is zero. Valid for the call duration.
     * @param inputBytes Size of input in bytes.
     * @return Completed when the script returned success, Failed when it reported
     *         failure, the runtime is not ready, or an exception escaped the native call.
     */
    ProcessStatus process(const void* input, std::uint64_t inputBytes);

private:
    /** Status returned by generated entry points on success; other values report failure. */
    static constexpr std::int32_t kStatusOk = 0;
    using ProcessScriptFunc = std::int32_t (*)(
        const void* input, std::uint64_t inputBytes, const double* params, std::int32_t paramCount);
    using InterfaceFunc = const char* (*)();
    using VersionFunc = const char* (*)();
    using BuildIdentityFunc = const char* (*)();
    using InitializeScriptFunc = std::int32_t (*)();
    using ReleaseScriptFunc = std::int32_t (*)();
    using ScriptLogCallbackFunc = void (*)(const char* message, int isError, void* userData);
    using SetScriptLogCallbackFunc = void (*)(ScriptLogCallbackFunc callback, void* userData);
    using SetScriptHostFunc = void (*)(const void* functions, void* context);

    void releaseCurrentLibrary();
    void releaseLifecycle();
    // Never throws: a throwing host log callback (or a failed allocation
    // here) must not unwind into the script or replace a status result.
    void dispatchLog(std::string_view message, bool isError) noexcept;
    void dispatchLog(std::string_view prefix, std::string_view detail, bool isError) noexcept;

    static void dispatchScriptLog(const char* message, int isError, void* userData);

    std::shared_ptr<detail::LibraryLoader> _loader;
    ProcessScriptFunc _processFunc = nullptr;
    VersionFunc _versionFunc = nullptr;
    BuildIdentityFunc _buildIdentityFunc = nullptr;
    InitializeScriptFunc _initializeFunc = nullptr;
    ReleaseScriptFunc _releaseFunc = nullptr;
    SetScriptLogCallbackFunc _setLogCallback = nullptr;
    SetScriptHostFunc _setHost = nullptr;
    std::vector<RuntimeParameterSpec> _specs;
    std::vector<double> _paramValues;
    LogCallback _logCallback;
    mutable std::mutex _mutex;
    std::mutex _executionMutex;
    bool _lifecycleNeedsRelease = false;
    bool _lifecycleInitialized = false;
    bool _lifecycleFailed = false;
};

} // namespace builder::script
