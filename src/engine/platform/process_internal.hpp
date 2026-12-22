#pragma once

// Private helpers shared by the platform layer (Qt Core allowed here).
#include "builder/engine/process.hpp"

#include <QProcess>
#include <QString>

#include <memory>
#include <string>
#include <string_view>

namespace builder::engine::detail {

inline QString qs(const std::string& utf8) { return QString::fromUtf8(utf8.data(), qsizetype(utf8.size())); }

// One leading "-l" is the linker-flag spelling of a link name; strip it
// so validation and compile planning agree on the library name.
inline std::string normalizedLinkLibraryName(std::string_view name) {
    if (name.size() >= 2 && name[0] == '-' && name[1] == 'l') {
        name.remove_prefix(2);
    }
    return std::string(name);
}

// Applies program/arguments/working directory/environment and installs the
// platform containment hook (POSIX: new process group; Windows: Job Object).
void configure(QProcess& process, const ProcessSpec& spec, class ProcessContainment& containment);

// Owns the containment state of one started child: a POSIX process-group id,
// or a Windows Job Object handle (plus creation-time assignment state).
// Non-copyable, movable. The heap state stays stable across moves, so hooks
// installed by configure() can safely capture it.
class ProcessContainment {
public:
    ProcessContainment();
    ~ProcessContainment();

    ProcessContainment(const ProcessContainment&) = delete;
    ProcessContainment& operator=(const ProcessContainment&) = delete;
    ProcessContainment(ProcessContainment&& other) noexcept;
    ProcessContainment& operator=(ProcessContainment&& other) noexcept;

    // Starts the configured process and establishes containment. On Windows
    // the child is assigned to its Job Object by the operating system during
    // CreateProcess (PROC_THREAD_ATTRIBUTE_JOB_LIST), so no descendant can
    // be spawned before assignment; a suspended-start retry covers the
    // case where creation-time assignment is rejected. Returns false when
    // the process could not be started or could not be contained; no
    // uncontained child is left running in that case.
    bool start(QProcess& process);

    // Start failure description (stored error, else the QProcess error).
    std::string startError(const QProcess& process) const;

    // Cancels the whole tree. POSIX: SIGTERM to the process group, wait up
    // to `grace`, then SIGKILL, plus an unconditional final group kill for
    // descendants that ignored SIGTERM. Windows: TerminateJobObject kills
    // every member of the job at once; `grace` has no effect there.
    void terminateTree(QProcess& process, std::chrono::milliseconds grace);

    // Kills any members left behind after the leader exited. Safe to call
    // when the leader already exited.
    void killRemaining();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    friend void configure(QProcess& process, const ProcessSpec& spec, ProcessContainment& containment);
};

} // namespace builder::engine::detail
