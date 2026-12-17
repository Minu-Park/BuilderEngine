#pragma once

#include "builder/engine/document.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace builder::engine {

enum class TokenKind : uint8_t {
    Keyword,
    Number,
    String,
    Comment,
    BlockMarker,      // standalone dialect marker line; TokenSpan::markerIndex names it
    Preprocessor,
    FunctionCall,
    EmphasizedCall,   // call of a dialect emphasized name
    NamespaceType,
};

struct TokenSpan {
    size_t startByte = 0;      // Relative to line start (for LineTokens) or doc start (for DocumentTokens)
    size_t lengthBytes = 0;
    size_t startUtf16 = 0;     // Relative to line start (for LineTokens) or doc start (for DocumentTokens)
    size_t lengthUtf16 = 0;
    TokenKind kind = TokenKind::Keyword;
    size_t markerIndex = 0;    // BlockMarker only: index into EditingDialect::blockMarkers
};

struct LineTokens {
    DocumentVersion version{};
    size_t lineIndex = 0;
    bool startsInBlockComment = false;
    bool endsInBlockComment = false;
    std::vector<TokenSpan> spans;
};

struct DocumentTokens {
    DocumentVersion version{};
    std::vector<TokenSpan> spans;
};

// Tokenizers take the dialect from the document (or `dialect`); an empty
// dialect recognizes no block markers or emphasized calls.

// Tokenizes a single logical line with revision verification.
// Returns std::nullopt if `expectedVersion` does not match `doc.version()` or `lineIndex` is out of range.
std::optional<LineTokens> tokenizeLine(const Document& doc,
                                       DocumentVersion expectedVersion,
                                       size_t lineIndex);

// Classifies one presented line of text (UTF-8) given its entry block-comment
// state. Used by presentation projections that highlight their own visible
// line text; spans are line-relative. Returns the exit block-comment state.
bool tokenizeLineText(std::string_view lineUtf8, bool startsInBlockComment,
                      const EditingDialect& dialect, std::vector<TokenSpan>& spansOut);

// Tokenizes an entire document, returning document-relative spans tagged with `doc.version()`.
DocumentTokens tokenizeDocument(const Document& doc);

} // namespace builder::engine
