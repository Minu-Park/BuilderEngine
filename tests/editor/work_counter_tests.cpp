// Deterministic editor work counters (#1053 §7): per keystroke and per command
// the work must be bounded by the touched lines and independent of document
// size. No wall-clock or memory thresholds.
//
// Every asserted counter is owned by the editor or measured on the view's
// QTextDocument, so it is deterministic across platforms and render loops:
// blocks reported changed to the TextEdit (contentsChange spans, which drive
// its relayout and node updates), highlighted blocks, hanging-indent blocks
// recomputed, UTF-16 units forwarded to the native document, resyncs and full
// loads. Scene-graph glyph-node creation (Qt's qt.quick.text.noderecycling
// debug category) is logged as a diagnostic only: it depends on the font
// atlas and the render loop, and varies between runs on Windows.
#include "doc_gen.hpp"
#include "CodeDecorations.h"
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"

#include <QApplication>
#include <QLoggingCategory>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTextBlock>
#include <QTextDocument>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {
int g_glyphNodesCreated = 0;
QtMessageHandler g_previous = nullptr;
void countNodes(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    if (qstrcmp(context.category, "qt.quick.text.noderecycling") == 0) {
        if (message.contains(QLatin1String("Creating new glyph node"))) ++g_glyphNodesCreated;
        return;
    }
    if (g_previous) g_previous(type, context, message);
}

struct Counters {
    qint64 changedBlocksPerKey = 0;
    qint64 indentBlocksPerKey = 0;
    int fullLoads = 0;
    int glyphNodesPerKey = 0; // diagnostic only
    qint64 highlightedBlocks = 0;
    int forwardedUnits = 0;
    int resyncs = 0;
    int tabGlyphNodes = 0;
    qint64 tabHighlightedBlocks = 0;
    qint64 tabChangedBlocks = 0;
    qint64 tabIndentBlocks = 0;
    // Decoration work for one explicit refresh (visible lines only).
    qint64 decorationLines = 0;
    qint64 decorationMarkerLines = 0;
    qint64 decorationOccurrenceLines = 0;
    qint64 caretDecorationLines = 0;
    // Completion-assistance rows examined per keystroke burst: with the
    // popup closed (typing burst) and with the '@' catalog popup open.
    qint64 assistRowsClosedPopup = 0;
    qint64 assistRowsCatalog = 0;
    bool catalogPopupVisible = false;
};
} // namespace

class WorkCounterTests : public QObject {
    Q_OBJECT

    // With `attached`, the measured document is a host-owned document
    // presented through attachDocument instead of a bridge slot; the bounds
    // must be the same.
    Counters measure(int lines, bool attached = false) {
        builder::engine::Workspace hostWorkspace;
        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(":/qt/qml"));
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.loadFromModule("Builder.Editor", "CodeEditorView");
        view.resize(700, 500);
        view.show();
        if (!QTest::qWaitForWindowExposed(&view)) return {};
        auto* root = view.rootObject();
        auto* edit = root->property("textEdit").value<QQuickItem*>();
        auto* bridge = root->property("bridge").value<CodeDocumentBridge*>();
        auto* decorations = root->property("decorations").value<CodeDecorations*>();
        QTextDocument* viewDocument =
            edit->property("textDocument").value<QQuickTextDocument*>()->textDocument();
        edit->forceActiveFocus();
        builder::engine::Document* hostDocument = nullptr;
        if (attached) {
            const builder::engine::DocumentId id =
                hostWorkspace.createDocument(generateDocument(lines).toStdString());
            hostDocument = hostWorkspace.findDocument(id);
            bridge->attachDocument(hostDocument);
        } else {
            bridge->loadText(generateDocument(lines));
        }
        // Mid-document long line; same relative content for every size.
        const QString text = bridge->coreText();
        int pos = 0;
        const int target = lines / 2 - (lines / 2) % 8 + 4;
        for (int i = 0, line = 0; i < text.size() && line < target; ++i) if (text[i] == u'\n') { ++line; pos = i + 1; }
        edit->setProperty("cursorPosition", pos + 20);
        (void)view.grabWindow();
        QCoreApplication::processEvents(); // flush the queued indent pass of the load
        bridge->resetStats();

