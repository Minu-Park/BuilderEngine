#include "CodeEditor/QCodeEditor.h"
#include "CodeEditor/LibraryRegistry.h"
#include "CodeEditor/BuildService.h"
#include "CodeEditor/ToolPaths.h"
#ifdef Q_OS_WIN
#include "CodeEditor/WindowsToolchain.h"
#endif
#include <QScopeGuard>

#include <QAbstractItemView>
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QImage>
#include <QKeyEvent>
#include <QSettings>
#include <QStringListModel>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextLayout>
#include <QtTest>

namespace {

QString completionSymbol(const QString& completion) {
    return QCodeEditorDetail::completionInsertTextFromDisplay(completion);
}

QTextCharFormat formatAt(const QTextBlock& block, const int column) {
    if (!block.isValid() || !block.layout()) {
        return {};
    }
    for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
        if (column >= range.start && column < range.start + range.length) {
            return range.format;
        }
    }
    return {};
}

int occurrences(const QString& text, const QString& value) {
    int count = 0;
    int offset = 0;
    while ((offset = text.indexOf(value, offset)) >= 0) {
        ++count;
        offset += value.size();
    }
    return count;
}

class TestCodeEditor final : public QCodeEditor {
public:
    using QCodeEditor::blockBoundingGeometry;
    using QCodeEditor::contentOffset;
};

// Neutral consumer dialect that exercises every dialect hook.
CodeEditorDialect testDialect() {
    CodeEditorDialect dialect;
    dialect.blockMarkers = {
        {QStringLiteral("@setup"), QStringLiteral("@endsetup"),
         QColor(QStringLiteral("#2563EB")), QColor(QStringLiteral("#EFF6FF"))},
        {QStringLiteral("@teardown"), QStringLiteral("@endteardown"),
         QColor(QStringLiteral("#7C3AED")), QColor(QStringLiteral("#F5F3FF"))}};
    dialect.emphasizedCalls = {QStringLiteral("publish")};
    dialect.emphasizedCallColor = QColor(QStringLiteral("#E5007D"));

    CodeEditorCommentDirective tunable;
    tunable.token = QStringLiteral("@tunable");
    tunable.highlightPattern = QStringLiteral("@tunable(?:-range)?(?:\\([^)]*\\))?");
    tunable.argumentPrefix = QStringLiteral("@tunable-range(");
    tunable.tabExpansion = QStringLiteral("-range()");
    tunable.tabExpansionCursorOffset = -1;
    dialect.commentDirectives = {tunable};
    return dialect;
}

// Dialect keyword rows belong to the consumer catalog, not the editor core.
QStringList testDialectCompletions() {
    return {
        QStringLiteral("@setup\tBlock\tKeyword"),
        QStringLiteral("@endsetup\tBlock boundary\tKeyword"),
        QStringLiteral("@teardown\tBlock\tKeyword"),
        QStringLiteral("@endteardown\tBlock boundary\tKeyword"),
        QStringLiteral("@tunable\tDirective\tKeyword")};
}

void installTestDialect(QCodeEditor* editor) {
    editor->setDialect(testDialect());
    editor->setCompletionCatalog(testDialectCompletions);
}

} // namespace

class CodeEditorTests final : public QObject {
    Q_OBJECT

private slots:
    void occurrencesFollowDocumentAndWord();
    void configuredToolPathsDoNotAssumeConsumerLayout();
    void markerExactMatchWinsFuzzySearch();
    void softTabUsesFourColumnStops();
    void selectedLinesIndentAndUnindentAsOneUndoStep();
    void returnInheritsLeadingWhitespaceWithoutBraceParsing();
    void closingBraceOutdentsIndentationOnlyLine();
    void wrappedContinuationAlignsWithLogicalIndent();
    void blockMarkerReturnCreatesOneUndoableBlock();
    void blockMarkerCompletionCreatesMatchingCloser();
    void blockMarkerPairPreservesIndentAndAvoidsDuplicates();
    void blockMarkerRequiresStandaloneCaseSensitiveLine();
    void completionSafelyReplacesReverseSelection();
    void directiveMovesIntoCommentAndExpandsOnTab();
    void blockMarkerAndCppColorsRemainStable();
    void blockMarkersUseDistinctLineBackgrounds();
    void editorWithoutDialectStaysPlainCpp();
    void libraryRegistryPersistsConfiguredEntries();
    void libraryRegistryIgnoresPredecessorKeys();
    void libraryRegistryWithoutSettingsPathRemainsInMemory();
    void libraryRegistryKeepsLinkAndRuntimeSearchSeparate();
    void compilePlanUsesCompilerSpecificStandardFlag();
};

