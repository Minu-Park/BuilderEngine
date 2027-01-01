#include "script/script_internal.hpp"

#include "builder/script/build.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace builder::script {
namespace {

namespace fs = std::filesystem;

std::string joinPath(const std::string& dir, const std::string& fileName) {
    // QDir::filePath joins with '/' and tolerates a trailing separator.
    if (dir.empty()) {
        return fileName;
    }
    if (dir.back() == '/') {
        return dir + fileName;
    }
    return dir + "/" + fileName;
}

bool writeTextFile(const std::string& path, std::string_view text) {
    std::FILE* file = detail::openForWriting(detail::pathFromUtf8(path));
    if (!file) {
        return false;
    }
    const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    // Closing flushes the last bytes, so it can fail even when every write succeeded.
    return std::fclose(file) == 0 && written;
}

std::string hexFixed(const std::uint64_t value) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

std::string hexConfigDirectory(const std::uint64_t value) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%llx", static_cast<unsigned long long>(value));
    return buffer;
}

constexpr std::string_view kHostObjectPrefix = "host_";
constexpr auto kUnusedHostObjectAge = std::chrono::hours(24 * 30);

// Whether a stored host object can be linked. Marks it as used, which keeps
// removeUnusedHostObjects() away from it. An empty file is what a computer
// that lost power can leave behind.
bool useHostObject(const fs::path& object) {
    std::error_code ec;
    if (!fs::is_regular_file(object, ec) || ec) return false;
    const std::uintmax_t size = fs::file_size(object, ec);
    if (ec || size == 0) return false;
    fs::last_write_time(object, fs::file_time_type::clock::now(), ec);
    return true;
}

bool endsWith(const std::string& text, const std::string_view suffix) {
    return text.size() >= suffix.size()
        && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Whether a host source compile writes files with this name: the stored
// object, and what a cancelled, timed-out or failed compile leaves behind (the
// object before its rename, the compiler's own temporary file, and the batch
// file that starts cl.exe).
bool isHostCompileFile(const std::string& name) {
    return name.compare(0, kHostObjectPrefix.size(), kHostObjectPrefix) == 0
        || endsWith(name, ".o") || endsWith(name, ".obj")
        || endsWith(name, ".o.tmp") || endsWith(name, ".obj.tmp")
        || (name.compare(0, 8, "compile_") == 0 && endsWith(name, ".cmd"));
}

// Removes the host objects of configurations that no build used for a month,
// for example of an earlier version of the host. Touches only directories
// with the name of a configuration that hold nothing but files of host source
// compiles, and leaves whatever another process still holds.
void removeUnusedHostObjects(const fs::path& reuseDir, const std::string& currentConfiguration) {
    const auto oldest = fs::file_time_type::clock::now() - kUnusedHostObjectAge;
    std::error_code ec;
    std::vector<fs::path> unused;
    for (fs::directory_iterator it(reuseDir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        std::error_code entryEc;
        if (name == currentConfiguration || name.size() > 16
            || name.find_first_not_of("0123456789abcdef") != std::string::npos
            || !fs::is_directory(it->symlink_status(entryEc))) {
            continue;
        }
        bool isUnused = true;
        std::vector<fs::path> objects;
        std::error_code objectEc;
        for (fs::directory_iterator object(it->path(), objectEc); !objectEc && object != end; object.increment(objectEc)) {
            const std::string objectName = object->path().filename().u8string();
            const bool isCompileFile = object->is_regular_file(entryEc) && !entryEc
                && isHostCompileFile(objectName);
            const auto used = isCompileFile ? object->last_write_time(entryEc) : fs::file_time_type::max();
            if (!isCompileFile || entryEc || used >= oldest) {
                isUnused = false;
                break;
            }
            objects.push_back(object->path());
        }
        if (objectEc || !isUnused || objects.empty()) continue;
        unused.insert(unused.end(), objects.begin(), objects.end());
        unused.push_back(it->path());
    }
    for (const fs::path& path : unused) {
        std::error_code removeEc;
        fs::remove(path, removeEc);
    }
}

// Same canonical length-prefixed FNV-1a style as engine::environmentFingerprint.
struct HostHasher {
    std::uint64_t hash = 14695981039346656037ull;
    void byte(unsigned char value) {
        hash ^= value;
        hash *= 1099511628211ull;
    }
    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            byte(static_cast<unsigned char>((value >> (8 * i)) & 0xffu));
        }
    }
    void text(const std::string& value) {
        u64(value.size());
        for (const unsigned char ch : value) {
            byte(ch);
        }
    }
};

