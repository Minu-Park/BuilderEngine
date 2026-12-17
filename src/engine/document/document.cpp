#include "builder/engine/document.hpp"

#include "case_mapping.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <utility>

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

bool endsWithByteView(std::string_view text, std::string_view suffix) noexcept {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

struct TextLineBounds {
    size_t start = 0;
    size_t contentEnd = 0; // Excludes a CRLF break's '\r'.
};

TextLineBounds findLineBounds(std::string_view text, size_t pos) noexcept {
    const size_t clamped = std::min(pos, text.size());
    size_t start = 0;
    for (size_t i = 0; i < clamped; ++i) {
        if (text[i] == '\n') {
            start = i + 1;
        }
    }
    size_t contentEnd = start;
    while (contentEnd < text.size() && text[contentEnd] != '\n') {
        ++contentEnd;
    }
    if (contentEnd > start && contentEnd < text.size() && text[contentEnd - 1] == '\r') {
        --contentEnd;
    }
    return TextLineBounds{start, contentEnd};
}

bool hasCloserAfterLine(std::string_view text, const TextLineBounds& line, std::string_view closer) {
    size_t pos = line.contentEnd;
    if (pos < text.size() && text[pos] == '\r') {
        ++pos;
    }
    if (pos < text.size() && text[pos] == '\n') {
        ++pos;
    }
    while (pos <= text.size()) {
        size_t segmentEnd = pos;
        while (segmentEnd < text.size() && text[segmentEnd] != '\n') {
            ++segmentEnd;
        }
        if (trimAsciiWhitespace(text.substr(pos, segmentEnd - pos)) == closer) {
            return true;
        }
        if (segmentEnd >= text.size()) {
            return false;
        }
        pos = segmentEnd + 1;
    }
    return false;
}

// Line-local working copy for the composite commands below. `work` holds the
// content of document lines [firstLine, lastLine] (without the last line's
// break), starting at document byte `base`. Commands rewrite only this
// window, so their cost is bounded by the touched lines, not the document
// (#1053 §7). Lines after the window are read through the document's line
// index only when a block-marker closer must be looked up (as the legacy
// editor did).
struct TextWindow {
    const Document* doc = nullptr;
    size_t base = 0;
    size_t originalLength = 0;
    size_t lastLine = 0;
    std::string work;

    bool closerFollowsWindow(std::string_view closer) const {
        for (size_t line = lastLine + 1; line < doc->lineCount(); ++line) {
            if (trimAsciiWhitespace(doc->lineTextView(line)) == closer) {
                return true;
            }
        }
        return false;
    }
};

TextWindow makeWindow(const Document& doc, size_t from, size_t to) {
    TextWindow window;
    window.doc = &doc;
    const size_t firstLine = doc.lineForByteOffset(std::min(from, to));
    window.lastLine = doc.lineForByteOffset(std::max(from, to));
    window.base = doc.lineInfo(firstLine).byteStart;
    const size_t end = doc.lineInfo(window.lastLine).byteEnd;
    window.originalLength = end - window.base;
    window.work.assign(doc.textView().substr(window.base, window.originalLength));
    return window;
}

// Legacy expandBlockMarker on the window: at the end of a standalone opener
// line, insert a body line, plus the closer when none follows yet.
bool expandMarkerInText(TextWindow& window, size_t& caret, std::string_view opener,
                        const EditingDialect& dialect, std::string_view lineBreak) {
    std::string& work = window.work;
    if (opener.empty()) {
        return false;
    }
    const std::string_view closer = dialect.closerFor(opener);
    if (closer.empty()) {
        return false;
    }
    const TextLineBounds bounds = findLineBounds(work, caret);
    if (caret != bounds.contentEnd) {
        return false;
    }
    const std::string_view lineText = std::string_view(work).substr(
        bounds.start, bounds.contentEnd - bounds.start);
    if (trimAsciiWhitespace(lineText) != opener) {
        return false;
    }
    const size_t wsLen = leadingWhitespaceBytes(lineText);
    const std::string baseIndent(lineText.substr(0, wsLen));
    std::string insertion;
    insertion += lineBreak;
    insertion += baseIndent;
    const size_t bodyPos = caret + insertion.size();
    if (!hasCloserAfterLine(work, bounds, closer) && !window.closerFollowsWindow(closer)) {
        insertion += lineBreak;
        insertion += baseIndent;
        insertion += closer;
    }
    work.insert(caret, insertion);
    caret = bodyPos;
    return true;
}

// Legacy moveDirectiveIntoComment on a simulated text. Returns true when a
// separator was inserted; the caret then lands after the directive's
// argument prefix when present, else at the line end.
bool moveDirectiveInText(TextWindow& window, size_t& caret, const EditingDialect& dialect) {
    std::string& work = window.work;
    const TextLineBounds bounds = findLineBounds(work, caret);
    const std::string_view line =
        std::string_view(work).substr(bounds.start, bounds.contentEnd - bounds.start);
    for (const CommentDirective& directive : dialect.commentDirectives) {
        if (directive.token.empty()) {
            continue;
        }
        const size_t index = line.find(directive.token);
        if (index == std::string_view::npos) {
            continue;
        }
        const std::string_view leftPart = line.substr(0, index);
        const std::string_view trimmedLeft = trimAsciiWhitespace(leftPart);
        if (endsWithByteView(trimmedLeft, "//")) {
            return false;
        }
        std::string_view argumentStem = directive.argumentPrefix;
        if (endsWithByteView(argumentStem, "(")) {
            argumentStem.remove_suffix(1);
        }
        const bool hasArgument =
            !argumentStem.empty() && line.find(argumentStem) != std::string_view::npos;
        const bool needsSemicolon = !trimmedLeft.empty()
            && trimmedLeft.back() != ';' && trimmedLeft.back() != '{' && trimmedLeft.back() != '}';
        std::string separator;
        if (needsSemicolon) {
            separator = "; // ";
        } else if (!leftPart.empty()) {
            const size_t lastStart = detail::previousCodePointStart(leftPart, leftPart.size());
            const char32_t lastCp = detail::decodeUtf8CodePoint(leftPart, lastStart).codePoint;
            separator = detail::isSpaceCodePoint(lastCp) ? "// " : " // ";
        } else {
            separator = "// ";
        }
        const size_t insertPos = bounds.start + index;
        work.insert(insertPos, separator);
        const TextLineBounds newBounds = findLineBounds(work, insertPos);
        const std::string_view newLine =
            std::string_view(work).substr(newBounds.start, newBounds.contentEnd - newBounds.start);
        const size_t argumentIndex = hasArgument ? newLine.find(directive.argumentPrefix)
                                                 : std::string_view::npos;
        if (argumentIndex != std::string_view::npos) {
            caret = newBounds.start + argumentIndex + directive.argumentPrefix.size();
        } else {
            caret = newBounds.contentEnd;
        }
        return true;
    }
    return false;
}

bool startsWithDirectiveToken(std::string_view text, const EditingDialect& dialect) noexcept {
    for (const CommentDirective& directive : dialect.commentDirectives) {
        if (!directive.token.empty() && text.size() >= directive.token.size()
            && text.substr(0, directive.token.size()) == directive.token) {
            return true;
        }
    }
    return false;
}

struct SingleReplacement {
    size_t start = 0;
    size_t end = 0;
    std::string replacement;
};

// The single contiguous range turning `original` into `modified`, aligned to
// code-point boundaries so the patch never splits a UTF-8 sequence.
SingleReplacement computeSingleReplacement(std::string_view original, std::string_view modified) {
    const auto isContinuation = [](char ch) {
        return (static_cast<unsigned char>(ch) & 0xC0u) == 0x80u;
    };
    size_t prefix = 0;
    const size_t minSize = std::min(original.size(), modified.size());
    while (prefix < minSize && original[prefix] == modified[prefix]) {
        ++prefix;
    }
    while (prefix > 0
           && ((prefix < original.size() && isContinuation(original[prefix]))
               || (prefix < modified.size() && isContinuation(modified[prefix])))) {
        --prefix;
    }
    size_t suffix = 0;
    const size_t maxSuffix = minSize - prefix;
    while (suffix < maxSuffix
           && original[original.size() - 1 - suffix] == modified[modified.size() - 1 - suffix]) {
        ++suffix;
    }
    while (suffix > 0) {
        const size_t originalStart = original.size() - suffix;
        const size_t modifiedStart = modified.size() - suffix;
        const bool badBoundary =
            (originalStart > 0 && originalStart < original.size()
             && isContinuation(original[originalStart]))
            || (modifiedStart > 0 && modifiedStart < modified.size()
                && isContinuation(modified[modifiedStart]));
        if (!badBoundary) {
            break;
        }
        --suffix;
    }
    SingleReplacement result;
    result.start = prefix;
    result.end = original.size() - suffix;
    result.replacement.assign(modified.substr(prefix, modified.size() - prefix - suffix));
    return result;
}

// The single edit turning the window's original text into its rewritten
// text, in document coordinates.
Edit windowEdit(const TextWindow& window, DocumentVersion expected, Selection before, size_t caret) {
    const std::string_view original =
        window.doc->textView().substr(window.base, window.originalLength);
    const SingleReplacement replacement = computeSingleReplacement(original, window.work);
    Edit req;
    req.expected = expected;
    req.range = ByteRange{window.base + replacement.start, window.base + replacement.end};
    req.replacementUtf8 = replacement.replacement;
    req.selectionBefore = before;
    req.selectionAfter = Selection{window.base + caret, window.base + caret};
    return req;
}

bool windowChanged(const TextWindow& window) {
    return window.doc->textView().substr(window.base, window.originalLength) != window.work;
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
    rebuildMarkerStatesFrom(0, lines_.size(), true);
}

DocumentSnapshot Document::snapshot() const {
    return DocumentSnapshot{
        version(),
        text_,
        lines_.size(),
        utf16Length_,
    };
}

void Document::setDialect(std::shared_ptr<const EditingDialect> dialect) {
    dialect_ = std::move(dialect);
    rebuildMarkerStatesFrom(0, lines_.size(), true);
}

const EditingDialect& Document::dialect() const noexcept {
    static const EditingDialect kEmptyDialect;
    return dialect_ ? *dialect_ : kEmptyDialect;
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

size_t Document::lineMarkerRegion(size_t lineIndex) const noexcept {
    if (lineIndex >= lines_.size()) {
        return kNoMarker;
    }
    const EditingDialect& dialect = this->dialect();
    const size_t count = std::min<size_t>(32, dialect.blockMarkers.size());
    if (count == 0) {
        return kNoMarker;
    }
    // Marker lines take their own marker (lowest matching index, as legacy).
    const std::string_view trimmed = trimAsciiWhitespace(lineTextView(lineIndex));
    for (size_t i = 0; i < count; ++i) {
        if (trimmed == dialect.blockMarkers[i].open || trimmed == dialect.blockMarkers[i].close) {
            return i;
        }
    }
    const uint32_t openMask = lineIndex < lineMarkerOpen_.size() ? lineMarkerOpen_[lineIndex] : 0;
    for (size_t i = 0; i < count; ++i) {
        if ((openMask & (uint32_t{1} << i)) != 0) {
            return i;
        }
    }
    return kNoMarker;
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
    if (lineMarkerOpen_.size() >= afterOldLine) {
        if (newCount > oldCount) {
            lineMarkerOpen_.insert(
                lineMarkerOpen_.begin() + static_cast<ptrdiff_t>(scanStartLine),
                newCount - oldCount, 0);
        } else if (oldCount > newCount) {
            lineMarkerOpen_.erase(
                lineMarkerOpen_.begin() + static_cast<ptrdiff_t>(scanStartLine),
                lineMarkerOpen_.begin() + static_cast<ptrdiff_t>(scanStartLine + (oldCount - newCount)));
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

void Document::rebuildMarkerStatesFrom(size_t startLine, size_t settleAfterLine, bool forceAll) {
    if (lines_.empty()) {
        lineMarkerOpen_.clear();
        return;
    }
    if (lineMarkerOpen_.size() != lines_.size()) {
        lineMarkerOpen_.assign(lines_.size(), 0);
        startLine = 0;
        forceAll = true;
    }
    const EditingDialect& dialect = this->dialect();
    const size_t count = std::min<size_t>(32, dialect.blockMarkers.size());
    if (count == 0) {
        std::fill(lineMarkerOpen_.begin(), lineMarkerOpen_.end(), uint32_t{0});
        return;
    }
    // The entry mask of the first recomputed line may be a shifted placeholder
    // after a line-count change, so recompute it from the line before unless
    // rebuilding from the top (whose entry is always zero).
    if (!forceAll && startLine > 0) {
        --startLine;
    }
    if (startLine == 0) {
        lineMarkerOpen_[0] = 0;
    }
    for (size_t line = startLine; line < lines_.size(); ++line) {
        ++markerRevisits_;
        uint32_t exitMask = lineMarkerOpen_[line];
        const std::string_view trimmed = trimAsciiWhitespace(lineTextView(line));
        for (size_t i = 0; i < count; ++i) {
            if (trimmed == dialect.blockMarkers[i].open) {
                exitMask |= (uint32_t{1} << i);
                break;
            }
            if (trimmed == dialect.blockMarkers[i].close) {
                exitMask &= ~(uint32_t{1} << i);
                break;
            }
        }
        if (line + 1 >= lines_.size()) {
            break;
        }
        if (!forceAll && line >= settleAfterLine && exitMask == lineMarkerOpen_[line + 1]) {
            break;
        }
        lineMarkerOpen_[line + 1] = exitMask;
    }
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
    rebuildMarkerStatesFrom(firstAffectedLine > 0 ? firstAffectedLine - 1 : 0,
                            lineForByteOffset(startByte + replacement.size()));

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

    // 1. Standalone dialect block-marker opener at end of line opens its block.
    if (!selection.hasSelection()) {
        const size_t pos = selection.cursor;
        const size_t lineIdx = lineForByteOffset(pos);
        const LineInfo info = lineInfo(lineIdx);
        const std::string_view lineText = lineTextView(lineIdx);
        const std::string_view trimmed = trimAsciiWhitespace(lineText);
        if (pos == info.byteEnd && !dialect().closerFor(trimmed).empty()) {
            TextWindow window = makeWindow(*this, pos, pos);
            size_t caret = pos - window.base;
            if (expandMarkerInText(window, caret, trimmed, dialect(), lineBreak)) {
                return edit(windowEdit(window, expected, selection, caret));
            }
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

Result<EditOutcome> Document::cmdCommitCompletion(DocumentVersion expected, Selection selection,
                                                  std::string_view insertText,
                                                  std::string_view typedPrefix,
                                                  CompletionCommit* commit) {
    if (commit != nullptr) {
        *commit = CompletionCommit{};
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

    size_t replaceStart = 0;
    size_t replaceEnd = 0;
    if (selection.hasSelection()) {
        replaceStart = selection.start();
        replaceEnd = selection.end();
    } else {
        const size_t caretPos = selection.cursor;
        const size_t lineIdx = lineForByteOffset(caretPos);
        const LineInfo info = lineInfo(lineIdx);
        const size_t lineLength = std::min(caretPos - info.byteStart, info.byteEnd - info.byteStart);
        const std::string_view lineBefore = std::string_view(text_).substr(info.byteStart, lineLength);

        struct CodePointInfo {
            char32_t codePoint = 0;
            size_t start = 0;
        };
        const auto decodeAll = [](std::string_view text) {
            std::vector<CodePointInfo> codePoints;
            std::size_t pos = 0;
            while (pos < text.size()) {
                const detail::DecodedCodePoint decoded = detail::decodeUtf8CodePoint(text, pos);
                codePoints.push_back(CodePointInfo{decoded.codePoint, pos});
                pos += decoded.byteLength;
            }
            return codePoints;
        };
        const std::vector<CodePointInfo> lineCodePoints = decodeAll(lineBefore);
        const std::vector<CodePointInfo> insertCodePoints = decodeAll(insertText);

        size_t deleteBytes = 0;
        const size_t maxOverlap = std::min(lineCodePoints.size(), insertCodePoints.size());
        for (size_t count = maxOverlap; count > 0; --count) {
            bool equal = true;
            for (size_t i = 0; i < count; ++i) {
                const char32_t lineCp = lineCodePoints[lineCodePoints.size() - count + i].codePoint;
                const char32_t insertCp = insertCodePoints[i].codePoint;
                if (detail::toCaseFoldedCodePoint(lineCp) != detail::toCaseFoldedCodePoint(insertCp)) {
                    equal = false;
                    break;
                }
            }
            if (equal) {
                deleteBytes = lineBefore.size() - lineCodePoints[lineCodePoints.size() - count].start;
                break;
            }
        }
        if (deleteBytes == 0 && !typedPrefix.empty()) {
            const std::vector<CodePointInfo> typedCodePoints = decodeAll(typedPrefix);
            if (!typedCodePoints.empty() && typedCodePoints.size() <= lineCodePoints.size()) {
                bool equal = true;
                for (size_t i = 0; i < typedCodePoints.size(); ++i) {
                    const char32_t lineCp =
                        lineCodePoints[lineCodePoints.size() - typedCodePoints.size() + i].codePoint;
                    if (detail::toCaseFoldedCodePoint(lineCp)
                        != detail::toCaseFoldedCodePoint(typedCodePoints[i].codePoint)) {
                        equal = false;
                        break;
                    }
                }
                if (equal) {
                    deleteBytes = lineBefore.size()
                        - lineCodePoints[lineCodePoints.size() - typedCodePoints.size()].start;
                }
            }
        }
        replaceStart = caretPos - deleteBytes;
        replaceEnd = caretPos;
    }

    TextWindow window = makeWindow(*this, replaceStart, std::max(replaceEnd, selection.cursor));
    window.work.replace(replaceStart - window.base, replaceEnd - replaceStart, insertText.data(),
                        insertText.size());
    size_t caret = replaceStart - window.base + insertText.size();

    const std::string lineBreak(defaultLineBreak());
    const bool markerExpanded = expandMarkerInText(window, caret, insertText, dialect(), lineBreak);

    bool requestSignatureHelp = false;
    if (!markerExpanded && insertText.size() >= 2
        && insertText.substr(insertText.size() - 2) == "()"
        && !dialect().takesNoParameters(insertText)) {
        caret -= 1; // Lands inside the new "()".
        requestSignatureHelp = true;
    }

    if (startsWithDirectiveToken(insertText, dialect())) {
        (void)moveDirectiveInText(window, caret, dialect());
    }

    std::optional<PendingExpansion> expansion;
    for (const CommentDirective& directive : dialect().commentDirectives) {
        if (!directive.token.empty() && !directive.tabExpansion.empty()
            && insertText == directive.token) {
            expansion = PendingExpansion{directive.tabExpansion, directive.tabExpansionCursorOffset,
                                         window.base + caret, 0};
            break;
        }
    }

    const bool changed = windowChanged(window);
    if (expansion.has_value()) {
        expansion->revision = changed ? revision_ + 1 : revision_;
    }
    if (commit != nullptr) {
        commit->requestSignatureHelp = requestSignatureHelp;
        commit->expansion = expansion;
    }

    if (!changed) {
        EditOutcome outcome;
        outcome.version = version();
        outcome.selectionAfter = Selection{window.base + caret, window.base + caret};
        outcome.utf16SelectionAfter = byteSelectionToUtf16(outcome.selectionAfter);
        outcome.changed = false;
        return Result<EditOutcome>::ok(std::move(outcome));
    }
    return edit(windowEdit(window, expected, selection, caret));
}

Result<EditOutcome> Document::cmdMoveDirectiveIntoComment(DocumentVersion expected, Selection selection) {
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
    TextWindow window = makeWindow(*this, selection.cursor, selection.cursor);
    size_t caret = selection.cursor - window.base;
    if (!moveDirectiveInText(window, caret, dialect())) {
        EditOutcome outcome;
        outcome.version = version();
        outcome.selectionAfter = selection;
        outcome.utf16SelectionAfter = byteSelectionToUtf16(selection);
        outcome.changed = false;
        return Result<EditOutcome>::ok(std::move(outcome));
    }
    return edit(windowEdit(window, expected, selection, caret));
}

Result<EditOutcome> Document::cmdApplyExpansion(DocumentVersion expected, Selection selection,
                                                const PendingExpansion& expansion) {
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
    if (selection.hasSelection() || selection.cursor != expansion.caret
        || revision_ != expansion.revision) {
        return Result<EditOutcome>::err(EditError{
            EditErrorCode::StaleRevision,
            version(),
            "Stale revision",
        });
    }
    TextWindow window = makeWindow(*this, expansion.caret, expansion.caret);
    std::string& work = window.work;
    work.insert(expansion.caret - window.base, expansion.text);
    size_t caret = expansion.caret - window.base + expansion.text.size();
    if (expansion.cursorOffset > 0) {
        for (int i = 0; i < expansion.cursorOffset && caret < work.size(); ++i) {
            caret += detail::decodeUtf8CodePoint(work, caret).byteLength;
        }
    } else if (expansion.cursorOffset < 0) {
        for (int i = 0; i < -expansion.cursorOffset && caret > 0; ++i) {
            caret = detail::previousCodePointStart(work, caret);
        }
    }
    (void)moveDirectiveInText(window, caret, dialect());

    if (!windowChanged(window)) {
        EditOutcome outcome;
        outcome.version = version();
        outcome.selectionAfter = Selection{window.base + caret, window.base + caret};
        outcome.utf16SelectionAfter = byteSelectionToUtf16(outcome.selectionAfter);
        outcome.changed = false;
        return Result<EditOutcome>::ok(std::move(outcome));
    }
    return edit(windowEdit(window, expected, selection, caret));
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
    static std::atomic<uint64_t> nextId{1};
    const DocumentId id{nextId.fetch_add(1, std::memory_order_relaxed)};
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

size_t markerRevisitsForTest(const Document& document) {
    return document.markerRevisits_;
}

} // namespace builder::engine
