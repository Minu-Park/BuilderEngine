#include "script/script_internal.hpp"

#include "builder/script/language.hpp"

#include <cmath>
#include <cstdlib>
#include <limits>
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

bool isDigitChar(char c) {
    return c >= '0' && c <= '9';
}

bool isHexDigitChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// The integer suffixes C++ allows on a literal, case-insensitively.
bool isIntegerSuffix(std::string_view suffix) {
    std::string lowered(suffix);
    for (char& c : lowered) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return lowered == "u" || lowered == "l" || lowered == "ll" || lowered == "ul"
        || lowered == "lu" || lowered == "ull" || lowered == "llu" || lowered == "z"
        || lowered == "uz" || lowered == "zu";
}

// Exact unsigned accumulation, widening to long double only past uint64.
bool parseIntegerDigits(std::string_view digits, int base, double& value) {
    if (digits.empty()) {
        return false;
    }
    unsigned long long exact = 0;
    long double wide = 0.0L;
    bool overflow = false;
    for (const char c : digits) {
        int digit = 0;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        } else {
            return false;
        }
        if (digit >= base) {
            return false;
        }
        if (!overflow) {
            constexpr unsigned long long maxValue =
                std::numeric_limits<unsigned long long>::max();
            const auto unsignedBase = static_cast<unsigned long long>(base);
            if (exact > (maxValue - static_cast<unsigned long long>(digit)) / unsignedBase) {
                overflow = true;
                wide = static_cast<long double>(exact);
            } else {
                exact = exact * unsignedBase + static_cast<unsigned long long>(digit);
                continue;
            }
        }
        wide = wide * base + digit;
    }
    value = overflow ? static_cast<double>(wide) : static_cast<double>(exact);
    return std::isfinite(value);
}

// Unary minus on an unsigned literal wraps around (`-5u` is 4294967291).
// Whether an unsuffixed literal is unsigned depends on the integer widths of
// the platform, so every negated literal that may be unsigned counts.
bool mayNegateUnsigned(double magnitude, int base, std::string_view suffix) {
    if (suffix.find_first_of("uU") != std::string_view::npos) {
        return magnitude != 0.0;
    }
    constexpr double maxSignedInt = 2147483647.0;
    constexpr double beyondSignedLongLong = 9223372036854775808.0;
    return base == 10 ? magnitude >= beyondSignedLongLong : magnitude > maxSignedInt;
}

// Converts a validated decimal floating literal in the type its suffix names,
// so rounding matches the compiled literal (16777217.0f is 16777216).
double floatingLiteralValue(const std::string& core, std::string_view suffix) {
    if (suffix.empty()) {
        return parseScriptDouble(core);
    }
    std::string text = core;
    detail::replaceAll(text, ".", detail::cDecimalPoint());
    if (suffix == "f" || suffix == "F") {
        return static_cast<double>(std::strtof(text.c_str(), nullptr));
    }
    return static_cast<double>(std::strtold(text.c_str(), nullptr));
}

struct LiteralValue {
    // The value of the C++ literal, after rounding to its own type.
    double value = 0.0;
    // `value` ignores the wrap-around of a negated unsigned literal.
    bool negatesUnsigned = false;
    // The numeric core with sign, suffix and digit separators removed; the
    // decimals heuristic measures this text.
    std::string core;
};

