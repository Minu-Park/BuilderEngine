#include "ScriptEditorModel.h"

#include "BuildClient.h"
#include "CodeDocumentBridge.h"

#include "builder/script/language.hpp"

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QScopeGuard>
#include <QUuid>

#include <algorithm>
#include <exception>
#include <cctype>
#include <sstream>
#include <utility>

namespace {

std::optional<builder::contracts::EnvironmentId> buildConfiguration(
    const std::optional<builder::script::ScriptEnvironment>& environment) {
    if (!environment) {
        return std::nullopt;
    }
    return builder::script::configurationId(*environment);
}

// A removed target can still belong to an open buffer. Canonical paths match
// aliases of existing files; otherwise compare the cleaned absolute spelling.
QString fileIdentity(const QString& path) {
    QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
}

QString titleFor(const builder::script::DocumentState& state, int index) {
    if (!state.filePath.empty()) {
        return QString::fromUtf8(builder::script::document::displayBaseName(state.filePath));
    }
    if (index == 0) {
        return QStringLiteral("Untitled");
    }
    return QStringLiteral("Untitled %1").arg(index + 1);
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}

// Console style of one mapped compiler log line, by its severity marker
// (clang ": error:"/": warning:", MSVC " error C2065:").
QString logLineStyle(const std::string& line) {
    std::string lower;
    lower.reserve(line.size());
    for (const unsigned char ch : line) {
        lower.push_back(static_cast<char>(std::tolower(ch)));
    }
    if (lower.find(": error:") != std::string::npos || lower.find(" error c") != std::string::npos) {
        return QStringLiteral("error");
    }
    if (lower.find(": warning:") != std::string::npos || lower.find(" warning c") != std::string::npos) {
        return QStringLiteral("warning");
    }
    return QStringLiteral("normal");
}

} // namespace

ScriptEditorModel::ScriptEditorModel(QObject* parent)
    : QObject(parent)
    , buildClient_(new BuildClient(this))
    , console_(new ScriptConsoleModel(kConsoleLimit, this)) {
    connect(buildClient_, &BuildClient::finished, this, &ScriptEditorModel::onBuildFinished);
    workspace_.setChangeHandler([this] { onWorkspaceChanged(); });
    scratchRoot_ =
        (QDir::tempPath() + QStringLiteral("/builder-engine-script-")
         + QUuid::createUuid().toString(QUuid::WithoutBraces))
            .toStdString();
}

ScriptEditorModel::~ScriptEditorModel() {
    // The bridge must never keep pointing at a workspace document that is
    // about to be destroyed with the workspace.
    disconnect(bridgeEditedConnection_);
    if (bridge_) {
        bridge_->detachDocument();
    }
}

void ScriptEditorModel::setHostProfile(builder::script::HostProfile profile) {
    hostProfile_ = std::move(profile);
    hostProfileSet_ = true;
    if (bridge_) {
        bridge_->setHostProfile(hostProfile_);
    }
}

void ScriptEditorModel::ensureInitialDocument() const {
    if (initialDocumentCreated_ || creatingInitialDocument_) {
        return;
    }
    creatingInitialDocument_ = true;
    workspace_.create(builder::script::document::defaultTemplate(hostProfile_));
    creatingInitialDocument_ = false;
    initialDocumentCreated_ = true;
}

builder::script::ScriptWorkspace& ScriptEditorModel::workspace() {
    ensureInitialDocument();
    return workspace_;
}

void ScriptEditorModel::setBridge(CodeDocumentBridge* bridge) {
    if (bridge_.data() == bridge) {
        return;
    }
    disconnect(bridgeEditedConnection_);
    bridgeEditedConnection_ = QMetaObject::Connection();
    if (bridge_) {
        bridge_->detachDocument();
    }
    bridge_ = bridge;
    if (bridge_) {
        if (hostProfileSet_) {
            bridge_->setHostProfile(hostProfile_);
        }
        bridgeEditedConnection_ =
            connect(bridge_, &CodeDocumentBridge::coreEdited, this, &ScriptEditorModel::onBridgeEdited);
        ensureInitialDocument();
        attachCurrent();
    }
    emit bridgeChanged();
}

