#include "runtime/library_loader.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <cstdlib>
#endif

namespace fs = std::filesystem;

namespace builder::script::detail {
namespace {

// Serialize native open/close with their occupancy updates. Handle values can
// be recycled as soon as native close returns. Keep reservations visible
// through close, including to library hooks reentering on the same thread.
struct ActiveLibraryPaths {
    std::recursive_mutex mutex;
    std::set<std::string> values;
    std::set<void*> handles;
};

// Serializes process-global dynamic-library search-path changes.
// Windows directory registrations remain alive for the process lifetime
// so libraries loaded through this helper can continue to resolve their
// dependencies after this setup call returns.
struct ProcessRuntimePaths {
    std::mutex mutex;
#ifdef _WIN32
    std::set<std::string> registeredDirectories;
    std::vector<DLL_DIRECTORY_COOKIE> directoryCookies;
    bool searchPolicyConfigured = false;
#endif
};

ProcessRuntimePaths& processRuntimePaths() {
    static ProcessRuntimePaths paths;
    return paths;
}

ActiveLibraryPaths& activeLibraryPaths() {
    static ActiveLibraryPaths paths;
    return paths;
}

#if defined(_WIN32)
// UTF-8 -> wide. Paths handed to Win32 APIs must not go through the ANSI
// code page, which mangles non-ANSI directory names.
std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (needed <= 0) return std::wstring(utf8.begin(), utf8.end());
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), needed);
    if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    return wide;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, out.data(), needed, nullptr, nullptr);
    if (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

fs::path pathFromUtf8(const std::string& utf8) {
    return fs::path(utf8ToWide(utf8));
}

// path::string() converts through the ANSI code page on Windows, which
// throws or mangles non-ANSI names; go through the wide form instead.
std::string pathToUtf8(const fs::path& path) {
    return wideToUtf8(path.wstring());
}

// Native ('\') separators in a UTF-8 path string.
std::string toNativeSeparators(const std::string& utf8) {
    std::string native = utf8;
    std::replace(native.begin(), native.end(), '/', '\\');
    return native;
}

std::string foldCase(const std::string& utf8) {
    std::wstring wide = utf8ToWide(utf8);
    for (wchar_t& ch : wide) {
        ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
    }
    return wideToUtf8(wide);
}

std::string formatLastError() {
    const DWORD code = GetLastError();
    if (code == ERROR_SUCCESS) return {};
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    if (length == 0 || !buffer) return {};
    std::wstring wide(buffer, length);
    LocalFree(buffer);
    while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L' ')) {
        wide.pop_back();
    }
    return wideToUtf8(wide);
}
#else
fs::path pathFromUtf8(const std::string& utf8) {
    return fs::path(utf8);
}

std::string pathToUtf8(const fs::path& path) {
    return path.string();
}

std::string foldCase(const std::string& utf8) {
    std::string folded = utf8;
    for (char& ch : folded) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return folded;
}
#endif

// Absolute, lexically cleaned path string (UTF-8). Existing prefixes are
// canonicalized by weakly_canonical; the reservation key below uses full
// canonicalization when the file exists, as the Playground loader did.
std::string cleanAbsolutePath(const std::string& path) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(pathFromUtf8(path), ec);
    if (ec) return path;
    const fs::path cleaned = fs::weakly_canonical(absolute, ec);
    return ec ? pathToUtf8(absolute) : pathToUtf8(cleaned);
}

// Stable key for exclusive library-path ownership: the canonical path
// when available, otherwise a cleaned absolute path.
std::string canonicalLibraryKey(const std::string& path) {
    std::error_code ec;
    fs::path key = fs::canonical(pathFromUtf8(path), ec);
    if (ec) {
        key = fs::weakly_canonical(fs::absolute(pathFromUtf8(path), ec), ec);
        if (ec) return path;
    }
    std::string result = pathToUtf8(key);
#if defined(_WIN32)
    result = foldCase(result);
#endif
    return result;
}

