#pragma once

#include "builder/contracts/build.hpp"
#include "builder/script/build.hpp"

#include <QObject>

#include <cstdint>
#include <memory>
#include <optional>

// Runs script builds for the editor (Minu-Park/Playground#1053 P4c2) off
// the GUI thread. Not QML-instantiable: ScriptEditorModel owns one.
//
// One build at a time. Each build runs builder::script::buildScript on its
// own worker thread with a CancelToken; the result is marshaled to the GUI
// thread and emitted as finished() exactly once per started build, never
// after the client is destroyed. The destructor cancels the running build
// and returns promptly: the worker is retired (joined once it finishes, and
// at application exit), like LanguageClient's.
//
// The client does not judge staleness: the result carries the request's
// document version and the receiver decides whether it still applies.
class BuildClient : public QObject {
    Q_OBJECT

public:
    struct Core; // worker-shared state (defined in the .cpp)

    explicit BuildClient(QObject* parent = nullptr);
    ~BuildClient() override;

    // The environment every following build uses; nullopt (the default)
    // means no toolchain was detected and start() refuses. Detection
    // (script::detectScriptEnvironment) is blocking and belongs to the host.
    void setEnvironment(std::optional<builder::script::ScriptEnvironment> environment);
    const std::optional<builder::script::ScriptEnvironment>& environment() const { return environment_; }

    bool building() const { return active_.has_value(); }
    // The running build's id; nullopt while idle.
    std::optional<builder::contracts::BuildId> activeBuild() const { return active_; }

    // Starts `request` (its id must be fresh; the caller assigns ids).
    // Returns false without starting while a build runs or without an
    // environment. On true, buildingChanged() is emitted and finished()
    // follows exactly once.
    bool start(builder::script::ScriptBuildRequest request);
    // Requests cancellation of the running build (no-op while idle). The
    // build still finishes through finished(), usually as Cancelled.
    void cancel();

signals:
    void buildingChanged();
    // GUI thread. building() is already false when this is emitted.
    void finished(const builder::contracts::BuildResult& result);

private:
    void deliver(std::uint64_t buildId, builder::contracts::BuildResult result);

    std::optional<builder::script::ScriptEnvironment> environment_;
    std::optional<builder::contracts::BuildId> active_;
    std::shared_ptr<Core> core_;
};
