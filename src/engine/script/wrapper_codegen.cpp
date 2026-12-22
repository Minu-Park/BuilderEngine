#include "script/script_internal.hpp"
#include "script/wrapper_codegen.hpp"

#include "builder/script/build.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

struct ScriptSourceLine {
    int lineNumber = 0;
    std::string text;
    int generatedPrefixLength = 0;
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

        if (trimmed == "@init") {
            if (sections.phase != Phase::ProcessBeforeInit) {
                return errorAt(lineNumber, "@init must appear once before @release.");
            }
            sections.preamble = std::move(sections.process);
            sections.process.clear();
            sections.phase = Phase::Init;
            continue;
        }
        if (trimmed == "@endinit") {
            if (sections.phase != Phase::Init) {
                return errorAt(lineNumber, "@endinit has no matching @init.");
            }
            sections.phase = Phase::ProcessAfterInit;
            continue;
        }
        if (trimmed == "@release") {
            if (sections.phase != Phase::ProcessBeforeInit && sections.phase != Phase::ProcessAfterInit) {
                return errorAt(lineNumber, "@release must appear at most once and outside @init.");
            }
            sections.phase = Phase::Release;
            continue;
        }
        if (trimmed == "@endrelease") {
            if (sections.phase != Phase::Release) {
                return errorAt(lineNumber, "@endrelease has no matching @release.");
            }
            sections.phase = Phase::AfterRelease;
            continue;
        }
        if (trimmed == "@process" || trimmed == "@endprocess") {
            return errorAt(lineNumber, "@process is implicit; keep per-frame code outside lifecycle blocks.");
        }

