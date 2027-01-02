// Language service tests against the real clangd through the public,
// Qt-free builder/engine/language.hpp API only. No Qt in this TU.
#include "builder/engine/language.hpp"
#include "test_support.hpp"

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <fstream>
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
    CHECK(removeTempDir(root));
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
    CHECK(removeTempDir(root));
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
    CHECK(removeTempDir(root));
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
        CHECK(removeTempDir(root));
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
    CHECK(removeTempDir(root));
}

// Smallest fake LSP server (python3): answers `initialize`, then behaves by
// the mode in `fake-mode.txt` in its working directory (the service scratch
// directory). `die-after-init` exits right after the initialize response,
// racing the service's Ready transition in LanguageService::start.
const char* fakeLspScript() {
    return "#!/usr/bin/env python3\n"
           "import sys, json, os\n"
           "def read_msg(f):\n"
           "    n = None\n"
           "    while True:\n"
           "        line = f.readline()\n"
           "        if not line:\n"
           "            return None\n"
           "        line = line.strip()\n"
           "        if not line:\n"
           "            if n is not None:\n"
           "                break\n"
           "            continue\n"
           "        if line.lower().startswith(b'content-length:'):\n"
           "            n = int(line.split(b':', 1)[1].strip())\n"
           "    body = f.read(n) if n else b''\n"
           "    return json.loads(body.decode('utf-8')) if body else {}\n"
           "def send(o):\n"
           "    b = json.dumps(o).encode('utf-8')\n"
           "    sys.stdout.buffer.write(b'Content-Length: %d\\r\\n\\r\\n' % len(b) + b)\n"
           "    sys.stdout.buffer.flush()\n"
           "mode = ''\n"
           "try:\n"
           "    with open('fake-mode.txt', 'r', encoding='utf-8') as fh:\n"
           "        mode = fh.read().strip()\n"
           "except OSError:\n"
           "    pass\n"
           "LEGEND = ['variable', 'type', 'class', 'association', 'parameter', 'function', 'method', 'enum', 'enumConstant', 'macro', 'namespace']\n"
           "def diag(line, c0, c1, message):\n"
           "    return {'range': {'start': {'line': line, 'character': c0}, 'end': {'line': line, 'character': c1}}, 'severity': 1, 'message': message, 'source': 'fake'}\n"
           "def publish(uri, version, diagnostics):\n"
           "    send({'jsonrpc': '2.0', 'method': 'textDocument/publishDiagnostics', 'params': {'uri': uri, 'version': version, 'diagnostics': diagnostics}})\n"
           "caps = {'positionEncoding': 'utf-8'}\n"
           "if mode == 'die-after-init':\n"
           "    # A multi-megabyte capabilities payload stretches the service's\n"
           "    # post-initialize parsing so the exit is handled (Failed) before\n"
           "    # the Ready transition on every scheduling outcome that matters.\n"
           "    caps = {'positionEncoding': 'utf-8', 'experimental': {'blob': 'x' * 4000000}}\n"
           "elif mode in ('tokens-utf16', 'wrapped-utf16'):\n"
           "    caps = {'positionEncoding': 'utf-16', 'semanticTokensProvider': {'legend': {'tokenTypes': LEGEND, 'tokenModifiers': []}}}\n"
           "elif mode == 'silent-first-start' and not os.path.exists('started.txt'):\n"
           "    # The first server of this directory reads but never answers.\n"
           "    open('started.txt', 'w').close()\n"
           "    while read_msg(sys.stdin.buffer) is not None:\n"
           "        pass\n"
           "    sys.exit(0)\n"
           "TOKEN_DATA = [2, 9999, 5, 0, 0, 1, 16, 5, 5, 0, 9996, 0, 3, 0, 0]\n"
           "while True:\n"
           "    msg = read_msg(sys.stdin.buffer)\n"
           "    if msg is None:\n"
           "        break\n"
           "    method = msg.get('method', '')\n"
           "    mid = msg.get('id')\n"
           "    if method == 'initialize':\n"
           "        send({'jsonrpc': '2.0', 'id': mid, 'result': {'capabilities': caps}})\n"
           "        if mode == 'die-after-init':\n"
           "            sys.stdout.buffer.flush()\n"
           "            os._exit(3)\n"
           "    elif method in ('textDocument/didOpen', 'textDocument/didChange'):\n"
           "        doc = msg.get('params', {}).get('textDocument', {})\n"
           "        uri = doc.get('uri', '')\n"
           "        version = doc.get('version', 0)\n"
           "        if mode == 'tokens-utf16':\n"
           "            publish(uri, version, [diag(1, 13, 27, 'undefined_name'), diag(2, 9999, 10004, 'past-end-of-line'), diag(9999, 0, 0, 'past-end-of-text')])\n"
           "        elif mode == 'wrapped-utf16':\n"
           "            publish(uri, version, [diag(3, 0, 3, 'hole'), diag(2, 13, 27, 'undefined_name')])\n"
           "    elif mid is not None:\n"
           "        data = TOKEN_DATA if mode == 'tokens-utf16' else []\n"
           "        result = {'data': data} if method == 'textDocument/semanticTokens/full' else None\n"
           "        send({'jsonrpc': '2.0', 'id': mid, 'result': result})\n";
}

