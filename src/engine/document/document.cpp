#include "builder/engine/document.hpp"

#include <algorithm>
#include <cassert>

namespace builder::engine {
namespace {

size_t leadingWhitespaceBytes(std::string_view line) noexcept {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
        ++i;
    }
    return i;
}

size_t visualColumn(std::string_view text) noexcept {
    size_t col = 0;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\t') {
            col += Document::kIndentWidth - (col % Document::kIndentWidth);
            ++i;
        } else {
            const size_t seqLen = std::min(utf8SequenceLength(static_cast<unsigned char>(text[i])), text.size() - i);
            ++col;
            i += seqLen;
        }
    }
    return col;
}

size_t indentationRemovalBytes(std::string_view line) noexcept {
    size_t bytes = 0;
    size_t cols = 0;
    while (bytes < line.size() && cols < Document::kIndentWidth) {
        if (line[bytes] == ' ') {
            ++cols;
            ++bytes;
        } else if (line[bytes] == '\t') {
            cols += Document::kIndentWidth - (cols % Document::kIndentWidth);
            ++bytes;
        } else {
            break;
        }
    }
    return bytes;
}

std::string_view trimAsciiWhitespace(std::string_view text) noexcept {
    size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r')) {
        ++start;
    }
    size_t end = text.size();
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        --end;
    }
    return text.substr(start, end - start);
}

std::string_view lifecycleCloserFor(std::string_view trimmedOpener) noexcept {
    if (trimmedOpener == "@init") {
        return "@endinit";
    }
    if (trimmedOpener == "@release") {
        return "@endrelease";
    }
    return {};
}

bool containsLineBreakChar(std::string_view s) noexcept {
    for (char c : s) {
        if (c == '\n' || c == '\r') {
            return true;
        }
    }
    return false;
}

} // namespace

Document::Document(DocumentId id, std::string initialUtf8)
    : id_(id)
    , revision_(1)
    , text_(std::move(initialUtf8)) {
    rebuildLineIndex();
    rebuildBlockCommentStatesFrom(0);
}

DocumentSnapshot Document::snapshot() const {
    return DocumentSnapshot{
        version(),
        text_,
        lines_.size(),
        utf16Length_,
    };
}

LineInfo Document::lineInfo(size_t lineIndex) const {
    assert(lineIndex < lines_.size());
    const LineEntry& entry = lines_[lineIndex];
    const size_t nextByteStart = (lineIndex + 1 < lines_.size()) ? lines_[lineIndex + 1].byteStart : text_.size();
    const size_t nextUtf16Start = (lineIndex + 1 < lines_.size()) ? lines_[lineIndex + 1].utf16Start : utf16Length_;
    const size_t byteEnd = nextByteStart - entry.breakByteLen;
    // Both '\n' (1 byte) and '\r\n' (2 bytes) have equal byte and UTF-16 lengths.
    const size_t utf16End = nextUtf16Start - entry.breakByteLen;
    return LineInfo{
        entry.byteStart,
        byteEnd,
        entry.breakByteLen,
        entry.utf16Start,
        utf16End,
    };
}

std::string_view Document::lineTextView(size_t lineIndex) const {
    const LineInfo info = lineInfo(lineIndex);
    return std::string_view(text_).substr(info.byteStart, info.byteEnd - info.byteStart);
}

size_t Document::lineForByteOffset(size_t byteOffset) const noexcept {
    if (lines_.empty()) {
        return 0;
    }
    const size_t clamped = std::min(byteOffset, text_.size());
    auto it = std::upper_bound(
        lines_.begin(), lines_.end(), clamped,
        [](size_t offset, const LineEntry& entry) { return offset < entry.byteStart; });
    if (it == lines_.begin()) {
        return 0;
    }
    return static_cast<size_t>(std::distance(lines_.begin(), it) - 1);
}

size_t Document::lineForUtf16Offset(size_t utf16Offset) const noexcept {
    if (lines_.empty()) {
        return 0;
    }
    const size_t clamped = std::min(utf16Offset, utf16Length_);
    auto it = std::upper_bound(
        lines_.begin(), lines_.end(), clamped,
        [](size_t offset, const LineEntry& entry) { return offset < entry.utf16Start; });
    if (it == lines_.begin()) {
        return 0;
    }
    return static_cast<size_t>(std::distance(lines_.begin(), it) - 1);
}

size_t Document::byteToUtf16(size_t byteOffset) const noexcept {
    if (byteOffset >= text_.size()) {
        return utf16Length_;
    }
    const size_t lineIdx = lineForByteOffset(byteOffset);
    const LineEntry& entry = lines_[lineIdx];
    const size_t nextByteStart = (lineIdx + 1 < lines_.size()) ? lines_[lineIdx + 1].byteStart : text_.size();
    const std::string_view slice(text_.data() + entry.byteStart, nextByteStart - entry.byteStart);
    return entry.utf16Start + utf8ByteToUtf16Index(slice, byteOffset - entry.byteStart);
}

