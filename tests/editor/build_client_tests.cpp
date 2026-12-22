// BuildClient and the model build flow (P4c2) with a real toolchain: success
// marks the document built and fills parameters, failure maps log lines and
// build diagnostics, edits during a build make the result stale, cancel
// reports Cancelled, mid-build destruction is prompt, and start() refuses
// while building or without an environment. Slots skip when no compiler is
// detected (the script_tests pattern).
#include "BuildClient.h"
#include "CodeDocumentBridge.h"
#include "DesignSystem.h"
#include "ScriptEditorModel.h"

#include "builder/engine/toolchain.hpp"
#include "builder/script/build.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <memory>
#include <optional>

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
    QTemporaryDir scratchParent;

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
        return edit->hasActiveFocus() && scratchParent.isValid();
    }

    void useEnvironment(const builder::script::ScriptEnvironment& environment) {
        model->setEnvironment(environment);
        model->setScratchRoot((scratchParent.path() + QStringLiteral("/scratch")).toStdString());
    }

    bool setCurrentSource(const std::string& source) {
        const auto replaced =
            model->workspace().replaceText(model->workspace().currentId(), source);
        QCoreApplication::processEvents();
        return replaced.isOk();
    }

    builder::script::DocumentState currentState() {
        return model->workspace().describe(model->workspace().currentId()).value();
    }

    int cursor() const { return edit->property("cursorPosition").toInt(); }
};

const char* kValidSource =
    "int gain = 5; // @interactive-range(0, 10)\n"
    "auto img = get().image();\n"
    "if (img.isValid()) {\n    show(img);\n}\n";
const char* kFailingSource = "// first\nundefinedProbe;\n";
const char* kHeavySource =
    "#include <tuple>\n"
    "#include <utility>\n"
    "auto packedHeavy = std::make_tuple(std::make_index_sequence<8000>{});\n"
    "auto firstHeavy = std::get<0>(packedHeavy);\n"
    "(void)firstHeavy;\n"
    "auto img = get().image();\n"
    "if (img.isValid()) {\n    show(img);\n}\n";

} // namespace

class BuildClientTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { Playground::UI::installDesignSystem(*qApp); }

    void successfulBuildMarksAndFillsParameters() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.model->environmentAvailable());
        QVERIFY(v.setCurrentSource(kValidSource));
        QVERIFY(v.model->canBuild());
        QVERIFY(!v.model->building());

        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY(v.model->building());
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(!v.model->building());
        QVERIFY(!v.currentState().dirtySinceBuild);
        QVERIFY(!v.model->canBuild());

        const QVariantList parameters = v.model->parameters();
        QCOMPARE(parameters.size(), 1);
        QCOMPARE(parameters.at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("gain"));
        QCOMPARE(parameters.at(0).toMap().value(QStringLiteral("value")).toDouble(), 5.0);

        const QVariantList lines = v.model->consoleLines();
        QVERIFY(lines.size() >= 2);
        QCOMPARE(lines.first().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Building Untitled..."));
        QCOMPARE(lines.first().toMap().value(QStringLiteral("style")).toString(),
                 QStringLiteral("command"));
        QCOMPARE(lines.last().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Compilation finished."));
        QCOMPARE(lines.last().toMap().value(QStringLiteral("style")).toString(),
                 QStringLiteral("success"));
    }

    void failingBuildDiagnosticsAndReveal() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kFailingSource));

        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Failed);
        QVERIFY(v.model->canBuild()); // buildable again after the failure

        // Build diagnostics reached the bridge at the built revision.
        QVERIFY(v.bridge->diagnosticCount() > 0);
        bool hasCompilerDiagnostic = false;
        for (const QVariant& value : v.bridge->diagnostics()) {
            hasCompilerDiagnostic |= value.toMap().value(QStringLiteral("source")).toString()
                == QStringLiteral("compiler");
        }
        QVERIFY(hasCompilerDiagnostic);
        QVERIFY(v.bridge->isErrorLine(1));
        QVERIFY(!v.bridge->isErrorLine(0));
        const QVariantMap at = v.bridge->diagnosticAt(9); // start of the identifier
        QVERIFY(!at.value(QStringLiteral("message")).toString().isEmpty());
        QCOMPARE(at.value(QStringLiteral("severityName")).toString(), QStringLiteral("error"));

        // Console lines carry 1-based script line numbers; click-to-source
        // reveals the referenced line.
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
        QVERIFY(v.model->revealConsoleLine(found));
        QCoreApplication::processEvents();
        QCOMPARE(v.cursor(), 9);
    }

    void staleEditDuringBuild() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);

        // Success made stale by an edit: markBuildSucceeded is refused, so
        // the document stays dirty and no parameters are filled.
        QVERIFY(v.setCurrentSource(kValidSource));
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY(v.bridge->externalEdit(0, 0, QStringLiteral("// edit during build\n")));
        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(v.currentState().dirtySinceBuild);
        QVERIFY(v.model->parameters().isEmpty());
        QVERIFY(v.model->canBuild());

        // Failure made stale by an edit: its diagnostics are not applied.
        QVERIFY(v.setCurrentSource(kFailingSource));
        BuildWatcher failingWatcher;
        failingWatcher.watch(v.model.get());
        v.model->build();
        QVERIFY(v.bridge->externalEdit(0, 0, QStringLiteral("// another edit\n")));
        QVERIFY2(failingWatcher.wait(), "build did not finish");
        QCOMPARE(failingWatcher.result.status, builder::contracts::BuildStatus::Failed);
        QCOMPARE(v.bridge->diagnosticCount(), 0);
        QVERIFY(v.currentState().dirtySinceBuild);
    }

    void changedBuildEnvironmentRequiresRebuild() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kValidSource));

        BuildWatcher first;
        first.watch(v.model.get());
        v.model->build();
        QVERIFY2(first.wait(), "build did not finish");
        QCOMPARE(first.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(!v.model->canBuild());

        v.model->newScript();
        QCOMPARE(v.model->currentIndex(), 1);
        QVERIFY(v.setCurrentSource(kValidSource));
        BuildWatcher second;
        second.watch(v.model.get());
        v.model->build();
        QVERIFY2(second.wait(), "second tab build did not finish");
        QCOMPARE(second.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(!v.model->canBuild());

        v.model->setEnvironment(*environment);
        QVERIFY(!v.model->canBuild()); // reapplying the same configuration is a no-op

        const auto beforeChange = v.model->workspace().documents();
        QCOMPARE(beforeChange.size(), std::size_t{2});
        QVERIFY(!beforeChange[0].dirtySinceBuild);
        QVERIFY(!beforeChange[1].dirtySinceBuild);

        auto changed = *environment;
        changed.build.extraIncludeDirs.push_back(v.scratchParent.path().toStdString());
        QVERIFY(!(builder::script::configurationId(changed)
                  == builder::script::configurationId(*environment)));
        v.model->setEnvironment(changed);
        QVERIFY(v.currentState().dirtySinceBuild);
        QVERIFY(v.model->canBuild());
        const auto invalidated = v.model->workspace().documents();
        QVERIFY(invalidated[0].dirtySinceBuild);
        QVERIFY(invalidated[1].dirtySinceBuild);
        v.model->select(0);
        QVERIFY(v.currentState().dirtySinceBuild);
        QVERIFY(v.model->canBuild());
        BuildWatcher rebuilt;
        rebuilt.watch(v.model.get());
        v.model->build();
        QVERIFY2(rebuilt.wait(), "inactive tab did not rebuild");
        QCOMPARE(rebuilt.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(!v.model->canBuild());
    }

    void oldEnvironmentBuildDoesNotMarkCurrentConfigurationBuilt_data() {
        QTest::addColumn<bool>("restoreOriginalConfiguration");
        QTest::newRow("different-configuration") << false;
        QTest::newRow("restore-original-configuration") << true;
    }

    void oldEnvironmentBuildDoesNotMarkCurrentConfigurationBuilt() {
        QFETCH(bool, restoreOriginalConfiguration);
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kValidSource));

        auto changed = *environment;
        changed.build.extraIncludeDirs.push_back(v.scratchParent.path().toStdString());
        const auto oldId = builder::script::configurationId(*environment);
        const auto newId = builder::script::configurationId(changed);
        QVERIFY(!(oldId == newId));

        BuildWatcher oldBuild;
        oldBuild.watch(v.model.get());
        v.model->build(); // BuildClient snapshots the original configuration here.
        QVERIFY(v.model->building());
        v.model->setEnvironment(changed);
        if (restoreOriginalConfiguration) v.model->setEnvironment(*environment);
        QVERIFY2(oldBuild.wait(), "old-configuration build did not finish");
        QCOMPARE(oldBuild.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(oldBuild.result.environment == oldId);
        QVERIFY(v.currentState().dirtySinceBuild);
        QVERIFY(v.model->parameters().isEmpty());
        QVERIFY(v.model->canBuild());

        BuildWatcher newBuild;
        newBuild.watch(v.model.get());
        v.model->build();
        QVERIFY2(newBuild.wait(), "new-configuration build did not finish");
        QCOMPARE(newBuild.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(newBuild.result.environment == (restoreOriginalConfiguration ? oldId : newId));
        QVERIFY(!v.currentState().dirtySinceBuild);
        QCOMPARE(v.model->parameters().size(), 1);
    }

    void reentrantEnvironmentChangeDuringBuildCompletion_data() {
        QTest::addColumn<bool>("switchWhenParametersPresented");
        QTest::newRow("build-state-signal") << false;
        QTest::newRow("parameters-signal") << true;
    }

    void reentrantEnvironmentChangeDuringBuildCompletion() {
        QFETCH(bool, switchWhenParametersPresented);
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(std::string(kValidSource) + "#warning \"reentrant build probe\"\n"));

        auto changed = *environment;
        changed.build.extraIncludeDirs.push_back(v.scratchParent.path().toStdString());
        const auto oldId = builder::script::configurationId(*environment);
        const auto newId = builder::script::configurationId(changed);
        QVERIFY(!(oldId == newId));

        bool switched = false;
        int finishes = 0;
        const auto switchDuringDelivery = [&] {
            if (switched || v.model->building() || v.currentState().dirtySinceBuild) {
                return;
            }
            switched = true;
            v.model->setEnvironment(changed);
            if (!switchWhenParametersPresented) {
                // A host may install its own presentation for the new state.
                v.model->setParameters(builder::script::parseParameters("int hostGain = 9; // @interactive\n"));
            }
        };
        QObject::connect(v.model.get(), switchWhenParametersPresented ? &ScriptEditorModel::parametersChanged
                                                                      : &ScriptEditorModel::buildStateChanged,
                         v.model.get(), switchDuringDelivery, Qt::DirectConnection);
        QObject::connect(v.model.get(), &ScriptEditorModel::buildFinished, v.model.get(),
                         [&](const builder::contracts::BuildResult&) { ++finishes; });

        BuildWatcher oldBuild;
        oldBuild.watch(v.model.get());
        v.model->build();
        QVERIFY2(oldBuild.wait(), "original compiler did not finish");
        QVERIFY(switched);
        QCOMPARE(finishes, 1);
        QCOMPARE(oldBuild.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(oldBuild.result.environment == oldId);
        QVERIFY(!oldBuild.result.diagnostics.empty()); // a real warning also reached the host
        QVERIFY(v.currentState().dirtySinceBuild && v.model->canBuild());
        QCOMPARE(v.model->parameters().size(), 1);
        QCOMPARE(v.model->parameters().first().toMap().value(QStringLiteral("name")).toString(),
                 switchWhenParametersPresented ? QStringLiteral("gain") : QStringLiteral("hostGain"));
        QCOMPARE(v.bridge->diagnosticCount(), 0);
        bool retainedSummary = false;
        for (const auto& line : v.model->consoleLines()) {
            retainedSummary |= line.toMap().value(QStringLiteral("text")).toString()
                == QStringLiteral("Compilation finished.");
        }
        QVERIFY(retainedSummary);

        BuildWatcher newBuild;
        newBuild.watch(v.model.get());
        v.model->build();
        QVERIFY2(newBuild.wait(), "current compiler did not finish");
        QCOMPARE(finishes, 2);
        QCOMPARE(newBuild.result.status, builder::contracts::BuildStatus::Succeeded);
        QVERIFY(newBuild.result.environment == newId);
        QVERIFY(!v.currentState().dirtySinceBuild);
        QCOMPARE(v.model->parameters().size(), 1);
        QCOMPARE(v.model->parameters().first().toMap().value(QStringLiteral("name")).toString(), QStringLiteral("gain"));
        QVERIFY(v.bridge->diagnosticCount() > 0);
    }

    void completionNotificationsDoNotAdmitAnotherBuild() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kFailingSource));

        bool observed = false;
        bool allowedDuringCompletion = false;
        bool startedDuringCompletion = false;
        QObject::connect(v.model->console(), &QAbstractItemModel::rowsInserted,
                         v.model.get(), [&] {
            const auto lines = v.model->consoleLines();
            if (observed || lines.isEmpty()
                || lines.last().toMap().value(QStringLiteral("text")).toString()
                    != QStringLiteral("Compilation failed.")) {
                return;
            }
            observed = true;
            allowedDuringCompletion = v.model->canBuild();
            v.model->build();
            startedDuringCompletion = v.model->building();
        });

        BuildWatcher failed;
        failed.watch(v.model.get());
        v.model->build();
        QVERIFY(failed.wait());
        QCOMPARE(failed.result.status, builder::contracts::BuildStatus::Failed);
        QVERIFY(observed);
        QVERIFY(!startedDuringCompletion);
        QVERIFY(!allowedDuringCompletion);
        QVERIFY(v.model->canBuild());
        QVERIFY(v.bridge->diagnosticCount() > 0);

        QVERIFY(v.setCurrentSource(kValidSource));
        BuildWatcher retry;
        retry.watch(v.model.get());
        v.model->build();
        QVERIFY(retry.wait());
        QCOMPARE(retry.result.status, builder::contracts::BuildStatus::Succeeded);
        QCOMPARE(v.bridge->diagnosticCount(), 0);
    }

    void cancelYieldsCancelled() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kHeavySource));

        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY(v.model->building());
        v.model->cancelBuild();
        QVERIFY2(watcher.wait(), "cancelled build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Cancelled);
        QVERIFY(!v.model->building());

        bool sawCancelledLine = false;
        for (const QVariant& value : v.model->consoleLines()) {
            const QVariantMap line = value.toMap();
            sawCancelledLine |= line.value(QStringLiteral("text")).toString()
                    == QStringLiteral("Build cancelled.")
                && line.value(QStringLiteral("style")).toString() == QStringLiteral("warning");
        }
        QVERIFY(sawCancelledLine);
    }

    void destroyMidBuildReturnsPromptly() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kHeavySource));

        bool delivered = false;
        QObject::connect(v.model.get(), &ScriptEditorModel::buildFinished, v.model.get(),
                         [&delivered](const builder::contracts::BuildResult&) { delivered = true; });
        v.model->build();
        QVERIFY(v.model->building());
        // Destruction cancels and retires the worker without waiting for the
        // compile; reaching the next line is the promptness check.
        v.model.reset();
        QCoreApplication::processEvents();
        QTest::qWait(2000); // the cancelled worker finishes meanwhile
        QVERIFY(!delivered); // nothing is delivered after destruction
        QVERIFY(!v.bridge->hasAttachedDocument()); // the bridge was detached
    }

    void startRefusedWhileBuildingOrWithoutEnvironment() {
        auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto makeRequest = [&dir](std::uint64_t id, const char* source) {
            builder::script::ScriptBuildRequest request;
            request.id = builder::contracts::BuildId{id};
            request.document = builder::contracts::DocumentVersion{builder::contracts::DocumentId{9}, 1};
            request.source = source;
            request.scratchDir = (dir.path() + QStringLiteral("/build") + QString::number(id)).toStdString();
            return request;
        };

        BuildClient client;
        bool finishedOnce = false;
        int finishCount = 0;
        QObject::connect(&client, &BuildClient::finished, &client,
                         [&finishedOnce, &finishCount](const builder::contracts::BuildResult&) {
                             finishedOnce = true;
                             ++finishCount;
                         });
        QVERIFY(!client.start(makeRequest(101, kValidSource))); // no environment yet
        QVERIFY(!client.building());
        client.setEnvironment(*environment);
        QVERIFY(client.start(makeRequest(102, kHeavySource)));
        QVERIFY(client.building());
        QVERIFY(client.activeBuild().has_value());
        QVERIFY(!client.start(makeRequest(103, kValidSource))); // already building
        client.cancel();
        QElapsedTimer timer;
        timer.start();
        while (!finishedOnce && timer.elapsed() < 120000) {
            QCoreApplication::processEvents();
            QTest::qWait(20);
        }
        QVERIFY(finishedOnce);
        QCOMPARE(finishCount, 1); // exactly once for the started build
        QVERIFY(!client.building());
        QVERIFY(!client.activeBuild().has_value());

        // A fresh build starts again after the previous one finished.
        finishedOnce = false;
        QVERIFY(client.start(makeRequest(104, kValidSource)));
        timer.restart();
        while (!finishedOnce && timer.elapsed() < 120000) {
            QCoreApplication::processEvents();
            QTest::qWait(20);
        }
        QVERIFY(finishedOnce);
        QCOMPARE(finishCount, 2);

        // The model refuses to build without an environment.
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        QVERIFY(!v.model->environmentAvailable());
        QVERIFY(!v.model->canBuild());
        v.model->build();
        QCoreApplication::processEvents();
        QVERIFY(v.model->consoleLines().isEmpty());
        QVERIFY(!v.model->building());
    }

    void saveDuringBuild_data() {
        QTest::addColumn<bool>("editBeforeSave");
        QTest::newRow("save-exact-source") << false;
        QTest::newRow("edit-then-save") << true;
    }

    void saveDuringBuild() {
        QFETCH(bool, editBeforeSave);
        const auto environment = detectEnvironment();
        if (!environment) {
            QSKIP("no usable compiler toolchain detected");
        }
        ModelView v;
        QVERIFY2(v.load(), "Builder.Editor view failed to load");
        v.useEnvironment(*environment);
        QVERIFY(v.setCurrentSource(kValidSource));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const auto id = v.model->workspace().currentId();
        const auto before = v.currentState();
        const auto version = v.model->workspace().document(id)->version();
        BuildWatcher watcher;
        watcher.watch(v.model.get());
        v.model->build();
        QVERIFY(v.model->building());
        if (editBeforeSave) {
            QVERIFY(v.bridge->externalEdit(0, 0, QStringLiteral("// edit while compiling\n")));
        }
        // Model entry used by the Save button; Save itself updates the store version.
        const auto saved = v.model->saveCurrent(directory.filePath(QStringLiteral("build.pgscript")));
        QVERIFY2(saved.value(QStringLiteral("ok")).toBool(),
                 qPrintable(saved.value(QStringLiteral("message")).toString()));
        QVERIFY(v.model->building());
        QVERIFY(!v.currentState().modified);
        QCOMPARE(v.currentState().revision, before.revision + (editBeforeSave ? 2U : 1U));
        QCOMPARE(v.model->workspace().document(id)->version() == version, !editBeforeSave);

        QVERIFY2(watcher.wait(), "build did not finish");
        QCOMPARE(watcher.result.status, builder::contracts::BuildStatus::Succeeded);
        QCOMPARE(v.currentState().dirtySinceBuild, editBeforeSave);
        QCOMPARE(v.model->canBuild(), editBeforeSave);
        const auto parameters = v.model->parameters();
        QCOMPARE(parameters.size(), editBeforeSave ? 0 : 1);
        if (!editBeforeSave) {
            QCOMPARE(parameters.first().toMap().value(QStringLiteral("name")).toString(), QStringLiteral("gain"));
        }
    }

};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    BuildClientTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "build_client_tests.moc"
