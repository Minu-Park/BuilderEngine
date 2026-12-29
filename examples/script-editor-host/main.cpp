// Script editor host example (P4d): the smallest Widgets host that mounts
// Builder.Editor's ScriptEditorView through QQuickWidget, for hand checks
// the offscreen mount tests cannot cover (IME composition, assistive
// technology names, true HiDPI, real MDI focus). See README.md in this
// directory and "Host mounting" in docs/architecture.md.
//
// Host wiring shown here is the reference composition:
// - the host installs the design system and links Playground::UIQml once;
// - each editor is a QQuickWidget (SizeRootObjectToView) in an MDI subwindow
//   with a host-owned ScriptEditorModel assigned to the view;
// - file dialogs, load/unload and limits stay with the host (model signals);
// - toolchain detection runs on a background thread (it blocks), then the
//   environment and an optional LanguageClient are applied to every editor;
// - EditorQuickWidget forwards Tab/Backtab to the Qml window while the code
//   surface has active focus (QQuickWidget's QWidget Tab traversal would
//   otherwise preempt the editor's indent/outdent keys).
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"
#include "LanguageClient.h"
#include "ScriptEditorModel.h"
#include "script_host.hpp"

#include "builder/engine/language.hpp"
#include "builder/engine/toolchain.hpp"
#include "builder/script/build.hpp"
#include "builder/script/language.hpp"

#include <QAction>
#include <QApplication>
#include <QFileDialog>
#include <QMainWindow>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWidget>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtQml/qqmlextensionplugin.h>

#include <optional>
#include <memory>
#include <utility>

Q_IMPORT_QML_PLUGIN(Playground_UIPlugin)
Q_IMPORT_QML_PLUGIN(Builder_EditorPlugin)

namespace {

builder::script::HostProfile scriptHostProfile() {
    const std::string dir = BUILDER_ENGINE_SCRIPT_HOST_DIR;
    builder::script::HostProfile profile;
    profile.interfaceId = script_host::interfaceId;
    profile.includeDirs = {dir};
    profile.prelude = "#include \"script_host.hpp\"\n";
    profile.sources = {dir + "/script_host.cpp"};
    profile.invocationType = "script_host::Input";
    profile.inputDeclaration = "const script_host::Input& in";
    profile.hiddenNamePrefixes = {"script_host", "hostInternal"};
    profile.emphasizedCalls = {"publish", "inspect", "value"};
    profile.scriptTemplate = "// Script Editor Host template\n\n@init\n@endinit\n\nint value = 1; // @interactive\n(void)value;\n\n@release\n@endrelease\n";
    profile.completions = {{"publish()", "→ void", "Method"},
                           {"value()", "→ double", "Method"}};
    profile.reference = "The host provides in.value(index) and in.publish(value).";
    return profile;
}

// QQuickWidget consumes Tab/Backtab for QWidget focus traversal; while the
// embedded code surface is the active focus item, forward the key to the
// QQuick window so the editor indents/outdents (editor-first Tab).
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

// One mounted editor. Owned by its QQuickWidget (child QObject), so closing
// the subwindow destroys the session, the model and the language client
// together with the view.
class EditorSession : public QObject {
public:
    explicit EditorSession(QObject* parent)
        : QObject(parent) {}

    EditorQuickWidget* qw = nullptr;
    QMdiSubWindow* sub = nullptr;
    ScriptEditorModel* model = nullptr;
    LanguageClient* client = nullptr;
    std::unique_ptr<QTemporaryDir> scratch;
};

// Blocking toolchain/clangd detection (script::detectScriptEnvironment with
// the same defaults the tests use) on a worker thread; the result is
// marshaled to the GUI thread.
class EnvironmentWorker : public QObject {
    Q_OBJECT

public:
    explicit EnvironmentWorker(QObject* parent = nullptr)
        : QObject(parent) {}

