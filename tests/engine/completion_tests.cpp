#include "builder/engine/completion.hpp"
#include "builder/engine/document.hpp"
#include "builder/engine/tokenizer.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace builder::engine;

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)

void expectStrEq(std::string_view actual, std::string_view expected, const char* expr, int line) {
    if (actual != expected) {
        std::cerr << "FAIL at line " << line << ": " << expr << "\n  actual:   [" << actual
                  << "]\n  expected: [" << expected << "]\n";
        ++g_failures;
    }
}

#define EXPECT_STR(actual, expected) expectStrEq((actual), (expected), #actual " == " #expected, __LINE__)

CompletionCandidate cand(std::string insert, std::string annotation = {}, std::string kind = {}) {
    return CompletionCandidate{std::move(insert), std::move(annotation), std::move(kind)};
}

std::vector<std::string> insertsOf(const std::vector<CompletionCandidate>& candidates) {
    std::vector<std::string> result;
    for (const CompletionCandidate& c : candidates) {
        result.push_back(c.insertText);
    }
    return result;
}

std::vector<std::string> symbolsAt(const std::vector<CompletionCandidate>& candidates,
                                   const std::vector<std::size_t>& indices) {
    std::vector<std::string> result;
    for (const std::size_t i : indices) {
        result.push_back(candidates.at(i).insertText);
    }
    return result;
}

// The legacy CodeEditorTests consumer dialect.
EditingDialect legacyDialect() {
    EditingDialect dialect;
    dialect.blockMarkers = {{"@setup", "@endsetup", "test.setup"},
                            {"@teardown", "@endteardown", "test.teardown"}};
    dialect.emphasizedCalls = {"publish"};
    dialect.emphasizedCallRole = "test.call.emphasized";
    CommentDirective tunable;
    tunable.token = "@tunable";
    tunable.highlightPattern = "@tunable(?:-range)?(?:\\([^)]*\\))?";
    tunable.argumentPrefix = "@tunable-range(";
    tunable.tabExpansion = "-range()";
    tunable.tabExpansionCursorOffset = -1;
    dialect.commentDirectives = {tunable};
    return dialect;
}

EditingDialect scriptDialect() {
    EditingDialect dialect;
    dialect.blockMarkers = {{"@init", "@endinit", "script.lifecycle.init"},
                            {"@release", "@endrelease", "script.lifecycle.release"}};
    dialect.emphasizedCalls = {"publish", "get"};
    dialect.emphasizedCallRole = "script.call.emphasized";
    return dialect;
}

std::shared_ptr<const EditingDialect> sharedDialect(const EditingDialect& dialect) {
    return std::make_shared<const EditingDialect>(dialect);
}

Document makeDoc(DocumentId id, std::string text, const EditingDialect* dialect = nullptr) {
    Document doc(id, std::move(text));
    if (dialect != nullptr) {
        doc.setDialect(sharedDialect(*dialect));
    }
    return doc;
}

void expectTrigger(const CompletionTrigger& actual, CompletionAction action, std::string_view prefix,
                   bool inParentheses, int line) {
    if (actual.action != action || actual.prefix != prefix || actual.inParentheses != inParentheses) {
        std::cerr << "FAIL at line " << line << ": trigger action=" << static_cast<int>(actual.action)
                  << " prefix=[" << actual.prefix << "] inParens=" << actual.inParentheses
                  << " (expected action=" << static_cast<int>(action) << " prefix=[" << prefix
                  << "] inParens=" << inParentheses << ")\n";
        ++g_failures;
    }
}

#define EXPECT_TRIG(actual, action, prefix, inParens) expectTrigger((actual), (action), (prefix), (inParens), __LINE__)

CompletionTrigger classify(std::string_view line, std::string_view typed, bool modifierOnly = false,
                           bool controlOrShift = false, bool otherModifier = false) {
    return classifyKeystroke(line, KeyContext{typed, modifierOnly, controlOrShift, otherModifier});
}

