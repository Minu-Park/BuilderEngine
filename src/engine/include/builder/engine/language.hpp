#pragma once

// clangd-backed language service (Minu-Park/Playground#1053 P2b). Qt-free
// public API over the private LspSession; the CodeEditor ClangdLanguageService
// logic moves behind it.
//
// Coordinates: every offset is a UTF-8 byte offset into the *source* text the
// host passed to setDocument (the user's script), never into the generated
// analysis document. The service maps through the source map and converts to
// the LSP position encoding itself.
//
// Versions: the host tags each document with a revision. Every result carries
// the revision it was computed for; a result for anything but the current
// revision is reported as Stale, never as Ok.
//
// Threading: all methods are thread-safe and non-blocking (start() aside).
// Callbacks run on the service's internal thread, never on the caller's
// thread and never while a service lock is held; a host marshals them to its
// UI thread. Every request callback runs exactly once. The service keeps no
// timers: debouncing is the editor's job.

#include "builder/contracts/diagnostic.hpp"
#include "builder/engine/toolchain.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace builder::engine {

// Maps one source line to a span of a generated analysis-document line. The
// vector index is the source line (0-based). Columns are UTF-8 bytes. Within
// [sourceColumnStart, sourceColumnStart + sourceColumnLength], wrapper column
// = wrapperColumnOffset + source column (the offset may be negative). A
// negative `sourceColumnLength` means "to the end of the source line".
struct SourceMapEntry {
    int wrapperLine = -1;
    int wrapperColumnOffset = -1;  // wrapper column minus source column
    int sourceColumnStart = 0;
    int sourceColumnLength = -1;
    bool isValid() const { return wrapperLine >= 0; }
};

// What clangd actually parses. An empty source map means identity (the
// analysis text is the source).
struct AnalysisDocument {
    std::string text;
    std::vector<SourceMapEntry> sourceMap;
};

// Builds the analysis document from the source; std::nullopt keeps the
// previous analysis document (e.g. a malformed script). Called on the
// caller's thread inside setDocument/refreshDocument.
using DocumentBuilder = std::function<std::optional<AnalysisDocument>(std::string_view source)>;

// Keeps a completion when true (applied after insert-text sanitizing).
using CompletionFilter = std::function<bool(std::string_view insertText)>;

enum class ResultStatus : std::uint8_t {
    Ok,
    Stale,        // computed for an older revision; payload is empty
    Superseded,   // a newer request of the same kind replaced it
    Unmapped,     // the offset has no position in the analysis document
    Unavailable,  // service not running/initialized, or clangd failed the request
};

struct CompletionItem {
    std::string insertText;  // sanitized, ready to insert
    std::string label;       // display text
    std::string annotation;  // e.g. signature or type
    std::string kind;        // CodeEditor/catalog names: "Function", "Method", "Class", ... (may be empty)
    bool callSyntax = false; // insert as a call (function-like kind)
};

struct Completion {
    ResultStatus status = ResultStatus::Unavailable;
    std::uint64_t revision = 0;
    std::size_t offset = 0;
    std::vector<CompletionItem> items;  // clangd order (semantic sorting is the catalog's job)
};

struct SignatureHelp {
    ResultStatus status = ResultStatus::Unavailable;
    std::uint64_t revision = 0;
    std::size_t offset = 0;
    std::string label;
    int activeParameter = 0;
    std::vector<std::string> parameterLabels;
};

struct Hover {
    ResultStatus status = ResultStatus::Unavailable;
    std::uint64_t revision = 0;
    std::size_t offset = 0;
    std::string text;  // plain text / markdown as clangd returned it, trimmed
};

struct SemanticToken {
    contracts::ByteRange range;  // source bytes
    std::string type;            // legend name, e.g. "function", "type"
};

struct SemanticTokens {
    ResultStatus status = ResultStatus::Unavailable;
    std::uint64_t revision = 0;
    std::vector<SemanticToken> tokens;  // ordered by range.start
};

enum class LanguageServiceState : std::uint8_t { Offline, Starting, Ready, Failed };

class LanguageService {
public:
    struct Options {
        ToolPaths tools;                         // languageServer; empty: PATH
        BuildEnvironment environment;            // snapshot; feeds compile_flags.txt
        std::vector<std::string> extraIncludeDirs;
        std::string scratchDir;                  // compile_flags.txt + analysis file
        std::string analysisFileName = "analysis.cpp";
        DocumentBuilder documentBuilder;         // empty: identity
        CompletionFilter completionFilter;       // empty: keep all

        // Published diagnostics for the current revision only, mapped to
        // source bytes; diagnostics outside the mapped source are dropped,
        // except a whole-document failure, which maps to offset 0.
        std::function<void(std::uint64_t revision, std::vector<contracts::Diagnostic>)> onDiagnostics;
        std::function<void(LanguageServiceState state, const std::string& detail)> onStateChanged;
        // Fired when a new revision makes earlier analysis obsolete.
        std::function<void(std::uint64_t revision)> onAnalysisInvalidated;
    };

    // Writes compile_flags.txt, starts clangd and runs initialize. Blocks up
    // to the initialize response; call it on a worker thread. A clangd that
    // does not answer within 15 s is replaced by a second one, once. Returns
    // nullptr with `error` when clangd is missing or does not start.
    static std::unique_ptr<LanguageService> start(Options options, std::string* error = nullptr);
    // Shuts clangd down; pending callbacks run (Unavailable) before it returns.
    // May run inside a callback of this service: the remaining callbacks then
    // run nested in that callback. The DocumentBuilder is not such a callback.
    ~LanguageService();

    LanguageService(const LanguageService&) = delete;
    LanguageService& operator=(const LanguageService&) = delete;

    LanguageServiceState state() const;

    // Replaces the source text (didOpen the first time, didChange after).
    // `revision` must increase; a non-increasing revision is ignored.
    void setDocument(std::string source, std::uint64_t revision);
    // Rebuilds the analysis document from the current source (state captured
    // by the DocumentBuilder changed) and resynchronizes under the same
    // revision.
    void refreshDocument();

    // At most one active request per kind: a new one supersedes the previous
    // (which completes with Superseded).
    void requestCompletion(std::size_t offset, std::string prefix, bool inParentheses,
                           std::function<void(Completion)> done);
    void requestSignatureHelp(std::size_t offset, std::function<void(SignatureHelp)> done);
    void requestHover(std::size_t offset, std::function<void(Hover)> done);
    void requestSemanticTokens(std::function<void(SemanticTokens)> done);

private:
    struct Impl;
    explicit LanguageService(std::unique_ptr<Impl> impl);
    static std::unique_ptr<LanguageService> startOnce(Options options, std::string* error, bool* timedOut);
    std::unique_ptr<Impl> impl_;
};

// Resolves the clangd executable: tools.languageServer when set, else PATH.
// Empty when not found. No host install layout is probed.
std::string findLanguageServer(const ToolPaths& tools);

} // namespace builder::engine
