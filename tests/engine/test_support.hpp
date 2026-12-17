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
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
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
#endif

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

// Fresh temp dir whose name contains Hangul, an emoji and spaces.
inline std::filesystem::path unicodeTempDir(const char* tag) {
    const std::string name = std::string("builder engine 한글 경로 😀 ") + tag + "-" + std::to_string(currentProcessIdForTests());
    auto base = std::filesystem::temp_directory_path() / pathFromUtf8(name);
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    return base;
}
