#include "LanguageClient.h"

#include "CodeDocumentBridge.h"

#include <QCoreApplication>
#include <QVariantList>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <sstream>
#include <thread>

using builder::engine::LanguageService;
using builder::engine::ResultStatus;
using builder::engine::SemanticToken;

namespace {

std::atomic<int>& stoppedCount() {
    static std::atomic<int> count{0};
    return count;
}

void recordStopped() { stoppedCount().fetch_add(1); }

struct StoppedThread {
    std::mutex mutex;
    std::string last;
};
StoppedThread& stoppedThread() {
    static StoppedThread* instance = new StoppedThread();
    return *instance;
}

void recordStoppedThread() {
    std::ostringstream stream;
    stream << std::this_thread::get_id();
    std::lock_guard<std::mutex> lock(stoppedThread().mutex);
    stoppedThread().last = stream.str();
}

} // namespace

struct LanguageClient::Core {
    struct Task {
        bool isSetDocument = false;
        std::function<void(LanguageService*)> run;
    };
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Task> tasks;
    bool shutdown = false;
    bool workerDone = false;
    std::atomic<bool> closed{false};
    std::thread thread;
    // Posting to the GUI thread and closing are serialized: a poster checks
    // `closed` and posts while holding postMutex, and the destructor sets
    // `closed` under it. A post that won the race is queued before the
    // QObject destructor runs, which discards it; no post happens after.
    std::mutex postMutex;
    LanguageClient* owner = nullptr;
};

namespace {

// Workers whose client is gone but which may still be shutting clangd down.
// The client never waits for them (no GUI-thread wait); they are reaped when
// another client retires and joined once at QCoreApplication teardown, so no
// worker outlives Qt.
struct RetiredWorker {
    std::shared_ptr<LanguageClient::Core> core;
    std::thread thread;
};

struct RetiredWorkers {
    std::mutex mutex;
    std::vector<RetiredWorker> workers;
};

RetiredWorkers& retiredWorkers() {
    static RetiredWorkers* instance = new RetiredWorkers();
    return *instance;
}

bool workerFinished(const LanguageClient::Core& core) {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(core.mutex));
    return core.workerDone;
}

void joinRetiredWorkers() {
    std::vector<RetiredWorker> workers;
    {
        std::lock_guard<std::mutex> lock(retiredWorkers().mutex);
        workers.swap(retiredWorkers().workers);
    }
    for (RetiredWorker& worker : workers) {
        if (worker.thread.joinable()) {
            worker.thread.join();
        }
    }
}

void retireWorker(std::shared_ptr<LanguageClient::Core> core, std::thread thread) {
    static std::once_flag registered;
    std::call_once(registered, [] { qAddPostRoutine(joinRetiredWorkers); });
    std::vector<RetiredWorker> finished;
    {
        std::lock_guard<std::mutex> lock(retiredWorkers().mutex);
        auto& workers = retiredWorkers().workers;
        for (auto it = workers.begin(); it != workers.end();) {
            if (workerFinished(*it->core)) {
                finished.push_back(std::move(*it));
                it = workers.erase(it);
            } else {
                ++it;
            }
        }
        workers.push_back(RetiredWorker{std::move(core), std::move(thread)});
    }
    for (RetiredWorker& worker : finished) {
        worker.thread.join(); // its work is done; join returns promptly
    }
}

} // namespace

LanguageClient::LanguageClient(CodeDocumentBridge* bridge, LanguageService::Options options, QObject* parent)
    : QObject(parent)
    , core_(std::make_shared<Core>())
    , bridge_(bridge)
    , baseOptions_(std::move(options)) {
    core_->owner = this;
    semanticTimer_.setSingleShot(true);
    semanticTimer_.setInterval(20); // legacy: tokens 20 ms after a refresh
    connect(&semanticTimer_, &QTimer::timeout, this, [this] { requestSemanticTokens(); });
    renderTimer_.setSingleShot(true);
    renderTimer_.setInterval(150); // legacy render debounce
    connect(&renderTimer_, &QTimer::timeout, this, &LanguageClient::flushPendingPresentation);
}

LanguageClient::~LanguageClient() {
    // Signal the worker to destroy the service on its own thread and detach:
    // destruction returns promptly and never blocks the GUI thread on
    // clangd shutdown. Queued deliveries to this (dying) context are
    // discarded by Qt once it is destroyed.
    {
        std::lock_guard<std::mutex> lock(core_->postMutex);
        core_->closed.store(true);
        core_->owner = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(core_->mutex);
        core_->shutdown = true;
    }
    core_->cv.notify_all();
    if (core_->thread.joinable()) {
        retireWorker(core_, std::move(core_->thread));
    }
}