bool readFileBytes(const std::string& path, std::string* contents, std::string* error) {
    std::error_code ec;
    const fs::path native = detail::pathFromUtf8(path);
    if (!fs::is_regular_file(native, ec) || ec) {
        if (error) *error = "Host file cannot be read: " + path;
        return false;
    }
    std::ifstream in(native, std::ios::binary);
    if (!in) {
        if (error) *error = "Host file cannot be read: " + path;
        return false;
    }
    contents->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) {
        if (error) *error = "Host file cannot be read: " + path;
        return false;
    }
    return true;
}

bool hashIncludeDirectory(const std::string& dir, HostHasher& hasher, std::string* error) {
    const fs::path root = detail::pathFromUtf8(dir);
    std::error_code ec;
    if (dir.empty() || !fs::exists(root, ec) || ec || !fs::is_directory(root, ec) || ec) {
        if (error) *error = "Host include directory cannot be read: " + dir;
        return false;
    }
    std::vector<std::pair<std::string, fs::path>> files;
    fs::recursive_directory_iterator it(root, fs::directory_options::follow_directory_symlink, ec);
    if (ec) {
        if (error) *error = "Host include directory cannot be read: " + dir;
        return false;
    }
    const fs::recursive_directory_iterator end;
    while (it != end) {
        const fs::path path = it->path();
        std::error_code entryEc;
        const bool directory = it->is_directory(entryEc);
        if (entryEc) {
            if (error) *error = "Host include directory cannot be read: " + dir;
            return false;
        }
        if (!directory) {
            const std::string relative = path.lexically_relative(root).generic_string();
            files.emplace_back(relative, path);
        }
        it.increment(ec);
        if (ec) {
            if (error) *error = "Host include directory cannot be read: " + dir;
            return false;
        }
    }
    std::sort(files.begin(), files.end(),
              [](const auto& left, const auto& right) { return left.first < right.first; });
    hasher.u64(files.size());
    for (const auto& [relative, path] : files) {
        std::string contents;
        std::string readError;
        const std::string fullPath = path.u8string();
        if (!readFileBytes(fullPath, &contents, &readError)) {
            if (error) *error = "Host include file cannot be read: " + fullPath;
            return false;
        }
        hasher.text(relative);
        hasher.text(contents);
    }
    return true;
}

// Hashes every build-affecting part of the host profile and returns its hex
// digest. Any unreadable input reports `error` and stops the scan; the digest
// is still returned so the environment has a deterministic value.
std::string hashHostProfile(const HostProfile& host, std::string* error) {
    HostHasher hasher;
    hasher.u64(1); // host content hash version
    bool ok = true;
    const auto fail = [&](const std::string& message) {
        if (ok && error) *error = message;
        ok = false;
    };

    for (const unsigned char ch : host.interfaceId) {
        if (ch < 0x20U || ch > 0x7eU) {
            fail("Host interface id must be printable ASCII.");
            break;
        }
    }
    if (!host.inputDeclaration.empty() && host.invocationType.empty()) {
        fail("Host input declaration requires an invocation type.");
    }

    hasher.u64(host.includeDirs.size());
    for (const std::string& dir : host.includeDirs) {
        hasher.text(dir);
        std::string directoryError;
        if (!hashIncludeDirectory(dir, hasher, &directoryError)) {
            fail(directoryError);
            break;
        }
    }
    if (ok) {
        hasher.u64(host.sources.size());
        for (const std::string& source : host.sources) {
            hasher.text(source);
            std::string contents;
            std::string readError;
            if (!readFileBytes(source, &contents, &readError)) {
                if (error) *error = "Host source cannot be read: " + source;
                ok = false;
                break;
            }
            hasher.text(contents);
        }
    }
    hasher.text(host.prelude);
    hasher.text(host.invocationType);
    hasher.text(host.inputDeclaration);
    hasher.text(host.interfaceId);
    return hexFixed(hasher.hash);
}

