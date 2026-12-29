#include "builder/script/language.hpp"
#include "builder/script/workspace.hpp"

#include "test_support.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using builder::script::DocumentState;
using builder::script::ScriptWorkspace;
using builder::script::WorkspaceErrorCode;

std::string textOf(const ScriptWorkspace& ws, const std::string& id) {
    const auto* doc = ws.document(id);
    return doc ? std::string(doc->textView()) : std::string("<null>");
}

builder::engine::Document* nativeOf(ScriptWorkspace& ws, const std::string& id) {
    return ws.document(id);
}

template <typename T>
bool failedWith(const builder::script::WorkspaceResult<T>& result, WorkspaceErrorCode code,
                const std::string& message) {
    return result.isErr() && result.error().code == code && result.error().message == message;
}

std::size_t directoryEntryCount(const std::filesystem::path& dir) {
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        (void)entry;
        ++count;
    }
    return count;
}

bool isUuidText(const std::string& id) {
    if (id.size() != 36) {
        return false;
    }
    for (std::size_t i = 0; i < id.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') {
                return false;
            }
        } else if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'))) {
            return false;
        }
    }
    return true;
}

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

// --- Port of ScriptDocumentStoreTests::identitySelectionAndBuildConflicts ---
void identitySelectionAndBuildConflicts() {
    ScriptWorkspace ws;
    CHECK(ws.currentIndex() == -1);
    CHECK(ws.currentId().empty());
    CHECK(ws.documents().empty());
    CHECK(failedWith<DocumentState>(ws.describe("missing"), WorkspaceErrorCode::NotFound,
                                    "The script document no longer exists."));
    CHECK(ws.document("missing") == nullptr);

    const auto first = ws.create("first");
    const auto second = ws.create("second");
    CHECK(isUuidText(first.id));
    CHECK(isUuidText(second.id));
    CHECK(first.id != second.id);
    CHECK(first.revision == 1 && second.revision == 1);
    CHECK(!first.modified && !second.modified);
    CHECK(first.dirtySinceBuild && second.dirtySinceBuild);
    CHECK(first.lastModifiedMs == 0);
    CHECK(first.filePath.empty());
    CHECK(ws.currentId() == second.id);
    CHECK(ws.currentIndex() == 1);
    CHECK(ws.documents().size() == 2);
    CHECK(ws.documents()[0].id == first.id && ws.documents()[1].id == second.id);

    int changed = 0;
    ws.setChangeHandler([&] { ++changed; });
    const auto builtSecond = ws.markBuildSucceeded(second.id, second.revision);
    CHECK(builtSecond.isOk());
    CHECK(!builtSecond.value().dirtySinceBuild);
    CHECK(builtSecond.value().revision == second.revision + 1);

    // Re-selecting the current document is a no-op (no dirty marking, no notify).
    const auto reselected = ws.select(second.id);
    CHECK(reselected.isOk());
    CHECK(!reselected.value().dirtySinceBuild);
    CHECK(reselected.value().revision == builtSecond.value().revision);
    CHECK(changed == 1);

    const auto builtFirst = ws.markBuildSucceeded(first.id, first.revision);
    CHECK(builtFirst.isOk());
    CHECK(!builtFirst.value().dirtySinceBuild);
    const auto selected = ws.select(first.id);
    CHECK(selected.isOk());
    CHECK(selected.value().dirtySinceBuild);
    CHECK(selected.value().revision == builtFirst.value().revision + 1);
    CHECK(changed == 3);
    CHECK(ws.currentIndex() == 0);

    const auto before = selected.value();
    const auto edited = ws.replaceText(first.id, "changed", before.revision);
    CHECK(edited.isOk());
    CHECK(edited.value().modified);
    CHECK(edited.value().lastModifiedMs > 0);
    CHECK(failedWith<DocumentState>(ws.markBuildSucceeded(first.id, before.revision),
                                    WorkspaceErrorCode::Conflict, "The script document changed."));
    CHECK(failedWith<DocumentState>(ws.replaceText(first.id, "stale", before.revision),
                                    WorkspaceErrorCode::Conflict, "The script document changed."));
    CHECK(textOf(ws, first.id) == "changed");
    CHECK(failedWith<std::monostate>(ws.remove(first.id, before.revision), WorkspaceErrorCode::Conflict,
                                     "The script document changed."));
    CHECK(changed == 4);

    changed = 0;
    CHECK(ws.remove(first.id).isOk());
    CHECK(ws.currentId() == second.id);
    CHECK(failedWith<DocumentState>(ws.describe(first.id), WorkspaceErrorCode::NotFound,
                                    "The script document no longer exists."));
    const auto successor = ws.describe(second.id);
    CHECK(successor.isOk());
    CHECK(successor.value().dirtySinceBuild);
    CHECK(successor.value().revision == builtSecond.value().revision + 1);
    CHECK(changed == 1);

    const auto last = ws.create("last");
    changed = 0;
    CHECK(ws.remove(last.id).isOk());
    CHECK(ws.currentId() == second.id);
    const auto alreadyDirty = ws.describe(second.id);
    CHECK(alreadyDirty.isOk());
    CHECK(alreadyDirty.value().dirtySinceBuild);
    // Already dirty: the neighbor transition does not advance the revision.
    CHECK(alreadyDirty.value().revision == successor.value().revision);
    CHECK(changed == 1);
    CHECK(failedWith<std::monostate>(ws.remove(second.id), WorkspaceErrorCode::Unavailable,
                                     "The final script document cannot be removed."));
    CHECK(failedWith<DocumentState>(ws.select("missing"), WorkspaceErrorCode::NotFound,
                                    "The script document no longer exists."));
    CHECK(ws.documents().size() == 1);
}

