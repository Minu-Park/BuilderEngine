#include "script/script_internal.hpp"

#include "builder/script/build.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace builder::script {
namespace {

struct Location {
    bool parenthesized = false;
    int line = 0;
    // 0 when the compiler reported no column.
    int column = 0;
    std::size_t start = 0;  // byte offset of the file name in the line
    std::size_t length = 0; // bytes of the whole `name:line[:col]` match
};

char asciiLower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool equalsCaseInsensitiveAt(std::string_view line, std::size_t pos, std::string_view needle) {
    if (pos + needle.size() > line.size()) {
        return false;
    }
    for (std::size_t i = 0; i < needle.size(); ++i) {
        if (asciiLower(line[pos + i]) != asciiLower(needle[i])) {
            return false;
        }
    }
    return true;
}

bool isAsciiDigit(char c) {
    return c >= '0' && c <= '9';
}

// Reads `\d+` at `pos`; offsets beyond int range read as 0, like a failed
// QString::toInt on the captured digits.
bool readNumber(std::string_view line, std::size_t pos, int* value, std::size_t* end) {
    std::size_t cursor = pos;
    long long result = 0;
    bool overflow = false;
    while (cursor < line.size() && isAsciiDigit(line[cursor])) {
        const int digit = line[cursor] - '0';
        if (!overflow) {
            result = result * 10 + digit;
            if (result > 2147483647LL) {
                overflow = true;
            }
        }
        ++cursor;
    }
    if (cursor == pos) {
        return false;
    }
    *value = overflow ? 0 : static_cast<int>(result);
    *end = cursor;
    return true;
}

// Finds the leftmost `name:line[:column]` (GCC/Clang), `name(line)` (MSVC)
// or `name(line,column)` (clang-cl) location, case-insensitively, mirroring
// the PG location pattern. Occurrences of the name that are not followed by
// a location are skipped, as the regex engine does.
bool findLocation(std::string_view line, std::string_view sourceFileName, Location& location) {
    if (sourceFileName.empty()) {
        return false;
    }
    for (std::size_t pos = 0; pos + sourceFileName.size() <= line.size(); ++pos) {
        if (!equalsCaseInsensitiveAt(line, pos, sourceFileName)) {
            continue;
        }
        const std::size_t afterName = pos + sourceFileName.size();
        if (afterName >= line.size()) {
            continue;
        }
        if (line[afterName] == ':') {
            int lineNumber = 0;
            std::size_t end = 0;
            if (!readNumber(line, afterName + 1, &lineNumber, &end)) {
                continue;
            }
            location.parenthesized = false;
            location.line = lineNumber;
            location.column = 0;
            location.start = pos;
            location.length = end - pos;
            if (end < line.size() && line[end] == ':') {
                int column = 0;
                std::size_t colEnd = 0;
                if (readNumber(line, end + 1, &column, &colEnd)) {
                    location.column = column;
                    location.length = colEnd - pos;
                }
            }
            return true;
        }
        if (line[afterName] == '(') {
            int lineNumber = 0;
            std::size_t end = 0;
            if (!readNumber(line, afterName + 1, &lineNumber, &end)) {
                continue;
            }
            std::size_t cursor = end;
            int column = 0;
            if (cursor < line.size() && line[cursor] == ',') {
                std::size_t colEnd = 0;
                if (readNumber(line, cursor + 1, &column, &colEnd)) {
                    cursor = colEnd;
                }
            }
            if (cursor >= line.size() || line[cursor] != ')') {
                continue;
            }
            location.parenthesized = true;
            location.line = lineNumber;
            location.column = column;
            location.start = pos;
            location.length = cursor + 1 - pos;
            return true;
        }
    }
    return false;
}

std::string formatLocation(std::string_view fileName, const Location& location) {
    std::string formatted(fileName);
    if (location.parenthesized) {
        formatted += '(';
        formatted += std::to_string(location.line);
        if (location.column > 0) {
            formatted += ',';
            formatted += std::to_string(location.column);
        }
        formatted += ')';
        return formatted;
    }
    formatted += ':';
    formatted += std::to_string(location.line);
    if (location.column > 0) {
        formatted += ':';
        formatted += std::to_string(location.column);
    }
    return formatted;
}

int toScriptLine(int generatedLine, int userScriptStartLine) {
    return userScriptStartLine >= 0 && generatedLine > userScriptStartLine
        ? generatedLine - userScriptStartLine
        : 0;
}

// Converts a generated column to a script column, or returns 0 when unknown.
int toScriptColumn(int generatedColumn, int scriptLine,
                   const std::vector<std::optional<int>>& columnOffsets) {
    if (generatedColumn <= 0 || scriptLine <= 0
        || scriptLine > static_cast<int>(columnOffsets.size())) {
        return 0;
    }
    const std::optional<int> offset = columnOffsets[static_cast<std::size_t>(scriptLine - 1)];
    if (!offset.has_value()) {
        return 0;
    }
    // Columns inside the generated indent point before the script text.
    const int converted = generatedColumn - *offset;
    return converted < 1 ? 1 : converted;
}

LogSeverity severityFromLabel(std::string_view label) {
    std::string lowered(label);
    for (char& c : lowered) {
        c = asciiLower(c);
    }
    if (lowered.find("error") != std::string::npos) {
        return LogSeverity::Error;
    }
    if (lowered == "warning") {
        return LogSeverity::Warning;
    }
    return LogSeverity::Note;
}

bool isWordChar(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

std::size_t skipScriptSpace(std::string_view line, std::size_t pos) {
    // The PG log patterns' `\s` is the QRegularExpression set.
    std::size_t len = 0;
    while (detail::isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    return pos;
}

// Matches `^\s*:\s*(fatal error|error|warning|note)\b\s*:?\s*(.*)$`
// case-insensitively on the text after a location. On success `severity` is
// the label and `message` the trimmed remainder.
bool matchSeverity(std::string_view rest, std::string_view* label, std::string_view* message) {
    std::size_t pos = skipScriptSpace(rest, 0);
    if (pos >= rest.size() || rest[pos] != ':') {
        return false;
    }
    pos = skipScriptSpace(rest, pos + 1);
    static constexpr std::string_view labels[] = {"fatal error", "error", "warning", "note"};
    for (const std::string_view candidate : labels) {
        if (!equalsCaseInsensitiveAt(rest, pos, candidate)) {
            continue;
        }
        const std::size_t end = pos + candidate.size();
        // `\b` after the label.
        if (end < rest.size() && isWordChar(rest[end])) {
            continue;
        }
        if (end == pos) {
            continue;
        }
        std::size_t cursor = skipScriptSpace(rest, end);
        if (cursor < rest.size() && rest[cursor] == ':') {
            ++cursor;
        }
        cursor = skipScriptSpace(rest, cursor);
        *label = candidate;
        *message = detail::trimScriptWhitespace(rest.substr(cursor));
        return true;
    }
    return false;
}

// Matches `^(\s*)(\d+)(\s*\|)`; on success reports the digit span.
bool matchGutter(std::string_view line, std::size_t* digitsBegin, std::size_t* digitsLength, int* number) {
    std::size_t pos = skipScriptSpace(line, 0);
    *digitsBegin = pos;
    std::size_t end = 0;
    if (!readNumber(line, pos, number, &end)) {
        return false;
    }
    *digitsLength = end - pos;
    pos = skipScriptSpace(line, end);
    return pos < line.size() && line[pos] == '|';
}

// Matches `^\s*\|`.
bool matchMarker(std::string_view line) {
    const std::size_t pos = skipScriptSpace(line, 0);
    return pos < line.size() && line[pos] == '|';
}

} // namespace

MappedLog mapBuildLog(std::string_view log,
                      std::string_view sourceFileName,
                      int userScriptStartLine,
                      const std::vector<std::optional<int>>& columnOffsets) {
    const bool mapLocations = !sourceFileName.empty();

    MappedLog result;
    // Preview rows are renumbered only after a location that mapped into the
    // script, so previews of system headers keep their own line numbers. The
    // preview text itself stays generated code, so its markers keep generated
    // columns.
    bool previewInScript = false;
    std::size_t start = 0;
    while (start <= log.size()) {
        const std::size_t newline = log.find('\n', start);
        std::string_view lineView = newline == std::string_view::npos
            ? log.substr(start)
            : log.substr(start, newline - start);
        if (start > log.size()) {
            break;
        }
        start = newline == std::string_view::npos ? log.size() + 1 : newline + 1;
        if (!lineView.empty() && lineView.back() == '\r') {
            lineView.remove_suffix(1);
        }
        if (detail::trimScriptWhitespace(lineView).empty()) {
            continue;
        }
        std::string line(lineView);

        std::size_t digitsBegin = 0;
        std::size_t digitsLength = 0;
        int gutterNumber = 0;
        if (matchGutter(line, &digitsBegin, &digitsLength, &gutterNumber)) {
            const int scriptLine = previewInScript
                ? toScriptLine(gutterNumber, userScriptStartLine)
                : 0;
            if (scriptLine > 0) {
                // Keep the gutter width so the preview stays aligned with its markers.
                std::string number = std::to_string(scriptLine);
                if (number.size() < digitsLength) {
                    number.insert(0, digitsLength - number.size(), ' ');
                }
                line.replace(digitsBegin, digitsLength, number);
            }
            result.lines.push_back(line);
            continue;
        }
        if (matchMarker(line)) {
            result.lines.push_back(line);
            continue;
        }

        previewInScript = false;
        Location location;
        if (mapLocations && findLocation(line, sourceFileName, location)) {
            const int scriptLine = toScriptLine(location.line, userScriptStartLine);
            if (scriptLine > 0) {
                const int scriptColumn = toScriptColumn(location.column, scriptLine, columnOffsets);
                location.line = scriptLine;
                if (!columnOffsets.empty()) {
                    // Drop a column that cannot be mapped rather than show a generated one.
                    location.column = scriptColumn;
                }
                std::string_view label;
                std::string_view message;
                if (matchSeverity(std::string_view(line).substr(location.start + location.length),
                                  &label, &message)) {
                    result.diagnostics.push_back({scriptLine, scriptColumn,
                                                  severityFromLabel(label),
                                                  std::string(message)});
                }
                const std::string fileName = line.substr(location.start, sourceFileName.size());
                line.replace(location.start, location.length, formatLocation(fileName, location));
                previewInScript = true;
            }
        }
        result.lines.push_back(line);
        if (newline == std::string_view::npos) {
            break;
        }
    }
    return result;
}

std::vector<std::optional<int>> columnOffsets(const std::vector<engine::SourceMapEntry>& sourceMap) {
    std::vector<std::optional<int>> offsets;
    offsets.reserve(sourceMap.size());
    for (const engine::SourceMapEntry& entry : sourceMap) {
        offsets.push_back(entry.isValid() ? std::optional<int>(entry.wrapperColumnOffset) : std::nullopt);
    }
    return offsets;
}

int referencedScriptLine(std::string_view mappedLine, std::string_view sourceFileName) {
    if (sourceFileName.empty()) {
        return 0;
    }
    Location location;
    if (!findLocation(mappedLine, sourceFileName, location)) {
        return 0;
    }
    return location.line > 0 ? location.line : 0;
}

} // namespace builder::script
