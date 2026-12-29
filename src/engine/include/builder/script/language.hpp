#pragma once

// Playground processing-script language (Minu-Park/Playground#1053 P2c):
// document format, @interactive parameters and the single catalog that
// feeds completion, hover and the processing reference. Qt-free and GUI-free; moved from Playground `src/Script/Language`
// and `src/Script/Compile/ParameterParser`.
//
// Text is UTF-8. Columns are UTF-8 byte columns (0-based) unless stated.

#include "builder/engine/completion.hpp"
#include "builder/engine/document.hpp"
#include "builder/engine/toolchain.hpp"
#include "builder/script/host_profile.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace builder::script {

// --- Document format (.pgscript) ---------------------------------------------

namespace document {
std::string_view extension();        // "pgscript"
std::string_view dottedExtension();  // ".pgscript"
std::string fileFilter();            // file-dialog filter text
// Text of a new document; uses profile.scriptTemplate when non-empty.
std::string defaultTemplate(const HostProfile& profile = {});   // first untitled script
std::string newScriptTemplate(const HostProfile& profile = {}); // additional script tabs
std::string ensureDefaultExtension(std::string_view path);
std::string displayBaseName(std::string_view path);  // drops the default extension
// Reads UTF-8 text (BOM stripped). False with `error` on failure.
bool load(const std::string& path, std::string* text, std::string* error = nullptr);
} // namespace document

// --- @interactive parameters --------------------------------------------------

// `int|double|float|bool name = value; // @interactive[-range(min, max)]`
struct Parameter {
    std::string varName;
    std::string displayName;
    double minValue = 0.0;
    double maxValue = 100.0;
    double defaultValue = 0.0;
    int decimals = 0;
    bool isBool = false;
    bool isFloat = false;     // declared `float`; the generated variable is one too
    int sourceLine = -1;      // 0-based
    int variableColumn = -1;  // UTF-8 byte column of varName
};

// Line breaks: CRLF, CR and LF. Lines inside a block comment or raw
// string are not parameters.
std::vector<Parameter> parseParameters(std::string_view source);

// One `@interactive` marker line that did not become a parameter (see
// parseParameters): `sourceLine` is 0-based and `message` says why there is
// no slider and what to change. A line is never both a parameter and an
// issue; a line that is only a comment, inside a block comment, or carries
// the marker inside a string literal is neither.
struct ParameterIssue {
    int sourceLine = -1;  // 0-based
    std::string message;
};

std::vector<ParameterIssue> findParameterIssues(std::string_view source);

// --- Catalog -------------------------------------------------------------------

// Completion display rows are `insert\tannotation\tkind`, exactly as the PG
// catalog builds them; the profile's entries are merged with BuilderEngine's
// own and deduplicated.

// Deduplicated and semantically sorted (kind priority, then insert text
// case-insensitively, as engine::sortCompletionsSemantically), with ties
// broken bytewise so the order is the same on every standard library. The
// editor merges these with engine::cppKeywordCompletions().
std::vector<CatalogEntry> completions(const HostProfile& profile = {});
// Calls inserted without placing the caret between the parentheses.
std::vector<std::string> noParameterCompletions();
// Built-in help markup for `token` on `lineText`; empty when none.
std::string helpHtml(std::string_view token, std::string_view lineText,
                     const HostProfile& profile = {});
// Processing reference (API `processing.reference`); appends profile.reference.
std::string referenceText(const HostProfile& profile = {});

// Editor dialect. Colors are not engine data: each `role` names a theme
// token the editor resolves (legacy colors, for the P4 theme mapping: init
// accent #2563EB / line #EFF6FF, release accent #7C3AED / line #F5F3FF,
// emphasized call #E5007D). The editing part is the language-neutral
// engine::EditingDialect the document commands and tokenizer use.
using engine::BlockMarker;       // "@init"/"@endinit" "script.lifecycle.init", "@release"/"@endrelease"
using engine::CommentDirective;  // "@interactive"

struct Dialect {
    // blockMarkers, commentDirectives, emphasizedCalls/emphasizedCallRole
    // ("script.call.emphasized") and noParameterCompletions (as
    // noParameterCompletions() below).
    engine::EditingDialect editing;
};

Dialect dialect(const HostProfile& profile = {});

// True for wrapper-internal names that must not surface as completions
// (generated helpers, ABI entry points) and profile.hiddenNamePrefixes.
bool isGeneratedSymbol(std::string_view completionInsertText, const HostProfile& profile = {});

} // namespace builder::script
