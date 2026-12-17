// Reconciliation tests: the native document is the single text/undo authority
// behind a QML TextEdit. Runs offscreen.
#include "CodeDocumentBridge.h"
#include "CodeGutter.h"
#include "DesignSystem.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QInputMethodEvent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

class BridgeTests : public QObject {
    Q_OBJECT

private:
    QQuickView* view = nullptr;
    QQuickItem* edit = nullptr;
    CodeDocumentBridge* bridge = nullptr;
    CodeGutter* gutter = nullptr;

    QTextDocument* doc() const { return edit->property("textDocument").value<QQuickTextDocument*>()->textDocument(); }
    QString viewText() const { return doc()->toPlainText(); }
    int cursor() const { return edit->property("cursorPosition").toInt(); }
    void setCursor(int pos) { edit->setProperty("cursorPosition", pos); }
    void select(int a, int b) { QMetaObject::invokeMethod(edit, "select", Q_ARG(int, a), Q_ARG(int, b)); }
    void load(const QString& text) {
        bridge->loadText(text);
        QCoreApplication::processEvents();
    }
    void key(Qt::Key k, Qt::KeyboardModifiers m = Qt::NoModifier) { QTest::keyClick(view, k, m); }
    void type(const QString& s) { for (QChar c : s) QTest::keyClick(view, c.toLatin1()); }
    void consistent() {
        QCoreApplication::processEvents();
        QCOMPARE(viewText(), bridge->coreText());
        QCOMPARE(bridge->resyncCount(), 0);
    }
    void imeCommit(const QString& commit, const QString& preedit = {}) {
        QInputMethodEvent event(preedit, {});
        event.setCommitString(commit);
        QCoreApplication::sendEvent(view, &event);
    }
    void imePreedit(const QString& preedit) {
        QInputMethodEvent event(preedit, {});
        QCoreApplication::sendEvent(view, &event);
    }

private slots:
    void initTestCase() {
        Playground::UI::installDesignSystem(*qApp);
        view = new QQuickView;
        view->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        view->setResizeMode(QQuickView::SizeRootObjectToView);
        view->loadFromModule("Builder.Editor", "CodeEditorView");
        QVERIFY2(view->status() == QQuickView::Ready, qPrintable(view->errors().value(0).toString()));
        view->resize(600, 400);
        view->show();
        QVERIFY(QTest::qWaitForWindowExposed(view));
        auto* root = view->rootObject();
        edit = root->property("textEdit").value<QQuickItem*>();
        bridge = root->property("bridge").value<CodeDocumentBridge*>();
        gutter = root->property("gutter").value<CodeGutter*>();
        QVERIFY(edit && bridge && gutter);
        edit->forceActiveFocus();
        QTRY_VERIFY(edit->hasActiveFocus());
        QVERIFY(!doc()->isUndoRedoEnabled());
    }
    void cleanupTestCase() { delete view; }

    void init() { bridge->resetStats(); }