// --- Port of ScriptDocumentStoreTests::atomicPersistenceAndFailures ---
void atomicPersistenceAndFailures() {
    namespace fs = std::filesystem;
    const fs::path dir = unicodeTempDir("persist");  // spaces, Hangul and an emoji in the path
    const std::string dirUtf8 = utf8Path(dir);
    const std::string path = dirUtf8 + "/sample.pgscript";
    const auto savedBytes = [&path] { return readFile(pathFromUtf8(path)); };

    ScriptWorkspace ws;
    const std::string source = builder::script::document::newScriptTemplate()
        + "// \xED\x95\x9C\xEA\xB8\x80\n";  // Korean
    const auto document = ws.create(source);
    const auto saved = ws.save(document.id, path, false, document.revision);
    CHECK(saved.isOk());
    CHECK(!saved.value().modified);
    CHECK(saved.value().filePath == path);
    CHECK(saved.value().revision == document.revision + 1);
    CHECK(saved.value().lastModifiedMs > 0);
    CHECK(savedBytes() == source);
    CHECK(directoryEntryCount(dir) == 1);  // no temporary file left behind

    const auto reopened = ws.importFile(path);
    CHECK(reopened.isOk());
    CHECK(textOf(ws, reopened.value().id) == source);
    CHECK(reopened.value().id != document.id);
    CHECK(ws.currentId() == reopened.value().id);

    const auto edited = ws.replaceText(document.id, "// \xED\x95\x9C\xEA\xB8\x80\r\nupdated\r\n");
    CHECK(edited.isOk());
    const auto dirty = edited.value();
    CHECK(dirty.modified);
    int changed = 0;
    ws.setChangeHandler([&] { ++changed; });

    // Existing destination without overwrite: Conflict, file and state untouched.
    CHECK(failedWith<DocumentState>(ws.save(document.id, path), WorkspaceErrorCode::Conflict,
                                    "The destination exists; explicit overwrite is required."));
    // Missing parent directory: Unavailable, old file intact, no temp file.
    const std::string missingParent = dirUtf8 + "/missing/sub/file.pgscript";
    const auto missingResult = ws.save(document.id, missingParent);
    CHECK(missingResult.isErr());
    CHECK(missingResult.error().code == WorkspaceErrorCode::Unavailable);
    CHECK(startsWith(missingResult.error().message, "The script file could not be saved: "));
    CHECK(savedBytes() == source);
    CHECK(directoryEntryCount(dir) == 1);
    const auto afterRefusals = ws.describe(document.id);
    CHECK(afterRefusals.isOk());
    CHECK(afterRefusals.value().revision == dirty.revision);
    CHECK(afterRefusals.value().modified);
    CHECK(afterRefusals.value().filePath == path);
    CHECK(changed == 0);

    // Stale revision on save: Conflict before anything is written.
    CHECK(failedWith<DocumentState>(ws.save(document.id, path, true, dirty.revision - 1),
                                    WorkspaceErrorCode::Conflict, "The script document changed."));
    CHECK(savedBytes() == source);
    CHECK(changed == 0);

    const auto overwritten = ws.save(document.id, path, true, dirty.revision);
    CHECK(overwritten.isOk());
    CHECK(!overwritten.value().modified);
    CHECK(savedBytes() == "// \xED\x95\x9C\xEA\xB8\x80\nupdated\n");
    CHECK(changed == 1);
    CHECK(directoryEntryCount(dir) == 1);

    // Reimporting the canonical workspace save preserves its text.
    const auto imported = ws.importFile(path);
    CHECK(imported.isOk());
    CHECK(imported.value().id != document.id);
    CHECK(textOf(ws, imported.value().id) == "// \xED\x95\x9C\xEA\xB8\x80\nupdated\n");

    const std::string selected = ws.currentId();
    const std::size_t count = ws.documents().size();
    const std::string missing = dirUtf8 + "/missing.pgscript";
    CHECK(failedWith<DocumentState>(ws.importFile(missing), WorkspaceErrorCode::Unavailable,
                                    "Failed to open file for reading: " + missing));
    CHECK(ws.currentId() == selected);
    CHECK(ws.documents().size() == count);

    CHECK(failedWith<DocumentState>(ws.save(document.id, " "), WorkspaceErrorCode::InvalidArgument,
                                    "The script path is empty."));
    CHECK(failedWith<DocumentState>(ws.importFile(""), WorkspaceErrorCode::InvalidArgument,
                                    "The script path is empty."));
    CHECK(failedWith<DocumentState>(ws.importFile("  \t "), WorkspaceErrorCode::InvalidArgument,
                                    "The script path is empty."));
}