size_t Document::utf16ToByte(size_t utf16Offset) const noexcept {
    if (utf16Offset >= utf16Length_) {
        return text_.size();
    }
    const size_t lineIdx = lineForUtf16Offset(utf16Offset);
    const LineEntry& entry = lines_[lineIdx];
    const size_t nextByteStart = (lineIdx + 1 < lines_.size()) ? lines_[lineIdx + 1].byteStart : text_.size();
    const std::string_view slice(text_.data() + entry.byteStart, nextByteStart - entry.byteStart);
    return entry.byteStart + utf16IndexToUtf8Byte(slice, utf16Offset - entry.utf16Start);
}

Utf16Selection Document::byteSelectionToUtf16(Selection sel) const noexcept {
    return Utf16Selection{byteToUtf16(sel.anchor), byteToUtf16(sel.cursor)};
}

Selection Document::utf16SelectionToByte(Utf16Selection sel) const noexcept {
    return Selection{utf16ToByte(sel.anchor), utf16ToByte(sel.cursor)};
}

std::string_view Document::defaultLineBreak() const noexcept {
    for (const LineEntry& entry : lines_) {
        if (entry.breakByteLen == 2) {
            return "\r\n";
        }
        if (entry.breakByteLen == 1) {
            return "\n";
        }
    }
    return "\n";
}

bool Document::lineStartsInBlockComment(size_t lineIndex) const noexcept {
    if (lineIndex >= lineStartsInBlockComment_.size()) {
        return false;
    }
    return lineStartsInBlockComment_[lineIndex] != 0;
}

Result<EditOutcome> Document::checkVersion(DocumentVersion expected) const {
    if (expected.id != id_) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::UnknownDocument,
            version(),
            "DocumentId mismatch",
        });
    }
    if (expected.revision != revision_) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::StaleRevision,
            version(),
            "Stale revision",
        });
    }
    return Result<EditOutcome>::ok(EditOutcome{});
}

void Document::rebuildLineIndex() {
    lines_.clear();
    lines_.push_back(LineEntry{0, 0, 0});
    size_t i = 0;
    size_t utf16 = 0;
    const size_t n = text_.size();
    while (i < n) {
        const unsigned char ch = static_cast<unsigned char>(text_[i]);
        if (ch == '\n') {
            lines_.back().breakByteLen = 1;
            ++i;
            ++utf16;
            lines_.push_back(LineEntry{i, utf16, 0});
        } else if (ch == '\r' && i + 1 < n && text_[i + 1] == '\n') {
            lines_.back().breakByteLen = 2;
            i += 2;
            utf16 += 2;
            lines_.push_back(LineEntry{i, utf16, 0});
        } else {
            const size_t seqLen = std::min(utf8SequenceLength(ch), n - i);
            utf16 += utf16UnitsForUtf8Sequence(seqLen);
            i += seqLen;
        }
    }
    utf16Length_ = utf16;
}