std::size_t countOccurrences(std::string_view text, std::string_view needle) {
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

void testDialectMethods() {
    const EditingDialect dialect = legacyDialect();
    EXPECT(dialect.markerForLine("@setup") != nullptr);
    EXPECT_STR(dialect.markerForLine("@setup")->open, "@setup");
    EXPECT(dialect.markerForLine("@setup") == &dialect.blockMarkers[0]);
    EXPECT(dialect.markerForLine("@endteardown") == &dialect.blockMarkers[1]);
    EXPECT(dialect.markerForLine("@unknown") == nullptr);
    EXPECT(dialect.markerForLine("@SETUP") == nullptr);
    EXPECT(dialect.markerForLine("") == nullptr);
    EXPECT_STR(dialect.closerFor("@setup"), "@endsetup");
    EXPECT_STR(dialect.closerFor("@teardown"), "@endteardown");
    EXPECT(dialect.closerFor("@endsetup").empty());
    EXPECT(dialect.closerFor("junk").empty());
    EXPECT(dialect.markerIndexForLine("@endsetup") == 0);
    EXPECT(dialect.markerIndexForLine("@teardown") == 1);
    EXPECT(dialect.markerIndexForLine("x") == std::string_view::npos);
    EXPECT(dialect.isEmphasizedCall("publish"));
    EXPECT(!dialect.isEmphasizedCall("pub"));
    EXPECT(!dialect.isEmphasizedCall(""));
    EXPECT(!dialect.takesNoParameters("get()"));

    EditingDialect withNoParams = legacyDialect();
    withNoParams.noParameterCompletions = {"get()", "image()"};
    EXPECT(withNoParams.takesNoParameters("get()"));
    EXPECT(!withNoParams.takesNoParameters("get"));
    EXPECT(!withNoParams.takesNoParameters("get(x)"));

    const EditingDialect empty;
    EXPECT(empty.markerForLine("@init") == nullptr);
    EXPECT(empty.closerFor("@init").empty());
    EXPECT(empty.markerIndexForLine("@init") == std::string_view::npos);
    EXPECT(!empty.isEmphasizedCall("get"));
    EXPECT(!empty.takesNoParameters("get()"));

    // setDialect does not touch text, revision or history.
    Document doc(DocumentId{901}, "@setup");
    const auto rev = doc.revision();
    doc.setDialect(sharedDialect(dialect));
    EXPECT(doc.revision() == rev);
    EXPECT_STR(doc.textView(), "@setup");
    EXPECT(doc.undoDepth() == 0);
    EXPECT_STR(doc.dialect().closerFor("@setup"), "@endsetup");
    doc.setDialect(nullptr);
    EXPECT(doc.dialect().blockMarkers.empty());
}

void testKindPriorityAndSort() {
    EXPECT(completionKindPriority("Function") == 0);
    EXPECT(completionKindPriority("Method") == 0);
    EXPECT(completionKindPriority("Constructor") == 0);
    EXPECT(completionKindPriority("Constant") == 1);
    EXPECT(completionKindPriority("Enum") == 1);
    EXPECT(completionKindPriority("EnumConstant") == 1);
    EXPECT(completionKindPriority("Class") == 2);
    EXPECT(completionKindPriority("Struct") == 2);
    EXPECT(completionKindPriority("Type") == 2);
    EXPECT(completionKindPriority("Field") == 2);
    EXPECT(completionKindPriority("Property") == 2);
    EXPECT(completionKindPriority("Variable") == 3);
    EXPECT(completionKindPriority("Keyword") == 4);
    EXPECT(completionKindPriority("SomethingElse") == 3);
    EXPECT(completionKindPriority("") == 3);

    std::vector<CompletionCandidate> candidates = {
        cand("int", "", "Keyword"), cand("zebra", "", "Variable"), cand("zzfunc", "", "Function"),
        cand("Apple", "", "Method"), cand("banana", "", "Class"), cand("aardvark", "", "MysteryKind"),
    };
    sortCompletionsSemantically(candidates);
    const std::vector<std::string> expected = {"Apple", "zzfunc", "banana", "aardvark", "zebra", "int"};
    EXPECT(insertsOf(candidates) == expected);

    // Greek case-insensitive order follows the lower-case code points.
    const std::string capitalBeta = u8"\u0392eta";
    const std::string capitalAlpha = u8"\u0391lpha";
    std::vector<CompletionCandidate> greek = {cand(capitalBeta, "", "Function"),
                                              cand("alpha", "", "Function"),
                                              cand(capitalAlpha, "", "Function")};
    sortCompletionsSemantically(greek);
    const std::vector<std::string> expectedGreek = {"alpha", capitalAlpha, capitalBeta};
    EXPECT(insertsOf(greek) == expectedGreek);

    // Case-insensitive ordering folds: final sigma folds to small sigma, so
    // the second code point decides here (lower-casing would order ςb first).
    const std::string sigmaFinalB = u8"\u03c2b";
    const std::string sigmaSmallA = u8"\u03c3a";
    std::vector<CompletionCandidate> sigma = {cand(sigmaFinalB, "", "Function"),
                                              cand(sigmaSmallA, "", "Function")};
    sortCompletionsSemantically(sigma);
    const std::vector<std::string> expectedSigma = {sigmaSmallA, sigmaFinalB};
    EXPECT(insertsOf(sigma) == expectedSigma);

    // U+0130 folds to itself, so it sorts after plain "i" (0x69 < 0x130).
    const std::string dottedCapitalI = u8"@\u0130tem";
    std::vector<CompletionCandidate> dotted = {cand(dottedCapitalI, "", "Function"),
                                               cand("@item", "", "Function")};
    sortCompletionsSemantically(dotted);
    const std::vector<std::string> expectedDotted = {"@item", dottedCapitalI};
    EXPECT(insertsOf(dotted) == expectedDotted);
}

void testCppKeywordCompletions() {
    const std::vector<CompletionCandidate> keywords = cppKeywordCompletions();
    EXPECT(keywords.size() == 53);
    EXPECT_STR(keywords.front().insertText, "auto");
    EXPECT_STR(keywords.back().insertText, "while");
    std::set<std::string> seen;
    for (const CompletionCandidate& c : keywords) {
        EXPECT_STR(c.annotation, "C++ keyword");
        EXPECT_STR(c.kind, "Keyword");
        EXPECT(c.insertText.find('@') == std::string::npos);
        seen.insert(c.insertText);
    }
    EXPECT(seen.size() == keywords.size());
    EXPECT(seen.count("const") == 1);
    EXPECT(seen.count("constexpr") == 1);
    EXPECT(seen.count("nullptr") == 1);
    // Semantically sorted: Keywords share one priority, so insert order is alphabetical.
    EXPECT(std::is_sorted(keywords.begin(), keywords.end(),
                          [](const CompletionCandidate& a, const CompletionCandidate& b) {
                              return a.insertText < b.insertText;
                          }));
}

void testMergeCompletions() {
    const std::vector<CompletionCandidate> base = {cand("zebra()", "", "Function"),
                                                   cand("zebra()", "", "Function")};
    const std::vector<CompletionCandidate> extra = {
        cand("zebra()", "", "Function"), // exact duplicate dropped
        cand("apple()", "", "Function"),
        cand("mango", "", "Keyword"),
        cand("apple()", "other annotation", "Function"), // different annotation: kept
    };
    const std::vector<CompletionCandidate> merged = mergeCompletions(base, extra);
    EXPECT(merged.size() == 4);
    EXPECT_STR(merged[0].insertText, "apple()");
    EXPECT_STR(merged[2].insertText, "zebra()");
    EXPECT_STR(merged[3].insertText, "mango");
    EXPECT_STR(merged[3].kind, "Keyword");

    const std::vector<CompletionCandidate> only = mergeCompletions(base, {});
    EXPECT(only.size() == 1);
    EXPECT_STR(only[0].insertText, "zebra()");
}

void testFuzzyMatchAndFilter() {
    EXPECT(fuzzyMatch("foobar", "fb"));
    EXPECT(fuzzyMatch("FooBar", "fb"));
    EXPECT(fuzzyMatch("foobar", "FB"));
    EXPECT(fuzzyMatch("foobar", ""));
    EXPECT(fuzzyMatch("", ""));
    EXPECT(!fuzzyMatch("", "x"));
    EXPECT(!fuzzyMatch("abc", "acb"));
    EXPECT(fuzzyMatch("@setup", "@stp"));
    const std::string greekCapital = u8"\u0391\u03bb\u03c6\u03b1";
    const std::string greekLowerPattern = u8"\u03b1\u03bb";
    EXPECT(fuzzyMatch(greekCapital, greekLowerPattern));
    EXPECT(!fuzzyMatch("strasse", u8"stra\u00dfe"));
    EXPECT(!fuzzyMatch(u8"stra\u00dfe", "strasse"));
    const std::string emoji = u8"a\U0001F600b";
    const std::string emojiPattern = u8"\U0001F600b";
    EXPECT(fuzzyMatch(emoji, emojiPattern));
    const std::string combining = u8"e\u0301x";
    const std::string combiningPattern = u8"e\u0301";
    EXPECT(fuzzyMatch(combining, combiningPattern));
    EXPECT(!fuzzyMatch(u8"\u00e9x", combiningPattern));

    const std::vector<CompletionCandidate> candidates = {cand("xfoo"), cand("fooBar"), cand("FOO"),
                                                         cand("afoo"), cand("nomatch")};
    const std::vector<std::size_t> all = filterCompletions(candidates, "");
    const std::vector<std::size_t> expectedAll = {0, 1, 2, 3, 4};
    EXPECT(all == expectedAll);
    const std::vector<std::size_t> foo = filterCompletions(candidates, "foo");
    const std::vector<std::size_t> expectedFoo = {2, 1, 0, 3};
    EXPECT(foo == expectedFoo);
    const std::vector<std::size_t> none = filterCompletions(candidates, "qqq");
    EXPECT(none.empty());

    // Stable tie order for equal ranks and equal insert texts under case folding.
    const std::vector<CompletionCandidate> duplicates = {cand("dup"), cand("Dup"), cand("dup")};
    const std::vector<std::size_t> dupIndices = filterCompletions(duplicates, "dup");
    const std::vector<std::size_t> expectedDup = {0, 1, 2};
    EXPECT(dupIndices == expectedDup);

    // Ranking uses case folding: U+017F folds to "s", so its row is a prefix
    // match for "s" even though the fuzzy (lower-case) match lands later.
    const std::vector<CompletionCandidate> foldedRank = {cand("xs"), cand(u8"\u017fsabc"), cand("asbc")};
    const std::vector<std::size_t> foldedIndices = filterCompletions(foldedRank, "s");
    const std::vector<std::size_t> expectedFolded = {1, 0, 2};
    EXPECT(foldedIndices == expectedFolded);
}

// Port of legacy markerExactMatchWinsFuzzySearch, including the U+0130 case.
void testMarkerExactMatchWinsFuzzySearch() {
    const std::string dottedCapitalI = u8"@\u0130tem";
    const std::string dottedLower = u8"@i\u0307tem";
    const std::vector<CompletionCandidate> candidates = {
        cand("@endsetup", "Block boundary", "Keyword"),
        cand("@setupZ", "Block", "Keyword"),
        cand("@setup", "Block", "Keyword"),
        cand("@setupA"),
        cand("@", "setup", "Keyword"),
        cand(dottedCapitalI, "Block", "Keyword"),
        cand(dottedLower),
    };
    const std::vector<std::size_t> indices = filterCompletions(candidates, "@SeTuP");
    EXPECT(indices.size() == 4);
    const std::vector<std::string> symbols = symbolsAt(candidates, indices);
    const std::vector<std::string> expected = {"@setup", "@setupZ", "@setupA", "@endsetup"};
    EXPECT(symbols == expected);

    // Whole-string lowercasing would expand U+0130 to "i" plus a combining dot;
    // per-code-point lower-casing maps U+0130 to itself instead.
    const std::string dottedPattern = u8"@\u0130TEM";
    const std::vector<std::size_t> dottedIndices = filterCompletions(candidates, dottedPattern);
    EXPECT(dottedIndices.size() == 1);
    if (dottedIndices.size() == 1) {
        EXPECT_STR(candidates[dottedIndices[0]].insertText, dottedCapitalI);
    }
    EXPECT(fuzzyMatch(dottedCapitalI, dottedPattern));
    EXPECT(!fuzzyMatch(dottedCapitalI, "@item"));
    EXPECT(!fuzzyMatch("@item", dottedPattern));
    EXPECT(!fuzzyMatch(dottedLower, dottedPattern));
}

void testCommonCompletionPrefix() {
    const std::vector<CompletionCandidate> candidates = {cand("foobar"), cand("fooBar"), cand("foobaz")};
    const std::vector<std::size_t> all = {0, 1, 2};
    const auto common = commonCompletionPrefix(candidates, all, "foo");
    EXPECT(common.has_value());
    if (common) {
        EXPECT_STR(*common, "fooba");
    }
    // Case-insensitive typed prefix.
    const auto commonUpper = commonCompletionPrefix(candidates, all, "FOO");
    EXPECT(commonUpper.has_value());
    if (commonUpper) {
        EXPECT_STR(*commonUpper, "fooba");
    }
    // Not longer than the typed prefix.
    EXPECT(!commonCompletionPrefix(candidates, all, "fooba").has_value());
    // Does not start with the typed prefix.
    EXPECT(!commonCompletionPrefix(candidates, all, "xyz").has_value());
    // Fewer than two visible rows.
    const std::vector<std::size_t> single = {0};
    EXPECT(!commonCompletionPrefix(candidates, single, "").has_value());
    EXPECT(!commonCompletionPrefix(candidates, {}, "").has_value());

    // Spelled as in the first visible row.
    const std::vector<CompletionCandidate> cased = {cand("FOObar"), cand("foobar")};
    const std::vector<std::size_t> reversed = {1, 0};
    const auto spelled = commonCompletionPrefix(cased, reversed, "f");
    EXPECT(spelled.has_value());
    if (spelled) {
        EXPECT_STR(*spelled, "foobar");
    }

    // Empty typed prefix still returns a non-empty common prefix.
    const std::vector<CompletionCandidate> ab = {cand("abx"), cand("aby")};
    const std::vector<std::size_t> abVisible = {0, 1};
    const auto abCommon = commonCompletionPrefix(ab, abVisible, "");
    EXPECT(abCommon.has_value());
    if (abCommon) {
        EXPECT_STR(*abCommon, "ab");
    }

    // No common prefix at all.
    const std::vector<CompletionCandidate> disjoint = {cand("apple"), cand("banana")};
    EXPECT(!commonCompletionPrefix(disjoint, abVisible, "").has_value());

    // Case folding (not just lower-casing): U+017F folds to "s" but lower-cases to itself.
    const std::string longS = u8"\u017fabc";
    const std::vector<CompletionCandidate> folded = {cand(longS), cand("sabd")};
    const auto foldedCommon = commonCompletionPrefix(folded, abVisible, u8"\u017fa");
    EXPECT(foldedCommon.has_value());
    if (foldedCommon) {
        EXPECT_STR(*foldedCommon, u8"\u017fab");
    }
    const auto foldedCommonAsciiTyped = commonCompletionPrefix(folded, abVisible, "sa");
    EXPECT(foldedCommonAsciiTyped.has_value());
    if (foldedCommonAsciiTyped) {
        EXPECT_STR(*foldedCommonAsciiTyped, u8"\u017fab");
    }

    // Greek capital sigma and final sigma both fold to small sigma.
    const std::string sigmaCapital = u8"\u03a3igma";
    const std::string sigmaSmall = u8"\u03c3igma";
    const std::string sigmaFinal = u8"\u03c2igma";
    const std::vector<CompletionCandidate> sigmaFold = {cand(sigmaCapital), cand(sigmaSmall)};
    const auto sigmaCommon = commonCompletionPrefix(sigmaFold, abVisible, u8"\u03c3");
    EXPECT(sigmaCommon.has_value());
    if (sigmaCommon) {
        EXPECT_STR(*sigmaCommon, sigmaCapital);
    }
    const std::vector<CompletionCandidate> sigmaDistinct = {cand(sigmaCapital), cand(sigmaFinal)};
    const auto sigmaFinalCommon = commonCompletionPrefix(sigmaDistinct, abVisible, "");
    EXPECT(sigmaFinalCommon.has_value());
    if (sigmaFinalCommon) {
        EXPECT_STR(*sigmaFinalCommon, sigmaCapital);
    }

    // Emoji participate per code point.
    const std::string emojiA = u8"a\U0001F600alpha";
    const std::string emojiB = u8"a\U0001F600alpine";
    const std::vector<CompletionCandidate> emojis = {cand(emojiA), cand(emojiB)};
    const auto emojiCommon = commonCompletionPrefix(emojis, abVisible, "a");
    EXPECT(emojiCommon.has_value());
    if (emojiCommon) {
        EXPECT_STR(*emojiCommon, u8"a\U0001F600alp");
    }
}

void testCompletionPrefixAndFilterPrefix() {
    auto prefixOf = [](std::string_view line) { return std::string(completionPrefix(line)); };
    EXPECT_STR(prefixOf("foo"), "foo");
    EXPECT_STR(prefixOf("foo("), "");
    EXPECT_STR(prefixOf("ns::foo"), "ns::foo");
    EXPECT_STR(prefixOf("ns::"), "ns::");
    EXPECT_STR(prefixOf("@setup"), "@setup");
    EXPECT_STR(prefixOf("x = @se"), "@se");
    EXPECT_STR(prefixOf("a+b"), "b");
    EXPECT_STR(prefixOf("foo::bar::baz"), "foo::bar::baz");
    EXPECT_STR(prefixOf(":foo"), "foo");
    EXPECT_STR(prefixOf("a::b:"), "");
    EXPECT_STR(prefixOf("a:::b"), "::b");
    EXPECT_STR(prefixOf("foo@bar"), "foo@bar");
    EXPECT_STR(prefixOf("123"), "123");
    EXPECT_STR(prefixOf(u8"\u03b1\u03b2\u03b3"), u8"\u03b1\u03b2\u03b3");
    EXPECT_STR(prefixOf(u8"e\u0301x"), u8"e\u0301x");
    EXPECT_STR(prefixOf("foo!"), "");
    EXPECT_STR(prefixOf(u8"a\U0001F600"), u8"a\U0001F600");
    EXPECT_STR(prefixOf("foo bar"), "bar");
    EXPECT_STR(prefixOf(""), "");

    EXPECT_STR(completionFilterPrefix("cv::Mat"), "Mat");
    EXPECT_STR(completionFilterPrefix("Mat"), "Mat");
    EXPECT_STR(completionFilterPrefix("a::b::c"), "c");
    EXPECT_STR(completionFilterPrefix("::x"), "x");
    EXPECT_STR(completionFilterPrefix("x::"), "");
    EXPECT_STR(completionFilterPrefix(""), "");
    EXPECT_STR(completionFilterPrefix("a:b"), "a:b");
}

void testClassifyKeystroke() {
    // Bare modifier keys never change completion state.
    EXPECT_TRIG(classify("foo", "", true), CompletionAction::Keep, "", false);
    EXPECT_TRIG(classify("x.", "", true), CompletionAction::Keep, "", false);
    // '(' typed requests argument completion.
    EXPECT_TRIG(classify("foo(", "("), CompletionAction::RequestArguments, "", true);
    EXPECT_TRIG(classify("foo(bar(", "("), CompletionAction::RequestArguments, "", true);
    EXPECT_TRIG(classify("foo(", "(", false, false, true), CompletionAction::RequestArguments, "", true);

    // Member access requests immediately, including after ')' and ']'.
    EXPECT_TRIG(classify("var.", "."), CompletionAction::RequestImmediate, "", false);
    EXPECT_TRIG(classify("var.x", "x"), CompletionAction::RequestImmediate, "x", false);
    EXPECT_TRIG(classify("var->x", "x"), CompletionAction::RequestImmediate, "x", false);
    EXPECT_TRIG(classify("func().x", "x"), CompletionAction::RequestImmediate, "x", false);
    EXPECT_TRIG(classify("arr[1].x", "x"), CompletionAction::RequestImmediate, "x", false);
    EXPECT_TRIG(classify("var->", ">"), CompletionAction::RequestImmediate, "", false);
    EXPECT_TRIG(classify("foo(var.", "."), CompletionAction::RequestImmediate, "", true);
    EXPECT_TRIG(classify("var.", ".", false, false, true), CompletionAction::RequestImmediate, "", false);
    const std::string lambdaLine = u8"var.\u03bb";
    const std::string lambdaTyped = u8"\u03bb";
    EXPECT_TRIG(classify(lambdaLine, lambdaTyped), CompletionAction::RequestImmediate, lambdaTyped, false);
    // Not member access without a word/paren/bracket before the operator.
    EXPECT_TRIG(classify(".x", "x"), CompletionAction::RequestLanguage, "x", false);
    EXPECT_TRIG(classify("x..y", "y"), CompletionAction::RequestLanguage, "y", false);
    EXPECT_TRIG(classify("x->->y", "y"), CompletionAction::RequestLanguage, "y", false);

    // '#' and ':' always trigger.
    EXPECT_TRIG(classify("#", "#"), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("ns::", ":"), CompletionAction::RequestLanguage, "ns::", false);
    EXPECT_TRIG(classify(":", ":"), CompletionAction::RequestLanguage, "", false);

    // '<', '"' and '/' trigger only on #include lines.
    EXPECT_TRIG(classify("#include <", "<"), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("#include \"", "\""), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("#include </", "/"), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("vec<", "<"), CompletionAction::Hide, "", false);

    // A space after #include / using / namespace triggers.
    EXPECT_TRIG(classify("#include ", " "), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("using ", " "), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("namespace ", " "), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(classify("foo ", " "), CompletionAction::Hide, "", false);

    // '@' prefixes show the catalog unless the key ends a word.
    EXPECT_TRIG(classify("@", "@"), CompletionAction::ShowCatalog, "@", false);
    EXPECT_TRIG(classify("@set", "t"), CompletionAction::ShowCatalog, "@set", false);
    EXPECT_TRIG(classify("@set_", "_"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("@ns::", ":"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("foo@", "@"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("@set", "t", false, false, true), CompletionAction::Hide, "", false);

    // "::" prefixes keep the popup open via the language service.
    EXPECT_TRIG(classify("ns::Ma", "a"), CompletionAction::RequestLanguage, "ns::Ma", false);
    EXPECT_TRIG(classify("::x", "x"), CompletionAction::RequestLanguage, "::x", false);

    // End-of-word characters hide the popup ('_' is in the legacy end-of-word set).
    EXPECT_TRIG(classify("foo;", ";"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("foo_", "_"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("fo", ""), CompletionAction::Hide, "", false);

    // Inside parentheses ordinary text requests language completion; ')' hides.
    EXPECT_TRIG(classify("foo(a", "a"), CompletionAction::RequestLanguage, "a", true);
    EXPECT_TRIG(classify("foo(a)", ")"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("f(g(a))", ")"), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("foo(//x", "x"), CompletionAction::RequestLanguage, "x", false);

    // Modifier contexts.
    EXPECT_TRIG(classify("fo", "", false, true), CompletionAction::Keep, "", false);
    EXPECT_TRIG(classify("foox", "x", false, true), CompletionAction::RequestLanguage, "foox", false);
    EXPECT_TRIG(classify("foox", "x", false, false, true), CompletionAction::Hide, "", false);
    EXPECT_TRIG(classify("foox", "x", false, true, true), CompletionAction::RequestLanguage, "foox", false);
    EXPECT_TRIG(classify("fo", "", false, false, true), CompletionAction::Hide, "", false);
}

void testExplicitCompletion() {
    EXPECT_TRIG(explicitCompletion("@set"), CompletionAction::ShowCatalog, "@set", false);
    EXPECT_TRIG(explicitCompletion("ns::Ma"), CompletionAction::RequestLanguage, "ns::Ma", false);
    EXPECT_TRIG(explicitCompletion("foo(bar"), CompletionAction::RequestLanguage, "bar", true);
    EXPECT_TRIG(explicitCompletion(""), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(explicitCompletion("foo."), CompletionAction::RequestLanguage, "", false);
    EXPECT_TRIG(explicitCompletion("foo("), CompletionAction::RequestLanguage, "", true);
}

void testCompletionStillApplies() {
    EXPECT(completionStillApplies("foobar", 0, 0));
    EXPECT(completionStillApplies("foobar", 0, 6));
    EXPECT(completionStillApplies("foo,bar", 0, 4));
    EXPECT(completionStillApplies("foo, bar", 0, 8));
    EXPECT(completionStillApplies("foo_bar", 0, 7));
    EXPECT(!completionStillApplies("foo(bar", 0, 4));
    EXPECT(!completionStillApplies("foo.bar", 0, 4));
    EXPECT(!completionStillApplies("abc", 3, 1));
    EXPECT(completionStillApplies("abc", 2, 2));
    const std::string greek = u8"\u03b1\u03b2\u03b3";
    EXPECT(completionStillApplies(greek, 0, greek.size()));
    EXPECT(completionStillApplies("a\nb", 0, 3));
    EXPECT(!completionStillApplies("a-b", 0, 2));
    EXPECT(!completionStillApplies("abc", 0, 99));
}

void testParenthesesAndFunctionName() {
    EXPECT(isInParentheses("foo("));
    EXPECT(!isInParentheses("foo()"));
    EXPECT(isInParentheses("foo(bar("));
    EXPECT(!isInParentheses("foo(bar)"));
    EXPECT(!isInParentheses("foo // ("));
    EXPECT(!isInParentheses("a)"));
    EXPECT(!isInParentheses(""));

    EXPECT_STR(functionNameBeforeCaret("foo("), "foo");
    EXPECT_STR(functionNameBeforeCaret("ns::foo(arg("), "arg");
    EXPECT_STR(functionNameBeforeCaret("foo(bar("), "bar");
    EXPECT_STR(functionNameBeforeCaret("foo(bar(baz"), "bar");
    EXPECT_STR(functionNameBeforeCaret("foo(bar)"), "");
    EXPECT_STR(functionNameBeforeCaret("foo ("), "foo");
    EXPECT_STR(functionNameBeforeCaret("foo( "), "foo");
    EXPECT_STR(functionNameBeforeCaret("123("), "123");
    EXPECT_STR(functionNameBeforeCaret("ns::foo("), "ns::foo");
    EXPECT_STR(functionNameBeforeCaret("a+b("), "b");
    EXPECT_STR(functionNameBeforeCaret("noParen"), "");
    EXPECT_STR(functionNameBeforeCaret("(*fp)("), "");
    EXPECT_STR(functionNameBeforeCaret(u8"\u03bb("), u8"\u03bb");

    const std::string call = "foo(bar)";
    EXPECT(isFunctionCallNameAt(call, 0));
    EXPECT(isFunctionCallNameAt(call, 2));
    EXPECT(isFunctionCallNameAt(call, 3));
    EXPECT(!isFunctionCallNameAt(call, 4));
    EXPECT(!isFunctionCallNameAt(call, 8));
    EXPECT(!isFunctionCallNameAt(call, 9));
    EXPECT(!isFunctionCallNameAt(call, 100));
    EXPECT(isFunctionCallNameAt("ns::foo(x)", 1));
    EXPECT(isFunctionCallNameAt("ns::foo(x)", 2));
    EXPECT(isFunctionCallNameAt("foo (x)", 0));
    EXPECT(!isFunctionCallNameAt("foo bar(x)", 0));
    EXPECT(isFunctionCallNameAt("foo bar(x)", 4));
    EXPECT(isFunctionCallNameAt("foo()", 3));
    EXPECT(!isFunctionCallNameAt("foo", 3));
    EXPECT(!isFunctionCallNameAt("", 0));
}

void testActiveParameterAndCommaBoundary() {
    EXPECT(activeParameter("foo(") == 0);
    EXPECT(activeParameter("foo(a") == 0);
    EXPECT(activeParameter("foo(a,") == 1);
    EXPECT(activeParameter("foo(a,b,c") == 2);
    EXPECT(activeParameter("foo(bar(a,b),c") == 1);
    EXPECT(activeParameter("foo),a") == 0);
    EXPECT(activeParameter("((a,b") == 0);
    EXPECT(activeParameter("") == 0);

    const std::string line = "foo(a, b)";
    EXPECT(isAtSignatureCommaBoundary(line, 6));
    EXPECT(!isAtSignatureCommaBoundary(line, 5));
    EXPECT(!isAtSignatureCommaBoundary(line, 7));
    EXPECT(isAtSignatureCommaBoundary("foo(a,", 6));
    EXPECT(!isAtSignatureCommaBoundary("foo(a", 5));
    EXPECT(!isAtSignatureCommaBoundary("a,b", 2));
    EXPECT(isAtSignatureCommaBoundary("foo(a, ", 7));
    EXPECT(isAtSignatureCommaBoundary("foo((a,", 7));
    EXPECT(!isAtSignatureCommaBoundary(", ", 2));
}

void testSignatureMatchesAndSplit() {
    EXPECT(signatureMatches("void foo(int x)", "foo"));
    EXPECT(signatureMatches("foo(int)", "foo"));
    EXPECT(!signatureMatches("xfoo(int)", "foo"));
    EXPECT(signatureMatches("foo", "foo"));
    EXPECT(!signatureMatches("foo_bar(int)", "foo"));
    EXPECT(signatureMatches("ns::foo(int)", "foo"));
    EXPECT(signatureMatches("ns::foo(int)", "ns::foo"));
    EXPECT(!signatureMatches("void bar(int)", "foo"));
    EXPECT(!signatureMatches("foofoo(int)", "foo"));
    EXPECT(!signatureMatches("foo(int)", ""));
    EXPECT(!signatureMatches("x_foo(int)", "foo"));

    // Parameter-label path: first occurrence of the clamped active label.
    {
        const SignatureParts parts = splitSignature("foo(int alpha, double beta)",
                                                    {"int alpha", "double beta"}, 1);
        EXPECT_STR(parts.before, "foo(int alpha, ");
        EXPECT_STR(parts.active, "double beta");
        EXPECT_STR(parts.after, ")");
    }
    {
        const SignatureParts parts = splitSignature("foo(int alpha, double beta)",
                                                    {"int alpha", "double beta"}, 0);
        EXPECT_STR(parts.before, "foo(");
        EXPECT_STR(parts.active, "int alpha");
        EXPECT_STR(parts.after, ", double beta)");
    }
    {
        const SignatureParts hi = splitSignature("foo(int alpha, double beta)",
                                                 {"int alpha", "double beta"}, 99);
        EXPECT_STR(hi.active, "double beta");
        const SignatureParts lo = splitSignature("foo(int alpha, double beta)",
                                                 {"int alpha", "double beta"}, -5);
        EXPECT_STR(lo.active, "int alpha");
    }
    {
        const SignatureParts missing = splitSignature("foo(int x)", {"double y"}, 0);
        EXPECT_STR(missing.before, "foo(int x)");
        EXPECT_STR(missing.active, "");
        EXPECT_STR(missing.after, "");
    }
    {
        const SignatureParts dup = splitSignature("foo(int a, int a)", {"int a"}, 0);
        EXPECT_STR(dup.before, "foo(");
        EXPECT_STR(dup.active, "int a");
        EXPECT_STR(dup.after, ", int a)");
    }

    {
        const SignatureParts first = splitSignature("int blend(int, int)", {"int", "int"}, 0);
        EXPECT_STR(first.before, "int blend(");
        EXPECT_STR(first.active, "int");
        EXPECT_STR(first.after, ", int)");
        const SignatureParts second = splitSignature("int blend(int, int)", {"int", "int"}, 1);
        EXPECT_STR(second.before, "int blend(int, ");
        EXPECT_STR(second.active, "int");
        EXPECT_STR(second.after, ")");
    }

    // Fallback path: split the outer parentheses on top-level commas.
    {
        const SignatureParts parts = splitSignature("foo(int alpha, double beta)", {}, 1);
        EXPECT_STR(parts.before, "foo(int alpha, ");
        EXPECT_STR(parts.active, "double beta");
        EXPECT_STR(parts.after, ")");
    }
    {
        const SignatureParts parts = splitSignature("foo( int alpha ,double beta )", {}, 0);
        EXPECT_STR(parts.before, "foo(");
        EXPECT_STR(parts.active, "int alpha");
        EXPECT_STR(parts.after, ", double beta)");
    }
    {
        const SignatureParts hi = splitSignature("foo(int alpha, double beta)", {}, 99);
        EXPECT_STR(hi.active, "double beta");
        const SignatureParts lo = splitSignature("foo(int alpha, double beta)", {}, -1);
        EXPECT_STR(lo.active, "int alpha");
    }
    {
        const SignatureParts parts =
            splitSignature("foo(std::vector<int, int>, double beta)", {}, 1);
        EXPECT_STR(parts.before, "foo(std::vector<int, int>, ");
        EXPECT_STR(parts.active, "double beta");
        EXPECT_STR(parts.after, ")");
    }
    {
        const SignatureParts parts = splitSignature("foo(void (*cb)(int, int), int x)", {}, 1);
        EXPECT_STR(parts.before, "foo(void (*cb)(int, int), ");
        EXPECT_STR(parts.active, "int x");
        EXPECT_STR(parts.after, ")");
    }
    {
        const SignatureParts noParens = splitSignature("foo", {}, 0);
        EXPECT_STR(noParens.before, "foo");
        EXPECT_STR(noParens.active, "");
        const SignatureParts emptyParams = splitSignature("foo()", {}, 0);
        EXPECT_STR(emptyParams.before, "foo(");
        EXPECT_STR(emptyParams.active, "");
        EXPECT_STR(emptyParams.after, ")");
        const SignatureParts trailing = splitSignature("auto foo(int a) -> int", {}, 0);
        EXPECT_STR(trailing.before, "auto foo(");
        EXPECT_STR(trailing.active, "int a");
        EXPECT_STR(trailing.after, ") -> int");
    }
}

void testHoverDocumentation() {
    EXPECT(isFunctionHoverDocumentation("### function `foo(int)`\n\nDoes things."));
    EXPECT(isFunctionHoverDocumentation("### method `bar`"));
    EXPECT(isFunctionHoverDocumentation("### constructor `Foo`"));
    EXPECT(isFunctionHoverDocumentation("function foo"));
    EXPECT(isFunctionHoverDocumentation("## Function `foo`"));
    EXPECT(isFunctionHoverDocumentation("<b>function foo</b>"));
    EXPECT(isFunctionHoverDocumentation("### function"));
    EXPECT(!isFunctionHoverDocumentation("### variable `x`"));
    EXPECT(!isFunctionHoverDocumentation("### type `Foo`"));
    EXPECT(!isFunctionHoverDocumentation("class Foo"));
    EXPECT(!isFunctionHoverDocumentation("### functional `foo`"));
    EXPECT(!isFunctionHoverDocumentation("### functions `foo`"));
    EXPECT(!isFunctionHoverDocumentation(""));
    EXPECT(!isFunctionHoverDocumentation("some function foo"));
    EXPECT(!isFunctionHoverDocumentation("\n\nblah\n### function `foo`"));
}

// Port of legacy occurrencesFollowDocumentAndWord onto wordAt/wordOccurrences.
void testWordAtAndOccurrences() {
    const std::string line = "foo bar_baz qux";
    EXPECT((wordAt(line, 0) == ByteRange{0, 3}));
    EXPECT((wordAt(line, 1) == ByteRange{0, 3}));
    EXPECT((wordAt(line, 3) == ByteRange{0, 3}));
    EXPECT((wordAt(line, 4) == ByteRange{4, 11}));
    EXPECT((wordAt(line, 6) == ByteRange{4, 11}));
    EXPECT((wordAt(line, 11) == ByteRange{4, 11}));
    EXPECT((wordAt(line, 12) == ByteRange{12, 15}));
    EXPECT((wordAt(line, 15) == ByteRange{12, 15}));
    EXPECT((wordAt(line, 100) == ByteRange{12, 15}));
    EXPECT((wordAt("foo(bar)", 3) == ByteRange{0, 3}));
    EXPECT((wordAt("foo(bar)", 4) == ByteRange{4, 7}));
    EXPECT(wordAt("   ", 1).start == wordAt("   ", 1).end);
    EXPECT(wordAt("", 0).start == wordAt("", 0).end);
    const std::string greek = u8"\u03b1\u03b2\u03b3 \u03b4";
    EXPECT((wordAt(greek, 0) == ByteRange{0, 6}));
    EXPECT((wordAt("123abc", 0) == ByteRange{0, 6}));

    const std::string text = "token tokens token";
    const ByteRange tokenAt2 = wordAt(text, 2);
    EXPECT((tokenAt2 == ByteRange{0, 5}));
    const std::string token = text.substr(tokenAt2.start, tokenAt2.end - tokenAt2.start);
    const std::vector<ByteRange> tokenOccurrences = wordOccurrences(text, token);
    EXPECT(tokenOccurrences.size() == 2);
    if (tokenOccurrences.size() == 2) {
        EXPECT((tokenOccurrences[0] == ByteRange{0, 5}));
        EXPECT((tokenOccurrences[1] == ByteRange{13, 18}));
    }
    const ByteRange tokenAt15 = wordAt(text, 15);
    EXPECT(wordOccurrences(text, text.substr(tokenAt15.start, tokenAt15.end - tokenAt15.start))
           == tokenOccurrences);
    const ByteRange tokensAt8 = wordAt(text, 8);
    EXPECT((tokensAt8 == ByteRange{6, 12}));
    const std::vector<ByteRange> tokensOccurrences =
        wordOccurrences(text, text.substr(tokensAt8.start, tokensAt8.end - tokensAt8.start));
    EXPECT(tokensOccurrences.size() == 1);
    if (tokensOccurrences.size() == 1) {
        EXPECT((tokensOccurrences[0] == ByteRange{6, 12}));
    }

    // Eligibility: ASCII identifiers of at least two characters only.
    EXPECT(wordOccurrences(text, "t").empty());
    EXPECT(wordOccurrences("1token 1token", "1token").empty());
    EXPECT(wordOccurrences(text, "").empty());
    const std::vector<ByteRange> underscoreOccurrences =
        wordOccurrences("_token token1 token", "token");
    EXPECT(underscoreOccurrences.size() == 1);
    if (underscoreOccurrences.size() == 1) {
        EXPECT((underscoreOccurrences[0] == ByteRange{14, 19}));
    }

    // Following document edits.
    Document doc = makeDoc(DocumentId{902}, text);
    EXPECT(doc.edit(Edit{doc.version(), ByteRange{13, 18}, ""}).isOk());
    const std::vector<ByteRange> afterEdit = wordOccurrences(doc.textView(), "token");
    EXPECT(afterEdit.size() == 1);
    if (afterEdit.size() == 1) {
        EXPECT((afterEdit[0] == ByteRange{0, 5}));
    }

    const std::string replacementText = "x token token";
    const ByteRange replacementToken = wordAt(replacementText, 4);
    const std::vector<ByteRange> replacementOccurrences = wordOccurrences(replacementText, "token");
    EXPECT((replacementToken == ByteRange{2, 7}));
    EXPECT(replacementOccurrences.size() == 2);
    if (replacementOccurrences.size() == 2) {
        EXPECT((replacementOccurrences[0] == ByteRange{2, 7}));
        EXPECT((replacementOccurrences[1] == ByteRange{8, 13}));
    }
}

// Ports of the legacy block-marker Enter tests.
void testBlockMarkerEnterLegacyPorts() {
    const EditingDialect dialect = legacyDialect();

    // blockMarkerReturnCreatesOneUndoableBlock
    {
        Document doc = makeDoc(DocumentId{910}, "@setup", &dialect);
        auto result = doc.cmdEnter(doc.version(), Selection{6, 6});
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "@setup\n\n@endsetup");
        EXPECT(result.value().selectionAfter.cursor == doc.lineInfo(1).byteStart);
        EXPECT(doc.lineForByteOffset(result.value().selectionAfter.cursor) == 1);
        EXPECT(doc.undoDepth() == 1);
        EXPECT(doc.undo(doc.version()).isOk());
        EXPECT_STR(doc.textView(), "@setup");
    }

    // blockMarkerPairPreservesIndentAndAvoidsDuplicates (Enter paths)
    {
        Document doc = makeDoc(DocumentId{911}, "    @teardown", &dialect);
        auto result = doc.cmdEnter(doc.version(), Selection{13, 13});
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "    @teardown\n    \n    @endteardown");
        EXPECT(result.value().selectionAfter.cursor == doc.lineInfo(1).byteStart + 4);
    }
    {
        Document doc = makeDoc(DocumentId{912}, "@setup\nwork();\n@endsetup", &dialect);
        auto result = doc.cmdEnter(doc.version(), Selection{6, 6});
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "@setup\n\nwork();\n@endsetup");
        EXPECT(countOccurrences(doc.textView(), "@endsetup") == 1);
        EXPECT(result.value().selectionAfter.cursor == doc.lineInfo(1).byteStart);
    }

    // blockMarkerRequiresStandaloneCaseSensitiveLine
    for (const char* source : {"value @setup", "@SETUP", "@setup // later"}) {
        Document doc = makeDoc(DocumentId{913}, source, &dialect);
        auto result = doc.cmdEnter(doc.version(), Selection{doc.byteLength(), doc.byteLength()});
        EXPECT(result.isOk());
        EXPECT(doc.textView().find("@endsetup") == std::string_view::npos);
        EXPECT_STR(doc.textView(), std::string(source) + "\n");
    }
    {
        Document doc = makeDoc(DocumentId{914}, "@setup", &dialect);
        auto result = doc.cmdEnter(doc.version(), Selection{0, 6});
        EXPECT(result.isOk());
        EXPECT(doc.textView().find("@endsetup") == std::string_view::npos);
        EXPECT_STR(doc.textView(), "\n");
    }
}

// Ports of the legacy marker-completion and reverse-selection tests, plus the
// "()" caret and typed-prefix fallback rules of insertCompletion.
void testCompletionCommitLegacyPorts() {
    const EditingDialect dialect = legacyDialect();

    // blockMarkerCompletionCreatesMatchingCloser
    {
        Document doc = makeDoc(DocumentId{920}, "@teardow", &dialect);
        CompletionCommit commit;
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{8, 8}, "@teardown", "@teardow",
                                              &commit);
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "@teardown\n\n@endteardown");
        EXPECT(result.value().selectionAfter.cursor == doc.lineInfo(1).byteStart);
        EXPECT(doc.lineForByteOffset(result.value().selectionAfter.cursor) == 1);
        EXPECT(!commit.requestSignatureHelp);
        EXPECT(!commit.expansion.has_value());
        EXPECT(doc.undoDepth() == 1);
        EXPECT(doc.undo(doc.version()).isOk());
        EXPECT_STR(doc.textView(), "@teardow");
    }
    // Marker completion preserves indent and avoids a duplicate closer.
    {
        Document doc = makeDoc(DocumentId{921}, "  @teardow", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{10, 10}, "@teardown", "@teardow");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "  @teardown\n  \n  @endteardown");
        EXPECT(result.value().selectionAfter.cursor == doc.lineInfo(1).byteStart + 2);
    }
    {
        Document doc = makeDoc(DocumentId{922}, "@setu\n@endsetup", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{5, 5}, "@setup", "@setu");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "@setup\n\n@endsetup");
        EXPECT(countOccurrences(doc.textView(), "@endsetup") == 1);
    }

    // completionSafelyReplacesReverseSelection
    {
        Document doc = makeDoc(DocumentId{923}, "keep @teardow", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{13, 5}, "@teardown", "@teardow");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "keep @teardown");
        EXPECT(result.value().selectionAfter.cursor == doc.byteLength());
    }
    {
        Document doc = makeDoc(DocumentId{924}, "@teardow", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{8, 0}, "@teardown", "@teardow");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "@teardown\n\n@endteardown");
        EXPECT(result.value().selectionAfter.cursor == doc.lineInfo(1).byteStart);
    }

    // "()" completions leave the caret inside and request signature help,
    // unless the dialect marks them as taking no parameters.
    {
        Document doc = makeDoc(DocumentId{925}, "x = ge", &dialect);
        CompletionCommit commit;
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{6, 6}, "get()", "ge", &commit);
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "x = get()");
        EXPECT(result.value().selectionAfter.cursor == doc.textView().find('(') + 1);
        EXPECT(commit.requestSignatureHelp);
        EXPECT(doc.undoDepth() == 1);
        EXPECT(doc.undo(doc.version()).isOk());
        EXPECT_STR(doc.textView(), "x = ge");
    }
    {
        EditingDialect noParams = legacyDialect();
        noParams.noParameterCompletions = {"get()"};
        Document doc = makeDoc(DocumentId{926}, "x = ge", &noParams);
        CompletionCommit commit;
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{6, 6}, "get()", "ge", &commit);
        EXPECT(result.isOk());
        EXPECT(result.value().selectionAfter.cursor == doc.byteLength());
        EXPECT(!commit.requestSignatureHelp);
    }
    // Case-insensitive overlap replacement.
    {
        Document doc = makeDoc(DocumentId{927}, "x = GET", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{7, 7}, "get()", "GET");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "x = get()");
        EXPECT(result.value().selectionAfter.cursor == doc.textView().find('(') + 1);
    }
    // Case-folded overlap: U+017F folds to "s" but lower-cases to itself.
    {
        Document doc = makeDoc(DocumentId{934}, u8"x\u017f", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{3, 3}, "setup", "");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "xsetup");
        EXPECT(result.value().selectionAfter.cursor == doc.byteLength());
    }
    // Typed-prefix fallback when no suffix matches the insert prefix.
    {
        Document doc = makeDoc(DocumentId{928}, "foo::Mat", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{8, 8}, "Metal", "Mat");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "foo::Metal");
    }
    {
        Document doc = makeDoc(DocumentId{929}, "foo::mat", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{8, 8}, "Metal", "Mat");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "foo::Metal");
    }
    // No overlap and no fallback match: insert at the caret.
    {
        Document doc = makeDoc(DocumentId{930}, "abc", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{3, 3}, "xyz", "qq");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "abcxyz");
    }
    // Plain selection replacement.
    {
        Document doc = makeDoc(DocumentId{931}, "hello world", &dialect);
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{6, 11}, "there", "");
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "hello there");
        EXPECT(result.value().selectionAfter.cursor == doc.byteLength());
    }
    // An unchanged outcome creates no undo step and does not bump the revision.
    {
        Document doc = makeDoc(DocumentId{932}, "abc", &dialect);
        const auto revBefore = doc.revision();
        CompletionCommit commit;
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{1, 1}, "", "", &commit);
        EXPECT(result.isOk());
        EXPECT(!result.value().changed);
        EXPECT(doc.revision() == revBefore);
        EXPECT(doc.undoDepth() == 0);
        EXPECT_STR(doc.textView(), "abc");
        EXPECT(result.value().selectionAfter.cursor == 1);
    }
    // A completed directive argument form moves into the comment, caret inside.
    {
        Document doc = makeDoc(DocumentId{933}, "int gain = 5 @tunabl", &dialect);
        CompletionCommit commit;
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{doc.byteLength(), doc.byteLength()},
                                              "@tunable-range()", "@tunabl", &commit);
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunable-range()");
        const std::string_view argumentPrefix = "@tunable-range(";
        EXPECT(result.value().selectionAfter.cursor
               == doc.textView().find(argumentPrefix) + argumentPrefix.size());
        EXPECT(commit.requestSignatureHelp);
        EXPECT(!commit.expansion.has_value());
    }
}