// --- Port of ScriptDocumentStoreTests::coherentNotifications ---
void coherentNotifications() {
    ScriptWorkspace ws;
    int notifications = 0;
    bool observerArmed = false;
    std::string createdId;
    std::uint64_t builtRevision = 0;
    ws.setChangeHandler([&] {
        ++notifications;
        const auto current = ws.describe(ws.currentId());
        CHECK(current.isOk());
        const auto copy = ws.documents();
        CHECK(copy[static_cast<std::size_t>(ws.currentIndex())].id == ws.currentId());
        if (observerArmed) {
            observerArmed = false;
            const auto pending = ws.describe(createdId);
            CHECK(pending.isOk());
            CHECK(pending.value().dirtySinceBuild);
            CHECK(pending.value().revision == builtRevision + 1);
            CHECK(ws.replaceText(createdId, "observer edit", pending.value().revision).isOk());
        }
    });

    const auto created = ws.create("source");
    createdId = created.id;
    CHECK(notifications == 1);

    // DocumentState is a copy: mutating it does not touch the store.
    auto copy = ws.describe(createdId).value();
    copy.filePath = "external";
    CHECK(ws.describe(createdId).value().filePath.empty());
    CHECK(textOf(ws, createdId) == "source");

    // Replacing with the same text is a no-op: no notify, no revision advance.
    const auto same = ws.replaceText(createdId, "source");
    CHECK(same.isOk());
    CHECK(same.value().revision == created.revision);
    CHECK(notifications == 1);

    const auto edited = ws.replaceText(createdId, "edited");
    CHECK(edited.isOk());
    CHECK(notifications == 2);

    const auto built = ws.markBuildSucceeded(createdId, edited.value().revision);
    CHECK(built.isOk());
    builtRevision = built.value().revision;
    const auto builtAgain = ws.markBuildSucceeded(createdId, builtRevision);
    CHECK(builtAgain.isOk());
    CHECK(builtAgain.value().revision == builtRevision);
    CHECK(notifications == 3);

    // A handler can edit the document mid-notification; requireBuild then
    // reports the fresh state (the PG coherentNotifications case).
    observerArmed = true;
    const auto invalidated = ws.requireBuild(createdId);
    CHECK(invalidated.isOk());
    CHECK(textOf(ws, createdId) == "observer edit");
    CHECK(invalidated.value().revision == builtRevision + 2);
    CHECK(notifications == 5);

    const auto stillDirty = ws.requireBuild(createdId);
    CHECK(stillDirty.isOk());
    CHECK(stillDirty.value().revision == invalidated.value().revision);
    CHECK(notifications == 5);
}

