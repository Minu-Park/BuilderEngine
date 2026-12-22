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
#endif

#include "process_internal.hpp"

#include <QElapsedTimer>
#include <optional>
#include <QProcessEnvironment>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(Q_OS_UNIX)
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

#if defined(_WIN32)
#include <windows.h>
#include <TlHelp32.h>
#endif

namespace builder::engine {
namespace detail {
namespace {

#if defined(_WIN32)
// Closes the handle handed to the reaper when the job has no members left.
// Termination of members is always explicit (TerminateJobObject); closing
// the handle is only cleanup (plus the KILL_ON_JOB_CLOSE safety net if this
// process itself dies while members remain).
void closeJobWhenEmpty(HANDLE job) {
    for (;;) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr)) break;
        if (info.ActiveProcesses == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CloseHandle(job);
}

// Assigns a freshly created suspended process to the job, then resumes its
// threads. The process was created with CREATE_SUSPENDED, so its primary
// thread has not run and cannot have spawned descendants yet: assignment
// still precedes any user code. The snapshot taken now enumerates that
// primary thread (no other thread can exist before it runs).
bool assignSuspendedProcess(DWORD processId, HANDLE job) {
    HANDLE processHandle = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION, FALSE, processId);
    if (!processHandle) return false;
    const bool assigned = AssignProcessToJobObject(job, processHandle) != FALSE;
    CloseHandle(processHandle);
    if (!assigned) return false;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, processId);
    if (!snapshot || snapshot == INVALID_HANDLE_VALUE) return false;
    std::vector<HANDLE> threads;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != processId) continue;
            if (HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID)) threads.push_back(thread);
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (threads.empty()) return false;
    for (HANDLE thread : threads) {
        ResumeThread(thread);
        CloseHandle(thread);
    }
    return true;
}
#endif // defined(_WIN32)

} // namespace

struct ProcessContainment::Impl {
    std::string error;
#if defined(_WIN32)
    HANDLE job = nullptr;
    HANDLE jobList[1] = {nullptr};
    STARTUPINFOEXW* startupEx = nullptr;
    void* attributeBuffer = nullptr;
    DWORD assignmentError = 0;
    bool assignmentAttempted = false;
    bool assignmentOk = false;
    int mode = 0; // 0 = creation-time Job Object, 1 = suspended retry

    void cleanupStartupInfo() {
        if (attributeBuffer) {
            DeleteProcThreadAttributeList(reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeBuffer));
            std::free(attributeBuffer);
            attributeBuffer = nullptr;
        }
        delete startupEx;
        startupEx = nullptr;
    }
#else
    long long groupId = 0;
#endif
};

ProcessContainment::ProcessContainment() : impl_(std::make_unique<Impl>()) {}

ProcessContainment::~ProcessContainment() {
    if (!impl_) return;
#if defined(_WIN32)
    impl_->cleanupStartupInfo();
    if (impl_->job) {
        // Hand the handle to a reaper that closes it once the job is empty.
        // Members are killed explicitly via terminateTree()/killRemaining();
        // the reaper must not be the mechanism that kills leftovers, so
        // dropping an explicit kill is observable (members survive).
        HANDLE job = impl_->job;
        impl_->job = nullptr;
        try {
            std::thread([job] { closeJobWhenEmpty(job); }).detach();
        } catch (...) {
            CloseHandle(job);
        }
    }
#endif
}

ProcessContainment::ProcessContainment(ProcessContainment&& other) noexcept : impl_(std::move(other.impl_)) {}

