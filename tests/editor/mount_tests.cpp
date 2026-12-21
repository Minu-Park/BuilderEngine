// Mount proof (P4d): the Qt Quick ScriptEditorView (Builder.Editor) mounted
// in a Qt Widgets host through QQuickWidget, the way Playground mounts QML
// (DesignSystem installed by the host, SizeRootObjectToView). The host
// composition here is the reference a real host copies:
//
// - QMainWindow + QMdiArea holding one QQuickWidget per editor subwindow.
// - EditorQuickWidget: QQuickWidget consumes Tab/Backtab in QWidget::event
//   for focus traversal (QWidget focusNextPrevChild walks the QML tab chain
//   instead of delivering the key), so while the embedded code surface has
//   active focus the host forwards Tab/Backtab to the QQuick window. That
//   keeps Tab editor-first (indent/outdent) inside the code surface, exactly
//   as in the QQuickView composition. Outside the code surface the widget's
//   own traversal runs and Tab moves between the QML controls; the chain
//   ends at the editor (TextEdit.activeFocusOnTab), after which Tab stays
//   editor-first by design - leaving the QQuickWidget by Tab from inside is
//   not possible (mouse click or a programmatic focus change leaves it).
//   See docs/architecture.md "Host mounting".
// - Shortcuts use QEvent::ShortcutOverride semantics: QQuickWidget forwards
//   ShortcutOverride to the QML scene; accepted sequences (editor-owned
//   Ctrl+Z/Ctrl+Y/Ctrl+A/Ctrl+C/...) are delivered to the editor, unaccepted
//   ones (host-only Ctrl+Shift+B, and Ctrl+S which the editor does not
//   claim) trigger the host QAction while the editor keeps focus.
//
// Offscreen limits: real window activation/focus follows the platform
// plugin; offscreen still exercises the QWidget/QQuickWidget focus and key
// routing, but IME composition, VoiceOver/Narrator names and true HiDPI
// rendering need the hand checks in examples/script-editor-host/README.md.
#include "doc_gen.hpp"
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"
#include "LanguageClient.h"
#include "ScriptEditorModel.h"

#include "builder/engine/language.hpp"
#include "builder/engine/toolchain.hpp"
#include "builder/script/build.hpp"
#include "builder/script/language.hpp"

#include <QAccessible>
#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QLineEdit>
#include <QPixmap>
#include <QMainWindow>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickWindow>
#include <QQuickWidget>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QToolBar>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <algorithm>

#include <memory>
#include <optional>
#include <vector>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {

// Host widget for one mounted ScriptEditorView. See the file header for why
// Tab/Backtab are forwarded to the QQuick window while the code surface is
// the active focus item.
class EditorQuickWidget : public QQuickWidget {
public:
    using QQuickWidget::QQuickWidget;

    QQuickItem* editorItem = nullptr;

    bool event(QEvent* event) override {
        if (event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<QKeyEvent*>(event);
            if ((key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)
                && quickWindow() != nullptr && editorItem != nullptr
                && quickWindow()->activeFocusItem() == editorItem) {
                QKeyEvent forwarded(QEvent::KeyPress, key->key(), key->modifiers(), key->text(),
                                    key->isAutoRepeat(), key->count());
                QCoreApplication::sendEvent(quickWindow(), &forwarded);
                event->accept();
                return true;
            }
        }
        return QQuickWidget::event(event);
    }
};

void pump() {
    QCoreApplication::processEvents();
    QTest::qWait(10);
    QCoreApplication::processEvents();
}

// Deliver a key press/release the way platform delivery reaches the focus
// widget: through QApplication::notify with the QQuickWidget (the focus
// widget) as receiver, so ShortcutOverride handling and QAction shortcut
// dispatch run exactly as for a real key.
void notifyKey(QWidget* focusWidget, int key, Qt::KeyboardModifiers modifiers,
               const QString& text = QString()) {
    QKeyEvent press(QEvent::KeyPress, key, modifiers, text);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers, text);
    qApp->notify(focusWidget, &press);
    qApp->notify(focusWidget, &release);
    pump();
}

bool shortcutOverrideAccepted(QWidget* focusWidget, int key, Qt::KeyboardModifiers modifiers) {
    QKeyEvent overrideEvent(QEvent::ShortcutOverride, key, modifiers);
    QApplication::sendEvent(focusWidget, &overrideEvent);
    return overrideEvent.isAccepted();
}

QQuickItem* findItem(QObject* root, const char* name) {
    return root ? root->findChild<QQuickItem*>(QString::fromLatin1(name)) : nullptr;
}

std::optional<builder::script::ScriptEnvironment> detectEnvironment() {
    builder::engine::LibraryRegistry registry;
    builder::script::ScriptEnvironment environment = builder::script::detectScriptEnvironment(
        builder::engine::ToolPaths{}, builder::engine::ToolchainDefaults{}, registry);
    if (!environment.build.validationError().empty()) {
        return std::nullopt;
    }
    return environment;
}