bool reserveLibraryPath(const std::string& key) {
    ActiveLibraryPaths& paths = activeLibraryPaths();
    return paths.values.insert(key).second;
}

bool reserveLibraryHandle(void* handle) {
    ActiveLibraryPaths& paths = activeLibraryPaths();
    return paths.handles.insert(handle).second;
}

void releaseLibraryOccupancy(const std::string& key, void* handle) {
    ActiveLibraryPaths& paths = activeLibraryPaths();
    paths.values.erase(key);
    if (handle) paths.handles.erase(handle);
}

bool isDirectory(const std::string& path) {
    std::error_code ec;
    return fs::is_directory(pathFromUtf8(path), ec);
}

std::vector<std::string> splitPath(const std::string& joined, char separator) {
    std::vector<std::string> values;
    std::size_t begin = 0;
    while (begin <= joined.size()) {
        const std::size_t end = joined.find(separator, begin);
        const std::size_t stop = end == std::string::npos ? joined.size() : end;
        if (stop > begin) values.push_back(joined.substr(begin, stop - begin));
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return values;
}

std::string joinPath(const std::vector<std::string>& values, char separator) {
    std::string joined;
    for (const std::string& value : values) {
        if (!joined.empty()) joined += separator;
        joined += value;
    }
    return joined;
}

#ifdef _WIN32
std::string processPath() {
    const DWORD needed = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (needed == 0) return {};
    std::wstring wide(needed, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"PATH", wide.data(), needed);
    wide.resize(copied);
    return wideToUtf8(wide);
}

void setProcessPath(const std::string& joined) {
    const std::wstring wide = utf8ToWide(toNativeSeparators(joined));
    SetEnvironmentVariableW(L"PATH", wide.c_str());
}
#else
std::string processPath() {
    const char* value = std::getenv("PATH");
    return value ? value : "";
}

void setProcessPath(const std::string& joined) {
    ::setenv("PATH", joined.c_str(), 1);
}
#endif

// Prepends existing dependency directories to the process PATH.
// The caller must hold processRuntimePaths().mutex.
void prependProcessPathUnlocked(const std::vector<std::string>& directories) {
    if (directories.empty()) return;

    const char separator =
#ifdef _WIN32
        ';';
#else
        ':';
#endif
    std::vector<std::string> values = splitPath(processPath(), separator);
    std::set<std::string> normalized;
    for (const std::string& value : values) {
        normalized.insert(foldCase(cleanAbsolutePath(value)));
    }

    // Reverse order so the directories end up in the caller's order.
    for (auto it = directories.rbegin(); it != directories.rend(); ++it) {
        if (!isDirectory(*it)) continue;
        const std::string cleanPath = cleanAbsolutePath(*it);
        const std::string key = foldCase(cleanPath);
        if (normalized.count(key) != 0) continue;
        values.insert(values.begin(), cleanPath);
        normalized.insert(key);
    }

    setProcessPath(joinPath(values, separator));
}

#ifdef _WIN32
// Registers persistent Windows DLL search directories.
// The caller must hold processRuntimePaths().mutex.
void registerDependencyDirectoriesUnlocked(const std::vector<std::string>& directories) {
    ProcessRuntimePaths& paths = processRuntimePaths();
    if (!paths.searchPolicyConfigured) {
        // AddDllDirectory permits more than one runtime folder. SetDllDirectory
        // accepts only one, so it can hide a library's adjacent bin directory.
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS);
        paths.searchPolicyConfigured = true;
    }

    for (const std::string& directory : directories) {
        if (!isDirectory(directory)) continue;
        // Registered keys stay UTF-8; case folding mirrors the Playground
        // loader's case-folded clean paths.
        const std::string cleanPath = cleanAbsolutePath(directory);
        const std::string key = foldCase(cleanPath);
        if (paths.registeredDirectories.count(key) != 0) continue;

        const std::wstring wide = utf8ToWide(toNativeSeparators(cleanPath));
        const DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(wide.c_str());
        if (cookie) {
            paths.registeredDirectories.insert(key);
            paths.directoryCookies.push_back(cookie);
        }
    }
}
#endif