void Document::updateLineIndexAfterPatch(size_t startByte, size_t removedLen,
                                         size_t removedUtf16, std::string_view insertedUtf8,
                                         size_t insertedUtf16, bool mayChangeLines) {
    const ptrdiff_t deltaBytes = static_cast<ptrdiff_t>(insertedUtf8.size()) - static_cast<ptrdiff_t>(removedLen);
    const ptrdiff_t deltaUtf16 = static_cast<ptrdiff_t>(insertedUtf16) - static_cast<ptrdiff_t>(removedUtf16);
    utf16Length_ = static_cast<size_t>(static_cast<ptrdiff_t>(utf16Length_) + deltaUtf16);

    const size_t firstLine = lineForByteOffset(startByte);
    if (!mayChangeLines) {
        // Fast path: no CR/LF touched; only shift lines after `firstLine`.
        if (deltaBytes != 0 || deltaUtf16 != 0) {
            for (size_t i = firstLine + 1; i < lines_.size(); ++i) {
                lines_[i].byteStart = static_cast<size_t>(static_cast<ptrdiff_t>(lines_[i].byteStart) + deltaBytes);
                lines_[i].utf16Start = static_cast<size_t>(static_cast<ptrdiff_t>(lines_[i].utf16Start) + deltaUtf16);
            }
        }
        return;
    }

    // General path: rescan only from `scanStartLine` through the end of `oldLastLine`
    // (widening by 1 line on the left if startByte is at a line boundary where a preceding '\r'
    // could now pair with an inserted '\n', and by 1 line on the right if a trailing '\n'
    // could pair with an inserted '\r').
    size_t scanStartLine = firstLine;
    if (scanStartLine > 0 && lines_[scanStartLine].byteStart == startByte) {
        --scanStartLine;
    }

    // Find the first old line whose original start was strictly past `startByte + removedLen`.
    const size_t oldEndByte = startByte + removedLen;
    size_t afterOldLine = firstLine + 1;
    while (afterOldLine < lines_.size() && lines_[afterOldLine].byteStart <= oldEndByte) {
        ++afterOldLine;
    }
    // Include one extra line after oldEndByte if oldEndByte landed right before '\n'
    // or in case a trailing '\r' in insertedUtf8 merged with an existing '\n'.
    if (afterOldLine < lines_.size()) {
        ++afterOldLine;
    }

    const size_t regionByteStart = lines_[scanStartLine].byteStart;
    const size_t regionUtf16Start = lines_[scanStartLine].utf16Start;
    const size_t regionNewByteEnd = (afterOldLine < lines_.size())
        ? static_cast<size_t>(static_cast<ptrdiff_t>(lines_[afterOldLine].byteStart) + deltaBytes)
        : text_.size();

    std::vector<LineEntry> replacement;
    replacement.push_back(LineEntry{regionByteStart, regionUtf16Start, 0});

    size_t i = regionByteStart;
    size_t utf16 = regionUtf16Start;
    while (i < regionNewByteEnd) {
        const unsigned char ch = static_cast<unsigned char>(text_[i]);
        if (ch == '\n') {
            replacement.back().breakByteLen = 1;
            ++i;
            ++utf16;
            if (i < regionNewByteEnd || afterOldLine == lines_.size()) {
                replacement.push_back(LineEntry{i, utf16, 0});
            }
        } else if (ch == '\r' && i + 1 < text_.size() && text_[i + 1] == '\n' && i + 2 <= regionNewByteEnd) {
            replacement.back().breakByteLen = 2;
            i += 2;
            utf16 += 2;
            if (i < regionNewByteEnd || afterOldLine == lines_.size()) {
                replacement.push_back(LineEntry{i, utf16, 0});
            }
        } else {
            const size_t seqLen = std::min(utf8SequenceLength(ch), regionNewByteEnd - i);
            utf16 += utf16UnitsForUtf8Sequence(seqLen);
            i += seqLen;
        }
    }

    // Shift tail lines before splicing.
    if (deltaBytes != 0 || deltaUtf16 != 0) {
        for (size_t idx = afterOldLine; idx < lines_.size(); ++idx) {
            lines_[idx].byteStart = static_cast<size_t>(static_cast<ptrdiff_t>(lines_[idx].byteStart) + deltaBytes);
            lines_[idx].utf16Start = static_cast<size_t>(static_cast<ptrdiff_t>(lines_[idx].utf16Start) + deltaUtf16);
        }
    }

    const size_t oldCount = afterOldLine - scanStartLine;
    const size_t newCount = replacement.size();
    lines_.erase(lines_.begin() + static_cast<ptrdiff_t>(scanStartLine),
                 lines_.begin() + static_cast<ptrdiff_t>(afterOldLine));
    lines_.insert(lines_.begin() + static_cast<ptrdiff_t>(scanStartLine),
                  replacement.begin(), replacement.end());

    // Resize block comment state vector to match new line count; caller will recompute from scanStartLine.
    if (lineStartsInBlockComment_.size() >= afterOldLine) {
        if (newCount > oldCount) {
            lineStartsInBlockComment_.insert(
                lineStartsInBlockComment_.begin() + static_cast<ptrdiff_t>(scanStartLine),
                newCount - oldCount, 0);
        } else if (oldCount > newCount) {
            lineStartsInBlockComment_.erase(
                lineStartsInBlockComment_.begin() + static_cast<ptrdiff_t>(scanStartLine),
                lineStartsInBlockComment_.begin() + static_cast<ptrdiff_t>(scanStartLine + (oldCount - newCount)));
        }
    }
}

