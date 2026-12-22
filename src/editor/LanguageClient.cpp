#include "LanguageClient.h"

#include "CodeDocumentBridge.h"
#include "WorkerRetirement.h"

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

// Restart policy after clangd dies post-Ready: at most kMaxRestartAttempts
// consecutive attempts, delayed by kRestartDelaysMs[attempt]. The counter
// resets once a service has stayed Ready for kReadyResetMs.
constexpr int kMaxRestartAttempts = 3;
constexpr int kRestartDelaysMs[] = {1000, 2000, 4000};
constexpr int kReadyResetMs = 60000;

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

// Retiring a worker whose client is gone is shared with BuildClient
// (WorkerRetirement.h): the client never waits, finished workers are reaped
// when another retires, and the rest are joined at QCoreApplication teardown.
void retireWorker(std::shared_ptr<LanguageClient::Core> core, std::thread thread) {
    const std::weak_ptr<LanguageClient::Core> weakCore(core);
    editor_detail::retireWorkerThread(std::move(thread), [weakCore] {
        const std::shared_ptr<LanguageClient::Core> locked = weakCore.lock();
        if (!locked) {
            return true;
        }
        std::lock_guard<std::mutex> lock(locked->mutex);
        return locked->workerDone;
    });
}

} // namespace

LanguageClient::LanguageClient(CodeDocumentBridge* bridge, LanguageService::Options options, QObject* parent)
    : QObject(parent)
    , core_(std::make_shared<Core>())
    , bridge_(bridge)
    , baseOptions_(std::move(options)) {
    core_->owner = this;
    restartTimer_.setSingleShot(true);
    connect(&restartTimer_, &QTimer::timeout, this, &LanguageClient::beginRestartAttempt);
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
    // discarded by Qt once it is destroyed. A pending restart is cancelled
    // with the client (restartTimer_ is a member and stops here).
    retireCurrentCore();
}

void LanguageClient::retireCurrentCore() {
    restartTimer_.stop();
    std::shared_ptr<Core> old = core_;
    {
        std::lock_guard<std::mutex> lock(old->postMutex);
        old->closed.store(true);
        old->owner = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(old->mutex);
        old->shutdown = true;
    }
    old->cv.notify_all();
    if (old->thread.joinable()) {
        retireWorker(old, std::move(old->thread));
    }
}

void LanguageClient::setRestartDelaysForTest(std::vector<int> delaysMs) {
    restartDelaysForTest_ = std::move(delaysMs);
}

void LanguageClient::setReadyResetForTest(int milliseconds) { readyResetForTestMs_ = milliseconds; }

int LanguageClient::restartDelayMs(int attemptIndex) const {
    if (!restartDelaysForTest_.empty()) {
        const int index = std::min(attemptIndex, static_cast<int>(restartDelaysForTest_.size()) - 1);
        return restartDelaysForTest_[static_cast<std::size_t>(index)];
    }
    const int index = std::min(attemptIndex, kMaxRestartAttempts - 1);
    return kRestartDelaysMs[index];
}

int LanguageClient::readyResetMs() const {
    return readyResetForTestMs_ >= 0 ? readyResetForTestMs_ : kReadyResetMs;
}

void LanguageClient::beginRestartAttempt() {
    if (core_->closed.load()) {
        return;
    }
    restartPending_ = false;
    // Retire the dead generation exactly like destruction does (the GUI
    // thread never waits for clangd shutdown), then start a fresh Core and
    // worker from a fresh copy of the base options.
    retireCurrentCore();
    core_ = std::make_shared<Core>();
    core_->owner = this;
    // The fresh service knows nothing about the current document: resync it
    // under a new (monotonic) service revision even when the text did not
    // change, so diagnostics and tokens return on their own. Invalidating
    // here rather than on Ready keeps requests queued during Starting valid.
    syncValid_ = false;
    deliverState(static_cast<int>(State::Starting), QString());
    startWorker(core_);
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
// client and its source Core, and runs on the GUI thread only while the
// client is alive. The captured shared Core keeps the source identifiable
// (and alive) until delivery; the slots drop deliveries whose Core is no
// longer current, so nothing from a retired service reaches the document.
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
        owner,
        [owner, core, fn = std::forward<Fn>(fn)]() mutable { fn(owner, core.get()); },
        Qt::QueuedConnection);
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