// A host-provided CRLF document is edited at the same visible UTF-16 positions
// as its LF equivalent, since the Script Editor view represents one line break.
void normalizedWorkspaceLineEndings() {
    const std::string lf = "// one\n// two\n// three\n// four\n// five\n// six\n// seven\n// eight\n// nine\n// ten\nfor (;;) {x}\n";
    std::string crlf;
    for (char c : lf) {
        if (c == '\n') crlf += '\r';
        crlf += c;
    }
    for (bool replace : {false, true}) {
        ScriptWorkspace ws;
        const auto state = ws.create(replace ? "previous\n" : crlf);
        if (replace) CHECK(ws.replaceText(state.id, crlf, state.revision).isOk());
        auto* doc = nativeOf(ws, state.id);
        CHECK(textOf(ws, state.id) == lf);
        const auto caret = lf.find('{') + 1U;
        const auto selection = doc->utf16SelectionToByte(builder::engine::Utf16Selection{caret, caret});
        const auto edit = doc->cmdEnter(doc->version(), selection);
        CHECK(edit.isOk());
        const std::string entered = lf.substr(0, caret) + "\n" + lf.substr(caret);
        CHECK(textOf(ws, state.id) == entered);
        ws.documentEdited(state.id);
        CHECK(doc->undo(doc->version()).isOk());
        ws.documentEdited(state.id);
        CHECK(textOf(ws, state.id) == lf);
        const auto normalized = ws.describe(state.id).value();
        const auto depth = doc->undoDepth();
        CHECK(ws.replaceText(state.id, crlf, normalized.revision).isOk());
        CHECK(ws.describe(state.id).value().revision == normalized.revision);
        CHECK(doc->undoDepth() == depth);
    }
    for (const auto& sample : {std::pair<std::string, std::string>{"a\r\r\nb", "a\n\nb"},
                               {"a\rb", "a\nb"},
                               {"a\r\nb\nc\rd", "a\nb\nc\nd"}}) {
        ScriptWorkspace ws;
        const auto state = ws.create(sample.first);
        CHECK(textOf(ws, state.id) == sample.second);
        const auto* doc = nativeOf(ws, state.id);
        const auto depth = doc->undoDepth();
        CHECK(ws.replaceText(state.id, sample.first, state.revision).isOk());
        CHECK(ws.describe(state.id).value().revision == state.revision);
        CHECK(doc->undoDepth() == depth);
        CHECK(ws.replaceText(state.id, sample.second, state.revision).isOk());
        CHECK(ws.describe(state.id).value().revision == state.revision);
    }
    ScriptWorkspace ws;
    const auto unicode = ws.create("// \xED\x95\x9C\xEA\xB8\x80\r\nnext\r\n");
    CHECK(textOf(ws, unicode.id) == "// \xED\x95\x9C\xEA\xB8\x80\nnext\n");
    CHECK(!unicode.modified);

    // Standalone document text preserves its original CR and LF bytes.
    const std::string legacy = "one\r\ntwo\rthree\n";
    builder::engine::Document raw(builder::engine::DocumentId{1}, legacy);
    CHECK(raw.textView() == legacy);
    // The existing file loader drops lone CR; loading is not a write.
    const auto dir = unicodeTempDir("line-endings");
    const auto file = dir / "legacy.pgscript";
    {
        std::ofstream out(file, std::ios::binary);
        out << legacy;
    }
    const auto imported = ws.importFile(utf8Path(file));
    CHECK(imported.isOk());
    CHECK(textOf(ws, imported.value().id) == "one\ntwothree\n");
    CHECK(readFile(file) == legacy);
    CHECK(ws.save(imported.value().id, utf8Path(file), true, imported.value().revision).isOk());
    CHECK(readFile(file) == "one\ntwothree\n");
}

void replaceTextRanges() {
    using builder::engine::Selection;
    // One replaceText = one undo step over the smallest changed range. The
    // undo outcome's selection is the replaced old range, the redo outcome's
    // is the end of the replacement: both pin the range exactly.
    const auto checkRange = [](const std::string& oldText, const std::string& newText,
                               std::size_t undoStart, std::size_t undoEnd, std::size_t redoCaret) {
        ScriptWorkspace ws;
        const auto state = ws.create(oldText);
        auto* doc = nativeOf(ws, state.id);
        CHECK(doc->undoDepth() == 0);
        CHECK(ws.replaceText(state.id, newText, state.revision).isOk());
        CHECK(textOf(ws, state.id) == newText);
        CHECK(doc->undoDepth() == 1);  // a single undo step
        const auto undone = doc->undo(doc->version());
        CHECK(undone.isOk());
        CHECK((undone.value().selectionAfter == Selection{undoStart, undoEnd}));
        CHECK(textOf(ws, state.id) == oldText);
        const auto redone = doc->redo(doc->version());
        CHECK(redone.isOk());
        CHECK((redone.value().selectionAfter == Selection{redoCaret, redoCaret}));
        CHECK(textOf(ws, state.id) == newText);
    };

    // The common suffix "world" cannot overlap the prefix, so the minimal
    // range is a pure insertion at 6.
    checkRange("hello world", "hello brave new world", 6, 6, 16);
    checkRange("", "abc", 0, 0, 3);
    checkRange("abc", "", 0, 3, 0);
    // U+D55C -> U+D55D: the common byte prefix ends inside the syllable; the
    // range must cover the whole character, never split it.
    checkRange("a\xED\x95\x9C" "b", "a\xED\x95\x9D" "b", 1, 4, 4);
    // Emoji U+1F600 -> U+1F601: same, for a 4-byte sequence.
    checkRange("a\xF0\x9F\x98\x80" "b", "a\xF0\x9F\x98\x81" "b", 1, 5, 5);
    // U+1F600 -> U+1F640: prefix and suffix both end inside the sequence.
    checkRange("x\xF0\x9F\x98\x80", "x\xF0\x9F\x99\x80", 1, 5, 5);

    // Equal text: no undo step, no revision advance, no notification; a stale
    // revision still conflicts (checked before the equality no-op).
    ScriptWorkspace ws;
    int notifications = 0;
    ws.setChangeHandler([&] { ++notifications; });
    const auto state = ws.create("same");
    notifications = 0;
    auto* doc = nativeOf(ws, state.id);
    const auto same = ws.replaceText(state.id, "same", state.revision);
    CHECK(same.isOk());
    CHECK(same.value().revision == state.revision);
    CHECK(doc->undoDepth() == 0);
    CHECK(notifications == 0);
    CHECK(failedWith<DocumentState>(ws.replaceText(state.id, "same", state.revision + 9),
                                    WorkspaceErrorCode::Conflict, "The script document changed."));
}

