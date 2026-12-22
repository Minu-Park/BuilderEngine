#include "builder/engine/document.hpp"
#include "builder/engine/tokenizer.hpp"
#include "builder/engine/utf.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace builder::engine {
// Test-only accessor friended by Document (see document.hpp).
size_t markerRevisitsForTest(const Document& document);
} // namespace builder::engine

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)

std::shared_ptr<const builder::engine::EditingDialect> lifecycleDialect() {
    auto dialect = std::make_shared<builder::engine::EditingDialect>();
    dialect->blockMarkers = {{"@init", "@endinit", "script.lifecycle.init"},
                             {"@release", "@endrelease", "script.lifecycle.release"}};
    return dialect;
}

// Independent oracle for the incrementally maintained per-line state: a
// freshly built Document over the same text (full scan) must agree on the
// line index, block-comment entry state and marker region of every line.
// Prints the first divergence and returns false on mismatch.
bool matchesFreshDocument(const builder::engine::Document& doc) {
    builder::engine::Document fresh(builder::engine::DocumentId{999}, std::string(doc.textView()));
    fresh.setDialect(lifecycleDialect());
    if (fresh.lineCount() != doc.lineCount()) {
        std::cerr << "FAIL fresh-document lineCount: edited=" << doc.lineCount()
                  << " fresh=" << fresh.lineCount() << "\n";
        return false;
    }
    for (size_t i = 0; i < doc.lineCount(); ++i) {
        const auto editedInfo = doc.lineInfo(i);
        const auto freshInfo = fresh.lineInfo(i);
        const bool lineOk = editedInfo.byteStart == freshInfo.byteStart
            && editedInfo.byteEnd == freshInfo.byteEnd
            && editedInfo.breakByteLen == freshInfo.breakByteLen
            && editedInfo.utf16Start == freshInfo.utf16Start
            && editedInfo.utf16End == freshInfo.utf16End;
        const bool blockOk = doc.lineStartsInBlockComment(i) == fresh.lineStartsInBlockComment(i);
        const bool markerOk = doc.lineMarkerRegion(i) == fresh.lineMarkerRegion(i);
        if (!lineOk || !blockOk || !markerOk) {
            std::cerr << "FAIL fresh-document mismatch at line " << i << ": ["
                      << doc.lineTextView(i) << "] lineOk=" << lineOk
                      << " editedBlock=" << doc.lineStartsInBlockComment(i)
                      << " freshBlock=" << fresh.lineStartsInBlockComment(i)
                      << " editedMarker=" << doc.lineMarkerRegion(i)
                      << " freshMarker=" << fresh.lineMarkerRegion(i) << "\n";
            return false;
        }
    }
    return true;
}