void ScriptEditorModel::setEnvironment(std::optional<builder::script::ScriptEnvironment> environment) {
    ensureInitialDocument();
    const bool configurationChanged =
        !(buildConfiguration(buildClient_->environment()) == buildConfiguration(environment));
    if (configurationChanged) ++environmentGeneration_;
    buildClient_->setEnvironment(std::move(environment));
    if (configurationChanged && workspace_.requireBuildForAll()) {
        // The workspace's single change notification also publishes buildStateChanged.
        return;
    }
    emit buildStateChanged();
}

void ScriptEditorModel::setScratchRoot(std::string root) { scratchRoot_ = std::move(root); }

void ScriptEditorModel::setHostObjectDirectory(std::string directory) { hostObjectDirectory_ = std::move(directory); }

QVariantList ScriptEditorModel::documents() const {
    ensureInitialDocument();
    const std::vector<builder::script::DocumentState> states = workspace_.documents();
    QVariantList result;
    result.reserve(static_cast<qsizetype>(states.size()));
    for (size_t i = 0; i < states.size(); ++i) {
        const auto& state = states[i];
        result.push_back(QVariantMap{{QStringLiteral("id"), QString::fromUtf8(state.id)},
                                     {QStringLiteral("title"), titleFor(state, static_cast<int>(i))},
                                     {QStringLiteral("modified"), state.modified},
                                     {QStringLiteral("filePath"), QString::fromUtf8(state.filePath)}});
    }
    return result;
}

int ScriptEditorModel::currentIndex() const {
    ensureInitialDocument();
    return workspace_.currentIndex();
}

bool ScriptEditorModel::canRemove() const {
    ensureInitialDocument();
    return workspace_.documents().size() > 1;
}

QString ScriptEditorModel::saveStatus() const {
    ensureInitialDocument();
    const std::string current = workspace_.currentId();
    if (current.empty()) {
        return QString();
    }
    const auto state = workspace_.describe(current);
    if (state.isErr()) {
        return QString();
    }
    if (state.value().modified) {
        return QStringLiteral("Modified");
    }
    if (!state.value().filePath.empty()) {
        return QStringLiteral("Saved");
    }
    return QString();
}

bool ScriptEditorModel::building() const { return buildClient_->building(); }

bool ScriptEditorModel::canBuild() const {
    ensureInitialDocument();
    if (completingBuild_ || building() || !environmentAvailable()) {
        return false;
    }
    const std::string current = workspace_.currentId();
    if (current.empty()) {
        return false;
    }
    const auto state = workspace_.describe(current);
    return state.isOk() && state.value().dirtySinceBuild;
}

bool ScriptEditorModel::environmentAvailable() const { return buildClient_->environment().has_value(); }

void ScriptEditorModel::setLoaded(bool loaded) {
    if (loaded_ == loaded) {
        return;
    }
    loaded_ = loaded;
    emit loadedChanged();
}

QVariantList ScriptEditorModel::consoleLines() const {
    QVariantList result;
    result.reserve(console_->count());
    for (int row = 0; row < console_->count(); ++row) {
        const ScriptConsoleModel::Line* line = console_->at(row);
        result.push_back(QVariantMap{{QStringLiteral("text"), line->text},
                                     {QStringLiteral("style"), line->style},
                                     {QStringLiteral("line"), line->line}});
    }
    return result;
}

void ScriptEditorModel::newScript() {
    ensureInitialDocument();
    workspace_.create(builder::script::document::newScriptTemplate(hostProfile_));
}

void ScriptEditorModel::select(int index) {
    ensureInitialDocument();
    const std::vector<builder::script::DocumentState> states = workspace_.documents();
    if (index < 0 || index >= static_cast<int>(states.size())) {
        return;
    }
    workspace_.select(states[static_cast<size_t>(index)].id);
}