bool writeFakeLsp(const fs::path& scriptPath) {
    std::ofstream out(scriptPath, std::ios::binary | std::ios::trunc);
    out << fakeLspScript();
    out.close();
    if (!out) return false;
    std::error_code ec;
    fs::permissions(scriptPath,
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec
                        | fs::perms::group_read | fs::perms::group_exec
                        | fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace, ec);
    return !ec;
}

// A clangd that dies during start must never be reported Ready. The exit
// races the Ready transition, so the assertion is the ordering invariant
// (callbacks in state order, never Ready after Failed, never a live Ready
// service over a dead process), repeated so the losing interleaving for the
// defect cannot hide behind a single lucky race.
void startFailureNeverReadyChecks() {
#if defined(_WIN32)
    std::cout << "startFailureNeverReadyChecks: skipped on Windows (fake LSP needs a python3 script)\n";
    return;
#else
    if (std::system("command -v python3 >/dev/null 2>&1") != 0) {
        std::cout << "startFailureNeverReadyChecks: skipped (python3 not found)\n";
        return;
    }
    const fs::path root = unicodeTempDir("langfakefail");
    const fs::path script = root / "fake-lsp.py";
    const bool fakeWritten = writeFakeLsp(script);
    CHECK(fakeWritten);
    if (!fakeWritten) {
        CHECK(removeTempDir(root));
        return;
    }
    writeFile(root / "fake-mode.txt", "die-after-init");
    for (int attempt = 0; attempt < 5; ++attempt) {
        DiagInbox inbox;
        LanguageService::Options options;
        options.tools.languageServer = utf8Path(script);
        options.environment = makeEnvironment();
        options.scratchDir = utf8Path(root);
        options.analysisFileName = "analysis.cpp";
        options.onDiagnostics = [&inbox](std::uint64_t revision,
                                         std::vector<builder::contracts::Diagnostic> diagnostics) {
            inbox.addDiagnostics(revision, std::move(diagnostics));
        };
        options.onStateChanged = [&inbox](LanguageServiceState state, const std::string& detail) {
            inbox.addState(state, detail);
        };
        std::string error;
        auto service = LanguageService::start(std::move(options), &error);
        const auto hasFailed = [&inbox] {
            std::lock_guard<std::mutex> lock(inbox.mutex);
            for (const auto& entry : inbox.states) {
                if (entry.state == LanguageServiceState::Failed) return true;
            }
            return false;
        };
        if (service) {
            // The process died either way; its Failed must follow promptly.
            CHECK(waitUntil(hasFailed, 5000));
        }
        // Let the dispatcher drain any callback posted just behind Failed.
        const auto snapshotStates = [&inbox] {
            std::vector<LanguageServiceState> states;
            std::lock_guard<std::mutex> lock(inbox.mutex);
            for (const auto& entry : inbox.states) states.push_back(entry.state);
            return states;
        };
        std::vector<LanguageServiceState> states = snapshotStates();
        for (int i = 0; i < 50; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::vector<LanguageServiceState> drained = snapshotStates();
            if (drained.size() == states.size()) break;
            states = std::move(drained);
        }
        bool sawFailed = false;
        bool readyAfterFailed = false;
        for (const LanguageServiceState state : states) {
            if (state == LanguageServiceState::Failed) sawFailed = true;
            if (state == LanguageServiceState::Ready && sawFailed) readyAfterFailed = true;
        }
        CHECK(sawFailed);
        CHECK(!readyAfterFailed);
        if (service) {
            CHECK(service->state() == LanguageServiceState::Failed);
            service.reset();
        }
    }
    CHECK(removeTempDir(root));
#endif
}

