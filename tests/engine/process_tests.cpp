// Platform process tests (POSIX and Windows). No Qt include, no
// QCoreApplication: the public API is std-only and usable from a headless
// consumer.
#include "builder/engine/process.hpp"
#include "script/script_internal.hpp"
#include "test_support.hpp"

#include <iostream>

using namespace builder::engine;
namespace fs = std::filesystem;

namespace {

#if defined(_WIN32)
ProcessSpec pwsh(const char* script) {
    ProcessSpec spec;
    spec.program = "powershell.exe";
    spec.arguments = {"-NoProfile", "-NonInteractive", "-Command", script};
    return spec;
}

// Script fragment spawning one `ping -n 31` sleeper (about 30 seconds) and
// appending its pid to the file named by $env:PIDS.
const char* kSpawnPing = R"PS(
function New-Ping {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = 'ping.exe'
    $psi.Arguments = '-n 31 127.0.0.1'
    $psi.UseShellExecute = $false
    return [System.Diagnostics.Process]::Start($psi)
}
)PS";
#else
ProcessSpec sh(const std::string& script) {
    ProcessSpec spec;
    spec.program = "/bin/sh";
    spec.arguments = {"-c", script};
    return spec;
}
#endif

void exitCodeAndCapture() {
#if defined(_WIN32)
    auto r = runProcess(pwsh("[Console]::Write('out'); [Console]::Error.Write('err'); exit 7"));
#else
    auto r = runProcess(sh("printf out; printf err >&2; exit 7"));
#endif
    CHECK(r.status == ProcessStatus::Exited);
    CHECK(r.exitCode == 7);
    CHECK(r.standardOutput == "out");
    CHECK(r.standardError == "err");
}

void largeInterleavedOutputDoesNotDeadlock() {
    // 8 MiB on each pipe, interleaved; pipe buffers are ~64 KiB.
#if defined(_WIN32)
    auto spec = pwsh(R"PS($b = [byte[]]::new(65536); $o = [Console]::OpenStandardOutput(); $e = [Console]::OpenStandardError(); for ($i = 0; $i -lt 128; $i++) { $o.Write($b, 0, $b.Length); $e.Write($b, 0, $b.Length) })PS");
#else
    auto spec = sh("i=0; while [ $i -lt 128 ]; do head -c 65536 /dev/zero; head -c 65536 /dev/zero >&2; i=$((i+1)); done");
#endif
    spec.maxCaptureBytes = 4096;
    spec.timeout = std::chrono::milliseconds(60000);
    auto r = runProcess(spec);
    CHECK(r.status == ProcessStatus::Exited && r.exitCode == 0);
    CHECK(r.standardOutputTotal == 8u * 1024 * 1024);
    CHECK(r.standardErrorTotal == 8u * 1024 * 1024);
    CHECK(r.standardOutput.size() == 4096 && r.standardOutputTruncated);
    CHECK(r.standardError.size() == 4096 && r.standardErrorTruncated);
}

// Starts a child that spawns two grandchildren and records their pids, then
// cancels from another thread. (POSIX: one grandchild ignores SIGTERM;
// Windows has no graceful phase, so both simply have to die with the job.)
void cancelTerminatesWholeTree() {
    const fs::path dir = unicodeTempDir("cancel");
    const fs::path pids = dir / "pids";
#if defined(_WIN32)
    auto spec = pwsh((std::string(kSpawnPing) +
                      R"PS($p1 = New-Ping; [System.IO.File]::WriteAllText($env:PIDS, [string]$p1.Id + "`n"); $p2 = New-Ping; [System.IO.File]::AppendAllText($env:PIDS, [string]$p2.Id + "`n"); Start-Sleep -Seconds 30)PS")
                         .c_str());
#else
    auto spec = sh("sleep 30 & echo $! > \"$PIDS\"; (trap '' TERM; sleep 30) & echo $! >> \"$PIDS\"; wait");
#endif
    spec.environment = {{"PIDS", utf8Path(pids)}};
    CancelToken token;
    std::thread canceller([&] {
        waitUntil([&] { const std::string text = readFile(pids); return std::count(text.begin(), text.end(), '\n') >= 2; }, 10000);
        token.cancel();
    });
    const auto started = std::chrono::steady_clock::now();
    auto r = runProcess(spec, token);
    canceller.join();
    const auto elapsed = std::chrono::steady_clock::now() - started;
    CHECK(r.status == ProcessStatus::Cancelled);
#if defined(_WIN32)
    CHECK(elapsed < std::chrono::seconds(10)); // PowerShell leader startup
#else
    CHECK(elapsed < std::chrono::seconds(5));
#endif
    std::istringstream in(readFile(pids));
    long long pid = 0;
    int seen = 0;
    while (in >> pid) {
        ++seen;
        CHECK(waitUntil([&] { return !pidAlive(pid); }, 2000));
    }
    CHECK(seen == 2);
    CHECK(waitUntil([&] { return !pidAlive(r.processId); }, 2000));
    CHECK(removeTempDir(dir));
}

