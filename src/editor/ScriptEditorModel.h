#pragma once

#include "ScriptConsoleModel.h"
#include "builder/contracts/build.hpp"
#include "builder/script/build.hpp"
#include "builder/script/host_profile.hpp"
#include "builder/script/language.hpp"
#include "builder/script/workspace.hpp"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class BuildClient;
class CodeDocumentBridge;

// Script editor state for ScriptEditorView (Minu-Park/Playground#1053 P4c2):
// the script workspace, the build and the console, presented to QML.
// Port of the Playground ScriptEditorWidget/ScriptController authoring
// paths (42edb722); execution (Load/Unload, Limits, runtime parameters)
// stays with the host in Stage 1 and is surfaced as request signals.
//
// Ownership: the model owns one builder::script::ScriptWorkspace (the
// document and text authority) and one BuildClient. The QML view sets
// `bridge`; the model attaches the workspace's current document to it, so
// the editor edits the workspace documents directly and every bridge edit
// reaches ScriptWorkspace::documentEdited. Host code reaches the same
// documents through workspace() (for example replaceText from an API or
// agent); the model owns the workspace's change handler, re-syncs the
// bridge from it (CodeDocumentBridge::syncAttachedDocument, no work when
// the projected revision is current) and re-emits it as documentsChanged.
//
// Lifetime: the bridge never sees a destroyed document. The workspace keeps
// a removed document alive until its change handler has returned; the
// handler attaches the document that is current now and forgets the removed
// one. So the model and host code may remove any document.
//
// GUI thread only. The first untitled document holds
// script::document::defaultTemplate(hostProfile()) and is created on first
// access (or in setBridge), so the host can install its profile first.
class ScriptEditorModel : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(CodeDocumentBridge* bridge READ bridge WRITE setBridge NOTIFY bridgeChanged)
    // [{id, title, modified, filePath}] in tab order; documentsChanged is
    // emitted only when this list, currentIndex, canRemove or saveStatus
    // changes (not on every keystroke). title: the file's
    // display base name, else "Untitled" (first) / "Untitled N" (N = index
    // + 1); modified adds no marker (the view decorates).
    Q_PROPERTY(QVariantList documents READ documents NOTIFY documentsChanged)
    Q_PROPERTY(int currentIndex READ currentIndex NOTIFY documentsChanged)
    Q_PROPERTY(bool canRemove READ canRemove NOTIFY documentsChanged)
    // "Modified" when the current text differs from its save baseline,
    // else "Saved" for a document with a file path, else "".
    Q_PROPERTY(QString saveStatus READ saveStatus NOTIFY documentsChanged)
    Q_PROPERTY(bool building READ building NOTIFY buildStateChanged)
    // The current document is dirty since its last successful build, no
    // build is running or applying its result, and an environment is set.
    Q_PROPERTY(bool canBuild READ canBuild NOTIFY buildStateChanged)
    Q_PROPERTY(bool environmentAvailable READ environmentAvailable NOTIFY buildStateChanged)
    // Host-owned execution state (Stage 1: the host sets it).
    Q_PROPERTY(bool loaded READ loaded WRITE setLoaded NOTIFY loadedChanged)
    // Parameters of the current document's last successful build:
    // [{name, displayName, isBool, minimum, maximum, decimals, value}];
    // empty before one. Values start at the defaults; setParameterValue
    // changes them.
    Q_PROPERTY(QVariantList parameters READ parameters NOTIFY parametersChanged)
    // Console lines oldest first, at most kConsoleLimit (oldest dropped);
    // see ScriptConsoleModel for the roles.
    Q_PROPERTY(ScriptConsoleModel* console READ console CONSTANT)

