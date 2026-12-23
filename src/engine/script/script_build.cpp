#include "script/script_internal.hpp"

#include "builder/script/build.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace builder::script {
namespace {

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

} // namespace

ScriptEnvironment detectScriptEnvironment(const engine::ToolPaths& tools,
                                          const engine::ToolchainDefaults& defaults,
                                          const engine::LibraryRegistry& registry,
                                          const std::vector<std::string>& extraIncludeDirs) {
    ScriptEnvironment environment;
    environment.build = engine::detectBuildEnvironment(tools, defaults, registry);
    for (const std::string& dir : extraIncludeDirs) {
        environment.build.extraIncludeDirs.push_back(dir);
    }
    return environment;
}

contracts::EnvironmentId configurationId(const ScriptEnvironment& environment) {
    // Salted with the full build identity, so any BuilderEngine change
    // (even a dirty-tree rebuild) produces a different cache key and the
    // generator always rebuilds; load-time compatibility is separate.
    std::string salt = "builder-engine-build:";
    salt += builder::kBuildIdentity;
    return engine::environmentFingerprint(environment.build, salt);
}

std::optional<ScriptBuildPlan> prepareScriptBuild(const ScriptEnvironment& environment,
                                                  std::string_view scriptCode,
                                                  const std::string& scratchDir,
                                                  std::string* error) {
    const std::string sourcePath = joinPath(scratchDir, kUnifiedSourceFileName);

    const std::vector<Parameter> parameters = parseParameters(scriptCode);
    const GeneratedSource generated = generateUnifiedSource(scriptCode, parameters);
    if (!writeTextFile(sourcePath, generated.text)) {
        if (error) {
            *error = "Failed to create dynamic filter source: " + sourcePath;
        }
        return std::nullopt;
    }

    engine::CompileRequest compileRequest;
    compileRequest.scratchDir = scratchDir;
    compileRequest.sourceFileName = kUnifiedSourceFileName;
    const std::optional<engine::CompilePlan> plan =
        engine::prepareCompile(environment.build, compileRequest, error);
    if (!plan) {
        return std::nullopt;
    }

    ScriptBuildPlan result;
    result.compile = std::move(*plan);
    result.userScriptStartLine = generated.userScriptStartLine;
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

        std::string planError;
        const std::optional<ScriptBuildPlan> plan =
            prepareScriptBuild(environment, request.source, request.scratchDir, &planError);
        if (!plan) {
            return unavailable(planError.empty() ? std::string("Failed to plan script build.") : planError);
        }

        const engine::CompileOutcome outcome =
            engine::compile(plan->compile, cancel, request.timeout, request.maxLogBytes);

        const MappedLog mapped = mapBuildLog(outcome.log, kUnifiedSourceFileName,
                                             plan->userScriptStartLine,
                                             columnOffsets(plan->sourceMap));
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
