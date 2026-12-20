#pragma once

// Private native-library loader for the script runtime. Qt-free port of
// the Playground `src/Script/Runtime/DynamicLibraryLoader`: exclusive
// canonical-path ownership, dependency-directory preparation (PATH on
// every platform, persistent AddDllDirectory registrations on Windows),
// and serialized setup. The mapping itself is dlopen/dlsym/dlclose on
// POSIX and LoadLibraryW/GetProcAddress/FreeLibrary on Windows.

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace builder::script::detail {

class LibraryLoader final {
public:
    /**
     * @brief Reserves and loads a dynamic library for one runtime session.
     * @param path Dynamic-library path (UTF-8) to load.
     * @param dependencyDirectories Runtime dependency directories to register before loading.
     * @param error Optional destination for a load or path-occupancy error.
     * @return The owning loader, or `nullptr` when the path is occupied or loading fails.
     */
    static std::shared_ptr<LibraryLoader> load(
        const std::string& path,
        const std::vector<std::string>& dependencyDirectories = {},
        std::string* error = nullptr);

    /**
     * @brief Unloads the library and releases its path and native-mapping reservations.
     */
    ~LibraryLoader();

    LibraryLoader(const LibraryLoader&) = delete;
    LibraryLoader& operator=(const LibraryLoader&) = delete;

    /**
     * @brief Resolves an exported symbol while the library remains loaded.
     * @param symbol Null-terminated exported symbol name.
     * @return The resolved address, or `nullptr` when unavailable.
     * @note The returned address remains valid only while this loader is retained.
     */
    void* resolve(const char* symbol);

private:
    explicit LibraryLoader(std::string path);

    std::string _path;
    std::string _occupancyKey;
    bool _ownsOccupancy = false;
    bool _ownsHandle = false;
    void* _handle = nullptr;
    mutable std::mutex _mutex;
};

} // namespace builder::script::detail