public:
    static constexpr int kConsoleLimit = 2000;

    explicit ScriptEditorModel(QObject* parent = nullptr);
    ~ScriptEditorModel() override;

    CodeDocumentBridge* bridge() const { return bridge_.data(); }
    // Detaches from the previous bridge and attaches the current document
    // to the new one.
    void setBridge(CodeDocumentBridge* bridge);

    // Host C++ API ----------------------------------------------------------
    // The host profile used for templates, completion and help. Call before
    // the first document is created; later calls update future templates and
    // the attached bridge's catalog/help/dialect.
    void setHostProfile(builder::script::HostProfile profile);
    const builder::script::HostProfile& hostProfile() const { return hostProfile_; }
    builder::script::ScriptWorkspace& workspace();
    BuildClient& buildClient() { return *buildClient_; }
    // Build environment (nullopt: none detected).
    void setEnvironment(std::optional<builder::script::ScriptEnvironment> environment);
    // Root of per-build scratch directories (<root>/<build id>); defaults
    // to a directory under the system temporary directory.
    void setScratchRoot(std::string root);
    // Where the compiled host sources are kept for later builds
    // (ScriptBuildRequest::reuseDir). Defaults to <scratch root>/host, which
    // only the builds of this model use. A host that opens several models, or
    // that wants a fast first build after a restart, gives a lasting directory.
    void setHostObjectDirectory(std::string directory);
    // Host admission for editor builds, consulted by build() after its
    // canBuild check and before any build state is read or any side effect
    // (no BuildClient start, no scratch directory, no build id). It returns
    // an empty string to admit, or a refusal message, which is appended to
    // the console as an error. While it runs, build() requests are ignored;
    // after it admits, build() rechecks canBuild and reads the current
    // document afresh, so changes made during the callback are honored.
    // A callback that throws refuses the build (the error text is the
    // console line) without blocking later builds, and the model may be
    // destroyed while the callback runs. Unset admits every build.
    using BuildAdmission = std::function<std::string()>;
    void setBuildAdmission(BuildAdmission admission);

    QVariantList documents() const;
    int currentIndex() const;
    bool canRemove() const;
    QString saveStatus() const;
    bool building() const;
    bool canBuild() const;
    bool environmentAvailable() const;
    bool loaded() const { return loaded_; }
    void setLoaded(bool loaded);
    QVariantList parameters() const { return parameters_; }
    ScriptConsoleModel* console() const { return console_; }
    // Snapshot [{text, style, line}] of the console (host and tests).
    QVariantList consoleLines() const;

    // QML commands ----------------------------------------------------------
    // Adds a document with script::document::newScriptTemplate() and selects it.
    Q_INVOKABLE void newScript();
    Q_INVOKABLE void select(int index);
    // Removes the current document (refused for the final one).
    Q_INVOKABLE void removeCurrent();
    // Imports a file; {ok, message}. Paths come from host dialogs.
    // Selects the existing editor document for the same canonical file;
    // imports a new document only when it is not already open here.
    Q_INVOKABLE QVariantMap openFile(const QString& path);
    // Saves the current document to its path (`path` empty) or to `path`
    // (default extension ensured), overwriting; {ok, message}. An untitled
    // document with an empty `path` emits saveAsRequested() instead and
    // returns {ok: false, message: ""}.
    Q_INVOKABLE QVariantMap saveCurrent(const QString& path = QString());
    // Builds the current document at its current revision (see build flow
    // below). No-op unless canBuild.
    Q_INVOKABLE void build();
    Q_INVOKABLE void cancelBuild();
    // Click-to-source: when console line `index` references a script line
    // of the build's document and that document still exists, selects it
    // and reveals the line (CodeDocumentBridge::revealLine). Returns
    // whether a line was revealed.
    Q_INVOKABLE bool revealConsoleLine(int index);
    Q_INVOKABLE void clearConsole();
    // Changes a parameter's presented value (clamped to its range, bools
    // to 0/1) and emits parameterValueRequested; the host applies it to
    // the runtime in Stage 2.
    Q_INVOKABLE void setParameterValue(int index, double value);
    // Host presentation of a parameter set the host owns, for example the
    // parameters of the build it installed through another path (an API
    // build) or values it changed itself. Replaces `parameters` with
    // `definitions`, each value taken from `values` at the same index when
    // `values` has one entry per definition (clamped like setParameterValue)
    // and from the definition's default otherwise. Emits parametersChanged
    // only, never parameterValueRequested. A later successful build of the
    // current document or a document switch replaces the set again.
    void setParameters(const std::vector<builder::script::Parameter>& definitions,
                       const std::vector<double>& values = {});
    // Host requests (dialogs and execution belong to the host).
    Q_INVOKABLE void requestOpen() { emit openRequested(); }
    Q_INVOKABLE void requestLoadToggle() { emit loadToggleRequested(!loaded_); }
    Q_INVOKABLE void requestLimits() { emit limitsRequested(); }

    // Build flow: build() captures {current id, native DocumentVersion,
    // store revision}, clears that document's build diagnostics, appends
    // the "command" line "Building <title>...", and starts BuildClient
    // with a fresh BuildId and <scratch root>/<build id>. On finished:
    // - console: the mapped log lines (style by severity), then
    //   "Compilation finished." (success) or the failure reason (error);
    //   a Cancelled build logs "Build cancelled." (warning).
    // - Succeeded: markBuildSucceeded(id, captured store revision) (the
    //   workspace refuses a stale revision; a save of the same native
    //   revision may advance it); parameters from the built source when
    //   the document is current.
    // - Failed/TimedOut/ToolchainUnavailable: requireBuild(id).
    // - diagnostics: bridge->applyBuildDiagnostics for the built document
    //   at the built native revision (ignored there when stale).
    // - buildFinished(result) is emitted last.
    // A document removed meanwhile only gets the console lines.