    void run() {
        builder::engine::LibraryRegistry registry;
        builder::script::ScriptEnvironment environment = builder::script::detectScriptEnvironment(
            builder::engine::ToolPaths{}, builder::engine::ToolchainDefaults{}, registry,
            scriptHostProfile());
        const bool valid = environment.build.validationError().empty();
        const bool clangdFound =
            !builder::engine::findLanguageServer(builder::engine::ToolPaths{}).empty();
        emit detected(environment, valid, clangdFound);
    }

signals:
    void detected(builder::script::ScriptEnvironment environment, bool valid, bool clangdFound);
};

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr)
        : QMainWindow(parent) {
        mdi_ = new QMdiArea(this);
        setCentralWidget(mdi_);
        setWindowTitle(tr("Script Editor Host (example)"));
        resize(1100, 800);

        auto* fileMenu = menuBar()->addMenu(tr("File"));
        auto* newAction = new QAction(tr("New Editor"), this);
        newAction->setShortcut(QKeySequence::New);
        newAction->setStatusTip(tr("Open another script editor window"));
        connect(newAction, &QAction::triggered, this, &MainWindow::newEditor);
        fileMenu->addAction(newAction);

        auto* hostSave = new QAction(tr("Host Save (Ctrl+S)"), this);
        hostSave->setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
        // The editor view does not claim Ctrl+S (ShortcutOverride stays
        // unaccepted), so this window shortcut owns save while an editor has
        // focus. It saves the active editor's model, like a toolbar save.
        connect(hostSave, &QAction::triggered, this, [this] {
            if (modelForActiveSubWindow()) {
                saveActiveEditor();
            } else {
                statusBar()->showMessage(tr("No active editor to save"), 3000);
            }
        });
        addAction(hostSave);
        fileMenu->addAction(hostSave);

        // Background environment detection (lasts until the worker finishes;
        // the thread is a child of this window and is joined on destruction).
        auto* thread = new QThread(this);
        auto* worker = new EnvironmentWorker();
        worker->moveToThread(thread);
        connect(thread, &QThread::started, worker, &EnvironmentWorker::run);
        connect(worker, &EnvironmentWorker::detected, this, &MainWindow::applyEnvironment);
        connect(worker, &EnvironmentWorker::detected, thread, &QThread::quit);
        connect(thread, &QThread::finished, worker, &QObject::deleteLater);
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();

        newEditor();
    }

private slots:
    void showViewError(const QString& title, const QString& message) {
        QMessageBox::warning(this, title, message);
    }