bool Document::computeLineEndBlockCommentState(std::string_view lineText, bool startsInComment) noexcept {
    bool inBlockComment = startsInComment;
    bool inString = false;
    bool inChar = false;
    const size_t n = lineText.size();
    size_t i = 0;
    while (i < n) {
        if (inBlockComment) {
            if (lineText[i] == '*' && i + 1 < n && lineText[i + 1] == '/') {
                inBlockComment = false;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (inString) {
            if (lineText[i] == '\\' && i + 1 < n) {
                i += 2;
            } else if (lineText[i] == '"') {
                inString = false;
                ++i;
            } else {
                ++i;
            }
            continue;
        }
        if (inChar) {
            if (lineText[i] == '\\' && i + 1 < n) {
                i += 2;
            } else if (lineText[i] == '\'') {
                inChar = false;
                ++i;
            } else {
                ++i;
            }
            continue;
        }
        if (lineText[i] == '/' && i + 1 < n && lineText[i + 1] == '/') {
            break; // Single-line comment ignores rest of line.
        }
        if (lineText[i] == '/' && i + 1 < n && lineText[i + 1] == '*') {
            inBlockComment = true;
            i += 2;
            continue;
        }
        if (lineText[i] == '"') {
            inString = true;
            ++i;
            continue;
        }
        if (lineText[i] == '\'') {
            inChar = true;
            ++i;
            continue;
        }
        ++i;
    }
    return inBlockComment;
}

void Document::rebuildBlockCommentStatesFrom(size_t startLine) {
    if (lineStartsInBlockComment_.size() != lines_.size()) {
        lineStartsInBlockComment_.assign(lines_.size(), 0);
        startLine = 0;
    }
    if (lines_.empty()) {
        return;
    }
    if (startLine == 0) {
        lineStartsInBlockComment_[0] = 0;
    }
    const bool fullScan = (startLine == 0);
    for (size_t line = startLine; line + 1 < lines_.size(); ++line) {
        const bool entryState = lineStartsInBlockComment_[line] != 0;
        const uint8_t nextState = computeLineEndBlockCommentState(lineTextView(line), entryState) ? 1 : 0;
        if (!fullScan && lineStartsInBlockComment_[line + 1] == nextState && line > startLine + 1) {
            break;
        }
        lineStartsInBlockComment_[line + 1] = nextState;
    }
}

TextPatch Document::applyAtomicChange(size_t startByte, size_t endByte, std::string_view replacement,
                                      AtomicChange* recorded) {
    assert(startByte <= endByte && endByte <= text_.size());
    const size_t startUtf16 = byteToUtf16(startByte);
    const size_t endUtf16 = byteToUtf16(endByte);
    const size_t removedLen = endByte - startByte;
    const size_t removedUtf16 = endUtf16 - startUtf16;
    const size_t insertedUtf16 = utf8ToUtf16Length(replacement);

    const std::string_view removedView(text_.data() + startByte, removedLen);
    const bool mayChangeLines = containsLineBreakChar(removedView) || containsLineBreakChar(replacement)
        || (startByte > 0 && text_[startByte - 1] == '\r')
        || (endByte < text_.size() && text_[endByte] == '\n');

    if (recorded != nullptr) {
        recorded->startByte = startByte;
        recorded->removedUtf8.assign(removedView.data(), removedView.size());
        recorded->insertedUtf8.assign(replacement.data(), replacement.size());
    }

    const size_t firstAffectedLine = lineForByteOffset(startByte);
    text_.replace(startByte, removedLen, replacement.data(), replacement.size());
    updateLineIndexAfterPatch(startByte, removedLen, removedUtf16, replacement, insertedUtf16, mayChangeLines);
    rebuildBlockCommentStatesFrom(firstAffectedLine > 0 ? firstAffectedLine - 1 : 0);

    return TextPatch{
        ByteRange{startByte, endByte},
        Utf16Range{startUtf16, endUtf16},
        std::string(replacement),
        insertedUtf16,
    };
}

Result<EditOutcome> Document::edit(const Edit& request) {
    if (auto check = checkVersion(request.expected); check.isErr()) {
        return check;
    }
    if (request.range.start > request.range.end || request.range.end > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Edit range out of bounds",
        });
    }

    const Selection selBefore = request.selectionBefore.value_or(Selection{request.range.start, request.range.end});
    const Selection selAfter = request.selectionAfter.value_or(
        Selection{request.range.start + request.replacementUtf8.size(),
                  request.range.start + request.replacementUtf8.size()});

    EditOutcome merged;
    if (tryCoalesce(request, selAfter, merged)) {
        return Result<EditOutcome>::ok(std::move(merged));
    }

    const bool singleLine = !containsLineBreakChar(request.replacementUtf8)
        && !containsLineBreakChar(std::string_view(text_).substr(request.range.start, request.range.end - request.range.start));
    const bool pureInsert = request.range.start == request.range.end && !request.replacementUtf8.empty();
    const bool pureDelete = request.range.start < request.range.end && request.replacementUtf8.empty();

    AtomicChange change;
    TextPatch patch = applyAtomicChange(request.range.start, request.range.end, request.replacementUtf8, &change);

    UndoTransaction tx;
    tx.changes.push_back(std::move(change));
    tx.selectionBefore = selBefore;
    tx.selectionAfter = selAfter;
    tx.coalescible = request.coalesce && singleLine && (pureInsert || pureDelete);
    tx.revisionAfter = revision_ + 1;
    undoStack_.push_back(std::move(tx));
    redoStack_.clear();
    ++revision_;

    EditOutcome outcome;
    outcome.version = version();
    outcome.patches.push_back(std::move(patch));
    outcome.selectionAfter = selAfter;
    outcome.utf16SelectionAfter = byteSelectionToUtf16(selAfter);
    outcome.changed = true;
    return Result<EditOutcome>::ok(std::move(outcome));
}

