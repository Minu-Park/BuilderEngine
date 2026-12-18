// Language service tests against the real clangd through the public,
// Qt-free builder/engine/language.hpp API only. No Qt in this TU.
#include "builder/engine/language.hpp"
#include "test_support.hpp"

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <cstdio>
#endif

using namespace builder::engine;
namespace fs = std::filesystem;

namespace {

template <typename T>
struct ResultBox {
    std::mutex mutex;
    std::condition_variable cv;
    int calls = 0;
    std::optional<T> last;

    void deliver(T value) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++calls;
            last = std::move(value);
        }
        cv.notify_all();
    }

    bool wait(int ms) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::milliseconds(ms), [this] { return calls > 0; });
    }

    int callCount() {
        std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }
};

struct DiagInbox {
    struct Entry {
        std::uint64_t revision = 0;
        std::vector<builder::contracts::Diagnostic> diagnostics;
    };
    struct StateEntry {
        LanguageServiceState state = LanguageServiceState::Offline;
        std::string detail;
    };

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<Entry> entries;
    std::vector<StateEntry> states;

    void addDiagnostics(std::uint64_t revision, std::vector<builder::contracts::Diagnostic> diagnostics) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            entries.push_back(Entry{revision, std::move(diagnostics)});
        }
        cv.notify_all();
    }

    void addState(LanguageServiceState state, const std::string& detail) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            states.push_back(StateEntry{state, detail});
        }
        cv.notify_all();
    }

    bool waitFor(std::uint64_t revision,
                 const std::function<bool(const std::vector<builder::contracts::Diagnostic>&)>& match, int ms) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::milliseconds(ms), [&] {
            for (const Entry& entry : entries) {
                if (entry.revision == revision && match(entry.diagnostics)) return true;
            }
            return false;
        });
    }
};

BuildEnvironment makeEnvironment() {
    LibraryRegistry registry;
    BuildEnvironment environment = detectBuildEnvironment(ToolPaths{}, ToolchainDefaults{}, registry);
#if defined(_WIN32)
    if (environment.systemIncludeDirs.empty() && environment.isClangCl()) {
        // No detectable MSVC/SDK dirs: fall back to the plain clang++ driver
        // flags, which clangd resolves against its sibling toolchain.
        environment.compilerPath = "clang++";
        environment.compilerId = "Clang";
        environment.systemIncludeDirs.clear();
        environment.systemLibDirs.clear();
        environment.processEnvironment.clear();
    }
#endif
    return environment;
}

