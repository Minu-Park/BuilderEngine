#pragma once

#include "builder/contracts/result.hpp"
#include "builder/contracts/text.hpp"
#include "builder/engine/utf.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace builder::engine {

using contracts::DocumentId;
using contracts::DocumentIdHash;
using contracts::DocumentVersion;
using contracts::Edit;
using contracts::EditError;
using contracts::EditErrorCode;
using contracts::EditOutcome;
using contracts::Selection;
using contracts::TextPatch;
using contracts::Utf16Selection;
template <typename T> using Result = contracts::Result<T>;

struct DocumentSnapshot {
    DocumentVersion version{};
    std::string textUtf8;
    size_t lineCount = 1;
    size_t utf16Length = 0;
};

struct LineInfo {
    size_t byteStart = 0;
    size_t byteEnd = 0;        // Exclusive end of line content (before line break)
    size_t breakByteLen = 0;   // 0, 1 (\n), or 2 (\r\n)
    size_t utf16Start = 0;
    size_t utf16End = 0;       // Exclusive end of line content in UTF-16 units
};

// Declared kind of an identifier for member-access correction.
enum class MemberAccessKind : uint8_t { Unknown, Value, Pointer };

// Resolves `identifier` in `text` as seen at byte `offset` (where the access
// operator is typed). Unknown disables correction. Language knowledge (which
// types qualify, how declarations look) lives in the resolver, not here.
using MemberAccessResolver =
    std::function<MemberAccessKind(std::string_view text, std::string_view identifier, size_t offset)>;

class Document {
public:
    static constexpr size_t kIndentWidth = 4;

    Document(DocumentId id, std::string initialUtf8 = {});

    DocumentId id() const noexcept { return id_; }
    uint64_t revision() const noexcept { return revision_; }
    DocumentVersion version() const noexcept { return DocumentVersion{id_, revision_}; }

    std::string_view textView() const noexcept { return text_; }
    DocumentSnapshot snapshot() const;

    size_t byteLength() const noexcept { return text_.size(); }
    size_t utf16Length() const noexcept { return utf16Length_; }
    size_t lineCount() const noexcept { return lines_.size(); }
    LineInfo lineInfo(size_t lineIndex) const;
    std::string_view lineTextView(size_t lineIndex) const;
    size_t lineForByteOffset(size_t byteOffset) const noexcept;
    size_t lineForUtf16Offset(size_t utf16Offset) const noexcept;

    // Indexed O(log L + lineLength) offset conversions matching utf.hpp semantics.
    size_t byteToUtf16(size_t byteOffset) const noexcept;
    size_t utf16ToByte(size_t utf16Offset) const noexcept;
    Utf16Selection byteSelectionToUtf16(Selection sel) const noexcept;
    Selection utf16SelectionToByte(Utf16Selection sel) const noexcept;

    // Revision-checked low-level edit (one undo step).
    Result<EditOutcome> edit(const Edit& request);

    // Native editing commands (each commits as one atomic undo step).
    Result<EditOutcome> cmdTab(DocumentVersion expected, Selection selection);
    Result<EditOutcome> cmdShiftTab(DocumentVersion expected, Selection selection);
    Result<EditOutcome> cmdEnter(DocumentVersion expected, Selection selection);
    // If cursor is at end of an indentation-only line with removable indent,
    // dedents one level and inserts '}' in one undo step; otherwise inserts '}'.
    Result<EditOutcome> cmdClosingBrace(DocumentVersion expected, Selection selection, bool* didDedent = nullptr);
    // Types '.' or '>' with member-access correction (#1059). For a caret
    // right after a plain identifier (not itself after '.', '->' or '::'):
    //   '.' when the resolver says Pointer inserts "->";
    //   '>' completing "->" when the resolver says Value replaces the '-'
    //   with '.'.
    // Every other case (selection, Unknown, member chains, other characters)
    // inserts `typed` as ordinary coalescible typing. A correction is its own
    // undo step. `corrected` reports whether a correction happened.
    Result<EditOutcome> cmdMemberAccess(DocumentVersion expected, Selection selection, char typed,
                                        const MemberAccessResolver& resolve, bool* corrected = nullptr);
    // Replaces [replaceRange) with completion text as one undo step.
    Result<EditOutcome> cmdCommitCompletion(DocumentVersion expected,
                                            ByteRange replaceRange,
                                            std::string_view insertUtf8,
                                            Selection selectionBefore);

    // Single native undo/redo authority.
    bool canUndo() const noexcept { return !undoStack_.empty(); }
    bool canRedo() const noexcept { return !redoStack_.empty(); }
    size_t undoDepth() const noexcept { return undoStack_.size(); }
    size_t redoDepth() const noexcept { return redoStack_.size(); }
    Result<EditOutcome> undo(DocumentVersion expected);
    Result<EditOutcome> redo(DocumentVersion expected);

    // Preferred line break inferred from content ("\r\n" if CRLF present, else "\n").
    std::string_view defaultLineBreak() const noexcept;

    // Multi-line block comment entry state per line (maintained incrementally for tokenizer).
    bool lineStartsInBlockComment(size_t lineIndex) const noexcept;

private:
    struct LineEntry {
        size_t byteStart = 0;
        size_t utf16Start = 0;
        size_t breakByteLen = 0;
    };

    struct AtomicChange {
        size_t startByte = 0;
        std::string removedUtf8;
        std::string insertedUtf8;
    };

    struct UndoTransaction {
        std::vector<AtomicChange> changes;
        Selection selectionBefore{};
        Selection selectionAfter{};
        bool coalescible = false;
        uint64_t revisionAfter = 0;
    };
    bool tryCoalesce(const Edit& request, Selection selAfter, EditOutcome& outcome);

    Result<EditOutcome> checkVersion(DocumentVersion expected) const;
    TextPatch applyAtomicChange(size_t startByte, size_t endByte, std::string_view replacement,
                                AtomicChange* recorded);
    void rebuildLineIndex();
    void updateLineIndexAfterPatch(size_t startByte, size_t removedLen,
                                   size_t removedUtf16, std::string_view insertedUtf8,
                                   size_t insertedUtf16, bool mayChangeLines);
    void rebuildBlockCommentStatesFrom(size_t startLine);
    static bool computeLineEndBlockCommentState(std::string_view lineText, bool startsInComment) noexcept;

    DocumentId id_{};
    uint64_t revision_ = 0;
    std::string text_;
    size_t utf16Length_ = 0;
    std::vector<LineEntry> lines_;
    std::vector<uint8_t> lineStartsInBlockComment_;
    std::vector<UndoTransaction> undoStack_;
    std::vector<UndoTransaction> redoStack_;
};

class Workspace {
public:
    DocumentId createDocument(std::string initialUtf8 = {});
    Document* findDocument(DocumentId id) noexcept;
    const Document* findDocument(DocumentId id) const noexcept;
    bool removeDocument(DocumentId id);

private:
    uint64_t nextId_ = 1;
    std::unordered_map<DocumentId, std::unique_ptr<Document>, DocumentIdHash> documents_;
};

} // namespace builder::engine