// A clangd that does not answer `initialize` in time is replaced by a second
// one, and the host sees only the Ready of that one.
void silentFirstServerIsReplaced() {
#if defined(_WIN32)
    std::cout << "silentFirstServerIsReplaced: skipped on Windows (fake LSP needs a python3 script)\n";
    return;
#else
    if (std::system("command -v python3 >/dev/null 2>&1") != 0) {
        std::cout << "silentFirstServerIsReplaced: skipped (python3 not found)\n";
        return;
    }
    const fs::path root = unicodeTempDir("langsilentfirst");
    const fs::path script = root / "fake-lsp.py";
    const bool fakeWritten = writeFakeLsp(script);
    CHECK(fakeWritten);
    if (!fakeWritten) {
        CHECK(removeTempDir(root));
        return;
    }
    writeFile(root / "fake-mode.txt", "silent-first-start");
    DiagInbox inbox;
    LanguageService::Options options;
    options.tools.languageServer = utf8Path(script);
    options.environment = makeEnvironment();
    options.scratchDir = utf8Path(root);
    options.analysisFileName = "analysis.cpp";
    options.onStateChanged = [&inbox](LanguageServiceState state, const std::string& detail) {
        inbox.addState(state, detail);
    };
    std::string error;
    auto service = LanguageService::start(std::move(options), &error);
    CHECK(fs::exists(root / "started.txt")); // the silent server did run
    CHECK(service != nullptr);
    CHECK(error.empty());
    if (service) {
        CHECK(service->state() == LanguageServiceState::Ready);
        service.reset();
    }
    {
        std::lock_guard<std::mutex> lock(inbox.mutex);
        CHECK(inbox.states.size() == 1);
        if (!inbox.states.empty()) CHECK(inbox.states.front().state == LanguageServiceState::Ready);
    }
    CHECK(removeTempDir(root));
#endif
}

// Mixed CRLF / non-ASCII document through the real clangd: diagnostic and
// semantic-token ranges land on exact source bytes.
void mixedLineEndingChecks() {
    const fs::path root = unicodeTempDir("langcrlf");
    ServiceFixture fixture;
    fixture.service = fixture.start(root);
    CHECK(fixture.service != nullptr);
    if (!fixture.service) return;
    LanguageService& service = *fixture.service;

    const std::string source =
        "#include <algorithm>\r\n"
        "// \xed\x95\x9c\xea\xb5\xad \xf0\x9f\x98\x80\r\n"
        "int broken = undefined_name;\r\n"
        "int good = 1;\r\n"
        "double d = std::clamp(good, 0, 2);\r\n";
    service.setDocument(source, 1);
    const std::size_t undefinedPos = source.find("undefined_name");
    CHECK(undefinedPos != std::string::npos);
    CHECK(fixture.inbox.waitFor(
        1,
        [undefinedPos](const std::vector<builder::contracts::Diagnostic>& diagnostics) {
            for (const builder::contracts::Diagnostic& d : diagnostics) {
                if (d.range.start == undefinedPos
                    && d.range.end == undefinedPos + std::strlen("undefined_name")) {
                    return true;
                }
            }
            return false;
        },
        20000));

    const std::size_t clampPos = source.find("clamp");
    CHECK(clampPos != std::string::npos);
    auto tokensBox = std::make_shared<ResultBox<SemanticTokens>>();
    service.requestSemanticTokens([tokensBox](SemanticTokens v) { tokensBox->deliver(std::move(v)); });
    CHECK(tokensBox->wait(20000));
    {
        std::lock_guard<std::mutex> lock(tokensBox->mutex);
        CHECK(tokensBox->last.has_value());
        if (tokensBox->last) {
            CHECK(tokensBox->last->status == ResultStatus::Ok);
            bool foundClamp = false;
            for (const SemanticToken& token : tokensBox->last->tokens) {
                if (token.range.start == clampPos && token.range.end == clampPos + 5) {
                    foundClamp = true;
                }
            }
            CHECK(foundClamp);
        }
    }
    fixture.service.reset();
    CHECK(removeTempDir(root));
}

std::size_t lineStartOf(const std::string& text, std::size_t line) {
    std::size_t start = 0;
    for (std::size_t i = 0; i < line; ++i) {
        const std::size_t newline = text.find('\n', start);
        if (newline == std::string::npos) return text.size();
        start = newline + 1;
    }
    return start;
}

