// Platform clangd session tests against the real clangd. No Qt in this TU.
#include "platform/lsp.hpp"
#include "test_support.hpp"

#include <atomic>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <vector>

using namespace builder::engine;
namespace fs = std::filesystem;

namespace {

std::string fileUri(const fs::path& path) {
    static const char* hex = "0123456789ABCDEF";
    std::string out = "file://";
    const std::string utf8 = utf8Path(path);
    // Windows absolute paths need the empty-host form file:///C:/...
    if (utf8.size() > 1 && utf8[1] == ':') out = "file:///";
    // URIs carry UTF-8 bytes; on Windows path.string() would give ANSI bytes.
    for (unsigned char c : utf8) {
        if (std::isalnum(c) || c == '/' || c == '\\' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') out += char(c == '\\' ? '/' : c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        default: out += c;
        }
    }
    return out;
}

struct Inbox {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::pair<std::string, std::string>> notifications;
    std::atomic<int> exits{0};

    bool waitFor(const std::function<bool(const std::string&, const std::string&)>& match, int ms, std::string* params = nullptr) {
        std::unique_lock<std::mutex> lock(mutex);
        const bool ok = cv.wait_for(lock, std::chrono::milliseconds(ms), [&] {
            for (auto& [m, p] : notifications) if (match(m, p)) { if (params) *params = p; return true; }
            return false;
        });
        return ok;
    }
};

struct Waiter {
    std::mutex mutex;
    std::condition_variable cv;
    int calls = 0;
    LspResponse last;
    void operator()(const LspResponse& r) {
        { std::lock_guard<std::mutex> lock(mutex); ++calls; last = r; }
        cv.notify_all();
    }
    bool wait(int ms) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::milliseconds(ms), [&] { return calls > 0; });
    }
};

std::unique_ptr<LspSession> startClangd(const fs::path& root, Inbox& inbox) {
    LspSession::Options options;
    options.process.program = "clangd";
    options.process.arguments = {"--log=error", "--background-index=false"};
    options.process.workingDirectory = utf8Path(root);
    options.onNotification = [&inbox](const std::string& method, const std::string& params) {
        { std::lock_guard<std::mutex> lock(inbox.mutex); inbox.notifications.emplace_back(method, params); }
        inbox.cv.notify_all();
    };
    options.onExit = [&inbox](ProcessStatus, int) { ++inbox.exits; inbox.cv.notify_all(); };
    std::string error;
    auto session = LspSession::start(std::move(options), &error);
    if (!session) std::cerr << "clangd start failed: " << error << "\n";
    return session;
}

bool initialize(LspSession& session, const fs::path& root) {
    auto w = std::make_shared<Waiter>();
    session.request("initialize",
                    "{\"processId\":null,\"rootUri\":\"" + fileUri(root) + "\",\"capabilities\":{\"textDocument\":"
                    "{\"publishDiagnostics\":{\"versionSupport\":true},\"completion\":{\"completionItem\":{}}}}}",
                    [w](const LspResponse& r) { (*w)(r); });
    if (!w->wait(15000) || !w->last.ok) return false;
    session.notify("initialized", "{}");
    return w->last.resultJson.find("completionProvider") != std::string::npos;
}

void didOpen(LspSession& s, const std::string& uri, int version, const std::string& text) {
    s.notify("textDocument/didOpen", "{\"textDocument\":{\"uri\":\"" + uri + "\",\"languageId\":\"cpp\",\"version\":"
             + std::to_string(version) + ",\"text\":\"" + jsonEscape(text) + "\"}}");
}

void didChange(LspSession& s, const std::string& uri, int version, const std::string& text) {
    s.notify("textDocument/didChange", "{\"textDocument\":{\"uri\":\"" + uri + "\",\"version\":" + std::to_string(version)
             + "},\"contentChanges\":[{\"text\":\"" + jsonEscape(text) + "\"}]}");
}

void dumpInbox(Inbox& inbox) {
    if (!std::getenv("LSP_DEBUG")) return;
    std::lock_guard<std::mutex> lock(inbox.mutex);
    for (auto& [method, params] : inbox.notifications)
        std::cerr << "notif " << method << " " << params.substr(0, 1000) << "\n";
}

auto diagnosticsFor(const std::string& uri, int version) {
    return [uri, version](const std::string& method, const std::string& params) {
        return method == "textDocument/publishDiagnostics" && params.find(uri) != std::string::npos
            && params.find("\"version\":" + std::to_string(version)) != std::string::npos;
    };
}