// Byte span of one script line's content in the request source, excluding
// the line break (and a CR before it). The count matches the codegen line
// split on '\n': a trailing line break leaves a final empty line.
struct ScriptLineSpan {
    std::size_t start = 0;
    std::size_t end = 0;
};

std::vector<ScriptLineSpan> scriptLineSpans(std::string_view source) {
    std::vector<ScriptLineSpan> spans;
    std::size_t start = 0;
    for (std::size_t i = 0; i < source.size(); ++i) {
        if (source[i] != '\n') {
            continue;
        }
        std::size_t end = i;
        if (end > start && source[end - 1] == '\r') {
            --end;
        }
        spans.push_back({start, end});
        start = i + 1;
    }
    std::size_t end = source.size();
    if (end > start && source[end - 1] == '\r') {
        --end;
    }
    spans.push_back({start, end});
    return spans;
}

// Byte spans split like the parameter parser (CRLF, CR and LF), excluding
// the break: ParameterIssue line numbers follow that split, unlike the
// LF-based scriptLineSpans above used for compiler-log mapping.
std::vector<ScriptLineSpan> scriptIssueLineSpans(std::string_view source) {
    std::vector<ScriptLineSpan> spans;
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < source.size()) {
        if (source[i] == '\r' || source[i] == '\n') {
            spans.push_back({start, i});
            if (source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n') {
                ++i;
            }
            ++i;
            start = i;
        } else {
            ++i;
        }
    }
    spans.push_back({start, source.size()});
    return spans;
}

bool isIdentifierStart(std::uint32_t cp) {
    return cp == '_' || cp == '$' || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || cp >= 0x80;
}

bool isIdentifierContinue(std::uint32_t cp) {
    return isIdentifierStart(cp) || (cp >= '0' && cp <= '9');
}

// Converts one mapped log location to a byte range over the script: the
// identifier at the reported byte column (else one character), the whole
// line without a column, clamped to the line. Nullopt outside the script.
std::optional<contracts::ByteRange> diagnosticRange(
        std::string_view source, const std::vector<ScriptLineSpan>& lines,
        const LogDiagnostic& diagnostic) {
    if (diagnostic.line < 1 || diagnostic.line > static_cast<int>(lines.size())) {
        return std::nullopt;
    }
    const ScriptLineSpan span = lines[static_cast<std::size_t>(diagnostic.line - 1)];
    const std::size_t lineLength = span.end - span.start;
    if (diagnostic.column <= 0) {
        return contracts::ByteRange{span.start, span.end};
    }
    const std::size_t columnIndex = static_cast<std::size_t>(diagnostic.column - 1);
    if (columnIndex >= lineLength) {
        return contracts::ByteRange{span.end, span.end};
    }
    const std::string_view lineText = source.substr(span.start, lineLength);
    std::size_t firstLength = 0;
    const std::uint32_t first = detail::decodeUtf8At(lineText, columnIndex, &firstLength);
    if (firstLength == 0) {
        firstLength = 1;
    }
    if (columnIndex + firstLength > lineText.size()) {
        firstLength = lineText.size() - columnIndex;
    }
    std::size_t endIndex = columnIndex + firstLength;
    if (isIdentifierStart(first)) {
        while (endIndex < lineText.size()) {
            std::size_t length = 0;
            const std::uint32_t cp = detail::decodeUtf8At(lineText, endIndex, &length);
            if (!isIdentifierContinue(cp)) {
                break;
            }
            if (length == 0) {
                length = 1;
            }
            endIndex += length;
        }
        if (endIndex > lineText.size()) {
            endIndex = lineText.size();
        }
    }
    return contracts::ByteRange{span.start + columnIndex, span.start + endIndex};
}

