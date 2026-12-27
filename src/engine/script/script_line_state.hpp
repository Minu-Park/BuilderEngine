#pragma once

// Shared lexical line state for script markers; not a C++ parser.
#include <string>
#include <string_view>
#include <vector>

namespace builder::script::detail {

inline bool isNameStart(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

inline bool isNameChar(char c) {
    return isNameStart(c) || (c >= '0' && c <= '9');
}

inline bool isDigitChar(char c) {
    return c >= '0' && c <= '9';
}

inline bool isWordByte(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
        || c == '_' || c >= 0x80;
}

// How a source line relates to multi-line constructs. The document tokenizer
// works line by line and knows no raw strings, so a `/*` inside one would
// comment out everything after it.
struct LineState {
    enum class Start { Code, BlockComment, RawString, LineComment };
    Start start = Start::Code;
    // Byte column of the `//` that opens a line comment in code, or npos.
    std::size_t lineComment = std::string_view::npos;
};

inline bool isRawStringPrefix(std::string_view word) {
    return word == "R" || word == "LR" || word == "uR" || word == "UR" || word == "u8R";
}

// One state per input line.
inline std::vector<LineState> scanLineStates(const std::vector<std::string_view>& lines) {
    std::vector<LineState> states(lines.size());
    LineState::Start current = LineState::Start::Code;
    std::string rawEnd;  // `)delimiter"` of the open raw string
    for (std::size_t index = 0; index < lines.size(); ++index) {
        std::string_view line = lines[index];
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        states[index].start = current;
        // A physical backslash-newline splice occurs before comment
        // recognition. Its next row is still part of the line comment.
        const bool continued = !line.empty() && line.back() == '\\';
        if (current == LineState::Start::LineComment) {
            current = continued ? LineState::Start::LineComment : LineState::Start::Code;
            continue;
        }
        std::size_t i = 0;
        while (i < line.size()) {
            if (current != LineState::Start::Code) {
                const std::string_view end =
                    current == LineState::Start::RawString ? std::string_view(rawEnd) : "*/";
                const std::size_t found = line.find(end, i);
                if (found == std::string_view::npos) {
                    break;
                }
                i = found + end.size();
                current = LineState::Start::Code;
                continue;
            }
            const char c = line[i];
            if (c == '/' && line.substr(i, 2) == "//") {
                states[index].lineComment = i;
                if (continued) current = LineState::Start::LineComment;
                break;
            }
            if (c == '/' && line.substr(i, 2) == "/*") {
                current = LineState::Start::BlockComment;
                i += 2;
                continue;
            }
            if (c == '"' || c == '\'') {
                ++i;
                while (i < line.size() && line[i] != c) {
                    i += line[i] == '\\' ? 2 : 1;
                }
                ++i;
                continue;
            }
            if (isDigitChar(c)) {
                // A quote inside a number is a digit separator.
                while (i < line.size()
                       && (isNameChar(line[i]) || line[i] == '.'
                           || (line[i] == '\'' && i + 1 < line.size() && isNameChar(line[i + 1])))) {
                    ++i;
                }
                continue;
            }
            if (isWordByte(static_cast<unsigned char>(c))) {
                const std::size_t begin = i;
                while (i < line.size() && isWordByte(static_cast<unsigned char>(line[i]))) {
                    ++i;
                }
                if (i < line.size() && line[i] == '"' && isRawStringPrefix(line.substr(begin, i - begin))) {
                    const std::size_t open = line.find('(', i + 1);
                    const std::string_view delimiter = open == std::string_view::npos
                        ? std::string_view()
                        : line.substr(i + 1, open - i - 1);
                    if (open != std::string_view::npos && delimiter.size() <= 16
                        && delimiter.find_first_of(" )\\\t\"") == std::string_view::npos) {
                        rawEnd = ")" + std::string(delimiter) + "\"";
                        current = LineState::Start::RawString;
                        i = open + 1;
                    }
                }
                continue;
            }
            ++i;
        }
    }
    return states;
}

} // namespace builder::script::detail