void documentEditedNativeEdits() {
    ScriptWorkspace ws;
    int notifications = 0;
    ws.setChangeHandler([&] { ++notifications; });
    const auto state = ws.create("base");
    const auto built = ws.markBuildSucceeded(state.id, state.revision);
    CHECK(built.isOk());
    notifications = 0;
    auto* doc = nativeOf(ws, state.id);

    // A direct native edit does not touch workspace state until reported.
    builder::engine::Edit insert;
    insert.expected = doc->version();
    insert.range = {4, 4};
    insert.replacementUtf8 = "X";
    CHECK(doc->edit(insert).isOk());
    auto shown = ws.describe(state.id).value();
    CHECK(shown.revision == built.value().revision);
    CHECK(!shown.dirtySinceBuild);
    CHECK(shown.modified);  // modified always compares live text with the baseline
    CHECK(notifications == 0);

    ws.documentEdited(state.id);
    shown = ws.describe(state.id).value();
    CHECK(shown.revision == built.value().revision + 1);
    CHECK(shown.dirtySinceBuild);
    CHECK(shown.lastModifiedMs > 0);
    CHECK(notifications == 1);

    // Nothing changed since: cheap no-op, no notify, no revision advance.
    ws.documentEdited(state.id);
    ws.documentEdited("missing");
    CHECK(ws.describe(state.id).value().revision == shown.revision);
    CHECK(notifications == 1);

    // replaceText already records the native revision it produced.
    const auto replaced = ws.replaceText(state.id, "baseXY");
    CHECK(replaced.isOk());
    CHECK(notifications == 2);
    ws.documentEdited(state.id);
    CHECK(notifications == 2);

    // Undo steps: modified returns to false exactly when the baseline returns.
    CHECK(doc->undo(doc->version()).isOk());
    ws.documentEdited(state.id);
    CHECK(textOf(ws, state.id) == "baseX");
    CHECK(ws.describe(state.id).value().modified);
    CHECK(notifications == 3);

    CHECK(doc->undo(doc->version()).isOk());
    ws.documentEdited(state.id);
    CHECK(textOf(ws, state.id) == "base");
    CHECK(!ws.describe(state.id).value().modified);
    CHECK(notifications == 4);

    CHECK(doc->redo(doc->version()).isOk());
    ws.documentEdited(state.id);
    CHECK(ws.describe(state.id).value().modified);
    CHECK(notifications == 5);

    // Native editing commands report the same way.
    const auto beforeCommand = ws.describe(state.id).value();
    CHECK(doc->cmdClosingBrace(doc->version(), builder::engine::Selection{5, 5}).isOk());
    ws.documentEdited(state.id);
    CHECK(ws.describe(state.id).value().revision == beforeCommand.revision + 1);
    CHECK(notifications == 6);
}

void removeNeighborSelection() {
    ScriptWorkspace ws;
    const auto a = ws.create("a");
    const auto b = ws.create("b");
    const auto c = ws.create("c");
    const auto d = ws.create("d");
    const auto builtC = ws.markBuildSucceeded(c.id, c.revision);
    CHECK(builtC.isOk());
    CHECK(!builtC.value().dirtySinceBuild);

    // Removing the current document selects the same index (the next tab).
    CHECK(ws.select(b.id).isOk());
    CHECK(ws.remove(b.id).isOk());
    CHECK(ws.currentId() == c.id);
    CHECK(ws.currentIndex() == 1);
    const auto successor = ws.describe(c.id).value();
    CHECK(successor.dirtySinceBuild);
    CHECK(successor.revision == builtC.value().revision + 1);

    // Removing the last tab selects the new last tab.
    CHECK(ws.select(d.id).isOk());
    CHECK(ws.remove(d.id).isOk());
    CHECK(ws.currentId() == c.id);
    CHECK(ws.currentIndex() == 1);

    // Removing a non-current document keeps the selection and its revision.
    const auto beforeRemove = ws.describe(c.id).value();
    int notifications = 0;
    ws.setChangeHandler([&] { ++notifications; });
    CHECK(ws.remove(a.id).isOk());
    CHECK(ws.currentId() == c.id);
    CHECK(ws.describe(c.id).value().revision == beforeRemove.revision);
    CHECK(notifications == 1);
    CHECK(ws.documents().size() == 1);

    // The final document cannot be removed, even with its current revision.
    const auto last = ws.describe(c.id).value();
    CHECK(failedWith<std::monostate>(ws.remove(c.id, last.revision), WorkspaceErrorCode::Unavailable,
                                     "The final script document cannot be removed."));
}