builder::engine::LanguageService::Options makeLanguageOptions(const QString& scratchDir) {
    builder::engine::LibraryRegistry registry;
    const builder::script::ScriptEnvironment environment =
        builder::script::detectScriptEnvironment(builder::engine::ToolPaths{},
                                                 builder::engine::ToolchainDefaults{}, registry);
    builder::engine::LanguageService::Options options;
    options.environment = environment.build;
    options.scratchDir = scratchDir.toStdString();
    options.documentBuilder = builder::script::analysisDocumentBuilder();
    options.completionFilter = builder::script::analysisCompletionFilter();
    return options;
}

const char* kHeavySource =
    "#include <tuple>\n"
    "#include <utility>\n"
    "auto packedHeavy = std::make_tuple(std::make_index_sequence<8000>{});\n"
    "auto firstHeavy = std::get<0>(packedHeavy);\n"
    "(void)firstHeavy;\n"
    "auto img = get().image();\n"
    "if (img.isValid()) {\n    show(img);\n}\n";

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

struct Mount {
    struct Editor {
        EditorQuickWidget* qw = nullptr;
        QMdiSubWindow* sub = nullptr;
        QObject* root = nullptr;
        ScriptEditorModel* model = nullptr;
        CodeDocumentBridge* bridge = nullptr;
        QQuickItem* codeEditor = nullptr;
        QQuickItem* edit = nullptr;

        QString coreText() const { return bridge->coreText(); }
        QString viewText() const {
            return edit->property("textDocument").value<QQuickTextDocument*>()->textDocument()->toPlainText();
        }
        QQuickItem* activeItem() const {
            return qw && qw->quickWindow() ? qw->quickWindow()->activeFocusItem() : nullptr;
        }
        bool setSource(const QString& source) {
            const std::string text = source.toStdString();
            const auto replaced = model->workspace().replaceText(model->workspace().currentId(), text);
            pump();
            return replaced.isOk();
        }
        void focusEditor() {
            qw->setFocus(Qt::OtherFocusReason);
            pump();
        }
    };

    std::unique_ptr<QMainWindow> window;
    QMdiArea* mdi = nullptr;
    QLineEdit* sibling = nullptr;
    std::vector<std::unique_ptr<Editor>> editors;

    void ensureWindow() {
        if (window) {
            return;
        }
        window = std::make_unique<QMainWindow>();
        mdi = new QMdiArea(window.get());
        window->setCentralWidget(mdi);
        QToolBar* tools = window->addToolBar(QStringLiteral("Host"));
        sibling = new QLineEdit(window.get());
        sibling->setObjectName(QStringLiteral("siblingLineEdit"));
        tools->addWidget(sibling);
    }

    Editor* addEditor(const QSize& subSize = QSize(900, 640)) {
        ensureWindow();
        auto editor = std::make_unique<Editor>();
        editor->qw = new EditorQuickWidget(mdi);
        editor->qw->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        editor->qw->setResizeMode(QQuickWidget::SizeRootObjectToView);
        editor->qw->setSource(QUrl(QStringLiteral("qrc:/qt/qml/Builder/Editor/ScriptEditorView.qml")));
        if (editor->qw->status() != QQuickWidget::Ready || !editor->qw->rootObject()) {
            qWarning() << "ScriptEditorView failed to load in QQuickWidget:"
                       << editor->qw->status() << editor->qw->errors();
            return nullptr;
        }
        editor->sub = mdi->addSubWindow(editor->qw);
        editor->sub->resize(subSize);
        editor->root = editor->qw->rootObject();
        editor->model = editor->root->property("model").value<ScriptEditorModel*>();
        editor->bridge = editor->root->property("bridge").value<CodeDocumentBridge*>();
        editor->codeEditor = editor->root->property("codeEditor").value<QQuickItem*>();
        editor->edit = editor->codeEditor
                           ? editor->codeEditor->property("textEdit").value<QQuickItem*>()
                           : nullptr;
        if (!editor->model || !editor->bridge || !editor->edit) {
            return nullptr;
        }
        editor->qw->editorItem = editor->edit;
        editors.push_back(std::move(editor));
        return editors.back().get();
    }

    bool show(const QSize& windowSize = QSize(1100, 800)) {
        ensureWindow();
        window->resize(windowSize);
        window->show();
        const bool exposed = QTest::qWaitForWindowExposed(window.get());
        window->activateWindow();
        const bool active = QTest::qWaitForWindowActive(window.get());
        pump();
        return exposed && active;
    }

    void destroyWindow() { window.reset(); }
};

void collectAccessible(QAccessibleInterface* iface, QList<QAccessibleInterface*>& out) {
    if (!iface) {
        return;
    }
    out.append(iface);
    for (int i = 0; i < iface->childCount(); ++i) {
        collectAccessible(iface->child(i), out);
    }
}

QString accessibleText(QAccessibleInterface* iface, QAccessible::Text text) {
    return iface ? iface->text(text) : QString();
}

} // namespace

class MountTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { Playground::UI::installDesignSystem(*qApp); }

    void cleanupTestCase() { Playground::UI::resetThemePalette(); }

    // 1. Focus: initial delegation, mouse click, sibling round-trip.
    void focusClickAndSiblingKeepsCaret() {
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");

        // Showing the host gives the QQuickWidget focus; the view's
        // FocusScope chain delegates it to the code surface.
        QTRY_VERIFY2(editor->edit->hasActiveFocus(), "editor did not take active focus on show");
        QCOMPARE(editor->qw->hasFocus(), true);

        QVERIFY(editor->setSource("hello world\nsecond line\n"));
        QVERIFY(QMetaObject::invokeMethod(editor->edit, "select", Q_ARG(int, 2), Q_ARG(int, 7)));
        pump();
        QCOMPARE(editor->edit->property("cursorPosition").toInt(), 7);
        QCOMPARE(editor->edit->property("selectionStart").toInt(), 2);
        QCOMPARE(editor->edit->property("selectionEnd").toInt(), 7);

        // Focus out to the sibling widget; the editor keeps caret/selection
        // (persistentSelection) while inactive.
        mount.sibling->setText(QStringLiteral("sibling"));
        mount.sibling->setFocus(Qt::OtherFocusReason);
        pump();
        QVERIFY(mount.sibling->hasFocus());
        QVERIFY(!editor->edit->hasActiveFocus());
        QCOMPARE(editor->edit->property("cursorPosition").toInt(), 7);
        QCOMPARE(editor->edit->property("selectionStart").toInt(), 2);
        QCOMPARE(editor->edit->property("selectionEnd").toInt(), 7);

        // Back to the QQuickWidget: the editor is active again with the same
        // caret and selection.
        editor->focusEditor();
        QTRY_VERIFY(editor->edit->hasActiveFocus());
        QCOMPARE(editor->edit->property("cursorPosition").toInt(), 7);
        QCOMPARE(editor->edit->property("selectionStart").toInt(), 2);
        QCOMPARE(editor->edit->property("selectionEnd").toInt(), 7);

        // Mouse click into the code surface also focuses it (and moves caret).
        mount.sibling->setFocus(Qt::OtherFocusReason);
        pump();
        QVERIFY(!editor->edit->hasActiveFocus());
        const QPoint click = editor->edit->mapToScene(QPointF(30, 8)).toPoint();
        QTest::mouseClick(editor->qw, Qt::LeftButton, Qt::NoModifier, click);
        pump();
        QTRY_VERIFY(editor->edit->hasActiveFocus());
        QVERIFY(editor->qw->hasFocus());
    }

    // 2. Tab is editor-first inside the code surface; outside it, Tab walks
    //    the QML controls and ends at the editor.
    void tabIsEditorFirst() {
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");
        QVERIFY(editor->setSource("ab\n    cd\nef\n"));
        editor->edit->forceActiveFocus();
        editor->edit->setProperty("cursorPosition", 0);
        pump();
        QVERIFY(editor->edit->hasActiveFocus());

        // Tab indents by the soft tab stop (4 columns at column 0) and focus
        // does not leave the QQuickWidget.
        QTest::keyClick(editor->qw, Qt::Key_Tab);
        pump();
        QCOMPARE(editor->coreText(), QStringLiteral("    ab\n    cd\nef\n"));
        QCOMPARE(editor->edit->property("cursorPosition").toInt(), 4);
        QVERIFY(editor->edit->hasActiveFocus());
        QVERIFY(editor->qw->hasFocus());

        // Shift+Tab (Backtab) outdents the caret line.
        editor->edit->setProperty("cursorPosition", 7); // line 2 start
        pump();
        QTest::keyClick(editor->qw, Qt::Key_Backtab);
        pump();
        QCOMPARE(editor->coreText(), QStringLiteral("    ab\ncd\nef\n"));
        QVERIFY(editor->edit->hasActiveFocus());

        // On a toolbar button (outside the code surface), Tab moves between
        // QML controls: load toggle -> limits (build is disabled without
        // an environment, so it is skipped by the tab chain).
        QVERIFY(!findItem(editor->root, "ProcessingAiPromptButton"));
        QQuickItem* toggle = findItem(editor->root, "ProcessingEnableToggle");
        QVERIFY(toggle);
        toggle->forceActiveFocus();
        pump();
        QVERIFY(toggle->hasActiveFocus());
        QTest::keyClick(editor->qw, Qt::Key_Tab);
        pump();
        QQuickItem* afterTab = editor->activeItem();
        QVERIFY(afterTab);
        QVERIFY(afterTab != toggle);
        QVERIFY(afterTab != editor->edit);
        QCOMPARE(afterTab->objectName(), QStringLiteral("ProcessingExecutionLimits"));
        QVERIFY(editor->qw->hasFocus());

        // Chain end: Tab keeps walking the QML controls (limits, tabs,
        // combo, new/load/save) and then reaches the editor
        // (TextEdit.activeFocusOnTab); it never leaves the QQuickWidget to
        // the sibling widget from inside. The outer splitter is the editor
        // card's ancestor (after the editor pane in the chain) and is
        // hidden while the console is collapsed, so it is not visited on
        // the way to the editor. Documented limitation: once the
        // editor has focus, Tab/Backtab stay indent/outdent (editor-first
        // by owner decision), so keyboard focus leaves the widget only by
        // mouse click or a programmatic focus change - see owner hand list.
        QStringList visited;
        bool reachedEditor = false;
        bool leftToSibling = false;
        for (int i = 0; i < 24 && !reachedEditor && !leftToSibling; ++i) {
            QTest::keyClick(editor->qw, Qt::Key_Tab);
            pump();
            if (mount.sibling->hasFocus()) {
                leftToSibling = true;
                break;
            }
            QQuickItem* active = editor->activeItem();
            if (active == editor->edit) {
                reachedEditor = true;
                break;
            }
            if (active) {
                visited.append(active->objectName());
            }
        }
        qInfo() << "Tab chain from toolbar visited:" << visited
                << "reachedEditor:" << reachedEditor << "leftToSibling:" << leftToSibling;
        QVERIFY2(reachedEditor, "Tab chain from the toolbar neither reached the editor "
                                "nor left the QQuickWidget (see header limitation)");
        QVERIFY(!leftToSibling);
        QVERIFY(visited.contains(QStringLiteral("ProcessingTabSaveBtn")));
        QVERIFY(!visited.contains(QStringLiteral("ProcessingEditorSplitter")));

        // At the chain end (editor), Tab is indent again, not traversal.
        const QString before = editor->coreText();
        editor->edit->setProperty("cursorPosition", 0);
        pump();
        QTest::keyClick(editor->qw, Qt::Key_Tab);
        pump();
        QVERIFY(editor->coreText() != before);
        QVERIFY(editor->coreText().startsWith(QStringLiteral("    ")));
        QVERIFY(editor->edit->hasActiveFocus());
    }

    // 3. Shortcuts: editor-owned sequences reach the editor (claimed via
    //    ShortcutOverride), host-only sequences trigger the host QAction.
    void shortcutsRouteEditorFirst() {
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");

        int hostSave = 0;
        int hostBuild = 0;
        int hostUndo = 0;
        int hostSelectAll = 0;
        auto* saveAction = new QAction(mount.window.get());
        saveAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
        connect(saveAction, &QAction::triggered, mount.window.get(), [&hostSave] { ++hostSave; });
        mount.window->addAction(saveAction);
        auto* buildAction = new QAction(mount.window.get());
        buildAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+B")));
        connect(buildAction, &QAction::triggered, mount.window.get(), [&hostBuild] { ++hostBuild; });
        mount.window->addAction(buildAction);
        auto* undoAction = new QAction(mount.window.get());
        undoAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Z")));
        connect(undoAction, &QAction::triggered, mount.window.get(), [&hostUndo] { ++hostUndo; });
        mount.window->addAction(undoAction);
        auto* selectAllAction = new QAction(mount.window.get());
        selectAllAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+A")));
        connect(selectAllAction, &QAction::triggered, mount.window.get(),
                [&hostSelectAll] { ++hostSelectAll; });
        mount.window->addAction(selectAllAction);

        QVERIFY(editor->setSource("hello world\nsecond line\n"));
        editor->edit->forceActiveFocus();
        editor->edit->setProperty("cursorPosition", 0);
        pump();

        // ShortcutOverride claim semantics through QQuickWidget: editor
        // sequences are claimed by the QML scene, host-only ones are not.
        // Ctrl+S is the reported conflict case: the editor does not claim
        // it, so the host save action owns it while the editor has focus.
        QVERIFY2(shortcutOverrideAccepted(editor->qw, Qt::Key_Z, Qt::ControlModifier),
                 "Ctrl+Z not claimed by the editor");
        QVERIFY2(shortcutOverrideAccepted(editor->qw, Qt::Key_Y, Qt::ControlModifier),
                 "Ctrl+Y not claimed by the editor");
        QVERIFY2(shortcutOverrideAccepted(editor->qw, Qt::Key_A, Qt::ControlModifier),
                 "Ctrl+A not claimed by the editor");
        QVERIFY2(!shortcutOverrideAccepted(editor->qw, Qt::Key_S, Qt::ControlModifier),
                 "Ctrl+S unexpectedly claimed by the editor (host owns save)");
        QVERIFY2(!shortcutOverrideAccepted(editor->qw, Qt::Key_B,
                                           Qt::ControlModifier | Qt::ShiftModifier),
                 "Ctrl+Shift+B unexpectedly claimed by the editor");

        // Ctrl+Z/Ctrl+Y: editor undo/redo, never the host actions.
        QTest::keyClick(editor->qw, 'x');
        pump();
        QVERIFY(editor->coreText().startsWith(QStringLiteral("xhello")));
        notifyKey(editor->qw, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(hostUndo, 0);
        QCOMPARE(editor->coreText(), QStringLiteral("hello world\nsecond line\n"));
        notifyKey(editor->qw, Qt::Key_Y, Qt::ControlModifier);
        QVERIFY(editor->coreText().startsWith(QStringLiteral("xhello")));
        notifyKey(editor->qw, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor->coreText(), QStringLiteral("hello world\nsecond line\n"));

        // Ctrl+A selects all in the editor, not the host action.
        notifyKey(editor->qw, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(hostSelectAll, 0);
        QCOMPARE(editor->edit->property("selectionStart").toInt(), 0);
        QCOMPARE(editor->edit->property("selectionEnd").toInt(), editor->coreText().size());

        // Copy/paste stay in the editor.
        notifyKey(editor->qw, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QGuiApplication::clipboard()->text(), editor->coreText());
        editor->edit->setProperty("cursorPosition", editor->coreText().size());
        pump();
        notifyKey(editor->qw, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(editor->coreText(), QStringLiteral("hello world\nsecond line\nhello world\nsecond line\n"));

        // Host-only Ctrl+Shift+B triggers while the editor keeps focus.
        notifyKey(editor->qw, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(hostBuild, 1);
        QVERIFY(editor->edit->hasActiveFocus());

        // Ctrl+S: host save owns it (editor does not claim it, above); the
        // host action fires and the text is untouched. A host wiring Ctrl+S
        // to ScriptEditorModel::saveCurrent is the expected composition.
        notifyKey(editor->qw, Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(hostSave, 1);
        QVERIFY(editor->edit->hasActiveFocus());

        // Ordinary typing still reaches the editor.
        QTest::keyClick(editor->qw, 'q');
        pump();
        QVERIFY(editor->coreText().endsWith(QLatin1Char('q')));
    }

    // 4. Resize: view/wrap follow the QQuickWidget and MDI subwindow with no
    //    full-document work on a 10k-line document.
    void resizeKeepsWorkBounded() {
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");
        QVERIFY(editor->setSource(generateDocument(10000)));
        QVERIFY(editor->bridge->viewMatchesCore());
        (void)editor->qw->grabFramebuffer();
        pump();

        const auto checkResized = [&](const char* label) {
            pump();
            (void)editor->qw->grabFramebuffer();
            pump();
            QCOMPARE(qRound(editor->root->property("width").toDouble()), editor->qw->width());
            QVERIFY(editor->edit->property("width").toDouble() > 100);
            QVERIFY(editor->bridge->viewportWidth() > 0);
            QVERIFY(editor->bridge->viewportWidth() < editor->qw->width());
            qInfo() << label << "fullLoad=" << editor->bridge->fullLoadCount()
                    << "resync=" << editor->bridge->resyncCount()
                    << "indentVisited=" << editor->bridge->indentVisitedBlocks()
                    << "decorationLines=" << editor->bridge->decorationLinesExamined()
                    << "viewportWidth=" << editor->bridge->viewportWidth();
            QCOMPARE(editor->bridge->fullLoadCount(), 0);
            QCOMPARE(editor->bridge->resyncCount(), 0);
            // Visible-lines bound, never document-size work.
            QVERIFY2(editor->bridge->indentVisitedBlocks() <= 400,
                     "resize recomputed indent beyond the visible lines");
            QVERIFY(editor->bridge->decorationLinesExamined() <= 400);
        };

        editor->bridge->resetStats();
        pump();
        editor->sub->resize(520, 420);
        checkResized("shrink to 520x420 on 10k lines:");

        editor->bridge->resetStats();
        pump();
        editor->qw->resize(1000, 700);
        editor->sub->resize(1020, 720);
        checkResized("grow to 1020x720 on 10k lines:");
    }

    // 5. MDI: two subwindows are independent; switching moves focus; closing
    //    one destroys only its view.
    void mdiSubwindowsIndependent() {
        Mount mount;
        auto* first = mount.addEditor();
        auto* second = mount.addEditor();
        QVERIFY2(first && second, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");
        QPointer<EditorQuickWidget> firstWidget(first->qw);
        QPointer<QMdiSubWindow> firstSub(first->sub);
        QPointer<ScriptEditorModel> firstModel(first->model);
        ScriptEditorModel* secondModel = second->model;

        QVERIFY(first->setSource("alpha\n"));
        QVERIFY(second->setSource("beta\n"));

        // Edit the first only.
        mount.mdi->setActiveSubWindow(first->sub);
        first->focusEditor();
        QTRY_VERIFY(first->edit->hasActiveFocus());
        QVERIFY(!second->edit->hasActiveFocus());
        QTest::keyClick(first->qw, '1');
        pump();
        QCOMPARE(first->coreText(), QStringLiteral("1alpha\n"));
        QCOMPARE(second->coreText(), QStringLiteral("beta\n"));

        // Undo in the first does not touch the second.
        notifyKey(first->qw, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(first->coreText(), QStringLiteral("alpha\n"));
        QCOMPARE(second->coreText(), QStringLiteral("beta\n"));

        // Separate consoles (objects and lines). A real failing build in the
        // first fills only its console when a toolchain is available.
        QVERIFY(first->model->console() != second->model->console());
        QVERIFY(first->model->consoleLines().isEmpty());
        QVERIFY(second->model->consoleLines().isEmpty());
        if (auto environment = detectEnvironment()) {
            QTemporaryDir scratch;
            QVERIFY(scratch.isValid());
            first->model->setEnvironment(*environment);
            first->model->setScratchRoot((scratch.path() + QStringLiteral("/scratch")).toStdString());
            QVERIFY(first->setSource("// first\nundefinedProbe;\n"));
            BuildWatcher watcher;
            watcher.watch(first->model);
            first->model->build();
            QVERIFY2(watcher.wait(), "build in first subwindow did not finish");
            QVERIFY(!first->model->consoleLines().isEmpty());
            QVERIFY2(second->model->consoleLines().isEmpty(),
                     "build console leaked into the other subwindow");
        } else {
            qInfo() << "no toolchain: MDI console build check skipped (objects still separate)";
        }

        // Switching the active subwindow moves focus to its editor.
        mount.mdi->setActiveSubWindow(second->sub);
        second->focusEditor();
        pump();
        QTRY_VERIFY(second->edit->hasActiveFocus());
        QVERIFY(!first->edit->hasActiveFocus());
        QTest::keyClick(second->qw, '2');
        pump();
        QVERIFY(second->coreText().startsWith(QStringLiteral("2beta")));
        QVERIFY(first->coreText().startsWith(QStringLiteral("// first"))
                || first->coreText() == QStringLiteral("alpha\n"));

        // Closing the first subwindow destroys its view (and its owned
        // model) cleanly; the second keeps working.
        first->sub->close();
        pump();
        delete firstSub.data();
        pump();
        QVERIFY2(firstWidget.isNull(), "closed subwindow's QQuickWidget still alive");
        QVERIFY2(firstModel.isNull(), "closed subwindow's model still alive");
        QCOMPARE(secondModel->bridge(), second->bridge);
        second->focusEditor();
        QTRY_VERIFY(second->edit->hasActiveFocus());
        const QString before = second->coreText();
        QTest::keyClick(second->qw, '3');
        pump();
        QVERIFY(second->coreText() != before);
        // Caret stayed after the "2" typed before the close, so "3" lands
        // between "2" and "beta".
        QCOMPARE(second->coreText(), QStringLiteral("23beta\n"));
    }

    // 6a. Shutdown during a running build: destroying the host window is
    //     prompt and delivers nothing afterwards.
    void shutdownDuringBuildIsPrompt() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");
        editor->model->setEnvironment(*environment);
        editor->model->setScratchRoot((scratch.path() + QStringLiteral("/scratch")).toStdString());
        QVERIFY(editor->setSource(kHeavySource));

        auto delivered = std::make_shared<bool>(false);
        QObject::connect(editor->model, &ScriptEditorModel::buildFinished, this,
                         [delivered](const builder::contracts::BuildResult&) { *delivered = true; });
        editor->model->build();
        QVERIFY(editor->model->building());

        QElapsedTimer timer;
        timer.start();
        mount.destroyWindow();
        const qint64 elapsed = timer.elapsed();
        qInfo() << "destroying host window during build took" << elapsed << "ms";
        QVERIFY2(elapsed < 10000, "window destruction during a build was not prompt");
        pump();
        QTest::qWait(2000); // the cancelled worker retires meanwhile
        QVERIFY2(!*delivered, "build result delivered after destruction");
    }

    // 6b. Shutdown with a LanguageClient attached: prompt, no delivery after
    //     the bridge is gone, worker joins at retirement/application exit.
    void shutdownWithLanguageClientIsPrompt() {
        if (builder::engine::findLanguageServer(builder::engine::ToolPaths{}).empty()) {
            QSKIP("clangd not found on PATH");
        }
        QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");

        auto* client = new LanguageClient(editor->bridge, makeLanguageOptions(scratch.path()), this);
        editor->bridge->setLanguageClient(client);
        client->start();
        // Bounded wait for Ready; a present-but-unstartable clangd skips
        // rather than failing the mount proof on this machine.
        QElapsedTimer readyTimer;
        readyTimer.start();
        while (client->stateName() != QStringLiteral("Ready") && readyTimer.elapsed() < 30000) {
            QCoreApplication::processEvents();
            QTest::qWait(20);
        }
        if (client->stateName() != QStringLiteral("Ready")) {
            editor->bridge->setLanguageClient(nullptr);
            delete client;
            QSKIP("clangd did not reach Ready");
        }

        QVERIFY(editor->setSource("int gain = 5;\n"));
        editor->edit->forceActiveFocus();
        editor->edit->setProperty("cursorPosition", 0);
        QTest::keyClick(editor->qw, 'x');
        pump();

        const int stoppedBefore = LanguageClient::stoppedServiceCount();
        QElapsedTimer timer;
        timer.start();
        mount.destroyWindow(); // destroys bridge/model/view; client survives (parent: this)
        const qint64 elapsed = timer.elapsed();
        qInfo() << "destroying host window with LanguageClient took" << elapsed << "ms";
        QVERIFY2(elapsed < 10000, "window destruction with LanguageClient was not prompt");
        pump();
        QTest::qWait(1000);
        QVERIFY2(client->bridge() == nullptr, "client still bound to destroyed bridge");

        delete client;
        QTRY_VERIFY_WITH_TIMEOUT(LanguageClient::stoppedServiceCount() > stoppedBefore, 10000);
        qInfo() << "last clangd service destroyed on thread:"
                << LanguageClient::lastServiceDestroyedOnThread();
    }

    // 7. Live theme reload recolors every mounted view.
    void liveThemeReloadRecolorsMountedViews() {
        Mount mount;
        auto* first = mount.addEditor();
        auto* second = mount.addEditor();
        QVERIFY2(first && second, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");
        QQuickItem* firstFrame = findItem(first->root, "ProcessingEditorSurface");
        QQuickItem* secondFrame = findItem(second->root, "ProcessingEditorSurface");
        QVERIFY(firstFrame && secondFrame);
        const QColor factorySurface = Playground::UI::themePalette().value(QStringLiteral("surface"));
        const QString textBefore = first->coreText();
        QTRY_COMPARE(firstFrame->property("color").value<QColor>(), factorySurface);
        QTRY_COMPARE(secondFrame->property("color").value<QColor>(), factorySurface);

        const QColor patched(QStringLiteral("#123456"));
        QVERIFY(Playground::UI::setThemePalette({{QStringLiteral("surface"), patched}}));
        QTRY_COMPARE(firstFrame->property("color").value<QColor>(), patched);
        QTRY_COMPARE(secondFrame->property("color").value<QColor>(), patched);
        // Recolor does not reload text.
        QCOMPARE(first->coreText(), textBefore);

        Playground::UI::resetThemePalette();
        QTRY_COMPARE(firstFrame->property("color").value<QColor>(), factorySurface);
        QTRY_COMPARE(secondFrame->property("color").value<QColor>(), factorySurface);
    }

    // 8. HiDPI (run through the mount_tests_hidpi ctest entry with
    //    QT_SCALE_FACTOR=2 set before QApplication). Logical geometry is
    //    unchanged; the backing image is at the doubled pixel size.
    void hidpiRendersAtDoubleScale() {
        if (qApp->devicePixelRatio() < 1.9) {
            QSKIP("run via the mount_tests_hidpi ctest entry (QT_SCALE_FACTOR=2)");
        }
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(QSize(800, 600)), "host window did not activate offscreen");
        pump();
        QTest::qWait(100);
        pump();

        const int logicalWidth = editor->qw->width();
        const int logicalHeight = editor->qw->height();
        QVERIFY(logicalWidth > 0 && logicalHeight > 0);
        QCOMPARE(qRound(editor->root->property("width").toDouble()), logicalWidth);
        QCOMPARE(qRound(editor->root->property("height").toDouble()), logicalHeight);

        const QImage frame = editor->qw->grabFramebuffer();
        qInfo() << "HiDPI grabFramebuffer:" << frame.size() << "dpr" << qApp->devicePixelRatio()
                << "logical" << logicalWidth << "x" << logicalHeight;
        if (frame.isNull()) {
            // Offscreen RHI readback can be empty on some platforms; the
            // QWidget grab is the fallback backing-store proof.
            const QPixmap widgetGrab = editor->qw->grab();
            qInfo() << "grabFramebuffer empty offscreen; widget grab:" << widgetGrab.size();
            QVERIFY2(!widgetGrab.isNull(), "HiDPI widget grab returned no image");
            QCOMPARE(widgetGrab.width(), qRound(logicalWidth * qApp->devicePixelRatio()));
            QCOMPARE(widgetGrab.height(), qRound(logicalHeight * qApp->devicePixelRatio()));
            QSKIP("grabFramebuffer empty under offscreen; widget grab verified at DPR 2");
        }
        QCOMPARE(frame.width(), qRound(logicalWidth * qApp->devicePixelRatio()));
        QCOMPARE(frame.height(), qRound(logicalHeight * qApp->devicePixelRatio()));
    }

    // 9. Accessibility: walk the QQuickWidget accessible tree and find the
    //    toolbar buttons by name, the page tab list and the editor text.
    void accessibilityTreeExposesControls() {
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");
        QVERIFY(editor->setSource("hello accessibility\n"));
        pump();

        QAccessibleInterface* rootIface = QAccessible::queryAccessibleInterface(editor->qw);
        QVERIFY2(rootIface, "no accessible interface for the QQuickWidget");
        QList<QAccessibleInterface*> nodes;
        collectAccessible(rootIface, nodes);
        // Interfaces are handed out without a deletable owner in this walk;
        // leaking the small probe tree is intentional (destructor protected).

        QStringList names;
        bool foundTabList = false;
        bool foundEditor = false;
        for (QAccessibleInterface* iface : nodes) {
            const QString name = accessibleText(iface, QAccessible::Name);
            if (!name.isEmpty()) {
                names.append(name);
                qInfo() << "accessible role" << static_cast<int>(iface->role()) << "name:" << name;
            }
            if (iface->role() == QAccessible::PageTabList && name == QStringLiteral("Script views")) {
                foundTabList = true;
            }
            if (iface->role() == QAccessible::EditableText && name == QStringLiteral("Script editor")) {
                foundEditor = true;
                QVERIFY2(accessibleText(iface, QAccessible::Value).contains(QStringLiteral("hello accessibility")),
                         "editor accessible value does not carry the text");
            }
        }
        const auto hasName = [&names](const QString& needle) {
            return std::any_of(names.cbegin(), names.cend(),
                               [&needle](const QString& n) { return n.contains(needle); });
        };
        QVERIFY2(hasName(QStringLiteral("Build")), "no accessible Build button");
        QVERIFY2(hasName(QStringLiteral("Load script")) || hasName(QStringLiteral("Unload script")),
                 "no accessible Load/Unload toggle");
        QVERIFY2(hasName(QStringLiteral("execution limits")), "no accessible Limits button");
        QVERIFY2(hasName(QStringLiteral("New Script")), "no accessible New Script button");
        QVERIFY2(!hasName(QStringLiteral("Copy AI Guide Prompt")), "removed AI prompt button is still accessible");
        QVERIFY2(hasName(QStringLiteral("Script documents")), "no accessible document combo");
        QVERIFY2(foundTabList, "no PageTabList named 'Script views'");
        QVERIFY2(hasName(QStringLiteral("Code Editor")), "no Code Editor page tab");
        QVERIFY2(hasName(QStringLiteral("Interactive Parameters")), "no parameters page tab");
        QVERIFY2(foundEditor, "editor text missing from the accessible tree "
                              "(expected EditableText 'Script editor')");
    }

    // 10. Large documents: a 100k-line script opens with (recorded) full-load
    //     counters and per-key/caret work stays bounded while mounted.
    void largeDocumentKeepsKeyWorkBounded() {
        Mount mount;
        auto* editor = mount.addEditor();
        QVERIFY2(editor, "ScriptEditorView failed to load in QQuickWidget");
        QVERIFY2(mount.show(), "host window did not activate offscreen");

        const QString document = generateDocument(100000);
        editor->bridge->resetStats();
        QVERIFY(editor->setSource(document));
        (void)editor->qw->grabFramebuffer();
        pump();
        const int openFullLoads = editor->bridge->fullLoadCount();
        const int openResyncs = editor->bridge->resyncCount();
        const qint64 openIndent = editor->bridge->indentVisitedBlocks();
        qInfo() << "100k open counters: fullLoad=" << openFullLoads << "resync=" << openResyncs
                << "indentVisited=" << openIndent
                << "highlighted=" << editor->bridge->highlightedBlocks()
                << "chars=" << document.size();
        QVERIFY2(openFullLoads >= 1, "opening a 100k document recorded no full load");
        QVERIFY(editor->bridge->viewMatchesCore());

        // Caret mid-document.
        int midPos = 0;
        int line = 0;
        for (int i = 0; i < document.size() && line < 50000; ++i) {
            if (document.at(i) == u'\n') {
                ++line;
                midPos = i + 1;
            }
        }
        editor->edit->forceActiveFocus();
        editor->edit->setProperty("cursorPosition", midPos + 10);
        pump();
        (void)editor->qw->grabFramebuffer();
        pump();

        editor->bridge->resetStats();
        const qint64 highlightedBefore = editor->bridge->highlightedBlocks();
        const int keys = 20;
        for (int i = 0; i < keys; ++i) {
            QTest::keyClick(editor->qw, char('a' + i));
            (void)editor->qw->grabFramebuffer();
            pump();
        }
        const qint64 indentPerKey = editor->bridge->indentVisitedBlocks();
        const qint64 highlightedPerKey = editor->bridge->highlightedBlocks() - highlightedBefore;
        qInfo() << "100k typing: indentVisited=" << indentPerKey
                << "highlighted=" << highlightedPerKey
                << "maxForwardedUnits=" << editor->bridge->maxForwardedUnits()
                << "fullLoad=" << editor->bridge->fullLoadCount()
                << "resync=" << editor->bridge->resyncCount();
        QCOMPARE(editor->bridge->fullLoadCount(), 0);
        QCOMPARE(editor->bridge->resyncCount(), 0);
        QVERIFY2(indentPerKey <= 2 * keys, "per-key indent work grew with document size");
        QVERIFY2(highlightedPerKey <= 2 * keys, "per-key highlight work grew with document size");
        QVERIFY2(editor->bridge->maxForwardedUnits() <= 2, "per-key forwarded units not bounded");

        // Caret move near the end: no full-document work either.
        editor->bridge->resetStats();
        pump();
        editor->edit->setProperty("cursorPosition", document.size() - 20);
        pump();
        (void)editor->qw->grabFramebuffer();
        pump();
        qInfo() << "100k caret move: indentVisited=" << editor->bridge->indentVisitedBlocks()
                << "decorationLines=" << editor->bridge->decorationLinesExamined()
                << "fullLoad=" << editor->bridge->fullLoadCount();
        QCOMPARE(editor->bridge->fullLoadCount(), 0);
        QCOMPARE(editor->bridge->resyncCount(), 0);
        QVERIFY2(editor->bridge->indentVisitedBlocks() <= 400,
                 "caret move recomputed indent beyond the visible lines");
        QVERIFY(editor->bridge->viewMatchesCore());
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    MountTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "mount_tests.moc"
