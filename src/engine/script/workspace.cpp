#include "builder/script/workspace.hpp"

#include "builder/script/language.hpp"
#include "script/script_internal.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <system_error>

namespace builder::script {

struct ScriptWorkspace::Entry {
    std::string id;
    engine::DocumentId documentId;
    std::uint64_t revision = 1;
    std::string filePath;
    std::string savedText;  // save baseline the `modified` flag compares against
    bool dirtySinceBuild = true;
    std::int64_t lastModifiedMs = 0;
    // Native document revision last seen by the workspace (create/replaceText
    // set it; documentEdited compares against it).
    std::uint64_t seenNativeRevision = 0;
};

namespace {

WorkspaceError notFoundError() {
    return {WorkspaceErrorCode::NotFound, "The script document no longer exists."};
}

WorkspaceError changedError() {
    return {WorkspaceErrorCode::Conflict, "The script document changed."};
}

template <typename T>
WorkspaceResult<T> failure(WorkspaceErrorCode code, std::string message) {
    return WorkspaceResult<T>::err(WorkspaceError{code, std::move(message)});
}

// QUuid::createUuid().toString(WithoutBraces) in the Playground store: random
// lowercase hex in 8-4-4-4-12 groups.
std::string newUuidText() {
    static thread_local std::mt19937_64 generator{std::random_device{}()};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            out += '-';
        }
        const auto byte = static_cast<unsigned char>(generator() & 0xFF);
        out += kHex[byte >> 4];
        out += kHex[byte & 0x0F];
    }
    return out;
}

std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Advances the store revision only on a build-state transition (the PG store's
// setBuildDirty). Returns whether the state changed. Templated so the private
// nested Entry type is never named here.
template <typename Entry>
bool setBuildDirty(Entry& entry, bool dirty) {
    if (entry.dirtySinceBuild == dirty) {
        return false;
    }
    entry.dirtySinceBuild = dirty;
    ++entry.revision;
    return true;
}

// Match the editor's visible line breaks: CRLF is one, a lone CR is
// another. Convert in one pass so even adjacent legacy line endings retain
// their separate lines and the result is canonical on repeated replacement.
void normalizeWorkspaceLineEndings(std::string& text) {
    const auto first = text.find('\r');
    if (first == std::string::npos) {
        return;
    }
    std::size_t write = first;
    for (std::size_t read = first; read < text.size(); ++read) {
        if (text[read] == '\r') {
            text[write++] = '\n';
            if (read + 1 < text.size() && text[read + 1] == '\n') {
                ++read;
            }
        } else {
            text[write++] = text[read];
        }
    }
    text.resize(write);
}

// True when `pos` does not split a UTF-8 sequence in `text`.
bool isUtf8Boundary(std::string_view text, std::size_t pos) noexcept {
    return pos >= text.size()
        || (static_cast<unsigned char>(text[pos]) & 0xC0) != 0x80;
}

struct ChangedRange {
    std::size_t start = 0;       // in the old text
    std::size_t end = 0;         // in the old text
    std::size_t newEnd = 0;      // in the new text
};

// The smallest changed range between old and new text: common prefix/suffix,
// shrunk so neither endpoint splits a UTF-8 sequence in either text.
ChangedRange smallestChangedRange(std::string_view oldText, std::string_view newText) {
    std::size_t prefix = 0;
    const std::size_t limit = std::min(oldText.size(), newText.size());
    while (prefix < limit && oldText[prefix] == newText[prefix]) {
        ++prefix;
    }
    while (prefix > 0 && !(isUtf8Boundary(oldText, prefix) && isUtf8Boundary(newText, prefix))) {
        --prefix;
    }
    std::size_t suffix = 0;
    while (suffix < oldText.size() - prefix && suffix < newText.size() - prefix
           && oldText[oldText.size() - 1 - suffix] == newText[newText.size() - 1 - suffix]) {
        ++suffix;
    }
    std::size_t oldStart = oldText.size() - suffix;
    std::size_t newStart = newText.size() - suffix;
    while (suffix > 0 && !(isUtf8Boundary(oldText, oldStart) && isUtf8Boundary(newText, newStart))) {
        // Dropping the first suffix byte moves both starts forward.
        --suffix;
        ++oldStart;
        ++newStart;
    }
    return {prefix, oldStart, newText.size() - (oldText.size() - oldStart)};
}

} // namespace