void testUtfConversions() {
    // ASCII + 2-byte (U+00E9) + combining mark (e + U+0301) + 3-byte Korean (U+D55C) + 4-byte emoji (U+1F600) + CRLF
    const std::string text = "a\xC3\xA9" "e\xCC\x81" "\xED\x95\x9C" "\xF0\x9F\x98\x80\r\nend";
    // Breakdown:
    // "a"          : bytes 0..1  (1), utf16 0..1 (1)
    // "\xC3\xA9"   : bytes 1..3  (2), utf16 1..2 (1)
    // "e"          : bytes 3..4  (1), utf16 2..3 (1)
    // "\xCC\x81"   : bytes 4..6  (2), utf16 3..4 (1)  [combining acute accent]
    // "\xED\x95\x9C": bytes 6..9 (3), utf16 4..5 (1)  [Korean '한']
    // "\xF0\x9F\x98\x80": bytes 9..13 (4), utf16 5..7 (2) [surrogate pair]
    // "\r\n"       : bytes 13..15 (2), utf16 7..9 (2)
    // "end"        : bytes 15..18 (3), utf16 9..12 (3)
    EXPECT(text.size() == 18);
    EXPECT(builder::engine::utf8ToUtf16Length(text) == 12);

    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 0) == 0);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 1) == 1);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 3) == 2);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 4) == 3);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 6) == 4);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 9) == 5);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 13) == 7);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 15) == 9);
    EXPECT(builder::engine::utf8ByteToUtf16Index(text, 18) == 12);

    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 0) == 0);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 1) == 1);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 2) == 3);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 3) == 4);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 4) == 6);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 5) == 9);
    // Low surrogate snaps to start of 4-byte codepoint
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 6) == 9);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 7) == 13);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 8) == 14);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 9) == 15);
    EXPECT(builder::engine::utf16IndexToUtf8Byte(text, 12) == 18);

    // Verify Document indexed byteToUtf16 / utf16ToByte matches full-scan at every single offset.
    builder::engine::Document doc(builder::engine::DocumentId{1}, text);
    EXPECT(doc.lineCount() == 2);
    EXPECT(doc.lineInfo(0).breakByteLen == 2);
    EXPECT(doc.lineTextView(0) == "a\xC3\xA9" "e\xCC\x81" "\xED\x95\x9C" "\xF0\x9F\x98\x80");
    EXPECT(doc.lineTextView(1) == "end");
    for (size_t b = 0; b <= text.size(); ++b) {
        EXPECT(doc.byteToUtf16(b) == builder::engine::utf8ByteToUtf16Index(text, b));
    }
    for (size_t u = 0; u <= 12; ++u) {
        EXPECT(doc.utf16ToByte(u) == builder::engine::utf16IndexToUtf8Byte(text, u));
    }
}

void testStaleRevisionAndMultiLineEdits() {
    builder::engine::Document doc(builder::engine::DocumentId{42}, "line1\r\nline2\r\nline3");
    const auto v1 = doc.version();
    EXPECT(v1.revision == 1);
    EXPECT(doc.lineCount() == 3);

    // Stale revision rejected
    auto stale = doc.edit(builder::engine::Edit{
        builder::engine::DocumentVersion{builder::engine::DocumentId{42}, 99},
        builder::engine::ByteRange{0, 0},
        "x",
        std::nullopt,
        std::nullopt,
    });
    EXPECT(stale.isErr());
    EXPECT(stale.error().code == builder::engine::EditErrorCode::StaleRevision);

    // Wrong DocumentId rejected
    auto wrongId = doc.edit(builder::engine::Edit{
        builder::engine::DocumentVersion{builder::engine::DocumentId{7}, 1},
        builder::engine::ByteRange{0, 0},
        "x",
        std::nullopt,
        std::nullopt,
    });
    EXPECT(wrongId.isErr());
    EXPECT(wrongId.error().code == builder::engine::EditErrorCode::UnknownDocument);

    // Multi-line edit across CRLF boundary inserting emoji + combining mark + newlines
    auto res = doc.edit(builder::engine::Edit{
        v1,
        builder::engine::ByteRange{4, 14}, // "1\r\nline2\r\n"
        "A\r\n\xF0\x9F\x98\x80" "e\xCC\x81\r\nB\r\n",
        std::nullopt,
        std::nullopt,
    });
    EXPECT(res.isOk());
    EXPECT(doc.revision() == 2);
    EXPECT(doc.textView() == "lineA\r\n\xF0\x9F\x98\x80" "e\xCC\x81\r\nB\r\nline3");
    EXPECT(doc.lineCount() == 4);

    // Verify indexed UTF conversions stay exact after multi-line CRLF + surrogate edit
    const std::string_view tv = doc.textView();
    for (size_t b = 0; b <= tv.size(); ++b) {
        EXPECT(doc.byteToUtf16(b) == builder::engine::utf8ByteToUtf16Index(tv, b));
    }
    for (size_t u = 0; u <= doc.utf16Length(); ++u) {
        EXPECT(doc.utf16ToByte(u) == builder::engine::utf16IndexToUtf8Byte(tv, u));
    }

    // Old revision v1 is now rejected
    auto staleAfterEdit = doc.edit(builder::engine::Edit{
        v1, builder::engine::ByteRange{0, 0}, "z", std::nullopt, std::nullopt});
    EXPECT(staleAfterEdit.isErr());
    EXPECT(staleAfterEdit.error().code == builder::engine::EditErrorCode::StaleRevision);

    // Undo restores exact original text and increments revision monotonically
    auto undone = doc.undo(doc.version());
    EXPECT(undone.isOk());
    EXPECT(doc.revision() == 3);
    EXPECT(doc.textView() == "line1\r\nline2\r\nline3");
    EXPECT(doc.lineCount() == 3);

    // Redo restores edited text
    auto redone = doc.redo(doc.version());
    EXPECT(redone.isOk());
    EXPECT(doc.revision() == 4);
    EXPECT(doc.textView() == "lineA\r\n\xF0\x9F\x98\x80" "e\xCC\x81\r\nB\r\nline3");
}

