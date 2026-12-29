#include "script/script_internal.hpp"
#include "script/script_line_state.hpp"
#include "script/wrapper_codegen.hpp"

#include "builder/script/build.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct ScriptSourceLine {
    int lineNumber = 0;
    std::string text;
    int generatedPrefixLength = 0;
    bool startsInCode = true;
};

struct ScriptLifecycleSections {
    enum class Phase {
        ProcessBeforeInit,
        Init,
        ProcessAfterInit,
        Release,
        AfterRelease
    };

    std::vector<ScriptSourceLine> preamble;
    std::vector<ScriptSourceLine> init;
    std::vector<ScriptSourceLine> process;
    std::vector<ScriptSourceLine> release;
    Phase phase = Phase::ProcessBeforeInit;
};

std::string parseScriptLifecycleSections(
    std::string_view scriptCode, ScriptLifecycleSections& sections) {
    using Phase = ScriptLifecycleSections::Phase;
    using namespace builder::script::detail;
    const std::vector<std::string> lines = splitKeepEmpty(scriptCode, '\n');
    const std::vector<std::string_view> lineViews(lines.begin(), lines.end());
    const auto states = scanLineStates(lineViews);

    const auto errorAt = [](const int lineNumber, const std::string& detail) {
        return "Script lifecycle marker error at line " + std::to_string(lineNumber) + ": " + detail;
    };

    for (int index = 0; index < static_cast<int>(lines.size()); ++index) {
        std::string line = lines[static_cast<std::size_t>(index)];
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        const int lineNumber = index + 1;
        const std::string_view trimmed = trimScriptWhitespace(line);

        const bool codeStart = states[static_cast<std::size_t>(index)].start == LineState::Start::Code;

        if (codeStart && trimmed == "@init") {
            if (sections.phase != Phase::ProcessBeforeInit) {
                return errorAt(lineNumber, "@init must appear once before @release.");
            }
            sections.preamble = std::move(sections.process);
            sections.process.clear();
            sections.phase = Phase::Init;
            continue;
        }
        if (codeStart && trimmed == "@endinit") {
            if (sections.phase != Phase::Init) {
                return errorAt(lineNumber, "@endinit has no matching @init.");
            }
            sections.phase = Phase::ProcessAfterInit;
            continue;
        }
        if (codeStart && trimmed == "@release") {
            if (sections.phase != Phase::ProcessBeforeInit && sections.phase != Phase::ProcessAfterInit) {
                return errorAt(lineNumber, "@release must appear at most once and outside @init.");
            }
            sections.phase = Phase::Release;
            continue;
        }
        if (codeStart && trimmed == "@endrelease") {
            if (sections.phase != Phase::Release) {
                return errorAt(lineNumber, "@endrelease has no matching @release.");
            }
            sections.phase = Phase::AfterRelease;
            continue;
        }
        if (codeStart && (trimmed == "@process" || trimmed == "@endprocess")) {
            return errorAt(lineNumber, "@process is implicit; keep per-invocation code outside lifecycle blocks.");
        }

        switch (sections.phase) {
        case Phase::Init:
            sections.init.push_back({lineNumber, std::move(line), 0, codeStart});
            break;
        case Phase::Release:
            sections.release.push_back({lineNumber, std::move(line), 0, codeStart});
            break;
        case Phase::ProcessBeforeInit:
        case Phase::ProcessAfterInit:
            sections.process.push_back({lineNumber, std::move(line), 0, codeStart});
            break;
        case Phase::AfterRelease:
            if (!trimmed.empty()) {
                return errorAt(lineNumber, "No code is allowed after @endrelease.");
            }
            break;
        }
    }

    if (sections.phase == Phase::Init) {
        return errorAt(static_cast<int>(lines.size()), "@init is missing @endinit.");
    }
    if (sections.phase == Phase::Release) {
        return errorAt(static_cast<int>(lines.size()), "@release is missing @endrelease.");
    }
    return {};
}

std::string escapedCppStringLiteral(std::string_view value) {
    std::string escaped(value);
    builder::script::detail::replaceAll(escaped, "\\", "\\\\");
    builder::script::detail::replaceAll(escaped, "\"", "\\\"");
    builder::script::detail::replaceAll(escaped, "\n", "\\n");
    return escaped;
}

