#pragma once

// One validated script output destination. Qt-free port of the Playground
// `src/Script/ScriptOutputDestination.h`: names are UTF-8 `std::string`
// instead of QString, with the same validity rules. The name length bound
// counts UTF-16 code units (the QString length Playground counted), plus
// the same 65536-byte wire bound the runtime enforces on ABI names.
//
// The UTF-8 helpers below are header-local so this header (and therefore
// the runtime) stays self-contained: `BuilderEngine::Runtime` links only
// Contracts, Threads and the platform loader, never the document core
// that owns `builder/engine/utf.hpp`. The counting and trimming rules
// mirror those helpers plus strict validation (see `docs/provenance.md`
// for the recorded deviations).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace builder::script {

namespace detail {

// One decoded UTF-8 code point. `valid` is false for an invalid or
// overlong sequence, a surrogate, NUL, or a value above U+10FFFF; invalid
// bytes decode as a single non-space unit so scanning always progresses.
struct Utf8Decoded {
    char32_t codePoint = 0;
    std::size_t length = 1;
    bool valid = false;
};

[[nodiscard]] inline Utf8Decoded decodeUtf8(std::string_view text, std::size_t pos) noexcept {
    const auto lead = static_cast<unsigned char>(text[pos]);
    if (lead < 0x80U) {
        return Utf8Decoded{lead, 1U, lead != 0U};
    }
    std::size_t continuation = 0U;
    std::uint32_t codePoint = 0U;
    if ((lead & 0xE0U) == 0xC0U) {
        continuation = 1U;
        codePoint = lead & 0x1FU;
        if (codePoint < 2U) return Utf8Decoded{0U, 1U, false};
    } else if ((lead & 0xF0U) == 0xE0U) {
        continuation = 2U;
        codePoint = lead & 0x0FU;
    } else if ((lead & 0xF8U) == 0xF0U) {
        continuation = 3U;
        codePoint = lead & 0x07U;
        if (codePoint > 4U) return Utf8Decoded{0U, 1U, false};
    } else {
        return Utf8Decoded{0U, 1U, false};
    }
    if (pos + continuation >= text.size()) return Utf8Decoded{0U, 1U, false};
    for (std::size_t offset = 1U; offset <= continuation; ++offset) {
        const auto next = static_cast<unsigned char>(text[pos + offset]);
        if ((next & 0xC0U) != 0x80U) return Utf8Decoded{0U, 1U, false};
        codePoint = (codePoint << 6U) | (next & 0x3FU);
    }
    if (continuation == 2U && codePoint < 0x800U) return Utf8Decoded{0U, 1U, false};
    if (continuation == 3U && (codePoint < 0x10000U || codePoint > 0x10FFFFU)) {
        return Utf8Decoded{0U, 1U, false};
    }
    if (codePoint >= 0xD800U && codePoint <= 0xDFFFU) return Utf8Decoded{0U, 1U, false};
    if (codePoint == 0U) return Utf8Decoded{0U, 1U, false};
    return Utf8Decoded{codePoint, continuation + 1U, true};
}

// Strict UTF-8 validity, matching the runtime's ABI name check.
[[nodiscard]] inline bool isValidUtf8(std::string_view text) noexcept {
    std::size_t pos = 0U;
    while (pos < text.size()) {
        const Utf8Decoded decoded = decodeUtf8(text, pos);
        if (!decoded.valid) return false;
        pos += decoded.length;
    }
    return true;
}

// UTF-16 code unit count of a (valid) UTF-8 string: supplementary-plane
// code points count two units, everything else one. Invalid bytes count
// one unit each; callers validate first when that matters.
[[nodiscard]] inline std::size_t utf16Length(std::string_view text) noexcept {
    std::size_t units = 0U;
    std::size_t pos = 0U;
    while (pos < text.size()) {
        const Utf8Decoded decoded = decodeUtf8(text, pos);
        units += (decoded.valid && decoded.codePoint >= 0x10000U) ? 2U : 1U;
        pos += decoded.valid ? decoded.length : 1U;
    }
    return units;
}

// Unicode whitespace as QString::trimmed() defines it (QChar::isSpace).
[[nodiscard]] inline bool isSpaceCodePoint(char32_t codePoint) noexcept {
    return (codePoint >= 0x09U && codePoint <= 0x0DU) || codePoint == 0x20U
        || codePoint == 0x85U || codePoint == 0xA0U || codePoint == 0x1680U
        || (codePoint >= 0x2000U && codePoint <= 0x200AU) || codePoint == 0x2028U
        || codePoint == 0x2029U || codePoint == 0x202FU || codePoint == 0x205FU
        || codePoint == 0x3000U;
}

// The trimmed substring: leading and trailing space code points removed.
[[nodiscard]] inline std::string_view trimUtf8(std::string_view text) noexcept {
    std::size_t first = 0U;
    while (first < text.size()) {
        const Utf8Decoded decoded = decodeUtf8(text, first);
        if (!decoded.valid || !isSpaceCodePoint(decoded.codePoint)) break;
        first += decoded.length;
    }
    std::size_t lastEnd = first;
    std::size_t pos = first;
    while (pos < text.size()) {
        const Utf8Decoded decoded = decodeUtf8(text, pos);
        const std::size_t step = decoded.valid ? decoded.length : 1U;
        if (!decoded.valid || !isSpaceCodePoint(decoded.codePoint)) {
            lastEnd = pos + step;
        }
        pos += step;
    }
    return text.substr(first, lastEnd - first);
}

// ASCII/Latin-1 case-insensitive equality with "Original" (the reserved
// internal tab name). Non-ASCII code points whose simple case folding
// lands on an ASCII letter of "original" do not exist (foldings stay in
// their own blocks), so folding ASCII plus Latin-1 capitals is exact for
// this one reserved word.
[[nodiscard]] inline bool equalsOriginalCaseInsensitive(std::string_view text) noexcept {
    const char* const target = "original";
    std::size_t index = 0U;
    std::size_t pos = 0U;
    const auto fold = [](char32_t codePoint) noexcept -> char32_t {
        if (codePoint >= U'A' && codePoint <= U'Z') return codePoint + (U'a' - U'A');
        if (codePoint >= 0xC0U && codePoint <= 0xDEU && codePoint != 0xD7U) {
            return codePoint + 0x20U;
        }
        return codePoint;
    };
    while (pos < text.size()) {
        const Utf8Decoded decoded = decodeUtf8(text, pos);
        if (!decoded.valid || index >= 8U) return false;
        if (fold(decoded.codePoint) != static_cast<char32_t>(target[index])) return false;
        ++index;
        pos += decoded.length;
    }
    return index == 8U;
}

} // namespace detail