void ScriptEditorModel::removeCurrent() {
    ensureInitialDocument();
    if (!canRemove()) {
        return;
    }
    workspace_.remove(workspace_.currentId());
}

QVariantMap ScriptEditorModel::openFile(const QString& path) {
    ensureInitialDocument();
    // Interactive Open reselects a live editor buffer, not a new import.
    // Use the canonical name only to match an existing file; keep the
    // workspace's original path and its normal read errors for new files.
    const QString canonical = QFileInfo(path).canonicalFilePath();
    if (!canonical.isEmpty()) {
        for (const auto& state : workspace_.documents()) {
            if (!state.filePath.empty()
                && QFileInfo(QString::fromUtf8(state.filePath)).canonicalFilePath() == canonical) {
                if (workspace_.select(state.id).isOk()) {
                    return {{QStringLiteral("ok"), true}, {QStringLiteral("message"), QString()}};
                }
                break;
            }
        }
    }
    const auto imported = workspace_.importFile(path.toStdString());
    if (imported.isErr()) {
        return QVariantMap{{QStringLiteral("ok"), false},
                           {QStringLiteral("message"), QString::fromUtf8(imported.error().message)}};
    }
    return QVariantMap{{QStringLiteral("ok"), true}, {QStringLiteral("message"), QString()}};
}

QVariantMap ScriptEditorModel::saveCurrent(const QString& path) {
    ensureInitialDocument();
    const std::string current = workspace_.currentId();
    if (current.empty()) {
        return QVariantMap{{QStringLiteral("ok"), false},
                           {QStringLiteral("message"),
                            QStringLiteral("The script document no longer exists.")}};
    }
    std::string target;
    if (path.isEmpty()) {
        const auto state = workspace_.describe(current);
        if (state.isErr()) {
            return QVariantMap{{QStringLiteral("ok"), false},
                               {QStringLiteral("message"),
                                QStringLiteral("The script document no longer exists.")}};
        }
        const std::string filePath = state.value().filePath;
        if (filePath.empty()) {
            QString suggested = titleFor(state.value(), workspace_.currentIndex());
            suggested = QString::fromUtf8(
                builder::script::document::ensureDefaultExtension(suggested.toStdString()));
            emit saveAsRequested(suggested);
            return QVariantMap{{QStringLiteral("ok"), false}, {QStringLiteral("message"), QString()}};
        }
        target = filePath;
    } else {
        target = builder::script::document::ensureDefaultExtension(path.toStdString());
    }
    // The interactive editor owns one live buffer per file. Save As must not
    // bind another buffer to that file or overwrite it behind unsaved edits.
    const QString targetIdentity = fileIdentity(QString::fromUtf8(target));
    for (const auto& state : workspace_.documents()) {
        if (state.id != current && !state.filePath.empty()
            && fileIdentity(QString::fromUtf8(state.filePath)) == targetIdentity) {
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("message"),
                     QStringLiteral("This script is already open in another document.")}};
        }
    }
    const auto savingBuild = pending_ && pending_->documentId == current
        ? std::optional{pending_->id} : std::nullopt;
    const auto saved = workspace_.save(current, target, true);
    if (saved.isErr()) {
        return QVariantMap{{QStringLiteral("ok"), false},
                           {QStringLiteral("message"), QString::fromUtf8(saved.error().message)}};
    }
    // Saving advances the store revision without changing the compiled source.
    // Accept only this save's single advance, for the same still-pending build.
    if (savingBuild && pending_ && *savingBuild == pending_->id
        && saved.value().revision == pending_->storeRevision + 1U) {
        if (const auto* native = workspace_.document(current);
            native && native->version() == pending_->version) {
            pending_->storeRevision = saved.value().revision;
        }
    }
    return QVariantMap{{QStringLiteral("ok"), true}, {QStringLiteral("message"), QString()}};
}

