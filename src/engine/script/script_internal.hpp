#pragma once

// Shared text helpers for the script layer. These reproduce the small pieces
// of Qt behaviour the Playground sources relied on (QString trimming,
// QString::toDouble and QTextStream double output) with std types only.

#include <clocale>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace builder::script::detail {

// Decodes one UTF-8 code point at `pos` (invalid bytes decode as one byte).
inline std::uint32_t decodeUtf8At(std::string_view text, std::size_t pos, std::size_t* length) noexcept {
    const auto byte = static_cast<unsigned char>(text[pos]);
    std::size_t size = 1;
    std::uint32_t cp = byte;
    if (byte >= 0xF0) { size = 4; cp = byte & 0x07; }
    else if (byte >= 0xE0) { size = 3; cp = byte & 0x0F; }
    else if (byte >= 0xC0) { size = 2; cp = byte & 0x1F; }
    if (size > 1) {
        if (pos + size > text.size()) {
            *length = 1;
            return byte;
        }
        for (std::size_t i = 1; i < size; ++i) {
            const auto cont = static_cast<unsigned char>(text[pos + i]);
            if ((cont & 0xC0) != 0x80) {
                *length = 1;
                return byte;
            }
            cp = (cp << 6) | (cont & 0x3F);
        }
    }
    *length = size;
    return cp;
}

// The Unicode White_Space code points, matching QChar::isSpace.
inline bool isScriptSpace(std::uint32_t cp) noexcept {
    return (cp >= 0x0009 && cp <= 0x000D) || cp == 0x0020 || cp == 0x0085 || cp == 0x00A0 || cp == 0x1680
        || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F
        || cp == 0x3000;
}

// QString::trimmed(): both ends trimmed of Unicode whitespace.
inline std::string_view trimScriptWhitespace(std::string_view text) noexcept {
    while (!text.empty()) {
        std::size_t len = 0;
        const std::uint32_t cp = decodeUtf8At(text, 0, &len);
        if (!isScriptSpace(cp)) {
            break;
        }
        text.remove_prefix(len);
    }
    while (!text.empty()) {
        // Find the start of the last code point.
        std::size_t pos = text.size() - 1;
        while (pos > 0) {
            const auto byte = static_cast<unsigned char>(text[pos]);
            if ((byte & 0xC0) != 0x80) {
                break;
            }
            --pos;
        }
        std::size_t len = 0;
        const std::uint32_t cp = decodeUtf8At(text, pos, &len);
        if (!isScriptSpace(cp)) {
            break;
        }
        text.remove_suffix(text.size() - pos);
    }
    return text;
}

inline bool isScriptWhitespaceAt(std::string_view text, std::size_t pos, std::size_t* length) noexcept {
    if (pos >= text.size()) {
        *length = 0;
        return false;
    }
    const std::uint32_t cp = decodeUtf8At(text, pos, length);
    return isScriptSpace(cp);
}

// QRegularExpression `\s`: ASCII whitespace plus U+FEFF (not the Unicode
// space separators that QString::trimmed removes).
inline bool isRegexSpace(std::uint32_t cp) noexcept {
    return (cp >= 0x0009 && cp <= 0x000D) || cp == 0x0020 || cp == 0xFEFF;
}

inline bool isRegexWhitespaceAt(std::string_view text, std::size_t pos, std::size_t* length) noexcept {
    if (pos >= text.size()) {
        *length = 0;
        return false;
    }
    const std::uint32_t cp = decodeUtf8At(text, pos, length);
    return isRegexSpace(cp);
}

// Splits on every `sep`, keeping empty parts (QString::split default).
inline std::vector<std::string> splitKeepEmpty(std::string_view text, char sep) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t found = text.find(sep, start);
        if (found == std::string_view::npos) {
            parts.emplace_back(text.substr(start));
            break;
        }
        parts.emplace_back(text.substr(start, found - start));
        start = found + 1;
    }
    return parts;
}

// Strict UTF-8 validity: rejects overlong forms, surrogates, NUL and values
// above U+10FFFF. Text files and script documents must be valid before use.
inline bool isValidUtf8(std::string_view text) noexcept {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto lead = static_cast<unsigned char>(text[pos]);
        if (lead < 0x80U) {
            if (lead == 0U) return false;
            ++pos;
            continue;
        }
        std::size_t length = 0;
        std::uint32_t cp = 0;
        if ((lead & 0xE0U) == 0xC0U) { length = 2; cp = lead & 0x1FU; if (cp < 2U) return false; }
        else if ((lead & 0xF0U) == 0xE0U) { length = 3; cp = lead & 0x0FU; }
        else if ((lead & 0xF8U) == 0xF0U) { length = 4; cp = lead & 0x07U; if (cp > 4U) return false; }
        else return false;
        if (pos + length > text.size()) return false;
        for (std::size_t i = 1; i < length; ++i) {
            const auto next = static_cast<unsigned char>(text[pos + i]);
            if ((next & 0xC0U) != 0x80U) return false;
            cp = (cp << 6U) | (next & 0x3FU);
        }
        if (length == 3 && cp < 0x800U) return false;
        if (length == 4 && (cp < 0x10000U || cp > 0x10FFFFU)) return false;
        if (cp >= 0xD800U && cp <= 0xDFFFU) return false;
        if (cp == 0U) return false;
        pos += length;
    }
    return true;
}