/** @brief Typed script output destination kind. */
enum class OutputKind : std::uint8_t
{
    AnonymousTab = 1,
    NamedTab = 2,
    WindowNamed = 3
};

/** @brief Existing wire bound for one output name, in UTF-8 bytes. */
inline constexpr std::size_t kOutputNameMaxBytes = 65536U;

/** @brief Destination name bound after trimming, in UTF-16 code units. */
inline constexpr std::size_t kOutputNameMaxLength = 128U;

/**
 * @brief One validated script output destination.
 *
 * Anonymous destinations carry a 1-based ordinal assigned by the invocation
 * collector and no name. Named destinations carry a trimmed, nonempty,
 * case-sensitive, valid UTF-8 name of at most kOutputNameMaxLength UTF-16
 * code units and ordinal zero. The internal tab name `Original`
 * (case-insensitive) is reserved and cannot be constructed.
 */
struct OutputDestination final
{
    OutputKind kind = OutputKind::AnonymousTab;
    std::uint32_t ordinal = 0;
    std::string name;

    [[nodiscard]] static std::optional<OutputDestination> anonymousTab(std::uint32_t value) noexcept
    {
        if (value == 0U) return std::nullopt;
        return OutputDestination{OutputKind::AnonymousTab, value, {}};
    }

    [[nodiscard]] static std::optional<OutputDestination> namedTab(std::string name)
    {
        return named(OutputKind::NamedTab, std::move(name));
    }

    [[nodiscard]] static std::optional<OutputDestination> windowNamed(std::string name)
    {
        return named(OutputKind::WindowNamed, std::move(name));
    }

    /** @return True when this value is a complete final destination. */
    [[nodiscard]] bool isValid() const
    {
        switch (kind) {
        case OutputKind::AnonymousTab:
            return ordinal > 0U && name.empty();
        case OutputKind::NamedTab:
        case OutputKind::WindowNamed:
            return ordinal == 0U && isValidNameShape(name, kind);
        }
        return false;
    }

    /** @return True when this is the unassigned anonymous form a generated callback emits. */
    [[nodiscard]] bool isUnassignedAnonymous() const noexcept
    {
        return kind == OutputKind::AnonymousTab && ordinal == 0U && name.empty();
    }

    /** @return Provisional display label; identity stays separate from the label. */
    [[nodiscard]] std::string displayLabel() const
    {
        switch (kind) {
        case OutputKind::AnonymousTab:
            return "Output " + std::to_string(ordinal);
        case OutputKind::NamedTab:
        case OutputKind::WindowNamed:
            return name;
        }
        return {};
    }

    friend bool operator==(const OutputDestination& left, const OutputDestination& right) noexcept
    {
        return left.kind == right.kind && left.ordinal == right.ordinal && left.name == right.name;
    }
    friend bool operator!=(const OutputDestination& left, const OutputDestination& right) noexcept
    {
        return !(left == right);
    }

private:
    [[nodiscard]] static bool isValidNameShape(const std::string& value, OutputKind valueKind)
    {
        if (value.empty()) return false;
        if (!detail::isValidUtf8(value)) return false;
        if (detail::utf16Length(value) > kOutputNameMaxLength) return false;
        if (detail::trimUtf8(value) != std::string_view(value)) return false;
        return valueKind != OutputKind::NamedTab
            || !detail::equalsOriginalCaseInsensitive(value);
    }

    [[nodiscard]] static std::optional<OutputDestination> named(OutputKind valueKind, std::string value)
    {
        const std::string_view trimmed = detail::trimUtf8(value);
        if (!isValidNameShape(std::string(trimmed), valueKind)) return std::nullopt;
        return OutputDestination{valueKind, 0U, std::string(trimmed)};
    }
};

} // namespace builder::script

namespace std {

template <>
struct hash<builder::script::OutputDestination> {
    [[nodiscard]] std::size_t operator()(const builder::script::OutputDestination& destination) const noexcept
    {
        std::size_t seed = std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(destination.kind));
        const auto combine = [&seed](std::size_t value) {
            seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U);
        };
        combine(std::hash<std::uint32_t>{}(destination.ordinal));
        combine(std::hash<std::string>{}(destination.name));
        return seed;
    }
};

} // namespace std