bool Document::tryCoalesce(const Edit& request, Selection selAfter, EditOutcome& outcome) {
    if (!request.coalesce || !redoStack_.empty() || undoStack_.empty()) {
        return false;
    }
    UndoTransaction& top = undoStack_.back();
    if (!top.coalescible || top.revisionAfter != revision_ || top.changes.size() != 1) {
        return false;
    }
    AtomicChange& last = top.changes.front();
    const std::string_view removed(text_.data() + request.range.start, request.range.end - request.range.start);
    if (containsLineBreakChar(removed) || containsLineBreakChar(request.replacementUtf8)) {
        return false;
    }
    const bool pureInsert = request.range.start == request.range.end && !request.replacementUtf8.empty();
    const bool pureDelete = request.range.start < request.range.end && request.replacementUtf8.empty();
    enum class Kind { None, Append, Backspace, ForwardDelete } kind = Kind::None;
    if (pureInsert && last.removedUtf8.empty() && !last.insertedUtf8.empty()
        && request.range.start == last.startByte + last.insertedUtf8.size()) {
        kind = Kind::Append;
    } else if (pureDelete && last.insertedUtf8.empty() && !last.removedUtf8.empty()
               && request.range.end == last.startByte) {
        kind = Kind::Backspace;
    } else if (pureDelete && last.insertedUtf8.empty() && !last.removedUtf8.empty()
               && request.range.start == last.startByte) {
        kind = Kind::ForwardDelete;
    }
    if (kind == Kind::None) {
        return false;
    }
    const std::string removedCopy(removed);
    TextPatch patch = applyAtomicChange(request.range.start, request.range.end, request.replacementUtf8, nullptr);
    switch (kind) {
    case Kind::Append: last.insertedUtf8 += request.replacementUtf8; break;
    case Kind::Backspace: last.removedUtf8.insert(0, removedCopy); last.startByte = request.range.start; break;
    case Kind::ForwardDelete: last.removedUtf8 += removedCopy; break;
    case Kind::None: break;
    }
    top.selectionAfter = selAfter;
    ++revision_;
    top.revisionAfter = revision_;
    outcome.version = version();
    outcome.patches.push_back(std::move(patch));
    outcome.selectionAfter = selAfter;
    outcome.utf16SelectionAfter = byteSelectionToUtf16(selAfter);
    outcome.changed = true;
    return true;
}

Result<EditOutcome> Document::cmdTab(DocumentVersion expected, Selection selection) {
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (selection.anchor > text_.size() || selection.cursor > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Selection out of bounds",
        });
    }

    if (!selection.hasSelection()) {
        const size_t pos = selection.cursor;
        const size_t lineIdx = lineForByteOffset(pos);
        const LineInfo info = lineInfo(lineIdx);
        const size_t colOffset = std::min(pos - info.byteStart, info.byteEnd - info.byteStart);
        const std::string_view beforeCursor(text_.data() + info.byteStart, colOffset);
        const size_t col = visualColumn(beforeCursor);
        const size_t spacesToNextStop = kIndentWidth - (col % kIndentWidth);
        const std::string spaces(spacesToNextStop, ' ');

        Edit req;
        req.expected = expected;
        req.range = ByteRange{pos, pos};
        req.replacementUtf8 = spaces;
        req.selectionBefore = selection;
        req.selectionAfter = Selection{pos + spacesToNextStop, pos + spacesToNextStop};
        return edit(req);
    }

    const size_t selStart = selection.start();
    const size_t selEnd = selection.end();
    const size_t firstLine = lineForByteOffset(selStart);
    size_t lastLine = lineForByteOffset(selEnd);
    if (lastLine > firstLine && selEnd == lines_[lastLine].byteStart) {
        --lastLine;
    }

    std::vector<size_t> insertPositions;
    insertPositions.reserve(lastLine - firstLine + 1);
    for (size_t line = firstLine; line <= lastLine; ++line) {
        insertPositions.push_back(lines_[line].byteStart);
    }

    const std::string indentStr(kIndentWidth, ' ');
    UndoTransaction tx;
    tx.selectionBefore = selection;
    EditOutcome outcome;
    outcome.patches.reserve(insertPositions.size());

    // Apply from bottom line to top line so earlier positions remain valid.
    for (auto it = insertPositions.crbegin(); it != insertPositions.crend(); ++it) {
        AtomicChange change;
        TextPatch patch = applyAtomicChange(*it, *it, indentStr, &change);
        tx.changes.push_back(std::move(change));
        outcome.patches.push_back(std::move(patch));
    }

    size_t newSelStart = selStart;
    size_t newSelEnd = selEnd;
    for (const size_t pos : insertPositions) {
        if (pos < selStart) {
            newSelStart += kIndentWidth;
        }
        if (pos <= selEnd) {
            newSelEnd += kIndentWidth;
        }
    }

    const Selection selAfter = (selection.anchor <= selection.cursor)
        ? Selection{newSelStart, newSelEnd}
        : Selection{newSelEnd, newSelStart};

    tx.selectionAfter = selAfter;
    undoStack_.push_back(std::move(tx));
    redoStack_.clear();
    ++revision_;

    outcome.version = version();
    outcome.selectionAfter = selAfter;
    outcome.utf16SelectionAfter = byteSelectionToUtf16(selAfter);
    outcome.changed = true;
    return Result<EditOutcome>::ok(std::move(outcome));
}

