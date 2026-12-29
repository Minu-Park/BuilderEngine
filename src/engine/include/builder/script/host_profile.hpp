#pragma once

// What a host adds to its scripts: headers, text, source files and names. BuilderEngine compiles, loads and runs
// scripts; it does not know what a host passes to them. The host's part of a script library exchanges a block of
// bytes and a table of C functions with the host, whose meaning only the two of them know.

#include "builder/engine/completion.hpp"

#include <string>
#include <vector>

namespace builder::script {

using CatalogEntry = engine::CompletionCandidate;

/// The host's part of every script. An empty profile builds scripts that have only the language itself.
struct HostProfile {
    /// Names the agreement between the host's part of a library and the host that loads it. The library reports it,
    /// and `Runtime::loadLibrary` refuses a library with another one. The host changes it when the meaning of its
    /// bytes or functions changes. It must be printable ASCII.
    std::string interfaceId;

    /// Directories with the host's headers (UTF-8). The content of every file in them enters the build cache key.
    std::vector<std::string> includeDirs;

    /// C++ text at namespace scope, placed before the includes of the script. Usually one `#include`.
    std::string prelude;

    /// C++ files that every script library contains (UTF-8 paths). They are compiled once for each configuration and
    /// then reused. Their content enters the build cache key.
    std::vector<std::string> sources;

    /// Name of a class that the prelude declares, or empty. BuilderEngine uses it as follows:
    ///
    ///     static void attach(const void* functions, void* context) noexcept;
    ///         After loading, before `@init`, with the values of HostInterface, and again with two null pointers after
    ///         `@release`, before the library is closed. Destructors of static objects run after that, perhaps only
    ///         when the process ends, so they must not use the host.
    ///     Invocation(const void* input, std::uint64_t inputBytes);
    ///         For each call of the script, with the bytes that the host passed to `Runtime::process`. An exception
    ///         fails the call.
    ///     input()
    ///         Initializes the parameter below. Only needed if there is one.
    ///     ~Invocation();
    ///         After the script returned or failed, on the same thread.
    std::string invocationType;

    /// Declaration of a variable that the script can use in each call but not in `@init` or `@release`, for example
    /// `const Input& in`. Empty for none.
    std::string inputDeclaration;

    /// Beginnings of names that completion does not offer, in addition to those of BuilderEngine.
    std::vector<std::string> hiddenNamePrefixes;

    /// Call names that the editor dialect emphasizes, in addition to BuilderEngine's own.
    std::vector<std::string> emphasizedCalls;

    /// Text of a new document. Empty selects a template without host names.
    std::string scriptTemplate;

    /// Names that completion offers without a language server, and the text that describes them. BuilderEngine adds
    /// its own.
    std::vector<CatalogEntry> completions;
    std::string reference;
};

} // namespace builder::script
