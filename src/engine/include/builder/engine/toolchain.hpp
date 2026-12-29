#pragma once

// Toolchain, library registry and compile planning (Minu-Park/Playground#1053
// P2). Qt-free public API; the implementation lives in the private platform
// layer. Strings are UTF-8; paths use '/' separators on every platform.
//
// Threading: LibraryRegistry is not synchronized and belongs to one owner
// thread. Detection, validation and compile() may block (file system,
// vswhere, compiler) and must run on a worker thread, never a UI thread.

#include "builder/contracts/build.hpp"
#include "builder/engine/process.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace builder::engine {

// Tool locations chosen by the host. An empty field keeps platform discovery
// (PATH, vswhere, Windows Kits). The engine never infers a host install
// layout (no application-directory probing): a host that bundles tools
// passes their paths here.
struct ToolPaths {
    std::string compiler;              // clang-cl / clang++ / g++ executable
    std::string languageServer;        // clangd executable
    std::string windowsSdk;            // Windows SDK root (Windows only)
    std::string toolchainInstallHint;  // appended to missing-toolchain errors
};

// Values a host takes from its own build (e.g. CMAKE_CXX_COMPILER). All
// optional; detection fills what is empty.
struct ToolchainDefaults {
    std::string compiler;
    std::string compilerId;           // "Clang", "AppleClang", "GNU", "MSVC"
    std::string sharedLibrarySuffix;  // ".dylib", ".so", ".dll"
};

// One configured include/link/runtime library. Paths are explicit; the
// registry never probes system locations. `includeDir` and `runtimeDir` may
// hold several directories separated by '|'.
struct Library {
    std::string id;
    std::string displayName;
    std::string includeDir;
    std::string libraryDir;
    std::string runtimeDir;
    std::vector<std::string> libraries;         // link names or -l flags; one leading -l is stripped
                                                // before validation and linking
    std::vector<std::string> signatureHeaders;  // headers that must exist
    bool available = false;                     // set by the registry
};

struct LibraryValidation {
    bool ok = false;
    std::string errorDetail;
};

// Validation stages for the active platform; validateLibrary runs all and
// returns the first failure.
LibraryValidation validateLibraryPaths(const Library& library);
LibraryValidation validateLinkLibraries(const Library& library);
LibraryValidation validateRuntimeLibraries(const Library& library);
LibraryValidation validateLibrary(const Library& library);

// Host-owned library registry (not a process-wide singleton). Persistence
// uses an INI file under the BuilderEngine keys
// (`BuilderEngine/Libraries/List`, `BuilderEngine/Libraries/<id>/...`,
// `BuilderEngine/LastBrowseDirectory`); the legacy CodeEditor keys are
// neither read nor migrated. An empty path keeps the registry in memory.
class LibraryRegistry {
public:
    explicit LibraryRegistry(std::string settingsFilePath = {});
    ~LibraryRegistry();
    LibraryRegistry(const LibraryRegistry&) = delete;
    LibraryRegistry& operator=(const LibraryRegistry&) = delete;

    const std::string& settingsFilePath() const noexcept;

    // Replaces memory state with the persisted entries, then resolves them.
    void load();
    // Persists current entries (no-op for an in-memory registry).
    void save();
    // Why the entries of the last write are not in the settings file; empty
    // when it succeeded. Memory keeps the entries either way.
    const std::string& saveError() const noexcept;
    // Recomputes availability; reports entries whose availability changed.
    void resolveAll();

    bool isAvailable(const std::string& id) const;
    std::optional<Library> library(const std::string& id) const;
    std::vector<Library> libraries() const;           // ordered by id
    std::vector<Library> availableLibraries() const;  // ordered by id
    std::vector<std::string> libraryIds() const;      // ordered
    // Unique existing runtime directories of available entries, in order.
    std::vector<std::string> runtimeDirectories() const;

    // Mutations persist, resolve and notify.
    void addOrUpdate(const Library& library);
    void remove(const std::string& id);
    void setLibraries(const std::vector<Library>& libraries);  // later duplicates win
    void clear();

    std::string lastBrowseDirectory() const;
    void setLastBrowseDirectory(const std::string& directory);

    // Increments on every change of entries or availability. Part of the
    // build environment fingerprint.
    std::uint64_t revision() const noexcept;