Result<EditOutcome> Document::cmdShiftTab(DocumentVersion expected, Selection selection) {
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (selection.anchor > text_.size() || selection.cursor > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Selection out of bounds",
        });
    }

    size_t firstLine = 0;
    size_t lastLine = 0;
    if (selection.hasSelection()) {
        firstLine = lineForByteOffset(selection.start());
        lastLine = lineForByteOffset(selection.end());
        if (lastLine > firstLine && selection.end() == lines_[lastLine].byteStart) {
            --lastLine;
        }
    } else {
        firstLine = lineForByteOffset(selection.cursor);
        lastLine = firstLine;
    }

    struct Removal {
        size_t pos = 0;
        size_t len = 0;
    };
    std::vector<Removal> removals;
    for (size_t line = firstLine; line <= lastLine; ++line) {
        const size_t remLen = indentationRemovalBytes(lineTextView(line));
        if (remLen > 0) {
            removals.push_back(Removal{lines_[line].byteStart, remLen});
        }
    }

    if (removals.empty()) {
        EditOutcome outcome;
        outcome.version = version();
        outcome.selectionAfter = selection;
        outcome.utf16SelectionAfter = byteSelectionToUtf16(selection);
        outcome.changed = false;
        return Result<EditOutcome>::ok(std::move(outcome));
    }

    auto mapPos = [&removals](size_t origPos) -> size_t {
        size_t mapped = origPos;
        for (const Removal& r : removals) {
            if (origPos <= r.pos) {
                continue;
            }
            mapped -= std::min(r.len, origPos - r.pos);
        }
        return mapped;
    };

    const Selection selAfter{mapPos(selection.anchor), mapPos(selection.cursor)};

    UndoTransaction tx;
    tx.selectionBefore = selection;
    tx.selectionAfter = selAfter;
    EditOutcome outcome;
    outcome.patches.reserve(removals.size());

    for (auto it = removals.crbegin(); it != removals.crend(); ++it) {
        AtomicChange change;
        TextPatch patch = applyAtomicChange(it->pos, it->pos + it->len, "", &change);
        tx.changes.push_back(std::move(change));
        outcome.patches.push_back(std::move(patch));
    }

    undoStack_.push_back(std::move(tx));
    redoStack_.clear();
    ++revision_;

    outcome.version = version();
    outcome.selectionAfter = selAfter;
    outcome.utf16SelectionAfter = byteSelectionToUtf16(selAfter);
    outcome.changed = true;
    return Result<EditOutcome>::ok(std::move(outcome));
}