void timeoutTerminatesTree() {
    const fs::path dir = unicodeTempDir("timeout");
    const fs::path pids = dir / "pids";
#if defined(_WIN32)
    // The timeout is measured from process start, and a PowerShell leader
    // needs a moment to spawn its grandchild; allow for that on Windows.
    auto spec = pwsh((std::string(kSpawnPing) +
                      R"PS($p1 = New-Ping; [System.IO.File]::WriteAllText($env:PIDS, [string]$p1.Id + "`n"); Start-Sleep -Seconds 30)PS")
                         .c_str());
    spec.timeout = std::chrono::milliseconds(6000);
#else
    auto spec = sh("sleep 30 & echo $! > \"$PIDS\"; wait");
    spec.timeout = std::chrono::milliseconds(400);
#endif
    spec.environment = {{"PIDS", utf8Path(pids)}};
    auto r = runProcess(spec);
    CHECK(r.status == ProcessStatus::TimedOut);
    const long long grandchild = std::atoll(readFile(pids).c_str());
    CHECK(grandchild > 0);
    CHECK(waitUntil([&] { return !pidAlive(grandchild); }, 2000));
    CHECK(removeTempDir(dir));
}

void leftoverDescendantsAreKilledAfterExit() {
    const fs::path dir = unicodeTempDir("leftover");
    const fs::path pids = dir / "pids";
#if defined(_WIN32)
    auto spec = pwsh((std::string(kSpawnPing) +
                      R"PS($p1 = New-Ping; [System.IO.File]::WriteAllText($env:PIDS, [string]$p1.Id + "`n"))PS")
                         .c_str());
#else
    auto spec = sh("sleep 30 & echo $! > \"$PIDS\"; exit 0");
#endif
    spec.environment = {{"PIDS", utf8Path(pids)}};
    auto r = runProcess(spec);
    CHECK(r.status == ProcessStatus::Exited && r.exitCode == 0);
    const long long grandchild = std::atoll(readFile(pids).c_str());
    CHECK(grandchild > 0);
    CHECK(waitUntil([&] { return !pidAlive(grandchild); }, 2000));
    CHECK(removeTempDir(dir));
}

void crashAndFailedStart() {
#if defined(_WIN32)
    // A real native crash: dereference a null pointer.
    const fs::path dir = unicodeTempDir("crash");
    const fs::path src = dir / "crasher.cpp";
    const fs::path exe = dir / "crasher.exe";
    writeFile(src, "int main() { volatile int* p = nullptr; *p = 1; return 0; }\n");
    ProcessSpec compile;
    compile.program = "clang++";
    compile.arguments = {"-std=c++17", utf8Path(src), "-o", utf8Path(exe)};
    compile.workingDirectory = utf8Path(dir);
    compile.timeout = std::chrono::milliseconds(60000);
    auto built = runProcess(compile);
    CHECK(built.status == ProcessStatus::Exited && built.exitCode == 0);
    if (built.exitCode != 0) std::cerr << built.standardError << "\n";
    ProcessSpec runSpec;
    runSpec.program = utf8Path(exe);
    auto crashed = runProcess(runSpec);
    CHECK(crashed.status == ProcessStatus::Crashed);
    CHECK(crashed.error == "stopped with exception code 0xC0000005");
    CHECK(removeTempDir(dir));
#else
    auto crashed = runProcess(sh("kill -SEGV $$"));
    CHECK(crashed.status == ProcessStatus::Crashed);
    CHECK(crashed.error == "stopped by signal 11");
#endif
    ProcessSpec missing;
#if defined(_WIN32)
    missing.program = "builder-nonexistent-tool-xyz";
#else
    missing.program = "/nonexistent/builder-tool";
#endif
    auto failed = runProcess(missing);
    CHECK(failed.status == ProcessStatus::FailedToStart);
    CHECK(!failed.error.empty());
}