void testSoftTabAndSelectionIndentOutdent() {
    builder::engine::Document doc(builder::engine::DocumentId{2}, "ab\n  cd\n\tef\nend");

    // Soft tab at col 2 ("ab|") -> inserts 2 spaces to reach col 4
    auto r1 = doc.cmdTab(doc.version(), builder::engine::Selection{2, 2});
    EXPECT(r1.isOk());
    EXPECT(doc.lineTextView(0) == "ab  ");
    EXPECT(r1.value().selectionAfter == (builder::engine::Selection{4, 4}));

    // Undo single soft tab
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(doc.textView() == "ab\n  cd\n\tef\nend");

    // Multi-line selection Tab: select lines 0..2 ending right at start of line 3 ("end")
    // Line 3 must NOT be indented (exact QCodeEditor boundary rule).
    const size_t line3Start = doc.lineInfo(3).byteStart;
    auto r2 = doc.cmdTab(doc.version(), builder::engine::Selection{1, line3Start});
    EXPECT(r2.isOk());
    EXPECT(doc.textView() == "    ab\n      cd\n    \tef\nend");
    EXPECT(doc.undoDepth() == 1);

    // Undo multi-line indent in ONE step
    auto u2 = doc.undo(doc.version());
    EXPECT(u2.isOk());
    EXPECT(doc.textView() == "ab\n  cd\n\tef\nend");
    EXPECT(u2.value().selectionAfter == (builder::engine::Selection{1, line3Start}));
    EXPECT(doc.undoDepth() == 0);

    // Redo then Shift+Tab over lines 0..2 as ONE undo step
    EXPECT(doc.redo(doc.version()).isOk());
    const auto selAfterIndent = r2.value().selectionAfter;
    auto r3 = doc.cmdShiftTab(doc.version(), selAfterIndent);
    EXPECT(r3.isOk());
    EXPECT(r3.value().changed);
    EXPECT(doc.textView() == "ab\n  cd\n\tef\nend");

    // Shift+Tab again removes partial spaces ("  " -> "") and single literal "\t" (4 cols -> ""), leaving "ab" untouched
    auto r4 = doc.cmdShiftTab(doc.version(), r3.value().selectionAfter);
    EXPECT(r4.isOk());
    EXPECT(r4.value().changed);
    EXPECT(doc.textView() == "ab\ncd\nef\nend");

    // Undo r4 in ONE step restores "  cd" and "\tef"
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(doc.textView() == "ab\n  cd\n\tef\nend");

    // Shift+Tab on line with no indentation is a no-op (revision unchanged)
    const auto revBeforeNoop = doc.revision();
    auto noop = doc.cmdShiftTab(doc.version(), builder::engine::Selection{0, 0});
    EXPECT(noop.isOk());
    EXPECT(!noop.value().changed);
    EXPECT(doc.revision() == revBeforeNoop);
}