void atomicSaveWithUnicodeName() {
    const std::filesystem::path dir = unicodeTempDir("atomic-ok");
    const std::string dest = utf8Path(dir) + "/my script \xF0\x9F\x98\x80 (final).pgscript";
    ScriptWorkspace ws;
    const auto state = ws.create("text \xED\x95\x9C\xEA\xB8\x80 \xF0\x9F\x98\x80");
    const auto saved = ws.save(state.id, dest);
    CHECK(saved.isOk());
    CHECK(readFile(pathFromUtf8(dest)) == textOf(ws, state.id));
    CHECK(directoryEntryCount(dir) == 1);
}

void failedSaveKeepsDestinationAndLeavesNoTemp() {
    namespace fs = std::filesystem;
    const fs::path dir = unicodeTempDir("atomic-ro");

    ScriptWorkspace ws;
    int notifications = 0;
    ws.setChangeHandler([&] { ++notifications; });
    const auto state = ws.create("new content");
    notifications = 0;

#if !defined(_WIN32)
    const fs::path sub = dir / pathFromUtf8("ro dir");
    fs::create_directories(sub);
    const fs::path dest = sub / pathFromUtf8("keep.pgscript");
    writeFile(dest, "old content");
    fs::permissions(dest, fs::perms::owner_read | fs::perms::owner_write);
    // The destination file stays writable, but its directory is not: a temp
    // file cannot be created there, so the save must fail and leave the old
    // content intact. An in-place write would have succeeded destructively.
    fs::permissions(sub, fs::perms::owner_read | fs::perms::owner_exec);

    const auto result = ws.save(state.id, utf8Path(dest), true);
    CHECK(result.isErr());
    CHECK(result.error().code == WorkspaceErrorCode::Unavailable);
    CHECK(startsWith(result.error().message, "The script file could not be saved: "));
    CHECK(readFile(dest) == "old content");
    CHECK(directoryEntryCount(sub) == 1);
    fs::permissions(sub, fs::perms::owner_all);
#else
    // Windows: a read-only directory attribute does not stop file creation
    // on NTFS, so make temp creation impossible by putting the destination
    // under a regular file. The save must fail, the file must stay intact,
    // and no temp file may remain.
    const fs::path blocker = dir / pathFromUtf8("blocker.pgscript");
    writeFile(blocker, "old content");
    const fs::path dest = blocker / pathFromUtf8("keep.pgscript");

    const auto result = ws.save(state.id, utf8Path(dest), true);
    CHECK(result.isErr());
    CHECK(result.error().code == WorkspaceErrorCode::Unavailable);
    CHECK(startsWith(result.error().message, "The script file could not be saved: "));
    CHECK(readFile(blocker) == "old content");
    CHECK(directoryEntryCount(dir) == 1);
#endif
    CHECK(notifications == 0);
    const auto shown = ws.describe(state.id).value();
    CHECK(shown.revision == state.revision);
    CHECK(shown.filePath.empty());

    // A directory as the destination: exists (Conflict without overwrite),
    // rename onto it fails with overwrite; either way no temp file remains.
    const fs::path destDir = dir / pathFromUtf8("destdir");
    fs::create_directories(destDir);
    CHECK(failedWith<DocumentState>(ws.save(state.id, utf8Path(destDir)), WorkspaceErrorCode::Conflict,
                                    "The destination exists; explicit overwrite is required."));
    const auto ontoDir = ws.save(state.id, utf8Path(destDir), true);
    CHECK(ontoDir.isErr());
    CHECK(ontoDir.error().code == WorkspaceErrorCode::Unavailable);
    CHECK(fs::is_directory(destDir));
    bool tempLeft = false;
    for (const auto& entry : fs::directory_iterator(dir)) {
        const std::string name = entry.path().filename().string();
        if (name.find(".tmp-") != std::string::npos) {
            tempLeft = true;
        }
    }
    CHECK(!tempLeft);
    CHECK(notifications == 0);
}