// Port of directiveMovesIntoCommentAndExpandsOnTab, plus direct move/apply cases.
void testDirectiveLegacyPort() {
    const EditingDialect dialect = legacyDialect();
    {
        Document doc = makeDoc(DocumentId{940}, "int gain = 5 @tunabl", &dialect);
        CompletionCommit commit;
        auto completed = doc.cmdCommitCompletion(doc.version(), Selection{doc.byteLength(), doc.byteLength()},
                                                 "@tunable", "@tunabl", &commit);
        EXPECT(completed.isOk());
        EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunable");
        EXPECT(completed.value().selectionAfter.cursor == doc.byteLength());
        EXPECT(commit.expansion.has_value());
        if (commit.expansion) {
            EXPECT_STR(commit.expansion->text, "-range()");
            EXPECT(commit.expansion->cursorOffset == -1);
            EXPECT(commit.expansion->caret == doc.byteLength());
            EXPECT(commit.expansion->revision == doc.revision());

            auto expanded = doc.cmdApplyExpansion(doc.version(),
                                                  Selection{commit.expansion->caret, commit.expansion->caret},
                                                  *commit.expansion);
            EXPECT(expanded.isOk());
            const std::string expandedText = "int gain = 5 ; // @tunable-range()";
            EXPECT_STR(doc.textView(), expandedText);
            EXPECT(expanded.value().selectionAfter.cursor
                   == expandedText.find("@tunable-range(") + std::string("@tunable-range(").size());
            EXPECT(doc.undoDepth() == 2);
            EXPECT(doc.undo(doc.version()).isOk());
            EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunable");

            // The same expansion is stale now.
            auto stale = doc.cmdApplyExpansion(doc.version(),
                                               Selection{commit.expansion->caret, commit.expansion->caret},
                                               *commit.expansion);
            EXPECT(stale.isErr());
            EXPECT(stale.error().code == EditErrorCode::StaleRevision);
        }
    }
    // A directive already behind "//" stays untouched; the expansion still arms.
    {
        Document doc = makeDoc(DocumentId{941}, "bool on = true; // @tunabl", &dialect);
        CompletionCommit commit;
        auto completed = doc.cmdCommitCompletion(doc.version(), Selection{doc.byteLength(), doc.byteLength()},
                                                 "@tunable", "@tunabl", &commit);
        EXPECT(completed.isOk());
        EXPECT_STR(doc.textView(), "bool on = true; // @tunable");
        EXPECT(completed.value().selectionAfter.cursor == doc.byteLength());
        EXPECT(commit.expansion.has_value());
    }
    // Stale expansion guards: selection present, caret moved, intervening edit.
    {
        Document doc = makeDoc(DocumentId{942}, "int gain = 5 @tunabl", &dialect);
        CompletionCommit commit;
        EXPECT(doc.cmdCommitCompletion(doc.version(), Selection{doc.byteLength(), doc.byteLength()},
                                       "@tunable", "@tunabl", &commit).isOk());
        EXPECT(commit.expansion.has_value());
        if (commit.expansion) {
            const PendingExpansion expansion = *commit.expansion;
            auto withSelection = doc.cmdApplyExpansion(
                doc.version(), Selection{expansion.caret - 1, expansion.caret}, expansion);
            EXPECT(withSelection.isErr());
            EXPECT(withSelection.error().code == EditErrorCode::StaleRevision);
            auto wrongCaret = doc.cmdApplyExpansion(
                doc.version(), Selection{expansion.caret - 1, expansion.caret - 1}, expansion);
            EXPECT(wrongCaret.isErr());
            EXPECT(doc.edit(Edit{doc.version(), ByteRange{doc.byteLength(), doc.byteLength()}, "x"}).isOk());
            auto staleRevision = doc.cmdApplyExpansion(
                doc.version(), Selection{expansion.caret, expansion.caret}, expansion);
            EXPECT(staleRevision.isErr());
            EXPECT(staleRevision.error().code == EditErrorCode::StaleRevision);
            EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunablex");
        }
    }
    // Direct cmdMoveDirectiveIntoComment cases.
    {
        Document doc = makeDoc(DocumentId{943}, "int gain = 5 @tunable", &dialect);
        auto moved = doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()});
        EXPECT(moved.isOk());
        EXPECT(moved.value().changed);
        EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunable");
        EXPECT(doc.undoDepth() == 1);
        EXPECT(doc.undo(doc.version()).isOk());
        EXPECT_STR(doc.textView(), "int gain = 5 @tunable");
    }
    {
        Document doc = makeDoc(DocumentId{944}, "@tunable", &dialect);
        EXPECT(doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{8, 8}).isOk());
        EXPECT_STR(doc.textView(), "// @tunable");
    }
    {
        Document doc = makeDoc(DocumentId{945}, "int x = 1; @tunable", &dialect);
        EXPECT(doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()}).isOk());
        EXPECT_STR(doc.textView(), "int x = 1; // @tunable");
    }
    {
        Document doc = makeDoc(DocumentId{946}, "{ @tunable", &dialect);
        EXPECT(doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()}).isOk());
        EXPECT_STR(doc.textView(), "{ // @tunable");
    }
    {
        Document doc = makeDoc(DocumentId{947}, "bool on = true; // @tunable", &dialect);
        const auto revBefore = doc.revision();
        auto result = doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()});
        EXPECT(result.isOk());
        EXPECT(!result.value().changed);
        EXPECT(doc.revision() == revBefore);
        EXPECT(doc.undoDepth() == 0);
        EXPECT(result.value().selectionAfter == (Selection{doc.byteLength(), doc.byteLength()}));
    }
    {
        Document doc = makeDoc(DocumentId{948}, "int x = 1;", &dialect);
        const auto revBefore = doc.revision();
        auto result = doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()});
        EXPECT(result.isOk());
        EXPECT(!result.value().changed);
        EXPECT(doc.revision() == revBefore);
    }
    {
        Document doc = makeDoc(DocumentId{949}, "int gain = 5 @tunable-range(1, 2)", &dialect);
        auto moved = doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()});
        EXPECT(moved.isOk());
        EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunable-range(1, 2)");
        EXPECT(moved.value().selectionAfter.cursor
               == doc.textView().find("@tunable-range(") + std::string("@tunable-range(").size());
    }
    {
        const std::string source = "int gain = 5 @tunable + 1";
        Document doc = makeDoc(DocumentId{950}, source, &dialect);
        const std::size_t tokenPos = source.find("@tunable");
        auto moved = doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{tokenPos, tokenPos});
        EXPECT(moved.isOk());
        EXPECT_STR(doc.textView(), "int gain = 5 ; // @tunable + 1");
        EXPECT(moved.value().selectionAfter.cursor == doc.byteLength());
    }
    // Directives are considered in dialect order, not line order.
    {
        EditingDialect two;
        CommentDirective aaa;
        aaa.token = "@aaa";
        CommentDirective bbb;
        bbb.token = "@bbb";
        two.commentDirectives = {aaa, bbb};
        Document doc = makeDoc(DocumentId{951}, "x @bbb @aaa", &two);
        EXPECT(doc.cmdMoveDirectiveIntoComment(doc.version(), Selection{doc.byteLength(), doc.byteLength()}).isOk());
        EXPECT_STR(doc.textView(), "x @bbb ; // @aaa");
    }
    // A manual expansion outside a comment moves the directive as part of the step.
    {
        Document doc = makeDoc(DocumentId{952}, "@tunable", &dialect);
        const PendingExpansion expansion{"-range()", -1, 8, doc.revision()};
        auto applied = doc.cmdApplyExpansion(doc.version(), Selection{8, 8}, expansion);
        EXPECT(applied.isOk());
        EXPECT_STR(doc.textView(), "// @tunable-range()");
        EXPECT(applied.value().selectionAfter.cursor
               == doc.textView().find("@tunable-range(") + std::string("@tunable-range(").size());
        EXPECT(doc.undoDepth() == 1);
        EXPECT(doc.undo(doc.version()).isOk());
        EXPECT_STR(doc.textView(), "@tunable");
    }
}