std::string clangdOnPathForTest() {
    const char* env = std::getenv("PATH");
    if (!env) return {};
#if defined(_WIN32)
    const char separator = ';';
    const char* names[] = {"clangd.exe", "clangd"};
#else
    const char separator = ':';
    const char* names[] = {"clangd"};
#endif
    const std::string pathValue(env);
    std::size_t start = 0;
    while (start <= pathValue.size()) {
        const std::size_t end = pathValue.find(separator, start);
        const std::string dir = pathValue.substr(start, end == std::string::npos ? std::string::npos : end - start);
        for (const char* name : names) {
            const fs::path candidate = dir.empty() ? fs::path(name) : fs::path(dir) / name;
            std::error_code ec;
            if (fs::is_regular_file(candidate, ec)) return utf8Path(candidate);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return {};
}

// clangd processes started by this test process only: ctest runs other
// suites' language servers in parallel, which must not be frozen or killed.
std::vector<long long> clangdPids() {
#if defined(_WIN32)
    const std::vector<long long> named = processIdsByExeName("clangd.exe");
    const std::vector<long long> children = childProcessIdsOf(static_cast<long long>(GetCurrentProcessId()));
    std::vector<long long> pids;
    for (long long pid : named) {
        for (long long child : children) {
            if (pid == child) {
                pids.push_back(pid);
                break;
            }
        }
    }
    return pids;
#else
    std::vector<long long> pids;
    // No -x: packaged clangd binaries are versioned (comm "clangd-18",
    // "clangd-22", ...), so an exact-name match finds nothing on Linux.
    const std::string command = "pgrep -P " + std::to_string(static_cast<long long>(getpid())) + " clangd 2>/dev/null";
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) return pids;
    char buffer[128];
    while (std::fgets(buffer, sizeof(buffer), pipe)) {
        try {
            pids.push_back(std::stoll(buffer));
        } catch (...) {
        }
    }
    pclose(pipe);
    return pids;
#endif
}

struct ServiceFixture {
    DiagInbox inbox;
    std::unique_ptr<LanguageService> service;

    std::unique_ptr<LanguageService> start(const fs::path& root, LanguageService::Options extra = {}) {
        LanguageService::Options options = std::move(extra);
        options.tools = ToolPaths{};
        options.environment = makeEnvironment();
        options.scratchDir = utf8Path(root);
        options.analysisFileName = "analysis.cpp";
        options.onDiagnostics = [this](std::uint64_t revision, std::vector<builder::contracts::Diagnostic> diagnostics) {
            inbox.addDiagnostics(revision, std::move(diagnostics));
        };
        options.onStateChanged = [this](LanguageServiceState state, const std::string& detail) {
            inbox.addState(state, detail);
        };
        std::string error;
        auto started = LanguageService::start(std::move(options), &error);
        if (!started) std::cerr << "language service start failed: " << error << "\n";
        return started;
    }
};

bool hasItem(const Completion& completion, const std::string& insertText) {
    for (const CompletionItem& item : completion.items) {
        const std::string candidates[] = {item.insertText, item.label};
        for (const std::string& candidate : candidates) {
            const std::size_t begin = candidate.find_first_not_of(' ');
            if (begin == std::string::npos) continue;
            const std::string trimmed = candidate.substr(begin);
            if (trimmed == insertText || trimmed == insertText + "()"
                || trimmed.rfind(insertText + "(", 0) == 0) {
                return true;
            }
        }
    }
    return false;
}

bool completionRetry(LanguageService& service, std::size_t offset, const std::string& prefix,
                     const std::function<bool(const Completion&)>& match, int timeoutMs, Completion* finalOut) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        auto box = std::make_shared<ResultBox<Completion>>();
        service.requestCompletion(offset, prefix, false, [box](Completion value) { box->deliver(std::move(value)); });
        if (!box->wait(5000)) return false;
        std::lock_guard<std::mutex> lock(box->mutex);
        if (finalOut && box->last) *finalOut = *box->last;
        if (box->last && box->last->status == ResultStatus::Ok && match(*box->last)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return false;
}

bool hoverRetry(LanguageService& service, std::size_t offset, const std::string& needle, int timeoutMs,
                Hover* finalOut) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        auto box = std::make_shared<ResultBox<Hover>>();
        service.requestHover(offset, [box](Hover value) { box->deliver(std::move(value)); });
        if (!box->wait(5000)) return false;
        std::lock_guard<std::mutex> lock(box->mutex);
        if (finalOut && box->last) *finalOut = *box->last;
        if (box->last && box->last->status == ResultStatus::Ok
            && box->last->text.find(needle) != std::string::npos) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return false;
}

void startFailureChecks() {
    const fs::path root = unicodeTempDir("langfail");
    ToolPaths missing;
    missing.languageServer = utf8Path(root / "no-such-clangd.exe");
    CHECK(findLanguageServer(missing).empty());

    LanguageService::Options options;
    options.tools = missing;
    options.environment = makeEnvironment();
    options.scratchDir = utf8Path(root);
    std::string error;
    auto service = LanguageService::start(std::move(options), &error);
    CHECK(service == nullptr);
    CHECK(!error.empty());

    const std::string onPath = clangdOnPathForTest();
    CHECK(!onPath.empty());
    if (!onPath.empty()) {
        ToolPaths explicitTools;
        explicitTools.languageServer = onPath;
        CHECK(findLanguageServer(explicitTools) == onPath);
    }
    fs::remove_all(root);
}