ProcessContainment& ProcessContainment::operator=(ProcessContainment&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

void configure(QProcess& process, const ProcessSpec& spec, ProcessContainment& containment) {
    process.setProgram(qs(spec.program));
    QStringList arguments;
    arguments.reserve(qsizetype(spec.arguments.size()));
    for (const auto& argument : spec.arguments) arguments << qs(argument);
    process.setArguments(arguments);
    if (!spec.workingDirectory.empty()) process.setWorkingDirectory(qs(spec.workingDirectory));
    QProcessEnvironment environment = spec.inheritEnvironment ? QProcessEnvironment::systemEnvironment()
                                                              : QProcessEnvironment();
    for (const auto& [name, value] : spec.environment) environment.insert(qs(name), qs(value));
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::SeparateChannels);
#if defined(Q_OS_UNIX)
    (void)containment;
    // Own process group so cancellation reaches every descendant.
    process.setChildProcessModifier([] { ::setpgid(0, 0); });
#elif defined(_WIN32)
    ProcessContainment::Impl* impl = containment.impl_.get();
    impl->job = CreateJobObjectW(nullptr, nullptr);
    if (impl->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(impl->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            impl->error = "SetInformationJobObject failed (error " + std::to_string(GetLastError()) + ")";
            CloseHandle(impl->job);
            impl->job = nullptr;
        }
    } else {
        impl->error = "CreateJobObjectW failed (error " + std::to_string(GetLastError()) + ")";
    }
    if (!impl->job) return;
    impl->jobList[0] = impl->job;
    // Creation-time assignment: the modifier runs synchronously inside
    // QProcess::start(), before CreateProcessW. It swaps in a
    // STARTUPINFOEXW carrying PROC_THREAD_ATTRIBUTE_JOB_LIST, so the kernel
    // places the new process in the job as part of creation. Unlike a
    // CREATE_SUSPENDED + assign + resume sequence (Qt exposes no primary
    // thread handle and does not resume suspended processes), there is no
    // window in which the child runs outside the job.
    process.setCreateProcessArgumentsModifier([impl](QProcess::CreateProcessArguments* args) {
        if (impl->mode == 1) {
            args->flags |= CREATE_SUSPENDED;
            return;
        }
        impl->assignmentAttempted = true;
        STARTUPINFOEXW* ex = new (std::nothrow) STARTUPINFOEXW{};
        if (!ex) {
            impl->assignmentError = ERROR_OUTOFMEMORY;
            return;
        }
        impl->startupEx = ex;
        ex->StartupInfo = *args->startupInfo;
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (size == 0) {
            impl->assignmentError = GetLastError();
            impl->cleanupStartupInfo();
            return;
        }
        impl->attributeBuffer = std::malloc(size);
        if (!impl->attributeBuffer) {
            impl->assignmentError = ERROR_OUTOFMEMORY;
            impl->cleanupStartupInfo();
            return;
        }
        auto* attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(impl->attributeBuffer);
        if (!InitializeProcThreadAttributeList(attributeList, 1, 0, &size)) {
            impl->assignmentError = GetLastError();
            impl->cleanupStartupInfo();
            return;
        }
        ex->lpAttributeList = attributeList;
        if (!UpdateProcThreadAttribute(attributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, impl->jobList,
                                        sizeof(impl->jobList), nullptr, nullptr)) {
            impl->assignmentError = GetLastError();
            impl->cleanupStartupInfo();
            return;
        }
        ex->StartupInfo.cb = sizeof(STARTUPINFOEXW);
        args->startupInfo = &ex->StartupInfo;
        args->flags |= EXTENDED_STARTUPINFO_PRESENT;
        impl->assignmentOk = true;
    });
#endif
}

bool ProcessContainment::start(QProcess& process) {
#if defined(Q_OS_UNIX)
    process.start(QIODevice::ReadWrite);
    const bool started = process.waitForStarted(10000);
    if (started) {
        impl_->groupId = process.processId();
    } else {
        impl_->error = process.errorString().toStdString();
    }
    return started;
#elif defined(_WIN32)
    if (!impl_->job) {
        if (impl_->error.empty()) impl_->error = "Windows Job Object is unavailable";
        return false;
    }
    impl_->assignmentAttempted = false;
    impl_->assignmentOk = false;
    impl_->cleanupStartupInfo();
    process.start(QIODevice::ReadWrite);
    bool started = process.waitForStarted(10000);
    // CreateProcessW has returned by the time start() returns, so the
    // extended startup info and attribute list are no longer needed.
    impl_->cleanupStartupInfo();
    if (started) {
        if (!impl_->assignmentOk) {
            // Fail closed: never leave an uncontained child running.
            impl_->error = "Windows Job Object assignment failed (error " +
                           std::to_string(impl_->assignmentError) + ")";
            process.kill();
            process.waitForFinished(1000);
            return false;
        }
        return true;
    }
    impl_->error = process.errorString().toStdString();
    if (impl_->mode != 0) return false;
    // Creation-time assignment was rejected for this process (for example
    // when the caller itself runs in an incompatible job). Retry once with
    // a suspended start, assign, then resume; still race-free because the
    // primary thread has not run yet.
    impl_->mode = 1;
    impl_->assignmentAttempted = false;
    impl_->assignmentOk = false;
    process.start(QIODevice::ReadWrite);
    started = process.waitForStarted(10000);
    if (!started) {
        impl_->error = process.errorString().toStdString();
        return false;
    }
    if (!assignSuspendedProcess(static_cast<DWORD>(process.processId()), impl_->job)) {
        impl_->error = "Windows Job Object assignment failed (error " + std::to_string(GetLastError()) + ")";
        process.kill();
        process.waitForFinished(1000);
        return false;
    }
    impl_->assignmentOk = true;
    return true;
#else
    (void)process;
    impl_->error = "process containment is not implemented on this platform";
    return false;
#endif
}

