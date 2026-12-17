#include "platform/lsp.hpp"

#include "process_internal.hpp"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace builder::platform {

namespace {

std::string frame(const std::string& body) {
    return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

std::string jsonString(const std::string& text) {
    // Method names are ASCII identifiers; escape defensively anyway.
    const QByteArray encoded = QJsonDocument(QJsonObject{{"s", detail::qs(text)}}).toJson(QJsonDocument::Compact);
    // {"s":"..."} -> "..."
    return std::string(encoded.constData() + 5, std::size_t(encoded.size() - 6));
}

std::string paramsOrNull(const std::string& params) { return params.empty() ? std::string("null") : params; }

std::string rawJson(const QJsonValue& value) {
    if (value.isObject()) return QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact).toStdString();
    if (value.isArray()) return QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact).toStdString();
    // Scalars: wrap and unwrap.
    const QByteArray wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return std::string(wrapped.constData() + 1, std::size_t(wrapped.size() - 2));
}

} // namespace

struct LspSession::Impl {
    Options options;
    std::thread worker;
    std::thread::id workerId;

    mutable std::mutex mutex;
    std::deque<std::string> outgoing;
    std::unordered_map<long long, ResponseHandler> pending;
    bool accepting = true;            // false once closing or exited

    std::atomic<long long> nextId{1};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> running{false};
    std::atomic<long long> pid{0};
    bool closed = false;              // guarded by closeMutex
    std::mutex closeMutex;

    std::mutex startMutex;
    std::condition_variable startCv;
    bool startDone = false;
    std::string startError;

    void enqueue(std::string message) {
        std::lock_guard<std::mutex> lock(mutex);
        outgoing.push_back(std::move(message));
    }

    void failAllPending(const char* reason) {
        std::unordered_map<long long, ResponseHandler> orphaned;
        {
            std::lock_guard<std::mutex> lock(mutex);
            accepting = false;
            orphaned.swap(pending);
        }
        LspResponse response;
        response.ok = false;
        response.errorMessage = reason;
        for (auto& [id, handler] : orphaned) {
            if (handler) handler(response);
        }
    }

    // Extracts complete Content-Length frames from `buffer`.
    static bool nextMessage(QByteArray& buffer, QByteArray& body) {
        const int headerEnd = int(buffer.indexOf("\r\n\r\n"));
        if (headerEnd < 0) return false;
        long long length = -1;
        for (const QByteArray& line : buffer.left(headerEnd).split('\n')) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.toLower().startsWith("content-length:")) {
                length = trimmed.mid(15).trimmed().toLongLong();
            }
        }
        if (length < 0) {               // malformed header: drop it
            buffer.remove(0, headerEnd + 4);
            return false;
        }
        if (buffer.size() < headerEnd + 4 + length) return false;
        body = buffer.mid(headerEnd + 4, length);
        buffer.remove(0, headerEnd + 4 + length);
        return true;
    }

    void dispatch(const QByteArray& body, QProcess& process) {
        const QJsonObject message = QJsonDocument::fromJson(body).object();
        const bool hasId = message.contains(QStringLiteral("id"));
        const bool hasMethod = message.contains(QStringLiteral("method"));
        if (hasId && !hasMethod) {
            const long long id = message.value(QStringLiteral("id")).toVariant().toLongLong();
            ResponseHandler handler;
            {
                std::lock_guard<std::mutex> lock(mutex);
                auto it = pending.find(id);
                if (it == pending.end()) return;   // cancelled or unknown: drop
                handler = std::move(it->second);
                pending.erase(it);
            }
            LspResponse response;
            if (message.contains(QStringLiteral("error"))) {
                const QJsonObject error = message.value(QStringLiteral("error")).toObject();
                response.ok = false;
                response.errorCode = error.value(QStringLiteral("code")).toInt();
                response.errorMessage = error.value(QStringLiteral("message")).toString().toStdString();
            } else {
                response.ok = true;
                response.resultJson = rawJson(message.value(QStringLiteral("result")));
            }
            if (handler) handler(response);   // worker thread, no lock held
            return;
        }
        if (hasId && hasMethod) {
            // Server-to-client request (e.g. workDoneProgress/create): reply null.
            const std::string id = rawJson(message.value(QStringLiteral("id")));
            const std::string reply = frame("{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":null}");
            process.write(reply.data(), qint64(reply.size()));
            return;
        }
        if (hasMethod && options.onNotification) {
            options.onNotification(message.value(QStringLiteral("method")).toString().toStdString(),
                                   rawJson(message.value(QStringLiteral("params"))));
        }
    }

    void flush(QProcess& process) {
        std::deque<std::string> batch;
        {
            std::lock_guard<std::mutex> lock(mutex);
            batch.swap(outgoing);
        }
        for (const std::string& message : batch) process.write(message.data(), qint64(message.size()));
        if (process.bytesToWrite() > 0) process.waitForBytesWritten(0);
    }

    void gracefulShutdown(QProcess& process, QByteArray& buffer) {
        const long long id = nextId++;
        const std::string request = frame("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id)
                                          + ",\"method\":\"shutdown\",\"params\":null}");
        process.write(request.data(), qint64(request.size()));
        QElapsedTimer clock;
        clock.start();
        bool acknowledged = false;
        while (!acknowledged && process.state() != QProcess::NotRunning
               && clock.elapsed() < options.shutdownTimeout.count()) {
            process.waitForReadyRead(10);
            buffer += process.readAllStandardOutput();
            process.readAllStandardError();
            QByteArray body;
            while (nextMessage(buffer, body)) {
                const QJsonObject message = QJsonDocument::fromJson(body).object();
                if (!message.contains(QStringLiteral("method"))
                    && message.value(QStringLiteral("id")).toVariant().toLongLong() == id) {
                    acknowledged = true;   // other traffic is discarded: no handlers while closing
                }
            }
        }
        if (acknowledged) {
            const std::string exit = frame("{\"jsonrpc\":\"2.0\",\"method\":\"exit\",\"params\":null}");
            process.write(exit.data(), qint64(exit.size()));
            process.waitForBytesWritten(100);
            process.waitForFinished(int(options.shutdownTimeout.count()));
        }
        detail::terminateTree(process, pid.load(), options.process.terminateGrace);
    }

    void run() {
        QProcess process;
        detail::configure(process, options.process);
        process.start(QIODevice::ReadWrite);
        const bool started = process.waitForStarted(10000);
        {
            std::lock_guard<std::mutex> lock(startMutex);
            if (started) {
                pid = process.processId();
                running = true;
            } else {
                startError = process.errorString().toStdString();
            }
            startDone = true;
        }
        startCv.notify_all();
        if (!started) return;

        QByteArray buffer;
        while (!stopRequested.load()) {
            flush(process);
            process.waitForReadyRead(10);
            buffer += process.readAllStandardOutput();
            process.readAllStandardError();   // drained; clangd logs are not retained
            QByteArray body;
            while (!stopRequested.load() && nextMessage(buffer, body)) dispatch(body, process);
            if (process.state() == QProcess::NotRunning) {
                running = false;
                detail::killGroup(pid.load());
                failAllPending("server exited");
                if (options.onExit) {
                    options.onExit(process.exitStatus() == QProcess::CrashExit ? ProcessStatus::Crashed
                                                                               : ProcessStatus::Exited,
                                   process.exitCode());
                }
                return;
            }
        }
        // close(): no handler runs from here on.
        {
            std::lock_guard<std::mutex> lock(mutex);
            accepting = false;
            pending.clear();
            outgoing.clear();
        }
        gracefulShutdown(process, buffer);
        running = false;
    }
};

