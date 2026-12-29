#pragma once

// Editor assistance logic (Minu-Park/Playground#1053 P4b): completion
// triggering, filtering and ranking, signature-help context, hover rules and
// word occurrences. Moved from the legacy CodeEditor (`QCodeEditor.h`,
// dcca47b7) as Qt-free functions so the editor only presents results; the
// behavior is the CodeEditor contract.
//
// Text is UTF-8. `line` arguments are one logical line without its line
// break; positions are byte offsets. Case-insensitive comparisons are per
// code point with Qt's simple case mapping (QChar::toLower for matching,
// QChar::toCaseFolded for common prefixes; e.g. U+0130 maps to itself), so
// results equal the legacy editor's. Identifier characters are ASCII letters,
// digits and '_', plus every non-ASCII code point.

#include "builder/contracts/text.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace builder::engine {

// --- Candidates, ranking and filtering --------------------------------------

struct CompletionCandidate {
    std::string insertText;  // e.g. "std::sort()", "@init", "checkpoint()"
    std::string annotation;  // right-aligned hint, may be empty
    std::string kind;        // "Function", "Method", "Class", ... (may be empty)
};

// Kind priority: Function/Method/Constructor 0; Constant/Enum/EnumConstant 1;
// Class/Struct/Type/Field/Property 2; Variable and unknown 3; Keyword 4.
int completionKindPriority(std::string_view kind) noexcept;

// Sorts by kind priority, then insert text case-insensitively. Not stable
// for equal keys beyond that order (same as the legacy std::sort).
void sortCompletionsSemantically(std::vector<CompletionCandidate>& candidates);

// The module-owned C++ keyword rows (annotation "C++ keyword", kind
// "Keyword"), sorted semantically. Dialect keywords belong to the consumer.
std::vector<CompletionCandidate> cppKeywordCompletions();

// Appends `extra` to `base`, drops exact duplicates (same insert text,
// annotation and kind; first wins) and sorts semantically.
std::vector<CompletionCandidate> mergeCompletions(std::vector<CompletionCandidate> base,
                                                  const std::vector<CompletionCandidate>& extra);

// Case-insensitive subsequence match of `pattern` in `symbol`.
bool fuzzyMatch(std::string_view symbol, std::string_view pattern) noexcept;

// Indices of `candidates` (matched on insertText) in display order. An empty
// pattern keeps every row in input order. Otherwise rows that fuzzy-match are
// ranked exact (case-insensitive) < prefix < other, ties in input order.
std::vector<std::size_t> filterCompletions(const std::vector<CompletionCandidate>& candidates,
                                           std::string_view pattern);

// Tab on an open popup with at least two visible rows: the case-folded common
// prefix of the visible insert texts (spelled as in the first visible row)
// when it is longer than `typedPrefix` and starts with it case-insensitively.
// std::nullopt otherwise; the caller then commits the current row instead.
std::optional<std::string> commonCompletionPrefix(const std::vector<CompletionCandidate>& candidates,
                                                  const std::vector<std::size_t>& visible,
                                                  std::string_view typedPrefix);

// --- Triggering --------------------------------------------------------------

// The word before the caret: identifier characters, '@' and "::" scope
// operators, scanned backwards from the end of `lineBeforeCaret`.
std::string_view completionPrefix(std::string_view lineBeforeCaret) noexcept;

// The part of a language-service request prefix after its last "::".
std::string_view completionFilterPrefix(std::string_view requestPrefix) noexcept;

// True when the line before the caret has more '(' than ')' and no "//".
bool isInParentheses(std::string_view lineBeforeCaret) noexcept;

enum class CompletionAction : std::uint8_t {
    Keep,               // nothing to do (e.g. a bare modifier key)
    Hide,               // close the popup
    RequestLanguage,    // ask the language service with `prefix`
    RequestImmediate,   // member access: ask now, without the editor's debounce
    RequestArguments,   // '(' typed: ask with an empty prefix, inParentheses = true
    ShowCatalog,        // '@' prefix: show the local catalog filtered by `prefix`
};

struct CompletionTrigger {
    CompletionAction action = CompletionAction::Keep;
    std::string prefix;          // filter prefix for the popup
    bool inParentheses = false;  // passed to the language-service request
};

struct KeyContext {
    std::string_view typed;      // text the key inserted (may be empty)
    bool modifierOnly = false;   // Shift/Ctrl/Alt/Meta/CapsLock pressed alone
    bool controlOrShift = false; // Ctrl or Shift held
    bool otherModifier = false;  // Alt or Meta held
};

// Decides what an ordinary keystroke does to completion, evaluated after the
// key's text was applied (`lineBeforeCaret` includes it). Rules (legacy
// keyPressEvent): '(' requests argument completion; text after '.' or "->"
// requests immediately; '#' and ':' always trigger; '<', '"' and '/' trigger
// on an #include line; a space after "#include", "using" or "namespace"
// triggers; a '@' prefix shows the catalog unless the key ends a word; a
// "::" prefix keeps the popup open; an end-of-word character hides it.
CompletionTrigger classifyKeystroke(std::string_view lineBeforeCaret, const KeyContext& key);

// Ctrl+Space / Alt+Space: complete the current prefix explicitly ('@'
// prefixes from the catalog, everything else from the language service).
CompletionTrigger explicitCompletion(std::string_view lineBeforeCaret);

// Whether a completion computed at `requestOffset` still applies at `caret`:
// equal, or only identifier characters, ',' and whitespace typed since.
bool completionStillApplies(std::string_view text, std::size_t requestOffset, std::size_t caret) noexcept;

// --- Signature help ----------------------------------------------------------

// The name before the innermost unmatched '(' (identifier characters and
// ':'), or empty.
std::string functionNameBeforeCaret(std::string_view lineBeforeCaret);

// True when the identifier at `position` in `line` is followed by '('.
bool isFunctionCallNameAt(std::string_view line, std::size_t position) noexcept;

// Commas at parenthesis depth 1 before the caret: the active parameter.
int activeParameter(std::string_view lineBeforeCaret) noexcept;

// The caret sits right after a ',' (spaces allowed) inside parentheses, with
// no word under the caret.
bool isAtSignatureCommaBoundary(std::string_view line, std::size_t position) noexcept;

// Whether `label` names `functionName` as a whole word.
bool signatureMatches(std::string_view label, std::string_view functionName) noexcept;

// `label` split around the active parameter for bold rendering. Explicit
// parameter labels are matched in declaration order within the argument list.
// If the clamped active label cannot be matched in order, nothing is bolded.
// Without explicit labels, split the text between the outer parentheses on
// top-level commas ('(' '<' nest), trim, rejoin with ", ", and mark the
// clamped active parameter.
struct SignatureParts {
    std::string before;
    std::string active;
    std::string after;
};
SignatureParts splitSignature(std::string_view label, const std::vector<std::string>& parameterLabels,
                              int activeParameter);

// --- Hover and occurrences ---------------------------------------------------

// True when clangd hover text documents a function, method or constructor
// (its first heading line starts with one of those words). Inside a call's
// parentheses such hovers yield to signature help.
bool isFunctionHoverDocumentation(std::string_view hoverText) noexcept;

// The word under `position` in `line` (identifier characters on either
// side). Empty range when there is none.
contracts::ByteRange wordAt(std::string_view line, std::size_t position) noexcept;

// Whole-word occurrences of `word` in `text`. Empty unless `word` is an
// ASCII identifier of at least two characters.
std::vector<contracts::ByteRange> wordOccurrences(std::string_view text, std::string_view word);

} // namespace builder::engine