Result<EditOutcome> Document::cmdEnter(DocumentVersion expected, Selection selection) {
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (selection.anchor > text_.size() || selection.cursor > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Selection out of bounds",
        });
    }

    const std::string lineBreak(defaultLineBreak());

    // 1. Check standalone lifecycle marker expansion (@init / @release) at end of line.
    if (!selection.hasSelection()) {
        const size_t pos = selection.cursor;
        const size_t lineIdx = lineForByteOffset(pos);
        const LineInfo info = lineInfo(lineIdx);
        const std::string_view lineText = lineTextView(lineIdx);
        const std::string_view trimmed = trimAsciiWhitespace(lineText);
        const std::string_view closer = lifecycleCloserFor(trimmed);
        if (!closer.empty() && pos == info.byteEnd) {
            const size_t wsLen = leadingWhitespaceBytes(lineText);
            const std::string baseIndent(lineText.substr(0, wsLen));

            bool hasCloser = false;
            for (size_t nextLine = lineIdx + 1; nextLine < lines_.size(); ++nextLine) {
                if (trimAsciiWhitespace(lineTextView(nextLine)) == closer) {
                    hasCloser = true;
                    break;
                }
            }

            std::string insertion = lineBreak + baseIndent;
            const size_t bodyPos = pos + insertion.size();
            if (!hasCloser) {
                insertion += lineBreak + baseIndent + std::string(closer);
            }

            Edit req;
            req.expected = expected;
            req.range = ByteRange{pos, pos};
            req.replacementUtf8 = std::move(insertion);
            req.selectionBefore = selection;
            req.selectionAfter = Selection{bodyPos, bodyPos};
            return edit(req);
        }
    }

    // 2. Normal Enter: inherit ONLY current logical line's leading whitespace (no brace indent).
    const size_t selStart = selection.start();
    const size_t selEnd = selection.end();
    const size_t lineIdx = lineForByteOffset(selStart);
    const LineInfo info = lineInfo(lineIdx);
    const std::string_view lineText = lineTextView(lineIdx);
    const size_t posInLine = std::min(selStart - info.byteStart, lineText.size());
    const size_t inheritedBytes = std::min(leadingWhitespaceBytes(lineText), posInLine);
    const size_t inheritedCols = visualColumn(lineText.substr(0, inheritedBytes));

    std::string insertion = lineBreak + std::string(inheritedCols, ' ');
    const size_t newCursor = selStart + insertion.size();

    Edit req;
    req.expected = expected;
    req.range = ByteRange{selStart, selEnd};
    req.replacementUtf8 = std::move(insertion);
    req.selectionBefore = selection;
    req.selectionAfter = Selection{newCursor, newCursor};
    return edit(req);
}

Result<EditOutcome> Document::cmdClosingBrace(DocumentVersion expected, Selection selection, bool* didDedent) {
    if (didDedent != nullptr) {
        *didDedent = false;
    }
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (selection.anchor > text_.size() || selection.cursor > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Selection out of bounds",
        });
    }

    if (!selection.hasSelection()) {
        const size_t pos = selection.cursor;
        const size_t lineIdx = lineForByteOffset(pos);
        const LineInfo info = lineInfo(lineIdx);
        const std::string_view lineText = lineTextView(lineIdx);
        if (pos == info.byteEnd && leadingWhitespaceBytes(lineText) == lineText.size()) {
            const size_t remLen = indentationRemovalBytes(lineText);
            if (remLen > 0) {
                if (didDedent != nullptr) {
                    *didDedent = true;
                }
                std::string replacement(lineText.substr(remLen));
                replacement.push_back('}');
                const size_t newCursor = info.byteStart + replacement.size();

                Edit req;
                req.expected = expected;
                req.range = ByteRange{info.byteStart, info.byteEnd};
                req.replacementUtf8 = std::move(replacement);
                req.selectionBefore = selection;
                req.selectionAfter = Selection{newCursor, newCursor};
                return edit(req);
            }
        }
    }

    const size_t selStart = selection.start();
    const size_t selEnd = selection.end();
    Edit req;
    req.expected = expected;
    req.range = ByteRange{selStart, selEnd};
    req.replacementUtf8 = "}";
    req.selectionBefore = selection;
    req.selectionAfter = Selection{selStart + 1, selStart + 1};
    return edit(req);
}

namespace {

bool isIdentifierByte(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Plain identifier ending at `end` in `text`, or empty. Identifiers that are
// themselves members or qualified names (after '.', '->' or '::') are
// rejected: their declared type is not visible to a declaration scan.
std::string_view identifierBefore(std::string_view text, size_t end) noexcept {
    size_t start = end;
    while (start > 0 && isIdentifierByte(text[start - 1])) --start;
    if (start == end || (text[start] >= '0' && text[start] <= '9')) return {};
    if (start > 0) {
        const char before = text[start - 1];
        if (before == '.' || before == ':' || (before == '>' && start > 1 && text[start - 2] == '-')) return {};
    }
    return text.substr(start, end - start);
}

} // namespace

Result<EditOutcome> Document::cmdMemberAccess(DocumentVersion expected, Selection selection, char typed,
                                              const MemberAccessResolver& resolve, bool* corrected) {
    if (corrected != nullptr) {
        *corrected = false;
    }
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (selection.anchor > text_.size() || selection.cursor > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Selection out of bounds",
        });
    }

    if (!selection.hasSelection() && resolve) {
        const size_t pos = selection.cursor;
        if (typed == '.') {
            const std::string_view name = identifierBefore(text_, pos);
            if (!name.empty() && resolve(text_, name, pos) == MemberAccessKind::Pointer) {
                if (corrected != nullptr) *corrected = true;
                Edit req;
                req.expected = expected;
                req.range = ByteRange{pos, pos};
                req.replacementUtf8 = "->";
                req.selectionBefore = selection;
                req.selectionAfter = Selection{pos + 2, pos + 2};
                return edit(req);
            }
        } else if (typed == '>' && pos > 0 && text_[pos - 1] == '-') {
            const std::string_view name = identifierBefore(text_, pos - 1);
            if (!name.empty() && resolve(text_, name, pos - 1) == MemberAccessKind::Value) {
                if (corrected != nullptr) *corrected = true;
                Edit req;
                req.expected = expected;
                req.range = ByteRange{pos - 1, pos};
                req.replacementUtf8 = ".";
                req.selectionBefore = selection;
                req.selectionAfter = Selection{pos, pos};
                return edit(req);
            }
        }
    }

    const size_t selStart = selection.start();
    const size_t selEnd = selection.end();
    Edit req;
    req.expected = expected;
    req.range = ByteRange{selStart, selEnd};
    req.replacementUtf8 = std::string(1, typed);
    req.selectionBefore = selection;
    req.selectionAfter = Selection{selStart + 1, selStart + 1};
    req.coalesce = true;
    return edit(req);
}

