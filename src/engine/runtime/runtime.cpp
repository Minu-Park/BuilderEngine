#include "builder/script/runtime.hpp"

#include "runtime/library_loader.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <utility>

namespace builder::script {

namespace {

struct SemanticVersion {
    unsigned long long major = 0;
    unsigned long long minor = 0;
    unsigned long long patch = 0;
};

// Strict MAJOR.MINOR.PATCH: exactly three non-empty decimal components and
// nothing else. Oversized components are malformed rather than wrapping.
[[nodiscard]] bool parseSemanticVersion(std::string_view text, SemanticVersion* out) noexcept
{
    unsigned long long parts[3] = {0U, 0U, 0U};
    std::size_t part = 0;
    std::size_t digits = 0;
    unsigned long long value = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : '.';
        if (c == '.') {
            if (digits == 0U || part >= 3U) return false;
            parts[part++] = value;
            value = 0;
            digits = 0;
            continue;
        }
        if (c < '0' || c > '9') return false;
        if (value > 100000000000000000ULL) return false;
        value = value * 10U + static_cast<unsigned long long>(c - '0');
        ++digits;
    }
    if (part != 3U) return false; // the sentinel '.' flushed the last component
    *out = SemanticVersion{parts[0], parts[1], parts[2]};
    return true;
}

[[nodiscard]] bool isBlank(std::string_view text) noexcept
{
    if (text.empty()) return true;
    // Paths are ASCII for the empty check; any non-ASCII byte is non-blank.
    for (const unsigned char ch : text) {
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') continue;
        if (ch >= 0x80U) return false;
        return false;
    }
    return true;
}

} // namespace

bool isCompatible(std::string_view libraryVersion, std::string_view libraryIdentity,
                  std::string_view runtimeVersion, std::string_view runtimeIdentity)
{
    SemanticVersion library{};
    SemanticVersion runtime{};
    if (!parseSemanticVersion(libraryVersion, &library)
        || !parseSemanticVersion(runtimeVersion, &runtime)) {
        return false;
    }
    if (libraryIdentity.empty() || runtimeIdentity.empty()) {
        return false;
    }
    if (runtime.major == 0U) {
        // Pre-1.0: only the exact build that generated the library loads.
        return libraryIdentity == runtimeIdentity;
    }
    // From 1.0.0: same major, library minor not newer than the runtime's;
    // patch and build identity do not take part.
    return library.major == runtime.major && library.minor <= runtime.minor;
}

Runtime::Runtime() = default;

Runtime::~Runtime()
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);
    releaseCurrentLibrary();
}

bool Runtime::isLoaded() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _processFunc != nullptr && _lifecycleInitialized && !_lifecycleFailed;
}

std::vector<RuntimeParameterSpec> Runtime::parameterSpecs() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _specs;
}

double Runtime::getParameter(const int index) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (index >= 0 && index < static_cast<int>(_paramValues.size())) {
        return _paramValues[static_cast<std::size_t>(index)];
    }
    return 0.0;
}

void Runtime::setParameter(const int index, const double value)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (index >= 0 && index < static_cast<int>(_paramValues.size())) {
        _paramValues[static_cast<std::size_t>(index)] = value;
    }
}

void Runtime::setLogCallback(LogCallback callback)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _logCallback = std::move(callback);
}