contracts::Severity contractSeverity(LogSeverity severity) {
    switch (severity) {
    case LogSeverity::Note: return contracts::Severity::Information;
    case LogSeverity::Warning: return contracts::Severity::Warning;
    case LogSeverity::Error: return contracts::Severity::Error;
    }
    return contracts::Severity::Error;
}

void truncateLog(std::string& log, std::size_t maxLogBytes, bool& truncated) {
    if (log.size() > maxLogBytes) {
        log.resize(maxLogBytes);
        truncated = true;
    }
}

std::string loweredAscii(std::string_view text) {
    std::string result(text);
    for (char& c : result) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return result;
}

std::string normalizedSlashes(std::string_view text) {
    std::string result(text);
    for (char& c : result) {
        if (c == '\\') c = '/';
    }
    return result;
}

bool lineHasErrorSeverity(std::string_view line) {
    const std::string lower = loweredAscii(line);
    return lower.find(": error") != std::string::npos
        || lower.find(": fatal error") != std::string::npos
        || lower.find(" error c") != std::string::npos
        || lower.find(" fatal error") != std::string::npos;
}

int generatedLineNumberAt(std::string_view line, std::size_t namePos, std::size_t nameLength) {
    std::size_t pos = namePos + nameLength;
    // Accept `:line`, `(line` and `(line,`.
    if (pos >= line.size() || (line[pos] != ':' && line[pos] != '(')) return 0;
    ++pos;
    while (pos < line.size() && line[pos] == ' ') ++pos;
    int value = 0;
    bool digits = false;
    while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
        digits = true;
        if (value < 100000000) value = value * 10 + (line[pos] - '0');
        ++pos;
    }
    return digits ? value : 0;
}

// True when the first error of a failed compile is inside the host prelude or a file below includeDirs, and the script
// did not lead there. The host's part comes first in the translation unit, so its own errors come first as well. A script
// that uses a host template wrongly also produces an error inside a host header; the compiler then names the script line
// next to it (Clang and MSVC after the error, GCC before it).
bool hostPartFailed(std::string_view log, const ScriptBuildPlan& plan, const HostProfile& host) {
    const int scriptEnd = plan.userScriptStartLine + static_cast<int>(plan.sourceMap.size());
    std::vector<std::string> includeDirs;
    for (const std::string& dir : host.includeDirs) {
        if (!dir.empty()) includeDirs.push_back(normalizedSlashes(dir));
    }
    bool hostError = false;
    std::size_t start = 0;
    while (start <= log.size()) {
        const std::size_t newline = log.find('\n', start);
        const std::string line = normalizedSlashes(newline == std::string_view::npos
            ? log.substr(start) : log.substr(start, newline - start));
        const bool error = lineHasErrorSeverity(line);
        if (error && hostError) {
            break;
        }
        const std::string_view generated = kUnifiedSourceFileName;
        const std::size_t position = loweredAscii(line).find(generated);
        const int number = position == std::string::npos
            ? 0 : generatedLineNumberAt(line, position, generated.size());
        if (plan.userScriptStartLine >= 0 && number > plan.userScriptStartLine && number <= scriptEnd) {
            return false;
        }
        if (error) {
            hostError = position != std::string::npos
                ? plan.hostPreludeFirstLine > 0 && number >= plan.hostPreludeFirstLine
                    && number <= plan.hostPreludeLastLine
                : std::any_of(includeDirs.begin(), includeDirs.end(),
                              [&](const std::string& dir) { return line.find(dir) != std::string::npos; });
            if (!hostError) {
                return false;
            }
        }
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    return hostError;
}

std::string sanitizedStem(const std::string& path) {
    const fs::path p = detail::pathFromUtf8(path);
    std::string stem = p.stem().u8string();
    if (stem.empty()) stem = "source";
    for (char& c : stem) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == '_' || c == '-')) c = '_';
    }
    return stem;
}

} // namespace

