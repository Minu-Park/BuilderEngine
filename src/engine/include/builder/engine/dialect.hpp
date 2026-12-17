#pragma once

// Editing dialect (Minu-Park/Playground#1053 P4b). The document core knows
// only C++; a consumer layers its own block markers, comment directives,
// emphasized calls and no-argument calls on top. An empty dialect is plain
// C++. The script layer supplies the Playground dialect
// (builder::script::dialect()). Colors are not engine data: each `role`
// names a theme token that the editor resolves.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace builder::engine {

// One block-marker pair, for example "@init" / "@endinit". Markers are
// standalone, case-sensitive lines (surrounding spaces and tabs ignored).
struct BlockMarker {
    std::string open;
    std::string close;
    std::string role;  // e.g. "script.lifecycle.init"
};

// A directive that belongs in a trailing line comment, for example
// "@interactive". Typed or completed outside a comment, it moves into a
// trailing "//" comment, and a missing ';' before it is inserted.
struct CommentDirective {
    std::string token;                 // "@interactive"
    std::string highlightPattern;      // ECMAScript regex for the editor; the escaped token when empty
    std::string argumentPrefix;        // "@interactive-range(": the caret lands after it when present
    std::string tabExpansion;          // "-range()": inserted by Tab right after `token` was completed
    int tabExpansionCursorOffset = 0;  // caret move after the expansion; -1 lands inside "()"
};

struct EditingDialect {
    std::vector<BlockMarker> blockMarkers;
    std::vector<CommentDirective> commentDirectives;
    std::vector<std::string> emphasizedCalls;  // call names shown with `emphasizedCallRole`
    std::string emphasizedCallRole;
    // Completions ending in "()" that take no argument: committing one leaves
    // the caret after ")" and requests no signature help.
    std::vector<std::string> noParameterCompletions;

    // The marker whose opener or closer equals `trimmedLine`, or nullptr.
    const BlockMarker* markerForLine(std::string_view trimmedLine) const noexcept;
    // The closer for `opener`, or empty when `opener` is not an opener.
    std::string_view closerFor(std::string_view opener) const noexcept;
    // Index into blockMarkers of the marker owning `trimmedLine`, or npos.
    std::size_t markerIndexForLine(std::string_view trimmedLine) const noexcept;
    bool isEmphasizedCall(std::string_view name) const noexcept;
    bool takesNoParameters(std::string_view completion) const noexcept;
};

} // namespace builder::engine