        // Blocks spanned by each change the TextEdit is told about.
        qint64 changedBlocks = 0;
        const QMetaObject::Connection counting = QObject::connect(
            viewDocument, &QTextDocument::contentsChange, viewDocument,
            [&](int position, int removed, int added) {
                const int first = viewDocument->findBlock(position).blockNumber();
                const QTextBlock lastBlock = viewDocument->findBlock(position + std::max(removed, added));
                const int last = lastBlock.isValid() ? lastBlock.blockNumber() : viewDocument->blockCount() - 1;
                changedBlocks += last - first + 1;
            });

        Counters c;
        const qint64 hl0 = bridge->highlightedBlocks();
        const int keys = 20;
        g_glyphNodesCreated = 0;
        for (int i = 0; i < keys; ++i) {
            QTest::keyClick(&view, char('a' + i));
            (void)view.grabWindow(); // forces polish + sync of the TextEdit nodes
            QCoreApplication::processEvents(); // queued indent pass
        }
        c.glyphNodesPerKey = g_glyphNodesCreated / keys;
        c.changedBlocksPerKey = changedBlocks / keys;
        c.indentBlocksPerKey = bridge->indentVisitedBlocks() / keys;
        c.fullLoads = bridge->fullLoadCount();
        c.highlightedBlocks = (bridge->highlightedBlocks() - hl0) / keys;
        c.forwardedUnits = bridge->maxForwardedUnits();

        // Decoration work bounded by the visible lines: one explicit
        // refresh after the typing burst (incident paints are excluded by
        // resetting the counters first), then one caret move + refresh.
        bridge->resetStats();
        QCoreApplication::processEvents();
        (void)decorations->refreshDecorations();
        c.decorationMarkerLines = bridge->decorationMarkerLines();
        c.decorationOccurrenceLines = bridge->decorationOccurrenceLines();
        c.decorationLines = bridge->decorationLinesExamined();
        bridge->resetStats();
        edit->setProperty("cursorPosition", pos + 24);
        QCoreApplication::processEvents();
        bridge->resetStats();
        (void)decorations->refreshDecorations();
        c.caretDecorationLines = bridge->decorationLinesExamined();

        // Completion assistance with the popup closed: five more typed
        // letters at the same spot must examine no candidate rows (there is
        // no language client in this test, so nothing is filtered/shown).
        bridge->resetStats();
        QCoreApplication::processEvents();
        for (int i = 0; i < 5; ++i) {
            QTest::keyClick(&view, char('a' + i));
            (void)view.grabWindow();
            QCoreApplication::processEvents();
        }
        c.assistRowsClosedPopup = bridge->assistRowsExamined();

        // Completion assistance with the '@' catalog popup open at the end
        // of the document: each typed character filters the (document-size
        // independent) local catalog. Rows examined must match across
        // document sizes and stay bounded by the catalog, never the text.
        bridge->resetStats();
        edit->setProperty("cursorPosition", bridge->coreText().size());
        QCoreApplication::processEvents();
        for (const char ch : {'@', 'i', 'n'}) {
            QTest::keyClick(&view, ch);
            (void)view.grabWindow();
            QCoreApplication::processEvents();
        }
        c.assistRowsCatalog = bridge->assistRowsExamined();
        auto* popup = root->property("completionPopup").value<QQuickItem*>();
        c.catalogPopupVisible = popup && popup->property("visible").toBool();
        QTest::keyClick(&view, Qt::Key_Escape);
        QCoreApplication::processEvents();

