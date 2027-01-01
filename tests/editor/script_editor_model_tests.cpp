// ScriptEditorModel (P4c2): the workspace, bridge attachment, file
// persistence, build flow, console and parameters presented to QML. Runs
// offscreen; build-dependent slots skip when no compiler toolchain is
// detected (the script_tests pattern).
#include "BuildClient.h"
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"
#include "ScriptEditorModel.h"

#include "builder/engine/toolchain.hpp"
#include "builder/script/build.hpp"
#include "builder/script/language.hpp"
#include "builder/script/workspace.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTemporaryDir>
#include <QTextDocument>

#include <stdexcept>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <memory>
#include <optional>
#include <utility>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {

std::optional<builder::script::ScriptEnvironment> detectEnvironment() {
    builder::engine::LibraryRegistry registry;
    builder::script::ScriptEnvironment environment = builder::script::detectScriptEnvironment(
        builder::engine::ToolPaths{}, builder::engine::ToolchainDefaults{}, registry);
    if (!environment.build.validationError().empty()) {
        return std::nullopt;
    }
    return environment;
}

struct BuildWatcher {
    bool done = false;
    builder::contracts::BuildResult result;

    void watch(ScriptEditorModel* model) {
        QObject::connect(model, &ScriptEditorModel::buildFinished, model,
                         [this](const builder::contracts::BuildResult& buildResult) {
                             result = buildResult;
                             done = true;
                         });
    }

    bool wait(int timeoutMs = 120000) {
        QElapsedTimer timer;
        timer.start();
        while (!done && timer.elapsed() < timeoutMs) {
            QCoreApplication::processEvents();
            QTest::qWait(20);
        }
        return done;
    }
};

struct ModelView {
    // Declaration order destroys the model before the view (and its bridge).
    std::unique_ptr<QQuickView> view;
    QQuickItem* edit = nullptr;
    CodeDocumentBridge* bridge = nullptr;
    std::unique_ptr<ScriptEditorModel> model;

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
        bridge = root->property("bridge").value<CodeDocumentBridge*>();
        if (!edit || !bridge) {
            return false;
        }
        model = std::make_unique<ScriptEditorModel>();
        model->setBridge(bridge);
        edit->forceActiveFocus();
        return edit->hasActiveFocus();
    }

    QString viewText() const {
        return edit->property("textDocument").value<QQuickTextDocument*>()->textDocument()->toPlainText();
    }
    int cursor() const { return edit->property("cursorPosition").toInt(); }
    void setCursor(int pos) { edit->setProperty("cursorPosition", pos); }
    void type(const QString& text) {
        for (QChar ch : text) {
            QTest::keyClick(view.get(), ch.toLatin1());
        }
    }
    builder::script::DocumentState currentState() {
        return model->workspace().describe(model->workspace().currentId()).value();
    }
    QString currentText() {
        return QString::fromUtf8(model->workspace().document(model->workspace().currentId())->textView());
    }
};

QVariantMap documentAt(ScriptEditorModel* model, int index) {
    return model->documents().at(index).toMap();
}

} // namespace

class ScriptEditorModelTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { Playground::UI::installDesignSystem(*qApp); }

    void initialDocument() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QCOMPARE(v.model->documents().size(), 1);
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("title")).toString(),
                 QStringLiteral("Untitled"));
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("filePath")).toString(), QString());
        QVERIFY(!documentAt(v.model.get(), 0).value(QStringLiteral("modified")).toBool());
        QCOMPARE(v.model->currentIndex(), 0);
        QVERIFY(!v.model->canRemove());
        const QString expected =
            QString::fromUtf8(builder::script::document::defaultTemplate());
        QCOMPARE(v.bridge->coreText(), expected);
        QCOMPARE(v.viewText(), expected);
        QVERIFY(v.bridge->viewMatchesCore());
        QCOMPARE(v.model->saveStatus(), QString());
    }

    void newSelectRemoveFinalRefused() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.model->newScript();
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 2);
        QCOMPARE(v.model->currentIndex(), 1);
        QCOMPARE(documentAt(v.model.get(), 1).value(QStringLiteral("title")).toString(),
                 QStringLiteral("Untitled 2"));
        QVERIFY(v.bridge->coreText().startsWith(QStringLiteral("// Script\n")));
        QVERIFY(v.model->canRemove());

        v.model->select(0);
        QCoreApplication::processEvents();
        QCOMPARE(v.model->currentIndex(), 0);
        QVERIFY(v.bridge->coreText().startsWith(QStringLiteral("// Script Template\n")));

        v.model->removeCurrent();
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 1);
        QCOMPARE(v.model->currentIndex(), 0);
        // Titles follow the index: the survivor is now the first untitled.
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("title")).toString(),
                 QStringLiteral("Untitled"));
        QVERIFY(!v.model->canRemove());
        const QString survivorId = documentAt(v.model.get(), 0).value(QStringLiteral("id")).toString();
        v.model->removeCurrent(); // refused: the final document stays
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 1);
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("id")).toString(), survivorId);
    }

    void hostCrlfTextPreservesVisibleEditPositions_data() {
        QTest::addColumn<bool>("replace");
        QTest::addColumn<QString>("separator");
        QTest::addColumn<QString>("visibleSeparator");
        for (bool replace : {false, true}) {
            const QByteArray prefix = replace ? "replace-" : "create-";
            QTest::newRow(prefix + "crlf") << replace << QStringLiteral("\r\n") << QStringLiteral("\n");
            QTest::newRow(prefix + "cr") << replace << QStringLiteral("\r") << QStringLiteral("\n");
            QTest::newRow(prefix + "double-crlf") << replace << QStringLiteral("\r\r\n") << QStringLiteral("\n\n");
        }
    }
    void hostCrlfTextPreservesVisibleEditPositions() {
        QFETCH(bool, replace);
        QFETCH(QString, separator);
        QFETCH(QString, visibleSeparator);
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        const QString mixed = (QStringLiteral("// heading") + separator).repeated(10)
            + QStringLiteral("// mixed\nfor (;;) {x}\r\n");
        const QString lf = (QStringLiteral("// heading") + visibleSeparator).repeated(10)
            + QStringLiteral("// mixed\nfor (;;) {x}\n");
        // Observe Qt's own projection of the provided text independently of
        // the workspace's normalization.
        QTextDocument projected;
        projected.setPlainText(mixed);
        QCOMPARE(projected.toPlainText(), lf);
        auto& ws = v.model->workspace();
        if (replace) {
            const auto current = v.currentState();
            QVERIFY(ws.replaceText(current.id, mixed.toStdString(), current.revision).isOk());
        } else {
            ws.create(mixed.toStdString());
        }
        QCoreApplication::processEvents();
        QCOMPARE(v.viewText(), lf);
        const auto caret = int(lf.indexOf(QLatin1Char('{')) + 1);
        v.setCursor(caret);
        QTest::keyClick(v.view.get(), Qt::Key_Return);
        const QString entered = lf.left(caret) + QStringLiteral("\n") + lf.mid(caret);
        QCOMPARE(v.currentText(), entered);
        QCOMPARE(v.viewText(), entered);
        QCOMPARE(v.cursor(), caret + 1);
        QTest::keyClick(v.view.get(), Qt::Key_Tab);
        const QString indented = entered.left(caret + 1) + QStringLiteral("    ") + entered.mid(caret + 1);
        QCOMPARE(v.currentText(), indented);
        QCOMPARE(v.viewText(), indented);
        QVERIFY(v.bridge->undo());
        QCOMPARE(v.currentText(), entered);
        QVERIFY(v.bridge->undo());
        QCOMPARE(v.currentText(), lf);
        QVERIFY(v.bridge->viewMatchesCore());
    }

    void typingReachesWorkspace() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        const auto before = v.currentState();
        v.setCursor(0);
        v.type(QStringLiteral("x"));
        QCoreApplication::processEvents();
        const auto after = v.currentState();
        QVERIFY(after.modified);
        QVERIFY(after.dirtySinceBuild);
        QVERIFY(after.revision > before.revision);
        QVERIFY(v.currentText().startsWith(QLatin1Char('x')));
        QVERIFY(v.bridge->viewMatchesCore());
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("modified")).toBool(), true);
    }

    void documentsChangedOnlyWhenTheListChanges() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QSignalSpy spy(v.model.get(), &ScriptEditorModel::documentsChanged);
        v.setCursor(0);
        v.type(QStringLiteral("x")); // becomes modified: the list changes
        QCoreApplication::processEvents();
        QCOMPARE(spy.count(), 1);
        v.type(QStringLiteral("yz")); // still modified: no list change
        QCoreApplication::processEvents();
        QCOMPARE(spy.count(), 1);
        v.model->newScript();
        QCOMPARE(spy.count(), 2);
    }

    void undoThroughBridgeReachesWorkspace() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.setCursor(0);
        v.type(QStringLiteral("y"));
        QCoreApplication::processEvents();
        QVERIFY(v.currentState().modified);
        const std::uint64_t typedRevision = v.currentState().revision;
        QVERIFY(v.bridge->undo());
        QCoreApplication::processEvents();
        QVERIFY(!v.currentState().modified);
        QVERIFY(v.currentState().revision > typedRevision);
        const QString expected =
            QString::fromUtf8(builder::script::document::defaultTemplate());
        QCOMPARE(v.currentText(), expected);
        QVERIFY(v.bridge->viewMatchesCore());
    }

    void switchingRestoresSelection() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.setCursor(5);
        v.model->newScript();
        QCoreApplication::processEvents();
        QCOMPARE(v.model->currentIndex(), 1);
        v.setCursor(3);
        v.model->select(0);
        QTRY_COMPARE(v.cursor(), 5);
        v.model->select(1);
        QTRY_COMPARE(v.cursor(), 3);
        v.model->select(99); // out of range: no-op
        QCOMPARE(v.model->currentIndex(), 1);
    }

    void hostReplaceTextReprojects() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        const std::string id = v.model->workspace().currentId();
        const auto replaced = v.model->workspace().replaceText(id, "host replaced\nline2\n");
        QVERIFY(replaced.isOk());
        QCoreApplication::processEvents();
        QCOMPARE(v.bridge->coreText(), QStringLiteral("host replaced\nline2\n"));
        QCOMPARE(v.viewText(), QStringLiteral("host replaced\nline2\n"));
        QVERIFY(v.bridge->viewMatchesCore());
    }

    void removalAttachesNeighborFirst() {
        // The bridge must present the neighbor before the workspace destroys
        // the removed document. With the wrong order the bridge reads a
        // destroyed document (a hard failure under AddressSanitizer).
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        auto& workspace = v.model->workspace();
        const std::string first = workspace.currentId();
        QVERIFY(workspace.replaceText(first, "zero\n").isOk());
        v.model->newScript();
        QCoreApplication::processEvents();
        QVERIFY(workspace.replaceText(workspace.currentId(), "one\n").isOk());
        v.model->newScript();
        QCoreApplication::processEvents();
        QVERIFY(workspace.replaceText(workspace.currentId(), "two\n").isOk());
        v.model->select(1);
        QCoreApplication::processEvents();
        QCOMPARE(v.bridge->coreText(), QStringLiteral("one\n"));

        v.model->removeCurrent();
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 2);
        QCOMPARE(v.model->currentIndex(), 1);
        QCOMPARE(v.bridge->coreText(), QStringLiteral("two\n"));
        QVERIFY(v.bridge->viewMatchesCore());

        // The presented (neighbor) document stays fully editable.
        v.setCursor(3);
        v.type(QStringLiteral("z"));
        QCoreApplication::processEvents();
        QCOMPARE(v.currentText(), QStringLiteral("twoz\n"));
        QVERIFY(v.bridge->viewMatchesCore());
    }

    void hostRemovesPresentedDocument() {
        // An API or agent removes documents through workspace(), not through
        // removeCurrent, also the one on the screen (see above for the order).
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        auto& workspace = v.model->workspace();
        QVERIFY(workspace.replaceText(workspace.currentId(), "zero\n").isOk());
        const std::string first = workspace.currentId();
        v.model->newScript();
        QVERIFY(workspace.replaceText(workspace.currentId(), "one\n").isOk());
        v.model->newScript();
        QVERIFY(workspace.replaceText(workspace.currentId(), "two\n").isOk());
        QCoreApplication::processEvents();
        v.setCursor(2);

        QVERIFY(workspace.remove(workspace.currentId()).isOk());
        QCoreApplication::processEvents();
        QCOMPARE(v.bridge->coreText(), QStringLiteral("one\n"));
        QVERIFY(v.bridge->viewMatchesCore());

        QVERIFY(workspace.remove(first).isOk());
        QCoreApplication::processEvents();
        QCOMPARE(v.model->documents().size(), 1);
        v.setCursor(3);
        v.type(QStringLiteral("z"));
        QCoreApplication::processEvents();
        QCOMPARE(v.currentText(), QStringLiteral("onez\n"));
        QVERIFY(v.bridge->viewMatchesCore());
    }

    void saveStatusLifecycle() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("status.pgscript"));
        QCOMPARE(v.model->saveStatus(), QString());
        v.setCursor(0);
        v.type(QStringLiteral("x"));
        QCoreApplication::processEvents();
        QCOMPARE(v.model->saveStatus(), QStringLiteral("Modified"));
        const QVariantMap saved = v.model->saveCurrent(path);
        QVERIFY(saved.value(QStringLiteral("ok")).toBool());
        QCOMPARE(v.model->saveStatus(), QStringLiteral("Saved"));
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("filePath")).toString(), path);
        QCOMPARE(documentAt(v.model.get(), 0).value(QStringLiteral("title")).toString(),
                 QStringLiteral("status"));
        v.type(QStringLiteral("y"));
        QCoreApplication::processEvents();
        QCOMPARE(v.model->saveStatus(), QStringLiteral("Modified"));
    }

    void openAndSaveTempFiles() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("opened.pgscript"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
            QVERIFY(file.write("opened text\n") > 0);
        }
        const QVariantMap opened = v.model->openFile(path);
        QVERIFY(opened.value(QStringLiteral("ok")).toBool());
        QCOMPARE(v.model->documents().size(), 2);
        QCOMPARE(v.model->currentIndex(), 1);
        QCOMPARE(documentAt(v.model.get(), 1).value(QStringLiteral("title")).toString(),
                 QStringLiteral("opened"));
        QCOMPARE(v.bridge->coreText(), QStringLiteral("opened text\n"));

        const QVariantMap missing = v.model->openFile(dir.filePath(QStringLiteral("missing.pgscript")));
        QVERIFY(!missing.value(QStringLiteral("ok")).toBool());
        QVERIFY(!missing.value(QStringLiteral("message")).toString().isEmpty());
        QCOMPARE(v.model->documents().size(), 2);

        QVERIFY(v.model->workspace().replaceText(v.model->workspace().currentId(), "changed\n").isOk());
        QCoreApplication::processEvents();
        QVERIFY(v.model->saveCurrent().value(QStringLiteral("ok")).toBool());
        QFile saved(path);
        QVERIFY(saved.open(QIODevice::ReadOnly | QIODevice::Text));
        QCOMPARE(QString::fromUtf8(saved.readAll()), QStringLiteral("changed\n"));
        saved.close();

        const QString plain = dir.filePath(QStringLiteral("plain"));
        QVERIFY(v.model->saveCurrent(plain).value(QStringLiteral("ok")).toBool());
        QVERIFY(QFile::exists(plain + QStringLiteral(".pgscript")));
        QCOMPARE(documentAt(v.model.get(), 1).value(QStringLiteral("title")).toString(),
                 QStringLiteral("plain"));
    }

    void reopeningSelectsExistingScript() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("script.pgscript"));
        const QString other = dir.filePath(QStringLiteral("other.pgscript"));
        for (const QString& name : {path, other}) {
            QFile file(name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("original\n"), qint64(9));
        }
        const auto open = [&](const QString& file) {
            return v.model->openFile(file).value(QStringLiteral("ok")).toBool();
        };
        QVERIFY(open(path));
        const auto savedId = v.model->workspace().currentId();
        QVERIFY(v.model->workspace().replaceText(savedId, "newest\n").isOk());
        QVERIFY(open(other));
        QVERIFY(v.model->workspace().currentId() != savedId);

        // Opening the same file again switches to its live buffer, without
        // replacing its unsaved edits from disk or creating a stale second copy.
        QVERIFY(open(path));
        QCOMPARE(v.model->documents().size(), 3); // untitled plus two different files
        QVERIFY(v.model->workspace().currentId() == savedId);
        QCOMPARE(v.bridge->coreText(), QStringLiteral("newest\n"));
        QCOMPARE(v.model->saveStatus(), QStringLiteral("Modified"));
        QVERIFY(v.model->saveCurrent().value(QStringLiteral("ok")).toBool());

        // A normal alternate spelling of the same path is also one buffer.
        QVERIFY(open(dir.filePath(QStringLiteral("./script.pgscript"))));
        QCOMPARE(v.model->documents().size(), 3);
        QVERIFY(v.model->workspace().currentId() == savedId);
        QCOMPARE(v.model->saveStatus(), QStringLiteral("Saved"));
        QFile verified(path);
        QVERIFY(verified.open(QIODevice::ReadOnly));
        QCOMPARE(verified.readAll(), QByteArray("newest\n"));
    }

    void saveAsCannotDuplicateOpenScript_data() {
        QTest::addColumn<bool>("removeFile");
        QTest::newRow("existing-file") << false;
        QTest::newRow("removed-file") << true;
    }

    void saveAsCannotDuplicateOpenScript() {
        QFETCH(bool, removeFile);
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("existing.pgscript"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("original\n"), qint64(9));
        }
        QVERIFY(v.model->openFile(path).value(QStringLiteral("ok")).toBool());
        const auto existing = v.model->workspace().currentId();
        QVERIFY(v.model->workspace().replaceText(existing, "unsaved existing\n").isOk());
        v.model->select(0); // Still-untitled document.
        const auto untitled = v.model->workspace().currentId();
        QVERIFY(v.model->workspace().replaceText(untitled, "new document\n").isOk());
        if (removeFile) {
            QVERIFY(QFile::remove(path));
            QVERIFY(!QFile::exists(path));
        }
        const auto rejected = v.model->saveCurrent(dir.filePath(QStringLiteral("./existing")));
        QVERIFY(!rejected.value(QStringLiteral("ok")).toBool());
        QVERIFY(!rejected.value(QStringLiteral("message")).toString().isEmpty());
        QCOMPARE(v.model->documents().size(), 2);
        QVERIFY(v.model->workspace().currentId() == untitled);
        QCOMPARE(v.model->saveStatus(), QStringLiteral("Modified"));
        QVERIFY(v.model->workspace().describe(untitled).value().filePath.empty());
        QCOMPARE(v.bridge->coreText(), QStringLiteral("new document\n"));
        QCOMPARE(QString::fromUtf8(v.model->workspace().describe(existing).value().filePath), path);
        QFile unchanged(path);
        if (removeFile) {
            QVERIFY(!QFile::exists(path));
            // A different missing filename is still a valid Save As target.
            const QString unused = dir.filePath(QStringLiteral("unused.pgscript"));
            QVERIFY(v.model->saveCurrent(unused).value(QStringLiteral("ok")).toBool());
            QVERIFY(QFile::exists(unused));
            QVERIFY(!QFile::exists(path));
            v.model->select(1);
        } else {
            QVERIFY(unchanged.open(QIODevice::ReadOnly));
            QCOMPARE(unchanged.readAll(), QByteArray("original\n"));
            unchanged.close();
            QVERIFY(v.model->openFile(path).value(QStringLiteral("ok")).toBool());
        }
        QVERIFY(v.model->workspace().currentId() == existing);
        QCOMPARE(v.bridge->coreText(), QStringLiteral("unsaved existing\n"));
        QVERIFY(v.model->saveCurrent().value(QStringLiteral("ok")).toBool());
        QVERIFY(unchanged.open(QIODevice::ReadOnly));
        QCOMPARE(unchanged.readAll(), QByteArray("unsaved existing\n"));
        unchanged.close();
        QVERIFY(v.model->openFile(path).value(QStringLiteral("ok")).toBool());
        QVERIFY(v.model->workspace().currentId() == existing);
        QCOMPARE(v.model->documents().size(), 2);
    }

    void saveAsRequestedForUntitled() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QSignalSpy spy(v.model.get(), &ScriptEditorModel::saveAsRequested);
        const QVariantMap result = v.model->saveCurrent();
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QCOMPARE(result.value(QStringLiteral("message")).toString(), QString());
        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("Untitled.pgscript"));
    }

    void consoleBound() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((dir.path() + QStringLiteral("/scratch")).toStdString());
        QString source;
        for (int i = 0; i < ScriptEditorModel::kConsoleLimit + 50; ++i) {
            source += QStringLiteral("#warning \"flood\"\n");
        }
        source += QStringLiteral("int value = 1;\n(void)value;\n");
        QVERIFY(v.model->workspace()
                    .replaceText(v.model->workspace().currentId(), source.toStdString())
                    .isOk());
        QCoreApplication::processEvents();
        QVERIFY(v.model->canBuild());
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        QSignalSpy inserted(v.model->console(), &QAbstractItemModel::rowsInserted);
        QSignalSpy reset(v.model->console(), &QAbstractItemModel::modelReset);
        v.model->build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        // "Building ..." and then the whole result as one insertion; trimming
        // removes rows instead of resetting the model.
        QCOMPARE(inserted.count(), 2);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(v.model->console()->count(), ScriptEditorModel::kConsoleLimit);
        const QVariantList lines = v.model->consoleLines();
        QCOMPARE(lines.size(), ScriptEditorModel::kConsoleLimit);
        QVERIFY(!lines.first().toMap().value(QStringLiteral("text")).toString().startsWith(
            QStringLiteral("Building")));
        QCOMPARE(lines.last().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Compilation finished."));
        QCOMPARE(lines.last().toMap().value(QStringLiteral("style")).toString(),
                 QStringLiteral("success"));
    }

    void revealConsoleLine() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((dir.path() + QStringLiteral("/scratch")).toStdString());
        const std::string source = "// first\nundefinedProbe;\n// third\n";
        QVERIFY(v.model->workspace().replaceText(v.model->workspace().currentId(), source).isOk());
        QCoreApplication::processEvents();
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Failed);

        const QVariantList lines = v.model->consoleLines();
        int found = -1;
        for (int i = 0; i < lines.size(); ++i) {
            const QVariantMap line = lines.at(i).toMap();
            if (line.value(QStringLiteral("line")).toInt() == 2
                && line.value(QStringLiteral("style")).toString() == QStringLiteral("error")) {
                found = i;
                break;
            }
        }
        QVERIFY2(found >= 0, "no console line references script line 2");
        QVERIFY(!v.model->revealConsoleLine(0)); // "Building ..." references no line
        QVERIFY(!v.model->revealConsoleLine(99999));
        QVERIFY(v.model->revealConsoleLine(found));
        QCoreApplication::processEvents();
        QCOMPARE(v.cursor(), 9); // start of script line 2 ("// first\n" is 9 units)
    }

    void hostSetParametersPresentsWithoutRequests() {
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QSignalSpy changed(v.model.get(), &ScriptEditorModel::parametersChanged);
        QSignalSpy requested(v.model.get(), &ScriptEditorModel::parameterValueRequested);
        builder::script::Parameter gain;
        gain.varName = "gain";
        gain.displayName = "Gain";
        gain.minValue = 0.0;
        gain.maxValue = 10.0;
        gain.defaultValue = 5.0;
        builder::script::Parameter flag;
        flag.varName = "flag";
        flag.displayName = "Flag";
        flag.isBool = true;
        flag.defaultValue = 1.0;

        // Defaults when no values are given.
        v.model->setParameters({gain, flag});
        QCOMPARE(changed.count(), 1);
        QCOMPARE(v.model->parameters().size(), 2);
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("value")).toDouble(), 5.0);
        QCOMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 1.0);
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("gain"));

        // Host values, clamped like setParameterValue; bools snap to 0/1.
        v.model->setParameters({gain, flag}, {42.0, 0.2});
        QCOMPARE(changed.count(), 2);
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("value")).toDouble(), 10.0);
        QCOMPARE(v.model->parameters().at(1).toMap().value(QStringLiteral("value")).toDouble(), 0.0);

        // A value list of the wrong length falls back to the defaults.
        v.model->setParameters({gain, flag}, {3.0});
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("value")).toDouble(), 5.0);

        // Host presentation never asks the host to apply a value.
        QCOMPARE(requested.count(), 0);
        // A user edit still does.
        v.model->setParameterValue(0, 7.0);
        QCOMPARE(requested.count(), 1);

        // A reversed host range is ordered, so a later user edit clamps
        // over a valid range instead of passing std::clamp a reversed one.
        builder::script::Parameter reversed = gain;
        reversed.minValue = 10.0;
        reversed.maxValue = 0.0;
        v.model->setParameters({reversed}, {42.0});
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("minimum")).toDouble(), 0.0);
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("maximum")).toDouble(), 10.0);
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("value")).toDouble(), 10.0);
        v.model->setParameterValue(0, -3.0);
        QCOMPARE(v.model->parameters().at(0).toMap().value(QStringLiteral("value")).toDouble(), 0.0);

        v.model->setParameters({});
        QVERIFY(v.model->parameters().isEmpty());
    }

    void buildAdmissionRefusesBeforeAnySideEffect() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString scratch = dir.path() + QStringLiteral("/scratch");
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot(scratch.toStdString());
        QVERIFY(v.model->workspace()
                    .replaceText(v.model->workspace().currentId(),
                                 "int value = 1;\n(void)value;\n")
                    .isOk());
        QCoreApplication::processEvents();
        QVERIFY(v.model->canBuild());

        int consulted = 0;
        std::string refusal = "Retention limit is full.";
        v.model->setBuildAdmission([&] {
            ++consulted;
            return refusal;
        });
        QSignalSpy finished(v.model.get(), &ScriptEditorModel::buildFinished);
        v.model->build();
        // Refused before any side effect: no BuildClient start, no scratch
        // directory, no build id consumed; the refusal is an error line.
        QCOMPARE(consulted, 1);
        QVERIFY(!v.model->building());
        QVERIFY(!v.model->buildClient().building());
        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 0);
        QVERIFY(!QDir(scratch).exists() || QDir(scratch).isEmpty());
        const QVariantList lines = v.model->consoleLines();
        QVERIFY(!lines.isEmpty());
        QCOMPARE(lines.last().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Retention limit is full."));
        QCOMPARE(lines.last().toMap().value(QStringLiteral("style")).toString(), QStringLiteral("error"));

        // Admitted: the build runs and takes the first build id.
        refusal.clear();
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QCOMPARE(consulted, 2);
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QCOMPARE(watcher.result.id.value, std::uint64_t{1});
        QVERIFY(QDir(scratch + QStringLiteral("/1")).exists());
    }

    void buildAdmissionIgnoresNestedBuildAndReadsDocumentAfter() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((dir.path() + QStringLiteral("/scratch")).toStdString());
        auto& workspace = v.model->workspace();
        const std::string first = workspace.currentId();
        QVERIFY(workspace.replaceText(first, "int value = 1;\n").isOk());
        QCoreApplication::processEvents();
        QVERIFY(v.model->canBuild());

        // The callback requests a nested build and switches to a new
        // document, as a host prompting under a modal loop might.
        int consulted = 0;
        v.model->setBuildAdmission([&] {
            ++consulted;
            v.model->build();
            v.model->newScript();
            return std::string();
        });
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QCOMPARE(consulted, 1);
        const std::string selected = workspace.currentId();
        QVERIFY(selected != first);
        const builder::engine::Document* native = workspace.document(selected);
        QVERIFY(native != nullptr);
        QVERIFY2(watcher.wait(), "build did not finish");
        // Exactly one build ran, for the document selected after the
        // callback, at its current version.
        QCOMPARE(watcher.result.id.value, std::uint64_t{1});
        QVERIFY(watcher.result.document == native->version());
    }

    void buildConsoleNotificationCannotReplaceActiveAdmission() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ScriptEditorModel model;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        model.setEnvironment(*environment);
        model.setScratchRoot(dir.path().toStdString());
        auto& workspace = model.workspace();
        const std::string first = workspace.currentId();
        QVERIFY(workspace.replaceText(first, "int value = 1;\n").isOk());
        model.newScript();
        const std::string second = workspace.currentId();
        QVERIFY(workspace.replaceText(second, "int other = 1;\n").isOk());
        model.select(0);
        const auto firstVersion = workspace.document(first)->version();

        int admissions = 0;
        model.setBuildAdmission([&] {
            ++admissions;
            return std::string();
        });
        bool notified = false;
        connect(model.console(), &QAbstractItemModel::rowsInserted, &model, [&] {
            if (!std::exchange(notified, true)) {
                model.select(1);
                model.build();
            }
        }, Qt::DirectConnection);

        BuildWatcher watcher;
        watcher.watch(&model);
        model.build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QVERIFY(notified);
        QCOMPARE(admissions, 1);
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QCOMPARE(watcher.result.id.value, std::uint64_t{1});
        QVERIFY(watcher.result.document == firstVersion);
        QVERIFY(!workspace.describe(first).value().dirtySinceBuild);
        QVERIFY(workspace.describe(second).value().dirtySinceBuild);
        QCOMPARE(workspace.currentId(), second);
    }

    void closingDocumentFromBuildNotificationDoesNotLaunchIt() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ScriptEditorModel model;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        model.setEnvironment(*environment);
        model.setScratchRoot(dir.path().toStdString());
        auto& workspace = model.workspace();
        model.newScript();
        const auto closing = workspace.currentId();
        QVERIFY(workspace.replaceText(closing, "int value = 1;\n").isOk());
        bool closed = false;
        connect(model.console(), &QAbstractItemModel::rowsInserted, &model, [&] {
            if (!std::exchange(closed, true)) {
                model.removeCurrent();
            }
        }, Qt::DirectConnection);

        BuildWatcher watcher;
        watcher.watch(&model);
        model.build();
        QVERIFY(closed);
        QVERIFY(workspace.describe(closing).isErr());
        QVERIFY(!model.building());
        QVERIFY(!watcher.done);

        QVERIFY(workspace.replaceText(workspace.currentId(), "int value = 1;\n").isOk());
        model.build();
        QVERIFY2(watcher.wait(), "surviving document could not build");
        QCOMPARE(watcher.result.id.value, std::uint64_t{1});
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
    }

    void buildAdmissionThrowRefusesAndRetrySucceeds() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((dir.path() + QStringLiteral("/scratch")).toStdString());
        QVERIFY(v.model->workspace().replaceText(v.model->workspace().currentId(), "int value = 1;\n").isOk());
        QCoreApplication::processEvents();
        QVERIFY(v.model->canBuild());

        bool fail = true;
        v.model->setBuildAdmission([&]() -> std::string {
            if (fail) {
                throw std::runtime_error("host exploded");
            }
            return {};
        });
        v.model->build();
        QVERIFY(!v.model->buildClient().building());
        const QVariantList lines = v.model->consoleLines();
        QVERIFY(!lines.isEmpty());
        QCOMPARE(lines.last().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Build admission failed: host exploded"));
        QCOMPARE(lines.last().toMap().value(QStringLiteral("style")).toString(), QStringLiteral("error"));

        // A later admitted build is not locked out by the earlier throw.
        fail = false;
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
    }

    void buildAdmissionSurvivesModelDestroyedDuringCallback() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((dir.path() + QStringLiteral("/scratch")).toStdString());
        QVERIFY(v.model->workspace().replaceText(v.model->workspace().currentId(), "int value = 1;\n").isOk());
        QCoreApplication::processEvents();
        QVERIFY(v.model->canBuild());

        // The editor closes while the host decides (e.g. under a modal
        // prompt): build() must return without touching the dead model.
        ScriptEditorModel* model = v.model.get();
        bool called = false;
        model->setBuildAdmission([&]() -> std::string {
            called = true;
            v.model.reset();
            v.view.reset();
            return {};
        });
        model->build();
        QVERIFY(called);
        QVERIFY(!v.model);
        QCoreApplication::processEvents();
        QVERIFY(!QDir(dir.path() + QStringLiteral("/scratch")).exists()
                || QDir(dir.path() + QStringLiteral("/scratch")).isEmpty());
    }

    void hostObjectsGoToTheirDirectory() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile source(dir.filePath(QStringLiteral("part.cpp")));
        QVERIFY(source.open(QIODevice::WriteOnly) && source.write("int hostPart() { return 1; }\n") > 0);
        source.close();
        builder::script::HostProfile profile;
        profile.sources = {source.fileName().toStdString()};
        builder::engine::LibraryRegistry registry;
        const auto environment = builder::script::detectScriptEnvironment(
            builder::engine::ToolPaths{}, builder::engine::ToolchainDefaults{}, registry, profile);
        if (!environment.build.validationError().empty()) {
            QSKIP("no usable compiler toolchain detected");
        }
        // Without a directory of its own the model keeps the objects beside its builds.
        for (const bool given : {false, true}) {
            const QString scratch = dir.filePath(given ? QStringLiteral("scratch-given") : QStringLiteral("scratch"));
            const QString shared = dir.filePath(QStringLiteral("shared"));
            ScriptEditorModel model;
            model.setHostProfile(profile);
            model.setEnvironment(environment);
            model.setScratchRoot(scratch.toStdString());
            if (given) model.setHostObjectDirectory(shared.toStdString());
            const std::string script = "int value = 1;\n(void)value;\n";
            if (model.workspace().documents().empty()) model.workspace().create(script);
            else QVERIFY(model.workspace().replaceText(model.workspace().currentId(), script).isOk());
            QCoreApplication::processEvents();
            BuildWatcher watcher;
            watcher.watch(&model);
            model.build();
            QVERIFY2(watcher.wait(), "build did not finish");
            QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
            QCOMPARE(QDir(scratch).exists(QStringLiteral("host")), !given);
            QCOMPARE(QDir(shared).exists(), given);
        }
    }

    void setParameterValueClamping() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        v.model->setEnvironment(*environment);
        v.model->setScratchRoot((dir.path() + QStringLiteral("/scratch")).toStdString());
        const std::string source =
            "int gain = 5; // @interactive-range(0, 10)\n"
            "double ratio = 0.5; // @interactive-range(0.25, 1.5)\n"
            "bool flag = true; // @interactive\n"
            "int value = 1;\n"
            "(void)value;\n";
        QVERIFY(v.model->workspace().replaceText(v.model->workspace().currentId(), source).isOk());
        QCoreApplication::processEvents();
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);

        const QVariantList parameters = v.model->parameters();
        QCOMPARE(parameters.size(), 3);
        const auto indexOf = [&parameters](const QString& name) {
            for (int i = 0; i < parameters.size(); ++i) {
                if (parameters.at(i).toMap().value(QStringLiteral("name")).toString() == name) {
                    return i;
                }
            }
            return -1;
        };
        const int gain = indexOf(QStringLiteral("gain"));
        const int flag = indexOf(QStringLiteral("flag"));
        QVERIFY(gain >= 0 && flag >= 0);
        QCOMPARE(parameters.at(gain).toMap().value(QStringLiteral("value")).toDouble(), 5.0);

        QSignalSpy requested(v.model.get(), &ScriptEditorModel::parameterValueRequested);
        v.model->setParameterValue(gain, 99.0);
        QCOMPARE(v.model->parameters().at(gain).toMap().value(QStringLiteral("value")).toDouble(), 10.0);
        QCOMPARE(requested.size(), 1);
        QCOMPARE(requested.at(0).at(0).toInt(), gain);
        QCOMPARE(requested.at(0).at(1).toDouble(), 10.0);
        v.model->setParameterValue(gain, -3.0);
        QCOMPARE(v.model->parameters().at(gain).toMap().value(QStringLiteral("value")).toDouble(), 0.0);
        v.model->setParameterValue(flag, 7.0);
        QCOMPARE(v.model->parameters().at(flag).toMap().value(QStringLiteral("value")).toDouble(), 1.0);
        v.model->setParameterValue(flag, -2.0);
        QCOMPARE(v.model->parameters().at(flag).toMap().value(QStringLiteral("value")).toDouble(), 0.0);
        v.model->setParameterValue(999, 1.0); // out of range: no-op
        QCOMPARE(v.model->parameters().size(), 3);
    }

    void hostProfileConfiguresTemplatesAndBridge() {
        CodeDocumentBridge bridge;
        ScriptEditorModel model;
        builder::script::HostProfile profile;
        profile.scriptTemplate = "// Host template\nint hostValue = 1;\n";
        profile.completions = {{"hostCall()", "→ int", "Function"}};
        profile.reference = "Host reference text";
        profile.emphasizedCalls = {"hostCall"};
        profile.hiddenNamePrefixes = {"hostHidden"};
        model.setHostProfile(profile);
        QCOMPARE(model.documents().size(), 1);
        const QString first = QString::fromUtf8(
            model.workspace().document(model.workspace().currentId())->textView());
        QCOMPARE(first, QString::fromUtf8(profile.scriptTemplate));

        model.setBridge(&bridge);
        bool sawHostCall = false;
        for (const QVariant& row : bridge.localCatalog()) {
            if (row.toMap().value(QStringLiteral("insertText")).toString() == QStringLiteral("hostCall()")) {
                sawHostCall = true;
            }
        }
        QVERIFY(sawHostCall);
        QVERIFY(bridge.builtinHelp(QStringLiteral("hostCall"), QString()).contains(QStringLiteral("int")));
        QCOMPARE(bridge.completionSymbolRole(QStringLiteral("hostCall")), QStringLiteral("emphasized"));

        model.newScript();
        QCOMPARE(model.documents().size(), 2);
        const QString added = QString::fromUtf8(
            model.workspace().document(model.workspace().currentId())->textView());
        QCOMPARE(added, QString::fromUtf8(profile.scriptTemplate));
    }
};


int main(int argc, char** argv) {
    QApplication app(argc, argv);
    ScriptEditorModelTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "script_editor_model_tests.moc"
