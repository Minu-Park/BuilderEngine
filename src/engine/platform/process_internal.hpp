#pragma once

// Private helpers shared by the platform layer (Qt Core allowed here).
#include "platform/process.hpp"

#include <QProcess>
#include <QString>

namespace builder::platform::detail {

inline QString qs(const std::string& utf8) { return QString::fromUtf8(utf8.data(), qsizetype(utf8.size())); }

// Applies program/arguments/working directory/environment and makes the child
// lead a new process group (POSIX).
void configure(QProcess& process, const ProcessSpec& spec);

// SIGTERM to the child's process group, wait up to `grace`, then SIGKILL.
// Safe to call when the leader already exited (kills leftover descendants).
void terminateTree(QProcess& process, long long groupId, std::chrono::milliseconds grace);

// Kills any remaining members of the group (after the leader exited).
void killGroup(long long groupId);

} // namespace builder::platform::detail