void ScriptEditorModel::build() {
    ensureInitialDocument();
    if (!canBuild() || admitting_) {
        return;
    }
    // Hold admission across synchronous diagnostics, console and client
    // notifications, not just the optional host callback. A nested build
    // must not overwrite the pending request or consume its build ID.
    const QPointer<ScriptEditorModel> alive(this);
    admitting_ = true;
    auto releaseAdmission = qScopeGuard([alive] {
        if (alive) {
            alive->admitting_ = false;
        }
    });
    if (buildAdmission_) {
        // The host decides before any build state is read or taken. A build
        // requested from inside the callback (e.g. under a modal prompt) is
        // ignored, and everything below is read only after it returns, so
        // a document or environment change made meanwhile is honored.
        // Invoke a copy (the callback may replace or clear the hook), treat
        // a throwing callback as a refusal so Build never stays locked, and
        // touch nothing if the model was destroyed while it ran (e.g. the
        // editor closed under a modal prompt).
        const BuildAdmission admission = buildAdmission_;
        std::string refusal;
        try {
            refusal = admission();
        } catch (const std::exception& error) {
            refusal = std::string("Build admission failed: ") + error.what();
        } catch (...) {
            refusal = "Build admission failed.";
        }
        if (!alive) {
            return;
        }
        if (!refusal.empty()) {
            appendConsole(QString::fromStdString(refusal), QStringLiteral("error"), 0, workspace_.currentId());
            return;
        }
        if (!canBuild()) {
            return;
        }
    }
    const std::string current = workspace_.currentId();
    builder::engine::Document* native = workspace_.document(current);
    if (native == nullptr) {
        return;
    }
    const auto described = workspace_.describe(current);
    if (described.isErr()) {
        return;
    }
    PendingBuild pending;
    pending.id = builder::contracts::BuildId{nextBuildId_};
    pending.documentId = current;
    pending.version = native->version();
    pending.storeRevision = described.value().revision;
    pending.source = std::string(native->textView());

    const QVariantList docs = documents();
    const int index = currentIndex();
    const QString title =
        index >= 0 && index < docs.size() ? docs.at(index).toMap().value(QStringLiteral("title")).toString()
                                          : QStringLiteral("Untitled");
    if (bridge_) {
        bridge_->clearBuildDiagnostics(native->id());
    }
    if (!alive || !workspace_.document(current)) {
        return;
    }
    appendConsole(QStringLiteral("Building %1...").arg(title), QStringLiteral("command"), 0, current);
    // A notification may change selection or close the sampled document.
    // Continue for the original document only if it still exists.
    if (!alive || !workspace_.document(current)) {
        return;
    }

    builder::script::ScriptBuildRequest request;
    request.id = pending.id;
    request.document = pending.version;
    request.source = pending.source;
    request.scratchDir = scratchRoot_ + "/" + std::to_string(pending.id.value);
    request.reuseDir = hostObjectDirectory_.empty() ? scratchRoot_ + "/host" : hostObjectDirectory_;

    pending.environmentGeneration = environmentGeneration_;
    pending_ = pending;
    const bool started = buildClient_->start(std::move(request));
    if (!alive) {
        return;
    }
    if (!started) {
        pending_.reset();
        appendConsole(QStringLiteral("Build could not be started."), QStringLiteral("error"), 0, current);
        if (!alive) {
            return;
        }
    } else {
        ++nextBuildId_;
    }
    admitting_ = false;
    releaseAdmission.dismiss();
    emit buildStateChanged();
}

void ScriptEditorModel::setBuildAdmission(BuildAdmission admission) { buildAdmission_ = std::move(admission); }

void ScriptEditorModel::cancelBuild() { buildClient_->cancel(); }

bool ScriptEditorModel::revealConsoleLine(int index) {
    ensureInitialDocument();
    const ScriptConsoleModel::Line* line = console_->at(index);
    if (!line || line->line <= 0 || line->documentId.empty()) {
        return false;
    }
    const std::string documentId = line->documentId;
    const int scriptLine = line->line;
    if (workspace_.describe(documentId).isErr()) {
        return false;
    }
    if (workspace_.currentId() != documentId) {
        workspace_.select(documentId);
    }
    if (!bridge_) {
        return false;
    }
    bridge_->revealLine(scriptLine - 1);
    return true;
}

