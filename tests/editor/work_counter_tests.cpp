// Deterministic editor work counters (#1053 §7): per keystroke and per command
// the work must be bounded by the touched lines and independent of document
// size. No wall-clock or memory thresholds.
//
// Glyph-node rebuilds are counted through Qt's qt.quick.text.noderecycling
// debug category; Qt offers no public hook for this count.
#include "doc_gen.hpp"
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"

#include <QApplication>
#include <QLoggingCategory>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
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
    int glyphNodesPerKey = 0;
    qint64 highlightedBlocks = 0;
    int forwardedUnits = 0;
    int resyncs = 0;
    int tabGlyphNodes = 0;
    qint64 tabHighlightedBlocks = 0;
};
} // namespace

class WorkCounterTests : public QObject {
    Q_OBJECT

    Counters measure(int lines) {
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
        edit->forceActiveFocus();
        bridge->loadText(generateDocument(lines));
        // Mid-document long line; same relative content for every size.
        const QString text = bridge->coreText();
        int pos = 0;
        const int target = lines / 2 - (lines / 2) % 8 + 4;
        for (int i = 0, line = 0; i < text.size() && line < target; ++i) if (text[i] == u'\n') { ++line; pos = i + 1; }
        edit->setProperty("cursorPosition", pos + 20);
        (void)view.grabWindow();
        bridge->resetStats();

        Counters c;
        const qint64 hl0 = bridge->highlightedBlocks();
        const int keys = 20;
        g_glyphNodesCreated = 0;
        for (int i = 0; i < keys; ++i) {
            QTest::keyClick(&view, char('a' + i));
            (void)view.grabWindow(); // forces polish + sync of the TextEdit nodes
        }
        c.glyphNodesPerKey = g_glyphNodesCreated / keys;
        c.highlightedBlocks = (bridge->highlightedBlocks() - hl0) / keys;
        c.forwardedUnits = bridge->maxForwardedUnits();
        c.resyncs = bridge->resyncCount();

        // 50-line block indent as one command.
        const QStringList all = bridge->coreText().split(u'\n');
        int end = 0; for (int i = 0; i < 50; ++i) end += all[i].size() + 1;
        QMetaObject::invokeMethod(edit, "select", Q_ARG(int, 0), Q_ARG(int, end - 1));
        (void)view.grabWindow();
        g_glyphNodesCreated = 0;
        const qint64 hl1 = bridge->highlightedBlocks();
        QTest::keyClick(&view, Qt::Key_Tab);
        (void)view.grabWindow();
        c.tabGlyphNodes = g_glyphNodesCreated;
        c.tabHighlightedBlocks = bridge->highlightedBlocks() - hl1;
        c.resyncs += bridge->resyncCount();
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
        qInfo("1k : nodes/key=%d hl/key=%lld fwd=%d tabNodes=%d tabHl=%lld",
              small.glyphNodesPerKey, small.highlightedBlocks, small.forwardedUnits, small.tabGlyphNodes, small.tabHighlightedBlocks);
        qInfo("10k: nodes/key=%d hl/key=%lld fwd=%d tabNodes=%d tabHl=%lld",
              large.glyphNodesPerKey, large.highlightedBlocks, large.forwardedUnits, large.tabGlyphNodes, large.tabHighlightedBlocks);
        QVERIFY(small.glyphNodesPerKey > 0); // probe is live
        QCOMPARE(large.glyphNodesPerKey, small.glyphNodesPerKey);
        QCOMPARE(large.highlightedBlocks, small.highlightedBlocks);
        QCOMPARE(small.highlightedBlocks, 1);
        QCOMPARE(small.forwardedUnits, 1);
        QCOMPARE(large.forwardedUnits, 1);
        QCOMPARE(large.tabGlyphNodes, small.tabGlyphNodes);
        QVERIFY(small.tabHighlightedBlocks <= 51); // touched lines (+1 state carry)
        QCOMPARE(large.tabHighlightedBlocks, small.tabHighlightedBlocks);
        QCOMPARE(small.resyncs + large.resyncs, 0);
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    WorkCounterTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "work_counter_tests.moc"