ScriptWorkspace::ScriptWorkspace(std::shared_ptr<const engine::EditingDialect> dialectArg)
    : dialect_(dialectArg ? std::move(dialectArg)
                          : std::make_shared<const engine::EditingDialect>(dialect().editing)) {}

ScriptWorkspace::~ScriptWorkspace() = default;

namespace {

template <typename Entry>
int findIndex(const std::vector<Entry>& entries, std::string_view id,
              std::optional<std::uint64_t> revision, WorkspaceError* error) {
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id != id) {
            continue;
        }
        if (revision && entries[i].revision != *revision) {
            *error = changedError();
            return -1;
        }
        return static_cast<int>(i);
    }
    *error = notFoundError();
    return -1;
}

template <typename Entry>
DocumentState snapshotOf(const engine::Workspace& documents, const Entry& entry) {
    DocumentState state;
    state.id = entry.id;
    state.documentId = entry.documentId;
    state.revision = entry.revision;
    state.filePath = entry.filePath;
    state.dirtySinceBuild = entry.dirtySinceBuild;
    state.lastModifiedMs = entry.lastModifiedMs;
    const engine::Document* document = documents.findDocument(entry.documentId);
    const std::string_view current = document ? document->textView() : std::string_view{};
    // Lengths first, then bytes, against the save baseline.
    state.modified = current.size() != entry.savedText.size()
                  || current != std::string_view(entry.savedText);
    return state;
}

} // namespace

std::vector<DocumentState> ScriptWorkspace::documents() const {
    std::vector<DocumentState> result;
    result.reserve(entries_.size());
    for (const auto& entry : entries_) {
        result.push_back(snapshotOf(documents_, entry));
    }
    return result;
}

WorkspaceResult<DocumentState> ScriptWorkspace::describe(std::string_view id) const {
    WorkspaceError error;
    const int index = findIndex(entries_, id, std::nullopt, &error);
    if (index < 0) {
        return WorkspaceResult<DocumentState>::err(std::move(error));
    }
    return WorkspaceResult<DocumentState>::ok(snapshotOf(documents_, entries_[index]));
}

std::string ScriptWorkspace::currentId() const {
    return currentId_;
}

int ScriptWorkspace::currentIndex() const {
    WorkspaceError error;
    return findIndex(entries_, currentId_, std::nullopt, &error);
}

engine::Document* ScriptWorkspace::document(std::string_view id) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, std::nullopt, &error);
    if (index < 0) {
        return nullptr;
    }
    return documents_.findDocument(entries_[index].documentId);
}

const engine::Document* ScriptWorkspace::document(std::string_view id) const {
    WorkspaceError error;
    const int index = findIndex(entries_, id, std::nullopt, &error);
    if (index < 0) {
        return nullptr;
    }
    return documents_.findDocument(entries_[index].documentId);
}

DocumentState ScriptWorkspace::create(std::string text, std::string filePath) {
    normalizeWorkspaceLineEndings(text);
    Entry entry;
    entry.id = newUuidText();
    entry.documentId = documents_.createDocument(text);
    engine::Document* native = documents_.findDocument(entry.documentId);
    native->setDialect(dialect_);
    entry.savedText = text;
    entry.filePath = std::move(filePath);
    entry.seenNativeRevision = native->revision();
    const std::string id = entry.id;
    entries_.push_back(std::move(entry));
    currentId_ = id;
    const DocumentState before = snapshotOf(documents_, entries_.back());
    if (onChanged_) {
        onChanged_();
    }
    // A handler may have edited the new document; report the fresh state.
    const auto fresh = describe(id);
    return fresh.isOk() ? fresh.value() : before;
}

WorkspaceResult<DocumentState> ScriptWorkspace::importFile(const std::string& path) {
    if (detail::trimScriptWhitespace(path).empty()) {
        return failure<DocumentState>(WorkspaceErrorCode::InvalidArgument,
                                      "The script path is empty.");
    }
    std::string text;
    std::string error;
    if (!document::load(path, &text, &error)) {
        return failure<DocumentState>(WorkspaceErrorCode::Unavailable, std::move(error));
    }
    return WorkspaceResult<DocumentState>::ok(create(std::move(text), path));
}