void testEnterAndClosingBrace() {
    // Enter inherits ONLY leading whitespace; opening brace does NOT add indentation.
    builder::engine::Document doc(builder::engine::DocumentId{3}, "    if (ok) {");
    const size_t endPos = doc.byteLength();
    auto r1 = doc.cmdEnter(doc.version(), builder::engine::Selection{endPos, endPos});
    EXPECT(r1.isOk());
    EXPECT(doc.textView() == "    if (ok) {\n    ");
    EXPECT(r1.value().selectionAfter == (builder::engine::Selection{doc.byteLength(), doc.byteLength()}));

    // Typing '}' on indentation-only line dedents one level then inserts '}' in ONE undo step.
    bool didDedent = false;
    auto r2 = doc.cmdClosingBrace(doc.version(), r1.value().selectionAfter, &didDedent);
    EXPECT(r2.isOk());
    EXPECT(didDedent);
    EXPECT(doc.textView() == "    if (ok) {\n}");
    EXPECT(doc.undoDepth() == 2);

    // One undo reverts BOTH the '}' insertion and the dedent!
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(doc.textView() == "    if (ok) {\n    ");

    // Enter with cursor inside leading whitespace inherits only whitespace before cursor
    auto r3 = doc.cmdEnter(doc.version(), builder::engine::Selection{2, 2});
    EXPECT(r3.isOk());
    EXPECT(doc.lineTextView(0) == "  ");
    EXPECT(doc.lineTextView(1) == "    if (ok) {");

    // '}' on non-whitespace-only line does NOT dedent
    builder::engine::Document doc2(builder::engine::DocumentId{4}, "    x");
    bool didDedent2 = true;
    auto r4 = doc2.cmdClosingBrace(doc2.version(), builder::engine::Selection{5, 5}, &didDedent2);
    EXPECT(r4.isOk());
    EXPECT(!didDedent2);
    EXPECT(doc2.textView() == "    x}");
}

void testLifecycleMarkerExpansion() {
    // @init + Enter inserts empty body row at marker indent + @endinit as ONE undo step
    builder::engine::Document doc(builder::engine::DocumentId{5}, "    @init");
    doc.setDialect(lifecycleDialect());
    auto r1 = doc.cmdEnter(doc.version(), builder::engine::Selection{9, 9});
    EXPECT(r1.isOk());
    EXPECT(doc.textView() == "    @init\n    \n    @endinit");
    EXPECT(r1.value().selectionAfter == (builder::engine::Selection{14, 14})); // end of "    " body row
    EXPECT(doc.undoDepth() == 1);

    // One undo removes both body row and @endinit
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(doc.textView() == "    @init");

    // Existing @endinit below must NOT be duplicated
    builder::engine::Document docDup(builder::engine::DocumentId{6}, "  @init\n  int a = 1;\n  @endinit");
    docDup.setDialect(lifecycleDialect());
    auto r2 = docDup.cmdEnter(docDup.version(), builder::engine::Selection{7, 7});
    EXPECT(r2.isOk());
    EXPECT(docDup.textView() == "  @init\n  \n  int a = 1;\n  @endinit");

    // @release + Enter -> @endrelease
    builder::engine::Document docRel(builder::engine::DocumentId{7}, "@release");
    docRel.setDialect(lifecycleDialect());
    auto r3 = docRel.cmdEnter(docRel.version(), builder::engine::Selection{8, 8});
    EXPECT(r3.isOk());
    EXPECT(docRel.textView() == "@release\n\n@endrelease");
    EXPECT(r3.value().selectionAfter == (builder::engine::Selection{9, 9}));
    EXPECT(docRel.undo(docRel.version()).isOk());
    EXPECT(docRel.textView() == "@release");

    // Without a dialect the same line is plain C++: Enter only breaks the line.
    builder::engine::Document plain(builder::engine::DocumentId{100}, "@init");
    auto r4 = plain.cmdEnter(plain.version(), builder::engine::Selection{5, 5});
    EXPECT(r4.isOk());
    EXPECT(plain.textView() == "@init\n");
}

