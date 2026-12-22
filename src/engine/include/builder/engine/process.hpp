#pragma once

// Native subprocess API of the BuilderEngine private platform layer.
// Public header: std only. The implementation may use Qt Core (owner decision,
// #1053); callers never see Qt types and need no QCoreApplication.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace builder::engine {

// Shared, thread-safe cancellation flag. Copies observe the same flag.
class CancelToken {
public:
    CancelToken() : flag_(std::make_shared<std::atomic<bool>>(false)) {}
    void cancel() const noexcept { flag_->store(true, std::memory_order_release); }
    bool isCancelled() const noexcept { return flag_->load(std::memory_order_acquire); }

private:
    std::shared_ptr<std::atomic<bool>> flag_;
};

struct ProcessSpec {
    std::string program;                 // UTF-8 path or name resolved via PATH
    std::vector<std::string> arguments;  // argument vector, never a shell string
    std::string workingDirectory;        // UTF-8; empty = inherit
    // Environment snapshot: when inheritEnvironment is false the child sees
    // exactly `environment`; otherwise `environment` overrides the parent's.
    bool inheritEnvironment = true;
    std::vector<std::pair<std::string, std::string>> environment;
    std::string standardInput;           // written then closed
    std::chrono::milliseconds timeout{0};          // 0 = none
    // POSIX: grace between SIGTERM and SIGKILL. Windows: ignored, because
    // Job Object termination has no graceful phase and kills at once.
    std::chrono::milliseconds terminateGrace{300};
    std::size_t maxCaptureBytes = 1u << 20;         // per stream; rest counted
};

enum class ProcessStatus { Exited, Crashed, TimedOut, Cancelled, FailedToStart };

struct ProcessResult {
    ProcessStatus status = ProcessStatus::FailedToStart;
    int exitCode = -1;
    std::string standardOutput;   // first maxCaptureBytes bytes
    std::string standardError;
    std::size_t standardOutputTotal = 0;
    std::size_t standardErrorTotal = 0;
    bool standardOutputTruncated = false;
    bool standardErrorTruncated = false;
    long long processId = 0;
    std::string error;            // start failure, or signal/exception of a crash
};

// Runs the process to completion on the calling (worker) thread. Never call
// it on a UI thread. Both pipes are drained continuously, so a child writing
// large stdout and stderr cannot deadlock. The child runs in its own
// containment unit (a POSIX process group, or a Windows Job Object assigned
// at process creation); cancel, timeout and teardown terminate the whole
// tree (POSIX: SIGTERM, then SIGKILL after terminateGrace; Windows:
// TerminateJobObject, with no graceful phase), and descendants left behind by
// a child that already exited are killed too.
ProcessResult runProcess(const ProcessSpec& spec, const CancelToken& cancel = CancelToken());

const char* toString(ProcessStatus status) noexcept;

} // namespace builder::engine