void LanguageClient::startWorker(const std::shared_ptr<Core>& core) {
    LanguageService::Options options = baseOptions_;
    const std::weak_ptr<Core> weakCore(core);
    options.onDiagnostics = [weakCore](std::uint64_t revision,
                                       std::vector<builder::contracts::Diagnostic> diagnostics) mutable {
        marshalToGui(weakCore,
                     [revision, diagnostics = std::move(diagnostics)](LanguageClient* object,
                                                                      const Core* source) mutable {
                         object->deliverDiagnostics(revision, std::move(diagnostics), source);
                     });
    };
    options.onStateChanged = [weakCore](builder::engine::LanguageServiceState state,
                                        const std::string& detail) {
        marshalToGui(weakCore, [state = static_cast<int>(state),
                                 detail = QString::fromStdString(detail)](LanguageClient* object,
                                                                          const Core* source) {
            object->deliverState(state, detail, source);
        });
    };
    options.onAnalysisInvalidated = [weakCore](std::uint64_t revision) {
        marshalToGui(weakCore, [revision](LanguageClient* object, const Core* source) {
            object->deliverAnalysisInvalidated(revision, source);
        });
    };

    core->thread = std::thread([core, options = std::move(options)]() mutable {
        std::string error;
        std::unique_ptr<LanguageService> service = LanguageService::start(std::move(options), &error);
        if (!service) {
            {
                std::lock_guard<std::mutex> lock(core->mutex);
                core->workerDone = true;
            }
            marshalToGui(std::weak_ptr<Core>(core),
                         [error = QString::fromStdString(error)](LanguageClient* object,
                                                                  const Core* source) {
                             object->deliverState(static_cast<int>(State::Failed), error, source);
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

void LanguageClient::start() {
    if (started_ || core_->closed.load()) {
        return;
    }
    started_ = true;
    deliverState(static_cast<int>(State::Starting), QString());

    startWorker(core_);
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

void LanguageClient::deliverState(int state, const QString& detail, const Core* sourceCore) {
    if (core_->closed.load() || !fromCurrentCore(sourceCore)) {
        return;
    }
    const State newState = static_cast<State>(state);
    if (newState == State::Ready) {
        state_ = State::Ready;
        detail_ = detail;
        reachedReady_ = true;
        readySince_ = std::chrono::steady_clock::now();
        inRestartSequence_ = false;
        restartPending_ = false;
        emit stateChanged();
        flushDocumentSync();
        return;
    }
    if (newState == State::Failed) {
        if (restartPending_) {
            // Duplicate failure report (the service and the worker can both
            // report a failed start) while a restart is already scheduled.
            return;
        }
        state_ = State::Failed;
        detail_ = detail;
        const bool stayedReadyLongEnough = reachedReady_
            && std::chrono::steady_clock::now() - readySince_
                >= std::chrono::milliseconds(readyResetMs());
        if (stayedReadyLongEnough) {
            restartAttempts_ = 0;
        }
        // Restart only a service that had reached Ready, or a failure inside
        // an ongoing restart sequence (which consumes one attempt). A start
        // that never reached Ready stays Failed without retries.
        const bool eligible = reachedReady_ || inRestartSequence_;
        reachedReady_ = false;
        if (eligible && restartAttempts_ < kMaxRestartAttempts) {
            const int delayMs = restartDelayMs(restartAttempts_);
            ++restartAttempts_;
            inRestartSequence_ = true;
            restartPending_ = true;
            detail_ = detail + QStringLiteral(" (restart scheduled)");
            emit stateChanged();
            restartTimer_.start(delayMs);
            return;
        }
        inRestartSequence_ = false;
        emit stateChanged();
        return;
    }
    state_ = newState;
    detail_ = detail;
    emit stateChanged();
}

void LanguageClient::deliverDiagnostics(std::uint64_t serviceRevision,
                                        std::vector<builder::contracts::Diagnostic> diagnostics,
                                        const Core* sourceCore) {
    if (core_->closed.load() || !fromCurrentCore(sourceCore) || !bridge_
        || !belongsToCurrent(serviceRevision)) {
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
                                           std::vector<SemanticToken> tokens, int status,
                                           const Core* sourceCore) {
    if (core_->closed.load() || !fromCurrentCore(sourceCore) || !bridge_
        || status != static_cast<int>(ResultStatus::Ok) || !belongsToCurrent(serviceRevision)) {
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

void LanguageClient::deliverAnalysisInvalidated(std::uint64_t serviceRevision, const Core* sourceCore) {
    (void)serviceRevision;
    if (core_->closed.load() || !fromCurrentCore(sourceCore)) {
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

void LanguageClient::deliverCompletion(builder::engine::Completion result, const Core* sourceCore) {
    if (core_->closed.load() || !fromCurrentCore(sourceCore) || !belongsToCurrent(result.revision)) {
        return;
    }
    emit completionReady(completionMap(result));
}

void LanguageClient::deliverSignatureHelp(builder::engine::SignatureHelp result, const Core* sourceCore) {
    if (core_->closed.load() || !fromCurrentCore(sourceCore) || !belongsToCurrent(result.revision)) {
        return;
    }
    emit signatureHelpReady(signatureMap(result));
}

void LanguageClient::deliverHover(builder::engine::Hover result, const Core* sourceCore) {
    if (core_->closed.load() || !fromCurrentCore(sourceCore) || !belongsToCurrent(result.revision)) {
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
        marshalToGui(weakCore, [result = std::move(result)](LanguageClient* object, const Core* source) mutable {
            object->deliverCompletion(std::move(result), source);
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
        marshalToGui(weakCore, [result = std::move(result)](LanguageClient* object, const Core* source) mutable {
            object->deliverSignatureHelp(std::move(result), source);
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
        marshalToGui(weakCore, [result = std::move(result)](LanguageClient* object, const Core* source) mutable {
            object->deliverHover(std::move(result), source);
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
                      status = static_cast<int>(result.status)](LanguageClient* object,
                                                                  const Core* source) mutable {
                         object->deliverSemanticTokens(revision, std::move(tokens), status, source);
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