std::size_t lineEndOf(const std::string& text, std::size_t line) {
    const std::size_t start = lineStartOf(text, line);
    const std::size_t newline = text.find('\n', start);
    return newline == std::string::npos ? text.size() : newline;
}

// Wrapper/token mapping through the fake LSP server (UTF-16 positions):
// exact ranges, a position past the end of a line (clamps to the line end),
// a position past the end of the text (dropped), and the generated-boundary
// clamp for an unmapped wrapper line in a wrapped document.
void fakeMappingChecks() {
#if defined(_WIN32)
    std::cout << "fakeMappingChecks: skipped on Windows (fake LSP needs a python3 script)\n";
    return;
#else
    if (std::system("command -v python3 >/dev/null 2>&1") != 0) {
        std::cout << "fakeMappingChecks: skipped (python3 not found)\n";
        return;
    }
    const fs::path root = unicodeTempDir("langfakemap");
    const fs::path script = root / "fake-lsp.py";
    const bool fakeWritten = writeFakeLsp(script);
    CHECK(fakeWritten);
    if (!fakeWritten) {
        CHECK(removeTempDir(root));
        return;
    }
    const std::string source =
        "// \xed\x95\x9c\xea\xb5\xad \xf0\x9f\x98\x80\r\n"
        "int broken = undefined_name;\r\n"
        "int good = 1;\r\n"
        "double d = std::clamp(good, 0, 2);\r\n";
    const std::size_t undefinedPos = source.find("undefined_name");
    const std::size_t clampPos = source.find("clamp");
    CHECK(undefinedPos != std::string::npos);
    CHECK(clampPos != std::string::npos);

    const auto startFake = [&root, &script](const std::string& mode, DiagInbox& inbox,
                                            LanguageService::Options extra = {}) {
        writeFile(root / "fake-mode.txt", mode);
        LanguageService::Options options = std::move(extra);
        options.tools.languageServer = utf8Path(script);
        options.environment = makeEnvironment();
        options.scratchDir = utf8Path(root);
        options.analysisFileName = "analysis.cpp";
        options.onDiagnostics = [&inbox](std::uint64_t revision,
                                         std::vector<builder::contracts::Diagnostic> diagnostics) {
            inbox.addDiagnostics(revision, std::move(diagnostics));
        };
        options.onStateChanged = [&inbox](LanguageServiceState state, const std::string& detail) {
            inbox.addState(state, detail);
        };
        std::string error;
        auto started = LanguageService::start(std::move(options), &error);
        if (!started) std::cerr << "fake language service start failed: " << error << "\n";
        return started;
    };

    {
        DiagInbox inbox;
        auto service = startFake("tokens-utf16", inbox);
        CHECK(service != nullptr);
        if (service) {
            service->setDocument(source, 1);
            const std::size_t line2End = lineEndOf(source, 2);
            CHECK(inbox.waitFor(
                1,
                [undefinedPos, line2End](const std::vector<builder::contracts::Diagnostic>& diagnostics) {
                    bool exact = false;
                    bool pastEndOfLine = false;
                    for (const builder::contracts::Diagnostic& d : diagnostics) {
                        if (d.range.start == undefinedPos
                            && d.range.end == undefinedPos + std::strlen("undefined_name")) {
                            exact = true;
                        }
                        if (d.range.start == line2End && d.range.end == line2End) pastEndOfLine = true;
                        if (d.message == "past-end-of-text") return false;
                    }
                    return exact && pastEndOfLine;
                },
                20000));
            auto tokensBox = std::make_shared<ResultBox<SemanticTokens>>();
            service->requestSemanticTokens([tokensBox](SemanticTokens v) { tokensBox->deliver(std::move(v)); });
            CHECK(tokensBox->wait(10000));
            {
                std::lock_guard<std::mutex> lock(tokensBox->mutex);
                CHECK(tokensBox->last.has_value());
                if (tokensBox->last) {
                    CHECK(tokensBox->last->status == ResultStatus::Ok);
                    CHECK(tokensBox->last->tokens.size() == 2);
                    bool foundClamp = false;
                    bool foundPastEnd = false;
                    for (const SemanticToken& token : tokensBox->last->tokens) {
                        if (token.range.start == clampPos && token.range.end == clampPos + 5
                            && token.type == "function") {
                            foundClamp = true;
                        }
                        if (token.range.start == line2End && token.range.end == line2End) {
                            foundPastEnd = true;
                        }
                    }
                    CHECK(foundClamp);
                    CHECK(foundPastEnd);
                }
            }
            service.reset();
        }
    }

    {
        // Wrapped document: one prologue line, and source line 2 present in
        // the analysis text but unmapped (invalid entry).
        LanguageService::Options extra;
        extra.documentBuilder = [](std::string_view text) -> std::optional<AnalysisDocument> {
            const std::vector<std::string> lines = splitLines(std::string(text));
            AnalysisDocument document;
            document.sourceMap.assign(lines.size(), SourceMapEntry{});
            std::vector<std::string> outLines;
            outLines.push_back("// prologue");
            for (std::size_t i = 0; i < lines.size(); ++i) {
                if (i != 2) {
                    document.sourceMap[i] =
                        SourceMapEntry{static_cast<int>(outLines.size()), 0, 0, -1};
                }
                outLines.push_back(lines[i]);
            }
            std::string joined;
            for (const std::string& line : outLines) {
                joined += line;
                joined += '\n';
            }
            document.text = std::move(joined);
            return document;
        };
        DiagInbox inbox;
        auto service = startFake("wrapped-utf16", inbox, std::move(extra));
        CHECK(service != nullptr);
        if (service) {
            service->setDocument(source, 1);
            const std::size_t line1End = lineEndOf(source, 1);
            CHECK(inbox.waitFor(
                1,
                [undefinedPos, line1End](const std::vector<builder::contracts::Diagnostic>& diagnostics) {
                    bool hole = false;
                    bool exact = false;
                    for (const builder::contracts::Diagnostic& d : diagnostics) {
                        if (d.message == "hole" && d.range.start == line1End && d.range.end == line1End) {
                            hole = true;
                        }
                        if (d.message == "undefined_name" && d.range.start == undefinedPos
                            && d.range.end == undefinedPos + std::strlen("undefined_name")) {
                            exact = true;
                        }
                    }
                    return hole && exact;
                },
                20000));
            service.reset();
        }
    }
    CHECK(removeTempDir(root));
#endif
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
        CHECK(removeTempDir(root));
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
    CHECK(removeTempDir(root));
}