void testTokenizerAndStaleSpans() {
    const std::string src =
        "#include <vector>\n"
        "@init\n"
        "int x = 42; // comment\n"
        "/* multi\n"
        "   int notKeyword = 99; */\n"
        "cv::Mat m = load(\"hi\");\n"
        "@endinit\n"
        "@release\n"
        "@endrelease";
    builder::engine::Document doc(builder::engine::DocumentId{8}, src);
    doc.setDialect(lifecycleDialect());
    const auto v = doc.version();

    // Line 0: #include
    auto l0 = builder::engine::tokenizeLine(doc, v, 0);
    EXPECT(l0.has_value());
    EXPECT(l0->version == v);
    EXPECT(!l0->spans.empty() && l0->spans[0].kind == builder::engine::TokenKind::Preprocessor);

    // Line 1: @init -> BlockMarker with markerIndex 0
    auto l1 = builder::engine::tokenizeLine(doc, v, 1);
    EXPECT(l1.has_value() && l1->spans.size() == 1
           && l1->spans[0].kind == builder::engine::TokenKind::BlockMarker
           && l1->spans[0].markerIndex == 0);

    // Line 2: int (Keyword), 42 (Number), // comment (Comment)
    auto l2 = builder::engine::tokenizeLine(doc, v, 2);
    EXPECT(l2.has_value() && l2->spans.size() == 3);
    EXPECT(l2->spans[0].kind == builder::engine::TokenKind::Keyword);
    EXPECT(l2->spans[1].kind == builder::engine::TokenKind::Number);
    EXPECT(l2->spans[2].kind == builder::engine::TokenKind::Comment);

    // Line 4: inside block comment -> single Comment span, no Keyword/Number
    auto l4 = builder::engine::tokenizeLine(doc, v, 4);
    EXPECT(l4.has_value() && l4->startsInBlockComment && !l4->endsInBlockComment);
    EXPECT(l4->spans.size() == 1 && l4->spans[0].kind == builder::engine::TokenKind::Comment);

    // Line 5: cv (NamespaceType), Mat (NamespaceType), load (FunctionCall), "hi" (String)
    auto l5 = builder::engine::tokenizeLine(doc, v, 5);
    EXPECT(l5.has_value() && l5->spans.size() == 4);
    EXPECT(l5->spans[0].kind == builder::engine::TokenKind::NamespaceType);
    EXPECT(l5->spans[1].kind == builder::engine::TokenKind::NamespaceType);
    EXPECT(l5->spans[2].kind == builder::engine::TokenKind::FunctionCall);
    EXPECT(l5->spans[3].kind == builder::engine::TokenKind::String);

    // Line 7 & 8: @release / @endrelease -> BlockMarker with markerIndex 1
    auto l7 = builder::engine::tokenizeLine(doc, v, 7);
    auto l8 = builder::engine::tokenizeLine(doc, v, 8);
    EXPECT(l7.has_value() && l7->spans.size() == 1
           && l7->spans[0].kind == builder::engine::TokenKind::BlockMarker
           && l7->spans[0].markerIndex == 1);
    EXPECT(l8.has_value() && l8->spans.size() == 1
           && l8->spans[0].kind == builder::engine::TokenKind::BlockMarker
           && l8->spans[0].markerIndex == 1);

    // Stale revision returns std::nullopt
    auto stale = builder::engine::tokenizeLine(doc, builder::engine::DocumentVersion{v.id, v.revision + 1}, 0);
    EXPECT(!stale.has_value());

    // Edit closes block comment earlier -> line 4 is no longer in block comment!
    const size_t commentEndOfLine3 = doc.lineInfo(3).byteEnd;
    auto edited = doc.edit(builder::engine::Edit{
        v, builder::engine::ByteRange{commentEndOfLine3, commentEndOfLine3}, "*/", std::nullopt, std::nullopt});
    EXPECT(edited.isOk());
    auto l4After = builder::engine::tokenizeLine(doc, doc.version(), 4);
    EXPECT(l4After.has_value() && !l4After->startsInBlockComment);
    EXPECT(l4After->spans.size() >= 2 && l4After->spans[0].kind == builder::engine::TokenKind::Keyword);
}

