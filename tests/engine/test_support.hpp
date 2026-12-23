#pragma once

#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <TlHelp32.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <cstring>
#include <libproc.h>
#include <sys/sysctl.h>
#endif

inline int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

inline long long currentProcessIdForTests() {
#if defined(_WIN32)
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(::getpid());
#endif
}

inline bool pidAlive(long long pid) {
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!process) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD exitCode = 0;
    const bool ok = GetExitCodeProcess(process, &exitCode) != FALSE;
    CloseHandle(process);
    return ok && exitCode == STILL_ACTIVE;
#else
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#endif
}

// Freezes a process so it cannot answer requests (POSIX SIGSTOP; Windows:
// every thread suspended via a Toolhelp snapshot). Pair with resumeProcess().
inline bool freezeProcess(long long pid) {
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return false;
    bool suspendedAny = false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != static_cast<DWORD>(pid)) continue;
            if (HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID)) {
                if (SuspendThread(thread) != static_cast<DWORD>(-1)) suspendedAny = true;
                CloseHandle(thread);
            }
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return suspendedAny;
#else
    return ::kill(pid_t(pid), SIGSTOP) == 0;
#endif
}

inline bool resumeProcess(long long pid) {
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return false;
    bool resumedAny = false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != static_cast<DWORD>(pid)) continue;
            if (HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID)) {
                DWORD previous = 0;
                do {
                    previous = ResumeThread(thread);
                } while (previous > 1);
                if (previous != static_cast<DWORD>(-1)) resumedAny = true;
                CloseHandle(thread);
            }
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return resumedAny;
#else
    return ::kill(pid_t(pid), SIGCONT) == 0;
#endif
}

// Force-kills a process by pid (POSIX SIGKILL; Windows TerminateProcess).
inline bool killProcessByPid(long long pid) {
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!process) return false;
    const bool ok = TerminateProcess(process, 1) != FALSE;
    CloseHandle(process);
    return ok;
#else
    return ::kill(pid_t(pid), SIGKILL) == 0;
#endif
}

#if defined(_WIN32)
// Pids of processes whose executable file name matches `exe` (snapshot).
inline std::vector<long long> processIdsByExeName(const std::string& exe) {
    std::vector<long long> result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return result;
    PROCESSENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Process32First(snapshot, &entry)) {
        do {
            std::string name(entry.szExeFile);
            const bool matches = name.size() == exe.size() &&
                                 std::equal(name.begin(), name.end(), exe.begin(), [](char a, char b) {
                                     return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                                 });
            if (matches) result.push_back(static_cast<long long>(entry.th32ProcessID));
        } while (Process32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
}

// Pids of processes whose parent pid is `parentPid` (snapshot).
inline std::vector<long long> childProcessIdsOf(long long parentPid) {
    std::vector<long long> result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return result;
    PROCESSENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Process32First(snapshot, &entry)) {
        do {
            if (static_cast<long long>(entry.th32ParentProcessID) == parentPid)
                result.push_back(static_cast<long long>(entry.th32ProcessID));
        } while (Process32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
}

// Pids in `rootPid`'s descendant tree whose executable file name matches any
// entry in `exeNames` (single atomic Toolhelp snapshot). Scoped to the test's
// own process tree so parallel CTest suites do not interfere with each other.
inline std::vector<long long> descendantProcessIdsByExeNames(
    long long rootPid, const std::vector<std::string>& exeNames) {
    struct Entry {
        long long pid = 0;
        long long parentPid = 0;
        std::string exe;
    };
    std::vector<Entry> all;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return {};
    PROCESSENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Process32First(snapshot, &entry)) {
        do {
            all.push_back({
                static_cast<long long>(entry.th32ProcessID),
                static_cast<long long>(entry.th32ParentProcessID),
                std::string(entry.szExeFile),
            });
        } while (Process32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);

    std::vector<long long> queue{rootPid};
    std::vector<long long> visited{rootPid};
    std::vector<long long> result;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const long long parent = queue[i];
        for (const Entry& e : all) {
            if (e.parentPid != parent) continue;
            if (std::find(visited.begin(), visited.end(), e.pid) != visited.end()) continue;
            visited.push_back(e.pid);
            queue.push_back(e.pid);
            const bool matches = std::any_of(exeNames.begin(), exeNames.end(), [&](const std::string& exe) {
                return e.exe.size() == exe.size() &&
                       std::equal(e.exe.begin(), e.exe.end(), exe.begin(), [](char a, char b) {
                           return std::tolower(static_cast<unsigned char>(a))
                               == std::tolower(static_cast<unsigned char>(b));
                       });
            });
            if (matches) result.push_back(e.pid);
        }
    }
    return result;
}
#elif defined(__APPLE__)
inline std::string macosProcessArgv(long long pid) {
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(pid)};
    std::size_t size = 0;
    if (::sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size <= sizeof(int)) return {};
    std::vector<char> buf(size);
    if (::sysctl(mib, 3, buf.data(), &size, nullptr, 0) != 0 || size <= sizeof(int)) return {};
    int argc = 0;
    std::memcpy(&argc, buf.data(), sizeof(int));
    if (argc <= 0) return {};
    std::size_t pos = sizeof(int);
    // Skip exec_path and any padding NULs before argv[0].
    while (pos < size && buf[pos] != '\0') ++pos;
    while (pos < size && buf[pos] == '\0') ++pos;
    std::string joined;
    for (int i = 0; i < argc && pos < size; ++i) {
        const std::size_t start = pos;
        while (pos < size && buf[pos] != '\0') ++pos;
        if (!joined.empty()) joined.push_back(' ');
        joined.append(buf.data() + start, pos - start);
        if (pos < size) ++pos;
    }
    return joined;
}