ScriptEnvironment detectScriptEnvironment(const engine::ToolPaths& tools,
                                          const engine::ToolchainDefaults& defaults,
                                          const engine::LibraryRegistry& registry,
                                          HostProfile host) {
    ScriptEnvironment environment;
    environment.build = engine::detectBuildEnvironment(tools, defaults, registry);
    environment.host = std::move(host);
    for (const std::string& dir : environment.host.includeDirs) {
        environment.build.extraIncludeDirs.push_back(dir);
    }
    std::string hostError;
    environment.hostContentId = hashHostProfile(environment.host, &hostError);
    if (!hostError.empty()) {
        if (environment.build.toolchainError.empty()) {
            environment.build.toolchainError = hostError;
        } else {
            environment.build.toolchainError += "\n" + hostError;
        }
    }
    return environment;
}

contracts::EnvironmentId configurationId(const ScriptEnvironment& environment) {
    // Salted with the full build identity, so any BuilderEngine change
    // (even a dirty-tree rebuild) produces a different cache key and the
    // generator always rebuilds; load-time compatibility is separate.
    std::string salt = "builder-engine-build:";
    salt += builder::kBuildIdentity;
    salt += ":host:";
    salt += environment.hostContentId;
    return engine::environmentFingerprint(environment.build, salt);
}

std::optional<ScriptBuildPlan> prepareScriptBuild(const ScriptEnvironment& environment,
                                                  std::string_view scriptCode,
                                                  const std::string& scratchDir,
                                                  std::string* error,
                                                  const std::vector<std::string>& objectFiles) {
    const std::string sourcePath = joinPath(scratchDir, kUnifiedSourceFileName);

    const std::vector<Parameter> parameters = parseParameters(scriptCode);
    const GeneratedSource generated = generateUnifiedSource(scriptCode, parameters, environment.host);
    if (!writeTextFile(sourcePath, generated.text)) {
        if (error) {
            *error = "Failed to create dynamic filter source: " + sourcePath;
        }
        return std::nullopt;
    }

    engine::CompileRequest compileRequest;
    compileRequest.scratchDir = scratchDir;
    compileRequest.sourceFileName = kUnifiedSourceFileName;
    compileRequest.objectFiles = objectFiles;
    const std::optional<engine::CompilePlan> plan =
        engine::prepareCompile(environment.build, compileRequest, error);
    if (!plan) {
        return std::nullopt;
    }

    ScriptBuildPlan result;
    result.compile = std::move(*plan);
    result.userScriptStartLine = generated.userScriptStartLine;
    result.hostPreludeFirstLine = generated.hostPreludeFirstLine;
    result.hostPreludeLastLine = generated.hostPreludeLastLine;
    result.sourceMap = generated.sourceMap;
    result.configuration = configurationId(environment);
    return result;
}