std::optional<std::size_t> includeDirectiveEnd(std::string_view line) {
    using namespace builder::script::detail;
    std::size_t pos = 0;
    std::size_t len = 0;
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    if (pos >= line.size() || line[pos] != '#') {
        return std::nullopt;
    }
    ++pos;
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    const std::string_view keyword = "include";
    if (line.substr(pos, keyword.size()) != keyword) {
        return std::nullopt;
    }
    pos += keyword.size();
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    if (pos >= line.size()) {
        return std::nullopt;
    }
    if (line[pos] == '<') {
        const std::size_t close = line.find('>', pos + 1);
        if (close != std::string_view::npos && close > pos + 1) return close + 1;
        return std::nullopt;
    }
    if (line[pos] == '"') {
        const std::size_t close = line.find('"', pos + 1);
        if (close != std::string_view::npos && close > pos + 1) return close + 1;
        return std::nullopt;
    }
    return std::nullopt;
}

bool matchesIncludeDirective(std::string_view line) {
    return includeDirectiveEnd(line).has_value();
}

// Only recognize an include prologue, not general preprocessor input.
std::string_view directiveName(std::string_view text) {
    using builder::script::detail::trimScriptWhitespace;
    text = trimScriptWhitespace(text);
    if (text.empty() || text.front() != '#') return {};
    text = trimScriptWhitespace(text.substr(1));
    return text.substr(0, text.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"));
}

bool opensConditional(std::string_view name) {
    return name == "if" || name == "ifdef" || name == "ifndef";
}

bool prologueTrivia(std::string_view trimmed) {
    return trimmed.empty() || trimmed.substr(0, 2) == "//";
}


bool hasPotentialBlockComment(std::string_view text, std::string_view directive) {
    using builder::script::detail::trimScriptWhitespace;
    if (text.find("/*") == std::string_view::npos) return false;

    // Ignore a block marker only after an actual line-comment opener. Header
    // names and quote tokens can contain "//", so scan past those first.
    constexpr std::string_view identifierChars =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    const auto isIdentifierChar = [](char ch) {
        return std::string_view(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")
            .find(ch) != std::string_view::npos;
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto pair = text.substr(i, 2);
        if (pair == "//") return false;
        if (pair == "/*") return true;

        if (text[i] == '<') {
            auto before = trimScriptWhitespace(text.substr(0, i));
            bool header = directive == "include" &&
                trimScriptWhitespace(before.substr(1)) == "include";
            if (!header && !before.empty() && before.back() == '(') {
                before = trimScriptWhitespace(before.substr(0, before.size() - 1));
                const auto separator = before.find_last_not_of(identifierChars);
                const auto name = before.substr(separator == std::string_view::npos ? 0 : separator + 1);
                header = name == "__has_include" || name == "__has_include_next";
            }
            if (header) {
                const auto end = text.find('>', i + 1);
                if (end == std::string_view::npos ||
                    text.substr(i, end - i).find("/*") != std::string_view::npos) return true;
                i = end;
            }
        } else if (text[i] >= '0' && text[i] <= '9'
                   && (i == 0 || !isIdentifierChar(text[i - 1]))) {
            // A single quote inside a pp-number is a digit separator.
            while (i + 1 < text.size()) {
                const char next = text[i + 1];
                if (isIdentifierChar(next) || next == '.') {
                    ++i;
                } else if (next == '\'' && i + 2 < text.size() && isIdentifierChar(text[i + 2])) {
                    i += 2;
                } else {
                    break;
                }
            }
        } else if (text[i] == '"' || text[i] == '\'') {
            const auto start = i;
            const char quote = text[i++];
            while (i < text.size() && text[i] != quote) {
                if (text[i] == '\\' && i + 1 < text.size()) ++i;
                ++i;
            }
            if (i == text.size() ||
                text.substr(start, i - start).find("/*") != std::string_view::npos) return true;
        }
    }
    return false;
}

// Find a balanced group of only literal includes, conditional directives
// and trivia. Copy its original physical lines, including line splices.
std::optional<std::size_t> guardedIncludeEnd(
    const std::vector<ScriptSourceLine>& lines, std::size_t first) {
    int depth = 0;
    bool withInclude = false;
    for (std::size_t i = first; i < lines.size(); ++i) {
        std::string logical;
        for (;;) {
            const auto& physical = lines[i].text;
            if (lines[i].lineNumber != lines[first].lineNumber + static_cast<int>(i - first)) {
                return std::nullopt;
            }
            const bool continued = !physical.empty() && physical.back() == '\\';
            if (!continued) {
                const auto trimmed = builder::script::detail::trimScriptWhitespace(physical);
                // Leave compiler-specific trailing-space splices to the old path.
                if (!trimmed.empty() && trimmed.back() == '\\') return std::nullopt;
                logical += physical;
                break;
            }
            logical.append(physical, 0, physical.size() - 1);
            if (++i == lines.size()) return std::nullopt;
        }
        const auto trimmed = builder::script::detail::trimScriptWhitespace(logical);
        // Line splicing precedes comment recognition. A block marker in a
        // logical line comment is just text; other uses stay conservative.
        if (prologueTrivia(trimmed)) continue;
        const auto name = directiveName(trimmed);
        if (hasPotentialBlockComment(trimmed, name)) return std::nullopt;
        if (opensConditional(name)) {
            ++depth;
        } else if (name == "endif") {
            if (--depth == 0) return withInclude ? std::optional<std::size_t>(i) : std::nullopt;
        } else if (matchesIncludeDirective(logical)) {
            withInclude = true;
        } else if (name != "elif" && name != "else") {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

// Appends one embedded wrapper header and a blank line.
void appendHeader(std::string& source, std::string_view header) {
    source += header;
    source += "\n";
}

} // namespace

namespace builder::script {

GeneratedSource generateUnifiedSource(
    std::string_view scriptCode,
    const std::vector<Parameter>& parameters,
    const HostProfile& host) {
    using namespace detail;
    namespace wrapper = codegen::wrapper;
    GeneratedSource result;
    std::string& source = result.text;
    result.sourceMap.assign(
        static_cast<std::size_t>(countNewlines(scriptCode) + 1),
        engine::SourceMapEntry{});

    ScriptLifecycleSections sections;
    const std::string lifecycleError = parseScriptLifecycleSections(scriptCode, sections);
    if (!lifecycleError.empty()) {
        source += "#error \"";
        source += escapedCppStringLiteral(lifecycleError);
        source += "\"\n";
        result.userScriptStartLine = 0;
        return result;
    }

    struct HoistedLine {
        ScriptSourceLine line;
        bool groupStart = false;
        bool groupEnd = false;
    };
    std::vector<HoistedLine> hoistedIncludes;
    const auto hoistIncludes = [&](std::vector<ScriptSourceLine>& lines) {
        bool leading = true;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            auto& line = lines[i];
            if (!line.startsInCode) {
                leading = false;
                continue;
            }
            leading = leading && line.lineNumber == static_cast<int>(i) + 1;
            if (leading && opensConditional(directiveName(line.text))) {
                if (const auto end = guardedIncludeEnd(lines, i)) {
                    for (auto j = i; j <= *end; ++j) {
                        hoistedIncludes.push_back({lines[j], j == i, j == *end});
                        // Leave the original rows in the wrapper; their source map now
                        // points to the real relocated directive instead.
                        lines[j].text.clear();
                    }
                    i = *end;
                    continue;
                }
                leading = false;
            }
            const auto includeEnd = includeDirectiveEnd(line.text);
            const bool include = includeEnd.has_value();
            if (leading) {
                const auto trimmed = trimScriptWhitespace(line.text);
                leading = (prologueTrivia(trimmed)
                           || (include && !hasPotentialBlockComment(trimmed, "include")))
                    && (trimmed.empty() || trimmed.back() != '\\');
            }
            if (include) {
                const auto suffix = trimScriptWhitespace(std::string_view(line.text).substr(*includeEnd));
                const bool continuesComment = i + 1 < lines.size()
                    && lines[i + 1].lineNumber == line.lineNumber + 1
                    && !lines[i + 1].startsInCode
                    && (suffix.substr(0, 2) == "/*" || suffix.substr(0, 2) == "//");
                if (continuesComment) {
                    // A lone opening comment (or a spliced line comment)
                    // cannot move independently of its following source rows.
                    // Hoist the complete literal header, not its comment.
                    hoistedIncludes.push_back({line});
                    hoistedIncludes.back().line.text.resize(*includeEnd);
                    // Preserve the comment opener, line splice and columns in
                    // the body; only the relocated directive becomes spaces.
                    line.text.replace(0, *includeEnd, *includeEnd, ' ');
                } else {
                    hoistedIncludes.push_back({line});
                    const std::string generatedPrefix = "// [hoisted] ";
                    line.text.insert(0, generatedPrefix);
                    line.generatedPrefixLength += static_cast<int>(generatedPrefix.size());
                }
            }
        }
    };
    hoistIncludes(sections.preamble);
    hoistIncludes(sections.init);
    hoistIncludes(sections.process);
    hoistIncludes(sections.release);
    const bool hasLifecycle = sections.phase != ScriptLifecycleSections::Phase::ProcessBeforeInit;

    // Core C++ standard headers
    appendHeader(source, wrapper::std_headers);

    if (hasLifecycle) {
        source += "#include <coroutine>\n\n";
    }

    if (!host.prelude.empty()) {
        result.hostPreludeFirstLine = countNewlines(source) + 1;
        source += host.prelude;
        if (source.empty() || source.back() != '\n') {
            source += '\n';
        }
        result.hostPreludeLastLine = countNewlines(source);
        source += "\n";
    }

    // `#line` for the next line's own physical (1-based) number.
    const auto restorePhysicalLines = [](std::string& out) {
        out += "#line ";
        out += std::to_string(countNewlines(out) + 2);
        out += " \"dynamic_filter.cpp\"\n";
    };

    // Hoisted user includes. Guarded groups need diagnostics at their
    // original script lines; the common logical base is known after the prelude.
    std::vector<std::pair<std::size_t, int>> guardedLineDirectives;
    if (!hoistedIncludes.empty()) {
        source += "// Hoisted user includes\n";
        for (const auto& include : hoistedIncludes) {
            const auto& includeLine = include.line;
            if (include.groupStart) {
                source += "#line ";
                guardedLineDirectives.emplace_back(source.size(), includeLine.lineNumber);
                source += "0 \"dynamic_filter.cpp\"\n";
            }
            if (includeLine.lineNumber > 0
                && includeLine.lineNumber <= static_cast<int>(result.sourceMap.size())) {
                engine::SourceMapEntry& entry = result.sourceMap[static_cast<std::size_t>(includeLine.lineNumber - 1)];
                entry.wrapperLine = countNewlines(source);
                entry.wrapperColumnOffset = 0;
            }
            source += includeLine.text;
            source += "\n";
            if (include.groupEnd) restorePhysicalLines(source);
        }
        source += "\n";
    }

    appendHeader(source, wrapper::log_callback);
    appendHeader(source, wrapper::checkpoint);
    appendHeader(source, wrapper::log_stream);
    source += "#define cout _dynamicFilterCout\n";
    source += "#define cerr _dynamicFilterCerr\n";
    source += "#define endl DynamicFilterLogEndl{}\n\n";

    const int userScriptBaseLine = countNewlines(source);
    result.userScriptStartLine = userScriptBaseLine;
    for (auto it = guardedLineDirectives.rbegin(); it != guardedLineDirectives.rend(); ++it) {
        source.replace(it->first, 1, std::to_string(userScriptBaseLine + it->second));
    }

    const auto emitUserLines = [&](const std::vector<ScriptSourceLine>& lines, const std::string& indent) {
        if (lines.empty()) {
            return;
        }

        source += "#line ";
        source += std::to_string(userScriptBaseLine + lines.front().lineNumber);
        source += " \"dynamic_filter.cpp\"\n";
        for (const ScriptSourceLine& sourceLine : lines) {
            // Only a line a parsed parameter actually came from is commented
            // out; its generated declaration replaces it. Every other line
            // (a const or expression default the parser rejected, a manually
            // supplied parameter with sourceLine == -1) stays live code.
            bool isInteractiveParameter = false;
            for (const Parameter& parameter : parameters) {
                if (sourceLine.startsInCode && parameter.sourceLine == sourceLine.lineNumber - 1) {
                    isInteractiveParameter = true;
                    break;
                }
            }
            // Added indentation on a raw-string continuation changes its
            // actual value. Both comment and literal continuations retain
            // their source columns and are emitted as written.
            const std::string_view lineIndent = sourceLine.startsInCode
                ? std::string_view(indent) : std::string_view{};
            const std::string emittedPrefix = isInteractiveParameter
                ? "// [interactive parameter] "
                : "";
            if (sourceLine.lineNumber > 0
                && sourceLine.lineNumber <= static_cast<int>(result.sourceMap.size())) {
                engine::SourceMapEntry& entry = result.sourceMap[static_cast<std::size_t>(sourceLine.lineNumber - 1)];
                if (!entry.isValid()) {
                    entry.wrapperLine = countNewlines(source);
                    entry.wrapperColumnOffset = static_cast<int>(lineIndent.size())
                        + static_cast<int>(emittedPrefix.size())
                        + sourceLine.generatedPrefixLength;
                }
            }
            source += lineIndent;
            source += emittedPrefix;
            source += sourceLine.text;
            source += "\n";
        }
    };

    // The variable keeps the type its script line declares.
    const auto parameterType = [](const Parameter& parameter) -> std::string {
        if (parameter.isBool) return "bool";
        if (parameter.decimals == 0) return "int";
        return parameter.isFloat ? "float" : "double";
    };
    // Sliders send doubles: the sent value, or the default when none was sent.
    const auto parameterValue = [](const Parameter& parameter, const std::size_t index, const char* count,
                                   const char* values) {
        const std::string slot = std::to_string(index);
        return "(" + std::string(count) + " > " + slot + ") ? " + values + "[" + slot + "] : "
            + formatScriptDouble(parameter.defaultValue);
    };
    const auto convertedParameter = [&](const Parameter& parameter, const std::string& value) {
        if (parameter.isBool) return "(" + value + ") > 0.5";
        const std::string type = parameterType(parameter);
        return type == "double" ? value : "static_cast<" + type + ">(" + value + ")";
    };

    // Parameter declarations are generated before the user lines' #line
    // directive. Unlike Playground, each declaration with a script line gets
    // its own `#line <script line>` so compiler errors in it are reported in
    // the remapped script range; numbering is restored to the physical line
    // after the block. (Playground reported them with physical numbers, which
    // overlap the remapped range.) Positions for clangd are unaffected: LSP
    // uses physical lines, and the source map records physical lines.
    const auto emitParameterDeclarations = [&](const std::string& indent, const bool initialValues) {
        bool remapped = false;
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            const Parameter& parameter = parameters[i];
            const std::string value = initialValues
                ? formatScriptDouble(parameter.defaultValue)
                : parameterValue(parameter, i, "paramCount", "params");
            const std::string declaration = parameterType(parameter) + " " + parameter.varName + " = "
                + convertedParameter(parameter, value) + ";";

            if (parameter.sourceLine >= 0
                && parameter.sourceLine < static_cast<int>(result.sourceMap.size())) {
                source += "#line ";
                source += std::to_string(userScriptBaseLine + parameter.sourceLine + 1);
                source += " \"dynamic_filter.cpp\"\n";
                remapped = true;
            } else if (remapped) {
                restorePhysicalLines(source);
                remapped = false;
            }
            if (parameter.sourceLine >= 0
                && parameter.sourceLine < static_cast<int>(result.sourceMap.size())
                && parameter.variableColumn >= 0) {
                const int wrapperVariableColumn = static_cast<int>(indent.size())
                    + static_cast<int>(declaration.find(' ')) + 1;
                engine::SourceMapEntry& entry = result.sourceMap[static_cast<std::size_t>(parameter.sourceLine)];
                entry.wrapperLine = countNewlines(source);
                entry.wrapperColumnOffset = wrapperVariableColumn - parameter.variableColumn;
                entry.sourceColumnStart = parameter.variableColumn;
                entry.sourceColumnLength = static_cast<int>(parameter.varName.size());
            }
            source += indent;
            source += declaration;
            source += "\n";
        }
        if (remapped) {
            restorePhysicalLines(source);
        }
    };

    const auto emitParameterUpdates = [&](const std::string& indent) {
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            const Parameter& parameter = parameters[i];
            source += indent;
            source += parameter.varName;
            source += " = ";
            source += convertedParameter(parameter,
                                         parameterValue(parameter, i, "_dynamicFilterScriptParamCount",
                                                        "_dynamicFilterScriptParams"));
            source += ";\n";
        }
    };

    const bool hasInvocation = !host.invocationType.empty();
    const bool hasInputParameter = hasInvocation && !host.inputDeclaration.empty();

    if (hasLifecycle) {
        source += "\n";
        appendHeader(source, wrapper::lifecycle_task);
        if (hasInvocation) {
            source += "static ";
            source += host.invocationType;
            source += "* _dynamicFilterCurrentInvocation = nullptr;\n\n";
        }
        source += "DynamicFilterScriptTask runDynamicFilterScript() {\n";
        // Declarations first, so preamble code (everything before @init)
        // can already use the parameters it names.
        emitParameterDeclarations("    ", true);
        emitUserLines(sections.preamble, "    ");
        emitUserLines(sections.init, "    ");
        source += "    while (true) {\n";
        source += "        co_await std::suspend_always{};\n";
        source += "        if (_dynamicFilterScriptReleaseRequested) break;\n";
        emitParameterUpdates("        ");
        // A per-invocation exception fails only that invocation. The lifecycle keeps
        // running so later frames are processed and `@release` still executes.
        source += "        try {\n";
        if (hasInputParameter) {
            source += "        [&](";
            source += host.inputDeclaration;
            source += ") {\n";
        } else {
            source += "        [&]() {\n";
        }
        emitUserLines(sections.process, "            ");
        if (hasInputParameter) {
            source += "        }(_dynamicFilterCurrentInvocation->input());\n";
        } else {
            source += "        }();\n";
        }
        source += "        } catch (const std::exception& exception) {\n";
        source += "            _dynamicFilterScriptInvocationFailed = true;\n";
        source += "            _dynamicFilterReportException(\"Script\", exception.what());\n";
        source += "        } catch (...) {\n";
        source += "            _dynamicFilterScriptInvocationFailed = true;\n";
        source += "            _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
        source += "        }\n";
        source += "    }\n";
        emitUserLines(sections.release, "    ");
        source += "    co_return;\n";
        source += "}\n\n";
    }

    source += "extern \"C\" {\n";
    appendHeader(source, wrapper::exports);
    if (hasInvocation) {
        source += "DYNAMIC_FILTER_EXPORT void set_script_host(const void* functions, void* context) noexcept {\n";
        source += "    try {\n";
        source += "        ";
        source += host.invocationType;
        source += "::attach(functions, context);\n";
        source += "    } catch (...) {\n";
        source += "        _dynamicFilterReportException(\"Host\", \"attach failed\");\n";
        source += "    }\n";
        source += "}\n\n";
    } else {
        source += "DYNAMIC_FILTER_EXPORT void set_script_host(const void* functions, void* context) noexcept {\n";
        source += "    (void)functions;\n";
        source += "    (void)context;\n";
        source += "}\n\n";
    }
    source += "DYNAMIC_FILTER_EXPORT const char* builder_script_interface() noexcept { return \"";
    source += escapedCppStringLiteral(host.interfaceId);
    source += "\"; }\n\n";
    source += "DYNAMIC_FILTER_EXPORT const char* builder_engine_version() { return \"";
    source += escapedCppStringLiteral(builder::kVersion);
    source += "\"; }\n\n";
    source += "DYNAMIC_FILTER_EXPORT const char* builder_engine_build_identity() { return \"";
    source += escapedCppStringLiteral(builder::kBuildIdentity);
    source += "\"; }\n\n";

    if (hasLifecycle) {
        appendHeader(source, wrapper::lifecycle_entry_points);
    } else {
        source += "DYNAMIC_FILTER_EXPORT std::int32_t initialize_script() noexcept { return _dynamicFilterStatusOk; }\n\n";
        source += "DYNAMIC_FILTER_EXPORT std::int32_t release_script() noexcept { return _dynamicFilterStatusOk; }\n\n";
    }

    source += "DYNAMIC_FILTER_EXPORT std::int32_t process_script(\n";
    source += "    const void* input, std::uint64_t inputBytes, const double* params, std::int32_t paramCount) noexcept {\n";
    source += "    _dynamicFilterInvocationStart = DynamicFilterClock::now();\n";
    source += "    _dynamicFilterLastCheckpoint = _dynamicFilterInvocationStart;\n\n";

    if (hasLifecycle) {
        source += "    if (!_dynamicFilterScriptInitialized || !_dynamicFilterScriptTask.valid() || _dynamicFilterScriptTask.done()) return _dynamicFilterStatusFailed;\n";
        source += "    _dynamicFilterScriptParams = params;\n";
        source += "    _dynamicFilterScriptParamCount = paramCount;\n";
        source += "    _dynamicFilterScriptInvocationFailed = false;\n";
        source += "    std::int32_t status = _dynamicFilterStatusOk;\n";
        if (hasInvocation) {
            source += "    try {\n";
            source += "        ";
            source += host.invocationType;
            source += " invocation(input, inputBytes);\n";
            source += "        _dynamicFilterCurrentInvocation = &invocation;\n";
            source += "        try {\n";
            source += "            _dynamicFilterScriptTask.resume();\n";
            source += "        } catch (const std::exception& exception) {\n";
            source += "            _dynamicFilterReportException(\"Script\", exception.what());\n";
            source += "            status = _dynamicFilterStatusFailed;\n";
            source += "        } catch (...) {\n";
            source += "            _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
            source += "            status = _dynamicFilterStatusFailed;\n";
            source += "        }\n";
            source += "        _dynamicFilterCurrentInvocation = nullptr;\n";
            source += "    } catch (const std::exception& exception) {\n";
            source += "        _dynamicFilterReportException(\"Script\", exception.what());\n";
            source += "        status = _dynamicFilterStatusFailed;\n";
            source += "    } catch (...) {\n";
            source += "        _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
            source += "        status = _dynamicFilterStatusFailed;\n";
            source += "    }\n";
        } else {
            source += "    try {\n";
            source += "        _dynamicFilterScriptTask.resume();\n";
            source += "    } catch (const std::exception& exception) {\n";
            source += "        _dynamicFilterReportException(\"Script\", exception.what());\n";
            source += "        status = _dynamicFilterStatusFailed;\n";
            source += "    } catch (...) {\n";
            source += "        _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
            source += "        status = _dynamicFilterStatusFailed;\n";
            source += "    }\n";
        }
        source += "    if (_dynamicFilterScriptInvocationFailed) status = _dynamicFilterStatusFailed;\n";
        source += "    _dynamicFilterScriptParams = nullptr;\n";
        source += "    _dynamicFilterScriptParamCount = 0;\n";
        source += "    _dynamicFilterFlushLogs();\n";
        source += "    return status;\n";
    } else {
        emitParameterDeclarations("    ", false);
        source += "    std::int32_t status = _dynamicFilterStatusOk;\n";
        source += "    try {\n";
        if (hasInvocation) {
            source += "        ";
            source += host.invocationType;
            source += " invocation(input, inputBytes);\n";
        }
        if (hasInputParameter) {
            source += "        [&](";
            source += host.inputDeclaration;
            source += ") {\n";
        } else {
            source += "        [&]() {\n";
        }
        source += "    // USER SCRIPT START\n";
        emitUserLines(sections.process, "    ");
        source += "    // USER SCRIPT END\n";
        if (hasInputParameter) {
            source += "        }(invocation.input());\n";
        } else {
            source += "        }();\n";
        }
        source += "    } catch (const std::exception& exception) {\n";
        source += "        _dynamicFilterReportException(\"Script\", exception.what());\n";
        source += "        status = _dynamicFilterStatusFailed;\n";
        source += "    } catch (...) {\n";
        source += "        _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
        source += "        status = _dynamicFilterStatusFailed;\n";
        source += "    }\n";
        source += "    _dynamicFilterFlushLogs();\n";
        source += "    return status;\n";
    }

    source += "}\n";
    source += "}\n";
    return result;
}

} // namespace builder::script