void testWorkspaceMultiDocumentIsolation() {
    builder::engine::Workspace ws;
    const auto id1 = ws.createDocument("doc1");
    const auto id2 = ws.createDocument("doc2");
    auto* d1 = ws.findDocument(id1);
    auto* d2 = ws.findDocument(id2);
    EXPECT(d1 != nullptr && d2 != nullptr);

    EXPECT(d1->edit(builder::engine::Edit{d1->version(), {4, 4}, "_edited", std::nullopt, std::nullopt}).isOk());
    EXPECT(d1->textView() == "doc1_edited");
    EXPECT(d2->textView() == "doc2");
    EXPECT(d1->undoDepth() == 1);
    EXPECT(d2->undoDepth() == 0);
    EXPECT(d2->undo(d2->version()).isErr());
}

void testTypingCoalescing() {
    using namespace builder::engine;
    Document doc(DocumentId{9}, "ab\n");
    auto type = [&](size_t pos, const char* t) {
        Edit e{doc.version(), {pos, pos}, t, std::nullopt, std::nullopt};
        e.coalesce = true;
        return doc.edit(e);
    };
    EXPECT(type(2, "c").isOk());
    EXPECT(type(3, "d").isOk());
    EXPECT(type(4, "e").isOk());
    EXPECT(doc.textView() == "abcde\n");
    EXPECT(doc.undoDepth() == 1);
    // Backspace run coalesces separately.
    Edit bs{doc.version(), {4, 5}, "", std::nullopt, std::nullopt}; bs.coalesce = true;
    EXPECT(doc.edit(bs).isOk());
    Edit bs2{doc.version(), {3, 4}, "", std::nullopt, std::nullopt}; bs2.coalesce = true;
    EXPECT(doc.edit(bs2).isOk());
    EXPECT(doc.textView() == "abc\n");
    EXPECT(doc.undoDepth() == 2);
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(doc.textView() == "abcde\n");
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(doc.textView() == "ab\n");
    EXPECT(doc.redo(doc.version()).isOk());
    EXPECT(doc.textView() == "abcde\n");
    // After undo/redo, a new typed char must not merge into the redone step.
    EXPECT(type(5, "f").isOk());
    EXPECT(doc.undoDepth() == 2);
    // A non-contiguous insertion starts a new step; newline never coalesces.
    EXPECT(type(0, "x").isOk());
    EXPECT(type(1, "\n").isOk());
    EXPECT(doc.undoDepth() == 4);
    // Uncoalesced edits never merge.
    EXPECT(doc.edit(Edit{doc.version(), {0, 0}, "y", std::nullopt, std::nullopt}).isOk());
    EXPECT(doc.edit(Edit{doc.version(), {1, 1}, "z", std::nullopt, std::nullopt}).isOk());
    EXPECT(doc.undoDepth() == 6);
}