int LanguageClient::stoppedServiceCount() { return stoppedCount().load(); }

QString LanguageClient::lastServiceDestroyedOnThread() {
    std::lock_guard<std::mutex> lock(stoppedThread().mutex);
    return QString::fromStdString(stoppedThread().last);
}

QString LanguageClient::stateName() const {
    switch (state_) {
    case State::Offline:
        return QStringLiteral("Offline");
    case State::Starting:
        return QStringLiteral("Starting");
    case State::Ready:
        return QStringLiteral("Ready");
    case State::Failed:
        return QStringLiteral("Failed");
    }
    return QStringLiteral("Offline");
}

namespace {

// Marshals a service-thread callback to the GUI thread. `fn` receives the
// client and runs on the GUI thread only while the client is alive.
template <typename Fn>
void marshalToGui(const std::weak_ptr<LanguageClient::Core>& weakCore, Fn&& fn) {
    auto core = weakCore.lock();
    if (!core) {
        return;
    }
    std::lock_guard<std::mutex> lock(core->postMutex);
    LanguageClient* owner = core->owner;
    if (core->closed.load() || owner == nullptr) {
        return;
    }
    QMetaObject::invokeMethod(
        owner, [owner, fn = std::forward<Fn>(fn)]() mutable { fn(owner); }, Qt::QueuedConnection);
}

QVariantMap completionMap(const builder::engine::Completion& result) {
    QVariantList items;
    items.reserve(static_cast<qsizetype>(result.items.size()));
    for (const auto& item : result.items) {
        items.push_back(QVariantMap{{QStringLiteral("insertText"), QString::fromStdString(item.insertText)},
                                    {QStringLiteral("label"), QString::fromStdString(item.label)},
                                    {QStringLiteral("annotation"), QString::fromStdString(item.annotation)},
                                    {QStringLiteral("kind"), QString::fromStdString(item.kind)},
                                    {QStringLiteral("callSyntax"), item.callSyntax}});
    }
    return QVariantMap{{QStringLiteral("status"), static_cast<int>(result.status)},
                       {QStringLiteral("revision"), static_cast<qulonglong>(result.revision)},
                       {QStringLiteral("offset"), static_cast<qint64>(result.offset)},
                       {QStringLiteral("items"), items}};
}

QVariantMap signatureMap(const builder::engine::SignatureHelp& result) {
    QStringList labels;
    labels.reserve(static_cast<qsizetype>(result.parameterLabels.size()));
    for (const std::string& label : result.parameterLabels) {
        labels.push_back(QString::fromStdString(label));
    }
    return QVariantMap{{QStringLiteral("status"), static_cast<int>(result.status)},
                       {QStringLiteral("revision"), static_cast<qulonglong>(result.revision)},
                       {QStringLiteral("offset"), static_cast<qint64>(result.offset)},
                       {QStringLiteral("label"), QString::fromStdString(result.label)},
                       {QStringLiteral("activeParameter"), result.activeParameter},
                       {QStringLiteral("parameterLabels"), labels}};
}

QVariantMap hoverMap(const builder::engine::Hover& result) {
    return QVariantMap{{QStringLiteral("status"), static_cast<int>(result.status)},
                       {QStringLiteral("revision"), static_cast<qulonglong>(result.revision)},
                       {QStringLiteral("offset"), static_cast<qint64>(result.offset)},
                       {QStringLiteral("text"), QString::fromStdString(result.text)}};
}

} // namespace

