// Script layer + language service against the real clangd: the script
// codegen's source map (CodeEditor column convention, partial-line parameter
// entries) must bring diagnostics and hovers back to exact script bytes.
#include "builder/engine/language.hpp"
#include "builder/script/build.hpp"
#include "test_support.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace builder::engine;
using namespace builder::script;
namespace fs = std::filesystem;

namespace {

struct Inbox {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::pair<std::uint64_t, std::vector<builder::contracts::Diagnostic>>> published;

    bool waitFor(std::uint64_t revision, std::size_t start, std::size_t end, int timeoutMs) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            for (const auto& [rev, diagnostics] : published) {
                if (rev != revision) continue;
                for (const auto& d : diagnostics)
                    if (d.range.start == start && d.range.end == end) return true;
            }
            return false;
        });
    }
};

std::optional<Hover> hoverUntil(LanguageService& service, std::size_t offset, const std::string& needle) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::optional<Hover> last;
    while (std::chrono::steady_clock::now() < deadline) {
        auto mutex = std::make_shared<std::mutex>();
        auto cv = std::make_shared<std::condition_variable>();
        auto result = std::make_shared<std::optional<Hover>>();
        service.requestHover(offset, [mutex, cv, result](Hover hover) {
            { std::lock_guard<std::mutex> lock(*mutex); *result = std::move(hover); }
            cv->notify_all();
        });
        std::unique_lock<std::mutex> lock(*mutex);
        if (!cv->wait_for(lock, std::chrono::seconds(5), [&] { return result->has_value(); })) return last;
        last = **result;
        if (last->status == ResultStatus::Ok && last->text.find(needle) != std::string::npos) return last;
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return last;
}

void scriptDiagnosticsAndHoverMapThroughCodegen() {
    const fs::path root = unicodeTempDir("script-lang");
    LibraryRegistry registry;
    const ScriptEnvironment environment = detectScriptEnvironment(ToolPaths{}, ToolchainDefaults{}, registry);

    auto inbox = std::make_shared<Inbox>();
    LanguageService::Options options;
    options.environment = environment.build;
    options.scratchDir = utf8Path(root);
    options.documentBuilder = analysisDocumentBuilder(environment.capabilities);
    options.completionFilter = analysisCompletionFilter();
    options.onDiagnostics = [inbox](std::uint64_t revision, std::vector<builder::contracts::Diagnostic> diagnostics) {
        { std::lock_guard<std::mutex> lock(inbox->mutex); inbox->published.emplace_back(revision, std::move(diagnostics)); }
        inbox->cv.notify_all();
    };
    std::string error;
    auto service = LanguageService::start(std::move(options), &error);
    CHECK(service != nullptr);
    if (!service) {
        std::cerr << "start failed: " << error << "\n";
        return;
    }

    // Parameter declaration (partial-line source map entry), a line with
    // Korean and an emoji before code, and an undefined name.
    const std::string source =
        "double gain = 0.5; // @interactive-range(0, 1)\n"
        "/* \xed\x95\x9c\xea\xb5\xad \xf0\x9f\x98\x80 */ double scaled = gain * 2.0; int broken = undefined_name;\n";
    service->setDocument(source, 1);

    const std::size_t undefinedPos = source.find("undefined_name");
    const bool mapped = inbox->waitFor(1, undefinedPos, undefinedPos + std::strlen("undefined_name"), 30000);
    CHECK(mapped);
    if (!mapped) {
        std::lock_guard<std::mutex> lock(inbox->mutex);
        for (const auto& [rev, diagnostics] : inbox->published)
            for (const auto& d : diagnostics)
                std::cerr << "rev " << rev << " [" << d.range.start << "," << d.range.end << ") " << d.message << "\n";
    }

    // Hover on the parameter name in its declaration (parameter entry) and on
    // its use after the multi-byte prefix (body entry).
    const std::size_t declaration = source.find("gain");
    const auto onDeclaration = hoverUntil(*service, declaration + 1, "gain");
    CHECK(onDeclaration && onDeclaration->status == ResultStatus::Ok
          && onDeclaration->text.find("gain") != std::string::npos);
    const std::size_t use = source.find("gain * 2.0");
    const auto onUse = hoverUntil(*service, use + 1, "gain");
    CHECK(onUse && onUse->status == ResultStatus::Ok && onUse->text.find("gain") != std::string::npos);

    service.reset();
    fs::remove_all(root);
}

} // namespace

int main() {
    scriptDiagnosticsAndHoverMapThroughCodegen();
    if (g_failures == 0) {
        std::cout << "script_language_tests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "script_language_tests: " << g_failures << " FAILED\n";
    return 1;
}