void testLineMarkerRegions() {
    using namespace builder::engine;
    const size_t none = Document::kNoMarker;
    // Marker lines take their own marker; lines between take the
    // lowest-indexed open marker (earlier markers win while nested).
    Document doc(DocumentId{40},
                 "@init\n"
                 "int a;\n"
                 "  @release\n"
                 "int b;\n"
                 "@endrelease\n"
                 "int c;\n"
                 "@endinit\n"
                 "int d;\n"
                 "@endrelease\n"
                 "int e;");
    doc.setDialect(lifecycleDialect());
    EXPECT(doc.lineMarkerRegion(0) == 0);    // @init opener
    EXPECT(doc.lineMarkerRegion(1) == 0);
    EXPECT(doc.lineMarkerRegion(2) == 1);    // @release opener takes its own marker
    EXPECT(doc.lineMarkerRegion(3) == 0);    // both open: earlier marker wins
    EXPECT(doc.lineMarkerRegion(4) == 1);    // @endrelease closer takes its own marker
    EXPECT(doc.lineMarkerRegion(5) == 0);    // @init still open
    EXPECT(doc.lineMarkerRegion(6) == 0);    // @endinit closer
    EXPECT(doc.lineMarkerRegion(7) == none); // closers close their region
    EXPECT(doc.lineMarkerRegion(8) == 1);    // unmatched closer line is its own marker
    EXPECT(doc.lineMarkerRegion(9) == none);
    EXPECT(doc.lineMarkerRegion(99) == none);

    // Case-sensitive, surrounding whitespace ignored; no dialect: no regions.
    Document plain(DocumentId{41}, " @INIT \nx\n\t@init\t\ny");
    EXPECT(plain.lineMarkerRegion(0) == none);
    EXPECT(plain.lineMarkerRegion(2) == none);
    plain.setDialect(lifecycleDialect());
    EXPECT(plain.lineMarkerRegion(0) == none); // @INIT is not @init
    EXPECT(plain.lineMarkerRegion(1) == none);
    EXPECT(plain.lineMarkerRegion(2) == 0);
    EXPECT(plain.lineMarkerRegion(3) == 0);
    plain.setDialect(nullptr);
    EXPECT(plain.lineMarkerRegion(2) == none);

    // An ordinary edit in the middle of a 10k-line region revisits O(1) lines.
    std::string bigText = "@init\n";
    for (int i = 0; i < 9997; ++i) {
        bigText += "int v" + std::to_string(i) + ";\n";
    }
    bigText += "@endinit\nint tail;";
    Document big(DocumentId{42}, bigText);
    big.setDialect(lifecycleDialect());
    EXPECT(big.lineMarkerRegion(5000) == 0);
    EXPECT(big.lineMarkerRegion(big.lineCount() - 2) == 0); // @endinit
    EXPECT(big.lineMarkerRegion(big.lineCount() - 1) == none);
    const size_t before = builder::engine::markerRevisitsForTest(big);
    const size_t midStart = big.lineInfo(5000).byteStart;
    auto edited = big.edit(Edit{big.version(), {midStart + 4, midStart + 4}, "x", std::nullopt, std::nullopt});
    EXPECT(edited.isOk());
    const size_t delta = builder::engine::markerRevisitsForTest(big) - before;
    EXPECT(delta <= 4);
    EXPECT(big.lineMarkerRegion(5000) == 0);
    EXPECT(big.lineMarkerRegion(big.lineCount() - 1) == none);

    // Removing the opener closes the region for the lines that followed it.
    auto removed = big.edit(Edit{big.version(), {0, 6}, "", std::nullopt, std::nullopt}); // "@init\n"
    EXPECT(removed.isOk());
    EXPECT(big.lineMarkerRegion(0) == none);
    EXPECT(big.lineMarkerRegion(4999) == none);
    EXPECT(big.lineMarkerRegion(big.lineCount() - 2) == 0); // closer line still its own

    // Inserting an opener opens a region until its closer.
    Document ins(DocumentId{43}, "a\nb\nc\n@endinit\nd");
    ins.setDialect(lifecycleDialect());
    EXPECT(ins.lineMarkerRegion(2) == none);
    const size_t at = ins.lineInfo(2).byteStart;
    EXPECT(ins.edit(Edit{ins.version(), {at, at}, "@init\n", std::nullopt, std::nullopt}).isOk());
    EXPECT(ins.lineMarkerRegion(1) == none);
    EXPECT(ins.lineMarkerRegion(2) == 0);
    EXPECT(ins.lineMarkerRegion(3) == 0);
    EXPECT(ins.lineMarkerRegion(4) == 0); // @endinit
    EXPECT(ins.lineMarkerRegion(5) == none);
    // Undo restores the pre-insert regions.
    EXPECT(ins.undo(ins.version()).isOk());
    EXPECT(ins.lineMarkerRegion(2) == none);
}