// Pids in `rootPid`'s descendant tree whose argv contains `argsNeedle`
// (in-process Darwin libproc/sysctl snapshot — no fork/popen FD inheritance).
inline std::vector<long long> descendantProcessIdsMatchingArgs(
    long long rootPid, const std::string& argsNeedle) {
    const int estimated = ::proc_listallpids(nullptr, 0);
    if (estimated <= 0) return {};
    std::vector<pid_t> pids(static_cast<std::size_t>(estimated) * 2 + 64, 0);
    const int count = ::proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    if (count <= 0) return {};
    pids.resize(std::min(static_cast<std::size_t>(count), pids.size()));

    struct Entry {
        long long pid = 0;
        long long parentPid = 0;
    };
    std::vector<Entry> all;
    all.reserve(pids.size());
    for (pid_t pid : pids) {
        if (pid <= 0) continue;
        proc_bsdshortinfo info{};
        if (::proc_pidinfo(pid, PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof(info))
            == static_cast<int>(sizeof(info))) {
            all.push_back({static_cast<long long>(pid), static_cast<long long>(info.pbsi_ppid)});
        }
    }

    std::vector<long long> queue{rootPid};
    std::vector<long long> visited{rootPid};
    std::vector<long long> result;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const long long parent = queue[i];
        for (const Entry& e : all) {
            if (e.parentPid != parent) continue;
            if (std::find(visited.begin(), visited.end(), e.pid) != visited.end()) continue;
            visited.push_back(e.pid);
            queue.push_back(e.pid);
            const std::string argv = macosProcessArgv(e.pid);
            if (argv.find(argsNeedle) != std::string::npos) result.push_back(e.pid);
        }
    }
    return result;
}
#else
// Pids in `rootPid`'s descendant tree whose /proc/<pid>/cmdline contains
// `argsNeedle` (in-process /proc walk — no fork/popen FD inheritance).
inline std::vector<long long> descendantProcessIdsMatchingArgs(
    long long rootPid, const std::string& argsNeedle) {
    struct Entry {
        long long pid = 0;
        long long parentPid = 0;
    };
    std::vector<Entry> all;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            continue;
        }
        long long pid = 0;
        try {
            pid = std::stoll(name);
        } catch (...) {
            continue;
        }
        std::ifstream statIn(entry.path() / "stat");
        if (!statIn) continue;
        std::string statLine;
        std::getline(statIn, statLine);
        const std::size_t rparen = statLine.rfind(')');
        if (rparen == std::string::npos || rparen + 2 >= statLine.size()) continue;
        std::istringstream iss(statLine.substr(rparen + 2));
        char state = '\0';
        long long ppid = 0;
        if (iss >> state >> ppid) all.push_back({pid, ppid});
    }

    std::vector<long long> queue{rootPid};
    std::vector<long long> visited{rootPid};
    std::vector<long long> result;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const long long parent = queue[i];
        for (const Entry& e : all) {
            if (e.parentPid != parent) continue;
            if (std::find(visited.begin(), visited.end(), e.pid) != visited.end()) continue;
            visited.push_back(e.pid);
            queue.push_back(e.pid);
            std::ifstream cmdIn("/proc/" + std::to_string(e.pid) + "/cmdline", std::ios::binary);
            if (!cmdIn) continue;
            std::string cmd((std::istreambuf_iterator<char>(cmdIn)), std::istreambuf_iterator<char>());
            for (char& ch : cmd) {
                if (ch == '\0') ch = ' ';
            }
            if (cmd.find(argsNeedle) != std::string::npos) result.push_back(e.pid);
        }
    }
    return result;
}
#endif