void identityChecks() {
    const fs::path root = unicodeTempDir("langid");
    ServiceFixture fixture;
    fixture.service = fixture.start(root);
    CHECK(fixture.service != nullptr);
    if (!fixture.service) return;
    LanguageService& service = *fixture.service;
    CHECK(service.state() == LanguageServiceState::Ready);

    // Diagnostics for an undefined symbol, at the exact source byte range.
    const std::string broken = "#include <vector>\nint main() { return undefined_symbol; }\n";
    const std::size_t symbolPos = broken.find("undefined_symbol");
    CHECK(symbolPos != std::string::npos);
    service.setDocument(broken, 1);
    const auto exactRange = [symbolPos](const std::vector<builder::contracts::Diagnostic>& diagnostics) {
        for (const builder::contracts::Diagnostic& d : diagnostics) {
            if (d.range.start == symbolPos && d.range.end == symbolPos + std::strlen("undefined_symbol")
                && d.message.find("undefined_symbol") != std::string::npos) {
                return true;
            }
        }
        return false;
    };
    CHECK(fixture.inbox.waitFor(1, exactRange, 20000));
    if (std::getenv("LANG_DEBUG")) {
        std::lock_guard<std::mutex> lock(fixture.inbox.mutex);
        for (const auto& entry : fixture.inbox.entries) {
            std::cerr << "diag rev=" << entry.revision << " count=" << entry.diagnostics.size() << "\n";
            for (const auto& d : entry.diagnostics)
                std::cerr << "  [" << d.range.start << "," << d.range.end << ") " << d.message << "\n";
        }
    }

    // Fixing the document yields an empty diagnostics list for the new revision.
    service.setDocument("int main() { return 0; }\n", 2);
    CHECK(fixture.inbox.waitFor(
        2, [](const std::vector<builder::contracts::Diagnostic>& d) { return d.empty(); }, 20000));
    if (std::getenv("LANG_DEBUG")) {
        std::lock_guard<std::mutex> lock(fixture.inbox.mutex);
        for (const auto& entry : fixture.inbox.entries) {
            std::cerr << "rev=" << entry.revision << " count=" << entry.diagnostics.size() << "\n";
            for (const auto& d : entry.diagnostics)
                std::cerr << "  [" << d.range.start << "," << d.range.end << ") " << d.message << "\n";
        }
    }

    // Completion with retry (clangd's completion index can lag diagnostics).
    const std::string completionDoc = "#include <vector>\nint main() { std::vec; return 0; }\n";
    service.setDocument(completionDoc, 3);
    CHECK(fixture.inbox.waitFor(
        3, [](const std::vector<builder::contracts::Diagnostic>&) { return true; }, 20000));
    const std::size_t vecOffset = completionDoc.find("std::vec") + std::strlen("std::vec");
    Completion completion;
    CHECK(completionRetry(service, vecOffset, "vec",
                          [](const Completion& c) { return hasItem(c, "vector"); }, 20000, &completion));
    CHECK(completion.status == ResultStatus::Ok);
    CHECK(completion.revision == 3);
    CHECK(completion.offset == vecOffset);

    // Signature help inside a call, and hover on the callee.
    const std::string signatureDoc =
        "#include <vector>\nint add(int a, int b) { return a + b; }\nint main() { return add(1, ); }\n";
    service.setDocument(signatureDoc, 4);
    CHECK(fixture.inbox.waitFor(
        4, [](const std::vector<builder::contracts::Diagnostic>&) { return true; }, 20000));
    const std::size_t callOffset = signatureDoc.find("add(1,");
    CHECK(callOffset != std::string::npos);
    const std::size_t signatureOffset = callOffset + std::strlen("add(1, ");

    bool signatureOk = false;
    SignatureHelp signatureHelp;
    const auto signatureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!signatureOk && std::chrono::steady_clock::now() < signatureDeadline) {
        auto box = std::make_shared<ResultBox<SignatureHelp>>();
        service.requestSignatureHelp(signatureOffset,
                                     [box](SignatureHelp v) { box->deliver(std::move(v)); });
        if (!box->wait(5000)) break;
        std::lock_guard<std::mutex> lock(box->mutex);
        if (box->last) signatureHelp = *box->last;
        signatureOk = box->last && box->last->status == ResultStatus::Ok && !box->last->label.empty();
        if (!signatureOk) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    CHECK(signatureOk);
    CHECK(signatureHelp.label.find("add") != std::string::npos);
    CHECK(signatureHelp.activeParameter == 1);
    CHECK(signatureHelp.parameterLabels.size() >= 2);

    bool hoverOk = false;
    Hover hover;
    const auto hoverDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!hoverOk && std::chrono::steady_clock::now() < hoverDeadline) {
        auto box = std::make_shared<ResultBox<Hover>>();
        service.requestHover(callOffset + 1, [box](Hover v) { box->deliver(std::move(v)); });
        if (!box->wait(5000)) break;
        std::lock_guard<std::mutex> lock(box->mutex);
        if (box->last) hover = *box->last;
        hoverOk = box->last && box->last->status == ResultStatus::Ok && !box->last->text.empty();
        if (!hoverOk) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    CHECK(hoverOk);
    CHECK(hover.text.find("add") != std::string::npos);

    // Stale: a newer revision lands before the response arrives.
    const std::string staleDoc = "#include <vector>\nint main() { std::vec; return 0; }\n";
    service.setDocument(staleDoc, 5);
    CHECK(fixture.inbox.waitFor(
        5, [](const std::vector<builder::contracts::Diagnostic>&) { return true; }, 20000));
    const std::size_t staleOffset = staleDoc.find("std::vec") + std::strlen("std::vec");
    auto staleBox = std::make_shared<ResultBox<Completion>>();
    service.requestCompletion(staleOffset, "vec", false,
                              [staleBox](Completion v) { staleBox->deliver(std::move(v)); });
    service.setDocument("#include <vector>\nint main() { std::vec; return 1; }\n", 6);
    CHECK(staleBox->wait(10000));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(staleBox->callCount() == 1);
    {
        std::lock_guard<std::mutex> lock(staleBox->mutex);
        CHECK(staleBox->last.has_value());
        if (staleBox->last) {
            CHECK(staleBox->last->status == ResultStatus::Stale);
            CHECK(staleBox->last->revision == 5);
            CHECK(staleBox->last->items.empty());
        }
    }

    // Superseded: two completion requests back to back on the current revision.
    auto first = std::make_shared<ResultBox<Completion>>();
    auto second = std::make_shared<ResultBox<Completion>>();
    service.requestCompletion(staleOffset, "vec", false,
                              [first](Completion v) { first->deliver(std::move(v)); });
    service.requestCompletion(staleOffset, "vec", false,
                              [second](Completion v) { second->deliver(std::move(v)); });
    CHECK(first->wait(10000));
    CHECK(second->wait(10000));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(first->callCount() == 1);
    CHECK(second->callCount() == 1);
    {
        std::lock_guard<std::mutex> lock(first->mutex);
        CHECK(first->last.has_value());
        if (first->last) CHECK(first->last->status == ResultStatus::Superseded);
    }
    {
        std::lock_guard<std::mutex> lock(second->mutex);
        CHECK(second->last.has_value());
        if (second->last) CHECK(second->last->status == ResultStatus::Ok);
    }

    fixture.service.reset();
    fs::remove_all(root);
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    for (;;) {
        const std::size_t newline = text.find('\n', start);
        if (newline == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, newline - start));
        start = newline + 1;
        if (start == text.size()) {
            lines.push_back("");
            break;
        }
    }
    return lines;
}

