#include "builder/engine/utf.hpp"

#include <algorithm>

namespace builder::engine {

size_t utf8SequenceLength(unsigned char leadByte) noexcept {
    if ((leadByte & 0x80u) == 0u) {
        return 1;
    }
    if ((leadByte & 0xE0u) == 0xC0u) {
        return 2;
    }
    if ((leadByte & 0xF0u) == 0xE0u) {
        return 3;
    }
    if ((leadByte & 0xF8u) == 0xF0u) {
        return 4;
    }
    return 1;
}

size_t utf16UnitsForUtf8Sequence(size_t byteLen) noexcept {
    return byteLen == 4 ? 2 : 1;
}

size_t utf8ToUtf16Length(std::string_view utf8) noexcept {
    size_t utf16Len = 0;
    size_t i = 0;
    const size_t n = utf8.size();
    while (i < n) {
        const size_t seqLen = std::min(utf8SequenceLength(static_cast<unsigned char>(utf8[i])), n - i);
        utf16Len += utf16UnitsForUtf8Sequence(seqLen);
        i += seqLen;
    }
    return utf16Len;
}

size_t utf8ByteToUtf16Index(std::string_view utf8, size_t byteOffset) noexcept {
    const size_t target = std::min(byteOffset, utf8.size());
    size_t utf16 = 0;
    size_t i = 0;
    const size_t n = utf8.size();
    while (i < target && i < n) {
        const size_t seqLen = std::min(utf8SequenceLength(static_cast<unsigned char>(utf8[i])), n - i);
        if (i + seqLen > target) {
            break;
        }
        utf16 += utf16UnitsForUtf8Sequence(seqLen);
        i += seqLen;
    }
    return utf16;
}

size_t utf16IndexToUtf8Byte(std::string_view utf8, size_t utf16Index) noexcept {
    size_t utf16 = 0;
    size_t i = 0;
    const size_t n = utf8.size();
    while (i < n && utf16 < utf16Index) {
        const size_t seqLen = std::min(utf8SequenceLength(static_cast<unsigned char>(utf8[i])), n - i);
        const size_t units = utf16UnitsForUtf8Sequence(seqLen);
        if (utf16 + units > utf16Index) {
            // Index points at the low surrogate of a 4-byte UTF-8 sequence; snap to codepoint start.
            return i;
        }
        utf16 += units;
        i += seqLen;
    }
    return i;
}

Utf16Range utf8RangeToUtf16Range(std::string_view utf8, ByteRange range) noexcept {
    const size_t start = utf8ByteToUtf16Index(utf8, range.start);
    const size_t end = utf8ByteToUtf16Index(utf8, std::max(range.start, range.end));
    return Utf16Range{start, end};
}

ByteRange utf16RangeToUtf8Range(std::string_view utf8, Utf16Range range) noexcept {
    const size_t start = utf16IndexToUtf8Byte(utf8, range.start);
    const size_t end = utf16IndexToUtf8Byte(utf8, std::max(range.start, range.end));
    return ByteRange{start, end};
}

} // namespace builder::engine