// A host may destroy the service from one of its callbacks. The pending
// request still completes exactly once before the destructor returns, and the
// dispatcher thread touches no freed state afterwards.
void destroyInCallbackChecks() {
    const fs::path root = unicodeTempDir("langselfdestroy");
    ServiceFixture fixture;
    fixture.service = fixture.start(root);
    CHECK(fixture.service != nullptr);
    if (!fixture.service) return;

    const std::string source = "#include <vector>\nint main() { std::vec; return 0; }\n";
    fixture.service->setDocument(source, 1);
    CHECK(fixture.inbox.waitFor(
        1, [](const std::vector<builder::contracts::Diagnostic>&) { return true; }, 20000));

    auto pending = std::make_shared<ResultBox<Hover>>();
    auto outer = std::make_shared<ResultBox<Completion>>();
    std::atomic<int> callsAtReturn{-1};
    // An unmapped offset completes at once, from the dispatcher thread.
    fixture.service->requestCompletion(source.size() + 100, "", false, [&, pending, outer](Completion value) {
        // Superseded and still-pending requests both have to complete.
        fixture.service->requestHover(0, [pending](Hover v) { pending->deliver(std::move(v)); });
        fixture.service->requestHover(1, [pending](Hover v) { pending->deliver(std::move(v)); });
        fixture.service.reset();
        callsAtReturn = pending->callCount();
        outer->deliver(std::move(value));
    });
    CHECK(outer->wait(20000));
    CHECK(callsAtReturn.load() == 2);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(pending->callCount() == 2);
    CHECK(outer->callCount() == 1);
    CHECK(waitUntil([&] { return clangdPids().empty(); }, 5000));
    CHECK(removeTempDir(root));
}

} // namespace

int main() {
    startFailureChecks();
    identityChecks();
    sourceMapChecks();
    completionFilterAndCrashChecks();
    startFailureNeverReadyChecks();
    silentFirstServerIsReplaced();
    mixedLineEndingChecks();
    fakeMappingChecks();
    destroyWithPendingChecks();
    destroyInCallbackChecks();
    if (g_failures == 0) {
        std::cout << "language_tests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "language_tests: " << g_failures << " FAILED\n";
    return 1;
}