void LanguageClient::start() {
    if (started_ || core_->closed.load()) {
        return;
    }
    started_ = true;
    deliverState(static_cast<int>(State::Starting), QString());

    LanguageService::Options options = std::move(baseOptions_);
    const std::weak_ptr<Core> weakCore(core_);
    options.onDiagnostics = [weakCore](std::uint64_t revision,
                                                std::vector<builder::contracts::Diagnostic> diagnostics) mutable {
        marshalToGui(weakCore,
                     [revision, diagnostics = std::move(diagnostics)](LanguageClient* object) mutable {
                         static_cast<LanguageClient*>(object)->deliverDiagnostics(revision, std::move(diagnostics));
                     });
    };
    options.onStateChanged = [weakCore](builder::engine::LanguageServiceState state,
                                                 const std::string& detail) {
        marshalToGui(weakCore, [state = static_cast<int>(state),
                                         detail = QString::fromStdString(detail)](LanguageClient* object) {
            static_cast<LanguageClient*>(object)->deliverState(state, detail);
        });
    };
    options.onAnalysisInvalidated = [weakCore](std::uint64_t revision) {
        marshalToGui(weakCore, [revision](LanguageClient* object) {
            static_cast<LanguageClient*>(object)->deliverAnalysisInvalidated(revision);
        });
    };

    std::shared_ptr<Core> core = core_;
    core_->thread = std::thread([core, options = std::move(options)]() mutable {
        std::string error;
        std::unique_ptr<LanguageService> service = LanguageService::start(std::move(options), &error);
        if (!service) {
            {
                std::lock_guard<std::mutex> lock(core->mutex);
                core->workerDone = true;
            }
            marshalToGui(std::weak_ptr<Core>(core), [error = QString::fromStdString(error)](LanguageClient* object) {
                static_cast<LanguageClient*>(object)->deliverState(static_cast<int>(State::Failed), error);
            });
            // Complete queued requests as Unavailable.
            while (true) {
                Core::Task task;
                {
                    std::lock_guard<std::mutex> lock(core->mutex);
                    if (core->tasks.empty()) {
                        break;
                    }
                    task = std::move(core->tasks.front());
                    core->tasks.pop_front();
                }
                if (task.run) {
                    task.run(nullptr);
                }
            }
            return;
        }

        while (true) {
            Core::Task task;
            bool stop = false;
            bool shuttingDown = false;
            {
                std::unique_lock<std::mutex> lock(core->mutex);
                core->cv.wait(lock, [&] { return core->shutdown || !core->tasks.empty(); });
                shuttingDown = core->shutdown;
                if (!core->tasks.empty()) {
                    task = std::move(core->tasks.front());
                    core->tasks.pop_front();
                } else if (shuttingDown) {
                    stop = true;
                }
            }
            if (stop) {
                break;
            }
            if (task.run) {
                task.run(shuttingDown ? nullptr : service.get());
            }
        }
        // Destroy the service (and shut clangd down) on this worker thread.
        service.reset();
        recordStopped();
        recordStoppedThread();
        {
            std::lock_guard<std::mutex> lock(core->mutex);
            core->workerDone = true;
        }
    });
}

bool LanguageClient::postTask(std::function<void(LanguageService*)> run, bool isSetDocument) {
    if (core_->closed.load()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(core_->mutex);
        if (core_->shutdown || core_->workerDone) {
            return false;
        }
        if (isSetDocument) {
            // Coalesce queued document syncs: only the newest text matters.
            core_->tasks.erase(std::remove_if(core_->tasks.begin(), core_->tasks.end(),
                                              [](const Core::Task& task) { return task.isSetDocument; }),
                               core_->tasks.end());
        }
        core_->tasks.push_back(Core::Task{isSetDocument, std::move(run)});
    }
    core_->cv.notify_one();
    return true;
}

void LanguageClient::onBridgeDocumentChanged() {
    if (core_->closed.load() || syncFlushQueued_) {
        return;
    }
    syncFlushQueued_ = true;
    QMetaObject::invokeMethod(this, [this] {
        syncFlushQueued_ = false;
        if (!core_->closed.load()) {
            flushDocumentSync();
        }
    }, Qt::QueuedConnection);
}

void LanguageClient::flushDocumentSync() {
    if (core_->closed.load() || !bridge_) {
        return;
    }
    const int slot = bridge_->currentSlot();
    const std::uint64_t documentId = bridge_->currentDocumentId();
    const std::uint64_t nativeRevision = bridge_->revision();
    if (syncValid_ && syncedSlot_ == slot && syncedDocumentId_ == documentId
        && syncedNativeRevision_ == nativeRevision) {
        return;
    }
    const std::uint64_t serviceRevision = ++nextServiceRevision_;
    const std::string text = bridge_->coreText().toStdString();
    bool posted = false;
    if (started_) {
        posted = postTask([text, serviceRevision](LanguageService* service) {
            if (service != nullptr) {
                service->setDocument(text, serviceRevision);
            }
        }, true);
    }
    currentServiceRevision_ = serviceRevision;
    syncedSlot_ = slot;
    syncedDocumentId_ = documentId;
    syncedNativeRevision_ = nativeRevision;
    syncValid_ = posted;
}