WorkspaceResult<DocumentState> ScriptWorkspace::replaceText(std::string_view id, std::string_view text,
                                                            std::optional<std::uint64_t> revision) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, revision, &error);
    if (index < 0) {
        return WorkspaceResult<DocumentState>::err(std::move(error));
    }
    Entry& entry = entries_[index];
    engine::Document* native = documents_.findDocument(entry.documentId);
    std::string normalized;
    if (text.find('\r') != std::string_view::npos) {
        normalized = text;
        normalizeWorkspaceLineEndings(normalized);
        text = normalized;
    }
    const std::string_view current = native->textView();
    if (current == text) {
        return describe(id);
    }
    const ChangedRange range = smallestChangedRange(current, text);
    engine::Edit edit;
    edit.expected = native->version();
    edit.range = {range.start, range.end};
    edit.replacementUtf8 = std::string(text.substr(range.start, range.newEnd - range.start));
    const std::size_t caret = range.start + edit.replacementUtf8.size();
    edit.selectionAfter = engine::Selection{caret, caret};
    const auto outcome = native->edit(edit);
    if (outcome.isErr()) {
        return failure<DocumentState>(WorkspaceErrorCode::Unavailable, outcome.error().message);
    }
    entry.dirtySinceBuild = true;
    entry.lastModifiedMs = nowMs();
    entry.seenNativeRevision = native->revision();
    ++entry.revision;
    if (onChanged_) {
        onChanged_();
    }
    return describe(id);
}

void ScriptWorkspace::documentEdited(std::string_view id) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, std::nullopt, &error);
    if (index < 0) {
        return;
    }
    Entry& entry = entries_[index];
    const engine::Document* native = documents_.findDocument(entry.documentId);
    if (!native || native->revision() == entry.seenNativeRevision) {
        return;
    }
    entry.seenNativeRevision = native->revision();
    entry.dirtySinceBuild = true;
    entry.lastModifiedMs = nowMs();
    ++entry.revision;
    if (onChanged_) {
        onChanged_();
    }
}

WorkspaceResult<DocumentState> ScriptWorkspace::select(std::string_view id) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, std::nullopt, &error);
    if (index < 0) {
        return WorkspaceResult<DocumentState>::err(std::move(error));
    }
    if (currentId_ != id) {
        currentId_ = std::string(id);
        setBuildDirty(entries_[index], true);
        if (onChanged_) {
            onChanged_();
        }
    }
    return describe(id);
}

WorkspaceResult<std::monostate> ScriptWorkspace::remove(std::string_view id,
                                                        std::optional<std::uint64_t> revision) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, revision, &error);
    if (index < 0) {
        return WorkspaceResult<std::monostate>::err(std::move(error));
    }
    if (entries_.size() <= 1) {
        return failure<std::monostate>(WorkspaceErrorCode::Unavailable,
                                       "The final script document cannot be removed.");
    }
    const engine::DocumentId nativeId = entries_[index].documentId;
    const bool wasCurrent = currentId_ == id;
    entries_.erase(entries_.begin() + index);
    if (wasCurrent) {
        const std::size_t next = std::min<std::size_t>(static_cast<std::size_t>(index),
                                                        entries_.size() - 1);
        currentId_ = entries_[next].id;
        setBuildDirty(entries_[next], true);
    }
    if (onChanged_) {
        onChanged_();
    }
    // Last, because an editor may present this document until the handler attaches another one.
    documents_.removeDocument(nativeId);
    return WorkspaceResult<std::monostate>::ok(std::monostate{});
}

WorkspaceResult<DocumentState> ScriptWorkspace::save(std::string_view id, const std::string& path,
                                                     bool overwrite,
                                                     std::optional<std::uint64_t> revision) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, revision, &error);
    if (index < 0) {
        return WorkspaceResult<DocumentState>::err(std::move(error));
    }
    if (detail::trimScriptWhitespace(path).empty()) {
        return failure<DocumentState>(WorkspaceErrorCode::InvalidArgument,
                                      "The script path is empty.");
    }
    namespace fs = std::filesystem;
    const fs::path destination = detail::pathFromUtf8(path);
    std::error_code ec;
    if (!overwrite && fs::exists(destination, ec)) {
        return failure<DocumentState>(WorkspaceErrorCode::Conflict,
                                      "The destination exists; explicit overwrite is required.");
    }
    Entry& entry = entries_[index];
    const std::string bytes(documents_.findDocument(entry.documentId)->textView());

    // Follow symlinks to the real target so the rename replaces the target
    // file itself, never the link. A relative link target resolves against
    // the link's own directory; the chain is bounded, and a dangling link
    // simply resolves to its (not yet existing) target.
    fs::path resolvedTarget = destination;
    {
        constexpr int kMaxSymlinkHops = 40;
        for (int hop = 0;; ++hop) {
            std::error_code linkEc;
            const fs::file_status linkStatus = fs::symlink_status(resolvedTarget, linkEc);
            if (linkEc || linkStatus.type() != fs::file_type::symlink) {
                break;
            }
            if (hop >= kMaxSymlinkHops) {
                return failure<DocumentState>(WorkspaceErrorCode::Unavailable,
                                              "The script file could not be saved: "
                                              "too many levels of symbolic links");
            }
            const fs::path linkTarget = fs::read_symlink(resolvedTarget, linkEc);
            if (linkEc) {
                return failure<DocumentState>(WorkspaceErrorCode::Unavailable,
                                              "The script file could not be saved: " + linkEc.message());
            }
            if (linkTarget.is_absolute()) {
                resolvedTarget = linkTarget;
            } else {
                const fs::path parent = resolvedTarget.parent_path();
                resolvedTarget = parent.empty() ? linkTarget : parent / linkTarget;
            }
        }
    }