LspSession::LspSession(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<LspSession> LspSession::start(Options options, std::string* error) {
    auto impl = std::make_unique<Impl>();
    impl->options = std::move(options);
    Impl* raw = impl.get();
    raw->worker = std::thread([raw] { raw->run(); });
    raw->workerId = raw->worker.get_id();
    std::unique_lock<std::mutex> lock(raw->startMutex);
    raw->startCv.wait(lock, [raw] { return raw->startDone; });
    if (!raw->running.load()) {
        if (error) *error = raw->startError;
        lock.unlock();
        raw->worker.join();
        return nullptr;
    }
    lock.unlock();
    return std::unique_ptr<LspSession>(new LspSession(std::move(impl)));
}

LspSession::~LspSession() { close(); }

long long LspSession::request(const std::string& method, const std::string& paramsJson, ResponseHandler handler) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->accepting) return 0;
    const long long id = impl_->nextId++;
    impl_->pending.emplace(id, std::move(handler));
    impl_->outgoing.push_back(frame("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"method\":"
                                    + jsonString(method) + ",\"params\":" + paramsOrNull(paramsJson) + "}"));
    return id;
}

void LspSession::notify(const std::string& method, const std::string& paramsJson) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->accepting) return;
    impl_->outgoing.push_back(frame("{\"jsonrpc\":\"2.0\",\"method\":" + jsonString(method)
                                    + ",\"params\":" + paramsOrNull(paramsJson) + "}"));
}

void LspSession::cancel(long long id) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->pending.erase(id) == 0 || !impl_->accepting) return;
    impl_->outgoing.push_back(frame("{\"jsonrpc\":\"2.0\",\"method\":\"$/cancelRequest\",\"params\":{\"id\":"
                                    + std::to_string(id) + "}}"));
}

void LspSession::close() {
    if (std::this_thread::get_id() == impl_->workerId) {
        std::fprintf(stderr, "LspSession::close() called from a handler; contract violation\n");
        std::abort();
    }
    std::lock_guard<std::mutex> lock(impl_->closeMutex);
    if (impl_->closed) return;
    impl_->stopRequested = true;
    if (impl_->worker.joinable()) impl_->worker.join();
    impl_->closed = true;
}

long long LspSession::processId() const { return impl_->pid.load(); }
bool LspSession::isRunning() const { return impl_->running.load(); }
std::size_t LspSession::pendingRequests() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->pending.size();
}

} // namespace builder::platform