// Port of editorWithoutDialectStaysPlainCpp.
void testEditorWithoutDialectStaysPlainCpp() {
    for (const CompletionCandidate& row : cppKeywordCompletions()) {
        EXPECT(row.insertText.empty() || row.insertText.front() != '@');
    }
    {
        Document doc(DocumentId{960}, "@setup");
        auto result = doc.cmdEnter(doc.version(), Selection{6, 6});
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "@setup\n");
    }
    {
        Document doc(DocumentId{961}, "int gain = 5 @tunabl");
        CompletionCommit commit;
        auto result = doc.cmdCommitCompletion(doc.version(), Selection{doc.byteLength(), doc.byteLength()},
                                              "@tunable", "@tunabl", &commit);
        EXPECT(result.isOk());
        EXPECT_STR(doc.textView(), "int gain = 5 @tunable");
        EXPECT(!commit.expansion.has_value());
        EXPECT(!commit.requestSignatureHelp);
    }
    {
        const EditingDialect empty;
        std::vector<TokenSpan> spans;
        tokenizeLineText("publish(value);", false, empty, spans);
        bool sawFunctionCall = false;
        bool sawEmphasized = false;
        for (const TokenSpan& span : spans) {
            sawFunctionCall = sawFunctionCall || span.kind == TokenKind::FunctionCall;
            sawEmphasized = sawEmphasized || span.kind == TokenKind::EmphasizedCall;
        }
        EXPECT(sawFunctionCall);
        EXPECT(!sawEmphasized);
        spans.clear();
        tokenizeLineText("@setup", false, empty, spans);
        for (const TokenSpan& span : spans) {
            EXPECT(span.kind != TokenKind::BlockMarker);
        }
    }
}

