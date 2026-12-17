#pragma once

#include "builder/contracts/text.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace builder::engine {

// Explicit UTF-8 byte offset <-> UTF-16 code unit index conversion utilities.
// Handles ASCII, multi-byte BMP codepoints, combining marks, CRLF, and
// 4-byte supplementary plane codepoints (UTF-16 surrogate pairs).

using contracts::ByteRange;
using contracts::Utf16Range;

// Returns the length in bytes of the UTF-8 sequence starting at `leadByte` (1..4).
// Invalid lead bytes return 1 so iteration always makes forward progress.
size_t utf8SequenceLength(unsigned char leadByte) noexcept;

// Returns the number of UTF-16 code units needed to represent a UTF-8 sequence
// of `byteLen` bytes (2 for 4-byte supplementary codepoints, 1 otherwise).
size_t utf16UnitsForUtf8Sequence(size_t byteLen) noexcept;

// Total UTF-16 code unit length of a UTF-8 string.
size_t utf8ToUtf16Length(std::string_view utf8) noexcept;

// Converts a UTF-8 byte offset (clamped to `utf8.size()`, snapped down if in
// the middle of a multi-byte codepoint) to a UTF-16 code unit index.
size_t utf8ByteToUtf16Index(std::string_view utf8, size_t byteOffset) noexcept;

// Converts a UTF-16 code unit index (clamped to total UTF-16 length; if pointing
// at a low surrogate, snaps to the start of that supplementary codepoint's UTF-8 bytes)
// to a UTF-8 byte offset.
size_t utf16IndexToUtf8Byte(std::string_view utf8, size_t utf16Index) noexcept;

Utf16Range utf8RangeToUtf16Range(std::string_view utf8, ByteRange range) noexcept;
ByteRange utf16RangeToUtf8Range(std::string_view utf8, Utf16Range range) noexcept;

} // namespace builder::engine
