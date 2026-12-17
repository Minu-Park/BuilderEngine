#pragma once

// Native JSON-RPC/LSP session over a child process (e.g. clangd).
// Public header: std only; JSON payloads are UTF-8 strings.
//
// Threading contract
// - All public methods are thread-safe and never block on the server, except
//   close() (bounded by shutdownTimeout + terminateGrace).
// - Handlers (responses, notifications, exit) run on the session's own worker
//   thread, never under an internal lock. They may call request/notify/cancel.
// - close() and the destructor must not be called from a handler.
// - After close() returns, no handler of this session runs again.
//
// Completion contract
// - Each accepted request gets at most one response handler call:
//   the server's result/error, or {ok=false, "server exited"} if the server
//   dies first. cancel(id) and close() drop the handler without calling it.

#include "builder/engine/process.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace builder::engine {

struct LspResponse {
    bool ok = false;
    std::string resultJson;    // raw "result" value when ok
    int errorCode = 0;         // JSON-RPC error code when !ok (0: transport)
    std::string errorMessage;
};

class LspSession {
public:
    using ResponseHandler = std::function<void(const LspResponse&)>;
    using NotificationHandler = std::function<void(const std::string& method, const std::string& paramsJson)>;
    using ExitHandler = std::function<void(ProcessStatus status, int exitCode)>;

    struct Options {
        ProcessSpec process;                      // timeout is ignored
        NotificationHandler onNotification;
        ExitHandler onExit;                       // unexpected exit only
        std::chrono::milliseconds shutdownTimeout{1000};
    };

    static std::unique_ptr<LspSession> start(Options options, std::string* error = nullptr);
    ~LspSession();

    LspSession(const LspSession&) = delete;
    LspSession& operator=(const LspSession&) = delete;

    // Returns the request id (> 0), or 0 when the session is closed/exited.
    long long request(const std::string& method, const std::string& paramsJson, ResponseHandler handler);
    void notify(const std::string& method, const std::string& paramsJson);
    // Drops the handler (it will not run) and sends $/cancelRequest.
    void cancel(long long id);
    // shutdown/exit handshake, then process-tree termination.
    void close();

    long long processId() const;
    bool isRunning() const;
    std::size_t pendingRequests() const;

private:
    struct Impl;
    explicit LspSession(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace builder::engine
