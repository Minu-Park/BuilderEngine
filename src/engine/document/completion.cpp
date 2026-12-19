#include "builder/engine/completion.hpp"

#include "case_mapping.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <tuple>
#include <utility>

namespace builder::engine {
namespace {

using detail::DecodedCodePoint;

struct RawCodePoint {
    char32_t codePoint = 0;
    std::size_t start = 0;
    std::size_t end = 0;
};

std::vector<RawCodePoint> decodeAll(std::string_view text) {
    std::vector<RawCodePoint> result;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(text, pos);
        result.push_back(RawCodePoint{decoded.codePoint, pos, pos + decoded.byteLength});
        pos += decoded.byteLength;
    }
    return result;
}

bool startsWithBytes(std::string_view text, std::string_view prefix) noexcept {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool endsWithBytes(std::string_view text, std::string_view suffix) noexcept {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool isIdentifierAt(std::string_view text, std::size_t pos, bool allowColon) noexcept {
    if (pos >= text.size()) {
        return false;
    }
    const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(text, pos);
    return detail::isIdentifierCodePoint(decoded.codePoint)
        || (allowColon && decoded.codePoint == ':');
}

bool isIdentifierBefore(std::string_view text, std::size_t end, bool allowColon) noexcept {
    if (end == 0) {
        return false;
    }
    const std::size_t start = detail::previousCodePointStart(text, end);
    return isIdentifierAt(text, start, allowColon);
}

std::size_t scanBackIdentifier(std::string_view text, std::size_t end, bool allowColon) noexcept {
    std::size_t current = std::min(end, text.size());
    while (current > 0 && isIdentifierBefore(text, current, allowColon)) {
        current = detail::previousCodePointStart(text, current);
    }
    return current;
}

std::size_t scanForwardIdentifier(std::string_view text, std::size_t start, bool allowColon) noexcept {
    std::size_t current = std::min(start, text.size());
    while (current < text.size() && isIdentifierAt(text, current, allowColon)) {
        current += detail::decodeUtf8CodePoint(text, current).byteLength;
    }
    return current;
}

std::string_view trimSpaceView(std::string_view text) noexcept {
    std::size_t start = 0;
    while (start < text.size()) {
        const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(text, start);
        if (!detail::isSpaceCodePoint(decoded.codePoint)) {
            break;
        }
        start += decoded.byteLength;
    }
    std::size_t end = text.size();
    while (end > start) {
        const std::size_t cpStart = detail::previousCodePointStart(text, end);
        if (!detail::isSpaceCodePoint(detail::decodeUtf8CodePoint(text, cpStart).codePoint)) {
            break;
        }
        end = cpStart;
    }
    return text.substr(start, end - start);
}

bool startsWithAsciiWordCaseInsensitively(std::string_view text, std::string_view word) noexcept {
    if (text.size() < word.size()) {
        return false;
    }
    for (std::size_t i = 0; i < word.size(); ++i) {
        char a = text[i];
        char b = word[i];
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

constexpr std::string_view kEndOfWord = "~!@#$%^&*()_+{}|:\"<>?,./;'[]\\-=";
constexpr std::string_view kEndOfWordWithoutAt = "~!#$%^&*()_+{}|:\"<>?,./;'[]\\-=";

bool lastCodePointIn(std::string_view typed, std::string_view set) noexcept {
    if (typed.empty()) {
        return false;
    }
    const std::size_t start = detail::previousCodePointStart(typed, typed.size());
    const char32_t cp = detail::decodeUtf8CodePoint(typed, start).codePoint;
    return cp < 0x80u && set.find(static_cast<char>(cp)) != std::string_view::npos;
}

} // namespace

int completionKindPriority(std::string_view kind) noexcept {
    if (kind == "Function" || kind == "Method" || kind == "Constructor") {
        return 0;
    }
    if (kind == "Constant" || kind == "Enum" || kind == "EnumConstant") {
        return 1;
    }
    if (kind == "Class" || kind == "Struct" || kind == "Type" || kind == "Field" || kind == "Property") {
        return 2;
    }
    if (kind == "Keyword") {
        return 4;
    }
    return 3; // Variable and unknown kinds.
}

void sortCompletionsSemantically(std::vector<CompletionCandidate>& candidates) {
    std::sort(candidates.begin(), candidates.end(),
              [](const CompletionCandidate& left, const CompletionCandidate& right) {
                  const int leftPriority = completionKindPriority(left.kind);
                  const int rightPriority = completionKindPriority(right.kind);
                  if (leftPriority != rightPriority) {
                      return leftPriority < rightPriority;
                  }
                  return detail::compareCaseFolded(left.insertText, right.insertText) < 0;
              });
}

std::vector<CompletionCandidate> cppKeywordCompletions() {
    static constexpr std::array<std::string_view, 53> kKeywords = {
        "auto", "bool", "break", "case", "catch", "char", "class", "const", "constexpr", "continue",
        "default", "delete", "do", "double", "else", "enum", "explicit", "extern", "false", "float",
        "for", "if", "inline", "int", "long", "namespace", "new", "noexcept", "nullptr", "private",
        "protected", "public", "return", "short", "signed", "sizeof", "static", "struct", "switch",
        "template", "this", "throw", "true", "try", "typedef", "typename", "union", "unsigned",
        "using", "virtual", "void", "volatile", "while",
    };
    std::vector<CompletionCandidate> result;
    result.reserve(kKeywords.size());
    for (const std::string_view keyword : kKeywords) {
        result.push_back(CompletionCandidate{std::string(keyword), "C++ keyword", "Keyword"});
    }
    sortCompletionsSemantically(result);
    return result;
}

std::vector<CompletionCandidate> mergeCompletions(std::vector<CompletionCandidate> base,
                                                  const std::vector<CompletionCandidate>& extra) {
    std::vector<CompletionCandidate> merged;
    merged.reserve(base.size() + extra.size());
    std::set<std::tuple<std::string, std::string, std::string>> seen;
    const auto appendNew = [&merged, &seen](const CompletionCandidate& candidate) {
        const auto key = std::make_tuple(candidate.insertText, candidate.annotation, candidate.kind);
        if (seen.insert(key).second) {
            merged.push_back(candidate);
        }
    };
    for (const CompletionCandidate& candidate : base) {
        appendNew(candidate);
    }
    for (const CompletionCandidate& candidate : extra) {
        appendNew(candidate);
    }
    sortCompletionsSemantically(merged);
    return merged;
}

bool fuzzyMatch(std::string_view symbol, std::string_view pattern) noexcept {
    std::size_t symbolPos = 0;
    std::size_t patternPos = 0;
    while (patternPos < pattern.size()) {
        const DecodedCodePoint wanted =
            detail::decodeUtf8CodePoint(pattern, patternPos);
        const char32_t wantedLower = detail::toLowerCodePoint(wanted.codePoint);
        bool found = false;
        while (symbolPos < symbol.size()) {
            const DecodedCodePoint candidate = detail::decodeUtf8CodePoint(symbol, symbolPos);
            symbolPos += candidate.byteLength;
            if (detail::toLowerCodePoint(candidate.codePoint) == wantedLower) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        patternPos += wanted.byteLength;
    }
    return true;
}

std::vector<std::size_t> filterCompletions(const std::vector<CompletionCandidate>& candidates,
                                           std::string_view pattern) {
    std::vector<std::size_t> indices;
    if (pattern.empty()) {
        indices.reserve(candidates.size());
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            indices.push_back(i);
        }
        return indices;
    }
    struct Ranked {
        std::size_t index = 0;
        int rank = 2;
    };
    std::vector<Ranked> ranked;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const std::string_view symbol = candidates[i].insertText;
        if (!fuzzyMatch(symbol, pattern)) {
            continue;
        }
        int rank = 2;
        if (detail::equalCaseFolded(symbol, pattern)) {
            rank = 0;
        } else if (detail::startsWithCaseFolded(symbol, pattern)) {
            rank = 1;
        }
        ranked.push_back(Ranked{i, rank});
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const Ranked& left, const Ranked& right) { return left.rank < right.rank; });
    indices.reserve(ranked.size());
    for (const Ranked& entry : ranked) {
        indices.push_back(entry.index);
    }
    return indices;
}

std::optional<std::string> commonCompletionPrefix(const std::vector<CompletionCandidate>& candidates,
                                                  const std::vector<std::size_t>& visible,
                                                  std::string_view typedPrefix) {
    if (visible.size() < 2) {
        return std::nullopt;
    }
    for (const std::size_t index : visible) {
        if (index >= candidates.size()) {
            return std::nullopt;
        }
    }
    const std::string_view firstText = candidates[visible[0]].insertText;
    const std::vector<RawCodePoint> firstCodePoints = decodeAll(firstText);
    std::size_t commonCount = firstCodePoints.size();
    for (std::size_t v = 1; v < visible.size(); ++v) {
        const std::vector<RawCodePoint> other = decodeAll(candidates[visible[v]].insertText);
        std::size_t common = 0;
        const std::size_t limit = std::min(commonCount, other.size());
        while (common < limit
               && detail::toCaseFoldedCodePoint(firstCodePoints[common].codePoint)
                   == detail::toCaseFoldedCodePoint(other[common].codePoint)) {
            ++common;
        }
        commonCount = common;
        if (commonCount == 0) {
            return std::nullopt;
        }
    }
    if (commonCount == 0) {
        return std::nullopt;
    }
    const std::size_t resultBytes = firstCodePoints[commonCount - 1].end;
    const std::string result(firstText.substr(0, resultBytes));
    if (commonCount <= detail::countCodePoints(typedPrefix)) {
        return std::nullopt;
    }
    if (!detail::startsWithCaseFolded(result, typedPrefix)) {
        return std::nullopt;
    }
    return result;
}

std::string_view completionPrefix(std::string_view lineBeforeCaret) noexcept {
    std::size_t current = lineBeforeCaret.size();
    while (current > 0) {
        const std::size_t start = detail::previousCodePointStart(lineBeforeCaret, current);
        const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(lineBeforeCaret, start);
        if (detail::isIdentifierCodePoint(decoded.codePoint) || decoded.codePoint == '@') {
            current = start;
        } else if (decoded.codePoint == ':' && start > 0 && lineBeforeCaret[start - 1] == ':') {
            current = start - 1; // Consume the "::" pair.
        } else {
            break;
        }
    }
    return lineBeforeCaret.substr(current);
}

std::string_view completionFilterPrefix(std::string_view requestPrefix) noexcept {
    std::size_t found = std::string_view::npos;
    for (std::size_t pos = requestPrefix.find("::"); pos != std::string_view::npos;
         pos = requestPrefix.find("::", pos + 1)) {
        found = pos;
    }
    return found == std::string_view::npos ? requestPrefix : requestPrefix.substr(found + 2);
}

bool isInParentheses(std::string_view lineBeforeCaret) noexcept {
    if (lineBeforeCaret.find("//") != std::string_view::npos) {
        return false;
    }
    std::size_t opens = 0;
    std::size_t closes = 0;
    for (const char ch : lineBeforeCaret) {
        if (ch == '(') {
            ++opens;
        } else if (ch == ')') {
            ++closes;
        }
    }
    return opens > closes;
}

CompletionTrigger classifyKeystroke(std::string_view lineBeforeCaret, const KeyContext& key) {
    CompletionTrigger result;
    if (key.modifierOnly) {
        return result;
    }
    if (key.typed == "(") {
        result.action = CompletionAction::RequestArguments;
        result.inParentheses = true;
        return result;
    }

    const bool inParentheses = isInParentheses(lineBeforeCaret);

    // Member access: (word | ')' | ']') ('.' | "->") word* at the end.
    const std::size_t suffixStart = scanBackIdentifier(lineBeforeCaret, lineBeforeCaret.size(), false);
    std::size_t operatorStart = std::string_view::npos;
    if (suffixStart >= 1 && lineBeforeCaret[suffixStart - 1] == '.') {
        operatorStart = suffixStart - 1;
    } else if (suffixStart >= 2 && lineBeforeCaret.substr(suffixStart - 2, 2) == "->") {
        operatorStart = suffixStart - 2;
    }
    if (operatorStart != std::string_view::npos && operatorStart > 0) {
        const std::size_t beforeStart = detail::previousCodePointStart(lineBeforeCaret, operatorStart);
        const char32_t before = detail::decodeUtf8CodePoint(lineBeforeCaret, beforeStart).codePoint;
        if (detail::isIdentifierCodePoint(before) || before == ')' || before == ']') {
            result.action = CompletionAction::RequestImmediate;
            result.prefix = std::string(lineBeforeCaret.substr(suffixStart));
            result.inParentheses = inParentheses;
            return result;
        }
    }

    if (key.controlOrShift && key.typed.empty()) {
        return result;
    }

    const bool hasModifier = key.otherModifier && !key.controlOrShift;
    const std::string_view prefix = completionPrefix(lineBeforeCaret);
    const bool isAtTrigger = !prefix.empty() && prefix.front() == '@';

    bool forceTrigger = false;
    if (!key.typed.empty()) {
        if (key.typed == "<" || key.typed == "\"" || key.typed == "/") {
            if (lineBeforeCaret.find("#include") != std::string_view::npos) {
                forceTrigger = true;
            }
        } else if (key.typed == "#" || key.typed == ":") {
            forceTrigger = true;
        } else if (key.typed == " ") {
            const std::string_view trimmed = trimSpaceView(lineBeforeCaret);
            if (endsWithBytes(trimmed, "#include") || endsWithBytes(trimmed, "using")
                || endsWithBytes(trimmed, "namespace")) {
                forceTrigger = true;
            }
        }
    }

    bool shouldHide = false;
    if (hasModifier || (key.typed.empty() && !forceTrigger)) {
        shouldHide = true;
    } else if (isAtTrigger) {
        if (prefix.size() < 1) {
            shouldHide = true;
        } else if (lastCodePointIn(key.typed, kEndOfWordWithoutAt)) {
            shouldHide = true;
        }
    } else if (inParentheses) {
        if (key.typed == ")") {
            shouldHide = true;
        }
    } else {
        const bool isScope = prefix.find("::") != std::string_view::npos;
        if (prefix.empty() && !forceTrigger) {
            shouldHide = true;
        } else if (isScope) {
            // Inside a namespace prefix: keep the popup open.
        } else if (lastCodePointIn(key.typed, kEndOfWord) && !forceTrigger) {
            shouldHide = true;
        }
    }

    if (shouldHide) {
        result.action = CompletionAction::Hide;
        return result;
    }
    if (isAtTrigger) {
        result.action = CompletionAction::ShowCatalog;
        result.prefix = std::string(prefix);
        return result;
    }
    result.action = CompletionAction::RequestLanguage;
    result.prefix = std::string(prefix);
    result.inParentheses = inParentheses;
    return result;
}

CompletionTrigger explicitCompletion(std::string_view lineBeforeCaret) {
    CompletionTrigger result;
    const std::string_view prefix = completionPrefix(lineBeforeCaret);
    result.prefix = std::string(prefix);
    if (!prefix.empty() && prefix.front() == '@') {
        result.action = CompletionAction::ShowCatalog;
        return result;
    }
    result.action = CompletionAction::RequestLanguage;
    result.inParentheses = isInParentheses(lineBeforeCaret);
    return result;
}

bool completionStillApplies(std::string_view text, std::size_t requestOffset, std::size_t caret) noexcept {
    if (caret == requestOffset) {
        return true;
    }
    if (caret < requestOffset || caret > text.size() || requestOffset > text.size()) {
        return false;
    }
    std::size_t pos = requestOffset;
    while (pos < caret) {
        const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(text, pos);
        if (!detail::isIdentifierCodePoint(decoded.codePoint) && decoded.codePoint != ','
            && !detail::isSpaceCodePoint(decoded.codePoint)) {
            return false;
        }
        pos += decoded.byteLength;
    }
    return true;
}

std::string functionNameBeforeCaret(std::string_view lineBeforeCaret) {
    int depth = 0;
    std::size_t openParen = std::string_view::npos;
    for (std::size_t i = lineBeforeCaret.size(); i > 0; --i) {
        const char ch = lineBeforeCaret[i - 1];
        if (ch == ')') {
            ++depth;
        } else if (ch == '(') {
            if (depth > 0) {
                --depth;
            } else {
                openParen = i - 1;
                break;
            }
        }
    }
    if (openParen == std::string_view::npos) {
        return {};
    }
    std::size_t end = openParen;
    while (end > 0) {
        const std::size_t start = detail::previousCodePointStart(lineBeforeCaret, end);
        if (!detail::isSpaceCodePoint(detail::decodeUtf8CodePoint(lineBeforeCaret, start).codePoint)) {
            break;
        }
        end = start;
    }
    const std::size_t start = scanBackIdentifier(lineBeforeCaret, end, true);
    if (start < end) {
        return std::string(lineBeforeCaret.substr(start, end - start));
    }
    return {};
}

bool isFunctionCallNameAt(std::string_view line, std::size_t position) noexcept {
    if (position > line.size()) {
        return false;
    }
    std::size_t pos = detail::snapToCodePointBoundary(line, position);
    if (pos >= line.size() || !isIdentifierAt(line, pos, true)) {
        if (pos == 0 || !isIdentifierBefore(line, pos, true)) {
            return false;
        }
        pos = detail::previousCodePointStart(line, pos);
    }
    std::size_t end = scanForwardIdentifier(line, pos, true);
    while (end < line.size()) {
        const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(line, end);
        if (!detail::isSpaceCodePoint(decoded.codePoint)) {
            break;
        }
        end += decoded.byteLength;
    }
    return end < line.size() && line[end] == '(';
}

int activeParameter(std::string_view lineBeforeCaret) noexcept {
    int depth = 0;
    int commas = 0;
    for (const char ch : lineBeforeCaret) {
        if (ch == '(') {
            ++depth;
        } else if (ch == ')') {
            --depth;
        } else if (ch == ',' && depth == 1) {
            ++commas;
        }
    }
    return commas;
}

bool isAtSignatureCommaBoundary(std::string_view line, std::size_t position) noexcept {
    const contracts::ByteRange word = wordAt(line, position);
    if (word.start != word.end) {
        return false;
    }
    std::size_t end = std::min(position, line.size());
    end = detail::snapToCodePointBoundary(line, end);
    while (end > 0) {
        const std::size_t start = detail::previousCodePointStart(line, end);
        if (!detail::isSpaceCodePoint(detail::decodeUtf8CodePoint(line, start).codePoint)) {
            break;
        }
        end = start;
    }
    if (end == 0) {
        return false;
    }
    const std::size_t lastStart = detail::previousCodePointStart(line, end);
    if (line[lastStart] != ',') {
        return false;
    }
    int depth = 0;
    for (std::size_t i = 0; i < end; ++i) {
        if (line[i] == '(') {
            ++depth;
        } else if (line[i] == ')') {
            --depth;
        }
    }
    return depth > 0;
}

bool signatureMatches(std::string_view label, std::string_view functionName) noexcept {
    if (functionName.empty()) {
        return false;
    }
    const std::size_t index = label.find(functionName);
    if (index == std::string_view::npos) {
        return false;
    }
    if (index > 0) {
        const std::size_t start = detail::previousCodePointStart(label, index);
        if (detail::isIdentifierCodePoint(detail::decodeUtf8CodePoint(label, start).codePoint)) {
            return false;
        }
    }
    const std::size_t after = index + functionName.size();
    if (after < label.size()
        && detail::isIdentifierCodePoint(detail::decodeUtf8CodePoint(label, after).codePoint)) {
        return false;
    }
    return true;
}

SignatureParts splitSignature(std::string_view label, const std::vector<std::string>& parameterLabels,
                              int activeParameter) {
    if (!parameterLabels.empty()) {
        const std::size_t last = parameterLabels.size() - 1;
        const int clamped = std::max(0, std::min(activeParameter, static_cast<int>(last)));
        const auto openParen = label.find('(');
        const auto closeParen = label.rfind(')');
        if (openParen == std::string_view::npos || closeParen == std::string_view::npos
            || closeParen <= openParen) {
            return SignatureParts{std::string(label), {}, {}};
        }
        // Resolve labels in declaration order, not from the return type or
        // from the first occurrence of an identically spelled parameter.
        std::size_t next = openParen + 1;
        std::size_t pos = next;
        for (int i = 0; i <= clamped; ++i) {
            const auto& text = parameterLabels[static_cast<std::size_t>(i)];
            pos = label.find(text, next);
            if (text.empty() || pos == std::string_view::npos || pos >= closeParen
                || text.size() > closeParen - pos) {
                return SignatureParts{std::string(label), {}, {}};
            }
            next = pos + text.size();
        }
        const auto& paramText = parameterLabels[static_cast<std::size_t>(clamped)];
        return SignatureParts{std::string(label.substr(0, pos)), paramText,
                              std::string(label.substr(pos + paramText.size()))};
    }

    const std::size_t openParen = label.find('(');
    const std::size_t closeParen = label.rfind(')');
    if (openParen == std::string_view::npos || closeParen == std::string_view::npos
        || closeParen <= openParen) {
        return SignatureParts{std::string(label), {}, {}};
    }
    const std::string_view prefix = label.substr(0, openParen + 1);
    const std::string_view suffix = label.substr(closeParen);
    const std::string_view paramsPart = label.substr(openParen + 1, closeParen - openParen - 1);

    std::vector<std::string> params;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < paramsPart.size(); ++i) {
        const char ch = paramsPart[i];
        if (ch == '(' || ch == '<') {
            ++depth;
        } else if (ch == ')' || ch == '>') {
            --depth;
        } else if (ch == ',' && depth == 0) {
            params.push_back(std::string(trimSpaceView(paramsPart.substr(start, i - start))));
            start = i + 1;
        }
    }
    params.push_back(std::string(trimSpaceView(paramsPart.substr(start))));

    const std::size_t last = params.size() - 1;
    const int clamped = std::max(0, std::min(activeParameter, static_cast<int>(last)));
    const std::size_t boldIndex = static_cast<std::size_t>(clamped);

    SignatureParts parts;
    parts.before = std::string(prefix);
    for (std::size_t i = 0; i < boldIndex; ++i) {
        if (i > 0) {
            parts.before += ", ";
        }
        parts.before += params[i];
    }
    if (boldIndex > 0) {
        parts.before += ", ";
    }
    parts.active = params[boldIndex];
    for (std::size_t i = boldIndex + 1; i < params.size(); ++i) {
        parts.after += ", ";
        parts.after += params[i];
    }
    parts.after += std::string(suffix);
    return parts;
}

bool isFunctionHoverDocumentation(std::string_view hoverText) noexcept {
    static constexpr std::array<std::string_view, 3> kWords = {"function", "method", "constructor"};
    std::size_t lineStart = 0;
    while (lineStart <= hoverText.size()) {
        std::size_t lineEnd = hoverText.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) {
            lineEnd = hoverText.size();
        }
        std::size_t contentEnd = lineEnd;
        if (contentEnd > lineStart && hoverText[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        std::size_t pos = lineStart;
        while (pos < contentEnd && (hoverText[pos] == ' ' || hoverText[pos] == '\t')) {
            ++pos;
        }
        const bool emptyLine = pos >= contentEnd;
        const bool fenceLine = startsWithBytes(hoverText.substr(pos, contentEnd - pos), "```");
        if (!emptyLine && !fenceLine) {
            while (pos < contentEnd && hoverText[pos] == '#') {
                ++pos;
            }
            while (pos < contentEnd && (hoverText[pos] == ' ' || hoverText[pos] == '\t')) {
                ++pos;
            }
            if (startsWithAsciiWordCaseInsensitively(hoverText.substr(pos, contentEnd - pos), "<b>")) {
                pos += 3;
                while (pos < contentEnd && (hoverText[pos] == ' ' || hoverText[pos] == '\t')) {
                    ++pos;
                }
            }
            const std::string_view rest = hoverText.substr(pos, contentEnd - pos);
            for (const std::string_view word : kWords) {
                if (!startsWithAsciiWordCaseInsensitively(rest, word)) {
                    continue;
                }
                if (word.size() >= rest.size()) {
                    return true;
                }
                const DecodedCodePoint next = detail::decodeUtf8CodePoint(rest, word.size());
                return !detail::isIdentifierCodePoint(next.codePoint);
            }
            return false;
        }
        if (lineEnd >= hoverText.size()) {
            break;
        }
        lineStart = lineEnd + 1;
    }
    return false;
}

contracts::ByteRange wordAt(std::string_view line, std::size_t position) noexcept {
    const std::size_t pos = detail::snapToCodePointBoundary(line, std::min(position, line.size()));
    std::size_t start = pos;
    while (start > 0) {
        const std::size_t cpStart = detail::previousCodePointStart(line, start);
        if (!detail::isIdentifierCodePoint(detail::decodeUtf8CodePoint(line, cpStart).codePoint)) {
            break;
        }
        start = cpStart;
    }
    std::size_t end = pos;
    while (end < line.size()) {
        const DecodedCodePoint decoded = detail::decodeUtf8CodePoint(line, end);
        if (!detail::isIdentifierCodePoint(decoded.codePoint)) {
            break;
        }
        end += decoded.byteLength;
    }
    return contracts::ByteRange{start, end};
}

std::vector<contracts::ByteRange> wordOccurrences(std::string_view text, std::string_view word) {
    std::vector<contracts::ByteRange> result;
    if (word.size() < 2) {
        return result;
    }
    const auto isAlphaUnderscore = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
    };
    const auto isAlphaNumericUnderscore = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
            || ch == '_';
    };
    if (!isAlphaUnderscore(word.front())) {
        return result;
    }
    for (std::size_t i = 1; i < word.size(); ++i) {
        if (!isAlphaNumericUnderscore(word[i])) {
            return result;
        }
    }
    std::size_t searchFrom = 0;
    while (true) {
        const std::size_t pos = text.find(word, searchFrom);
        if (pos == std::string_view::npos) {
            break;
        }
        const std::size_t after = pos + word.size();
        bool beforeOk = true;
        if (pos > 0) {
            const std::size_t start = detail::previousCodePointStart(text, pos);
            beforeOk = !detail::isIdentifierCodePoint(
                detail::decodeUtf8CodePoint(text, start).codePoint);
        }
        const bool afterOk = after >= text.size()
            || !detail::isIdentifierCodePoint(detail::decodeUtf8CodePoint(text, after).codePoint);
        if (beforeOk && afterOk) {
            result.push_back(contracts::ByteRange{pos, after});
            searchFrom = after;
        } else {
            searchFrom = pos + 1;
        }
    }
    return result;
}

} // namespace builder::engine