void ScriptEditorModel::clearConsole() { console_->clear(); }

void ScriptEditorModel::setParameterValue(int index, double value) {
    if (index < 0 || index >= parameters_.size()) {
        return;
    }
    QVariantMap entry = parameters_.at(index).toMap();
    double clamped = 0.0;
    if (entry.value(QStringLiteral("isBool")).toBool()) {
        clamped = value >= 0.5 ? 1.0 : 0.0;
    } else {
        clamped = std::clamp(value, entry.value(QStringLiteral("minimum")).toDouble(),
                             entry.value(QStringLiteral("maximum")).toDouble());
    }
    entry.insert(QStringLiteral("value"), clamped);
    parameters_[index] = entry;
    emit parametersChanged();
    emit parameterValueRequested(index, clamped);
}

void ScriptEditorModel::setParameters(const std::vector<builder::script::Parameter>& definitions,
                                      const std::vector<double>& values) {
    const bool useValues = values.size() == definitions.size();
    QVariantList params;
    params.reserve(int(definitions.size()));
    for (std::size_t i = 0; i < definitions.size(); ++i) {
        const builder::script::Parameter& parameter = definitions[i];
        // Host definitions need not come from the parser, which orders the
        // range; order it here so later user edits clamp over a valid range.
        const auto [minimum, maximum] = std::minmax(parameter.minValue, parameter.maxValue);
        double value = useValues ? values[i] : parameter.defaultValue;
        if (parameter.isBool) {
            value = value >= 0.5 ? 1.0 : 0.0;
        } else {
            value = std::clamp(value, minimum, maximum);
        }
        params.push_back(QVariantMap{
            {QStringLiteral("name"), QString::fromUtf8(parameter.varName)},
            {QStringLiteral("displayName"), QString::fromUtf8(parameter.displayName)},
            {QStringLiteral("isBool"), parameter.isBool},
            {QStringLiteral("minimum"), minimum},
            {QStringLiteral("maximum"), maximum},
            {QStringLiteral("decimals"), parameter.decimals},
            {QStringLiteral("value"), value}});
    }
    parameters_ = std::move(params);
    emit parametersChanged();
}

void ScriptEditorModel::attachCurrent() {
    ensureInitialDocument();
    const std::string current = workspace_.currentId();
    const bool changed = current != attachedId_;
    attachedId_ = current;
    if (changed && !parameters_.isEmpty()) {
        parameters_.clear();
        emit parametersChanged();
    }
    if (!bridge_) {
        return;
    }
    if (current.empty()) {
        bridge_->detachDocument();
        return;
    }
    if (builder::engine::Document* native = workspace_.document(current)) {
        bridge_->attachDocument(native);
    }
}

void ScriptEditorModel::onWorkspaceChanged() {
    if (creatingInitialDocument_) {
        return;
    }
    ensureInitialDocument();
    const std::string current = workspace_.currentId();
    if (current != attachedId_) {
        attachCurrent();
    } else if (bridge_) {
        bridge_->syncAttachedDocument();
    }
    publishDocumentsIfChanged();
    emit buildStateChanged();
}

void ScriptEditorModel::publishDocumentsIfChanged() {
    QVariantList projection = documents();
    const int index = currentIndex();
    const QString status = saveStatus();
    if (projection == publishedDocuments_ && index == publishedIndex_ && status == publishedSaveStatus_) {
        return;
    }
    forgetRemovedDocuments();
    publishedDocuments_ = std::move(projection);
    publishedIndex_ = index;
    publishedSaveStatus_ = status;
    emit documentsChanged();
}

