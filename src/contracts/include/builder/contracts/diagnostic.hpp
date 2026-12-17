#pragma once

#include "builder/contracts/text.hpp"

#include <cstdint>
#include <string>

namespace builder::contracts {

enum class Severity : std::uint8_t { Error, Warning, Information, Hint };

// A diagnostic in the user's script coordinates (generated-wrapper positions
// are mapped back by the engine). `document` is the version it applies to.
struct Diagnostic {
    DocumentVersion document{};
    ByteRange range{};
    Severity severity = Severity::Error;
    std::string code;      // e.g. clang diagnostic id, may be empty
    std::string message;   // UTF-8
    std::string source;    // "compiler", "clangd", "engine"
};

} // namespace builder::contracts