void CodeEditorTests::occurrencesFollowDocumentAndWord()
{
    QCodeEditor editor;
    const auto moveCaret = [&](int position) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(position);
        editor.setTextCursor(cursor);
    };
    const auto highlighted = [&](const QString &word) {
        QList<int> positions;
        for (const auto& selection : editor.extraSelections()) {
            if (selection.cursor.selectedText() == word)
                positions.append(selection.cursor.selectionStart());
        }
        return positions;
    };

    const QString token = QStringLiteral("token");
    const QString tokens = QStringLiteral("tokens");
    editor.setPlainText(QStringLiteral("token tokens token"));
    moveCaret(2);
    QCOMPARE(highlighted(token), (QList<int>{0, 13}));
    moveCaret(15);
    QCOMPARE(highlighted(token), (QList<int>{0, 13}));

    moveCaret(8);
    QCOMPARE(highlighted(tokens), (QList<int>{6}));
    QVERIFY(highlighted(token).isEmpty());
    moveCaret(2);
    QCOMPARE(highlighted(token), (QList<int>{0, 13}));
    QVERIFY(highlighted(tokens).isEmpty());

    QTextCursor edit(editor.document());
    edit.setPosition(13);
    edit.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    edit.removeSelectedText();
    moveCaret(2);
    QCOMPARE(highlighted(token), (QList<int>{0}));

    auto* replacement = new QTextDocument(&editor);
    replacement->setDocumentLayout(new QPlainTextDocumentLayout(replacement));
    replacement->setPlainText(QStringLiteral("x token token"));
    editor.setDocument(replacement);
    moveCaret(4);
    QCOMPARE(highlighted(token), (QList<int>{2, 8}));
}

void CodeEditorTests::configuredToolPathsDoNotAssumeConsumerLayout() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto old = CodeEditorTools::configured();
    const auto restore = qScopeGuard([old] { CodeEditorTools::configure(old); });
    const auto compiler = directory.filePath("consumer compiler.exe");
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), compiler));
    CodeEditorTools::configure({compiler, directory.filePath("language server.exe"), directory.filePath("SDK packages")});
    QCOMPARE(CodeEditorTools::configured().languageServer, directory.filePath("language server.exe"));
    QCOMPARE(CodeEditorTools::configured().windowsSdk, directory.filePath("SDK packages"));
#ifdef Q_OS_WIN
    QCOMPARE(WindowsToolchain::findBundledClangCl(), compiler);
    QVERIFY(QFile::remove(compiler));
    QVERIFY(WindowsToolchain::findBundledClangCl().isEmpty());
    // Missing-toolchain guidance is neutral unless the consumer supplies its own install route.
    const WindowsToolchainPaths missing;
    const auto neutral = WindowsToolchain::userFriendlyError(missing);
    QVERIFY(neutral.contains(QStringLiteral("Windows SDK C++ headers and libraries")));
    QVERIFY(neutral.contains(QStringLiteral("visualstudio.microsoft.com")));
    QVERIFY(!neutral.contains(QStringLiteral("application setup")));
    auto withHint = CodeEditorTools::configured();
    withHint.toolchainInstallHint = QStringLiteral("Install them from the consumer's maintenance menu.");
    CodeEditorTools::configure(withHint);
    QCOMPARE(CodeEditorTools::configured().toolchainInstallHint, withHint.toolchainInstallHint);
    const auto hinted = WindowsToolchain::userFriendlyError(missing);
    QVERIFY(hinted.endsWith(withHint.toolchainInstallHint));
    QVERIFY(!hinted.contains(QStringLiteral("visualstudio.microsoft.com")));
#endif
}