void ScriptEditorModel::forgetRemovedDocuments() {
    std::vector<builder::engine::DocumentId> present;
    for (const builder::script::DocumentState& state : workspace_.documents()) {
        present.push_back(state.documentId);
    }
    if (bridge_) {
        for (const builder::engine::DocumentId id : knownDocuments_) {
            if (std::find(present.begin(), present.end(), id) == present.end()) {
                bridge_->forgetDocument(id);
            }
        }
    }
    knownDocuments_ = std::move(present);
}

void ScriptEditorModel::onBridgeEdited() {
    if (!attachedId_.empty()) {
        workspace_.documentEdited(attachedId_);
    }
}

void ScriptEditorModel::onBuildFinished(const builder::contracts::BuildResult& result) {
    // The worker is idle, but applying this result emits synchronous model
    // signals. Do not admit a new build until these presentation updates finish.
    completingBuild_ = true;
    const std::optional<PendingBuild> pending = pending_;
    const bool matches = pending.has_value() && pending->id == result.id;
    if (matches) {
        pending_.reset();
    }
    const std::string documentId = matches ? pending->documentId : std::string{};
    const bool exists = !documentId.empty() && workspace_.describe(documentId).isOk();

    std::vector<ScriptConsoleModel::Line> lines;
    for (const std::string& text : splitLines(result.logUtf8)) {
        const int line = builder::script::referencedScriptLine(text, builder::script::kUnifiedSourceFileName);
        lines.push_back({QString::fromUtf8(text), logLineStyle(text), line, documentId});
    }
    const auto summary = [&](const char* text, const char* style) {
        lines.push_back({QString::fromLatin1(text), QString::fromLatin1(style), 0, documentId});
    };
    switch (result.status) {
    case builder::contracts::BuildStatus::Succeeded:
        summary("Compilation finished.", "success");
        break;
    case builder::contracts::BuildStatus::Cancelled:
        summary("Build cancelled.", "warning");
        break;
    case builder::contracts::BuildStatus::Failed:
        summary("Compilation failed.", "error");
        break;
    case builder::contracts::BuildStatus::TimedOut:
        summary("Build timed out.", "error");
        break;
    case builder::contracts::BuildStatus::ToolchainUnavailable:
        summary("Toolchain unavailable.", "error");
        break;
    }
    console_->append(std::move(lines));

    // Report the actual result to the host, but apply its presentation only
    // while this is still the live compiler configuration.
    const auto matchesEnvironment = [&] {
        return pending->environmentGeneration == environmentGeneration_
            && buildConfiguration(buildClient_->environment()) == std::optional{result.environment};
    };
    if (matches && exists && matchesEnvironment()) {
        if (result.status == builder::contracts::BuildStatus::Succeeded) {
            // The workspace refuses a stale revision and notifies synchronously
            // on success. A slot can make the result stale before it returns.
            const auto marked = workspace_.markBuildSucceeded(documentId, pending->storeRevision);
            if (marked.isOk() && !marked.value().dirtySinceBuild && workspace_.currentId() == documentId
                && matchesEnvironment()) {
                setParameters(builder::script::parseParameters(pending->source));
            }
        } else if (result.status == builder::contracts::BuildStatus::Failed
                   || result.status == builder::contracts::BuildStatus::TimedOut
                   || result.status == builder::contracts::BuildStatus::ToolchainUnavailable) {
            workspace_.requireBuild(documentId);
        }
        // Workspace and parameter presentation signals can both change the environment.
        if (bridge_ && matchesEnvironment()) {
            if (builder::engine::Document* native = workspace_.document(documentId)) {
                bridge_->applyBuildDiagnostics(*native, result.document.revision, result.diagnostics);
            }
        }
    }
    completingBuild_ = false;
    emit buildStateChanged();
    emit buildFinished(result);
}

void ScriptEditorModel::appendConsole(QString text, QString style, int line, std::string documentId) {
    std::vector<ScriptConsoleModel::Line> lines;
    lines.push_back({std::move(text), std::move(style), line, std::move(documentId)});
    console_->append(std::move(lines));
}