void sourceMapChecks() {
    const fs::path root = unicodeTempDir("langmap");
    auto indent = std::make_shared<std::atomic<int>>(4);
    auto builderCalls = std::make_shared<std::atomic<int>>(0);
    LanguageService::Options extra;
    extra.documentBuilder = [indent, builderCalls](std::string_view source) -> std::optional<AnalysisDocument> {
        builderCalls->fetch_add(1);
        const std::string pad(static_cast<std::size_t>(indent->load()), ' ');
        const std::vector<std::string> lines = splitLines(std::string(source));
        AnalysisDocument document;
        document.sourceMap.assign(lines.size(), SourceMapEntry{});
        std::vector<std::string> outLines;
        bool opened = false;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string& line = lines[i];
            // Includes and the free-function declaration stay at file scope;
            // every other line is wrapped into the generated function body.
            if (!opened && (line.rfind("#include", 0) == 0 || line.rfind("int helper", 0) == 0)) {
                document.sourceMap[i] = SourceMapEntry{static_cast<int>(outLines.size()), 0, 0, -1};
                outLines.push_back(line);
            } else {
                if (!opened) {
                    outLines.push_back("int wrapper() {");
                    opened = true;
                }
                // A "SKIP " prefix is not part of the analysis text: the
                // entry starts at source column 5, and (as in CodeEditor)
                // wrapper column = wrapperColumnOffset + source column.
                const int skipped = line.rfind("SKIP ", 0) == 0 ? 5 : 0;
                document.sourceMap[i] = SourceMapEntry{static_cast<int>(outLines.size()), indent->load() - skipped, skipped, -1};
                outLines.push_back(pad + line.substr(static_cast<std::size_t>(skipped)));
            }
        }
        if (!opened) outLines.push_back("int wrapper() {");
        outLines.push_back("}");
        std::string text;
        for (const std::string& line : outLines) {
            text += line;
            text += '\n';
        }
        document.text = std::move(text);
        return document;
    };

    ServiceFixture fixture;
    fixture.service = fixture.start(root, std::move(extra));
    CHECK(fixture.service != nullptr);
    if (!fixture.service) return;
    LanguageService& service = *fixture.service;

    const std::string source =
        "#include <vector>\n"
        "int helper(int value) { return value; }\n"
        "/* \xed\x95\x9c\xea\xb5\xad \xf0\x9f\x98\x80 */ int x = helper(3); undefined_symbol2; std::vec\n"
        "SKIP int y = undefined_three;\n";
    CHECK(source.find("helper(3)") != std::string::npos);
    service.setDocument(source, 1);
    CHECK(builderCalls->load() == 1);

    // Diagnostics map back through the wrapper indent and the multi-byte
    // prefix on the same line to the exact source bytes.
    const std::size_t undefinedPos = source.find("undefined_symbol2");
    CHECK(fixture.inbox.waitFor(
        1,
        [undefinedPos](const std::vector<builder::contracts::Diagnostic>& diagnostics) {
            for (const builder::contracts::Diagnostic& d : diagnostics) {
                if (d.range.start == undefinedPos
                    && d.range.end == undefinedPos + std::strlen("undefined_symbol2")
                    && d.message.find("undefined_symbol2") != std::string::npos) {
                    return true;
                }
            }
            return false;
        },
        20000));

    // A partial-line entry (sourceColumnStart > 0) maps back exactly too.
    const std::size_t threePos = source.find("undefined_three");
    CHECK(fixture.inbox.waitFor(
        1,
        [threePos](const std::vector<builder::contracts::Diagnostic>& diagnostics) {
            for (const builder::contracts::Diagnostic& d : diagnostics) {
                if (d.range.start == threePos && d.range.end == threePos + std::strlen("undefined_three")) return true;
            }
            return false;
        },
        20000));

    // Completion on the wrapped line (after Korean text and an emoji).
    const std::size_t vecOffset = source.find("std::vec") + std::strlen("std::vec");
    Completion completion;
    CHECK(completionRetry(service, vecOffset, "vec",
                          [](const Completion& c) { return hasItem(c, "vector"); }, 20000, &completion));
    CHECK(completion.revision == 1);
    CHECK(completion.offset == vecOffset);

    // Hover on the helper call maps back to the same source line.
    const std::size_t helperCall = source.find("helper(3)");
    Hover hover;
    CHECK(hoverRetry(service, helperCall + 1, "helper", 20000, &hover));
    if (std::getenv("LANG_DEBUG")) std::cerr << "sourceMap hover: " << hover.text << "\n";
    CHECK(hover.status == ResultStatus::Ok);
    CHECK(hover.text.find("helper") != std::string::npos);

    // Semantic tokens map back to exact source bytes.
    auto tokensBox = std::make_shared<ResultBox<SemanticTokens>>();
    service.requestSemanticTokens([tokensBox](SemanticTokens v) { tokensBox->deliver(std::move(v)); });
    CHECK(tokensBox->wait(10000));
    {
        std::lock_guard<std::mutex> lock(tokensBox->mutex);
        CHECK(tokensBox->last.has_value());
        if (tokensBox->last) {
            CHECK(tokensBox->last->status == ResultStatus::Ok);
            CHECK(tokensBox->last->revision == 1);
            bool foundHelper = false;
            for (const SemanticToken& token : tokensBox->last->tokens) {
                if (token.range.start == helperCall
                    && token.range.end == helperCall + std::strlen("helper")) {
                    foundHelper = true;
                }
            }
            CHECK(foundHelper);
        }
    }

    // A non-increasing revision is ignored before the builder runs.
    service.setDocument("int ignored() { return 0; }\n", 1);
    CHECK(builderCalls->load() == 1);

    // refreshDocument rebuilds under the same revision (new indent) and the
    // mapping still lands on the same source bytes.
    indent->store(8);
    service.refreshDocument();
    CHECK(builderCalls->load() == 2);
    Hover refreshedHover;
    CHECK(hoverRetry(service, helperCall + 1, "helper", 20000, &refreshedHover));
    CHECK(refreshedHover.status == ResultStatus::Ok);
    CHECK(refreshedHover.revision == 1);
    CHECK(refreshedHover.text.find("helper") != std::string::npos);

    fixture.service.reset();
    fs::remove_all(root);
}