void CodeEditorTests::markerExactMatchWinsFuzzySearch() {
    QStringListModel model({
        QStringLiteral("@endsetup\tBlock boundary\tKeyword"),
        QStringLiteral("@setupZ\tBlock\tKeyword"),
        QStringLiteral("@setup\tBlock\tKeyword"),
        QStringLiteral("@setupA"),
        QStringLiteral("@\tsetup\tKeyword"),
        QStringLiteral("@\u0130tem\tBlock\tKeyword"),
        QStringLiteral("@i\u0307tem")
    });
    FuzzyFilterProxyModel proxy;
    proxy.setSourceModel(&model);
    proxy.setDynamicSortFilter(true);
    proxy.setFilterPattern(QStringLiteral("@SeTuP"));

    QCOMPARE(proxy.rowCount(), 4);
    QCOMPARE(completionSymbol(proxy.index(0, 0).data().toString()), QStringLiteral("@setup"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("@setupZ\tBlock\tKeyword"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("@setupA"));
    QCOMPARE(completionSymbol(proxy.index(3, 0).data().toString()), QStringLiteral("@endsetup"));

    // Whole-string lowercasing would expand U+0130 to i and a combining dot.
    proxy.setFilterPattern(QStringLiteral("@\u0130TEM"));
    QCOMPARE(proxy.rowCount(), 1);
    QCOMPARE(completionSymbol(proxy.index(0, 0).data().toString()), QStringLiteral("@\u0130tem"));
}

void CodeEditorTests::softTabUsesFourColumnStops() {
    for (const int column : {0, 1, 3, 4}) {
        QCodeEditor editor;
        editor.setPlainText(QString(column, QLatin1Char('x')));
        QTextCursor cursor = editor.textCursor();
        cursor.movePosition(QTextCursor::End);
        editor.setTextCursor(cursor);

        QTest::keyClick(&editor, Qt::Key_Tab);

        const int insertedSpaces = 4 - (column % 4);
        QCOMPARE(editor.toPlainText(),
                 QString(column, QLatin1Char('x')) + QString(insertedSpaces, QLatin1Char(' ')));
        QVERIFY(!editor.toPlainText().contains(QLatin1Char('\t')));
    }

    QCodeEditor editor;
    const qreal expectedTabWidth = QFontMetricsF(editor.font()).horizontalAdvance(QLatin1Char(' ')) * 4.0;
    QVERIFY(qAbs(editor.tabStopDistance() - expectedTabWidth) < 0.5);

    editor.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const qreal updatedTabWidth = QFontMetricsF(editor.font()).horizontalAdvance(QLatin1Char(' ')) * 4.0;
    QVERIFY(qAbs(editor.tabStopDistance() - updatedTabWidth) < 0.5);
}

void CodeEditorTests::selectedLinesIndentAndUnindentAsOneUndoStep() {
    const QString original = QStringLiteral("alpha\n  beta\n\ncharlie");
    const QString indented = QStringLiteral("    alpha\n      beta\n    \n    charlie");
    QCodeEditor editor;
    editor.setPlainText(original);

    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(2);
    cursor.setPosition(original.size() - 2, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), indented);
    QVERIFY(editor.textCursor().hasSelection());

    editor.undo();
    QCOMPARE(editor.toPlainText(), original);

    editor.setPlainText(QStringLiteral("\talpha\n  beta\n    gamma"));
    cursor = editor.textCursor();
    cursor.select(QTextCursor::Document);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Backtab);
    QCOMPARE(editor.toPlainText(), QStringLiteral("alpha\nbeta\ngamma"));

    editor.undo();
    QCOMPARE(editor.toPlainText(), QStringLiteral("\talpha\n  beta\n    gamma"));

    // A pending directive Tab expansion must not replace selected-line indentation.
    editor.setDialect(testDialect());
    editor.setPlainText(QStringLiteral("@tunabl"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QCompleter* completer = editor.findChild<QCompleter*>();
    QVERIFY(completer);
    completer->activated(QStringLiteral("@tunable\tDirective\tKeyword"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("// @tunable"));

    cursor = editor.textCursor();
    cursor.select(QTextCursor::Document);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), QStringLiteral("    // @tunable"));
}

void CodeEditorTests::returnInheritsLeadingWhitespaceWithoutBraceParsing() {
    QCodeEditor editor;
    editor.setPlainText(QStringLiteral("        class A{"));
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);

    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), QStringLiteral("        class A{\n        "));
    QCOMPARE(editor.textCursor().positionInBlock(), 8);

    editor.undo();
    QCOMPARE(editor.toPlainText(), QStringLiteral("        class A{"));

    editor.setPlainText(QStringLiteral("    }"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), QStringLiteral("    }\n    "));

    editor.setPlainText(QStringLiteral("\tlegacy();"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), QStringLiteral("\tlegacy();\n    "));
}

