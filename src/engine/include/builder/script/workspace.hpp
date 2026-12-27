#pragma once

// Script workspace (Minu-Park/Playground#1053 P4c): the open script
// documents, the selection, file persistence and build state, independent of
// any editor. Qt-free port of Playground `ScriptDocumentStore`
// (42edb722); the text of each document is a native engine::Document, so the
// editor, the host API and agents edit the same text and share one undo
// history.
//
// Owning-thread only (like the store it replaces): call every method on one
// thread. Text is UTF-8; paths are UTF-8.

#include "builder/contracts/result.hpp"
#include "builder/engine/dialect.hpp"
#include "builder/engine/document.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace builder::script {

enum class WorkspaceErrorCode : std::uint8_t {
    NotFound,         // "The script document no longer exists."
    Conflict,         // stale revision, or an existing destination without overwrite
    InvalidArgument,  // empty path
    Unavailable,      // I/O failure, or removing the final document
};

struct WorkspaceError {
    WorkspaceErrorCode code = WorkspaceErrorCode::NotFound;
    std::string message;  // the Playground store's message text
};

template <typename T>
using WorkspaceResult = contracts::Result<T, WorkspaceError>;

// A copied snapshot of one document's identity and state.
struct DocumentState {
    std::string id;                 // random UUID text (8-4-4-4-12 lowercase hex), as the Playground store
    engine::DocumentId documentId;  // the native document
    // Store revision for optimistic concurrency: advances on every text
    // change, save and build-state transition (as the Playground store).
    std::uint64_t revision = 1;
    std::string filePath;           // empty while untitled
    bool modified = false;          // text differs from the save baseline
    bool dirtySinceBuild = true;
    std::int64_t lastModifiedMs = 0;  // Unix ms of the last text change or save; 0 = never
};

class ScriptWorkspace {
public:
    // Every document gets `dialect` (default: dialect().editing).
    explicit ScriptWorkspace(std::shared_ptr<const engine::EditingDialect> dialect = nullptr);
    ~ScriptWorkspace();
    ScriptWorkspace(const ScriptWorkspace&) = delete;
    ScriptWorkspace& operator=(const ScriptWorkspace&) = delete;

    // Documents in tab order.
    std::vector<DocumentState> documents() const;
    WorkspaceResult<DocumentState> describe(std::string_view id) const;
    std::string currentId() const;  // empty before the first create
    int currentIndex() const;       // -1 before the first create

    // Native text of a document; nullptr for an unknown id. Editors edit
    // through it and then call documentEdited().
    engine::Document* document(std::string_view id);
    const engine::Document* document(std::string_view id) const;

    // Adds and selects `text` with a fresh identity after normalizing CRLF
    // and lone CR to LF; the normalized text is the save baseline (not modified).
    DocumentState create(std::string text, std::string filePath = {});
    // Reads UTF-8 source (script::load) and creates a document only after a
    // successful read. Empty path: InvalidArgument; read failure: Unavailable.
    WorkspaceResult<DocumentState> importFile(const std::string& path);
    // Replaces the whole text when it differs after line-ending normalization
    // (host API / agent edit) as one
    // native undo step covering the smallest changed range; checks
    // `revision` when given.
    WorkspaceResult<DocumentState> replaceText(std::string_view id, std::string_view text,
                                               std::optional<std::uint64_t> revision = std::nullopt);
    // Reports that the native document of `id` was edited directly (editor
    // commands, undo/redo). When its text revision moved: marks it dirty
    // since build, advances the store revision and notifies. Cheap when
    // nothing changed.
    void documentEdited(std::string_view id);
    // Selects a document; selecting another one marks it dirty since build
    // (the existing rebuild-on-switch behavior).
    WorkspaceResult<DocumentState> select(std::string_view id);
    // Removes a document and selects its neighbor (same index, else the
    // last); the final document cannot be removed (Unavailable). The
    // engine::Document lives until the change handler has returned, so a
    // view that presents it can switch to another document there.
    WorkspaceResult<std::monostate> remove(std::string_view id,
                                           std::optional<std::uint64_t> revision = std::nullopt);
    // Saves UTF-8 bytes atomically (temporary file in the destination
    // directory, then replace). An existing destination needs `overwrite`
    // (Conflict otherwise). Success updates the path and the save baseline.
    WorkspaceResult<DocumentState> save(std::string_view id, const std::string& path, bool overwrite = false,
                                        std::optional<std::uint64_t> revision = std::nullopt);
    // Marks a document as needing a build (after a compile or load failure).
    WorkspaceResult<DocumentState> requireBuild(std::string_view id);
    // Invalidate successful builds in every open document, notifying once.
    bool requireBuildForAll();
    // Records a successful build only while `revision` is still current.
    WorkspaceResult<DocumentState> markBuildSucceeded(std::string_view id, std::uint64_t revision);

    // Called after every completed change (documents, selection or state),
    // on the owning thread, never while the workspace is mid-change.
    void setChangeHandler(std::function<void()> handler);

private:
    struct Entry;
    std::shared_ptr<const engine::EditingDialect> dialect_;
    engine::Workspace documents_;
    std::vector<Entry> entries_;
    std::string currentId_;
    std::function<void()> onChanged_;
};

} // namespace builder::script