private:
    ScriptEditorModel* modelForActiveSubWindow() {
        if (QMdiSubWindow* active = mdi_->activeSubWindow()) {
            for (EditorSession* session : sessions_) {
                if (session->sub == active) {
                    return session->model;
                }
            }
        }
        return nullptr;
    }

    void saveActiveEditor() {
        EditorSession* session = sessionForModel(modelForActiveSubWindow());
        if (!session || !session->model) {
            return;
        }
        const QVariantMap result = session->model->saveCurrent();
        if (!result.value(QStringLiteral("ok")).toBool()
            && !result.value(QStringLiteral("message")).toString().isEmpty()) {
            QMessageBox::warning(this, tr("Save Error"),
                                 result.value(QStringLiteral("message")).toString());
        } else if (!result.value(QStringLiteral("ok")).toBool()) {
            // Untitled document: saveCurrent emitted saveAsRequested, which
            // the session wiring answers with the save dialog.
            statusBar()->showMessage(tr("Choose a file to save"), 3000);
        } else {
            statusBar()->showMessage(tr("Saved"), 3000);
        }
    }

    EditorSession* sessionForModel(ScriptEditorModel* model) {
        if (!model) {
            return nullptr;
        }
        for (EditorSession* session : sessions_) {
            if (session->model == model) {
                return session;
            }
        }
        return nullptr;
    }

    void newEditor() {
        auto* qw = new EditorQuickWidget(mdi_);
        qw->engine()->addImportPath(QStringLiteral(":/qt/qml"));
        qw->setResizeMode(QQuickWidget::SizeRootObjectToView);
        qw->setSource(QUrl(QStringLiteral("qrc:/qt/qml/Builder/Editor/ScriptEditorView.qml")));

        auto* sub = mdi_->addSubWindow(qw);
        sub->setAttribute(Qt::WA_DeleteOnClose);
        sub->resize(900, 640);
        sub->setWindowTitle(tr("Script Editor %1").arg(++editorCount_));

        auto* session = new EditorSession(qw);
        session->qw = qw;
        session->sub = sub;
        sessions_.append(session);
        connect(session, &QObject::destroyed, this,
                [this, session] { sessions_.removeAll(session); });

        if (qw->status() == QQuickWidget::Ready) {
            finishSessionSetup(session);
        } else {
            connect(qw, &QQuickWidget::statusChanged, this,
                    [this, session, qw](QQuickWidget::Status status) {
                        if (status == QQuickWidget::Ready) {
                            finishSessionSetup(session);
                        } else if (status == QQuickWidget::Error) {
                            QMessageBox::critical(this, tr("Script Editor"),
                                                  tr("ScriptEditorView failed to load:\n%1")
                                                      .arg(qw->errors().isEmpty()
                                                               ? QStringLiteral("unknown error")
                                                               : qw->errors().constFirst().toString()));
                        }
                    });
        }
        mdi_->setActiveSubWindow(sub);
        qw->setFocus(Qt::OtherFocusReason);
    }

    void finishSessionSetup(EditorSession* session) {
        QObject* root = session->qw->rootObject();
        if (!root || session->model) {
            return;
        }
        // Host-owned model: the view presents it and binds its bridge.
        auto* model = new ScriptEditorModel(session->qw);
        model->setHostProfile(scriptHostProfile());
        root->setProperty("model", QVariant::fromValue(model));
        session->model = model;

        if (QObject* codeEditor = root->property("codeEditor").value<QObject*>()) {
            session->qw->editorItem =
                codeEditor->property("textEdit").value<QQuickItem*>();
        }

        connect(model, &ScriptEditorModel::openRequested, this,
                [this, session] { openDialog(session); });
        connect(model, &ScriptEditorModel::saveAsRequested, this,
                [this, session](const QString& suggestedName) { saveDialog(session, suggestedName); });
        connect(root, SIGNAL(errorOccurred(QString, QString)), this,
                SLOT(showViewError(QString, QString)));
        // Stage 1 stand-ins: execution stays with the real host.
        connect(model, &ScriptEditorModel::loadToggleRequested, this,
                [this, session](bool load) {
                    session->model->setLoaded(load);
                    statusBar()->showMessage(
                        load ? tr("Script loaded (host stand-in)") : tr("Script unloaded (host stand-in)"),
                        3000);
                });
        connect(model, &ScriptEditorModel::limitsRequested, this, [this] {
            QMessageBox::information(
                this, tr("Script execution limits"),
                tr("Execution limits are enforced by the runtime host, which this "
                   "example does not include (Stage 1 stand-in). The model only "
                   "forwards the request; nothing is limited here."));
        });
        connect(model, &ScriptEditorModel::parameterValueRequested, this,
                [this](int index, double value) {
                    statusBar()->showMessage(
                        tr("Parameter %1 requested value %2 (applied by the runtime host in Stage 2)")
                            .arg(index)
                            .arg(value),
                        3000);
                });

        if (environmentApplied_) {
            applyEnvironmentToSession(session);
        }
    }

    void openDialog(EditorSession* session) {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Open Script"), QString(),
            tr("Script files (*.pgscript);;All files (*)"));
        if (path.isEmpty()) {
            return;
        }
        const QVariantMap result = session->model->openFile(path);
        if (!result.value(QStringLiteral("ok")).toBool()) {
            QMessageBox::warning(this, tr("Load Error"),
                                 result.value(QStringLiteral("message")).toString());
        }
    }

    void saveDialog(EditorSession* session, const QString& suggestedName) {
        QString path = QFileDialog::getSaveFileName(
            this, tr("Save Script"), suggestedName,
            tr("Script files (*.pgscript);;All files (*)"));
        if (path.isEmpty()) {
            return;
        }
        if (!path.endsWith(QStringLiteral(".pgscript"), Qt::CaseInsensitive)) {
            path += QStringLiteral(".pgscript");
        }
        const QVariantMap result = session->model->saveCurrent(path);
        if (!result.value(QStringLiteral("ok")).toBool()) {
            QMessageBox::warning(this, tr("Save Error"),
                                 result.value(QStringLiteral("message")).toString());
        }
    }

    void applyEnvironment(builder::script::ScriptEnvironment environment, bool valid,
                          bool clangdFound) {
        environment_ = std::move(environment);
        environmentValid_ = valid;
        clangdFound_ = clangdFound;
        environmentApplied_ = true;
        for (EditorSession* session : sessions_) {
            applyEnvironmentToSession(session);
        }
        statusBar()->showMessage(
            tr("Toolchain: %1; clangd: %2")
                .arg(environmentValid_ ? tr("detected") : tr("not usable"))
                .arg(clangdFound_ ? tr("found") : tr("not found on PATH")),
            5000);
    }

    void applyEnvironmentToSession(EditorSession* session) {
        if (!session->model) {
            return;
        }
        session->model->setEnvironment(
            environmentValid_ ? std::optional<builder::script::ScriptEnvironment>(environment_)
                              : std::nullopt);
        if (!clangdFound_ || session->client) {
            return;
        }
        session->scratch = std::make_unique<QTemporaryDir>();
        builder::engine::LanguageService::Options options;
        options.environment = environment_.build;
        options.scratchDir = session->scratch->path().toStdString();
        options.documentBuilder =
            builder::script::analysisDocumentBuilder(scriptHostProfile());
        options.completionFilter = builder::script::analysisCompletionFilter(scriptHostProfile());
        auto* client = new LanguageClient(session->model->bridge(), options, session);
        session->model->bridge()->setLanguageClient(client);
        session->client = client;
        client->start();
    }

    QMdiArea* mdi_ = nullptr;
    QList<EditorSession*> sessions_;
    int editorCount_ = 0;
    builder::script::ScriptEnvironment environment_;
    bool environmentValid_ = false;
    bool clangdFound_ = false;
    bool environmentApplied_ = false;
};

} // namespace

int main(int argc, char** argv) {
    qRegisterMetaType<builder::script::ScriptEnvironment>();
    qRegisterMetaType<std::optional<builder::script::ScriptEnvironment>>();
    QApplication app(argc, argv);
    Playground::UI::installDesignSystem(app);

    const bool smoke = [&] {
               for (int i = 1; i < argc; ++i) {
                   if (QString::fromLocal8Bit(argv[i]) == QStringLiteral("--smoke")) {
                       return true;
                   }
               }
               return false;
           }();

    MainWindow window;
    window.show();
    if (smoke) {
        // Quit after the first frames so ctest can prove the host starts
        // and mounts an editor offscreen.
        QTimer::singleShot(250, &app, &QApplication::quit);
    }
    return app.exec();
}

#include "main.moc"
