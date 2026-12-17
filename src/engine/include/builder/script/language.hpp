#pragma once

// Playground processing-script language (Minu-Park/Playground#1053 P2c):
// document format, @interactive parameters, capabilities and the single
// catalog that feeds completion, hover, the processing reference and the AI
// prompt. Qt-free and GUI-free; moved from Playground `src/Script/Language`
// and `src/Script/Compile/ParameterParser`.
//
// Text is UTF-8. Columns are UTF-8 byte columns (0-based) unless stated.

#include "builder/engine/completion.hpp"
#include "builder/engine/document.hpp"
#include "builder/engine/toolchain.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace builder::script {

// Optional helper families enabled by configured library headers.
struct Capabilities {
    bool hasOpenCv = false;
    bool hasPcl = false;
    bool operator==(const Capabilities& o) const noexcept { return hasOpenCv == o.hasOpenCv && hasPcl == o.hasPcl; }
};

// Header-content detection over available libraries' include directories:
// OpenCV when `opencv2/core.hpp` or `opencv2/opencv.hpp` exists, PCL when
// `pcl/point_cloud.h` exists. Blocking (file system).
Capabilities detectCapabilities(const std::vector<engine::Library>& libraries);

// --- Document format (.pgscript) ---------------------------------------------

namespace document {
std::string_view extension();        // "pgscript"
std::string_view dottedExtension();  // ".pgscript"
std::string fileFilter();            // file-dialog filter text
std::string defaultTemplate();       // first untitled script
std::string newScriptTemplate();     // additional script tabs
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
    int sourceLine = -1;      // 0-based
    int variableColumn = -1;  // UTF-8 byte column of varName
};

// Line breaks: CRLF, CR and LF.
std::vector<Parameter> parseParameters(std::string_view source);

// --- Catalog -------------------------------------------------------------------

// insertText e.g. "get()", "ImagePixelFormat::Mono8"; annotation e.g.
// "→ Frame"; kind "Keyword", "Function", "Method", "Class", ...
using CatalogEntry = engine::CompletionCandidate;

// Deduplicated and semantically sorted (kind priority, then insert text
// case-insensitively, as engine::sortCompletionsSemantically), with ties
// broken bytewise so the order is the same on every standard library. The
// editor merges these with engine::cppKeywordCompletions().
std::vector<CatalogEntry> completions(const Capabilities& capabilities);
// Calls inserted without placing the caret between the parentheses.
std::vector<std::string> noParameterCompletions();
// Built-in help markup for `token` on `lineText`; empty when none.
std::string helpHtml(std::string_view token, std::string_view lineText, const Capabilities& capabilities);
// Processing reference (API `processing.reference`) and the AI prompt that wraps it.
std::string referenceText(const Capabilities& capabilities);
std::string aiPromptText(const Capabilities& capabilities);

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
    // Types whose declared variables get '.' / '->' correction (#1059).
    std::vector<std::string> memberAccessTypes;  // {"cv::Mat"}
};

Dialect dialect();

// Member-access resolver for engine::Document::cmdMemberAccess. Scans `text`
// before `offset` (comments and string literals excluded) for the last
// declaration of `identifier` with a dialect member-access type:
// `T name`, `const T& name`, `T &name` -> Value; `T* name`, `T *name`,
// `const T* name` -> Pointer. Unknown when there is none, when `offset` is
// inside a comment or string, or for anything more complex (`T* a, b`).
engine::MemberAccessKind memberAccessKind(std::string_view text, std::string_view identifier, std::size_t offset);
engine::MemberAccessResolver memberAccessResolver();

// True for wrapper-internal names that must not surface as completions
// (generated helpers, ABI entry points).
bool isGeneratedSymbol(std::string_view completionInsertText);

} // namespace builder::script
