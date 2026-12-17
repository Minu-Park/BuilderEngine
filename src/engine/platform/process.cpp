#include "process_internal.hpp"

#include <QElapsedTimer>
#include <optional>
#include <QProcessEnvironment>

#if defined(Q_OS_UNIX)
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace builder::platform {
namespace detail {

void configure(QProcess& process, const ProcessSpec& spec) {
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
    // Own process group so cancellation reaches every descendant.
    process.setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
}

void killGroup(long long groupId) {
#if defined(Q_OS_UNIX)
    if (groupId > 0) ::kill(-pid_t(groupId), SIGKILL);
#else
    (void)groupId; // Windows: Job Object termination (deferred, #1053)
#endif
}

void terminateTree(QProcess& process, long long groupId, std::chrono::milliseconds grace) {
#if defined(Q_OS_UNIX)
    if (groupId > 0) ::kill(-pid_t(groupId), SIGTERM);
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(int(grace.count()))) {
        killGroup(groupId);
        process.waitForFinished(1000);
    }
    // Leader gone; descendants that ignored SIGTERM are killed unconditionally.
    killGroup(groupId);
#else
    (void)groupId;
    (void)grace;
    process.kill();
    process.waitForFinished(1000);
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
    detail::configure(process, spec);
    process.start(QIODevice::ReadWrite);
    if (!process.waitForStarted(10000)) {
        result.status = ProcessStatus::FailedToStart;
        result.error = process.errorString().toStdString();
        return result;
    }
    result.processId = process.processId();
    const long long group = result.processId;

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
        detail::terminateTree(process, group, spec.terminateGrace);
        drain();
        result.status = *forced;
        return result;
    }
    process.waitForFinished(-1);
    drain();
    detail::killGroup(group); // descendants left behind by an exited leader
    if (process.exitStatus() == QProcess::CrashExit) {
        result.status = ProcessStatus::Crashed;
    } else {
        result.status = ProcessStatus::Exited;
        result.exitCode = process.exitCode();
    }
    return result;
}

} // namespace builder::platform
