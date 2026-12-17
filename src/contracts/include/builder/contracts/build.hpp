#pragma once

#include "builder/contracts/diagnostic.hpp"
#include "builder/contracts/text.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace builder::contracts {

// Immutable snapshot of toolchain, libraries and settings a build ran with.
struct EnvironmentId {
    std::uint64_t value = 0;
    bool operator==(const EnvironmentId& o) const noexcept { return value == o.value; }
};

struct BuildId {
    std::uint64_t value = 0;
    bool operator==(const BuildId& o) const noexcept { return value == o.value; }
};

struct BuildRequest {
    DocumentVersion document{};
    EnvironmentId environment{};
};

enum class BuildStatus : std::uint8_t {
    Succeeded,
    Failed,                // compiler reported errors (see diagnostics)
    Cancelled,
    TimedOut,
    ToolchainUnavailable,  // compiler/SDK not found or not startable
};

// Exactly one BuildResult per accepted BuildRequest.
struct BuildResult {
    BuildId id{};
    DocumentVersion document{};
    EnvironmentId environment{};
    BuildStatus status = BuildStatus::Failed;
    std::vector<Diagnostic> diagnostics;
    std::string artifactPathUtf8;  // loadable module when Succeeded
    std::string logUtf8;           // bounded compiler output
    bool logTruncated = false;
};

} // namespace builder::contracts
