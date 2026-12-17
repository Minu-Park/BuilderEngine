#pragma once

// Playground processing-script language (Minu-Park/Playground#1053 P2c):
// document format, @interactive parameters, capabilities and the single
// catalog that feeds completion, hover, the processing reference and the AI
// prompt. Qt-free and GUI-free; moved from Playground `src/Script/Language`
// and `src/Script/Compile/ParameterParser`.
//
// Text is UTF-8. Columns are UTF-8 byte columns (0-based) unless stated.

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

struct CatalogEntry {
    std::string insertText;  // e.g. "get()", "ImagePixelFormat::Mono8"
    std::string annotation;  // e.g. "→ Frame"
    std::string kind;        // "Keyword", "Function", "Method", "Class", ...
};

// Deduplicated and semantically sorted (kind priority, then insert text
// case-insensitively), matching the legacy editor order.
std::vector<CatalogEntry> completions(const Capabilities& capabilities);
// Calls inserted without placing the caret between the parentheses.
std::vector<std::string> noParameterCompletions();
// Built-in help markup for `token` on `lineText`; empty when none.
std::string helpHtml(std::string_view token, std::string_view lineText, const Capabilities& capabilities);
// Processing reference (API `processing.reference`) and the AI prompt that wraps it.
std::string referenceText(const Capabilities& capabilities);
std::string aiPromptText(const Capabilities& capabilities);

// Editor dialect. Colors are not engine data: `role` names a theme token the
// editor resolves (legacy colors, for the P4 theme mapping: init accent
// #2563EB / line #EFF6FF, release accent #7C3AED / line #F5F3FF, emphasized
// call #E5007D).
struct BlockMarker {
    std::string open;   // "@init"
    std::string close;  // "@endinit"
    std::string role;   // "script.lifecycle.init", "script.lifecycle.release"
};

struct CommentDirective {
    std::string token;                   // "@interactive"
    std::string highlightPattern;        // ECMAScript regex
    std::string argumentPrefix;          // "@interactive-range("
    std::string tabExpansion;            // "-range()"
    int tabExpansionCursorOffset = 0;    // caret offset from the expansion end
};

struct Dialect {
    std::vector<BlockMarker> blockMarkers;
    std::vector<std::string> emphasizedCalls;
    std::string emphasizedCallRole;  // "script.call.emphasized"
    std::vector<CommentDirective> commentDirectives;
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
