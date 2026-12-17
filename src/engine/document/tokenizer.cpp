#include "builder/engine/tokenizer.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace builder::engine {
namespace {

bool isAsciiAlpha(unsigned char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(unsigned char c) noexcept {
    return c >= '0' && c <= '9';
}

bool isIdentStart(unsigned char c) noexcept {
    return isAsciiAlpha(c) || c == '_';
}

bool isIdentCont(unsigned char c) noexcept {
    return isAsciiAlpha(c) || isAsciiDigit(c) || c == '_';
}

bool isCppKeyword(std::string_view word) noexcept {
    static constexpr std::array<std::string_view, 52> kKeywords = {
        "auto", "bool", "break", "case", "catch", "char", "class", "const",
        "constexpr", "continue", "default", "delete", "do", "double", "else", "enum",
        "explicit", "extern", "false", "float", "for", "if", "inline", "int",
        "long", "namespace", "new", "noexcept", "nullptr", "private", "protected", "public",
        "return", "short", "signed", "sizeof", "static", "struct", "switch", "template",
        "this", "throw", "true", "try", "typedef", "typename", "union", "unsigned",
        "using", "virtual", "void", "volatile",
    };
    if (word == "while") {
        return true;
    }
    return std::binary_search(kKeywords.begin(), kKeywords.end(), word);
}

std::string_view trimSpaces(std::string_view line) noexcept {
    size_t s = 0;
    while (s < line.size() && (line[s] == ' ' || line[s] == '\t' || line[s] == '\r')) {
        ++s;
    }
    size_t e = line.size();
    while (e > s && (line[e - 1] == ' ' || line[e - 1] == '\t' || line[e - 1] == '\r')) {
        --e;
    }
    return line.substr(s, e - s);
}

void tokenizeLineInto(std::string_view line,
                      bool startsInBlockComment,
                      const EditingDialect& dialect,
                      size_t baseByteOffset,
                      size_t baseUtf16Offset,
                      std::vector<TokenSpan>& outSpans,
                      bool* endsInBlockCommentOut) {
    const size_t n = line.size();

    // Check standalone dialect block markers if not starting in a block comment.
    if (!startsInBlockComment) {
        const std::string_view trimmed = trimSpaces(line);
        const size_t markerIndex = dialect.markerIndexForLine(trimmed);
        if (markerIndex != std::string_view::npos) {
            const size_t offsetInLine = static_cast<size_t>(trimmed.data() - line.data());
            const size_t utf16Start = utf8ByteToUtf16Index(line, offsetInLine);
            const size_t utf16Len =
                utf8ByteToUtf16Index(line, offsetInLine + trimmed.size()) - utf16Start;
            outSpans.push_back(TokenSpan{
                baseByteOffset + offsetInLine,
                trimmed.size(),
                baseUtf16Offset + utf16Start,
                utf16Len,
                TokenKind::BlockMarker,
                markerIndex,
            });
            if (endsInBlockCommentOut) {
                *endsInBlockCommentOut = false;
            }
            return;
        }
    }

    bool inBlockComment = startsInBlockComment;
    size_t i = 0;
    size_t utf16Pos = 0;

    auto advanceOneCodepoint = [&]() {
        const size_t seqLen = std::min(utf8SequenceLength(static_cast<unsigned char>(line[i])), n - i);
        utf16Pos += utf16UnitsForUtf8Sequence(seqLen);
        i += seqLen;
    };

    auto pushSpan = [&](size_t startByte, size_t endByte, size_t startU16, size_t endU16, TokenKind kind,
                        size_t markerIndex = 0) {
        if (endByte > startByte) {
            outSpans.push_back(TokenSpan{
                baseByteOffset + startByte,
                endByte - startByte,
                baseUtf16Offset + startU16,
                endU16 - startU16,
                kind,
                markerIndex,
            });
        }
    };

    // Leading preprocessor directive check (when not in block comment).
    if (!inBlockComment) {
        size_t ws = 0;
        while (ws < n && (line[ws] == ' ' || line[ws] == '\t')) {
            ++ws;
        }
        if (ws < n && line[ws] == '#') {
            i = ws;
            utf16Pos = ws;
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            ++i;
            ++utf16Pos;
            while (i < n && (line[i] == ' ' || line[i] == '\t')) {
                ++i;
                ++utf16Pos;
            }
            while (i < n && isIdentCont(static_cast<unsigned char>(line[i]))) {
                ++i;
                ++utf16Pos;
            }
            pushSpan(startByte, i, startU16, utf16Pos, TokenKind::Preprocessor);
        }
    }

    while (i < n) {
        if (inBlockComment) {
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            while (i < n) {
                if (line[i] == '*' && i + 1 < n && line[i + 1] == '/') {
                    i += 2;
                    utf16Pos += 2;
                    inBlockComment = false;
                    break;
                }
                advanceOneCodepoint();
            }
            pushSpan(startByte, i, startU16, utf16Pos, TokenKind::Comment);
            continue;
        }

        const unsigned char c = static_cast<unsigned char>(line[i]);

        // Single-line comment
        if (c == '/' && i + 1 < n && line[i + 1] == '/') {
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            while (i < n) {
                advanceOneCodepoint();
            }
            pushSpan(startByte, i, startU16, utf16Pos, TokenKind::Comment);
            break;
        }

        // Block comment start
        if (c == '/' && i + 1 < n && line[i + 1] == '*') {
            inBlockComment = true;
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            i += 2;
            utf16Pos += 2;
            while (i < n) {
                if (line[i] == '*' && i + 1 < n && line[i + 1] == '/') {
                    i += 2;
                    utf16Pos += 2;
                    inBlockComment = false;
                    break;
                }
                advanceOneCodepoint();
            }
            pushSpan(startByte, i, startU16, utf16Pos, TokenKind::Comment);
            continue;
        }

        // String or char literal
        if (c == '"' || c == '\'') {
            const char quote = static_cast<char>(c);
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            ++i;
            ++utf16Pos;
            while (i < n) {
                if (line[i] == '\\' && i + 1 < n) {
                    ++i;
                    ++utf16Pos;
                    advanceOneCodepoint();
                } else if (line[i] == quote) {
                    ++i;
                    ++utf16Pos;
                    break;
                } else {
                    advanceOneCodepoint();
                }
            }
            pushSpan(startByte, i, startU16, utf16Pos, TokenKind::String);
            continue;
        }

        // Number literal
        if (isAsciiDigit(c)) {
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            if (c == '0' && i + 1 < n && (line[i + 1] == 'x' || line[i + 1] == 'X')) {
                i += 2;
                utf16Pos += 2;
                while (i < n && (std::isxdigit(static_cast<unsigned char>(line[i])) || line[i] == '\'')) {
                    ++i;
                    ++utf16Pos;
                }
            } else {
                while (i < n && (isAsciiDigit(static_cast<unsigned char>(line[i])) || line[i] == '.' || line[i] == '\'')) {
                    ++i;
                    ++utf16Pos;
                }
                if (i < n && (line[i] == 'e' || line[i] == 'E')) {
                    ++i;
                    ++utf16Pos;
                    if (i < n && (line[i] == '+' || line[i] == '-')) {
                        ++i;
                        ++utf16Pos;
                    }
                    while (i < n && isAsciiDigit(static_cast<unsigned char>(line[i]))) {
                        ++i;
                        ++utf16Pos;
                    }
                }
            }
            while (i < n && (line[i] == 'f' || line[i] == 'F' || line[i] == 'u' || line[i] == 'U'
                             || line[i] == 'l' || line[i] == 'L')) {
                ++i;
                ++utf16Pos;
            }
            pushSpan(startByte, i, startU16, utf16Pos, TokenKind::Number);
            continue;
        }

        // Identifier / keyword / function call / namespace-qualified symbol
        if (isIdentStart(c)) {
            const size_t startByte = i;
            const size_t startU16 = utf16Pos;
            while (i < n && isIdentCont(static_cast<unsigned char>(line[i]))) {
                ++i;
                ++utf16Pos;
            }
            const std::string_view word = line.substr(startByte, i - startByte);
            // Peek for '(' (function call) or '::' (namespace)
            size_t peek = i;
            while (peek < n && (line[peek] == ' ' || line[peek] == '\t')) {
                ++peek;
            }
            const bool followedByParen = peek < n && line[peek] == '(';
            if (followedByParen && dialect.isEmphasizedCall(word)) {
                pushSpan(startByte, i, startU16, utf16Pos, TokenKind::EmphasizedCall);
            } else if (isCppKeyword(word)) {
                pushSpan(startByte, i, startU16, utf16Pos, TokenKind::Keyword);
            } else if (followedByParen) {
                pushSpan(startByte, i, startU16, utf16Pos, TokenKind::FunctionCall);
            } else if (i + 1 < n && line[i] == ':' && line[i + 1] == ':') {
                pushSpan(startByte, i, startU16, utf16Pos, TokenKind::NamespaceType);
            } else if (startByte >= 2 && line[startByte - 1] == ':' && line[startByte - 2] == ':') {
                pushSpan(startByte, i, startU16, utf16Pos, TokenKind::NamespaceType);
            }
            continue;
        }

        advanceOneCodepoint();
    }

    if (endsInBlockCommentOut) {
        *endsInBlockCommentOut = inBlockComment;
    }
}

} // namespace

std::optional<LineTokens> tokenizeLine(const Document& doc,
                                       DocumentVersion expectedVersion,
                                       size_t lineIndex) {
    if (doc.version() != expectedVersion || lineIndex >= doc.lineCount()) {
        return std::nullopt;
    }
    LineTokens result;
    result.version = doc.version();
    result.lineIndex = lineIndex;
    result.startsInBlockComment = doc.lineStartsInBlockComment(lineIndex);
    tokenizeLineInto(doc.lineTextView(lineIndex),
                     result.startsInBlockComment,
                     doc.dialect(),
                     0,
                     0,
                     result.spans,
                     &result.endsInBlockComment);
    return result;
}

bool tokenizeLineText(std::string_view lineUtf8, bool startsInBlockComment,
                      const EditingDialect& dialect, std::vector<TokenSpan>& spansOut) {
    bool ends = false;
    tokenizeLineInto(lineUtf8, startsInBlockComment, dialect, 0, 0, spansOut, &ends);
    return ends;
}

DocumentTokens tokenizeDocument(const Document& doc) {
    DocumentTokens result;
    result.version = doc.version();
    bool inBlockComment = false;
    const size_t count = doc.lineCount();
    for (size_t line = 0; line < count; ++line) {
        const LineInfo info = doc.lineInfo(line);
        tokenizeLineInto(doc.lineTextView(line),
                         inBlockComment,
                         doc.dialect(),
                         info.byteStart,
                         info.utf16Start,
                         result.spans,
                         &inBlockComment);
    }
    return result;
}

} // namespace builder::engine
