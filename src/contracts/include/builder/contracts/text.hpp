#pragma once

// Native document and edit contracts (std only, C++17).
// Offsets are UTF-8 byte offsets unless the type name says UTF-16; UTF-16
// units are the Qt/LSP view-side indices. Canonical in-memory line break is
// LF; CRLF is converted at the load/save boundary and kept as metadata.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace builder::contracts {

struct ByteRange {
    std::size_t start = 0;
    std::size_t end = 0;
    bool operator==(const ByteRange& o) const noexcept { return start == o.start && end == o.end; }
    bool operator!=(const ByteRange& o) const noexcept { return !(*this == o); }
};

struct Utf16Range {
    std::size_t start = 0;
    std::size_t end = 0;
    bool operator==(const Utf16Range& o) const noexcept { return start == o.start && end == o.end; }
    bool operator!=(const Utf16Range& o) const noexcept { return !(*this == o); }
};

struct DocumentId {
    std::uint64_t value = 0;
    bool operator==(const DocumentId& o) const noexcept { return value == o.value; }
    bool operator!=(const DocumentId& o) const noexcept { return value != o.value; }
};

struct DocumentIdHash {
    std::size_t operator()(const DocumentId& id) const noexcept { return std::hash<std::uint64_t>{}(id.value); }
};

// Every asynchronous result (diagnostics, tokens, completion, build) carries
// the document version it was computed for; consumers drop stale versions.
struct DocumentVersion {
    DocumentId id{};
    std::uint64_t revision = 0;
    bool operator==(const DocumentVersion& o) const noexcept { return id == o.id && revision == o.revision; }
    bool operator!=(const DocumentVersion& o) const noexcept { return !(*this == o); }
};

struct Selection {
    std::size_t anchor = 0;
    std::size_t cursor = 0;
    std::size_t start() const noexcept { return anchor <= cursor ? anchor : cursor; }
    std::size_t end() const noexcept { return anchor <= cursor ? cursor : anchor; }
    bool hasSelection() const noexcept { return anchor != cursor; }
    bool operator==(const Selection& o) const noexcept { return anchor == o.anchor && cursor == o.cursor; }
    bool operator!=(const Selection& o) const noexcept { return !(*this == o); }
};

struct Utf16Selection {
    std::size_t anchor = 0;
    std::size_t cursor = 0;
    bool operator==(const Utf16Selection& o) const noexcept { return anchor == o.anchor && cursor == o.cursor; }
};

// Revision-checked replacement; one undo step unless coalesced.
struct Edit {
    DocumentVersion expected{};
    ByteRange range{};
    std::string replacementUtf8;
    std::optional<Selection> selectionBefore;
    std::optional<Selection> selectionAfter;
    // A single-line pure insertion or deletion that directly continues the
    // previous coalescible edit joins its undo step (typing, Backspace runs).
    bool coalesce = false;
};

// Minimal change a presentation applies, in order, to mirror an outcome.
struct TextPatch {
    ByteRange replacedByteRange{};
    Utf16Range replacedUtf16Range{};
    std::string insertedUtf8;
    std::size_t insertedUtf16Length = 0;
};

struct EditOutcome {
    DocumentVersion version{};
    std::vector<TextPatch> patches;
    Selection selectionAfter{};
    Utf16Selection utf16SelectionAfter{};
    bool changed = false;
};

} // namespace builder::contracts