// A result applies only to the text it was computed for: the newest synced
// revision, and the bridge still showing exactly that synced text (same
// slot, document and native revision). An edit not yet flushed, or a
// document switch, makes every older result stale.
bool LanguageClient::belongsToCurrent(std::uint64_t serviceRevision) const {
    if (serviceRevision != currentServiceRevision_ || !bridge_) {
        return false;
    }
    return syncedSlot_ == bridge_->currentSlot() && syncedDocumentId_ == bridge_->currentDocumentId()
        && syncedNativeRevision_ == bridge_->revision();
}

void LanguageClient::deliverState(int state, const QString& detail) {
    if (core_->closed.load()) {
        return;
    }
    state_ = static_cast<State>(state);
    detail_ = detail;
    emit stateChanged();
    if (state_ == State::Ready) {
        flushDocumentSync();
    }
}

void LanguageClient::deliverDiagnostics(std::uint64_t serviceRevision,
                                        std::vector<builder::contracts::Diagnostic> diagnostics) {
    if (core_->closed.load() || !bridge_ || !belongsToCurrent(serviceRevision)) {
        return;
    }
    bridge_->applyDiagnostics(diagnostics);
    // Legacy cadence: semantic tokens 20 ms after a published analysis,
    // presentation (underlines/tokens) after the 150 ms render debounce.
    semanticTimer_.start();
    renderTimer_.start();
    emit diagnosticsReady();
}

void LanguageClient::deliverSemanticTokens(std::uint64_t serviceRevision,
                                           std::vector<SemanticToken> tokens, int status) {
    if (core_->closed.load() || !bridge_ || status != static_cast<int>(ResultStatus::Ok)
        || !belongsToCurrent(serviceRevision)) {
        return;
    }
    const auto& document = bridge_->coreDocument();
    pendingTokens_.clear();
    pendingTokens_.reserve(tokens.size());
    for (const SemanticToken& token : tokens) {
        PendingToken pending;
        pending.utf16Start = document.byteToUtf16(std::min(token.range.start, document.byteLength()));
        pending.utf16End = document.byteToUtf16(std::min(token.range.end, document.byteLength()));
        pending.type = token.type;
        pendingTokens_.push_back(std::move(pending));
    }
    hasPendingTokens_ = true;
    renderTimer_.start();
}

void LanguageClient::deliverAnalysisInvalidated(std::uint64_t serviceRevision) {
    (void)serviceRevision;
    if (core_->closed.load()) {
        return;
    }
    // Clears diagnostics and semantic tokens immediately.
    semanticTimer_.stop();
    renderTimer_.stop();
    pendingTokens_.clear();
    hasPendingTokens_ = false;
    if (bridge_) {
        bridge_->clearDiagnostics();
    }
    emit analysisInvalidated();
}

void LanguageClient::flushPendingPresentation() {
    if (core_->closed.load() || !bridge_) {
        return;
    }
    bridge_->flushDiagnosticsToHighlighter();
    if (hasPendingTokens_) {
        std::vector<CodeDocumentBridge::SemanticPresentation> tokens;
        tokens.reserve(pendingTokens_.size());
        for (const PendingToken& pending : pendingTokens_) {
            tokens.push_back(CodeDocumentBridge::SemanticPresentation{pending.utf16Start, pending.utf16End,
                                                                      QString::fromStdString(pending.type)});
        }
        pendingTokens_.clear();
        hasPendingTokens_ = false;
        bridge_->applySemanticTokens(tokens);
        emit semanticTokensReady();
    }
}

void LanguageClient::deliverCompletion(builder::engine::Completion result) {
    if (core_->closed.load() || !belongsToCurrent(result.revision)) {
        return;
    }
    emit completionReady(completionMap(result));
}

void LanguageClient::deliverSignatureHelp(builder::engine::SignatureHelp result) {
    if (core_->closed.load() || !belongsToCurrent(result.revision)) {
        return;
    }
    emit signatureHelpReady(signatureMap(result));
}

void LanguageClient::deliverHover(builder::engine::Hover result) {
    if (core_->closed.load() || !belongsToCurrent(result.revision)) {
        return;
    }
    emit hoverReady(hoverMap(result));
}

bool LanguageClient::postCompletionUnavailable(std::size_t offset) {
    builder::engine::Completion result;
    result.status = ResultStatus::Unavailable;
    result.revision = currentServiceRevision_;
    result.offset = offset;
    deliverCompletion(std::move(result));
    return true;
}