    // Called on the owner thread after a mutation or resolve that changed
    // something. `changedIds` lists entries whose content or availability
    // changed; it is empty for a whole-registry replacement.
    using ChangeHandler = std::function<void(const std::vector<std::string>& changedIds)>;
    void setChangeHandler(ChangeHandler handler);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Windows MSVC + Windows SDK locations for clang-cl builds. Empty on other
// platforms.
struct WindowsToolchain {
    std::string msvcIncludeDir;
    std::string msvcLibDir;
    std::string sdkUcrtIncludeDir;
    std::string sdkUmIncludeDir;
    std::string sdkSharedIncludeDir;
    std::string sdkUcrtLibDir;
    std::string sdkUmLibDir;

    bool hasMsvc() const;
    bool hasSdk() const;
    bool isComplete() const;
    std::vector<std::string> includeDirectories() const;
    std::vector<std::string> libraryDirectories() const;
    // INCLUDE/LIB/PATH-style variables for a compiler process.
    std::vector<std::pair<std::string, std::string>> environment() const;
    std::string diagnosticSummary() const;
};

// Uncached detection (vswhere, registry, Windows Kits, `tools.windowsSdk`).
WindowsToolchain detectWindowsToolchain(const ToolPaths& tools);
// User-facing message for an incomplete toolchain, including the hint.
std::string windowsToolchainError(const WindowsToolchain& toolchain, const ToolPaths& tools);

// Resolved compiler, platform and library paths for one compile.
struct BuildEnvironment {
    std::string compilerPath;
    std::string compilerId;
    std::string sharedLibrarySuffix;
    std::vector<std::string> extraIncludeDirs;
    std::vector<Library> libraries;  // available entries at detection time
    std::vector<std::string> systemIncludeDirs;
    std::vector<std::string> systemLibDirs;
    std::vector<std::pair<std::string, std::string>> processEnvironment;  // added to the compiler's
    std::string toolchainError;  // set by detection when the platform toolchain is incomplete

    bool isMsvc() const;
    bool isClangCl() const;
    // Empty when usable; otherwise a user-facing reason.
    std::string validationError() const;
};

// Detects a compiler (tools.compiler, then defaults, then platform search)
// and takes the registry's available libraries. Blocking.
BuildEnvironment detectBuildEnvironment(const ToolPaths& tools,
                                        const ToolchainDefaults& defaults,
                                        const LibraryRegistry& registry);

// Stable 64-bit fingerprint of everything that changes compiler output:
// compiler path and id, suffix, include/library dirs, ordered library entries and
// `salt` (e.g. the BuilderEngine build identity). Same inputs give the same value on
// every run and platform.
contracts::EnvironmentId environmentFingerprint(const BuildEnvironment& environment,
                                                const std::string& salt = {});

enum class CompileOutputKind : std::uint8_t {
    SharedLibrary,
    Object,
};

// One compile of an already written translation unit into a shared library
// or an object file.
struct CompileRequest {
    std::string scratchDir;
    std::string sourceFileName;  // relative to scratchDir, or an absolute path
    std::vector<std::string> extraIncludeDirs;
    CompileOutputKind outputKind = CompileOutputKind::SharedLibrary;
    std::vector<std::string> objectFiles;  // extra objects linked into a shared library
};

// Concrete compiler invocation produced from a request.
struct CompilePlan {
    std::string workingDirectory;
    std::string sourcePath;
    std::string outputPath;
    std::string outputFileName;
    std::string compilerPath;
    std::vector<std::string> arguments;
    std::vector<std::pair<std::string, std::string>> environment;
};

// Pure planning; no process is started. Empty error string on success.
std::optional<CompilePlan> prepareCompile(const BuildEnvironment& environment,
                                          const CompileRequest& request,
                                          std::string* error = nullptr);

struct CompileOutcome {
    ProcessStatus status = ProcessStatus::FailedToStart;
    int exitCode = -1;
    std::string log;  // stdout, then stderr; maxLogBytes in total
    bool logTruncated = false;
    std::string libraryPath;  // plan.outputPath when the compile succeeded
    std::string error;        // start failure or crash detail
    bool succeeded() const { return status == ProcessStatus::Exited && exitCode == 0; }
};

// Runs the plan on the calling worker thread. Cancellation and timeout
// terminate the whole compiler process tree.
CompileOutcome compile(const CompilePlan& plan,
                       const CancelToken& cancel = CancelToken(),
                       std::chrono::milliseconds timeout = std::chrono::milliseconds(0),
                       std::size_t maxLogBytes = 1u << 20);

} // namespace builder::engine
