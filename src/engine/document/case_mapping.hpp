#pragma once

// Internal per-code-point helpers shared by the document core: UTF-8
// decoding, identifier classification and the generated simple case mapping
// tables (unicode_case_tables.inc). Not a public header.

#include "builder/engine/utf.hpp"
#include "unicode_case_tables.inc"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace builder::engine::detail {

struct DecodedCodePoint {
    char32_t codePoint = 0;
    std::size_t byteLength = 0;
};

// Decodes one UTF-8 code point at `pos` (pos must be < size). Invalid lead or
// continuation bytes decode as the single byte, so iteration always advances.
inline DecodedCodePoint decodeUtf8CodePoint(std::string_view text, std::size_t pos) noexcept {
    const unsigned char lead = static_cast<unsigned char>(text[pos]);
    if (lead < 0x80u) {
        return DecodedCodePoint{lead, 1};
    }
    std::size_t length = utf8SequenceLength(lead);
    if (length == 1) {
        return DecodedCodePoint{lead, 1};
    }
    if (pos + length > text.size()) {
        length = text.size() - pos;
    }
    char32_t codePoint = static_cast<char32_t>(lead & (length == 2 ? 0x1Fu : length == 3 ? 0x0Fu : 0x07u));
    for (std::size_t i = 1; i < length; ++i) {
        const unsigned char cont = static_cast<unsigned char>(text[pos + i]);
        if ((cont & 0xC0u) != 0x80u) {
            return DecodedCodePoint{lead, 1};
        }
        codePoint = static_cast<char32_t>((codePoint << 6) | (cont & 0x3Fu));
    }
    return DecodedCodePoint{codePoint, length};
}

// Start of the last code point ending at or before `end`, assuming `end` is a
// code-point boundary (or the string end).
inline std::size_t previousCodePointStart(std::string_view text, std::size_t end) noexcept {
    if (end == 0) {
        return 0;
    }
    const std::size_t clamped = std::min(end, text.size());
    std::size_t start = clamped - 1;
    while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0u) == 0x80u) {
        --start;
    }
    return start;
}

// Code-point boundary at or before `pos`.
inline std::size_t snapToCodePointBoundary(std::string_view text, std::size_t pos) noexcept {
    const std::size_t clamped = std::min(pos, text.size());
    std::size_t current = 0;
    while (current < clamped) {
        const DecodedCodePoint decoded = decodeUtf8CodePoint(text, current);
        if (current + decoded.byteLength > clamped) {
            return current;
        }
        current += decoded.byteLength;
    }
    return clamped;
}

template <std::size_t Size>
inline char32_t lookupCaseMapping(const std::array<std::pair<char32_t, char32_t>, Size>& table,
                                  char32_t codePoint) noexcept {
    const auto it = std::lower_bound(table.begin(), table.end(), codePoint,
                                     [](const std::pair<char32_t, char32_t>& entry, char32_t cp) {
                                         return entry.first < cp;
                                     });
    return (it != table.end() && it->first == codePoint) ? it->second : codePoint;
}

inline char32_t toLowerCodePoint(char32_t codePoint) noexcept {
    return lookupCaseMapping(unicode_case::kToLower, codePoint);
}

inline char32_t toCaseFoldedCodePoint(char32_t codePoint) noexcept {
    return lookupCaseMapping(unicode_case::kToCaseFolded, codePoint);
}

// ASCII letters, digits and '_', plus every non-ASCII code point.
inline bool isIdentifierCodePoint(char32_t cp) noexcept {
    return cp >= 0x80u || (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z')
        || (cp >= 'a' && cp <= 'z') || cp == '_';
}

inline bool isSpaceCodePoint(char32_t cp) noexcept {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == '\v'
        || cp == 0x85u || cp == 0xA0u || cp == 0x1680u || (cp >= 0x2000u && cp <= 0x200Au)
        || cp == 0x2028u || cp == 0x2029u || cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u;
}

// Per-code-point case-folded equality of two UTF-8 strings. This is the
// semantics of Qt's case-insensitive compare/startsWith (used by the legacy
// sort, filter ranking and completion overlap), as opposed to the explicit
// per-character lower-casing used by the legacy fuzzy matcher.
inline bool equalCaseFolded(std::string_view left, std::string_view right) noexcept {
    std::size_t li = 0;
    std::size_t ri = 0;
    while (li < left.size() && ri < right.size()) {
        const DecodedCodePoint lc = decodeUtf8CodePoint(left, li);
        const DecodedCodePoint rc = decodeUtf8CodePoint(right, ri);
        if (toCaseFoldedCodePoint(lc.codePoint) != toCaseFoldedCodePoint(rc.codePoint)) {
            return false;
        }
        li += lc.byteLength;
        ri += rc.byteLength;
    }
    return li == left.size() && ri == right.size();
}

inline bool startsWithCaseFolded(std::string_view text, std::string_view prefix) noexcept {
    std::size_t ti = 0;
    std::size_t pi = 0;
    while (pi < prefix.size()) {
        if (ti >= text.size()) {
            return false;
        }
        const DecodedCodePoint tc = decodeUtf8CodePoint(text, ti);
        const DecodedCodePoint pc = decodeUtf8CodePoint(prefix, pi);
        if (toCaseFoldedCodePoint(tc.codePoint) != toCaseFoldedCodePoint(pc.codePoint)) {
            return false;
        }
        ti += tc.byteLength;
        pi += pc.byteLength;
    }
    return true;
}

// -1/0/1 comparison with per-code-point case folding.
inline int compareCaseFolded(std::string_view left, std::string_view right) noexcept {
    std::size_t li = 0;
    std::size_t ri = 0;
    while (li < left.size() && ri < right.size()) {
        const DecodedCodePoint lc = decodeUtf8CodePoint(left, li);
        const DecodedCodePoint rc = decodeUtf8CodePoint(right, ri);
        const char32_t ll = toCaseFoldedCodePoint(lc.codePoint);
        const char32_t rl = toCaseFoldedCodePoint(rc.codePoint);
        if (ll != rl) {
            return ll < rl ? -1 : 1;
        }
        li += lc.byteLength;
        ri += rc.byteLength;
    }
    if (li == left.size() && ri == right.size()) {
        return 0;
    }
    return li == left.size() ? -1 : 1;
}

inline std::size_t countCodePoints(std::string_view text) noexcept {
    std::size_t count = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        pos += decodeUtf8CodePoint(text, pos).byteLength;
        ++count;
    }
    return count;
}

} // namespace builder::engine::detail