void LanguageClient::requestCompletion(std::size_t offset, const std::string& prefix, bool inParentheses) {
    if (core_->closed.load()) {
        return;
    }
    flushDocumentSync();
    if (state_ == State::Offline || state_ == State::Failed) {
        postCompletionUnavailable(offset);
        return;
    }
    const std::weak_ptr<Core> weakCore(core_);
    auto done = [weakCore](builder::engine::Completion result) mutable {
        marshalToGui(weakCore, [result = std::move(result)](LanguageClient* object) mutable {
            static_cast<LanguageClient*>(object)->deliverCompletion(std::move(result));
        });
    };
    const bool posted = postTask([done, offset, prefix, inParentheses](LanguageService* service) mutable {
        if (service != nullptr) {
            service->requestCompletion(offset, prefix, inParentheses, done);
        } else {
            builder::engine::Completion result;
            result.status = ResultStatus::Unavailable;
            result.offset = offset;
            done(std::move(result));
        }
    });
    if (!posted) {
        postCompletionUnavailable(offset);
    }
}

void LanguageClient::requestSignatureHelp(std::size_t offset) {
    if (core_->closed.load()) {
        return;
    }
    flushDocumentSync();
    auto deliverUnavailable = [this, offset] {
        builder::engine::SignatureHelp result;
        result.status = ResultStatus::Unavailable;
        result.revision = currentServiceRevision_;
        result.offset = offset;
        deliverSignatureHelp(std::move(result));
    };
    if (state_ == State::Offline || state_ == State::Failed) {
        deliverUnavailable();
        return;
    }
    const std::weak_ptr<Core> weakCore(core_);
    auto done = [weakCore](builder::engine::SignatureHelp result) mutable {
        marshalToGui(weakCore, [result = std::move(result)](LanguageClient* object) mutable {
            static_cast<LanguageClient*>(object)->deliverSignatureHelp(std::move(result));
        });
    };
    const bool posted = postTask([done, offset](LanguageService* service) mutable {
        if (service != nullptr) {
            service->requestSignatureHelp(offset, done);
        } else {
            builder::engine::SignatureHelp result;
            result.status = ResultStatus::Unavailable;
            result.offset = offset;
            done(std::move(result));
        }
    });
    if (!posted) {
        deliverUnavailable();
    }
}

void LanguageClient::requestHover(std::size_t offset) {
    if (core_->closed.load()) {
        return;
    }
    flushDocumentSync();
    auto deliverUnavailable = [this, offset] {
        builder::engine::Hover result;
        result.status = ResultStatus::Unavailable;
        result.revision = currentServiceRevision_;
        result.offset = offset;
        deliverHover(std::move(result));
    };
    if (state_ == State::Offline || state_ == State::Failed) {
        deliverUnavailable();
        return;
    }
    const std::weak_ptr<Core> weakCore(core_);
    auto done = [weakCore](builder::engine::Hover result) mutable {
        marshalToGui(weakCore, [result = std::move(result)](LanguageClient* object) mutable {
            static_cast<LanguageClient*>(object)->deliverHover(std::move(result));
        });
    };
    const bool posted = postTask([done, offset](LanguageService* service) mutable {
        if (service != nullptr) {
            service->requestHover(offset, done);
        } else {
            builder::engine::Hover result;
            result.status = ResultStatus::Unavailable;
            result.offset = offset;
            done(std::move(result));
        }
    });
    if (!posted) {
        deliverUnavailable();
    }
}

void LanguageClient::requestSemanticTokens() {
    if (core_->closed.load()) {
        return;
    }
    flushDocumentSync();
    if (state_ == State::Offline || state_ == State::Failed) {
        return;
    }
    const std::weak_ptr<Core> weakCore(core_);
    auto done = [weakCore](builder::engine::SemanticTokens result) mutable {
        marshalToGui(weakCore,
                     [revision = result.revision, tokens = std::move(result.tokens),
                      status = static_cast<int>(result.status)](LanguageClient* object) mutable {
                         static_cast<LanguageClient*>(object)->deliverSemanticTokens(
                             revision, std::move(tokens), status);
                     });
    };
    const bool posted = postTask([done](LanguageService* service) mutable {
        if (service != nullptr) {
            service->requestSemanticTokens(done);
        } else {
            builder::engine::SemanticTokens result;
            result.status = ResultStatus::Unavailable;
            done(std::move(result));
        }
    });
    (void)posted;
}