bool Runtime::loadLibrary(
    const std::string& path,
    const std::vector<std::string>& dependencyDirectories,
    const std::vector<RuntimeParameterSpec>& specs,
    const HostInterface& host,
    std::string* error)
{
    if (isBlank(path)) {
        if (error) {
            *error = "Shared-library path is empty.";
        }
        return false;
    }

    std::string loadError;
    auto loader = detail::LibraryLoader::load(path, dependencyDirectories, &loadError);
    if (!loader) {
        if (error) {
            *error = loadError.empty()
                ? "Failed to load generated script library."
                : loadError;
        }
        return false;
    }

    void* processFunc = loader->resolve(kProcessSymbolName);
    if (!processFunc) {
        if (error) {
            *error = std::string("Entry point '") + kProcessSymbolName + "' not resolved in library.";
        }
        return false;
    }

    void* versionFunc = loader->resolve(kVersionSymbolName);
    if (!versionFunc) {
        if (error) {
            *error = "The library does not export builder_engine_version; expected version '"
                + std::string(builder::kVersion) + "' (build identity '"
                + std::string(builder::kBuildIdentity) + "').";
        }
        return false;
    }
    void* buildIdentityFunc = loader->resolve(kBuildIdentitySymbolName);
    if (!buildIdentityFunc) {
        if (error) {
            *error = "The library does not export builder_engine_build_identity; expected build identity '"
                + std::string(builder::kBuildIdentity) + "'.";
        }
        return false;
    }
    const char* libraryVersionPtr = reinterpret_cast<VersionFunc>(versionFunc)();
    const char* libraryIdentityPtr = reinterpret_cast<BuildIdentityFunc>(buildIdentityFunc)();
    const std::string_view libraryVersion = libraryVersionPtr != nullptr ? libraryVersionPtr : "";
    const std::string_view libraryIdentity = libraryIdentityPtr != nullptr ? libraryIdentityPtr : "";
    if (!isCompatible(libraryVersion, libraryIdentity, builder::kVersion, builder::kBuildIdentity)) {
        if (error) {
            SemanticVersion parsed{};
            if (!parseSemanticVersion(libraryVersion, &parsed)) {
                *error = "The library reports a malformed builder_engine_version '"
                    + std::string(libraryVersionPtr != nullptr ? libraryVersionPtr : "(null)")
                    + "'; expected MAJOR.MINOR.PATCH (runtime version '"
                    + std::string(builder::kVersion) + "').";
            } else {
                *error = "Incompatible generated library: library version '"
                    + std::string(libraryVersion) + "' (build identity '"
                    + std::string(libraryIdentity) + "') is not compatible with runtime version '"
                    + std::string(builder::kVersion) + "' (build identity '"
                    + std::string(builder::kBuildIdentity) + "').";
            }
        }
        return false;
    }

    void* interfaceFunc = loader->resolve(kInterfaceSymbolName);
    if (!interfaceFunc) {
        if (error) {
            *error = "The library does not export builder_script_interface; expected interface id '"
                + host.id + "'.";
        }
        return false;
    }
    const char* libraryInterfacePtr = reinterpret_cast<InterfaceFunc>(interfaceFunc)();
    const std::string_view libraryInterface = libraryInterfacePtr != nullptr ? libraryInterfacePtr : "";
    if (libraryInterface != host.id) {
        if (error) {
            *error = "Script library interface id '" + std::string(libraryInterface)
                + "' does not match the host interface id '" + host.id + "'.";
        }
        return false;
    }

    void* logSetupFunc = loader->resolve(kLogCallbackSymbolName);
    void* hostSetupFunc = loader->resolve(kHostSymbolName);
    void* initializeFunc = loader->resolve(kInitializeSymbolName);
    void* releaseFunc = loader->resolve(kReleaseSymbolName);
    if (!logSetupFunc) {
        if (error) *error = "The library does not export set_script_log_callback.";
        return false;
    }
    if (!hostSetupFunc) {
        if (error) *error = "The library does not export set_script_host.";
        return false;
    }
    if (!initializeFunc) {
        if (error) *error = "The library does not export initialize_script.";
        return false;
    }
    if (!releaseFunc) {
        if (error) *error = "The library does not export release_script.";
        return false;
    }

    SetScriptLogCallbackFunc setLogCallback = reinterpret_cast<SetScriptLogCallbackFunc>(logSetupFunc);
    SetScriptHostFunc setHost = reinterpret_cast<SetScriptHostFunc>(hostSetupFunc);

    std::unique_lock<std::mutex> executionLock(_executionMutex);
    releaseCurrentLibrary();

    {
        std::lock_guard<std::mutex> lock(_mutex);
        _loader = std::move(loader);
        _processFunc = reinterpret_cast<ProcessScriptFunc>(processFunc);
        _versionFunc = reinterpret_cast<VersionFunc>(versionFunc);
        _buildIdentityFunc = reinterpret_cast<BuildIdentityFunc>(buildIdentityFunc);
        _initializeFunc = reinterpret_cast<InitializeScriptFunc>(initializeFunc);
        _releaseFunc = reinterpret_cast<ReleaseScriptFunc>(releaseFunc);
        _setLogCallback = setLogCallback;
        _setHost = setHost;
        _lifecycleNeedsRelease = _loader != nullptr;
        _lifecycleInitialized = false;
        _lifecycleFailed = false;

        const std::vector<RuntimeParameterSpec> oldSpecs = _specs;
        _specs = specs;
        std::vector<double> newValues(specs.size(), 0.0);
        for (std::size_t i = 0; i < specs.size(); ++i) {
            bool found = false;
            for (std::size_t j = 0; j < oldSpecs.size(); ++j) {
                if (oldSpecs[j].name == specs[i].name && j < _paramValues.size()) {
                    const auto value = _paramValues[j];
                    if (value >= specs[i].minValue && value <= specs[i].maxValue) {
                        newValues[i] = value;
                        found = true;
                        break;
                    }
                }
            }
            if (!found) {
                newValues[i] = specs[i].defaultValue;
            }
        }
        _paramValues = std::move(newValues);
    }

    // Install the log callback first, then the host interface; @init runs
    // later in initialize().
    try {
        setLogCallback(&Runtime::dispatchScriptLog, this);
        setHost(host.functions, host.context);
    } catch (...) {
        dispatchLog("Script library setup exception.", true);
    }
    return true;
}

bool Runtime::initialize()
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);

    InitializeScriptFunc initializeFunc = nullptr;
    LogCallback logCallback;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_processFunc || _lifecycleFailed) {
            return false;
        }
        if (_lifecycleInitialized) {
            return true;
        }
        initializeFunc = _initializeFunc;
        logCallback = _logCallback;
        _lifecycleNeedsRelease = true;
    }

    if (!initializeFunc) {
        std::lock_guard<std::mutex> lock(_mutex);
        _lifecycleInitialized = true;
        return true;
    }

    try {
        // The generated entry point catches script exceptions itself, reports
        // the reason through the log callback, and returns a failure status.
        if (initializeFunc() == kStatusOk) {
            std::lock_guard<std::mutex> lock(_mutex);
            _lifecycleInitialized = true;
            return true;
        }
    } catch (const std::exception& exception) {
        if (logCallback) {
            logCallback(std::string("Script initialization exception: ") + exception.what(), true);
        }
    } catch (...) {
        if (logCallback) {
            logCallback("Unknown exception caught during script initialization.", true);
        }
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _lifecycleInitialized = false;
    _lifecycleFailed = true;
    return false;
}