// Cross-platform helper returning compiler pids in `rootPid`'s descendant tree.
inline std::vector<long long> descendantCompilerProcessIds(
    long long rootPid,
    const std::string& posixArgsNeedle,
    const std::vector<std::string>& windowsExeNames) {
#if defined(_WIN32)
    (void)posixArgsNeedle;
    return descendantProcessIdsByExeNames(rootPid, windowsExeNames);
#else
    (void)windowsExeNames;
    return descendantProcessIdsMatchingArgs(rootPid, posixArgsNeedle);
#endif
}

// UTF-8 bytes of a path, for values handed to the engine (its API is UTF-8)
// and to child processes. POSIX: the native string already is.
inline std::string utf8Path(const std::filesystem::path& path) {
#if defined(_WIN32)
    const std::wstring wide = path.wstring();
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return path.string();
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, out.data(), needed, nullptr, nullptr);
    if (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
#else
    return path.string();
#endif
}

// Builds a path from UTF-8 text. POSIX: the native string already is.
// Windows: std::filesystem's narrow-string constructor uses the ANSI code
// page and rejects or mangles UTF-8 Korean/emoji directory names, so go
// through UTF-16 explicitly.
inline std::filesystem::path pathFromUtf8(const std::string& utf8) {
#if defined(_WIN32)
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (needed > 0) {
        std::wstring wide(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), needed);
        if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
        return std::filesystem::path(wide);
    }
    return std::filesystem::path(utf8);
#else
    return std::filesystem::path(utf8);
#endif
}

// Waits until `pred` holds or `ms` elapse; returns pred().
inline bool waitUntil(const std::function<bool()>& pred, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

inline std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss; ss << in.rdbuf(); return ss.str();
}

inline void writeFile(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary); out << text;
}

// Removes a temporary test directory, retrying briefly on transient Windows
// sharing/handle teardown delays after compiler or helper subprocesses exit.
inline bool removeTempDir(const std::filesystem::path& dir, int timeoutMs = 10000) {
    std::error_code lastError;
    const bool removed = waitUntil([&] {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        if (ec) {
            lastError = ec;
            return false;
        }
        std::error_code existsEc;
        const bool stillExists = std::filesystem::exists(dir, existsEc);
        if (existsEc) {
            lastError = existsEc;
            return false;
        }
        return !stillExists;
    }, timeoutMs);
    if (!removed && lastError) {
        std::fprintf(stderr, "removeTempDir(%s) failed: %s\n",
                     utf8Path(dir).c_str(), lastError.message().c_str());
    }
    return removed;
}

// Fresh temp dir whose name contains Hangul, an emoji and spaces.
inline std::filesystem::path unicodeTempDir(const char* tag) {
    const std::string name = std::string("builder engine 한글 경로 😀 ") + tag + "-" + std::to_string(currentProcessIdForTests());
    auto base = std::filesystem::temp_directory_path() / pathFromUtf8(name);
    removeTempDir(base);
    std::filesystem::create_directories(base);
    return base;
}