void testTokenizerDialect() {
    const EditingDialect dialect = scriptDialect();
    {
        std::vector<TokenSpan> spans;
        tokenizeLineText("@init", false, dialect, spans);
        EXPECT(spans.size() == 1);
        if (spans.size() == 1) {
            EXPECT(spans[0].kind == TokenKind::BlockMarker);
            EXPECT(spans[0].markerIndex == 0);
            EXPECT(spans[0].startByte == 0);
            EXPECT(spans[0].lengthBytes == 5);
        }
        spans.clear();
        tokenizeLineText("  @endinit", false, dialect, spans);
        EXPECT(spans.size() == 1);
        if (spans.size() == 1) {
            EXPECT(spans[0].kind == TokenKind::BlockMarker);
            EXPECT(spans[0].markerIndex == 0);
            EXPECT(spans[0].startByte == 2);
            EXPECT(spans[0].lengthBytes == 8);
        }
        spans.clear();
        tokenizeLineText("@release", false, dialect, spans);
        EXPECT(spans.size() == 1 && spans[0].kind == TokenKind::BlockMarker && spans[0].markerIndex == 1);
    }
    {
        std::vector<TokenSpan> spans;
        tokenizeLineText("@init", true, dialect, spans);
        EXPECT(!spans.empty());
        for (const TokenSpan& span : spans) {
            EXPECT(span.kind != TokenKind::BlockMarker);
        }
        EXPECT(spans[0].kind == TokenKind::Comment);
    }
    {
        std::vector<TokenSpan> spans;
        tokenizeLineText("publish(value);", false, dialect, spans);
        EXPECT(spans.size() == 1);
        if (spans.size() == 1) {
            EXPECT(spans[0].kind == TokenKind::EmphasizedCall);
            EXPECT(spans[0].startByte == 0);
            EXPECT(spans[0].lengthBytes == 7);
        }
        spans.clear();
        tokenizeLineText("other(value);", false, dialect, spans);
        EXPECT(spans.size() == 1 && spans[0].kind == TokenKind::FunctionCall);
        spans.clear();
        tokenizeLineText("publish;", false, dialect, spans);
        EXPECT(spans.empty());
        spans.clear();
        tokenizeLineText("ns::publish(value);", false, dialect, spans);
        bool sawEmphasized = false;
        for (const TokenSpan& span : spans) {
            if (span.kind == TokenKind::EmphasizedCall && span.startByte == 4) {
                sawEmphasized = true;
            }
        }
        EXPECT(sawEmphasized);
    }
    {
        Document doc = makeDoc(DocumentId{970}, "@init\npublish(x);\n@release", &dialect);
        const DocumentTokens tokens = tokenizeDocument(doc);
        bool sawInit = false;
        bool sawEmphasized = false;
        bool sawRelease = false;
        for (const TokenSpan& span : tokens.spans) {
            if (span.kind == TokenKind::BlockMarker && span.markerIndex == 0 && span.startByte == 0) {
                sawInit = true;
            }
            if (span.kind == TokenKind::EmphasizedCall && span.startByte == 6) {
                sawEmphasized = true;
            }
            if (span.kind == TokenKind::BlockMarker && span.markerIndex == 1) {
                sawRelease = true;
            }
        }
        EXPECT(sawInit);
        EXPECT(sawEmphasized);
        EXPECT(sawRelease);
    }
}

} // namespace

int main() {
    testDialectMethods();
    testKindPriorityAndSort();
    testCppKeywordCompletions();
    testMergeCompletions();
    testFuzzyMatchAndFilter();
    testMarkerExactMatchWinsFuzzySearch();
    testCommonCompletionPrefix();
    testCompletionPrefixAndFilterPrefix();
    testClassifyKeystroke();
    testExplicitCompletion();
    testCompletionStillApplies();
    testParenthesesAndFunctionName();
    testActiveParameterAndCommaBoundary();
    testSignatureMatchesAndSplit();
    testHoverDocumentation();
    testWordAtAndOccurrences();
    testBlockMarkerEnterLegacyPorts();
    testCompletionCommitLegacyPorts();
    testDirectiveLegacyPort();
    testEditorWithoutDialectStaysPlainCpp();
    testTokenizerDialect();

    if (g_failures == 0) {
        std::cout << "completion_tests: ALL PASSED\n";
        return EXIT_SUCCESS;
    }
    std::cerr << "completion_tests: " << g_failures << " FAILED\n";
    return EXIT_FAILURE;
}