void completionFilterAndCrashChecks() {
    const fs::path root = unicodeTempDir("langcrash");
    LanguageService::Options extra;
    extra.completionFilter = [](std::string_view insertText) { return insertText != "push_back"; };

    ServiceFixture fixture;
    fixture.service = fixture.start(root, std::move(extra));
    CHECK(fixture.service != nullptr);
    if (!fixture.service) return;
    LanguageService& service = *fixture.service;

    const std::string source = "#include <vector>\nint main() { std::vector<int> v; v.p }\n";
    service.setDocument(source, 1);
    CHECK(fixture.inbox.waitFor(
        1, [](const std::vector<builder::contracts::Diagnostic>&) { return true; }, 20000));
    const std::size_t pushOffset = source.find("v.p") + std::strlen("v.p");
    Completion completion;
    CHECK(completionRetry(service, pushOffset, "p",
                          [](const Completion& c) { return hasItem(c, "pop_back"); }, 20000, &completion));
    if (std::getenv("LANG_DEBUG")) {
        std::cerr << "filter completion status=" << static_cast<int>(completion.status)
                  << " items=" << completion.items.size() << "\n";
        for (const CompletionItem& item : completion.items)
            std::cerr << "  insert=" << item.insertText << " label=" << item.label << " kind=" << item.kind << "\n";
    }
    CHECK(!hasItem(completion, "push_back"));
    bool sawCallSyntax = false;
    for (const CompletionItem& item : completion.items) {
        if ((item.insertText == "pop_back()" || item.label == "pop_back") && item.callSyntax && item.kind == "Method") sawCallSyntax = true;
    }
    CHECK(sawCallSyntax);

    // Kill clangd mid-request: freeze it, queue a hover, kill it, resume.
    CHECK(waitUntil([&] { return !clangdPids().empty(); }, 5000));
    const std::vector<long long> pids = clangdPids();
    if (pids.empty()) {
        CHECK(false);
        fixture.service.reset();
        fs::remove_all(root);
        return;
    }
    const long long pid = pids.front();
    CHECK(freezeProcess(pid));
    auto hoverBox = std::make_shared<ResultBox<Hover>>();
    service.requestHover(source.find("main") + 1, [hoverBox](Hover v) { hoverBox->deliver(std::move(v)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(killProcessByPid(pid));
    resumeProcess(pid);
    CHECK(hoverBox->wait(10000));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(hoverBox->callCount() == 1);
    {
        std::lock_guard<std::mutex> lock(hoverBox->mutex);
        CHECK(hoverBox->last.has_value());
        if (hoverBox->last) CHECK(hoverBox->last->status == ResultStatus::Unavailable);
    }
    CHECK(waitUntil([&] { return service.state() == LanguageServiceState::Failed; }, 5000));

    // Requests after the crash complete once with Unavailable.
    auto afterBox = std::make_shared<ResultBox<Completion>>();
    service.requestCompletion(pushOffset, "push_", false,
                              [afterBox](Completion v) { afterBox->deliver(std::move(v)); });
    CHECK(afterBox->wait(10000));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(afterBox->callCount() == 1);
    {
        std::lock_guard<std::mutex> lock(afterBox->mutex);
        CHECK(afterBox->last.has_value());
        if (afterBox->last) CHECK(afterBox->last->status == ResultStatus::Unavailable);
    }

    fixture.service.reset();
    fs::remove_all(root);
}

void destroyWithPendingChecks() {
    const fs::path root = unicodeTempDir("langdestroy");
    ServiceFixture fixture;
    fixture.service = fixture.start(root);
    CHECK(fixture.service != nullptr);
    if (!fixture.service) return;

    const std::string source = "#include <vector>\nint main() { std::vec; return 0; }\n";
    fixture.service->setDocument(source, 1);
    CHECK(fixture.inbox.waitFor(
        1, [](const std::vector<builder::contracts::Diagnostic>&) { return true; }, 20000));

    CHECK(waitUntil([&] { return !clangdPids().empty(); }, 5000));
    const std::vector<long long> pids = clangdPids();
    CHECK(!pids.empty());
    if (pids.empty()) {
        fixture.service.reset();
        fs::remove_all(root);
        return;
    }
    CHECK(freezeProcess(fixture.service ? pids.front() : 0));
    auto box = std::make_shared<ResultBox<Completion>>();
    const std::size_t offset = source.find("std::vec") + std::strlen("std::vec");
    fixture.service->requestCompletion(offset, "vec", false,
                                       [box](Completion v) { box->deliver(std::move(v)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    // Destruction with a request pending: the callback still runs exactly
    // once, with Unavailable, before the destructor returns.
    fixture.service.reset();
    CHECK(box->callCount() == 1);
    {
        std::lock_guard<std::mutex> lock(box->mutex);
        CHECK(box->last.has_value());
        if (box->last) CHECK(box->last->status == ResultStatus::Unavailable);
    }
    CHECK(waitUntil([&] { return clangdPids().empty(); }, 5000));
    fs::remove_all(root);
}

} // namespace

int main() {
    startFailureChecks();
    identityChecks();
    sourceMapChecks();
    completionFilterAndCrashChecks();
    destroyWithPendingChecks();
    if (g_failures == 0) {
        std::cout << "language_tests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "language_tests: " << g_failures << " FAILED\n";
    return 1;
}