void testBlockCommentStatesAfterMultiLinePaste() {
    using namespace builder::engine;
    std::string text;
    for (int i = 0; i < 10; ++i) {
        text += "int v" + std::to_string(i) + ";\n";
    }
    Document doc(DocumentId{44}, text);
    doc.setDialect(lifecycleDialect());
    const size_t at = doc.lineInfo(5).byteStart;
    auto pasted = doc.edit(Edit{doc.version(), {at, at},
                                "a;\nb;\nc;\nd;\n/* note\nmore\nend */\nq;\n",
                                std::nullopt, std::nullopt});
    EXPECT(pasted.isOk());
    EXPECT(doc.lineCount() == 19);
    EXPECT(!doc.lineStartsInBlockComment(9));  // /* note
    EXPECT(doc.lineStartsInBlockComment(10));  // more
    EXPECT(doc.lineStartsInBlockComment(11));  // end */
    EXPECT(!doc.lineStartsInBlockComment(12)); // q;
    EXPECT(matchesFreshDocument(doc));

    // Undo (a multi-line deletion) and redo (the paste again) take the same
    // splice path in the opposite directions.
    EXPECT(doc.undo(doc.version()).isOk());
    EXPECT(matchesFreshDocument(doc));
    EXPECT(doc.redo(doc.version()).isOk());
    EXPECT(doc.lineStartsInBlockComment(10));
    EXPECT(doc.lineStartsInBlockComment(11));
    EXPECT(!doc.lineStartsInBlockComment(12));
    EXPECT(matchesFreshDocument(doc));
}

void testBlockCommentStatesRandomEditsMatchFreshDocument() {
    using namespace builder::engine;
    const char* tokens[] = {"a", "\n", "\n", "\r\n", "\r", "/*", "*/", "//", "\"", "'",
                            "\xED\x95\x9C", "\xF0\x9F\x98\x80", "@init\n", "@endinit\n",
                            "x\ny\nz\n", "\\", ";"};
    constexpr size_t tokenCount = sizeof(tokens) / sizeof(tokens[0]);
    std::mt19937 rng(20261222);
    const int failuresBefore = g_failures;
    for (int documentIndex = 0; documentIndex < 300 && g_failures == failuresBefore; ++documentIndex) {
        std::string initial;
        for (int i = 0; i < 30; ++i) {
            initial += tokens[rng() % tokenCount];
        }
        Document doc(DocumentId{45}, initial);
        doc.setDialect(lifecycleDialect());
        EXPECT(matchesFreshDocument(doc));
        for (int editIndex = 0; editIndex < 6 && g_failures == failuresBefore; ++editIndex) {
            const size_t len = doc.textView().size();
            const auto snap = [&](size_t pos) {
                while (pos < len && pos > 0
                       && (static_cast<unsigned char>(doc.textView()[pos]) & 0xC0) == 0x80) {
                    --pos;
                }
                return pos;
            };
            size_t start = snap(rng() % (len + 1));
            size_t end = snap(std::min(len, start + rng() % 6));
            if (start > end) {
                std::swap(start, end);
            }
            std::string insertion;
            const size_t insertTokens = rng() % 10;
            for (size_t i = 0; i < insertTokens; ++i) {
                insertion += tokens[rng() % tokenCount];
            }
            auto edited = doc.edit(Edit{doc.version(), {start, end}, insertion,
                                        std::nullopt, std::nullopt});
            if (edited.isErr()) {
                continue;
            }
            const unsigned op = rng() % 5;
            if (op == 0) {
                (void)doc.undo(doc.version());
            } else if (op == 1) {
                (void)doc.undo(doc.version());
                (void)doc.redo(doc.version());
            }
            EXPECT(matchesFreshDocument(doc));
        }
    }
}

} // namespace



int main() {
    testTypingCoalescing();
    testUtfConversions();
    testStaleRevisionAndMultiLineEdits();
    testSoftTabAndSelectionIndentOutdent();
    testEnterAndClosingBrace();
    testLifecycleMarkerExpansion();
    testTokenizerAndStaleSpans();
    testWorkspaceMultiDocumentIsolation();
    testLineMarkerRegions();
    testBlockCommentStatesAfterMultiLinePaste();
    testBlockCommentStatesRandomEditsMatchFreshDocument();

    if (g_failures == 0) {
        std::cout << "core_tests: ALL PASSED\n";
        return EXIT_SUCCESS;
    }
    std::cerr << "core_tests: " << g_failures << " FAILED\n";
    return EXIT_FAILURE;
}
