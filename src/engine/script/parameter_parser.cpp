#include "script/script_internal.hpp"

#include "builder/script/language.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace builder::script {
namespace {

using detail::isRegexWhitespaceAt;
using detail::parseScriptDouble;
using detail::trimScriptWhitespace;

// Splits on CRLF, CR and LF, keeping empty parts (the PG line-break regex).
std::vector<std::string_view> splitScriptLines(std::string_view code) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < code.size()) {
        if (code[i] == '\r' || code[i] == '\n') {
            lines.push_back(code.substr(start, i - start));
            if (code[i] == '\r' && i + 1 < code.size() && code[i + 1] == '\n') {
                ++i;
            }
            ++i;
            start = i;
        } else {
            ++i;
        }
    }
    lines.push_back(code.substr(start));
    return lines;
}

std::size_t skipScriptSpace(std::string_view line, std::size_t pos) {
    // The PG pattern's `\s` is the QRegularExpression set.
    std::size_t len = 0;
    while (isRegexWhitespaceAt(line, pos, &len)) {
        pos += len;
    }
    return pos;
}

bool equalsCaseInsensitive(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.size(); ++i) {
        char a = left[i];
        char b = right[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool isNameStart(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isNameChar(char c) {
    return isNameStart(c) || (c >= '0' && c <= '9');
}

bool isRangeChar(char c) {
    return (c >= '0' && c <= '9') || c == '.' || c == '-';
}

struct InteractiveMatch {
    std::string_view type;
    std::string_view varName;
    std::size_t varNamePos = 0;
    std::string_view defaultText;
    std::string_view minText;
    std::string_view maxText;
};

// Matches `^\s*(int|double|float|bool)\s+(name)\s*=\s*([^;]+?)\s*;\s*//
// @interactive(?:-range\(\s*([0-9.-]+)\s*,\s*([0-9.-]+)\s*\))?`
// case-insensitively, mirroring the PG regular expression (including its
// backtracking: the default value ends at the first ';', and the range group
// is optional).
bool matchInteractiveLine(std::string_view line, InteractiveMatch& match) {
    static constexpr std::string_view types[] = {"int", "double", "float", "bool"};
    std::size_t pos = skipScriptSpace(line, 0);
    std::string_view type;
    for (const std::string_view candidate : types) {
        if (line.substr(pos, candidate.size()).size() == candidate.size()
            && equalsCaseInsensitive(line.substr(pos, candidate.size()), candidate)) {
            // `\s+` must follow the type; only the alternative whose first
            // letter matches can succeed, so a failed `\s+` ends the search.
            const std::size_t after = skipScriptSpace(line, pos + candidate.size());
            if (after == pos + candidate.size()) {
                return false;
            }
            pos = after;
            type = candidate;
            break;
        }
    }
    if (type.empty()) {
        return false;
    }
    // Variable name.
    const std::size_t namePos = pos;
    if (pos >= line.size() || !isNameStart(line[pos])) {
        return false;
    }
    ++pos;
    while (pos < line.size() && isNameChar(line[pos])) {
        ++pos;
    }
    const std::string_view varName = line.substr(namePos, pos - namePos);
    // `\s*=`.
    pos = skipScriptSpace(line, pos);
    if (pos >= line.size() || line[pos] != '=') {
        return false;
    }
    ++pos;
    // `([^;]+?)\s*;`: the lazy default ends at the first ';'. The capture is
    // trimmed by the caller, exactly as the PG code trims `captured(3)`.
    const std::size_t semi = line.find(';', pos);
    if (semi == std::string_view::npos || semi == pos) {
        return false;
    }
    const std::string_view defaultText = line.substr(pos, semi - pos);
    // `\s*//\s*@interactive`.
    pos = skipScriptSpace(line, semi + 1);
    if (line.substr(pos, 2) != "//") {
        return false;
    }
    pos = skipScriptSpace(line, pos + 2);
    const std::string_view marker = "@interactive";
    if (line.substr(pos, marker.size()).size() != marker.size()
        || !equalsCaseInsensitive(line.substr(pos, marker.size()), marker)) {
        return false;
    }
    pos += marker.size();
    match.type = type;
    match.varName = varName;
    match.varNamePos = namePos;
    match.defaultText = defaultText;
    match.minText = {};
    match.maxText = {};
    // Optional `-range(min, max)`; when it does not match completely the
    // plain `@interactive` match stands.
    std::size_t cursor = pos;
    const std::string_view rangeKeyword = "-range(";
    if (line.substr(cursor, rangeKeyword.size()).size() == rangeKeyword.size()
        && equalsCaseInsensitive(line.substr(cursor, rangeKeyword.size()), rangeKeyword)) {
        cursor += rangeKeyword.size();
        cursor = skipScriptSpace(line, cursor);
        const std::size_t minBegin = cursor;
        while (cursor < line.size() && isRangeChar(line[cursor])) {
            ++cursor;
        }
        const std::size_t commaPos = skipScriptSpace(line, cursor);
        if (cursor > minBegin && commaPos < line.size() && line[commaPos] == ',') {
            cursor = skipScriptSpace(line, commaPos + 1);
            const std::size_t maxBegin = cursor;
            while (cursor < line.size() && isRangeChar(line[cursor])) {
                ++cursor;
            }
            const std::size_t closePos = skipScriptSpace(line, cursor);
            if (cursor > maxBegin && closePos < line.size() && line[closePos] == ')') {
                // The captures end where the regex classes ended: trailing
                // whitespace before ',' / ')' is not part of them.
                std::size_t minEnd = minBegin;
                while (minEnd < line.size() && isRangeChar(line[minEnd])) {
                    ++minEnd;
                }
                std::size_t maxEnd = maxBegin;
                while (maxEnd < line.size() && isRangeChar(line[maxEnd])) {
                    ++maxEnd;
                }
                match.minText = line.substr(minBegin, minEnd - minBegin);
                match.maxText = line.substr(maxBegin, maxEnd - maxBegin);
            }
        }
    }
    return true;
}

// Length in UTF-16 code units, matching QString::length for the decimal
// strings the PG code measures (only `.` positions are compared).
int utf16Length(std::string_view text) {
    int length = 0;
    for (std::size_t pos = 0; pos < text.size();) {
        std::size_t len = 0;
        const std::uint32_t cp = detail::decodeUtf8At(text, pos, &len);
        length += cp > 0xFFFF ? 2 : 1;
        pos += len;
    }
    return length;
}

int utf16IndexOfDot(std::string_view text) {
    int index = 0;
    for (std::size_t pos = 0; pos < text.size();) {
        std::size_t len = 0;
        const std::uint32_t cp = detail::decodeUtf8At(text, pos, &len);
        if (cp == '.') {
            return index;
        }
        index += cp > 0xFFFF ? 2 : 1;
        pos += len;
    }
    return -1;
}

} // namespace

std::vector<Parameter> parseParameters(std::string_view source) {
    if (source.find('@') == std::string_view::npos) {
        return {};
    }

    const std::vector<std::string_view> lines = splitScriptLines(source);

    std::vector<Parameter> params;
    for (int lineIndex = 0; lineIndex < static_cast<int>(lines.size()); ++lineIndex) {
        const std::string_view line = lines[static_cast<std::size_t>(lineIndex)];
        InteractiveMatch match;
        if (line.find('@') == std::string_view::npos || !matchInteractiveLine(line, match)) {
            continue;
        }

        std::string typeStr(match.type);
        const std::string varName(match.varName);
        std::string defStr(trimScriptWhitespace(match.defaultText));
        const std::string minStr(match.minText);
        const std::string maxStr(match.maxText);

        Parameter p;
        p.varName = varName;
        p.displayName = varName;
        p.sourceLine = lineIndex;
        p.variableColumn = static_cast<int>(match.varNamePos);

        // Determine bool type
        if (typeStr == "bool") {
            p.isBool = true;
            p.minValue = 0.0;
            p.maxValue = 1.0;
            p.decimals = 0;
            p.defaultValue = (equalsCaseInsensitive(defStr, "true") || defStr == "1") ? 1.0 : 0.0;
        } else {
            p.isBool = false;

            // Clean up float literals (e.g. 3.14f -> 3.14)
            if (!defStr.empty() && (defStr.back() == 'f' || defStr.back() == 'F')) {
                defStr.pop_back();
            }

            p.defaultValue = parseScriptDouble(defStr);

            // Set min/max
            if (!minStr.empty() && !maxStr.empty()) {
                p.minValue = parseScriptDouble(minStr);
                p.maxValue = parseScriptDouble(maxStr);
            } else {
                // Heuristics for default range when range is not specified
                if (p.defaultValue < 0.0) {
                    p.minValue = p.defaultValue * 2.0;
                    p.maxValue = 0.0;
                } else if (p.defaultValue > 0.0) {
                    p.minValue = 0.0;
                    p.maxValue = p.defaultValue * 2.0;
                } else {
                    p.minValue = 0.0;
                    p.maxValue = 100.0;
                }

                if (p.minValue == p.maxValue) {
                    p.minValue = 0.0;
                    p.maxValue = 100.0;
                }
            }

            // Swap if min and max are in the wrong order
            if (p.minValue > p.maxValue) {
                std::swap(p.minValue, p.maxValue);
            }

            // Expand range dynamically if defaultValue is outside [minValue, maxValue]
            if (p.defaultValue < p.minValue) {
                p.minValue = p.defaultValue;
            } else if (p.defaultValue > p.maxValue) {
                p.maxValue = p.defaultValue;
            }

            // Determine decimals
            if (typeStr == "int") {
                p.decimals = 0;
            } else {
                // For float/double, detect decimals from values or default to 2
                int maxDecs = 2;
                const auto checkDecimals = [&](std::string_view valStr) {
                    const int dotIdx = utf16IndexOfDot(valStr);
                    if (dotIdx >= 0) {
                        const int digits = utf16Length(valStr) - dotIdx - 1;
                        if (digits > maxDecs) {
                            maxDecs = digits;
                        }
                    }
                };
                if (!minStr.empty()) checkDecimals(minStr);
                if (!maxStr.empty()) checkDecimals(maxStr);
                checkDecimals(defStr);
                p.decimals = maxDecs;
            }
        }

        params.push_back(p);
    }

    return params;
}

} // namespace builder::script