#if !defined(_WIN32)
    // An existing target keeps its permission bits: the temporary file is
    // given them below, before any content is written to it.
    std::error_code statusEc;
    const fs::file_status targetStatus = fs::status(resolvedTarget, statusEc);
    const bool hasTargetPermissions = !statusEc && fs::exists(targetStatus);
    const fs::perms targetPermissions =
        hasTargetPermissions ? targetStatus.permissions() : fs::perms::none;
#endif

    // Atomic write: a temporary file in the real target's directory (the
    // resolved path with a suffix appended stays in that directory), then
    // replace the target.
    fs::path temporary = resolvedTarget;
    temporary += detail::pathFromUtf8(".tmp-" + newUuidText());
    const auto failSave = [&temporary](const std::string& reason) {
        std::error_code removeEc;
        fs::remove(temporary, removeEc);
        return failure<DocumentState>(WorkspaceErrorCode::Unavailable,
                                      "The script file could not be saved: " + reason);
    };
    errno = 0;
    std::FILE* const out = detail::openForWriting(temporary);
    if (!out) {
        const int errorNumber = errno;
        return failSave(errorNumber != 0 ? std::strerror(errorNumber)
                                         : "could not create the temporary file");
    }
#if !defined(_WIN32)
    if (hasTargetPermissions) {
        std::error_code permissionsEc;
        fs::permissions(temporary, targetPermissions, fs::perm_options::replace, permissionsEc);
        if (permissionsEc) {
            std::fclose(out);
            return failSave(permissionsEc.message());
        }
    }
#endif
    errno = 0;
    if (std::fwrite(bytes.data(), 1, bytes.size(), out) != bytes.size() || std::fflush(out) != 0) {
        const int errorNumber = errno;
        std::fclose(out);
        return failSave(errorNumber != 0 ? std::strerror(errorNumber) : "write failed");
    }
    if (std::fclose(out) != 0) {
        return failSave("could not finish writing the temporary file");
    }
    ec.clear();
    fs::rename(temporary, resolvedTarget, ec);
    if (ec) {
        return failSave(ec.message());
    }

    entry.filePath = path;
    entry.savedText = bytes;
    entry.lastModifiedMs = nowMs();
    ++entry.revision;
    if (onChanged_) {
        onChanged_();
    }
    return describe(id);
}

WorkspaceResult<DocumentState> ScriptWorkspace::requireBuild(std::string_view id) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, std::nullopt, &error);
    if (index < 0) {
        return WorkspaceResult<DocumentState>::err(std::move(error));
    }
    if (setBuildDirty(entries_[index], true) && onChanged_) {
        onChanged_();
    }
    return describe(id);
}

bool ScriptWorkspace::requireBuildForAll() {
    bool changed = false;
    for (auto& entry : entries_) {
        if (setBuildDirty(entry, true)) changed = true;
    }
    if (changed && onChanged_) {
        onChanged_();
    }
    return changed;
}

WorkspaceResult<DocumentState> ScriptWorkspace::markBuildSucceeded(std::string_view id,
                                                                   std::uint64_t revision) {
    WorkspaceError error;
    const int index = findIndex(entries_, id, revision, &error);
    if (index < 0) {
        return WorkspaceResult<DocumentState>::err(std::move(error));
    }
    if (setBuildDirty(entries_[index], false) && onChanged_) {
        onChanged_();
    }
    return describe(id);
}

void ScriptWorkspace::setChangeHandler(std::function<void()> handler) {
    onChanged_ = std::move(handler);
}

} // namespace builder::script