void saveThroughSymlinksPreservesTargetAndMode() {
#if !defined(_WIN32)
    namespace fs = std::filesystem;
    const fs::path dir = unicodeTempDir("symlink-save");
    const fs::perms mode0640 = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read;

    const fs::path target = dir / pathFromUtf8("target.pgscript");
    writeFile(target, "old content\n");
    fs::permissions(target, mode0640);

    const fs::path absoluteLink = dir / pathFromUtf8("absolute-link.pgscript");
    fs::create_symlink(target, absoluteLink);
    const fs::path relativeLink = dir / pathFromUtf8("relative-link.pgscript");
    fs::create_symlink(fs::path("target.pgscript"), relativeLink);

    ScriptWorkspace ws;
    const auto document = ws.create("absolute new content\n");
    const auto saved = ws.save(document.id, utf8Path(absoluteLink), true);
    CHECK(saved.isOk());
    if (saved.isOk()) {
        // entry.filePath stays the path the caller passed, not the target.
        CHECK(saved.value().filePath == utf8Path(absoluteLink));
    }
    CHECK(fs::is_symlink(absoluteLink));
    CHECK(readFile(target) == "absolute new content\n");
    CHECK(fs::status(target).permissions() == mode0640);
    CHECK(directoryEntryCount(dir) == 3);  // target + two links, no temp file

    // The no-overwrite conflict rule still applies through the link.
    CHECK(failedWith<DocumentState>(ws.save(document.id, utf8Path(absoluteLink)),
                                    WorkspaceErrorCode::Conflict,
                                    "The destination exists; explicit overwrite is required."));

    const auto relativeDocument = ws.create("relative new content\n");
    CHECK(ws.save(relativeDocument.id, utf8Path(relativeLink), true).isOk());
    CHECK(fs::is_symlink(relativeLink));
    CHECK(readFile(target) == "relative new content\n");
    CHECK(fs::status(target).permissions() == mode0640);
    CHECK(directoryEntryCount(dir) == 3);

    // A dangling link writes its (relative) target and stays a link.
    const fs::path danglingTarget = dir / pathFromUtf8("created-by-dangling.pgscript");
    const fs::path danglingLink = dir / pathFromUtf8("dangling.pgscript");
    fs::create_symlink(fs::path("created-by-dangling.pgscript"), danglingLink);
    const auto danglingDocument = ws.create("dangling content\n");
    CHECK(ws.save(danglingDocument.id, utf8Path(danglingLink)).isOk());
    CHECK(fs::is_symlink(danglingLink));
    CHECK(readFile(danglingTarget) == "dangling content\n");
    CHECK(directoryEntryCount(dir) == 5);  // no temp file remains

    // A symlink loop is an error result, not a replaced link or a hang.
    const fs::path loopA = dir / pathFromUtf8("loop-a.pgscript");
    const fs::path loopB = dir / pathFromUtf8("loop-b.pgscript");
    fs::create_symlink(loopB, loopA);
    fs::create_symlink(loopA, loopB);
    const auto loopDocument = ws.create("loop content\n");
    const auto loopResult = ws.save(loopDocument.id, utf8Path(loopA), true);
    CHECK(loopResult.isErr());
    if (loopResult.isErr()) {
        CHECK(loopResult.error().code == WorkspaceErrorCode::Unavailable);
        CHECK(startsWith(loopResult.error().message, "The script file could not be saved: "));
    }
    CHECK(fs::is_symlink(loopA));
    CHECK(fs::is_symlink(loopB));
    CHECK(directoryEntryCount(dir) == 7);

    // A failed save through a link leaves the target intact and no temp file:
    // the target directory is read-only, so the temp file cannot be created.
    const fs::path sub = dir / pathFromUtf8("ro-target");
    fs::create_directories(sub);
    const fs::path roTarget = sub / pathFromUtf8("keep.pgscript");
    writeFile(roTarget, "old ro content\n");
    fs::permissions(roTarget, mode0640);
    const fs::path roLink = dir / pathFromUtf8("ro-link.pgscript");
    fs::create_symlink(roTarget, roLink);
    fs::permissions(sub, fs::perms::owner_read | fs::perms::owner_exec);
    const auto roDocument = ws.create("must not land\n");
    const auto failed = ws.save(roDocument.id, utf8Path(roLink), true);
    CHECK(failed.isErr());
    if (failed.isErr()) {
        CHECK(failed.error().code == WorkspaceErrorCode::Unavailable);
        CHECK(startsWith(failed.error().message, "The script file could not be saved: "));
    }
    CHECK(fs::is_symlink(roLink));
    CHECK(readFile(roTarget) == "old ro content\n");
    CHECK(fs::status(roTarget).permissions() == mode0640);
    CHECK(directoryEntryCount(sub) == 1);
    CHECK(directoryEntryCount(dir) == 9);
    fs::permissions(sub, fs::perms::owner_all);
    const auto shown = ws.describe(roDocument.id);
    CHECK(shown.isOk());
    if (shown.isOk()) {
        CHECK(shown.value().filePath.empty());
    }
#endif
}