    void typingCoalescesAndUndoes() {
        load(QStringLiteral("int a;\n"));
        setCursor(6);
        type(QStringLiteral("bcd"));
        QCOMPARE(bridge->coreText(), QStringLiteral("int a;bcd\n"));
        consistent();
        QCOMPARE(bridge->undoDepth(), 1);
        QVERIFY(bridge->maxForwardedUnits() <= 1); // no whole-document forwarding
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("int a;\n"));
        consistent();
        QCOMPARE(cursor(), 6);
        key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("int a;bcd\n"));
        consistent();
    }

    void backspaceAndDeleteSelection() {
        load(QStringLiteral("abcdef\n"));
        setCursor(6);
        key(Qt::Key_Backspace);
        key(Qt::Key_Backspace);
        QCOMPARE(bridge->coreText(), QStringLiteral("abcd\n"));
        QCOMPARE(bridge->undoDepth(), 1);
        select(0, 2);
        key(Qt::Key_Delete);
        QCOMPARE(bridge->coreText(), QStringLiteral("cd\n"));
        consistent();
        key(Qt::Key_Z, Qt::ControlModifier);
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("abcdef\n"));
        consistent();
    }

    void softTabAndBlockIndentOneUndo() {
        load(QStringLiteral("ab\nline1\nline2\nline3\n"));
        setCursor(2);
        key(Qt::Key_Tab);
        QCOMPARE(bridge->coreText(), QStringLiteral("ab  \nline1\nline2\nline3\n"));
        consistent();
        const int depth = bridge->undoDepth();
        select(7, 18); // line1..line3 partially
        key(Qt::Key_Tab);
        QCOMPARE(bridge->coreText(), QStringLiteral("ab  \n    line1\n    line2\n    line3\n"));
        QCOMPARE(bridge->undoDepth(), depth + 1);
        consistent();
        // Selection still spans the indented lines; Shift+Tab removes one level.
        key(Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("ab  \nline1\nline2\nline3\n"));
        QCOMPARE(bridge->undoDepth(), depth + 2);
        consistent();
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("ab  \n    line1\n    line2\n    line3\n"));
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("ab  \nline1\nline2\nline3\n"));
        consistent();
    }

    void enterInheritsLeadingWhitespaceOnly() {
        load(QStringLiteral("    if (x) {\n"));
        setCursor(12);
        key(Qt::Key_Return);
        QCOMPARE(bridge->coreText(), QStringLiteral("    if (x) {\n    \n"));
        QCOMPARE(cursor(), 17);
        consistent();
    }

    void closingBraceDedentsOneUndo() {
        load(QStringLiteral("x\n        \n"));
        setCursor(10);
        const int depth = bridge->undoDepth();
        type(QStringLiteral("}"));
        QCOMPARE(bridge->coreText(), QStringLiteral("x\n    }\n"));
        QCOMPARE(bridge->undoDepth(), depth + 1);
        consistent();
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("x\n        \n"));
        consistent();
    }

    void lifecycleExpansion() {
        load(QStringLiteral("  @init\n"));
        setCursor(7);
        key(Qt::Key_Return);
        QCOMPARE(bridge->coreText(), QStringLiteral("  @init\n  \n  @endinit\n"));
        QCOMPARE(cursor(), 10);
        QCOMPARE(bridge->undoDepth(), 1);
        consistent();
        // Existing closer is not duplicated.
        load(QStringLiteral("@release\n@endrelease\n"));
        setCursor(8);
        key(Qt::Key_Return);
        QCOMPARE(bridge->coreText(), QStringLiteral("@release\n\n@endrelease\n"));
        consistent();
    }

    void imePreeditIsTransientAndCommitReconciles() {
        load(QStringLiteral("x = ;\n"));
        setCursor(4);
        const auto revision = bridge->revision();
        imePreedit(QStringLiteral("ㅎ"));
        imePreedit(QStringLiteral("하"));
        QCOMPARE(bridge->revision(), revision);       // preedit never reaches core
        QCOMPARE(bridge->coreText(), QStringLiteral("x = ;\n"));
        imeCommit(QStringLiteral("한"));
        QCOMPARE(bridge->coreText(), QStringLiteral("x = 한;\n"));
        consistent();
        // Supplementary-plane commit and a backspace over the surrogate pair.
        imeCommit(QStringLiteral("😀"));
        QCOMPARE(bridge->coreText(), QStringLiteral("x = 한😀;\n"));
        key(Qt::Key_Backspace);
        QCOMPARE(bridge->coreText(), QStringLiteral("x = 한;\n"));
        consistent();
        // Combining sequence.
        imeCommit(QStringLiteral("e\u0301"));
        QCOMPARE(bridge->coreText(), QStringLiteral("x = 한e\u0301;\n"));
        consistent();
        key(Qt::Key_Z, Qt::ControlModifier);
        consistent();
    }

    void pasteMultiLine() {
        load(QStringLiteral("a\n"));
        setCursor(1);
        QGuiApplication::clipboard()->setText(QStringLiteral("x\n  y\nz"));
        key(Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("ax\n  y\nz\n"));
        consistent();
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("a\n"));
        consistent();
    }

    void externalEditSharesHistory() {
        load(QStringLiteral("line\n"));
        setCursor(4);
        type(QStringLiteral("X"));
        QVERIFY(bridge->externalEdit(0, 0, QStringLiteral("// api\n")));
        QCOMPARE(bridge->coreText(), QStringLiteral("// api\nlineX\n"));
        QCOMPARE(cursor(), 12); // user cursor shifted by the external insertion, not moved
        consistent();
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("lineX\n"));
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("line\n"));
        key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        consistent();
    }

    void documentSwitchingKeepsSeparateHistory() {
        load(QStringLiteral("first\n"));
        setCursor(5);
        type(QStringLiteral("1"));
        const int second = bridge->addDocument(QStringLiteral("second\n"));
        bridge->switchToDocument(second, cursor(), cursor(), cursor());
        consistent();
        QCOMPARE(bridge->undoDepth(), 0);
        setCursor(6);
        type(QStringLiteral("2"));
        QCOMPARE(bridge->coreText(), QStringLiteral("second2\n"));
        bridge->switchToDocument(0, cursor(), cursor(), cursor());
        consistent();
        QCOMPARE(bridge->coreText(), QStringLiteral("first1\n"));
        QCOMPARE(cursor(), 6);
        key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(bridge->coreText(), QStringLiteral("first\n"));
        bridge->switchToDocument(second, cursor(), cursor(), cursor());
        QCOMPARE(bridge->coreText(), QStringLiteral("second2\n"));
        consistent();
        bridge->switchToDocument(0, 0, 0, 0);
    }

    void hangingIndentAndGutterMapping() {
        const QString longLine = QStringLiteral("        value = compute(alpha, beta, gamma, delta, epsilon, zeta, eta, theta, iota, kappa, lambda, mu);");
        load(QStringLiteral("top\n") + longLine + QStringLiteral("\nend\n"));
        view->resize(360, 400);
        QTRY_VERIFY(edit->width() < 360);
        QCoreApplication::processEvents();
        const QTextBlock block = doc()->findBlockByNumber(1);
        const qreal advance = QFontMetricsF(doc()->defaultFont()).horizontalAdvance(QLatin1Char(' '));
        QCOMPARE(block.blockFormat().leftMargin(), 8 * advance);
        QTextLayout* layout = block.layout();
        QTRY_VERIFY(layout->lineCount() >= 2);
        // First row starts at column 0, continuation rows at the leading whitespace.
        QVERIFY(qAbs(layout->lineAt(0).x() - 0.0) < 0.5);
        QVERIFY(qAbs(layout->lineAt(1).x() - 8 * advance) < 0.5);
        QCOMPARE(bridge->coreText(), QStringLiteral("top\n") + longLine + QStringLiteral("\nend\n")); // text unchanged

        const QVariantList rows = gutter->visibleRows();
        QStringList labels;
        for (const auto& row : rows) labels << row.toList().value(1).toString();
        const int continuation = labels.count(QStringLiteral("|"));
        QCOMPARE(continuation, layout->lineCount() - 1);
        QCOMPARE(labels.first(), QStringLiteral("1"));
        QVERIFY(labels.contains(QStringLiteral("3")));

        // Outdent via Shift+Tab updates the hanging indent immediately.
        setCursor(10);
        key(Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(doc()->findBlockByNumber(1).blockFormat().leftMargin(), 4 * advance);
        // Typed leading whitespace updates it after the queued flush.
        setCursor(4);
        type(QStringLiteral("  "));
        QTRY_COMPARE(doc()->findBlockByNumber(1).blockFormat().leftMargin(), 6 * advance);
        consistent();

        // Narrow viewport clamps the continuation offset to keep one tab stop.
        view->resize(gutter->width() + 8 + 9 * advance, 400);
        QTRY_VERIFY(doc()->findBlockByNumber(1).blockFormat().leftMargin() < 6 * advance);
        view->resize(600, 400);
        QTRY_COMPARE(doc()->findBlockByNumber(1).blockFormat().leftMargin(), 6 * advance);
    }

};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    BridgeTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "bridge_tests.moc"
