// Differential parity against the legacy CodeEditor (dcca47b7), built only
// when BUILDER_ENGINE_BUILD_LEGACY is ON. Qt Widgets test target, not part of
// the Engine. The legacy algorithms come from the real QCodeEditor.h
// (FuzzyFilterProxyModel and sortCompletionsSemantically); the common-prefix
// algorithm is re-implemented with QString exactly as
// expandCommonCompletionPrefix does it, and the generated case tables are
// compared against QChar for every code point.
//
// Corpus note: symbols with supplementary-plane cased letters are excluded
// from the filter/sort/common comparisons. The legacy editor iterates UTF-16
// code units, while the engine contract maps per code point (the tables
// comparison below covers those code points through the char32_t overloads
// directly). Uncased supplementary code points (emoji) are included.

#include "builder/engine/completion.hpp"

#include "../../../src/engine/document/unicode_case_tables.inc"

#include "CodeEditor/QCodeEditor.h"

#include <QCoreApplication>
#include <QStringListModel>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)

std::string toStd(const QString& text) { return text.toUtf8().toStdString(); }

QString fromUtf8(const char* text) { return QString::fromUtf8(text); }

void expectStringListEq(const std::vector<std::string>& actual, const std::vector<std::string>& expected,
                        const std::string& context, int line) {
    if (actual != expected) {
        std::cerr << "FAIL at line " << line << ": " << context << "\n  actual:";
        for (const std::string& s : actual) {
            std::cerr << " [" << s << "]";
        }
        std::cerr << "\n  expected:";
        for (const std::string& s : expected) {
            std::cerr << " [" << s << "]";
        }
        std::cerr << "\n";
        ++g_failures;
    }
}

struct CorpusEntry {
    QString insert;
    QString annotation;
    QString kind;
};