Result<EditOutcome> Document::cmdCommitCompletion(DocumentVersion expected,
                                                  ByteRange replaceRange,
                                                  std::string_view insertUtf8,
                                                  Selection selectionBefore) {
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (replaceRange.start > replaceRange.end || replaceRange.end > text_.size()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::InvalidRange,
            version(),
            "Completion replace range out of bounds",
        });
    }
    const size_t newCursor = replaceRange.start + insertUtf8.size();
    Edit req;
    req.expected = expected;
    req.range = replaceRange;
    req.replacementUtf8 = std::string(insertUtf8);
    req.selectionBefore = selectionBefore;
    req.selectionAfter = Selection{newCursor, newCursor};
    return edit(req);
}

Result<EditOutcome> Document::undo(DocumentVersion expected) {
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (undoStack_.empty()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::NothingToUndo,
            version(),
            "Undo stack is empty",
        });
    }

    UndoTransaction tx = std::move(undoStack_.back());
    undoStack_.pop_back();

    EditOutcome outcome;
    outcome.patches.reserve(tx.changes.size());

    // Inverse changes in reverse order of application.
    for (auto it = tx.changes.crbegin(); it != tx.changes.crend(); ++it) {
        TextPatch patch = applyAtomicChange(
            it->startByte,
            it->startByte + it->insertedUtf8.size(),
            it->removedUtf8,
            nullptr);
        outcome.patches.push_back(std::move(patch));
    }

    const Selection selAfter = tx.selectionBefore;
    redoStack_.push_back(std::move(tx));
    ++revision_;

    outcome.version = version();
    outcome.selectionAfter = selAfter;
    outcome.utf16SelectionAfter = byteSelectionToUtf16(selAfter);
    outcome.changed = true;
    return Result<EditOutcome>::ok(std::move(outcome));
}

Result<EditOutcome> Document::redo(DocumentVersion expected) {
    if (auto check = checkVersion(expected); check.isErr()) {
        return check;
    }
    if (redoStack_.empty()) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::NothingToRedo,
            version(),
            "Redo stack is empty",
        });
    }

    UndoTransaction tx = std::move(redoStack_.back());
    redoStack_.pop_back();

    EditOutcome outcome;
    outcome.patches.reserve(tx.changes.size());

    // Replay changes in original forward order.
    for (const AtomicChange& change : tx.changes) {
        TextPatch patch = applyAtomicChange(
            change.startByte,
            change.startByte + change.removedUtf8.size(),
            change.insertedUtf8,
            nullptr);
        outcome.patches.push_back(std::move(patch));
    }

    const Selection selAfter = tx.selectionAfter;
    undoStack_.push_back(std::move(tx));
    ++revision_;

    outcome.version = version();
    outcome.selectionAfter = selAfter;
    outcome.utf16SelectionAfter = byteSelectionToUtf16(selAfter);
    outcome.changed = true;
    return Result<EditOutcome>::ok(std::move(outcome));
}

DocumentId Workspace::createDocument(std::string initialUtf8) {
    const DocumentId id{nextId_++};
    documents_.emplace(id, std::make_unique<Document>(id, std::move(initialUtf8)));
    return id;
}

Document* Workspace::findDocument(DocumentId id) noexcept {
    auto it = documents_.find(id);
    return it != documents_.end() ? it->second.get() : nullptr;
}

const Document* Workspace::findDocument(DocumentId id) const noexcept {
    auto it = documents_.find(id);
    return it != documents_.end() ? it->second.get() : nullptr;
}

bool Workspace::removeDocument(DocumentId id) {
    return documents_.erase(id) > 0;
}

} // namespace builder::engine
