// Host-owned documents in the bridge (P4c2): attach/detach semantics, slot
// APIs ignored while attached, per-document selection and diagnostics,
// exactly-once coreEdited per change (and never for projection-only work),
// build diagnostics merging and clearing on edit, revealLine, host sync, and
// the language client following attach switches. Runs offscreen; the
// language-client slot needs a real clangd and fails without one, like
// language_presentation_tests.
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"
#include "LanguageClient.h"

#include "builder/contracts/diagnostic.hpp"
#include "builder/engine/document.hpp"
#include "builder/script/build.hpp"

#include <QApplication>
#include <QSignalSpy>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <memory>
#include <utility>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

using builder::engine::Document;

namespace {

builder::engine::LanguageService::Options makeOptions(const QString& scratchDir) {
    builder::engine::LibraryRegistry registry;
    const builder::script::ScriptEnvironment environment =
        builder::script::detectScriptEnvironment(builder::engine::ToolPaths{},
                                                 builder::engine::ToolchainDefaults{}, registry);
    builder::engine::LanguageService::Options options;
    options.environment = environment.build;
    options.scratchDir = scratchDir.toStdString();
    options.documentBuilder = builder::script::analysisDocumentBuilder(environment.capabilities);
    options.completionFilter = builder::script::analysisCompletionFilter();
    return options;
}

builder::contracts::Diagnostic makeDiagnostic(size_t start, size_t end, builder::contracts::Severity severity,
                                              const std::string& message, const std::string& source) {
    builder::contracts::Diagnostic diagnostic;
    diagnostic.range = builder::contracts::ByteRange{start, end};
    diagnostic.severity = severity;
    diagnostic.message = message;
    diagnostic.source = source;
    return diagnostic;
}

struct LocalView {
    // Declaration order destroys the view (and its bridge) before the
    // workspace documents, and the destructor detaches explicitly anyway.
    builder::engine::Workspace workspace;
    std::unique_ptr<QQuickView> view;
    QQuickItem* edit = nullptr;
    QQuickItem* popup = nullptr;
    CodeDocumentBridge* bridge = nullptr;

    ~LocalView() {
        if (bridge) {
            bridge->detachDocument();
        }
    }

    bool load() {
        view = std::make_unique<QQuickView>();
        view->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        view->setResizeMode(QQuickView::SizeRootObjectToView);
        view->loadFromModule(QStringLiteral("Builder.Editor"), QStringLiteral("CodeEditorView"));
        if (view->status() != QQuickView::Ready) {
            return false;
        }
        view->resize(700, 500);
        view->show();
        if (!QTest::qWaitForWindowExposed(view.get())) {
            return false;
        }
        QObject* root = view->rootObject();
        edit = root->property("textEdit").value<QQuickItem*>();
        popup = root->property("completionPopup").value<QQuickItem*>();
        bridge = root->property("bridge").value<CodeDocumentBridge*>();
        if (!edit || !bridge) {
            return false;
        }
        edit->forceActiveFocus();
        return edit->hasActiveFocus();
    }

    Document* makeHostDocument(const QString& text) {
        const builder::engine::DocumentId id = workspace.createDocument(text.toStdString());
        return workspace.findDocument(id);
    }

    QTextDocument* doc() const {
        return edit->property("textDocument").value<QQuickTextDocument*>()->textDocument();
    }
    int cursor() const { return edit->property("cursorPosition").toInt(); }
    void setCursor(int pos) { edit->setProperty("cursorPosition", pos); }
    void key(Qt::Key k, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QTest::keyClick(view.get(), k, modifiers);
    }
    void type(const QString& text) {
        for (QChar ch : text) {
            QTest::keyClick(view.get(), ch.toLatin1());
        }
    }
    bool popupVisible() const { return popup && popup->property("visible").toBool(); }
};

} // namespace

class BridgeAttachedTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { Playground::UI::installDesignSystem(*qApp); }

    void slotApisIgnoredWhileAttached() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        local.bridge->loadText(QStringLiteral("slot\n"));
        QCoreApplication::processEvents();

        Document* host = local.makeHostDocument(QStringLiteral("attached\n"));
        QSignalSpy editedSpy(local.bridge, &CodeDocumentBridge::coreEdited);
        QSignalSpy changedSpy(local.bridge, &CodeDocumentBridge::currentDocumentChanged);
        local.bridge->attachDocument(host);
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->coreText(), QStringLiteral("attached\n"));
        QCOMPARE(changedSpy.size(), 1);

        local.bridge->loadText(QStringLiteral("changed\n"));
        QCOMPARE(local.bridge->addDocument(QStringLiteral("extra\n")), -1);
        local.bridge->switchToDocument(0, 0, 0, 0);
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->coreText(), QStringLiteral("attached\n"));
        QVERIFY(local.bridge->hasAttachedDocument());
        QCOMPARE(editedSpy.size(), 0); // ignored slot work is not an edit

        local.bridge->detachDocument();
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->coreText(), QStringLiteral("slot\n"));
        QCOMPARE(changedSpy.size(), 2);
        QVERIFY(!local.bridge->hasAttachedDocument());

        // Attaching the already-attached document is a no-op.
        local.bridge->attachDocument(host);
        changedSpy.clear();
        local.bridge->attachDocument(host);
        QCOMPARE(changedSpy.size(), 0);
        local.bridge->detachDocument();
        QCOMPARE(changedSpy.size(), 1);
    }

    void coreEditedCounts() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        Document* host = local.makeHostDocument(QStringLiteral("abc\n"));
        local.bridge->attachDocument(host);
        QCoreApplication::processEvents();
        QSignalSpy editedSpy(local.bridge, &CodeDocumentBridge::coreEdited);
        QCOMPARE(editedSpy.size(), 0); // attach is projection-only

        local.setCursor(3);
        local.type(QStringLiteral("d"));
        QCOMPARE(editedSpy.size(), 1);
        local.type(QStringLiteral("e"));
        QCOMPARE(editedSpy.size(), 2);
        QCoreApplication::processEvents(); // queued directive pass: no directive here
        QCOMPARE(editedSpy.size(), 2);

        local.key(Qt::Key_Z, Qt::ControlModifier); // undo (one coalesced step)
        QCOMPARE(editedSpy.size(), 3);
        QCOMPARE(local.bridge->coreText(), QStringLiteral("abc\n"));
        local.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier); // redo
        QCOMPARE(editedSpy.size(), 4);
        QCOMPARE(local.bridge->coreText(), QStringLiteral("abcde\n"));

        QVERIFY(local.bridge->externalEdit(0, 0, QStringLiteral("//x\n")));
        QCOMPARE(editedSpy.size(), 5);

        local.setCursor(3); // Tab command through handleKey
        local.key(Qt::Key_Tab);
        QCOMPARE(editedSpy.size(), 6);

        const int caret = local.bridge->coreText().size() - 1; // before the newline
        local.setCursor(caret);
        const QVariantMap commit =
            local.bridge->commitCompletion(QStringLiteral("Zebra"), QString(), caret, caret, caret);
        QVERIFY(commit.value(QStringLiteral("committed")).toBool());
        QCOMPARE(editedSpy.size(), 7);

        // A directive move after typing is its own change.
        Document* directiveDoc =
            local.makeHostDocument(QStringLiteral("int gain = 5; @interactive\n"));
        local.bridge->attachDocument(directiveDoc);
        QCoreApplication::processEvents();
        editedSpy.clear();
        local.setCursor(local.bridge->coreText().size() - 1);
        local.type(QStringLiteral("x"));
        QCoreApplication::processEvents(); // queued maybeMoveDirective runs
        QCOMPARE(editedSpy.size(), 2); // typing plus the directive move
        QVERIFY(local.bridge->coreText().contains(QStringLiteral("// @interactive")));
        local.bridge->detachDocument();
    }

    void pendingExpansionEmitsCoreEdited() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        Document* host = local.makeHostDocument(QString());
        local.bridge->attachDocument(host);
        QCoreApplication::processEvents();
        QSignalSpy editedSpy(local.bridge, &CodeDocumentBridge::coreEdited);
        local.setCursor(0);

        local.type(QStringLiteral("@inter"));
        QTRY_VERIFY_WITH_TIMEOUT(local.popupVisible(), 5000);
        local.key(Qt::Key_Tab); // common-prefix growth: a bridge change
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("@interactive"), 5000);
        const int afterGrowth = editedSpy.size();
        QVERIFY(afterGrowth > 0);

        local.key(Qt::Key_Tab); // commit: a bridge change, arms the expansion
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(), QStringLiteral("// @interactive"), 5000);
        QCOMPARE(editedSpy.size(), afterGrowth + 1);
        QVERIFY(local.bridge->hasPendingExpansion());

        local.key(Qt::Key_Tab); // pending expansion: a bridge change
        QTRY_COMPARE_WITH_TIMEOUT(local.bridge->coreText(),
                                  QStringLiteral("// @interactive-range()"), 5000);
        QCOMPARE(editedSpy.size(), afterGrowth + 2);
        local.bridge->detachDocument();
    }

    void buildDiagnosticsLifecycle() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        Document* hostA = local.makeHostDocument(QStringLiteral("one\nundefinedProbe;\nthree\n"));
        local.bridge->attachDocument(hostA);
        QCoreApplication::processEvents();

        // One language diagnostic on line 1, one build diagnostic on line 2:
        // both are presented together.
        local.bridge->applyDiagnostics({makeDiagnostic(0, 3, builder::contracts::Severity::Warning,
                                                       "language warning", "clangd")});
        const auto buildDiagnostic = makeDiagnostic(4, 18, builder::contracts::Severity::Error,
                                                    "undefined probe", "compiler");
        local.bridge->applyBuildDiagnostics(*hostA, hostA->revision(), {buildDiagnostic});
        QCOMPARE(local.bridge->diagnosticCount(), 2);
        QCOMPARE(local.bridge->diagnostics().size(), 2);
        QVERIFY(local.bridge->isErrorLine(1));
        QVERIFY(!local.bridge->isErrorLine(0));
        QCOMPARE(local.bridge->diagnosticAt(5).value(QStringLiteral("message")).toString(),
                 QStringLiteral("undefined probe"));
        QCOMPARE(local.bridge->diagnosticAt(1).value(QStringLiteral("source")).toString(),
                 QStringLiteral("clangd"));

        // A stale built revision is ignored.
        local.bridge->applyBuildDiagnostics(
            *hostA, hostA->revision() + 1,
            {makeDiagnostic(0, 3, builder::contracts::Severity::Error, "stale", "compiler")});
        QCOMPARE(local.bridge->diagnosticCount(), 2);
        QCOMPARE(local.bridge->diagnosticAt(1).value(QStringLiteral("source")).toString(),
                 QStringLiteral("clangd"));

        // Diagnostics are remembered per document across attach switches.
        Document* hostB = local.makeHostDocument(QStringLiteral("clean\n"));
        local.bridge->attachDocument(hostB);
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->diagnosticCount(), 0);
        local.bridge->attachDocument(hostA);
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->diagnosticCount(), 2);
        QVERIFY(local.bridge->isErrorLine(1));

        // A text change of that document clears its build diagnostics only.
        local.setCursor(4);
        local.type(QStringLiteral("x"));
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->diagnosticCount(), 1);
        QVERIFY(!local.bridge->isErrorLine(1));
        QVERIFY(local.bridge->diagnosticAt(5).isEmpty());

        // Explicit clearing works too, at the document's fresh revision.
        local.bridge->applyBuildDiagnostics(*hostA, hostA->revision(), {buildDiagnostic});
        QCOMPARE(local.bridge->diagnosticCount(), 2);
        local.bridge->clearBuildDiagnostics(hostA->id());
        QCOMPARE(local.bridge->diagnosticCount(), 1);

        // Forgetting a removed document drops its remembered presentation.
        local.bridge->forgetDocument(hostB->id());
        local.bridge->attachDocument(hostB);
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->diagnosticCount(), 0);
        local.bridge->detachDocument();
    }

    void selectionRestoredOnAttach() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        Document* hostA = local.makeHostDocument(QStringLiteral("aaaa\n"));
        Document* hostB = local.makeHostDocument(QStringLiteral("bb\n"));
        local.bridge->attachDocument(hostA);
        QCoreApplication::processEvents();
        local.setCursor(2);
        local.bridge->attachDocument(hostB);
        QTRY_COMPARE(local.cursor(), 0);
        local.setCursor(1);
        local.bridge->attachDocument(hostA);
        QTRY_COMPARE(local.cursor(), 2);
        local.bridge->attachDocument(hostB);
        QTRY_COMPARE(local.cursor(), 1);
        local.bridge->detachDocument();
    }

    void revealLineClamps() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        Document* host = local.makeHostDocument(QStringLiteral("l0\nl1\nl2\n"));
        local.bridge->attachDocument(host);
        QCoreApplication::processEvents();
        local.bridge->revealLine(1);
        QTRY_COMPARE(local.cursor(), 3);
        local.bridge->revealLine(2);
        QTRY_COMPARE(local.cursor(), 6);
        local.bridge->revealLine(99); // clamped to the trailing empty line
        QTRY_COMPARE(local.cursor(), 9);
        local.bridge->revealLine(-2);
        QTRY_COMPARE(local.cursor(), 0);
        local.bridge->detachDocument();
    }

    void syncReprojectsHostEditOnlyOnRevisionChange() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        Document* host = local.makeHostDocument(QStringLiteral("before\n"));
        local.bridge->attachDocument(host);
        QCoreApplication::processEvents();
        QSignalSpy editedSpy(local.bridge, &CodeDocumentBridge::coreEdited);
        const int loads = local.bridge->fullLoadCount();

        local.bridge->syncAttachedDocument(); // revision current: no work
        QCOMPARE(local.bridge->fullLoadCount(), loads);

        builder::engine::Edit edit;
        edit.expected = host->version();
        edit.range = builder::contracts::ByteRange{0, 6};
        edit.replacementUtf8 = "after!";
        QVERIFY(host->edit(edit).isOk());
        local.bridge->syncAttachedDocument();
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->fullLoadCount(), loads + 1); // one full load
        QCOMPARE(local.bridge->coreText(), QStringLiteral("after!\n"));
        QVERIFY(local.bridge->viewMatchesCore());
        QCOMPARE(editedSpy.size(), 0); // host edits are not bridge edits

        local.bridge->syncAttachedDocument();
        QCOMPARE(local.bridge->fullLoadCount(), loads + 1);
        local.bridge->detachDocument();
    }

    void languageClientFollowsAttach() {
        LocalView local;
        QVERIFY2(local.load(), "Builder.Editor view failed to load");
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        auto* client =
            new LanguageClient(local.bridge, makeOptions(scratch.path()), this);
        local.bridge->setLanguageClient(client);
        client->start();

        Document* hostA = local.makeHostDocument(QStringLiteral("undefinedProbeA;\n"));
        local.bridge->attachDocument(hostA);
        QTRY_COMPARE_WITH_TIMEOUT(client->stateName(), QStringLiteral("Ready"), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(local.bridge->diagnosticCount() > 0, 20000);

        // Switching by attach invalidates the old document's sync: the new
        // document starts clean and its own edits are analyzed.
        Document* hostB = local.makeHostDocument(QStringLiteral("int b;\n"));
        local.bridge->attachDocument(hostB);
        QCoreApplication::processEvents();
        QCOMPARE(local.bridge->diagnosticCount(), 0);
        local.setCursor(local.bridge->coreText().size() - 1);
        local.type(QStringLiteral("undefinedProbeB;"));
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(local.bridge->diagnosticCount() > 0, 20000);

        local.bridge->setLanguageClient(nullptr);
        delete client;
        local.bridge->detachDocument();
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    BridgeAttachedTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "bridge_attached_tests.moc"