std::vector<CorpusEntry> corpus() {
    const QString emojiA = QString::fromUcs4(U"a\U0001F600b");
    const QString emojiAlpha = QString::fromUcs4(U"a\U0001F600alpha");
    const QString emojiAlpine = QString::fromUcs4(U"a\U0001F600alpine");
    return {
        {fromUtf8("@endsetup"), fromUtf8("Block boundary"), fromUtf8("Keyword")},
        {fromUtf8("@setupZ"), fromUtf8("Block"), fromUtf8("Keyword")},
        {fromUtf8("@setup"), fromUtf8("Block"), fromUtf8("Keyword")},
        {fromUtf8("@setupA"), fromUtf8("Block"), fromUtf8("Keyword")},
        {fromUtf8("@"), fromUtf8("setup"), fromUtf8("Keyword")},
        {fromUtf8("foobar"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("FooBar"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("FOOBAR"), fromUtf8(""), fromUtf8("Method")},
        {fromUtf8("bar"), fromUtf8(""), fromUtf8("Variable")},
        {fromUtf8("Apple"), fromUtf8(""), fromUtf8("Method")},
        {fromUtf8("apple"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("zebra"), fromUtf8(""), fromUtf8("")},
        {fromUtf8(u8"@item"), fromUtf8(""), fromUtf8("Keyword")},
        {fromUtf8(u8"@\u0130tem"), fromUtf8("Block"), fromUtf8("Keyword")},
        {fromUtf8(u8"@i\u0307tem"), fromUtf8(""), fromUtf8("Keyword")},
        {fromUtf8(u8"\u0391lpha"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u03b1lpha"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u0392eta"), fromUtf8(""), fromUtf8("Class")},
        {fromUtf8(u8"\u03b2eta"), fromUtf8(""), fromUtf8("Class")},
        {fromUtf8(u8"\u03a3igma"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u03c3igma"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u03c2igma"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u041f\u0440\u0438\u0432\u0435\u0442"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u043f\u0440\u0438\u0432\u0435\u0442"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u041c\u043e\u0441\u043a\u0432\u0430"), fromUtf8(""), fromUtf8("Class")},
        {fromUtf8(u8"\u043c\u043e\u0441\u043a\u0432\u0430"), fromUtf8(""), fromUtf8("Class")},
        {fromUtf8(u8"stra\u00dfe"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("STRASSE"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("Strasse"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u017fsabc"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"\u00dfeta"), fromUtf8(""), fromUtf8("Variable")},
        {fromUtf8(u8"\u1e9eeta"), fromUtf8(""), fromUtf8("Variable")},
        {fromUtf8(u8"\u00e9clair"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"e\u0301clair"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"cafe\u0301"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8(u8"caf\u00e9"), fromUtf8(""), fromUtf8("Function")},
        {emojiA, fromUtf8(""), fromUtf8("Function")},
        {emojiAlpha, fromUtf8(""), fromUtf8("Function")},
        {emojiAlpine, fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("aaab"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("get()"), fromUtf8(""), fromUtf8("Function")},
        {fromUtf8("Get()"), fromUtf8(""), fromUtf8("Method")},
        {fromUtf8("image()"), fromUtf8(""), fromUtf8("Method")},
        {fromUtf8("Image()"), fromUtf8(""), fromUtf8("Constructor")},
        {fromUtf8("banana"), fromUtf8(""), fromUtf8("Variable")},
        {fromUtf8("Banana"), fromUtf8(""), fromUtf8("Class")},
    };
}

QString displayOf(const CorpusEntry& entry) {
    return entry.insert + QLatin1Char('\t') + entry.annotation + QLatin1Char('\t') + entry.kind;
}

std::string symbolOfDisplay(const QString& display) {
    const int tab = display.indexOf(QLatin1Char('\t'));
    return toStd(tab < 0 ? display : display.left(tab));
}

builder::engine::CompletionCandidate candidateOf(const CorpusEntry& entry) {
    return builder::engine::CompletionCandidate{toStd(entry.insert), toStd(entry.annotation),
                                                toStd(entry.kind)};
}

void testFilterParity() {
    const std::vector<CorpusEntry> entries = corpus();
    QStringList displays;
    std::vector<builder::engine::CompletionCandidate> candidates;
    for (const CorpusEntry& entry : entries) {
        displays.append(displayOf(entry));
        candidates.push_back(candidateOf(entry));
    }
    const std::vector<QString> patterns = {
        fromUtf8(""),
        fromUtf8("foo"),
        fromUtf8("FOO"),
        fromUtf8("fb"),
        fromUtf8("FB"),
        fromUtf8("@setup"),
        fromUtf8("@SeTuP"),
        fromUtf8(u8"@\u0130TEM"),
        fromUtf8(u8"@\u0130tem"),
        fromUtf8("@item"),
        fromUtf8(u8"\u03b1"),
        fromUtf8(u8"\u0391\u039b"),
        fromUtf8(u8"\u043f\u0440\u0438"),
        fromUtf8(u8"\u041f\u0420\u0418"),
        fromUtf8(u8"\u043c\u043e\u0441\u043a"),
        fromUtf8("STRASS"),
        fromUtf8(u8"stra\u00dfe"),
        fromUtf8(u8"\u00df"),
        fromUtf8("ss"),
        fromUtf8("s"),
        fromUtf8(u8"\u03a3"),
        fromUtf8(u8"\u03c3"),
        fromUtf8(u8"\u03c2"),
        fromUtf8(u8"\u00e9"),
        fromUtf8(u8"e\u0301"),
        QString::fromUcs4(U"\U0001F600"),
        QString::fromUcs4(U"a\U0001F600b"),
        fromUtf8("get"),
        fromUtf8("GET()"),
        fromUtf8("image"),
        fromUtf8("xyz"),
        fromUtf8("@i"),
        fromUtf8(u8"\u00e9cl"),
    };
    for (const QString& pattern : patterns) {
        QStringListModel model;
        model.setStringList(displays);
        FuzzyFilterProxyModel proxy;
        proxy.setSourceModel(&model);
        proxy.setDynamicSortFilter(true);
        proxy.setFilterPattern(pattern);
        std::vector<std::string> legacy;
        for (int row = 0; row < proxy.rowCount(); ++row) {
            legacy.push_back(symbolOfDisplay(proxy.index(row, 0).data(Qt::DisplayRole).toString()));
        }
        const std::vector<std::size_t> indices =
            builder::engine::filterCompletions(candidates, toStd(pattern));
        std::vector<std::string> engine;
        for (const std::size_t index : indices) {
            engine.push_back(candidates.at(index).insertText);
        }
        expectStringListEq(engine, legacy, "filter pattern [" + toStd(pattern) + "]", __LINE__);
    }
}

void testSortParity() {
    const std::vector<CorpusEntry> entries = corpus();
    QStringList legacyRows;
    std::vector<builder::engine::CompletionCandidate> engineCandidates;
    for (const CorpusEntry& entry : entries) {
        legacyRows.append(displayOf(entry));
        engineCandidates.push_back(candidateOf(entry));
    }
    QCodeEditorDetail::sortCompletionsSemantically(&legacyRows);
    builder::engine::sortCompletionsSemantically(engineCandidates);

    std::vector<std::string> legacy;
    for (const QString& row : legacyRows) {
        legacy.push_back(toStd(row));
    }
    std::vector<std::string> engine;
    for (const builder::engine::CompletionCandidate& c : engineCandidates) {
        engine.push_back(c.insertText + "\t" + c.annotation + "\t" + c.kind);
    }
    expectStringListEq(engine, legacy, "sortCompletionsSemantically corpus", __LINE__);
}

// The legacy expandCommonCompletionPrefix core, with QString.
std::optional<QString> legacyCommonPrefix(const QStringList& visibleDisplays,
                                          const QString& currentPrefix) {
    if (visibleDisplays.size() < 2) {
        return std::nullopt;
    }
    const auto insertTextOf = [](const QString& display) {
        QString text = display;
        const int tab = text.indexOf(QLatin1Char('\t'));
        if (tab >= 0) {
            text.truncate(tab);
        }
        return text;
    };
    QString commonPrefix = insertTextOf(visibleDisplays.first());
    for (int row = 1; row < visibleDisplays.size(); ++row) {
        const QString candidate = insertTextOf(visibleDisplays.at(row));
        int commonLen = 0;
        const int maxLen = qMin(commonPrefix.length(), candidate.length());
        while (commonLen < maxLen
               && commonPrefix.at(commonLen).toCaseFolded() == candidate.at(commonLen).toCaseFolded()) {
            ++commonLen;
        }
        commonPrefix.truncate(commonLen);
        if (commonPrefix.isEmpty()) {
            return std::nullopt;
        }
    }
    if (commonPrefix.length() <= currentPrefix.length()
        || !commonPrefix.startsWith(currentPrefix, Qt::CaseInsensitive)) {
        return std::nullopt;
    }
    return commonPrefix;
}

void testCommonPrefixParity() {
    struct CommonCase {
        std::vector<QString> inserts;
        QString typed;
    };
    const std::vector<CommonCase> cases = {
        {{fromUtf8("foobar"), fromUtf8("fooBar"), fromUtf8("foobaz")}, fromUtf8("foo")},
        {{fromUtf8("foobar"), fromUtf8("fooBar"), fromUtf8("foobaz")}, fromUtf8("FOO")},
        {{fromUtf8("foobar"), fromUtf8("foobaz")}, fromUtf8("fooba")},
        {{fromUtf8("foobar"), fromUtf8("foobaz")}, fromUtf8("xyz")},
        {{fromUtf8("apple"), fromUtf8("banana")}, fromUtf8("")},
        {{fromUtf8("abx"), fromUtf8("aby")}, fromUtf8("")},
        {{fromUtf8("@setup"), fromUtf8("@setupZ")}, fromUtf8("@s")},
        {{fromUtf8(u8"@\u0130tem"), fromUtf8(u8"@\u0130tems")}, fromUtf8(u8"@\u0130")},
        {{fromUtf8(u8"@\u0130tem"), fromUtf8(u8"@\u0130tems")}, fromUtf8("@i")},
        {{fromUtf8(u8"\u03a3igma"), fromUtf8(u8"\u03c3igma")}, fromUtf8(u8"\u03c3")},
        {{fromUtf8(u8"\u03a3igma"), fromUtf8(u8"\u03c2igma")}, fromUtf8("")},
        {{fromUtf8(u8"stra\u00dfe"), fromUtf8("STRASSE")}, fromUtf8("str")},
        {{fromUtf8(u8"\u00e9clair"), fromUtf8(u8"\u00e9cole")}, fromUtf8(u8"\u00e9")},
        {{fromUtf8(u8"e\u0301clair"), fromUtf8(u8"e\u0301cole")}, fromUtf8("e")},
        {{QString::fromUcs4(U"a\U0001F600alpha"), QString::fromUcs4(U"a\U0001F600alpine")}, fromUtf8("a")},
        {{fromUtf8(u8"\u017fabc"), fromUtf8("sabd")}, fromUtf8(u8"\u017fa")},
        {{fromUtf8(u8"\u041f\u0440\u0438\u0432\u0435\u0442"), fromUtf8(u8"\u043f\u0440\u0438\u0432\u0435\u0442")},
         fromUtf8(u8"\u043f")},
        {{fromUtf8("foobar")}, fromUtf8("")},
        {{fromUtf8("FOObar"), fromUtf8("foobar")}, fromUtf8("f")},
    };
    for (const CommonCase& testCase : cases) {
        QStringList displays;
        std::vector<builder::engine::CompletionCandidate> candidates;
        std::vector<std::size_t> visible;
        for (std::size_t i = 0; i < testCase.inserts.size(); ++i) {
            displays.append(testCase.inserts[i] + fromUtf8("\tA\tFunction"));
            candidates.push_back(builder::engine::CompletionCandidate{toStd(testCase.inserts[i]), "A",
                                                                      "Function"});
            visible.push_back(i);
        }
        const std::optional<QString> legacy = legacyCommonPrefix(displays, testCase.typed);
        const std::optional<std::string> engine =
            builder::engine::commonCompletionPrefix(candidates, visible, toStd(testCase.typed));
        const std::string context = "common prefix typed=[" + toStd(testCase.typed) + "]";
        EXPECT(legacy.has_value() == engine.has_value());
        if (legacy.has_value() && engine.has_value()) {
            expectStringListEq({*engine}, {toStd(*legacy)}, context, __LINE__);
        } else if (legacy.has_value() != engine.has_value()) {
            std::cerr << "  legacy: " << (legacy ? toStd(*legacy) : std::string("<none>"))
                      << " engine: " << (engine ? *engine : std::string("<none>")) << "\n";
        }
    }
}

template <std::size_t Size>
char32_t lookupMapping(const std::array<std::pair<char32_t, char32_t>, Size>& table, char32_t cp) {
    const auto it = std::lower_bound(table.begin(), table.end(), cp,
                                     [](const std::pair<char32_t, char32_t>& entry, char32_t needle) {
                                         return entry.first < needle;
                                     });
    return (it != table.end() && it->first == cp) ? it->second : cp;
}

template <std::size_t Size>
bool tableContains(const std::array<std::pair<char32_t, char32_t>, Size>& table, char32_t cp) {
    const auto it = std::lower_bound(table.begin(), table.end(), cp,
                                     [](const std::pair<char32_t, char32_t>& entry, char32_t needle) {
                                         return entry.first < needle;
                                     });
    return it != table.end() && it->first == cp;
}

void testCaseTablesParity() {
    using namespace builder::engine::unicode_case;
    const auto strictlySorted = [](const auto& table) {
        for (std::size_t i = 1; i < table.size(); ++i) {
            if (!(table[i - 1].first < table[i].first)) {
                return false;
            }
        }
        return true;
    };
    EXPECT(strictlySorted(kToLower));
    EXPECT(strictlySorted(kToCaseFolded));
    EXPECT(!tableContains(kToLower, 0x0130));
    EXPECT(!tableContains(kToCaseFolded, 0x0130));

    int mismatches = 0;
    for (char32_t cp = 0; cp <= 0x10FFFF; ++cp) {
        const char32_t expectedLower = QChar::toLower(cp);
        const char32_t actualLower = lookupMapping(kToLower, cp);
        if (actualLower != expectedLower) {
            if (mismatches < 10) {
                std::cerr << "toLower mismatch U+" << std::hex << static_cast<unsigned>(cp)
                          << ": table=U+" << static_cast<unsigned>(actualLower) << " Qt=U+"
                          << static_cast<unsigned>(expectedLower) << std::dec << "\n";
            }
            ++mismatches;
        }
        const char32_t expectedFold = QChar::toCaseFolded(cp);
        const char32_t actualFold = lookupMapping(kToCaseFolded, cp);
        if (actualFold != expectedFold) {
            if (mismatches < 10) {
                std::cerr << "toCaseFolded mismatch U+" << std::hex << static_cast<unsigned>(cp)
                          << ": table=U+" << static_cast<unsigned>(actualFold) << " Qt=U+"
                          << static_cast<unsigned>(expectedFold) << std::dec << "\n";
            }
            ++mismatches;
        }
    }
    EXPECT(mismatches == 0);
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    testFilterParity();
    testSortParity();
    testCommonPrefixParity();
    testCaseTablesParity();

    if (g_failures == 0) {
        std::cout << "legacy_parity_tests: ALL PASSED\n";
        return EXIT_SUCCESS;
    }
    std::cerr << "legacy_parity_tests: " << g_failures << " FAILED\n";
    return EXIT_FAILURE;
}
