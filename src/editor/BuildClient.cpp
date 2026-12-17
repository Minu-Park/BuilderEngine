#include "BuildClient.h"

#include "WorkerRetirement.h"

#include <mutex>
#include <utility>

struct BuildClient::Core {
    std::mutex mutex; // guards workerDone
    bool workerDone = false;
    builder::engine::CancelToken cancel;
    std::thread thread;
    // Posting to the GUI thread and closing are serialized like
    // LanguageClient: a poster checks `closed` and posts while holding
    // postMutex, and the destructor sets `closed` under it. A post that won
    // the race is queued before the QObject destructor runs, which discards
    // it; no post happens after.
    std::mutex postMutex;
    BuildClient* owner = nullptr;
    std::atomic<bool> closed{false};
};

namespace {

void retireBuildThread(const std::shared_ptr<BuildClient::Core>& core) {
    if (!core->thread.joinable()) {
        return;
    }
    const std::weak_ptr<BuildClient::Core> weakCore(core);
    editor_detail::retireWorkerThread(std::move(core->thread), [weakCore] {
        const std::shared_ptr<BuildClient::Core> locked = weakCore.lock();
        if (!locked) {
            return true;
        }
        std::lock_guard<std::mutex> lock(locked->mutex);
        return locked->workerDone;
    });
}

} // namespace

BuildClient::BuildClient(QObject* parent)
    : QObject(parent)
    , core_(std::make_shared<Core>()) {
    core_->owner = this;
}

BuildClient::~BuildClient() {
    {
        std::lock_guard<std::mutex> lock(core_->postMutex);
        core_->closed.store(true);
        core_->owner = nullptr;
    }
    core_->cancel.cancel();
    retireBuildThread(core_);
}

void BuildClient::setEnvironment(std::optional<builder::script::ScriptEnvironment> environment) {
    environment_ = std::move(environment);
}

bool BuildClient::start(builder::script::ScriptBuildRequest request) {
    if (active_ || !environment_) {
        return false;
    }
    // A previous build's thread has finished (its result was delivered);
    // retire it before the slot is reused for the new worker.
    retireBuildThread(core_);
    {
        std::lock_guard<std::mutex> lock(core_->mutex);
        core_->workerDone = false;
    }
    core_->cancel = builder::engine::CancelToken();
    const builder::contracts::BuildId buildId = request.id;
    active_ = buildId;

    const std::weak_ptr<Core> weakCore(core_);
    const builder::engine::CancelToken cancel = core_->cancel;
    builder::script::ScriptEnvironment environment = *environment_;
    core_->thread = std::thread(
        [weakCore, buildId, request = std::move(request), environment = std::move(environment), cancel] {
            builder::contracts::BuildResult result =
                builder::script::buildScript(environment, request, cancel);
            {
                const std::shared_ptr<Core> core = weakCore.lock();
                if (!core) {
                    return;
                }
                std::lock_guard<std::mutex> lock(core->mutex);
                core->workerDone = true;
            }
            // Marshal to the GUI thread with the LanguageClient discipline:
            // the post happens under postMutex while the owner is alive, so
            // finished() is emitted exactly once and never after destruction.
            const std::shared_ptr<Core> core = weakCore.lock();
            if (!core) {
                return;
            }
            std::lock_guard<std::mutex> lock(core->postMutex);
            BuildClient* owner = core->owner;
            if (core->closed.load() || owner == nullptr) {
                return;
            }
            const std::uint64_t id = buildId.value;
            QMetaObject::invokeMethod(
                owner,
                [owner, id, result = std::move(result)]() mutable { owner->deliver(id, std::move(result)); },
                Qt::QueuedConnection);
        });
    emit buildingChanged();
    return true;
}

void BuildClient::cancel() {
    if (!active_) {
        return;
    }
    core_->cancel.cancel();
}

void BuildClient::deliver(std::uint64_t buildId, builder::contracts::BuildResult result) {
    if (!active_ || active_->value != buildId) {
        return;
    }
    active_.reset();
    emit buildingChanged();
    emit finished(result);
}