        switch (sections.phase) {
        case Phase::Init:
            sections.init.push_back({lineNumber, std::move(line)});
            break;
        case Phase::Release:
            sections.release.push_back({lineNumber, std::move(line)});
            break;
        case Phase::ProcessBeforeInit:
        case Phase::ProcessAfterInit:
            sections.process.push_back({lineNumber, std::move(line)});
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

bool matchesIncludeDirective(std::string_view line) {
    using namespace builder::script::detail;
    std::size_t pos = 0;
    std::size_t len = 0;
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    if (pos >= line.size() || line[pos] != '#') {
        return false;
    }
    ++pos;
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    const std::string_view keyword = "include";
    if (line.substr(pos, keyword.size()) != keyword) {
        return false;
    }
    pos += keyword.size();
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    if (pos >= line.size()) {
        return false;
    }
    if (line[pos] == '<') {
        const std::size_t close = line.find('>', pos + 1);
        return close != std::string_view::npos && close > pos + 1;
    }
    if (line[pos] == '"') {
        const std::size_t close = line.find('"', pos + 1);
        return close != std::string_view::npos && close > pos + 1;
    }
    return false;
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

} // namespace

namespace builder::script {

GeneratedSource generateUnifiedSource(
    std::string_view scriptCode,
    const std::vector<Parameter>& parameters) {
    using namespace detail;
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
            const bool include = matchesIncludeDirective(line.text);
            if (leading) {
                const auto trimmed = trimScriptWhitespace(line.text);
                leading = (prologueTrivia(trimmed)
                           || (include && !hasPotentialBlockComment(trimmed, "include")))
                    && (trimmed.empty() || trimmed.back() != '\\');
            }
            if (include) {
                hoistedIncludes.push_back({line});
                const std::string generatedPrefix = "// [hoisted] ";
                line.text.insert(0, generatedPrefix);
                line.generatedPrefixLength += static_cast<int>(generatedPrefix.size());
            }
        }
    };
    hoistIncludes(sections.preamble);
    hoistIncludes(sections.init);
    hoistIncludes(sections.process);
    hoistIncludes(sections.release);
    const bool hasLifecycle = sections.phase != ScriptLifecycleSections::Phase::ProcessBeforeInit;

    // Core C++ standard headers
    source += "#include <algorithm>\n";
    source += "#include <array>\n";
    source += "#include <atomic>\n";
    source += "#include <chrono>\n";
    source += "#include <cmath>\n";
    source += "#include <cstddef>\n";
    source += "#include <cstdint>\n";
    source += "#include <cstring>\n";
    source += "#include <exception>\n";
    source += "#include <iostream>\n";
    source += "#include <limits>\n";
    source += "#include <map>\n";
    source += "#include <memory>\n";
    source += "#include <mutex>\n";
    source += "#include <numeric>\n";
    source += "#include <optional>\n";
    source += "#include <ostream>\n";
    source += "#include <sstream>\n";
    source += "#include <stdexcept>\n";
    source += "#include <string>\n";
    source += "#include <thread>\n";
    source += "#include <unordered_map>\n";
    source += "#include <vector>\n\n";

    if (hasLifecycle) {
        source += "#include <coroutine>\n\n";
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

    source += "#if defined(_WIN32)\n";
    source += "#define DYNAMIC_FILTER_EXPORT __declspec(dllexport)\n";
    source += "#else\n";
    source += "#define DYNAMIC_FILTER_EXPORT __attribute__((visibility(\"default\")))\n";
    source += "#endif\n\n";
    source += "using DynamicFilterLogCallback = void (*)(const char*, int, void*);\n";
    source += "static DynamicFilterLogCallback _dynamicFilterLogCallback = nullptr;\n";
    source += "static void* _dynamicFilterLogUserData = nullptr;\n";
    source += "static std::mutex _dynamicFilterLogCallbackMutex;\n";
    source += "static void _dynamicFilterSetLogCallback(DynamicFilterLogCallback callback, void* userData) {\n";
    source += "    std::lock_guard<std::mutex> lock(_dynamicFilterLogCallbackMutex);\n";
    source += "    _dynamicFilterLogCallback = callback;\n";
    source += "    _dynamicFilterLogUserData = userData;\n";
    source += "}\n";
    source += "static std::pair<DynamicFilterLogCallback, void*> _dynamicFilterCurrentLogCallback() {\n";
    source += "    std::lock_guard<std::mutex> lock(_dynamicFilterLogCallbackMutex);\n";
    source += "    return {_dynamicFilterLogCallback, _dynamicFilterLogUserData};\n";
    source += "}\n\n";
    source += "// Generated entry points return a status; no C++ exception crosses the C ABI.\n";
    source += "constexpr std::int32_t _dynamicFilterStatusOk = 0;\n";
    source += "constexpr std::int32_t _dynamicFilterStatusFailed = 1;\n";
    source += "static void _dynamicFilterReportException(const char* stage, const char* detail) noexcept {\n";
    source += "    try {\n";
    source += "        const auto current = _dynamicFilterCurrentLogCallback();\n";
    source += "        if (!current.first) return;\n";
    source += "        std::string message(stage);\n";
    source += "        message += \" exception\";\n";
    source += "        if (detail && detail[0] != '\\0') { message += \": \"; message += detail; }\n";
    source += "        current.first(message.c_str(), 1, current.second);\n";
    source += "    } catch (...) {\n";
    source += "        try {\n";
    source += "            const auto fallback = _dynamicFilterCurrentLogCallback();\n";
    source += "            if (fallback.first) fallback.first(stage, 1, fallback.second);\n";
    source += "        } catch (...) {\n";
    source += "        }\n";
    source += "    }\n";
    source += "}\n\n";
    source += "struct DynamicFilterOutputDestinationView { std::uint8_t kind=0; std::uint8_t reserved[3]={}; std::uint32_t ordinal=0; const char* name=nullptr; std::uint32_t nameByteCount=0; };\n";
    source += "static DynamicFilterOutputDestinationView _dynamicFilterAnonymousDestination() { return DynamicFilterOutputDestinationView{1U, {0U, 0U, 0U}, 0U, nullptr, 0U}; }\n";
    source += "static DynamicFilterOutputDestinationView _dynamicFilterNamedDestination(std::uint8_t kind, const char* name) { DynamicFilterOutputDestinationView view; view.kind=kind; view.ordinal=0; view.name=name; view.nameByteCount=name ? static_cast<std::uint32_t>(std::strlen(name)) : 0U; return view; }\n";
    source += "using DynamicFilterFrameOutputCallback = void (*)(const DynamicFilterOutputDestinationView*, const struct DynamicFilterFrameView*, std::uint64_t, void*);\n";
    source += "static DynamicFilterFrameOutputCallback _dynamicFilterFrameOutputCallback = nullptr;\n";
    source += "static void* _dynamicFilterFrameOutputUserData = nullptr;\n";
    source += "struct DynamicFilterRangeView { std::int32_t width = 0; std::int32_t height = 0; const float* zValues = nullptr; const unsigned char* validMask = nullptr; const unsigned char* intensityMask = nullptr; const unsigned char* confidenceMask = nullptr; const float* intensity = nullptr; const float* confidence = nullptr; const float* xValues = nullptr; const float* yValues = nullptr; const unsigned char* rgb = nullptr; std::int32_t lengthUnit = 0; std::int32_t xyCoordinateMode = 0; double xScale = 1.0; double yScale = 1.0; double zScale = 1.0; double xOffset = 0.0; double yOffset = 0.0; double zOffset = 0.0; const char* resourceId=nullptr; const char* displayName=nullptr; const char* groupId=nullptr; };\n";
    source += "struct DynamicFilterPointCloudView { const float* xyz = nullptr; const unsigned char* rgb = nullptr; std::int32_t pointCount = 0; std::int32_t pointStep = 12; std::int32_t rgbByteCount = 0; std::int32_t coordinateUnit = 0; const char* resourceId=nullptr; const char* displayName=nullptr; const char* groupId=nullptr; };\n";
    source += "struct DynamicFilterImageResourceView {\n    const unsigned char* data=nullptr;\n    std::int32_t width=0,height=0,channels=0,stride=0,pixelFormat=0,bitsPerPixel=0,sourceFormat=0,bitAlignment=0;\n    const char* id=nullptr; const char* displayName=nullptr; const char* groupId=nullptr; const char* registeredResourceId=nullptr;\n    std::int32_t registration=0;\n};\nstruct DynamicFilterFrameView {\n    struct Image { const unsigned char* data=nullptr; std::int32_t width=0,height=0,channels=0,stride=0,pixelFormat=0,bitsPerPixel=0,sourceFormat=0; } image;\n    DynamicFilterRangeView range; DynamicFilterPointCloudView pointCloud; std::uint32_t presentMask=0;\n    const DynamicFilterImageResourceView* images=nullptr; std::int32_t imageCount=0;\n};\n";
    source += "using DynamicFilterClock = std::chrono::steady_clock;\n";
    source += "static thread_local DynamicFilterClock::time_point _dynamicFilterFrameStart;\n";
    source += "static thread_local DynamicFilterClock::time_point _dynamicFilterLastCheckpoint;\n\n";
    source += "void checkpoint(const char* label = nullptr) {\n";
    source += "    const auto now = DynamicFilterClock::now();\n";
    source += "    const double totalMs = std::chrono::duration<double, std::milli>(now - _dynamicFilterFrameStart).count();\n";
    source += "    const double deltaMs = std::chrono::duration<double, std::milli>(now - _dynamicFilterLastCheckpoint).count();\n";
    source += "    _dynamicFilterLastCheckpoint = now;\n";
    source += "    const auto current = _dynamicFilterCurrentLogCallback();\n";
    source += "    if (!current.first) return;\n";
    source += "    std::ostringstream message;\n";
    source += "    message << \"[checkpoint]\";\n";
    source += "    if (label && label[0] != '\\0') message << \" \" << label;\n";
    source += "    message << \": total=\" << totalMs << \" ms, delta=\" << deltaMs << \" ms\";\n";
    source += "    const std::string text = message.str();\n";
    source += "    current.first(text.c_str(), 0, current.second);\n";
    source += "}\n";
    source += "void checkpoint(const std::string& label) {\n";
    source += "    checkpoint(label.c_str());\n";
    source += "}\n\n";
    source += "struct DynamicFilterLogEndl {\n";
    source += "    template <typename CharT, typename Traits>\n";
    source += "    std::basic_ostream<CharT, Traits>& operator()(std::basic_ostream<CharT, Traits>& stream) const {\n";
    source += "        stream.put(stream.widen('\\n'));\n";
    source += "        stream.flush();\n";
    source += "        return stream;\n";
    source += "    }\n";
    source += "    template <typename CharT, typename Traits>\n";
    source += "    friend std::basic_ostream<CharT, Traits>& operator<<(std::basic_ostream<CharT, Traits>& stream, DynamicFilterLogEndl) {\n";
    source += "        return DynamicFilterLogEndl{}(stream);\n";
    source += "    }\n";
    source += "};\n";
    source += "class DynamicFilterLogStream {\n";
    source += "public:\n";
    source += "    explicit DynamicFilterLogStream(bool isError) : _isError(isError) {}\n";
    source += "    template <typename T>\n";
    source += "    DynamicFilterLogStream& operator<<(const T& value) {\n";
    source += "        std::lock_guard<std::recursive_mutex> lock(_mutex);\n";
    source += "        _buffers[std::this_thread::get_id()] << value;\n";
    source += "        return *this;\n";
    source += "    }\n";
    source += "    DynamicFilterLogStream& operator<<(DynamicFilterLogEndl) { flush(); return *this; }\n";
    source += "    void flush() {\n";
    source += "        std::string message;\n";
    source += "        {\n";
    source += "            std::lock_guard<std::recursive_mutex> lock(_mutex);\n";
    source += "            std::ostringstream& buffer = _buffers[std::this_thread::get_id()];\n";
    source += "            message = buffer.str();\n";
    source += "            buffer.str(\"\");\n";
    source += "            buffer.clear();\n";
    source += "        }\n";
    source += "        if (message.empty()) return;\n";
    source += "        const auto current = _dynamicFilterCurrentLogCallback();\n";
    source += "        if (current.first) current.first(message.c_str(), _isError ? 1 : 0, current.second);\n";
    source += "    }\n";
    source += "    void flushAll() {\n";
    source += "        std::vector<std::string> messages;\n";
    source += "        {\n";
    source += "            std::lock_guard<std::recursive_mutex> lock(_mutex);\n";
    source += "            const std::thread::id self = std::this_thread::get_id();\n";
    source += "            for (auto it = _buffers.begin(); it != _buffers.end();) {\n";
    source += "                if (!it->second.str().empty()) messages.push_back(it->second.str());\n";
    source += "                if (it->first == self) {\n";
    source += "                    it->second.str(\"\");\n";
    source += "                    it->second.clear();\n";
    source += "                    ++it;\n";
    source += "                } else {\n";
    source += "                    it = _buffers.erase(it);\n";
    source += "                }\n";
    source += "            }\n";
    source += "        }\n";
    source += "        if (messages.empty()) return;\n";
    source += "        const auto current = _dynamicFilterCurrentLogCallback();\n";
    source += "        if (!current.first) return;\n";
    source += "        for (const std::string& message : messages) {\n";
    source += "            current.first(message.c_str(), _isError ? 1 : 0, current.second);\n";
    source += "        }\n";
    source += "    }\n";
    source += "private:\n";
    source += "    bool _isError;\n";
    source += "    std::recursive_mutex _mutex;\n";
    source += "    std::map<std::thread::id, std::ostringstream> _buffers;\n";
    source += "};\n";
    source += "static DynamicFilterLogStream _dynamicFilterCout(false);\n";
    source += "static DynamicFilterLogStream _dynamicFilterCerr(true);\n";
    source += "static void _dynamicFilterFlushLogs() noexcept {\n";
    source += "    try { _dynamicFilterCout.flushAll(); } catch (...) {}\n";
    source += "    try { _dynamicFilterCerr.flushAll(); } catch (...) {}\n";
    source += "}\n\n";
    source += "namespace std {\n";
    source += "    inline DynamicFilterLogStream& _dynamicFilterCout = ::_dynamicFilterCout;\n";
    source += "    inline DynamicFilterLogStream& _dynamicFilterCerr = ::_dynamicFilterCerr;\n";
    source += "    using DynamicFilterLogEndl = ::DynamicFilterLogEndl;\n";
    source += "}\n\n";
    source += "static std::atomic<std::uint64_t> _dynamicFilterEpochCounter{0};\n";
    source += "static thread_local std::uint64_t _dynamicFilterThreadActiveEpoch = 0;\n";
    source += "static bool _dynamicFilterBorrowValid(std::uint64_t epoch) {\n";
    source += "    return epoch != 0 && _dynamicFilterThreadActiveEpoch == epoch;\n";
    source += "}\n";
    source += "static void _dynamicFilterRequireBorrow(std::uint64_t epoch) {\n";
    source += "    if (epoch != 0 && !_dynamicFilterBorrowValid(epoch)) throw std::logic_error(\"Borrowed input handle expired or used outside the active frame invocation; call clone() to keep an owned copy.\");\n";
    source += "}\n";
    source += "static std::uint64_t _dynamicFilterCurrentEpoch() {\n";
    source += "    const std::uint64_t epoch = _dynamicFilterThreadActiveEpoch;\n";
    source += "    if (epoch != 0) return epoch;\n";
    source += "    throw std::logic_error(\"get() requires an active frame invocation on the processing thread.\");\n";
    source += "}\n\n";

    builder::script::codegen::emitImageTypes(source);
    builder::script::codegen::emitGeometryTypes(source);
    builder::script::codegen::emitFrameAndOutputs(source);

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
                if (parameter.sourceLine == sourceLine.lineNumber - 1) {
                    isInteractiveParameter = true;
                    break;
                }
            }
            const std::string emittedPrefix = isInteractiveParameter
                ? "// [interactive parameter] "
                : "";
            if (sourceLine.lineNumber > 0
                && sourceLine.lineNumber <= static_cast<int>(result.sourceMap.size())) {
                engine::SourceMapEntry& entry = result.sourceMap[static_cast<std::size_t>(sourceLine.lineNumber - 1)];
                if (!entry.isValid()) {
                    entry.wrapperLine = countNewlines(source);
                    entry.wrapperColumnOffset = static_cast<int>(indent.size())
                        + static_cast<int>(emittedPrefix.size())
                        + sourceLine.generatedPrefixLength;
                }
            }
            if (isInteractiveParameter) {
                source += indent;
                source += emittedPrefix;
                source += sourceLine.text;
                source += "\n";
            } else {
                source += indent;
                source += sourceLine.text;
                source += "\n";
            }
        }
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
            const std::string defaultText = formatScriptDouble(parameter.defaultValue);
            std::string declaration;
            if (initialValues) {
                if (parameter.isBool) {
                    declaration = "bool " + parameter.varName + " = (" + defaultText + ") > 0.5;";
                } else if (parameter.decimals == 0) {
                    declaration = "int " + parameter.varName + " = static_cast<int>(" + defaultText + ");";
                } else {
                    declaration = "double " + parameter.varName + " = " + defaultText + ";";
                }
            } else if (parameter.isBool) {
                declaration = "bool " + parameter.varName + " = ((paramCount > " + std::to_string(i)
                    + ") ? params[" + std::to_string(i) + "] : " + defaultText + ") > 0.5;";
            } else if (parameter.decimals == 0) {
                declaration = "int " + parameter.varName + " = static_cast<int>((paramCount > " + std::to_string(i)
                    + ") ? params[" + std::to_string(i) + "] : " + defaultText + ");";
            } else {
                declaration = "double " + parameter.varName + " = (paramCount > " + std::to_string(i)
                    + ") ? params[" + std::to_string(i) + "] : " + defaultText + ";";
            }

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
            if (parameter.isBool) {
                source += indent;
                source += parameter.varName;
                source += " = ((_dynamicFilterScriptParamCount > ";
                source += std::to_string(i);
                source += ") ? _dynamicFilterScriptParams[";
                source += std::to_string(i);
                source += "] : ";
                source += formatScriptDouble(parameter.defaultValue);
                source += ") > 0.5;\n";
            } else if (parameter.decimals == 0) {
                source += indent;
                source += parameter.varName;
                source += " = static_cast<int>((_dynamicFilterScriptParamCount > ";
                source += std::to_string(i);
                source += ") ? _dynamicFilterScriptParams[";
                source += std::to_string(i);
                source += "] : ";
                source += formatScriptDouble(parameter.defaultValue);
                source += ");\n";
            } else {
                source += indent;
                source += parameter.varName;
                source += " = (_dynamicFilterScriptParamCount > ";
                source += std::to_string(i);
                source += ") ? _dynamicFilterScriptParams[";
                source += std::to_string(i);
                source += "] : ";
                source += formatScriptDouble(parameter.defaultValue);
                source += ";\n";
            }
        }
    };

    if (hasLifecycle) {
        source += R"GEN(
struct DynamicFilterScriptTask {
    struct promise_type;
    using Handle = std::coroutine_handle<promise_type>;

    struct promise_type {
        std::exception_ptr exception;
        DynamicFilterScriptTask get_return_object() noexcept;
        std::suspend_always initial_suspend() const noexcept { return {}; }
        std::suspend_always final_suspend() const noexcept { return {}; }
        void return_void() const noexcept {}
        void unhandled_exception() noexcept { exception = std::current_exception(); }
    };

    explicit DynamicFilterScriptTask(Handle taskHandle) noexcept : handle(taskHandle) {}
    DynamicFilterScriptTask() noexcept = default;
    DynamicFilterScriptTask(const DynamicFilterScriptTask&) = delete;
    DynamicFilterScriptTask& operator=(const DynamicFilterScriptTask&) = delete;
    DynamicFilterScriptTask(DynamicFilterScriptTask&& other) noexcept : handle(other.handle) {
        other.handle = nullptr;
    }
    DynamicFilterScriptTask& operator=(DynamicFilterScriptTask&& other) noexcept {
        if (this != &other) {
            reset();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }
    ~DynamicFilterScriptTask() { reset(); }

    bool valid() const noexcept { return handle != nullptr; }
    bool done() const noexcept { return !handle || handle.done(); }
    void reset() noexcept {
        if (handle) {
            handle.destroy();
            handle = nullptr;
        }
    }
    void resume() {
        if (!handle || handle.done()) return;
        handle.resume();
        if (handle.promise().exception) {
            const std::exception_ptr exception = handle.promise().exception;
            handle.promise().exception = nullptr;
            std::rethrow_exception(exception);
        }
    }

    Handle handle = nullptr;
};

inline DynamicFilterScriptTask DynamicFilterScriptTask::promise_type::get_return_object() noexcept {
    return DynamicFilterScriptTask{Handle::from_promise(*this)};
}

static DynamicFilterScriptTask _dynamicFilterScriptTask;
static bool _dynamicFilterScriptInitialized = false;
static bool _dynamicFilterScriptReleaseRequested = false;
static bool _dynamicFilterScriptInvocationFailed = false;
static const double* _dynamicFilterScriptParams = nullptr;
static int _dynamicFilterScriptParamCount = 0;

DynamicFilterScriptTask runDynamicFilterScript() {
)GEN";
        // Declarations first, so preamble code (everything before @init)
        // can already use the parameters it names.
        emitParameterDeclarations("    ", true);
        emitUserLines(sections.preamble, "    ");
        emitUserLines(sections.init, "    ");
        source += "    while (true) {\n";
        source += "        co_await std::suspend_always{};\n";
        source += "        if (_dynamicFilterScriptReleaseRequested) break;\n";
        emitParameterUpdates("        ");
        // A per-frame exception fails only that invocation. The lifecycle keeps
        // running so later frames are processed and `@release` still executes.
        source += "        try {\n";
        source += "        [&]() {\n";
        emitUserLines(sections.process, "            ");
        source += "        }();\n";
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
    source += "DYNAMIC_FILTER_EXPORT void set_script_log_callback(DynamicFilterLogCallback callback, void* userData) {\n";
    source += "    _dynamicFilterSetLogCallback(callback, userData);\n";
    source += "}\n\n";
    source += "DYNAMIC_FILTER_EXPORT void set_script_frame_output_callback(DynamicFilterFrameOutputCallback callback, void* userData) {\n";
    source += "    _dynamicFilterFrameOutputCallback = callback;\n";
    source += "    _dynamicFilterFrameOutputUserData = userData;\n";
    source += "}\n\n";
    source += "DYNAMIC_FILTER_EXPORT void release_script_image_output(std::uint64_t leaseId) {\n";
    source += "    (void)leaseId; // Output snapshots are copied before the callback returns.\n";
    source += "}\n\n";
    source += "DYNAMIC_FILTER_EXPORT const char* builder_engine_version() { return \"";
    source += escapedCppStringLiteral(builder::kVersion);
    source += "\"; }\n\n";
    source += "DYNAMIC_FILTER_EXPORT const char* builder_engine_build_identity() { return \"";
    source += escapedCppStringLiteral(builder::kBuildIdentity);
    source += "\"; }\n\n";

    if (hasLifecycle) {
        source += "DYNAMIC_FILTER_EXPORT std::int32_t initialize_script() noexcept {\n";
        source += "    if (_dynamicFilterScriptInitialized) return _dynamicFilterStatusOk;\n";
        source += "    _dynamicFilterScriptReleaseRequested = false;\n";
        source += "    _dynamicFilterScriptInvocationFailed = false;\n";
        source += "    _dynamicFilterScriptTask.reset();\n";
        source += "    try {\n";
        source += "        _dynamicFilterScriptTask = runDynamicFilterScript();\n";
        source += "        _dynamicFilterScriptTask.resume();\n";
        source += "        _dynamicFilterScriptInitialized = true;\n";
        source += "        _dynamicFilterFlushLogs();\n";
        source += "        return _dynamicFilterStatusOk;\n";
        source += "    } catch (const std::exception& exception) {\n";
        source += "        _dynamicFilterReportException(\"Script @init\", exception.what());\n";
        source += "    } catch (...) {\n";
        source += "        _dynamicFilterReportException(\"Script @init\", \"unknown exception type\");\n";
        source += "    }\n";
        source += "    _dynamicFilterScriptTask.reset();\n";
        source += "    _dynamicFilterScriptInitialized = false;\n";
        source += "    _dynamicFilterFlushLogs();\n";
        source += "    return _dynamicFilterStatusFailed;\n";
        source += "}\n\n";
        source += "DYNAMIC_FILTER_EXPORT std::int32_t release_script() noexcept {\n";
        source += "    _dynamicFilterScriptReleaseRequested = true;\n";
        source += "    std::int32_t status = _dynamicFilterStatusOk;\n";
        source += "    try {\n";
        source += "        if (_dynamicFilterScriptTask.valid() && !_dynamicFilterScriptTask.done()) _dynamicFilterScriptTask.resume();\n";
        source += "    } catch (const std::exception& exception) {\n";
        source += "        _dynamicFilterReportException(\"Script @release\", exception.what());\n";
        source += "        status = _dynamicFilterStatusFailed;\n";
        source += "    } catch (...) {\n";
        source += "        _dynamicFilterReportException(\"Script @release\", \"unknown exception type\");\n";
        source += "        status = _dynamicFilterStatusFailed;\n";
        source += "    }\n";
        source += "    _dynamicFilterScriptTask.reset();\n";
        source += "    _dynamicFilterScriptInitialized = false;\n";
        source += "    _dynamicFilterScriptReleaseRequested = false;\n";
        source += "    _dynamicFilterFlushLogs();\n";
        source += "    return status;\n";
        source += "}\n\n";
    } else {
        source += "DYNAMIC_FILTER_EXPORT std::int32_t initialize_script() noexcept { return _dynamicFilterStatusOk; }\n\n";
        source += "DYNAMIC_FILTER_EXPORT std::int32_t release_script() noexcept { return _dynamicFilterStatusOk; }\n\n";
    }

    source += "DYNAMIC_FILTER_EXPORT std::int32_t process_frame(\n";
    source += "    const unsigned char* imgData, std::int32_t width, std::int32_t height, std::int32_t channels, std::int32_t step,\n";
    source += "    std::int32_t pixelFormat, std::int32_t bitsPerPixel, std::int32_t sourceFormat,\n";
    source += "    const DynamicFilterRangeView* rangeView, const DynamicFilterPointCloudView* pointCloudView,\n";
    source += "    const DynamicFilterImageResourceView* images, std::int32_t imageCount,\n";
    source += "    const double* params, std::int32_t paramCount) noexcept {\n\n";
    source += "    DynamicFilterInvocationScope _dynamicFilterInvocation(imgData, width, height, channels, step, pixelFormat, bitsPerPixel, sourceFormat, rangeView, pointCloudView, images, imageCount);\n\n";
    source += "    _dynamicFilterFrameStart = DynamicFilterClock::now();\n";
    source += "    _dynamicFilterLastCheckpoint = _dynamicFilterFrameStart;\n\n";

    if (hasLifecycle) {
        source += "    if (!_dynamicFilterScriptInitialized || !_dynamicFilterScriptTask.valid() || _dynamicFilterScriptTask.done()) return _dynamicFilterStatusFailed;\n";
        source += "    _dynamicFilterScriptParams = params;\n";
        source += "    _dynamicFilterScriptParamCount = paramCount;\n";
        source += "    _dynamicFilterScriptInvocationFailed = false;\n";
        source += "    std::int32_t status = _dynamicFilterStatusOk;\n";
        source += "    try {\n";
        source += "        _dynamicFilterScriptTask.resume();\n";
        source += "    } catch (const std::exception& exception) {\n";
        source += "        _dynamicFilterReportException(\"Script\", exception.what());\n";
        source += "        status = _dynamicFilterStatusFailed;\n";
        source += "    } catch (...) {\n";
        source += "        _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
        source += "        status = _dynamicFilterStatusFailed;\n";
        source += "    }\n";
        source += "    if (_dynamicFilterScriptInvocationFailed) status = _dynamicFilterStatusFailed;\n";
        source += "    _dynamicFilterScriptParams = nullptr;\n";
        source += "    _dynamicFilterScriptParamCount = 0;\n";
        source += "    _dynamicFilterFlushLogs();\n";
        source += "    return status;\n";
    } else {
        emitParameterDeclarations("    ", false);
        // The user body runs inside a lambda so an early `return;` keeps its
        // meaning while the entry point still reports a status.
        source += "    try {\n";
        source += "    [&]() {\n";
        source += "    // USER SCRIPT START\n";
        emitUserLines(sections.process, "    ");
        source += "    // USER SCRIPT END\n";
        source += "    }();\n";
        source += "    } catch (const std::exception& exception) {\n";
        source += "        _dynamicFilterReportException(\"Script\", exception.what());\n";
        source += "        _dynamicFilterFlushLogs();\n";
        source += "        return _dynamicFilterStatusFailed;\n";
        source += "    } catch (...) {\n";
        source += "        _dynamicFilterReportException(\"Script\", \"unknown exception type\");\n";
        source += "        _dynamicFilterFlushLogs();\n";
        source += "        return _dynamicFilterStatusFailed;\n";
        source += "    }\n";
        source += "    _dynamicFilterFlushLogs();\n";
        source += "    return _dynamicFilterStatusOk;\n";
    }

    source += "}\n";
    source += "}\n";
    return result;
}

} // namespace builder::script