contracts::BuildResult buildScript(const ScriptEnvironment& environment,
                                   const ScriptBuildRequest& request,
                                   const engine::CancelToken& cancel) {
    contracts::BuildResult result;
    result.id = request.id;
    result.document = request.document;
    try {
        result.environment = configurationId(environment);
        if (cancel.isCancelled()) {
            result.status = contracts::BuildStatus::Cancelled;
            return result;
        }

        const auto unavailable = [&result, &request](const std::string& reason) {
            result.status = contracts::BuildStatus::ToolchainUnavailable;
            result.diagnostics.clear();
            result.artifactPathUtf8.clear();
            std::string log = reason;
            truncateLog(log, request.maxLogBytes, result.logTruncated);
            result.logUtf8 = std::move(log);
            return result;
        };

        if (request.scratchDir.empty()) {
            return unavailable("Scratch directory is empty.");
        }
        const std::filesystem::path scratchPath = detail::pathFromUtf8(request.scratchDir);
        std::error_code ec;
        std::filesystem::create_directories(scratchPath, ec);
        bool scratchIsDirectory = false;
        if (!ec) {
            std::error_code directoryEc;
            scratchIsDirectory = std::filesystem::is_directory(scratchPath, directoryEc);
        }
        if (!scratchIsDirectory) {
            return unavailable("Failed to create scratch directory: " + request.scratchDir);
        }

        if (const std::string validation = environment.build.validationError(); !validation.empty()) {
            return unavailable(validation);
        }

        const auto finishHostFailure = [&](std::string log, bool truncated, const contracts::BuildStatus status) {
            std::string combined = "error: The host's part of the script library did not compile.\n";
            combined += log;
            truncateLog(combined, request.maxLogBytes, truncated);
            result.status = status;
            result.diagnostics.clear();
            result.artifactPathUtf8.clear();
            result.logUtf8 = std::move(combined);
            result.logTruncated = truncated;
            return result;
        };

        // Compile the host's additional sources once per configuration, in a
        // reusable directory, and link the objects into the script library.
        std::vector<std::string> objectFiles;
        if (!environment.host.sources.empty()) {
            const std::uint64_t configValue = result.environment.value;
            const std::string configDirName = hexConfigDirectory(configValue);
            const std::string objectDir = request.reuseDir.empty()
                ? request.scratchDir
                : joinPath(joinPath(request.reuseDir, configDirName), "");
            std::string objectDirPath = objectDir;
            if (!objectDirPath.empty() && objectDirPath.back() == '/') {
                objectDirPath.pop_back();
            }
            std::error_code directoryEc;
            std::filesystem::create_directories(detail::pathFromUtf8(objectDirPath), directoryEc);
            if (directoryEc || !std::filesystem::is_directory(detail::pathFromUtf8(objectDirPath), directoryEc)) {
                return unavailable("Failed to create host object directory: " + objectDirPath);
            }
            const std::string objectSuffix = environment.build.isMsvc() ? ".obj" : ".o";
            bool compiledHostSource = false;
            for (std::size_t i = 0; i < environment.host.sources.size(); ++i) {
                const std::string& source = environment.host.sources[i];
                const std::string finalName = std::string(kHostObjectPrefix) + std::to_string(i) + "_"
                    + sanitizedStem(source) + objectSuffix;
                const std::string finalPath = joinPath(objectDirPath, finalName);
                if (useHostObject(detail::pathFromUtf8(finalPath))) {
                    objectFiles.push_back(finalPath);
                    continue;
                }
                if (cancel.isCancelled()) {
                    result.status = contracts::BuildStatus::Cancelled;
                    return result;
                }
                engine::CompileRequest compileRequest;
                compileRequest.scratchDir = objectDirPath;
                const std::filesystem::path sourceNative = detail::pathFromUtf8(source);
                compileRequest.sourceFileName = sourceNative.is_relative()
                    ? std::filesystem::absolute(sourceNative).u8string() : source;
                compileRequest.extraIncludeDirs = environment.host.includeDirs;
                compileRequest.outputKind = engine::CompileOutputKind::Object;
                std::string planError;
                const std::optional<engine::CompilePlan> objectPlan =
                    engine::prepareCompile(environment.build, compileRequest, &planError);
                if (!objectPlan) {
                    return unavailable(planError.empty()
                        ? std::string("Failed to plan a host source compile.") : planError);
                }
                const engine::CompileOutcome outcome =
                    engine::compile(*objectPlan, cancel, request.timeout, request.maxLogBytes);
                switch (outcome.status) {
                case engine::ProcessStatus::Cancelled:
                    result.status = contracts::BuildStatus::Cancelled;
                    return result;
                case engine::ProcessStatus::TimedOut:
                    result.status = contracts::BuildStatus::TimedOut;
                    return result;
                case engine::ProcessStatus::FailedToStart: {
                    std::string reason = outcome.error.empty()
                        ? std::string("The compiler could not be started for a host source.")
                        : outcome.error;
                    if (!reason.empty() && reason.back() != '\n') reason += '\n';
                    reason += outcome.log;
                    return unavailable(reason);
                }
                case engine::ProcessStatus::Crashed:
                    return finishHostFailure(
                        "error: The compiler was " + outcome.error + ".\n" + outcome.log,
                        outcome.logTruncated, contracts::BuildStatus::Failed);
                case engine::ProcessStatus::Exited:
                    if (outcome.exitCode != 0) {
                        return finishHostFailure(outcome.log, outcome.logTruncated,
                                                 contracts::BuildStatus::Failed);
                    }
                    break;
                }
                std::error_code outputEc;
                if (!std::filesystem::is_regular_file(detail::pathFromUtf8(objectPlan->outputPath), outputEc)) {
                    return finishHostFailure(
                        outcome.log + "The compiler exited successfully but did not produce the expected object: "
                            + objectPlan->outputPath + "\n",
                        outcome.logTruncated, contracts::BuildStatus::Failed);
                }
                std::error_code renameEc;
                std::filesystem::rename(detail::pathFromUtf8(objectPlan->outputPath),
                                        detail::pathFromUtf8(finalPath), renameEc);
                if (renameEc) {
                    // Another concurrent build may have installed the same
                    // configuration's object first; keep that one.
                    if (useHostObject(detail::pathFromUtf8(finalPath))) {
                        std::error_code cleanupEc;
                        std::filesystem::remove(detail::pathFromUtf8(objectPlan->outputPath), cleanupEc);
                    } else {
                        return unavailable("Failed to store the host object: " + finalPath);
                    }
                }
                objectFiles.push_back(finalPath);
                compiledHostSource = true;
            }
            if (compiledHostSource && !request.reuseDir.empty()) {
                removeUnusedHostObjects(detail::pathFromUtf8(request.reuseDir), configDirName);
            }
        }

        std::string planError;
        const std::optional<ScriptBuildPlan> plan =
            prepareScriptBuild(environment, request.source, request.scratchDir, &planError, objectFiles);
        if (!plan) {
            return unavailable(planError.empty() ? std::string("Failed to plan script build.") : planError);
        }

        const engine::CompileOutcome outcome =
            engine::compile(plan->compile, cancel, request.timeout, request.maxLogBytes);

        const MappedLog mapped = mapBuildLog(outcome.log, kUnifiedSourceFileName,
                                             plan->userScriptStartLine,
                                             columnOffsets(plan->sourceMap));
        if (outcome.status == engine::ProcessStatus::Exited && outcome.exitCode != 0
            && hostPartFailed(outcome.log, *plan, environment.host)) {
            return finishHostFailure(outcome.log, outcome.logTruncated, contracts::BuildStatus::Failed);
        }
        const std::vector<ScriptLineSpan> lines = scriptLineSpans(request.source);
        result.diagnostics.reserve(mapped.diagnostics.size());
        for (const LogDiagnostic& diagnostic : mapped.diagnostics) {
            const std::optional<contracts::ByteRange> range =
                diagnosticRange(request.source, lines, diagnostic);
            if (!range) {
                continue;
            }
            result.diagnostics.push_back(contracts::Diagnostic{
                request.document, *range, contractSeverity(diagnostic.severity),
                std::string(), diagnostic.message, std::string("compiler")});
        }

        // @interactive lines that cannot become sliders warn on success and
        // failure alike (the status below is unchanged): one diagnostic over
        // the whole script line and one mapped-style log line per issue.
        const std::vector<ParameterIssue> issues = findParameterIssues(request.source);
        const std::vector<ScriptLineSpan> issueLines = scriptIssueLineSpans(request.source);
        std::vector<std::string> issueLogLines;
        issueLogLines.reserve(issues.size());
        for (const ParameterIssue& issue : issues) {
            if (issue.sourceLine < 0
                || issue.sourceLine >= static_cast<int>(issueLines.size())) {
                continue;
            }
            const ScriptLineSpan span = issueLines[static_cast<std::size_t>(issue.sourceLine)];
            result.diagnostics.push_back(contracts::Diagnostic{
                request.document, contracts::ByteRange{span.start, span.end},
                contracts::Severity::Warning, std::string(), issue.message,
                std::string("script")});
            issueLogLines.push_back(std::string(kUnifiedSourceFileName) + ":"
                + std::to_string(issue.sourceLine + 1) + ": warning: " + issue.message);
        }

        std::string log;
        for (const std::string& line : mapped.lines) {
            log += line;
            log += '\n';
        }
        for (const std::string& line : issueLogLines) {
            log += line;
            log += '\n';
        }
        bool truncated = outcome.logTruncated;
        contracts::BuildStatus status = contracts::BuildStatus::Failed;
        std::string artifact;
        switch (outcome.status) {
        case engine::ProcessStatus::Cancelled:
            status = contracts::BuildStatus::Cancelled;
            break;
        case engine::ProcessStatus::TimedOut:
            status = contracts::BuildStatus::TimedOut;
            break;
        case engine::ProcessStatus::FailedToStart:
            status = contracts::BuildStatus::ToolchainUnavailable;
            if (!outcome.error.empty()) {
                std::string withReason = outcome.error;
                if (withReason.back() != '\n') {
                    withReason += '\n';
                }
                withReason += log;
                log = std::move(withReason);
            }
            break;
        case engine::ProcessStatus::Crashed:
            // First, so that log truncation keeps it.
            status = contracts::BuildStatus::Failed;
            log.insert(0, "error: The compiler was " + outcome.error + ".\n");
            break;
        case engine::ProcessStatus::Exited:
            if (outcome.exitCode == 0) {
                const std::string candidate = outcome.libraryPath.empty()
                    ? plan->compile.outputPath
                    : outcome.libraryPath;
                std::error_code artifactEc;
                if (std::filesystem::is_regular_file(detail::pathFromUtf8(candidate), artifactEc)) {
                    status = contracts::BuildStatus::Succeeded;
                    artifact = candidate;
                } else {
                    log += "Compiler exited successfully but did not produce the expected artifact: "
                        + candidate + "\n";
                }
            } else if (outcome.log.empty()) {
                log.insert(0, "error: The compiler failed with exit code "
                                  + std::to_string(outcome.exitCode) + " and no message.\n");
            }
            break;
        }
        result.status = status;
        result.artifactPathUtf8 = std::move(artifact);
        truncateLog(log, request.maxLogBytes, truncated);
        result.logUtf8 = std::move(log);
        result.logTruncated = truncated;
        return result;
    } catch (const std::exception& exception) {
        result.status = contracts::BuildStatus::ToolchainUnavailable;
        result.diagnostics.clear();
        result.artifactPathUtf8.clear();
        std::string reason = std::string("Script build failed: ") + exception.what();
        truncateLog(reason, request.maxLogBytes, result.logTruncated);
        result.logUtf8 = std::move(reason);
        return result;
    } catch (...) {
        result.status = contracts::BuildStatus::ToolchainUnavailable;
        result.diagnostics.clear();
        result.artifactPathUtf8.clear();
        std::string reason = "Script build failed with an unknown exception.";
        truncateLog(reason, request.maxLogBytes, result.logTruncated);
        result.logUtf8 = std::move(reason);
        return result;
    }
}

} // namespace builder::script