void environmentSnapshotAndStdin() {
#if defined(_WIN32)
    auto spec = pwsh(R"PS([Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false); $lines = Get-ChildItem Env: | ForEach-Object { $_.Name + '=' + $_.Value }; [Console]::WriteLine(($lines -join "`n")); [Console]::Write([Console]::In.ReadToEnd()))PS");
#else
    auto spec = sh("env; cat");
#endif
    spec.inheritEnvironment = false;
    spec.environment = {{"BUILDER_ONLY", "값 ✓"}};
    spec.standardInput = "stdin-data";
    auto r = runProcess(spec);
    CHECK(r.status == ProcessStatus::Exited);
    if (r.standardOutput.find("BUILDER_ONLY=값 ✓") == std::string::npos)
        std::cerr << "env output: [" << r.standardOutput << "]\n";
    CHECK(r.standardOutput.find("BUILDER_ONLY=값 ✓") != std::string::npos);
#if defined(_WIN32)
    CHECK(r.standardOutput.find("USERNAME=") == std::string::npos); // not inherited
#else
    CHECK(r.standardOutput.find("HOME=") == std::string::npos);  // not inherited
#endif
    CHECK(r.standardOutput.find("stdin-data") != std::string::npos);
}

// Real toolchain: compile, link and run in a Unicode directory with spaces.
void compileAndRunInUnicodePath() {
    const fs::path dir = unicodeTempDir("compile");
    const fs::path src = dir / pathFromUtf8("스크립트 source.cpp");
#if defined(_WIN32)
    const fs::path out = dir / pathFromUtf8("출력 binary.exe");
    // argv arrives wide on Windows; a char* main would re-encode it with the
    // ANSI code page. Read wide argv and emit UTF-8 to keep the round-trip
    // assertion below meaningful.
    writeFile(src, "#include <windows.h>\n#include <cstdio>\n#include <string>\n"
                   "int wmain(int argc, wchar_t** argv) { const wchar_t* a = argc > 1 ? argv[1] : L\"\";"
                   " int n = WideCharToMultiByte(CP_UTF8, 0, a, -1, nullptr, 0, nullptr, nullptr);"
                   " std::string s(n > 0 ? std::string::size_type(n - 1) : std::string::size_type(0), '\\0');"
                   " if (n > 1) WideCharToMultiByte(CP_UTF8, 0, a, -1, s.data(), n, nullptr, nullptr);"
                   " std::fwrite(s.data(), 1, s.size(), stdout); return 0; }\n");
#else
    const fs::path out = dir / pathFromUtf8("출력 binary");
    writeFile(src, "#include <cstdio>\nint main(int argc, char** argv) { std::printf(\"%s\", argv[1]); return 0; }\n");
#endif
    ProcessSpec compile;
    compile.program = "clang++";
    compile.arguments = {"-std=c++17", utf8Path(src), "-o", utf8Path(out)};
    compile.workingDirectory = utf8Path(dir);
    compile.timeout = std::chrono::milliseconds(60000);
    auto c = runProcess(compile);
    CHECK(c.status == ProcessStatus::Exited && c.exitCode == 0);
    if (c.exitCode != 0) std::cerr << c.standardError << "\n";
    ProcessSpec run;
    run.program = utf8Path(out);
    run.arguments = {"인자 ✓ arg"};
    auto r = runProcess(run);
    // Documented platform behavior: Qt encodes argv with the file-system
    // codec, which on macOS is NFD. Paths are unaffected (APFS is
    // normalization-insensitive); arbitrary text must go via stdin, a file or
    // the environment, which are passed byte-exact.
#if defined(__APPLE__)
    CHECK(r.status == ProcessStatus::Exited && r.standardOutput == "\xe1\x84\x8b\xe1\x85\xb5\xe1\x86\xab\xe1\x84\x8c\xe1\x85\xa1\x20\xe2\x9c\x93\x20\x61\x72\x67");
#else
    CHECK(r.status == ProcessStatus::Exited && r.standardOutput == "인자 ✓ arg");
#endif
    if (r.status != ProcessStatus::Exited)
        std::cerr << "run: status=" << toString(r.status) << " code=" << r.exitCode << " out=[" << r.standardOutput
                  << "] err=[" << r.standardError << "] error=" << r.error << " bytes=" << r.standardOutput.size() << " expected=" << std::string("인자 ✓ arg").size() << "\n";

    // Compile diagnostics are captured (non-zero exit, stderr mentions the file).
    writeFile(src, "int main() { return undefined_symbol; }\n");
    auto bad = runProcess(compile);
    CHECK(bad.status == ProcessStatus::Exited && bad.exitCode != 0);
    CHECK(bad.standardError.find("undefined_symbol") != std::string::npos);
    CHECK(removeTempDir(dir));
}

// Cancelling a real compile kills the driver and its clang -cc1 child.
void cancelRealCompile() {
    const fs::path dir = unicodeTempDir("heavy");
    const fs::path src = dir / "heavy.cpp";
    // Deep template recursion keeps -cc1 busy for seconds.
    writeFile(src,
              "template<int N> struct F { static constexpr long v = F<N-1>::v + F<N-2>::v % 7; };\n"
              "template<> struct F<0> { static constexpr long v = 0; };\n"
              "template<> struct F<1> { static constexpr long v = 1; };\n"
              "#include <tuple>\n#include <utility>\n"
              "template<std::size_t... I> auto make(std::index_sequence<I...>) { return std::make_tuple(F<int(I % 800)>::v...); }\n"
              "int main() { auto t = make(std::make_index_sequence<6000>{}); return int(std::get<0>(t)); }\n");
    ProcessSpec compile;
    compile.program = "clang++";
#if defined(_WIN32)
    compile.arguments = {"-fno-integrated-cc1", "-std=c++17", "-ftemplate-depth=4000", "-fconstexpr-steps=100000000", "-c", utf8Path(src), "-o", utf8Path(dir / "heavy.obj")};
#else
    compile.arguments = {"-fno-integrated-cc1", "-std=c++17", "-ftemplate-depth=4000", "-fconstexpr-steps=100000000", "-c", utf8Path(src), "-o", utf8Path(dir / "heavy.o")};
#endif
    compile.workingDirectory = utf8Path(dir);
    CancelToken token;
    // Cancel only once this test's driver and its separate -cc1 child both run.
    int observed = 0;
    const long long selfPid = currentProcessIdForTests();
    const std::vector<std::string> compilerExes{"clang++.exe", "clang.exe"};
    std::vector<long long> trackedPids;
    std::thread canceller([&] {
        waitUntil([&] {
            const auto pids = descendantCompilerProcessIds(selfPid, "heavy.cpp", compilerExes);
            for (long long pid : pids) {
                if (std::find(trackedPids.begin(), trackedPids.end(), pid) == trackedPids.end())
                    trackedPids.push_back(pid);
            }
            observed = int(pids.size());
            return observed >= 2;
        }, 15000);
        token.cancel();
    });
    auto r = runProcess(compile, token);
    canceller.join();
    CHECK(r.status == ProcessStatus::Cancelled);
    CHECK(observed >= 2);
    CHECK(waitUntil([&] {
        if (!descendantCompilerProcessIds(selfPid, "heavy.cpp", compilerExes).empty()) return false;
        return std::none_of(trackedPids.begin(), trackedPids.end(), [](long long pid) { return pidAlive(pid); });
    }, 5000));
#if defined(_WIN32)
    CHECK(waitUntil([&] { return !pidAlive(r.processId); }, 2000));
#else
    // No process of that group survives (pgrep -g <pgid>).
    auto left = runProcess(sh("pgrep -g " + std::to_string(r.processId) + " || true"));
    CHECK(waitUntil([&] { return runProcess(sh("pgrep -g " + std::to_string(r.processId) + " || true")).standardOutput.empty(); }, 2000));
    (void)left;
#endif
    CHECK(removeTempDir(dir));
}

#if defined(_WIN32)
// A process started while a script source is being written must not keep the
// file open: the compiler opens it with read sharing only.
void writtenSourceStaysReadableWhileAChildRuns() {
    const fs::path dir = unicodeTempDir("source");
    const fs::path src = dir / "dynamic_filter.cpp";
    const fs::path started = dir / "started";
    const fs::path done = dir / "done";
    std::FILE* file = builder::script::detail::openForWriting(src);
    CHECK(file != nullptr);
    if (!file) return;
    auto spec = pwsh("[System.IO.File]::WriteAllText($env:STARTED, ''); "
                     "while (-not (Test-Path -LiteralPath $env:DONE)) { Start-Sleep -Milliseconds 50 }");
    spec.environment = {{"STARTED", utf8Path(started)}, {"DONE", utf8Path(done)}};
    spec.timeout = std::chrono::milliseconds(60000);
    ProcessResult child;
    std::thread runner([&] { child = runProcess(spec); });
    CHECK(waitUntil([&] { return fs::exists(started); }, 30000));
    CHECK(std::fputs("int value;\n", file) >= 0);
    CHECK(std::fclose(file) == 0);
    const HANDLE reader = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const DWORD error = reader == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    if (error != ERROR_SUCCESS) std::cerr << "source open failed: error " << error << "\n";
    CHECK(error == ERROR_SUCCESS);
    if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
    writeFile(done, "");
    runner.join();
    // The child was still running during the check only if it saw `done`.
    CHECK(child.status == ProcessStatus::Exited && child.exitCode == 0);
    CHECK(removeTempDir(dir));
}
#endif

} // namespace

int main() {
    try {
        exitCodeAndCapture();
        largeInterleavedOutputDoesNotDeadlock();
        cancelTerminatesWholeTree();
        timeoutTerminatesTree();
        leftoverDescendantsAreKilledAfterExit();
        crashAndFailedStart();
        environmentSnapshotAndStdin();
        compileAndRunInUnicodePath();
        cancelRealCompile();
#if defined(_WIN32)
        writtenSourceStaysReadableWhileAChildRuns();
#endif
    } catch (const std::exception& e) {
        std::cerr << "process_tests: uncaught exception: " << e.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "process_tests: uncaught non-std exception\n";
        return 1;
    }
    if (g_failures == 0) {
        std::cout << "process_tests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "process_tests: " << g_failures << " FAILED\n";
    return 1;
}