void diagnosticsCompletionAndVersions() {
    const fs::path root = unicodeTempDir("lsp");
    writeFile(root / "compile_flags.txt", "-std=c++17\n");
    const fs::path file = root / pathFromUtf8("스크립트.cpp");
    const std::string uri = fileUri(file);
    writeFile(file, "");
    Inbox inbox;
    auto session = startClangd(root, inbox);
    CHECK(session != nullptr);
    if (!session) return;
    CHECK(initialize(*session, root));

    didOpen(*session, uri, 1, "#include <vector>\nint main() { return undefined_symbol; }\n");
    std::string params;
    CHECK(inbox.waitFor(diagnosticsFor(uri, 1), 20000, &params));
    dumpInbox(inbox);
    CHECK(params.find("undefined_symbol") != std::string::npos);

    didChange(*session, uri, 2, "#include <vector>\nint main() { std::vec }\n");
    std::string v2;
    CHECK(inbox.waitFor(diagnosticsFor(uri, 2), 20000, &v2));
    dumpInbox(inbox);
    if (std::getenv("LSP_DEBUG")) std::cerr << "v2 diagnostics: " << v2.substr(0, 800) << "\n";

    // Diagnostics can arrive before clangd's completion index for the new
    // version is ready, so retry the completion request for a while.
    bool completed = false;
    LspResponse lastCompletion;
    const auto completionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!completed && std::chrono::steady_clock::now() < completionDeadline) {
        auto completion = std::make_shared<Waiter>();
        session->request("textDocument/completion",
                         "{\"textDocument\":{\"uri\":\"" + uri + "\"},\"position\":{\"line\":1,\"character\":21}}",
                         [completion](const LspResponse& r) { (*completion)(r); });
        if (!completion->wait(5000)) break;
        lastCompletion = completion->last;
        completed = completion->last.ok && completion->last.resultJson.find("\"vector\"") != std::string::npos;
        if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    CHECK(completed);
    if (!completed)
        std::cerr << "completion: ok=" << lastCompletion.ok << " " << lastCompletion.errorMessage << " "
                  << lastCompletion.resultJson.substr(0, 600) << "\n";

    // A fixed document yields empty diagnostics tagged with its own version.
    didChange(*session, uri, 3, "int main() { return 0; }\n");
    CHECK(inbox.waitFor([&](const std::string& m, const std::string& p) {
        return diagnosticsFor(uri, 3)(m, p) && p.find("\"diagnostics\":[]") != std::string::npos;
    }, 20000));

    // Cancelled request: handler never runs.
    auto cancelled = std::make_shared<Waiter>();
    const long long id = session->request("textDocument/hover",
        "{\"textDocument\":{\"uri\":\"" + uri + "\"},\"position\":{\"line\":0,\"character\":5}}",
        [cancelled](const LspResponse& r) { (*cancelled)(r); });
    CHECK(id > 0);
    session->cancel(id);
    CHECK(!cancelled->wait(1500));
    CHECK(session->pendingRequests() == 0);

    // Teardown with a pending request: close returns, the handler never runs,
    // and clangd is gone.
    auto pendingAtClose = std::make_shared<Waiter>();
    session->request("textDocument/completion",
                     "{\"textDocument\":{\"uri\":\"" + uri + "\"},\"position\":{\"line\":0,\"character\":12}}",
                     [pendingAtClose](const LspResponse& r) { (*pendingAtClose)(r); });
    const long long pid = session->processId();
    const auto before = std::chrono::steady_clock::now();
    session->close();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(3));
    size_t notificationsAtClose; { std::lock_guard<std::mutex> l(inbox.mutex); notificationsAtClose = inbox.notifications.size(); }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(pendingAtClose->calls == 0);
    { std::lock_guard<std::mutex> l(inbox.mutex); CHECK(inbox.notifications.size() == notificationsAtClose); }
    CHECK(inbox.exits == 0);                         // orderly close is not an "unexpected exit"
    CHECK(waitUntil([&] { return !pidAlive(pid); }, 2000));
    CHECK(session->request("shutdown", "", [](const LspResponse&) {}) == 0);
    session.reset();
    CHECK(removeTempDir(root));
}

void serverCrashFailsPendingExactlyOnce() {
    const fs::path root = unicodeTempDir("crash");
    writeFile(root / "compile_flags.txt", "-std=c++17\n");
    Inbox inbox;
    auto session = startClangd(root, inbox);
    CHECK(session != nullptr);
    if (!session) return;
    CHECK(initialize(*session, root));
    // Stop clangd so a request cannot be answered, queue one, then kill it.
    // (POSIX: SIGSTOP/SIGKILL. Windows: suspend all threads, then terminate.)
    CHECK(freezeProcess(session->processId()));
    auto orphan = std::make_shared<Waiter>();
    session->request("workspace/symbol", "{\"query\":\"x\"}", [orphan](const LspResponse& r) { (*orphan)(r); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(killProcessByPid(session->processId()));
    resumeProcess(session->processId());
    CHECK(orphan->wait(5000));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(orphan->calls == 1);
    CHECK(!orphan->last.ok && orphan->last.errorMessage == "server exited");
    CHECK(waitUntil([&] { return inbox.exits.load() == 1; }, 2000));
    CHECK(!session->isRunning());
    CHECK(session->request("x", "", [](const LspResponse&) {}) == 0);
    session->close();
    CHECK(removeTempDir(root));
}

} // namespace

int main() {
    diagnosticsCompletionAndVersions();
    serverCrashFailsPendingExactlyOnce();
    if (g_failures == 0) {
        std::cout << "lsp_tests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "lsp_tests: " << g_failures << " FAILED\n";
    return 1;
}