void Runtime::release()
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);
    releaseLifecycle();
}

ProcessStatus Runtime::process(const void* input, const std::uint64_t inputBytes)
{
    std::unique_lock<std::mutex> executionLock(_executionMutex);

    ProcessScriptFunc activeFunc = nullptr;
    std::array<double, 16> inlineValues{};
    std::vector<double> overflowValues;
    const double* valuePtr = nullptr;
    std::size_t valueCount = 0U;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_processFunc || !_lifecycleInitialized || _lifecycleFailed) {
            return ProcessStatus::Failed;
        }
        activeFunc = _processFunc;
        valueCount = _paramValues.size();
        if (valueCount <= inlineValues.size()) {
            std::copy_n(_paramValues.data(), valueCount, inlineValues.data());
            valuePtr = valueCount == 0U ? nullptr : inlineValues.data();
        } else {
            overflowValues = _paramValues;
            valuePtr = overflowValues.data();
        }
    }

    if (!activeFunc) {
        return ProcessStatus::Failed;
    }
    try {
        const std::int32_t status = activeFunc(
            input, inputBytes, valuePtr, static_cast<std::int32_t>(valueCount));
        return status == kStatusOk ? ProcessStatus::Completed : ProcessStatus::Failed;
    } catch (const std::exception& exception) {
        dispatchLog("Runtime exception: ", exception.what(), true);
        return ProcessStatus::Failed;
    } catch (...) {
        dispatchLog("Unknown runtime exception caught during execution.", true);
        return ProcessStatus::Failed;
    }
}

void Runtime::releaseCurrentLibrary()
{
    releaseLifecycle();

    SetScriptHostFunc detachHost = nullptr;
    SetScriptLogCallbackFunc detachLog = nullptr;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        detachHost = _setHost;
        detachLog = _setLogCallback;
        _setHost = nullptr;
        _setLogCallback = nullptr;
    }
    // The host detach runs with the log callback still installed so a host may
    // report what it does; neither setter may run under _mutex (a host callback
    // can log, and dispatchLog takes that mutex).
    if (detachHost) {
        try { detachHost(nullptr, nullptr); } catch (...) {}
    }
    if (detachLog) {
        try { detachLog(nullptr, nullptr); } catch (...) {}
    }

    std::shared_ptr<detail::LibraryLoader> oldLoader;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        oldLoader = std::move(_loader);
        _processFunc = nullptr;
        _versionFunc = nullptr;
        _buildIdentityFunc = nullptr;
        _initializeFunc = nullptr;
        _releaseFunc = nullptr;
        _lifecycleNeedsRelease = false;
        _lifecycleInitialized = false;
        _lifecycleFailed = false;
    }
    oldLoader.reset();
}

void Runtime::releaseLifecycle()
{
    ReleaseScriptFunc releaseFunc = nullptr;
    LogCallback logCallback;
    bool shouldRelease = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        shouldRelease = _lifecycleNeedsRelease;
        _lifecycleNeedsRelease = false;
        _lifecycleInitialized = false;
        _lifecycleFailed = false;
        releaseFunc = _releaseFunc;
        logCallback = _logCallback;
    }

    if (!shouldRelease || !releaseFunc) {
        return;
    }

    try {
        // A failure status means `@release` threw. The generated entry point
        // has already reported the reason and ended the lifecycle.
        static_cast<void>(releaseFunc());
    } catch (const std::exception& exception) {
        if (logCallback) {
            logCallback(std::string("Script release exception: ") + exception.what(), true);
        }
    } catch (...) {
        if (logCallback) {
            logCallback("Unknown exception caught during script release.", true);
        }
    }
}

void Runtime::dispatchLog(const std::string_view message, const bool isError) noexcept
{
    try {
        LogCallback callback;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            callback = _logCallback;
        }
        if (callback) {
            callback(std::string(message), isError);
        }
    } catch (...) {
    }
}

void Runtime::dispatchLog(const std::string_view prefix, const std::string_view detail,
                          const bool isError) noexcept
{
    try {
        std::string message(prefix);
        message.append(detail);
        dispatchLog(message, isError);
    } catch (...) {
    }
}

void Runtime::dispatchScriptLog(
    const char* message,
    const int isError,
    void* userData)
{
    auto* self = static_cast<Runtime*>(userData);
    if (!self || !message || message[0] == '\0') {
        return;
    }
    // Generated code calls this through a C function pointer; dispatchLog
    // is noexcept, so logging never unwinds into the script.
    self->dispatchLog(std::string_view(message), isError != 0);
}

} // namespace builder::script
