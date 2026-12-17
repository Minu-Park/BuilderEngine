#pragma once

#include "builder/engine/language.hpp"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class CodeDocumentBridge;

// Owns one engine::LanguageService for one CodeDocumentBridge and presents
// its results on the GUI thread. Not QML-instantiable: the host constructs
// it in C++ (with LanguageService::Options minus callbacks; the client
// installs its own), attaches it to the bridge and calls start().
//
// Threading: the service is started, used and destroyed on a dedicated
// worker thread, never on the GUI thread. Every service callback arrives on
// the service's internal thread and is marshaled to the GUI thread with
// QMetaObject::invokeMethod(<client context>, ..., Qt::QueuedConnection),
// so nothing runs after the client is destroyed. The destructor signals
// the worker to destroy the service and detaches from it, returning
// promptly; results are dropped unless they belong to the current document
// slot and service revision.
class LanguageClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(int state READ stateInt NOTIFY stateChanged)
    Q_PROPERTY(QString stateName READ stateName NOTIFY stateChanged)
    Q_PROPERTY(QString stateDetail READ stateDetail NOTIFY stateChanged)

public:
    struct Core; // worker-owned shared state (defined in the .cpp)
    enum class State : int { Offline = 0, Starting = 1, Ready = 2, Failed = 3 };
    Q_ENUM(State)

    LanguageClient(CodeDocumentBridge* bridge, builder::engine::LanguageService::Options options,
                   QObject* parent = nullptr);
    ~LanguageClient() override;

    // Asynchronous: spawns the worker thread that starts clangd.
    void start();
    int stateInt() const { return static_cast<int>(state_); }
    QString stateName() const;
    QString stateDetail() const { return detail_; }
    CodeDocumentBridge* bridge() const { return bridge_.data(); }

    // Called by the bridge after each edit (GUI thread). Sends the full
    // text coalesced to at most once per event-loop turn.
    void onBridgeDocumentChanged();
    // Sends any pending document sync now (called before every request).
    void flushDocumentSync();

    // Request APIs (GUI thread); results arrive through the signals below
    // on the GUI thread. Offsets are source UTF-8 byte offsets.
    void requestCompletion(std::size_t offset, const std::string& prefix, bool inParentheses);
    void requestSignatureHelp(std::size_t offset);
    void requestHover(std::size_t offset);
    void requestSemanticTokens();

    // Delivery slots: the worker/service callbacks marshal here (queued,
    // context-guarded). Results for a stale revision or another document
    // slot are dropped.
public slots:
    void deliverDiagnostics(std::uint64_t serviceRevision,
                            std::vector<builder::contracts::Diagnostic> diagnostics);
    void deliverSemanticTokens(std::uint64_t serviceRevision,
                               std::vector<builder::engine::SemanticToken> tokens, int status);
    void deliverAnalysisInvalidated(std::uint64_t serviceRevision);
    void deliverCompletion(builder::engine::Completion result);
    void deliverSignatureHelp(builder::engine::SignatureHelp result);
    void deliverHover(builder::engine::Hover result);
    void deliverState(int state, const QString& detail);

    // Test observability for off-GUI-thread service teardown: how many
    // services the worker has destroyed, and on which thread the last one
    // was destroyed.
    static int stoppedServiceCount();
    static QString lastServiceDestroyedOnThread();

signals:
    void stateChanged();
    void diagnosticsReady();
    void semanticTokensReady();
    void analysisInvalidated();
    void completionReady(const QVariantMap& result);
    void signatureHelpReady(const QVariantMap& result);
    void hoverReady(const QVariantMap& result);

private slots:
    void flushPendingPresentation();

private:
    bool postTask(std::function<void(builder::engine::LanguageService*)> run, bool isSetDocument = false);
    bool belongsToCurrent(std::uint64_t serviceRevision) const;
    bool postCompletionUnavailable(std::size_t offset);

    std::shared_ptr<Core> core_;
    QPointer<CodeDocumentBridge> bridge_;
    builder::engine::LanguageService::Options baseOptions_;
    State state_ = State::Offline;
    QString detail_;
    bool started_ = false;
    std::uint64_t nextServiceRevision_ = 0;
    std::uint64_t currentServiceRevision_ = 0;
    std::unordered_map<std::uint64_t, int> revisionSlots_;
    int syncedSlot_ = -1;
    std::uint64_t syncedDocumentId_ = 0;
    std::uint64_t syncedNativeRevision_ = 0;
    bool syncValid_ = false;
    bool syncFlushQueued_ = false;
    QTimer semanticTimer_;
    QTimer renderTimer_;
    struct PendingToken {
        size_t utf16Start = 0;
        size_t utf16End = 0;
        std::string type;
    };
    std::vector<PendingToken> pendingTokens_;
    bool hasPendingTokens_ = false;
};