// Applies process-wide runtime search paths as one serialized update.
// The process environment and Windows DLL-directory registry are shared
// by all loaders, so neither update may race with another loader setup.
void prepareProcessRuntimePaths(const std::vector<std::string>& directories) {
    if (directories.empty()) return;

    ProcessRuntimePaths& paths = processRuntimePaths();
    std::lock_guard<std::mutex> lock(paths.mutex);
    prependProcessPathUnlocked(directories);
#ifdef _WIN32
    registerDependencyDirectoriesUnlocked(directories);
#endif
}

} // namespace

LibraryLoader::LibraryLoader(std::string path)
    : _path(std::move(path)) {}

LibraryLoader::~LibraryLoader() {
    const std::lock_guard<std::recursive_mutex> lifecycle(activeLibraryPaths().mutex);
    void* handle = nullptr;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        handle = std::exchange(_handle, nullptr);
    }
    if (handle) {
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(handle));
#else
        dlclose(handle);
#endif
    }
    if (_ownsOccupancy) {
        releaseLibraryOccupancy(_occupancyKey, _ownsHandle ? handle : nullptr);
    }
}

std::shared_ptr<LibraryLoader> LibraryLoader::load(
    const std::string& path,
    const std::vector<std::string>& dependencyDirectories,
    std::string* error) {
    std::string occupancyKey = canonicalLibraryKey(path);
    // Declare the lock first so failure paths close any acquired native
    // reference and release their reservation before another thread enters.
    const std::lock_guard<std::recursive_mutex> lifecycle(activeLibraryPaths().mutex);
    auto loader = std::shared_ptr<LibraryLoader>(new LibraryLoader(path));
    loader->_occupancyKey = std::move(occupancyKey);
    if (!reserveLibraryPath(loader->_occupancyKey)) {
        const std::string loadError =
            "The dynamic library is already active in this process: " + loader->_occupancyKey;
        if (error) {
            *error = loadError;
        }
        std::fprintf(stderr, "[DynamicLibraryLoader] Refusing duplicate library path: %s\n",
                     loader->_occupancyKey.c_str());
        return nullptr;
    }
    loader->_ownsOccupancy = true;

    prepareProcessRuntimePaths(dependencyDirectories);

#if defined(_WIN32)
    // Plain LoadLibraryW, as QLibrary does: dependencies resolve through the
    // process search order, which is the registered user directories once a
    // host has supplied dependency directories, and the standard order
    // (including PATH) before that.
    const std::wstring wide = utf8ToWide(path);
    HMODULE module = LoadLibraryW(wide.c_str());
    loader->_handle = module;
    if (!module) {
        const std::string loadError = formatLastError();
        if (error) {
            *error = loadError;
        }
        std::fprintf(stderr, "[DynamicLibraryLoader] Failed to load library: %s Error: %s\n",
                     path.c_str(), loadError.c_str());
        // The loader destructs with this return, releasing the reservation.
        return nullptr;
    }
#else
    ::dlerror();
    void* handle = ::dlopen(path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    loader->_handle = handle;
    if (!handle) {
        const char* detail = ::dlerror();
        const std::string loadError = detail ? detail : "";
        if (error) {
            *error = loadError;
        }
        std::fprintf(stderr, "[DynamicLibraryLoader] Failed to load library: %s Error: %s\n",
                     path.c_str(), loadError.c_str());
        return nullptr;
    }
#endif
    // Distinct canonical paths (for example, hard links) can still name the
    // same native mapping, whose callback and script state are shared.
    if (!reserveLibraryHandle(loader->_handle)) {
        if (error) *error = "The dynamic library is already active in this process: " + loader->_occupancyKey;
        return nullptr;
    }
    loader->_ownsHandle = true;
    return loader;
}

void* LibraryLoader::resolve(const char* symbol) {
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_handle || !symbol) {
        return nullptr;
    }
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(_handle), symbol));
#else
    return ::dlsym(_handle, symbol);
#endif
}

} // namespace builder::script::detail