// Parses one C++ numeric literal with an optional sign: hex, binary, octal
// (leading 0) and decimal integers (digit separators and integer suffixes
// allowed) and decimal floating literals (f/F/l/L suffix allowed). Anything
// else - an expression, a name, a call, inf/nan - is not a literal.
bool parseNumericLiteral(std::string_view text, LiteralValue& result) {
    double sign = 1.0;
    if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
        if (text.front() == '-') {
            sign = -1.0;
        }
        text.remove_prefix(1);
    }
    if (text.empty()) {
        return false;
    }
    // Digit separators sit between digits; the cleaned text drops them.
    std::string clean;
    clean.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\'') {
            if (i == 0 || i + 1 >= text.size() || !isHexDigitChar(text[i - 1])
                || !isHexDigitChar(text[i + 1])) {
                return false;
            }
            continue;
        }
        clean += text[i];
    }

    const auto prefixedInteger = [&](std::size_t prefixSize, int base, auto isDigit) {
        std::size_t i = prefixSize;
        while (i < clean.size() && isDigit(clean[i])) {
            ++i;
        }
        if (i == prefixSize) {
            return false;
        }
        const std::string_view suffix(clean.data() + i, clean.size() - i);
        if (!suffix.empty() && !isIntegerSuffix(suffix)) {
            return false;
        }
        double magnitude = 0.0;
        if (!parseIntegerDigits(std::string_view(clean).substr(prefixSize, i - prefixSize),
                                base, magnitude)) {
            return false;
        }
        result.value = sign * magnitude;
        result.negatesUnsigned = sign < 0.0 && mayNegateUnsigned(magnitude, base, suffix);
        result.core = clean.substr(0, i);
        return true;
    };

    if (clean.size() >= 2 && clean[0] == '0' && (clean[1] == 'x' || clean[1] == 'X')) {
        // Hex digits are consumed greedily, so a trailing `f` is a digit of
        // the value (0xFF), never a floating suffix to strip.
        return prefixedInteger(2, 16, [](char c) { return isHexDigitChar(c); });
    }
    if (clean.size() >= 2 && clean[0] == '0' && (clean[1] == 'b' || clean[1] == 'B')) {
        return prefixedInteger(2, 2, [](char c) { return c == '0' || c == '1'; });
    }

    std::size_t i = 0;
    while (i < clean.size() && isDigitChar(clean[i])) {
        ++i;
    }
    const std::size_t digitsBeforeDot = i;
    bool hasDot = false;
    std::size_t digitsAfterDot = 0;
    if (i < clean.size() && clean[i] == '.') {
        hasDot = true;
        ++i;
        const std::size_t begin = i;
        while (i < clean.size() && isDigitChar(clean[i])) {
            ++i;
        }
        digitsAfterDot = i - begin;
    }
    bool hasExponent = false;
    if (i < clean.size() && (clean[i] == 'e' || clean[i] == 'E')) {
        hasExponent = true;
        ++i;
        if (i < clean.size() && (clean[i] == '+' || clean[i] == '-')) {
            ++i;
        }
        const std::size_t begin = i;
        while (i < clean.size() && isDigitChar(clean[i])) {
            ++i;
        }
        if (i == begin) {
            return false;
        }
    }
    if (digitsBeforeDot + digitsAfterDot == 0) {
        return false;
    }
    const std::string core = clean.substr(0, i);
    const std::string_view suffix(clean.data() + i, clean.size() - i);
    const bool isFloat = hasDot || hasExponent;
    if (!suffix.empty()) {
        if (isFloat) {
            if (suffix.size() != 1
                || (suffix[0] != 'f' && suffix[0] != 'F' && suffix[0] != 'l' && suffix[0] != 'L')) {
                return false;
            }
        } else if (suffix.size() == 1 && (suffix[0] == 'f' || suffix[0] == 'F')) {
            // `3f` was accepted before as a float-looking literal.
        } else if (!isIntegerSuffix(suffix)) {
            return false;
        }
    }
    if (isFloat) {
        const double magnitude = floatingLiteralValue(core, suffix);
        if (!std::isfinite(magnitude)) {
            return false;
        }
        result.value = sign * magnitude;
        result.core = core;
        return true;
    }
    double magnitude = 0.0;
    const int base = (core.size() > 1 && core[0] == '0') ? 8 : 10;
    if (!parseIntegerDigits(core, base, magnitude)) {
        return false;
    }
    result.value = sign * magnitude;
    result.negatesUnsigned = sign < 0.0 && mayNegateUnsigned(magnitude, base, suffix);
    result.core = core;
    return true;
}