signals:
    void bridgeChanged();
    void documentsChanged();
    void buildStateChanged();
    void loadedChanged();
    void parametersChanged();
    void buildFinished(const builder::contracts::BuildResult& result);
    void openRequested();
    void saveAsRequested(const QString& suggestedName);
    void loadToggleRequested(bool load);
    void limitsRequested();
    void parameterValueRequested(int index, double value);

private:
    struct PendingBuild {
        builder::contracts::BuildId id;
        std::string documentId;
        builder::contracts::DocumentVersion version;
        std::uint64_t storeRevision = 0;
        std::uint64_t environmentGeneration = 0;
        std::string source;
    };

    void attachCurrent();
    void onWorkspaceChanged();
    void onBridgeEdited();
    void onBuildFinished(const builder::contracts::BuildResult& result);
    void appendConsole(QString text, QString style, int line = 0, std::string documentId = {});
    void publishDocumentsIfChanged();
    void forgetRemovedDocuments();

    void ensureInitialDocument() const;
    mutable builder::script::ScriptWorkspace workspace_;
    builder::script::HostProfile hostProfile_;
    bool hostProfileSet_ = false;
    mutable bool initialDocumentCreated_ = false;
    mutable bool creatingInitialDocument_ = false;
    BuildClient* buildClient_ = nullptr;  // child QObject
    QPointer<CodeDocumentBridge> bridge_;
    QMetaObject::Connection bridgeEditedConnection_;
    std::string attachedId_;
    std::optional<PendingBuild> pending_;
    std::uint64_t environmentGeneration_ = 0;
    std::string scratchRoot_;
    std::string hostObjectDirectory_;
    BuildAdmission buildAdmission_;
    bool admitting_ = false;
    bool completingBuild_ = false;
    std::uint64_t nextBuildId_ = 1;
    bool loaded_ = false;
    QVariantList parameters_;
    ScriptConsoleModel* console_ = nullptr;  // child QObject
    // Last published documents projection, for change detection.
    QVariantList publishedDocuments_;
    // Documents the bridge may keep state for; removed ones are forgotten.
    std::vector<builder::engine::DocumentId> knownDocuments_;
    int publishedIndex_ = -1;
    QString publishedSaveStatus_;
};