void CodeEditorTests::closingBraceOutdentsIndentationOnlyLine() {
    QCodeEditor editor;
    const QString beforeBrace = QStringLiteral("    class A{\n        ");
    editor.setPlainText(beforeBrace);
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);

    QTest::keyClicks(&editor, QStringLiteral("}"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("    class A{\n    }"));

    editor.undo();
    QCOMPARE(editor.toPlainText(), beforeBrace);

    editor.setPlainText(QStringLiteral("\t"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, QStringLiteral("}"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("}"));

    editor.setPlainText(QStringLiteral("        "));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QKeyEvent modifiedBrace(
        QEvent::KeyPress,
        Qt::Key_BracketRight,
        Qt::ControlModifier | Qt::AltModifier,
        QStringLiteral("}"));
    QApplication::sendEvent(&editor, &modifiedBrace);
    QCOMPARE(editor.toPlainText(), QStringLiteral("    }"));

    editor.setPlainText(QStringLiteral("    value"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, QStringLiteral("}"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("    value}"));
}

void CodeEditorTests::wrappedContinuationAlignsWithLogicalIndent() {
    QCodeEditor editor;
    editor.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor.resize(1200, 160);
    editor.show();
    const QString source = QStringLiteral(
        "    // Optional one-time setup after the script DLL is loaded and ready for processing.");
    editor.setPlainText(source);
    editor.document()->setModified(false);
    QCoreApplication::processEvents();
    QCOMPARE(editor.document()->firstBlock().layout()->lineCount(), 1);

    editor.resize(260, 160);
    QCoreApplication::processEvents();

    const QTextBlock block = editor.document()->firstBlock();
    QVERIFY(block.layout());
    QVERIFY(block.layout()->lineCount() > 1);
    const QTextLine firstLine = block.layout()->lineAt(0);
    const qreal expectedX = firstLine.cursorToX(4);
    for (int lineIndex = 1; lineIndex < block.layout()->lineCount(); ++lineIndex) {
        QVERIFY(qAbs(block.layout()->lineAt(lineIndex).x() - expectedX) < 1.0);
    }
    QCOMPARE(editor.toPlainText(), source);
    QVERIFY(!editor.document()->isModified());
    QVERIFY(!editor.document()->isUndoAvailable());

    editor.resize(1200, 160);
    QCoreApplication::processEvents();
    QCOMPARE(editor.document()->firstBlock().layout()->lineCount(), 1);
}

void CodeEditorTests::blockMarkerReturnCreatesOneUndoableBlock() {
    QCodeEditor editor;
    installTestDialect(&editor);
    editor.resize(600, 240);
    editor.show();
    editor.setFocus();
    QTest::keyClicks(&editor, QStringLiteral("@setup"));
    QTest::keyClick(&editor, Qt::Key_Return);

    QCOMPARE(editor.toPlainText(), QStringLiteral("@setup\n\n@endsetup"));
    QCOMPARE(editor.textCursor().blockNumber(), 1);
    QCOMPARE(editor.textCursor().positionInBlock(), 0);

    editor.undo();
    QCOMPARE(editor.toPlainText(), QStringLiteral("@setup"));
}

void CodeEditorTests::blockMarkerCompletionCreatesMatchingCloser() {
    QCodeEditor editor;
    installTestDialect(&editor);
    editor.resize(600, 240);
    editor.show();
    editor.setFocus();
    QTest::keyClicks(&editor, QStringLiteral("@teardow"));
    QCoreApplication::processEvents();
    QTest::keyClick(&editor, Qt::Key_Tab);

    QCOMPARE(editor.toPlainText(), QStringLiteral("@teardown\n\n@endteardown"));
    QCOMPARE(editor.textCursor().blockNumber(), 1);
    QCOMPARE(editor.textCursor().positionInBlock(), 0);
}

void CodeEditorTests::blockMarkerPairPreservesIndentAndAvoidsDuplicates() {
    QCodeEditor editor;
    installTestDialect(&editor);
    editor.setPlainText(QStringLiteral("    @teardown"));
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Enter);
    QCOMPARE(editor.toPlainText(), QStringLiteral("    @teardown\n    \n    @endteardown"));

    editor.setPlainText(QStringLiteral("@setup\nwork();\n@endsetup"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::Start);
    cursor.movePosition(QTextCursor::EndOfBlock);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(occurrences(editor.toPlainText(), QStringLiteral("@endsetup")), 1);
    QCOMPARE(editor.textCursor().blockNumber(), 1);
    QCOMPARE(editor.textCursor().positionInBlock(), 0);
}

void CodeEditorTests::blockMarkerRequiresStandaloneCaseSensitiveLine() {
    for (const QString& source : {
             QStringLiteral("value @setup"),
             QStringLiteral("@SETUP"),
             QStringLiteral("@setup // later")}) {
        QCodeEditor editor;
        installTestDialect(&editor);
        editor.setPlainText(source);
        QTextCursor cursor = editor.textCursor();
        cursor.movePosition(QTextCursor::End);
        editor.setTextCursor(cursor);
        QTest::keyClick(&editor, Qt::Key_Return);
        QVERIFY2(!editor.toPlainText().contains(QStringLiteral("@endsetup")),
                 qPrintable(source));
    }

    QCodeEditor selectedEditor;
    installTestDialect(&selectedEditor);
    selectedEditor.setPlainText(QStringLiteral("@setup"));
    QTextCursor selectedCursor = selectedEditor.textCursor();
    selectedCursor.select(QTextCursor::Document);
    selectedEditor.setTextCursor(selectedCursor);
    QTest::keyClick(&selectedEditor, Qt::Key_Return);
    QVERIFY(!selectedEditor.toPlainText().contains(QStringLiteral("@endsetup")));
}

void CodeEditorTests::completionSafelyReplacesReverseSelection() {
    QCodeEditor editor;
    installTestDialect(&editor);
    editor.setPlainText(QStringLiteral("keep @teardow"));
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(editor.toPlainText().size());
    cursor.setPosition(5, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);

    QCompleter* completer = editor.findChild<QCompleter*>();
    QVERIFY(completer);
    completer->activated(QStringLiteral("@teardown\tBlock\tKeyword"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("keep @teardown"));

    editor.setPlainText(QStringLiteral("@teardow"));
    cursor = editor.textCursor();
    cursor.setPosition(editor.toPlainText().size());
    cursor.setPosition(0, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    completer->activated(QStringLiteral("@teardown\tBlock\tKeyword"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("@teardown\n\n@endteardown"));
}

void CodeEditorTests::directiveMovesIntoCommentAndExpandsOnTab() {
    QCodeEditor editor;
    installTestDialect(&editor);
    editor.setPlainText(QStringLiteral("int gain = 5 @tunabl"));
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);

    QCompleter* completer = editor.findChild<QCompleter*>();
    QVERIFY(completer);
    completer->activated(QStringLiteral("@tunable\tDirective\tKeyword"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("int gain = 5 ; // @tunable"));
    QVERIFY(editor.textCursor().atBlockEnd());

    // Tab at the unchanged completion anchor inserts the argument form and
    // lands inside its parentheses.
    QTest::keyClick(&editor, Qt::Key_Tab);
    const QString expanded = QStringLiteral("int gain = 5 ; // @tunable-range()");
    QCOMPARE(editor.toPlainText(), expanded);
    QCOMPARE(editor.textCursor().positionInBlock(), expanded.indexOf(QLatin1Char('(')) + 1);

    // A directive already behind `//` stays untouched.
    editor.setPlainText(QStringLiteral("bool on = true; // @tunabl"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    completer->activated(QStringLiteral("@tunable\tDirective\tKeyword"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("bool on = true; // @tunable"));
}

void CodeEditorTests::blockMarkerAndCppColorsRemainStable() {
    QTextDocument document;
    CppHighlighter highlighter(&document);
    highlighter.setDialect(testDialect());
    document.setPlainText(QStringLiteral(
        "@setup\n"
        "if (ready) cv::cvtColor(input, output, code);\n"
        "@endsetup\n"
        "@teardown\n"
        "@endteardown\n"
        "publish(value); // @tunable-range(0, 1)"));
    highlighter.rehighlight();

    const QTextCharFormat setup = formatAt(document.findBlockByNumber(0), 0);
    const QTextCharFormat condition = formatAt(document.findBlockByNumber(1), 0);
    const QTextCharFormat qualifiedFunction = formatAt(document.findBlockByNumber(1), 15);
    const QTextCharFormat endSetup = formatAt(document.findBlockByNumber(2), 0);
    const QTextCharFormat teardown = formatAt(document.findBlockByNumber(3), 0);
    const QTextCharFormat endTeardown = formatAt(document.findBlockByNumber(4), 0);
    const QTextCharFormat emphasizedCall = formatAt(document.findBlockByNumber(5), 0);
    const QTextCharFormat directive = formatAt(document.findBlockByNumber(5), 20);

    QCOMPARE(setup.foreground().color(), QColor(QStringLiteral("#2563EB")));
    QCOMPARE(endSetup.foreground().color(), setup.foreground().color());
    QCOMPARE(teardown.foreground().color(), QColor(QStringLiteral("#7C3AED")));
    QCOMPARE(endTeardown.foreground().color(), teardown.foreground().color());
    QVERIFY(setup.foreground().color() != teardown.foreground().color());
    QCOMPARE(setup.fontWeight(), static_cast<int>(QFont::Bold));
    QCOMPARE(teardown.fontWeight(), static_cast<int>(QFont::Bold));
    QCOMPARE(condition.foreground().color(), QColor(QStringLiteral("#1E3A8A")));
    QCOMPARE(qualifiedFunction.foreground().color(), QColor(QStringLiteral("#2B5B84")));
    QCOMPARE(emphasizedCall.foreground().color(), QColor(QStringLiteral("#E5007D")));
    QCOMPARE(directive.foreground().color(), QColor(QStringLiteral("#5A6B64")));
    QCOMPARE(directive.fontWeight(), static_cast<int>(QFont::Bold));
}

void CodeEditorTests::blockMarkersUseDistinctLineBackgrounds() {
    TestCodeEditor editor;
    installTestDialect(&editor);
    // Narrower than the long comment line for any font, so the wrap assertion does not depend on the default family.
    const qreal commentWidth = QFontMetricsF(editor.font())
        .horizontalAdvance(QStringLiteral("    // Optional one-time setup after the script library is loaded."));
    editor.resize(qMax(160, qRound(commentWidth / 2.0)), 240);
    editor.setPlainText(QStringLiteral(
        "@setup\n"
        "    // Optional one-time setup after the script library is loaded.\n"
        "@endsetup\n"
        "process();\n"
        "@teardown\n"
        "    // Optional cleanup before the script library is unloaded.\n"
        "@endteardown"));
    editor.show();
    QApplication::processEvents();
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    editor.highlightCurrentLine();

    const auto backgroundAt = [&editor](const int blockNumber) {
        for (const QTextEdit::ExtraSelection& selection : editor.extraSelections()) {
            if (selection.cursor.blockNumber() == blockNumber
                && selection.format.hasProperty(QTextFormat::FullWidthSelection)) {
                return selection.format.background().color();
            }
        }
        return QColor();
    };

    const auto selectionStartAt = [&editor](const int blockNumber) {
        for (const QTextEdit::ExtraSelection& selection : editor.extraSelections()) {
            if (selection.cursor.blockNumber() == blockNumber
                && selection.format.hasProperty(QTextFormat::FullWidthSelection)) {
                return selection.cursor.positionInBlock();
            }
        }
        return -1;
    };

    const QColor setupBackground = backgroundAt(1);
    const QColor teardownBackground = backgroundAt(5);
    QCOMPARE(setupBackground, QColor(QStringLiteral("#EFF6FF")));
    QCOMPARE(teardownBackground, QColor(QStringLiteral("#F5F3FF")));
    QCOMPARE(selectionStartAt(1), 0);
    QCOMPARE(selectionStartAt(5), 0);
    const QTextBlock wrappedBlock = editor.document()->findBlockByNumber(1);
    QVERIFY(wrappedBlock.layout());
    QVERIFY(wrappedBlock.layout()->lineCount() > 1);
    const QTextLine continuation = wrappedBlock.layout()->lineAt(1);
    QVERIFY(continuation.x() > 0);

    QImage rendered(editor.viewport()->size(), QImage::Format_ARGB32);
    rendered.fill(Qt::transparent);
    editor.viewport()->render(&rendered);
    const QRectF blockGeometry = editor.blockBoundingGeometry(wrappedBlock).translated(editor.contentOffset());
    const int sampleX = qMax(0, qRound(editor.contentOffset().x() + continuation.x() / 2.0));
    const int sampleY = qRound(blockGeometry.top() + continuation.y() + continuation.height() / 2.0);
    QCOMPARE(rendered.pixelColor(sampleX, sampleY), QColor(QStringLiteral("#EFF6FF")));
    QVERIFY(setupBackground != teardownBackground);
    QCOMPARE(backgroundAt(3), QColor());
}

void CodeEditorTests::editorWithoutDialectStaysPlainCpp() {
    // The core owns C++ keywords only; no consumer keyword leaks into it.
    for (const QString& row : QCodeEditorDetail::defaultCompletionWords()) {
        QVERIFY2(!completionSymbol(row).startsWith(QLatin1Char('@')), qPrintable(row));
    }

    QCodeEditor editor;
    editor.setPlainText(QStringLiteral("@setup"));
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), QStringLiteral("@setup\n"));

    editor.setPlainText(QStringLiteral("int gain = 5 @tunabl"));
    cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::End);
    editor.setTextCursor(cursor);
    QCompleter* completer = editor.findChild<QCompleter*>();
    QVERIFY(completer);
    completer->activated(QStringLiteral("@tunable\tDirective\tKeyword"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("int gain = 5 @tunable"));

    QTextDocument document;
    CppHighlighter highlighter(&document);
    document.setPlainText(QStringLiteral("publish(value);\n@setup"));
    highlighter.rehighlight();
    QCOMPARE(formatAt(document.findBlockByNumber(0), 0).foreground().color(),
             QColor(QStringLiteral("#2B5B84")));
    QVERIFY(formatAt(document.findBlockByNumber(1), 1).fontWeight() != static_cast<int>(QFont::Bold));
}

void CodeEditorTests::libraryRegistryPersistsConfiguredEntries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString settingsPath = dir.filePath(QStringLiteral("editor.ini"));
    LibraryRegistry::instance()->initialize(settingsPath);

    CodeEditorLibrary library;
    library.id = QStringLiteral("Demo");
    library.displayName = QStringLiteral("Demo");
    library.includeDir = dir.path();
    library.libraryDir = dir.path();
    LibraryRegistry::instance()->setLibraries({library});

    LibraryRegistry::instance()->initialize(settingsPath);
    QCOMPARE(LibraryRegistry::instance()->library(QStringLiteral("Demo")).displayName,
             QStringLiteral("Demo"));

}

void CodeEditorTests::libraryRegistryIgnoresPredecessorKeys() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString settingsPath = dir.filePath(QStringLiteral("editor.ini"));
    {
        QSettings settings(settingsPath, QSettings::IniFormat);
        settings.setValue(QStringLiteral("RuntimeLibraries/List"), QStringList{QStringLiteral("Old")});
        settings.setValue(QStringLiteral("RuntimeLibraries/Old/DisplayName"), QStringLiteral("Old"));
    }

    LibraryRegistry::instance()->initialize(settingsPath);
    QVERIFY(LibraryRegistry::instance()->libraryIds().isEmpty());

    QSettings settings(settingsPath, QSettings::IniFormat);
    QVERIFY(settings.contains(QStringLiteral("CodeEditor/Libraries/List")));
    QVERIFY(settings.value(QStringLiteral("CodeEditor/Libraries/List")).toStringList().isEmpty());
}

void CodeEditorTests::libraryRegistryWithoutSettingsPathRemainsInMemory() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    LibraryRegistry::instance()->initialize({});
    CodeEditorLibrary library;
    library.id = QStringLiteral("Transient");
    library.displayName = QStringLiteral("Transient");
    library.includeDir = dir.path();
    library.libraryDir = dir.path();
    LibraryRegistry::instance()->setLibraries({library});
    QVERIFY(LibraryRegistry::instance()->libraryIds().contains(QStringLiteral("Transient")));

    LibraryRegistry::instance()->initialize({});
    QVERIFY(LibraryRegistry::instance()->libraryIds().isEmpty());
    QVERIFY(LibraryRegistry::instance()->lastBrowseDirectory().isEmpty());
}

void CodeEditorTests::libraryRegistryKeepsLinkAndRuntimeSearchSeparate() {
    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());
    const QDir root(scratch.path());
    QVERIFY(root.mkdir(QStringLiteral("first")));
    QVERIFY(root.mkdir(QStringLiteral("second")));
    const QDir first(root.filePath(QStringLiteral("first")));
    const QDir second(root.filePath(QStringLiteral("second")));
    const auto createFile = [](const QString& path) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly);
    };

#if defined(Q_OS_WIN)
    const QString secondName = QStringLiteral("second.LiB");
    const QString firstLinkFile = QStringLiteral("first-1.lib");
    const QString secondLinkFile = QStringLiteral("libsecond.LiB");
    const QString wrongLinkFile = QStringLiteral("libsecond-other.LiB");
#elif defined(Q_OS_MACOS)
    const QString secondName = QStringLiteral("second");
    const QString firstLinkFile = QStringLiteral("libfirst-1.dylib");
    const QString secondLinkFile = QStringLiteral("libsecond.a");
    const QString wrongLinkFile = QStringLiteral("libsecond.dll");
#else
    const QString secondName = QStringLiteral("second");
    const QString firstLinkFile = QStringLiteral("libfirst-1.so");
    const QString secondLinkFile = QStringLiteral("libsecond.a");
    const QString wrongLinkFile = QStringLiteral("libsecond.dll");
#endif
    QVERIFY(createFile(first.filePath(firstLinkFile)));
    // A matching directory in the first search location is not a binary.
    QVERIFY(first.mkdir(secondLinkFile));
    QVERIFY(createFile(second.filePath(secondLinkFile)));
    QVERIFY(createFile(second.filePath(wrongLinkFile)));

    CodeEditorLibrary library;
    library.includeDir = root.absolutePath();
    library.libraryDir = QStringLiteral(" %1 | %2 ").arg(first.absolutePath(), second.absolutePath());
    library.libraries = {QStringLiteral("first"), secondName};
#ifdef Q_OS_WIN
    QVERIFY(root.mkdir(QStringLiteral("runtime")));
    const QDir runtime(root.filePath(QStringLiteral("runtime")));
    const QString secondRuntimeFile = QStringLiteral("libsecond-1.dll");
    QVERIFY(createFile(runtime.filePath(QStringLiteral("first-1.dll"))));
    QVERIFY(createFile(runtime.filePath(secondRuntimeFile)));
    library.runtimeDir = QStringLiteral(" %1 ").arg(runtime.absolutePath());
#else
    library.runtimeDir = root.filePath(QStringLiteral("not-a-runtime-directory"));
#endif

    const auto valid = LibraryRegistry::validateLibrary(library);
    QVERIFY2(valid.ok, qPrintable(valid.errorDetail));

    QVERIFY(QFile::remove(second.filePath(secondLinkFile)));
#ifdef Q_OS_WIN
    QVERIFY(QFile::remove(runtime.filePath(secondRuntimeFile)));
    // Neither an identically named file in a link directory nor a directory
    // in the runtime path satisfies the runtime DLL check.
    QVERIFY(createFile(second.filePath(secondRuntimeFile)));
    QVERIFY(runtime.mkdir(secondRuntimeFile));
#endif
    const auto missingLink = LibraryRegistry::validateLinkLibraries(library);
    QVERIFY(!missingLink.ok);
    QVERIFY(missingLink.errorDetail.contains(secondName));
    QCOMPARE(LibraryRegistry::validateLibrary(library).errorDetail, missingLink.errorDetail);

    library.includeDir = root.filePath(QStringLiteral("not-an-include-directory"));
    const auto missingPath = LibraryRegistry::validatePaths(library);
    QVERIFY(!missingPath.ok);
    QCOMPARE(LibraryRegistry::validateLibrary(library).errorDetail, missingPath.errorDetail);

    library.includeDir = root.absolutePath();
    QVERIFY(createFile(second.filePath(secondLinkFile)));
#ifdef Q_OS_WIN
    const auto missingRuntime = LibraryRegistry::validateRuntimeLibraries(library);
    QVERIFY(!missingRuntime.ok);
    QVERIFY(missingRuntime.errorDetail.contains(secondName));
    QVERIFY(missingRuntime.errorDetail != missingLink.errorDetail);
    QCOMPARE(LibraryRegistry::validateLibrary(library).errorDetail, missingRuntime.errorDetail);
#else
    QVERIFY(LibraryRegistry::validateLibrary(library).ok);
#endif
}

void CodeEditorTests::compilePlanUsesCompilerSpecificStandardFlag() {
    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());

    const QString sourcePath = QDir(scratch.path()).filePath(QStringLiteral("unit.cpp"));
    QFile source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly | QIODevice::Text));
    source.write("extern \"C\" int probe() { return 0; }\n");
    source.close();

    CompileRequest request;
    request.scratchDir = scratch.path();
    request.sourceFileName = QStringLiteral("unit.cpp");
    request.extraIncludeDirs = QStringList{scratch.path(), scratch.path()};

    BuildEnvironment gnuLike;
    // `prepare` only validates that the path is executable; the plan is not
    // launched here.  Reuse this test binary so the contract is portable
    // across Windows, Linux, and macOS hosts without assuming `/usr/bin/c++`.
    gnuLike.compilerPath = QCoreApplication::applicationFilePath();
    gnuLike.compilerId = QStringLiteral("Clang");
    gnuLike.sharedLibrarySuffix = QStringLiteral(".dylib");
    gnuLike.extraIncludeDirs = QStringList{scratch.path()};

    CompilePlan gnuPlan;
    QString error;
    QVERIFY2(CppBuildService::prepare(gnuLike, request, &gnuPlan, &error), qPrintable(error));
    QVERIFY(gnuPlan.arguments.contains(QStringLiteral("-std=c++20")));
    QVERIFY(!gnuPlan.arguments.contains(QStringLiteral("-std:c++20")));
    QCOMPARE(gnuPlan.arguments.count(QStringLiteral("-I") + scratch.path()), 1);
    // Artifact names follow the source base name instead of a consumer-specific name.
    QVERIFY2(gnuPlan.outputFileName.startsWith(QStringLiteral("libunit_"))
                 && gnuPlan.outputFileName.endsWith(QStringLiteral(".dylib")),
             qPrintable(gnuPlan.outputFileName));

    BuildEnvironment msvcLike;
    msvcLike.compilerPath = QStringLiteral("cl");
    msvcLike.compilerId = QStringLiteral("MSVC");
    msvcLike.sharedLibrarySuffix = QStringLiteral(".dll");

    CompilePlan msvcPlan;
    QVERIFY2(CppBuildService::prepare(msvcLike, request, &msvcPlan, &error), qPrintable(error));
    QVERIFY(msvcPlan.arguments.contains(QStringLiteral("/std:c++20")));
    QVERIFY2(msvcPlan.outputFileName.startsWith(QStringLiteral("unit_"))
                 && msvcPlan.outputFileName.endsWith(QStringLiteral(".dll")),
             qPrintable(msvcPlan.outputFileName));
}

QTEST_MAIN(CodeEditorTests)
#include "CodeEditorTests.moc"