// Strict parse for `@interactive-range(min, max)` arguments, whose captured
// syntax is digits, dots and minus signs only.
bool parseRangeValue(std::string_view text, double& value) {
    std::size_t i = 0;
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
        ++i;
    }
    std::size_t digits = 0;
    while (i < text.size() && isDigitChar(text[i])) {
        ++i;
        ++digits;
    }
    if (i < text.size() && text[i] == '.') {
        ++i;
        while (i < text.size() && isDigitChar(text[i])) {
            ++i;
            ++digits;
        }
    }
    if (digits == 0 || i != text.size()) {
        return false;
    }
    value = parseScriptDouble(text);
    return std::isfinite(value);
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

        // Determine bool type. Only the true/false/1/0 forms are bool
        // parameters; any other default means the line is not a parameter.
        if (typeStr == "bool") {
            p.isBool = true;
            p.minValue = 0.0;
            p.maxValue = 1.0;
            p.decimals = 0;
            if (equalsCaseInsensitive(defStr, "true") || defStr == "1") {
                p.defaultValue = 1.0;
            } else if (equalsCaseInsensitive(defStr, "false") || defStr == "0") {
                p.defaultValue = 0.0;
            } else {
                continue;
            }
        } else {
            p.isBool = false;

            // Only a numeric literal default makes the line a parameter;
            // expressions, names and calls keep the line as ordinary code.
            LiteralValue literal;
            if (!parseNumericLiteral(defStr, literal)) {
                continue;
            }
            // An int parameter is generated as static_cast<int>(default), so
            // a literal whose truncated value does not fit in int would be
            // an out-of-range conversion. Such a line is not a parameter
            // and keeps its ordinary C++ meaning (0xFFFFFFFF is -1 there).
            const double intMin = static_cast<double>(std::numeric_limits<int>::min());
            const double intMax = static_cast<double>(std::numeric_limits<int>::max());
            if (typeStr == "int") {
                const double truncated = std::trunc(literal.value);
                if (truncated < intMin || truncated > intMax) {
                    continue;
                }
            }
            // An int gets the written value back modulo 2^32; other types keep
            // the wrapped one, so such a line stays ordinary code.
            if (typeStr != "int" && literal.negatesUnsigned) {
                continue;
            }
            if (typeStr == "float"
                && std::abs(literal.value) > static_cast<double>(std::numeric_limits<float>::max())) {
                continue;
            }
            p.defaultValue = literal.value;
            // The generated variable is a double, so round a float default here
            // to start from the value the written declaration has.
            if (typeStr == "float") {
                p.defaultValue = static_cast<double>(static_cast<float>(literal.value));
            }

            // Set min/max. An explicit range whose values do not parse
            // falls back to the same heuristic as having no range.
            double rangeMin = 0.0;
            double rangeMax = 0.0;
            const bool hasRange = parseRangeValue(minStr, rangeMin)
                && parseRangeValue(maxStr, rangeMax);
            if (hasRange) {
                p.minValue = rangeMin;
                p.maxValue = rangeMax;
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

            // An int slider always feeds static_cast<int>(...), so its
            // bounds must stay inside the int range however they were
            // derived (the default*2 heuristic included).
            if (typeStr == "int") {
                if (p.minValue < intMin) {
                    p.minValue = intMin;
                }
                if (p.minValue > intMax) {
                    p.minValue = intMax;
                }
                if (p.maxValue < intMin) {
                    p.maxValue = intMin;
                }
                if (p.maxValue > intMax) {
                    p.maxValue = intMax;
                }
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
                if (hasRange) {
                    checkDecimals(minStr);
                    checkDecimals(maxStr);
                }
                checkDecimals(literal.core);
                p.decimals = maxDecs;
            }
        }

        params.push_back(p);
    }

    return params;
}

} // namespace builder::script