std::string ProcessContainment::startError(const QProcess& process) const {
    if (impl_ && !impl_->error.empty()) return impl_->error;
    return process.errorString().toStdString();
}

namespace {

#if defined(Q_OS_UNIX)
void killProcessGroup(long long groupId) {
    if (groupId > 0) ::kill(-pid_t(groupId), SIGKILL);
}
#endif

} // namespace

void ProcessContainment::terminateTree(QProcess& process, std::chrono::milliseconds grace) {
#if defined(Q_OS_UNIX)
    const long long groupId = impl_ ? impl_->groupId : 0;
    if (groupId > 0) ::kill(-pid_t(groupId), SIGTERM);
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(int(grace.count()))) {
        killRemaining();
        process.waitForFinished(1000);
    }
    // Leader gone; descendants that ignored SIGTERM are killed unconditionally.
    killRemaining();
#elif defined(_WIN32)
    (void)grace; // Windows has no graceful phase: TerminateJobObject is immediate.
    killRemaining();
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(1000)) {
        process.kill();
        process.waitForFinished(1000);
    }
    killRemaining();
#else
    (void)process;
    (void)grace;
#endif
}

void ProcessContainment::killRemaining() {
    if (!impl_) return;
#if defined(Q_OS_UNIX)
    killProcessGroup(impl_->groupId);
#elif defined(_WIN32)
    if (impl_->job) TerminateJobObject(impl_->job, 1);
#endif
}

} // namespace detail

namespace {

void append(std::string& captured, std::size_t& total, bool& truncated, const QByteArray& chunk, std::size_t limit) {
    total += std::size_t(chunk.size());
    if (captured.size() < limit) {
        const std::size_t take = std::min(limit - captured.size(), std::size_t(chunk.size()));
        captured.append(chunk.constData(), take);
        if (take < std::size_t(chunk.size())) truncated = true;
    } else if (!chunk.isEmpty()) {
        truncated = true;
    }
}

} // namespace

const char* toString(ProcessStatus status) noexcept {
    switch (status) {
    case ProcessStatus::Exited: return "Exited";
    case ProcessStatus::Crashed: return "Crashed";
    case ProcessStatus::TimedOut: return "TimedOut";
    case ProcessStatus::Cancelled: return "Cancelled";
    case ProcessStatus::FailedToStart: return "FailedToStart";
    }
    return "?";
}

ProcessResult runProcess(const ProcessSpec& spec, const CancelToken& cancel) {
    ProcessResult result;
    QProcess process;
    detail::ProcessContainment containment;
    detail::configure(process, spec, containment);
    if (!containment.start(process)) {
        result.status = ProcessStatus::FailedToStart;
        result.error = containment.startError(process);
        return result;
    }
    result.processId = process.processId();

    if (!spec.standardInput.empty()) {
        process.write(spec.standardInput.data(), qint64(spec.standardInput.size()));
    }
    process.closeWriteChannel();

    auto drain = [&] {
        append(result.standardOutput, result.standardOutputTotal, result.standardOutputTruncated,
               process.readAllStandardOutput(), spec.maxCaptureBytes);
        append(result.standardError, result.standardErrorTotal, result.standardErrorTruncated,
               process.readAllStandardError(), spec.maxCaptureBytes);
    };

    QElapsedTimer clock;
    clock.start();
    std::optional<ProcessStatus> forced;
    while (process.state() != QProcess::NotRunning) {
        if (cancel.isCancelled()) {
            forced = ProcessStatus::Cancelled;
            break;
        }
        if (spec.timeout.count() > 0 && clock.elapsed() >= spec.timeout.count()) {
            forced = ProcessStatus::TimedOut;
            break;
        }
        // Polls both pipes and buffers whichever is ready; we drain both
        // every iteration so neither pipe can fill up and block the child.
        process.waitForReadyRead(10);
        drain();
    }
    if (forced) {
        containment.terminateTree(process, spec.terminateGrace);
        drain();
        result.status = *forced;
        return result;
    }
    process.waitForFinished(-1);
    drain();
    containment.killRemaining(); // descendants left behind by an exited leader
    if (process.exitStatus() == QProcess::CrashExit) {
        result.status = ProcessStatus::Crashed;
#if defined(_WIN32)
        char reason[48];
        std::snprintf(reason, sizeof(reason), "stopped with exception code 0x%08X",
                      static_cast<unsigned int>(process.exitCode()));
        result.error = reason;
#else
        // QProcess reports the signal number as the exit code of a crash.
        result.error = "stopped by signal " + std::to_string(process.exitCode());
#endif
    } else {
        result.status = ProcessStatus::Exited;
        result.exitCode = process.exitCode();
    }
    return result;
}

} // namespace builder::engine