void importFileNormalization() {
    namespace fs = std::filesystem;
    const fs::path dir = unicodeTempDir("import");
    const fs::path file = dir / pathFromUtf8("bom.pgscript");
    const std::string bytes = "\xEF\xBB\xBF" "one\r\ntwo\rthree\n"
                              "\xED\x95\x9C\xEA\xB8\x80\r\n";
    {
        std::ofstream out(file, std::ios::binary);
        out << bytes;
    }
    ScriptWorkspace ws;
    const auto imported = ws.importFile(utf8Path(file));
    CHECK(imported.isOk());
    // BOM stripped; CRLF -> LF; a lone CR is dropped (script::load semantics).
    CHECK(textOf(ws, imported.value().id) == "one\ntwothree\n\xED\x95\x9C\xEA\xB8\x80\n");
    CHECK(!imported.value().modified);
    CHECK(imported.value().dirtySinceBuild);
    CHECK(imported.value().revision == 1);
    CHECK(imported.value().filePath == utf8Path(file));
    CHECK(readFile(file) == bytes);  // Import alone never rewrites the source.

    // A directory path fails to load, and changes nothing.
    const std::string selected = ws.currentId();
    const std::size_t count = ws.documents().size();
    CHECK(ws.importFile(utf8Path(dir)).isErr());
    CHECK(ws.importFile(utf8Path(dir)).error().code == WorkspaceErrorCode::Unavailable);
    CHECK(ws.currentId() == selected);
    CHECK(ws.documents().size() == count);

    // Neither does a file in another encoding: CP949 and UTF-16 "\uD55C\uAE00".
    for (const std::string& other : {std::string("// \xC7\xD1\xB1\xDB\n"),
                                     std::string("\xFF\xFE\x5C\xD5\x00\xAE", 6)}) {
        {
            std::ofstream out(file, std::ios::binary);
            out << other;
        }
        const auto refused = ws.importFile(utf8Path(file));
        CHECK(refused.isErr());
        CHECK(refused.error().code == WorkspaceErrorCode::Unavailable);
        CHECK(refused.error().message.find("not UTF-8") != std::string::npos);
        CHECK(ws.currentId() == selected);
        CHECK(ws.documents().size() == count);
    }
#if defined(__linux__)
    // A regular file that opens, but whose first read fails.
    const auto unreadable = ws.importFile("/proc/self/mem");
    CHECK(unreadable.isErr());
    CHECK(unreadable.error().message.find("whole file") != std::string::npos);
    CHECK(ws.documents().size() == count);
#endif
}

void dialectAssignment() {
    ScriptWorkspace ws;
    const auto state = ws.create("code");
    const auto& dialect = ws.document(state.id)->dialect();
    CHECK(dialect.blockMarkers.size() == 2);
    CHECK(dialect.blockMarkers[0].open == "@init");
    CHECK(dialect.blockMarkers[0].close == "@endinit");
    CHECK(dialect.commentDirectives.size() == 1);
    CHECK(dialect.commentDirectives[0].token == "@interactive");
    CHECK(std::find(dialect.emphasizedCalls.begin(), dialect.emphasizedCalls.end(), "checkpoint")
          != dialect.emphasizedCalls.end());
    CHECK(std::find(dialect.emphasizedCalls.begin(), dialect.emphasizedCalls.end(), "show")
          == dialect.emphasizedCalls.end());

    // An explicit dialect replaces the default on every document.
    auto empty = std::make_shared<builder::engine::EditingDialect>();
    ScriptWorkspace custom(empty);
    const auto customState = custom.create("code");
    CHECK(custom.document(customState.id)->dialect().blockMarkers.empty());
    CHECK(custom.document(customState.id)->dialect().commentDirectives.empty());

    // Explicit nullptr selects the script dialect, like the default.
    ScriptWorkspace nullDialect(nullptr);
    const auto nullState = nullDialect.create("code");
    CHECK(nullDialect.document(nullState.id)->dialect().blockMarkers.size() == 2);
}

void idsAreUniqueUuidText() {
    ScriptWorkspace ws;
    std::vector<std::string> ids;
    for (int i = 0; i < 50; ++i) {
        ids.push_back(ws.create("doc").id);
    }
    std::sort(ids.begin(), ids.end());
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
    for (const auto& id : ids) {
        CHECK(isUuidText(id));
    }
    CHECK(ws.documents().size() == 50);
    CHECK(ws.currentId() == ws.documents().back().id);
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--line-endings") {
        normalizedWorkspaceLineEndings();
        return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    normalizedWorkspaceLineEndings();
    identitySelectionAndBuildConflicts();
    atomicPersistenceAndFailures();
    coherentNotifications();
    replaceTextRanges();
    documentEditedNativeEdits();
    removeNeighborSelection();
    atomicSaveWithUnicodeName();
    failedSaveKeepsDestinationAndLeavesNoTemp();
    saveThroughSymlinksPreservesTargetAndMode();
    importFileNormalization();
    dialectAssignment();
    idsAreUniqueUuidText();

    if (g_failures == 0) {
        std::cout << "workspace_tests: ALL PASSED\n";
        return EXIT_SUCCESS;
    }
    std::cerr << "workspace_tests: " << g_failures << " FAILED\n";
    return EXIT_FAILURE;
}