inline int countNewlines(std::string_view text) noexcept {
    int count = 0;
    for (const char c : text) {
        if (c == '\n') {
            ++count;
        }
    }
    return count;
}

inline void replaceAll(std::string& text, std::string_view from, std::string_view to) {
    if (from.empty()) {
        return;
    }
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
}

// Engine strings are UTF-8. std::filesystem::path(std::string) uses the ANSI
// code page on Windows, so build paths through u8path.
inline std::filesystem::path pathFromUtf8(std::string_view utf8) {
    return std::filesystem::u8path(utf8.begin(), utf8.end());
}

// Opens a file for writing, or returns null. On Windows a std::ofstream handle
// is inherited by every process another thread starts meanwhile, for example
// clangd. That process then keeps the file open for writing after it is closed
// here, and MSVC fails to open it with C1083 "Permission denied".
inline std::FILE* openForWriting(const std::filesystem::path& path) {
#if defined(_WIN32)
    std::FILE* file = nullptr;
    return _wfopen_s(&file, path.c_str(), L"wbN") == 0 ? file : nullptr;
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

// The C library's number conversions follow LC_NUMERIC, and Qt applications
// set it from the environment (QCoreApplication calls setlocale on Unix).
// QString/QTextStream are locale-free, so translate the decimal point.
inline std::string cDecimalPoint() {
    const std::lconv* conv = std::localeconv();
    return conv && conv->decimal_point && conv->decimal_point[0] ? conv->decimal_point : ".";
}

// QString::toDouble() without the ok flag: a strict whole-string decimal
// (optional sign, `inf`/`nan` words case-insensitively), 0.0 when invalid,
// infinity on overflow.
inline double parseScriptDouble(std::string_view text) {
    const std::string_view trimmed = trimScriptWhitespace(text);
    if (trimmed.empty()) {
        return 0.0;
    }
    std::string lowered(trimmed);
    for (char& c : lowered) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    if (lowered == "inf" || lowered == "+inf") {
        return HUGE_VAL;
    }
    if (lowered == "-inf") {
        return -HUGE_VAL;
    }
    if (lowered == "nan") {
        return NAN;
    }
    // Validate the decimal grammar first so the conversion below matches
    // QString semantics (no trailing junk, no hex, '.' is the separator).
    std::size_t i = 0;
    if (i < trimmed.size() && (trimmed[i] == '+' || trimmed[i] == '-')) {
        ++i;
    }
    bool digits = false;
    while (i < trimmed.size() && trimmed[i] >= '0' && trimmed[i] <= '9') {
        ++i;
        digits = true;
    }
    if (i < trimmed.size() && trimmed[i] == '.') {
        ++i;
        while (i < trimmed.size() && trimmed[i] >= '0' && trimmed[i] <= '9') {
            ++i;
            digits = true;
        }
    }
    if (!digits) {
        return 0.0;
    }
    if (i < trimmed.size() && (trimmed[i] == 'e' || trimmed[i] == 'E')) {
        ++i;
        if (i < trimmed.size() && (trimmed[i] == '+' || trimmed[i] == '-')) {
            ++i;
        }
        bool expDigits = false;
        while (i < trimmed.size() && trimmed[i] >= '0' && trimmed[i] <= '9') {
            ++i;
            expDigits = true;
        }
        if (!expDigits) {
            return 0.0;
        }
    }
    if (i != trimmed.size()) {
        return 0.0;
    }
    std::string copy(trimmed);
    replaceAll(copy, ".", cDecimalPoint());
    return std::strtod(copy.c_str(), nullptr);
}

// Generated defaults must round-trip: formatting uses the smallest %g
// precision from 6 to 17 whose text parses back to the same double, so text
// that is already exact at 6 digits stays byte-identical to the QTextStream
// `%g` output. Negative zero prints as "0".
inline std::string formatScriptDouble(double value) {
    if (std::isnan(value)) {
        return "nan";
    }
    if (std::isinf(value)) {
        return value < 0.0 ? "-inf" : "inf";
    }
    if (value == 0.0) {
        return "0";
    }
    char buffer[64];
    std::string text;
    for (int precision = 6; precision <= 17; ++precision) {
        std::snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
        text = buffer;
        // Both conversions follow LC_NUMERIC, so the untranslated text is
        // the form that parses back under the current locale.
        if (std::strtod(text.c_str(), nullptr) == value) {
            break;
        }
    }
    replaceAll(text, cDecimalPoint(), ".");
    return text;
}

} // namespace builder::script::detail