        // 50-line block indent as one command.
        const QStringList all = bridge->coreText().split(u'\n');
        int end = 0; for (int i = 0; i < 50; ++i) end += all[i].size() + 1;
        QMetaObject::invokeMethod(edit, "select", Q_ARG(int, 0), Q_ARG(int, end - 1));
        (void)view.grabWindow();
        QCoreApplication::processEvents();
        g_glyphNodesCreated = 0;
        changedBlocks = 0;
        const qint64 hl1 = bridge->highlightedBlocks();
        const qint64 indent1 = bridge->indentVisitedBlocks();
        QTest::keyClick(&view, Qt::Key_Tab);
        (void)view.grabWindow();
        QCoreApplication::processEvents();
        c.tabGlyphNodes = g_glyphNodesCreated;
        c.tabHighlightedBlocks = bridge->highlightedBlocks() - hl1;
        c.tabChangedBlocks = changedBlocks;
        c.tabIndentBlocks = bridge->indentVisitedBlocks() - indent1;
        c.resyncs = bridge->resyncCount();
        c.fullLoads += bridge->fullLoadCount();
        QObject::disconnect(counting);
        if (attached) {
            bridge->detachDocument();
        }
        (void)hostDocument;
        return c;
    }

private slots:
    void initTestCase() {
        Playground::UI::installDesignSystem(*qApp);
        QLoggingCategory::setFilterRules(QStringLiteral("qt.quick.text.noderecycling.debug=true"));
        g_previous = qInstallMessageHandler(countNodes);
    }

    void workIsIndependentOfDocumentSize() {
        const Counters small = measure(1000);
        const Counters large = measure(10000);
        for (const auto& [name, c] : {std::pair{"1k ", small}, std::pair{"10k", large}}) {
            qInfo("%s: changed/key=%lld indent/key=%lld hl/key=%lld fwd=%d | tab: changed=%lld indent=%lld hl=%lld"
                  " | deco lines=%lld (marker=%lld occ=%lld) caretDeco=%lld"
                  " | assist closed=%lld catalog=%lld catalogVisible=%d"
                  " | diagnostic glyph nodes/key=%d tab=%d",
                  name, c.changedBlocksPerKey, c.indentBlocksPerKey, c.highlightedBlocks, c.forwardedUnits,
                  c.tabChangedBlocks, c.tabIndentBlocks, c.tabHighlightedBlocks, c.decorationLines,
                  c.decorationMarkerLines, c.decorationOccurrenceLines, c.caretDecorationLines,
                  c.assistRowsClosedPopup, c.assistRowsCatalog, static_cast<int>(c.catalogPopupVisible),
                  c.glyphNodesPerKey, c.tabGlyphNodes);
        }
        // Typing one character touches one line: one changed block, one
        // highlighted block, at most one indent recomputation, one unit.
        QCOMPARE(small.changedBlocksPerKey, 1);
        QVERIFY(small.indentBlocksPerKey <= 1);
        QCOMPARE(small.highlightedBlocks, 1);
        QCOMPARE(small.forwardedUnits, 1);
        QCOMPARE(large.changedBlocksPerKey, small.changedBlocksPerKey);
        QCOMPARE(large.indentBlocksPerKey, small.indentBlocksPerKey);
        QCOMPARE(large.highlightedBlocks, small.highlightedBlocks);
        QCOMPARE(large.forwardedUnits, small.forwardedUnits);
        // Indenting 50 lines is one command bounded by those lines (+1 for
        // the highlighter state carried into the next line).
        QVERIFY(small.tabChangedBlocks > 0);
        QVERIFY(small.tabChangedBlocks <= 2 * 50); // text patch + block formats
        QVERIFY(small.tabIndentBlocks <= 50);
        QVERIFY(small.tabHighlightedBlocks <= 51);
        QCOMPARE(large.tabChangedBlocks, small.tabChangedBlocks);
        QCOMPARE(large.tabIndentBlocks, small.tabIndentBlocks);
        QCOMPARE(large.tabHighlightedBlocks, small.tabHighlightedBlocks);
        // Decorations examine only visible lines for markers and
        // occurrences, per keystroke refresh and per caret move: equal at
        // 1k and 10k lines and bounded by the viewport (a few dozen rows),
        // never by the document size.
        QVERIFY(small.decorationLines > 0);
        QVERIFY(small.decorationLines <= 200);
        QVERIFY(small.decorationOccurrenceLines <= 200);
        QCOMPARE(large.decorationLines, small.decorationLines);
        QCOMPARE(large.decorationMarkerLines, small.decorationMarkerLines);
        QCOMPARE(large.decorationOccurrenceLines, small.decorationOccurrenceLines);
        QVERIFY(small.caretDecorationLines > 0);
        QCOMPARE(large.caretDecorationLines, small.caretDecorationLines);
        // Completion assistance: a closed popup examines no candidate rows,
        // and catalog filtering examines the constant local catalog (three
        // typed characters), equal at 1k and 10k lines and bounded by the
        // catalog size rather than the document.
        QCOMPARE(small.assistRowsClosedPopup, 0);
        QCOMPARE(large.assistRowsClosedPopup, small.assistRowsClosedPopup);
        QVERIFY(small.catalogPopupVisible);
        QVERIFY(large.catalogPopupVisible);
        QVERIFY(small.assistRowsCatalog > 0);
        QVERIFY(small.assistRowsCatalog <= 5000);
        QCOMPARE(large.assistRowsCatalog, small.assistRowsCatalog);
        // No keystroke or command fell back to a resync or a full reload.
        QCOMPARE(small.resyncs + large.resyncs, 0);
        QCOMPARE(small.fullLoads + large.fullLoads, 0);

        // The same bounds hold for a host-owned (attached) document: every
        // counter matches the 10k slot row.
        const Counters attachedLarge = measure(10000, true);
        qInfo("attached 10k: changed/key=%lld indent/key=%lld hl/key=%lld fwd=%d | tab: changed=%lld "
              "indent=%lld hl=%lld | deco lines=%lld (marker=%lld occ=%lld) caretDeco=%lld "
              "| assist closed=%lld catalog=%lld catalogVisible=%d",
              attachedLarge.changedBlocksPerKey, attachedLarge.indentBlocksPerKey,
              attachedLarge.highlightedBlocks, attachedLarge.forwardedUnits,
              attachedLarge.tabChangedBlocks, attachedLarge.tabIndentBlocks,
              attachedLarge.tabHighlightedBlocks, attachedLarge.decorationLines,
              attachedLarge.decorationMarkerLines, attachedLarge.decorationOccurrenceLines,
              attachedLarge.caretDecorationLines, attachedLarge.assistRowsClosedPopup,
              attachedLarge.assistRowsCatalog, static_cast<int>(attachedLarge.catalogPopupVisible));
        QCOMPARE(attachedLarge.changedBlocksPerKey, large.changedBlocksPerKey);
        QCOMPARE(attachedLarge.indentBlocksPerKey, large.indentBlocksPerKey);
        QCOMPARE(attachedLarge.highlightedBlocks, large.highlightedBlocks);
        QCOMPARE(attachedLarge.forwardedUnits, large.forwardedUnits);
        QCOMPARE(attachedLarge.tabChangedBlocks, large.tabChangedBlocks);
        QCOMPARE(attachedLarge.tabIndentBlocks, large.tabIndentBlocks);
        QCOMPARE(attachedLarge.tabHighlightedBlocks, large.tabHighlightedBlocks);
        QCOMPARE(attachedLarge.decorationLines, large.decorationLines);
        QCOMPARE(attachedLarge.decorationMarkerLines, large.decorationMarkerLines);
        QCOMPARE(attachedLarge.decorationOccurrenceLines, large.decorationOccurrenceLines);
        QCOMPARE(attachedLarge.caretDecorationLines, large.caretDecorationLines);
        QCOMPARE(attachedLarge.assistRowsClosedPopup, large.assistRowsClosedPopup);
        QCOMPARE(attachedLarge.assistRowsCatalog, large.assistRowsCatalog);
        QCOMPARE(attachedLarge.resyncs, 0);
        QCOMPARE(attachedLarge.fullLoads, 0);
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    WorkCounterTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "work_counter_tests.moc"
