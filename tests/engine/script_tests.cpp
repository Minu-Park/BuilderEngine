// Script layer tests: byte-for-byte comparison against the PG goldens in
// tests/script/golden (regeneration: tools/script-golden, see the golden
// README), plus real-toolchain compiles of the generated source. This TU is
// std-only and links BuilderEngine::Engine, like toolchain_tests.
#include "builder/script/build.hpp"
#include "builder/script/language.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace builder::script;
namespace contracts = builder::contracts;
namespace engine = builder::engine;
namespace fs = std::filesystem;

#ifndef BUILDER_ENGINE_SCRIPT_TEST_DIR
#define BUILDER_ENGINE_SCRIPT_TEST_DIR "tests/script"
#endif

namespace {

const std::string& testDir() {
    static const std::string dir = BUILDER_ENGINE_SCRIPT_TEST_DIR;
    return dir;
}

std::string readFile(const std::string& path) {
    // Engine paths are UTF-8; a narrow-string path would use the ANSI code
    // page on Windows and miss files under non-ANSI (emoji) directories.
    std::ifstream in(pathFromUtf8(path), std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        ++g_failures;
        return {};
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string golden(const std::string& name) {
    return readFile(testDir() + "/golden/" + name);
}

std::string fixture(const std::string& name) {
    return readFile(testDir() + "/fixtures/" + name + ".txt");
}

std::string escapeContext(const std::string& text, std::size_t pos) {
    const std::size_t begin = pos > 40 ? pos - 40 : 0;
    const std::size_t end = std::min(text.size(), pos + 40);
    std::string out;
    for (std::size_t i = begin; i < end; ++i) {
        const char c = text[i];
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

void checkBytesEqual(const std::string& what, const std::string& expected, const std::string& actual) {
    if (expected == actual) {
        return;
    }
    ++g_failures;
    const std::size_t common = std::min(expected.size(), actual.size());
    std::size_t pos = 0;
    while (pos < common && expected[pos] == actual[pos]) {
        ++pos;
    }
    std::fprintf(stderr,
        "MISMATCH %s: expected %zu bytes, actual %zu bytes, first difference at %zu\n"
        "  expected: ...%s...\n  actual:   ...%s...\n",
        what.c_str(), expected.size(), actual.size(), pos,
        escapeContext(expected, pos).c_str(), escapeContext(actual, pos).c_str());
}

std::string escapeField(std::string_view text) {
    std::string escaped;
    for (const char c : text) {
        switch (c) {
        case '\\': escaped += "\\\\"; break;
        case '\t': escaped += "\\t"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        default: escaped += c; break;
        }
    }
    return escaped;
}

std::string unescapeField(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
            switch (text[i]) {
            case 't': out += '\t'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            default: out += text[i]; break;
            }
        } else {
            out += text[i];
        }
    }
    return out;
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t found = text.find('\n', start);
        if (found == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, found - start));
        start = found + 1;
    }
    return lines;
}

std::vector<std::string> splitTabs(const std::string& line) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t found = line.find('\t', start);
        if (found == std::string::npos) {
            parts.push_back(line.substr(start));
            break;
        }
        parts.push_back(line.substr(start, found - start));
        start = found + 1;
    }
    return parts;
}

std::string formatDouble17(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

struct Combo {
    Capabilities capabilities;
    const char* name;
};

const std::vector<Combo>& combos() {
    static const std::vector<Combo> list = {
        {{false, false}, "none"},
        {{true, false}, "opencv"},
        {{false, true}, "pcl"},
        {{true, true}, "both"},
    };
    return list;
}

const std::vector<const char*>& fixtureNames() {
    static const std::vector<const char*> names = {
        "minimal", "includes", "parameters", "lifecycle", "lifecycle-error",
        "unicode", "crlf", "empty", "buildlog-script",
    };
    return names;
}

std::string serializeGenerated(const GeneratedSource& generated) {
    std::string out = "userScriptStartLine=" + std::to_string(generated.userScriptStartLine) + "\n";
    out += "sourceMap=" + std::to_string(generated.sourceMap.size()) + "\n";
    for (const auto& entry : generated.sourceMap) {
        out += std::to_string(entry.wrapperLine) + "\t"
            + std::to_string(entry.wrapperColumnOffset) + "\t"
            + std::to_string(entry.sourceColumnStart) + "\t"
            + std::to_string(entry.sourceColumnLength) + "\n";
    }
    out += "---TEXT---\n";
    out += generated.text;
    return out;
}

std::string severityName(LogSeverity severity) {
    return severity == LogSeverity::Note ? "Note"
        : severity == LogSeverity::Warning ? "Warning" : "Error";
}

fs::path makeTempDir(const char* tag) {
    const fs::path dir = fs::temp_directory_path()
        / ("builder-script-" + std::string(tag) + "-" + std::to_string(currentProcessIdForTests()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

bool regularFileExists(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

bool anyFileWithPrefix(const fs::path& dir, const std::string& prefix) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.size() >= prefix.size() && name.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    return false;
}

struct LibraryHandle {
    void* handle = nullptr;
    // Owning handle: movable, not copyable, so returning it by value can
    // never unload the library through a temporary copy's destructor.
    LibraryHandle() = default;
    LibraryHandle(const LibraryHandle&) = delete;
    LibraryHandle& operator=(const LibraryHandle&) = delete;
    LibraryHandle(LibraryHandle&& other) noexcept : handle(other.handle) { other.handle = nullptr; }
    LibraryHandle& operator=(LibraryHandle&& other) noexcept {
        if (this != &other) {
            release();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }
    ~LibraryHandle() { release(); }
    void release() {
        if (handle) {
#if defined(_WIN32)
            FreeLibrary(static_cast<HMODULE>(handle));
#else
            dlclose(handle);
#endif
            handle = nullptr;
        }
    }
};

LibraryHandle loadLibrary(const std::string& path) {
    LibraryHandle result;
#if defined(_WIN32)
    // The scratch path is UTF-8 and may contain characters outside the ANSI
    // code page, so load through the wide API.
    const std::wstring widePath = pathFromUtf8(path).wstring();
    result.handle = LoadLibraryW(widePath.c_str());
#else
    result.handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
    return result;
}

void* lookupSymbol(const LibraryHandle& library, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library.handle), name));
#else
    return dlsym(library.handle, name);
#endif
}

} // namespace


// BuilderEngine adds `#line` directives around generated @interactive
// parameter declarations (Playground reported their errors with physical line
// numbers that overlap the remapped script range). This removes exactly those
// directives, checking each one's number, and shifts the source map back, so
// the rest of the output is still compared byte for byte with the Playground
// goldens.
GeneratedSource withoutParameterLineDirectives(const GeneratedSource& generated,
                                               const std::vector<Parameter>& parameters) {
    std::vector<std::string> lines;
    for (std::size_t start = 0; start < generated.text.size();) {
        const std::size_t end = generated.text.find('\n', start);
        lines.push_back(generated.text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    const auto lineDirective = [](const std::string& line) -> std::optional<int> {
        const std::string prefix = "#line ";
        const std::string suffix = " \"dynamic_filter.cpp\"";
        if (line.rfind(prefix, 0) != 0 || line.size() <= prefix.size() + suffix.size()
            || line.compare(line.size() - suffix.size(), suffix.size(), suffix) != 0) {
            return std::nullopt;
        }
        return std::atoi(line.c_str() + prefix.size());
    };
    const auto declaredParameter = [&parameters](const std::string& line) -> const Parameter* {
        const std::size_t first = line.find_first_not_of(' ');
        if (first == std::string::npos) return nullptr;
        for (const Parameter& parameter : parameters) {
            for (const char* type : {"int ", "double ", "bool "}) {
                if (line.compare(first, std::strlen(type) + parameter.varName.size() + 3,
                                 std::string(type) + parameter.varName + " = ") == 0) {
                    return &parameter;
                }
            }
        }
        return nullptr;
    };

    std::vector<bool> removed(lines.size(), false);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::optional<int> number = lineDirective(lines[i]);
        if (!number) continue;
        const Parameter* next = i + 1 < lines.size() ? declaredParameter(lines[i + 1]) : nullptr;
        const Parameter* previous = i > 0 ? declaredParameter(lines[i - 1]) : nullptr;
        if (next) {
            // Points the declaration at its script line in the remapped range.
            CHECK(*number == generated.userScriptStartLine + next->sourceLine + 1);
            removed[i] = true;
        } else if (previous) {
            // Restores physical numbering for the following line.
            CHECK(*number == static_cast<int>(i) + 2);
            removed[i] = true;
        }
    }

    GeneratedSource stripped = generated;
    stripped.text.clear();
    std::vector<int> removedBefore(lines.size() + 1, 0);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        removedBefore[i + 1] = removedBefore[i] + (removed[i] ? 1 : 0);
        if (removed[i]) continue;
        stripped.text += lines[i];
        if (i + 1 < lines.size() || (!generated.text.empty() && generated.text.back() == '\n')) stripped.text += '\n';
    }
    for (auto& entry : stripped.sourceMap) {
        if (entry.isValid() && entry.wrapperLine < static_cast<int>(lines.size())) {
            CHECK(!removed[static_cast<std::size_t>(entry.wrapperLine)]);
            entry.wrapperLine -= removedBefore[static_cast<std::size_t>(entry.wrapperLine)];
        }
    }
    return stripped;
}

void generatedSourceGoldens() {
    for (const char* name : fixtureNames()) {
        const std::string text = fixture(name);
        const std::vector<Parameter> parameters = parseParameters(text);
        for (const Combo& combo : combos()) {
            const GeneratedSource generated = generateUnifiedSource(combo.capabilities, text, parameters);
            checkBytesEqual(std::string(name) + "." + combo.name + ".gen",
                            golden(std::string(name) + "." + combo.name + ".gen.txt"),
                            serializeGenerated(withoutParameterLineDirectives(generated, parameters)));
        }
        std::string paramsOut;
        for (const Parameter& parameter : parameters) {
            paramsOut += parameter.varName + "\t" + parameter.displayName + "\t"
                + formatDouble17(parameter.minValue) + "\t"
                + formatDouble17(parameter.maxValue) + "\t"
                + formatDouble17(parameter.defaultValue) + "\t"
                + std::to_string(parameter.decimals) + "\t"
                + (parameter.isBool ? "1" : "0") + "\t"
                + std::to_string(parameter.sourceLine) + "\t"
                + std::to_string(parameter.variableColumn) + "\n";
        }
        checkBytesEqual(std::string("parameters.") + name,
                        golden(std::string("parameters.") + name + ".txt"), paramsOut);
    }
}

void catalogGoldens() {
    for (const Combo& combo : combos()) {
        const std::vector<CatalogEntry> entries = completions(combo.capabilities);
        std::string rows;
        for (const CatalogEntry& entry : entries) {
            rows += entry.insertText + "\t" + entry.annotation + "\t" + entry.kind + "\n";
        }
        checkBytesEqual(std::string("completions.") + combo.name,
                        golden(std::string("completions.") + combo.name + ".txt"), rows);
        checkBytesEqual(std::string("reference.") + combo.name,
                        golden(std::string("reference.") + combo.name + ".txt"),
                        referenceText(combo.capabilities));
        checkBytesEqual(std::string("ai.") + combo.name,
                        golden(std::string("ai.") + combo.name + ".txt"),
                        aiPromptText(combo.capabilities));

        // help.<combo>.txt: <escaped token>\t<escaped help> per line; the
        // token universe is owned by the generator.
        const std::vector<std::string> lines = splitLines(golden(std::string("help.") + combo.name + ".txt"));
        for (const std::string& line : lines) {
            const std::vector<std::string> parts = splitTabs(line);
            CHECK(parts.size() == 2);
            if (parts.size() != 2) {
                continue;
            }
            const std::string token = unescapeField(parts[0]);
            const std::string actual = escapeField(helpHtml(token, "", combo.capabilities));
            if (actual != parts[1]) {
                std::fprintf(stderr, "MISMATCH help.%s token '%s'\n  expected: %s\n  actual:   %s\n",
                             combo.name, token.c_str(), parts[1].c_str(), actual.c_str());
                ++g_failures;
            }
        }
    }

    std::string noParameter;
    for (const std::string& entry : noParameterCompletions()) {
        noParameter += entry + "\n";
    }
    checkBytesEqual("noParameterCompletions", golden("noParameterCompletions.txt"), noParameter);

    // Dialect: data fields against the golden; role fields are the contract
    // constants mapped from the PG colors recorded in the golden.
    const Dialect actualDialect = dialect();
    CHECK(actualDialect.editing.noParameterCompletions == noParameterCompletions());
    const std::vector<std::string> lines = splitLines(golden("dialect.txt"));
    std::size_t markerIndex = 0;
    std::size_t emphasizedIndex = 0;
    bool sawCallColor = false;
    for (const std::string& line : lines) {
        const std::vector<std::string> parts = splitTabs(line);
        if (parts.empty()) {
            continue;
        }
        if (parts[0] == "marker") {
            CHECK(parts.size() == 5);
            CHECK(markerIndex < actualDialect.editing.blockMarkers.size());
            if (parts.size() == 5 && markerIndex < actualDialect.editing.blockMarkers.size()) {
                const BlockMarker& marker = actualDialect.editing.blockMarkers[markerIndex];
                CHECK(marker.open == parts[1]);
                CHECK(marker.close == parts[2]);
                if (parts[3] == "#2563eb" && parts[4] == "#eff6ff") {
                    CHECK(marker.role == "script.lifecycle.init");
                } else if (parts[3] == "#7c3aed" && parts[4] == "#f5f3ff") {
                    CHECK(marker.role == "script.lifecycle.release");
                } else {
                    std::fprintf(stderr, "unexpected marker colors %s %s\n", parts[3].c_str(), parts[4].c_str());
                    ++g_failures;
                }
            }
            ++markerIndex;
        } else if (parts[0] == "emphasized") {
            CHECK(parts.size() == 2);
            CHECK(emphasizedIndex < actualDialect.editing.emphasizedCalls.size());
            if (parts.size() == 2 && emphasizedIndex < actualDialect.editing.emphasizedCalls.size()) {
                CHECK(actualDialect.editing.emphasizedCalls[emphasizedIndex] == parts[1]);
            }
            ++emphasizedIndex;
        } else if (parts[0] == "emphasizedCallColor") {
            sawCallColor = true;
            CHECK(parts.size() == 2 && parts[1] == "#e5007d");
            CHECK(actualDialect.editing.emphasizedCallRole == "script.call.emphasized");
        } else if (parts[0] == "directive") {
            CHECK(parts.size() == 6);
            CHECK(actualDialect.editing.commentDirectives.size() == 1);
            if (parts.size() == 6 && actualDialect.editing.commentDirectives.size() == 1) {
                const CommentDirective& directive = actualDialect.editing.commentDirectives[0];
                CHECK(directive.token == parts[1]);
                CHECK(directive.highlightPattern == parts[2]);
                CHECK(directive.argumentPrefix == parts[3]);
                CHECK(directive.tabExpansion == parts[4]);
                CHECK(std::to_string(directive.tabExpansionCursorOffset) == parts[5]);
            }
        }
    }
    CHECK(markerIndex == actualDialect.editing.blockMarkers.size());
    CHECK(emphasizedIndex == actualDialect.editing.emphasizedCalls.size());
    CHECK(sawCallColor);
}

void generatedSymbolGoldens() {
    const engine::CompletionFilter filter = analysisCompletionFilter();
    CHECK(static_cast<bool>(filter));
    for (const std::string& line : splitLines(golden("generated-symbols.txt"))) {
        const std::vector<std::string> parts = splitTabs(line);
        CHECK(parts.size() == 2);
        if (parts.size() != 2) {
            continue;
        }
        const std::string token = unescapeField(parts[0]);
        const bool expectedKeeps = parts[1] == "1";
        CHECK(filter(token) == expectedKeeps);
        CHECK(isGeneratedSymbol(token) == !expectedKeeps);
    }
}

void buildLogGoldens() {
    const std::string script = fixture("buildlog-script");
    const GeneratedSource generated = generateUnifiedSource({}, script, parseParameters(script));
    const std::vector<std::optional<int>> mapped = columnOffsets(generated.sourceMap);
    const std::vector<std::optional<int>> unknown(mapped.size(), std::nullopt);
    const std::vector<std::optional<int>> raw;
    const std::pair<const char*, const std::vector<std::optional<int>>*> modes[] = {
        {"mapped", &mapped}, {"unknown", &unknown}, {"raw", &raw},
    };
    for (const char* logName : {"clang", "msvc"}) {
        const std::string log = readFile(testDir() + "/fixtures/logs/" + logName + ".log");
        for (const auto& mode : modes) {
            const MappedLog mappedLog = mapBuildLog(log, kUnifiedSourceFileName,
                                                    generated.userScriptStartLine, *mode.second);
            std::string out = "lines:\n";
            for (const std::string& line : mappedLog.lines) {
                out += escapeField(line) + "\n";
            }
            out += "diagnostics:\n";
            for (const LogDiagnostic& diagnostic : mappedLog.diagnostics) {
                out += std::to_string(diagnostic.line) + "\t"
                    + std::to_string(diagnostic.column) + "\t"
                    + severityName(diagnostic.severity) + "\t"
                    + escapeField(diagnostic.message) + "\n";
            }
            out += "referenced:\n";
            for (std::size_t i = 0; i < mappedLog.lines.size(); ++i) {
                out += std::to_string(i) + "\t"
                    + std::to_string(referencedScriptLine(mappedLog.lines[i], kUnifiedSourceFileName)) + "\n";
            }
            checkBytesEqual(std::string("buildlog.") + logName + "." + mode.first,
                            golden(std::string("buildlog.") + logName + "." + mode.first + ".txt"), out);
        }
    }
}

void documentGoldens() {
    const std::string doc = golden("document.txt");
    CHECK(doc.rfind("extension=pgscript\n", 0) == 0);
    CHECK(doc.find("dottedExtension=.pgscript\n") != std::string::npos);
    CHECK(doc.find("fileFilter=Playground Script (*.pgscript)\n") != std::string::npos);
    CHECK(std::string(document::extension()) == "pgscript");
    CHECK(std::string(document::dottedExtension()) == ".pgscript");
    CHECK(document::fileFilter() == "Playground Script (*.pgscript)");

    const auto section = [&](const std::string& marker) {
        const std::size_t begin = doc.find(marker);
        CHECK(begin != std::string::npos);
        if (begin == std::string::npos) {
            return std::string();
        }
        const std::size_t contentBegin = begin + marker.size();
        const std::size_t end = doc.find(">>>\n", contentBegin);
        CHECK(end != std::string::npos);
        return doc.substr(contentBegin, end - contentBegin);
    };
    CHECK(section("defaultTemplate<<<\n") == document::defaultTemplate());
    CHECK(section("newScriptTemplate<<<\n") == document::newScriptTemplate());

    for (const std::string& line : splitLines(doc)) {
        const std::vector<std::string> parts = splitTabs(line);
        if (parts.size() != 3) {
            continue;
        }
        const std::string& tag = parts[0];
        const std::string input = unescapeField(parts[1]);
        const std::string expected = unescapeField(parts[2]);
        if (tag == "ensureDefaultExtension") {
            checkBytesEqual("ensureDefaultExtension(" + input + ")", expected, document::ensureDefaultExtension(input));
        } else if (tag == "displayBaseName") {
            checkBytesEqual("displayBaseName(" + input + ")", expected, document::displayBaseName(input));
        } else if (tag == "loadDocument") {
            CHECK(parts[1] == "1");
            std::string text;
            std::string error;
            CHECK(document::load(testDir() + "/fixtures/document-load.txt", &text, &error));
            checkBytesEqual("load(document-load.txt)", expected, text);
        } else if (tag == "loadMissing") {
            CHECK(parts[1] == "0");
            std::string text;
            std::string error;
            CHECK(!document::load("no-such-file.pgscript", &text, &error));
            checkBytesEqual("loadMissing error", expected, error);
        } else if (tag == "loadEmptyPath") {
            CHECK(parts[1] == "0");
            std::string text;
            std::string error;
            CHECK(!document::load("", &text, &error));
            checkBytesEqual("loadEmptyPath error", expected, error);
        }
    }
}

void analysisBuilderMatchesGenerator() {
    for (const char* name : fixtureNames()) {
        const std::string text = fixture(name);
        for (const Combo& combo : combos()) {
            const engine::DocumentBuilder builder = analysisDocumentBuilder(combo.capabilities);
            const auto document = builder(text);
            CHECK(document.has_value());
            if (!document) {
                continue;
            }
            const GeneratedSource generated = generateUnifiedSource(
                combo.capabilities, text, parseParameters(text));
            CHECK(document->text == generated.text);
            CHECK(document->sourceMap.size() == generated.sourceMap.size());
            const std::size_t count = std::min(document->sourceMap.size(), generated.sourceMap.size());
            for (std::size_t i = 0; i < count; ++i) {
                const auto& a = document->sourceMap[i];
                const auto& b = generated.sourceMap[i];
                CHECK(a.wrapperLine == b.wrapperLine);
                CHECK(a.wrapperColumnOffset == b.wrapperColumnOffset);
                CHECK(a.sourceColumnStart == b.sourceColumnStart);
                CHECK(a.sourceColumnLength == b.sourceColumnLength);
            }
        }
    }
}

void capabilityDetection() {
    const fs::path root = makeTempDir("capabilities");
    const fs::path includeDir = root / "include-opencv";
    const fs::path pclIncludeDir = root / "include-pcl";
    const fs::path libDir = root / "lib";
    fs::create_directories(includeDir / "opencv2");
    fs::create_directories(pclIncludeDir / "pcl");
    fs::create_directories(libDir);
    writeFile(includeDir / "opencv2" / "core.hpp", "#pragma once\n");
    writeFile(pclIncludeDir / "pcl" / "point_cloud.h", "#pragma once\n");

    engine::Library opencv;
    opencv.id = "FakeOpenCV";
    opencv.includeDir = utf8Path(includeDir);
    opencv.libraryDir = utf8Path(libDir);
    opencv.available = true;
    const Capabilities caps = detectCapabilities({opencv});
    CHECK(caps.hasOpenCv);
    CHECK(!caps.hasPcl);

    engine::Library unavailable = opencv;
    unavailable.available = false;
    const Capabilities none = detectCapabilities({unavailable});
    CHECK(!none.hasOpenCv && !none.hasPcl);

    // '|' separated include dirs with surrounding spaces (PG registry form).
    engine::Library split;
    split.id = "Split";
    split.includeDir = " " + utf8Path(root / "empty") + " | " + utf8Path(includeDir) + " | " + utf8Path(pclIncludeDir) + " ";
    split.libraryDir = utf8Path(libDir);
    split.available = true;
    fs::create_directories(root / "empty");
    const Capabilities splitCaps = detectCapabilities({split});
    CHECK(splitCaps.hasOpenCv && splitCaps.hasPcl);

    // detectScriptEnvironment over a registry: availability is resolved,
    // extra include dirs are appended, capabilities follow header content.
    engine::LibraryRegistry registry;
    engine::Library registered;
    registered.id = "FakeOpenCV";
    registered.includeDir = utf8Path(includeDir);
    registered.libraryDir = utf8Path(libDir);
    // Windows library validation requires a runtime directory; POSIX
    // validation ignores this field.
    registered.runtimeDir = utf8Path(libDir);
    registry.setLibraries({registered});
    const ScriptEnvironment env = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, {"/opt/host-extra"});
    CHECK(env.capabilities.hasOpenCv);
    CHECK(!env.capabilities.hasPcl);
    CHECK(!env.build.extraIncludeDirs.empty() && env.build.extraIncludeDirs.back() == "/opt/host-extra");

    fs::remove_all(root);
}

void configurationIds() {
    engine::BuildEnvironment build;
    build.compilerPath = "/usr/bin/clang++";
    build.compilerId = "Clang";
    build.sharedLibrarySuffix = ".dylib";
    ScriptEnvironment env;
    env.build = build;
    env.capabilities = {false, false};
    const auto id = configurationId(env);
    CHECK(id == configurationId(env));

    ScriptEnvironment withOpenCv = env;
    withOpenCv.capabilities.hasOpenCv = true;
    CHECK(configurationId(withOpenCv).value != id.value);

    ScriptEnvironment withPcl = env;
    withPcl.capabilities.hasPcl = true;
    CHECK(configurationId(withPcl).value != id.value);
    CHECK(configurationId(withPcl).value != configurationId(withOpenCv).value);

    ScriptEnvironment otherCompiler = env;
    otherCompiler.build.compilerPath = "/usr/bin/g++";
    CHECK(configurationId(otherCompiler).value != id.value);
}

void compileAndLoad(const std::string& tag, const Capabilities& capabilities,
                    const std::vector<engine::Library>& libraries,
                    const std::string& scriptText) {
    const fs::path dir = unicodeTempDir(tag.c_str());
    engine::LibraryRegistry registry;
    engine::BuildEnvironment build = engine::detectBuildEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
    const std::string validation = build.validationError();
    if (!validation.empty()) {
        std::fprintf(stderr, "skip compile %s: %s\n", tag.c_str(), validation.c_str());
        fs::remove_all(dir);
        return;
    }
    build.libraries = libraries;
    ScriptEnvironment env;
    env.build = build;
    env.capabilities = capabilities;

    std::string error;
    const std::string scratch = utf8Path(dir);
    const auto plan = prepareScriptBuild(env, scriptText, scratch, &error);
    CHECK(plan.has_value());
    if (!plan) {
        std::fprintf(stderr, "prepareScriptBuild(%s) failed: %s\n", tag.c_str(), error.c_str());
        fs::remove_all(dir);
        return;
    }
    CHECK(plan->configuration == configurationId(env));
    // prepareScriptBuild wrote the unified source the generator produces.
    const GeneratedSource generated = generateUnifiedSource(
        capabilities, scriptText, parseParameters(scriptText));
    checkBytesEqual(tag + " written source", generated.text,
                    readFile(scratch + "/" + kUnifiedSourceFileName));

    const engine::CompileOutcome outcome = engine::compile(
        plan->compile, engine::CancelToken(), std::chrono::milliseconds(300000));
    if (!outcome.succeeded()) {
        std::fprintf(stderr, "compile(%s) failed status=%d exit=%d error=%s\nlog:\n%s\n",
                     tag.c_str(), static_cast<int>(outcome.status), outcome.exitCode,
                     outcome.error.c_str(), outcome.log.c_str());
    }
    CHECK(outcome.succeeded());
    if (!outcome.succeeded()) {
        fs::remove_all(dir);
        return;
    }
    std::fprintf(stderr, "compiled %s -> %s\n", tag.c_str(), outcome.libraryPath.c_str());
    LibraryHandle library = loadLibrary(outcome.libraryPath);
    CHECK(library.handle != nullptr);
    if (library.handle) {
        using AbiVersionFn = int (*)();
        const auto abiVersion = reinterpret_cast<AbiVersionFn>(
            lookupSymbol(library, "playground_script_abi_version"));
        CHECK(abiVersion != nullptr);
        if (abiVersion) {
            CHECK(abiVersion() == kScriptAbiVersion);
        }
        CHECK(lookupSymbol(library, kProcessSymbolName) != nullptr);
        CHECK(lookupSymbol(library, "initialize_script") != nullptr);
        CHECK(lookupSymbol(library, "release_script") != nullptr);
    }
    // Unload before deleting the scratch dir: Windows locks loaded DLLs.
    library.release();
    fs::remove_all(dir);
}

#if !defined(_WIN32)
// Probes a system OpenCV/PCL install for the compile combos this machine
// supports. Returns false (combo skipped) when headers or libraries are
// absent.
bool probeSystemLibrary(const std::vector<std::string>& includeRoots,
                        const std::string& header,
                        const std::vector<std::string>& libDirs,
                        const std::string& coreLibrary,
                        engine::Library* library) {
    std::string includeRoot;
    for (const std::string& root : includeRoots) {
        if (regularFileExists(fs::path(root) / header)) {
            includeRoot = root;
            break;
        }
    }
    if (includeRoot.empty()) {
        return false;
    }
    std::string libDir;
    for (const std::string& dir : libDirs) {
        if (anyFileWithPrefix(fs::path(dir), "lib" + coreLibrary + ".")) {
            libDir = dir;
            break;
        }
    }
    if (libDir.empty()) {
        return false;
    }
    library->id = "Probe" + coreLibrary;
    library->includeDir = includeRoot;
    library->libraryDir = libDir;
    library->available = true;
    library->libraries = {coreLibrary};
    for (const char* extra : {"imgproc", "kdtree", "octree", "search", "features", "sample_consensus", "filters", "common"}) {
        const std::string name = std::string("opencv_") + extra;
        if (name == coreLibrary) {
            continue;
        }
        if (anyFileWithPrefix(fs::path(libDir), "lib" + name + ".")) {
            library->libraries.push_back(name);
        }
        const std::string pclName = std::string("pcl_") + extra;
        if (pclName == coreLibrary) {
            continue;
        }
        if (anyFileWithPrefix(fs::path(libDir), "lib" + pclName + ".")) {
            library->libraries.push_back(pclName);
        }
    }
    return true;
}
#endif

void realCompiles() {
    const std::string script =
        "int gain = 5; // @interactive-range(0, 10)\n"
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    compileAndLoad("script-none", {false, false}, {}, script);
    // The lifecycle template exercises the coroutine path on the host toolchain.
    compileAndLoad("script-lifecycle", {false, false}, {}, document::defaultTemplate());

#if !defined(_WIN32)
    engine::Library openCvLibrary;
    engine::Library pclLibrary;
    const bool hasOpenCv = probeSystemLibrary(
        {"/opt/homebrew/include/opencv5", "/opt/homebrew/include", "/usr/local/include", "/usr/include"},
        "opencv2/opencv.hpp",
        {"/opt/homebrew/lib", "/usr/local/lib", "/usr/lib"},
        "opencv_core", &openCvLibrary);
    const bool hasPcl = probeSystemLibrary(
        {"/opt/homebrew/include", "/usr/local/include", "/usr/include"},
        "pcl/point_cloud.h",
        {"/opt/homebrew/lib", "/usr/local/lib", "/usr/lib"},
        "pcl_common", &pclLibrary);
    if (hasOpenCv) {
        compileAndLoad("script-opencv", {true, false}, {openCvLibrary}, script);
    } else {
        std::fprintf(stderr, "skip compile script-opencv: OpenCV headers/libraries not found\n");
    }
    if (hasPcl) {
        compileAndLoad("script-pcl", {false, true}, {pclLibrary}, script);
    } else {
        std::fprintf(stderr, "skip compile script-pcl: PCL headers/libraries not found\n");
    }
    if (hasOpenCv && hasPcl) {
        compileAndLoad("script-both", {true, true}, {openCvLibrary, pclLibrary}, script);
    }
#endif
}


ScriptEnvironment detectedBuildEnvironment() {
    engine::LibraryRegistry registry;
    return detectScriptEnvironment(engine::ToolPaths{}, engine::ToolchainDefaults{}, registry);
}

bool buildEnvironmentUsable(const ScriptEnvironment& environment, const char* tag) {
    const std::string validation = environment.build.validationError();
    if (!validation.empty()) {
        std::fprintf(stderr, "skip buildScript %s: %s\n", tag, validation.c_str());
        return false;
    }
    return true;
}

void dumpBuildResult(const char* tag, const contracts::BuildResult& result, const std::string& source) {
    std::fprintf(stderr, "%s status=%d diagnostics=%zu log:\n%s\n", tag,
                 static_cast<int>(result.status), result.diagnostics.size(), result.logUtf8.c_str());
    for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
        const std::size_t begin = std::min(diagnostic.range.start, source.size());
        const std::size_t length = std::min(diagnostic.range.end - begin, source.size() - begin);
        std::fprintf(stderr, "  severity=%d range=[%zu,%zu) text='%s' message='%s'\n",
                     static_cast<int>(diagnostic.severity), diagnostic.range.start,
                     diagnostic.range.end, source.substr(begin, length).c_str(),
                     diagnostic.message.c_str());
    }
}

// True when a diagnostic covers exactly `needle` (first occurrence in the
// source) with the given severity, document and source.
bool hasExactDiagnostic(const contracts::BuildResult& result, const std::string& source,
                        const std::string& needle, contracts::Severity severity,
                        const contracts::DocumentVersion& document,
                        std::size_t searchFrom = 0) {
    const std::size_t pos = source.find(needle, searchFrom);
    CHECK(pos != std::string::npos);
    if (pos == std::string::npos) {
        return false;
    }
    const contracts::ByteRange expected{pos, pos + needle.size()};
    for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.range == expected && diagnostic.severity == severity
            && diagnostic.document == document && diagnostic.source == "compiler") {
            return true;
        }
    }
    return false;
}

int compilerProcessCountForBuildTests() {
#if defined(_WIN32)
    // The driver names detection prefers (clang-cl, then clang++) plus the
    // cc1 child. MSVC cl.exe is excluded: unrelated MSBuild work on the
    // machine would otherwise count as compiler processes left behind.
    return static_cast<int>(processIdsByExeName("clang-cl.exe").size()
        + processIdsByExeName("clang.exe").size()
        + processIdsByExeName("clang++.exe").size());
#else
    engine::ProcessSpec probe;
    probe.program = "/bin/sh";
    probe.arguments = {"-c", "pgrep -f 'dynamic_filter[.]cpp' | wc -l"};
    return std::atoi(engine::runProcess(probe).standardOutput.c_str());
#endif
}

void checkBuildEcho(const contracts::BuildResult& result, const ScriptBuildRequest& request,
                    const ScriptEnvironment& environment) {
    CHECK(result.id == request.id);
    CHECK(result.document == request.document);
    CHECK(result.environment == configurationId(environment));
}

void buildScriptSucceeded() {
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "succeeded")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-build-ok");
    const fs::path scratch = dir / "build scratch";  // missing: buildScript creates it
    ScriptBuildRequest request;
    request.id = contracts::BuildId{42};
    request.document = contracts::DocumentVersion{contracts::DocumentId{7}, 3};
    request.source =
        "int gain = 5; // @interactive-range(0, 10)\n"
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(300000);

    const contracts::BuildResult result = buildScript(environment, request);
    if (result.status != contracts::BuildStatus::Succeeded) {
        dumpBuildResult("buildScriptSucceeded", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::Succeeded);
    checkBuildEcho(result, request, environment);
    CHECK(!result.artifactPathUtf8.empty());
    CHECK(result.artifactPathUtf8.find("dynamic_filter") != std::string::npos);
    std::error_code ec;
    CHECK(fs::is_regular_file(pathFromUtf8(result.artifactPathUtf8), ec));
    for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
        CHECK(diagnostic.severity != contracts::Severity::Error);
        CHECK(diagnostic.document == request.document);
        CHECK(diagnostic.source == "compiler");
    }
    if (!result.artifactPathUtf8.empty()) {
        LibraryHandle library = loadLibrary(result.artifactPathUtf8);
        CHECK(library.handle != nullptr);
        if (library.handle) {
            CHECK(lookupSymbol(library, kProcessSymbolName) != nullptr);
        }
        library.release();
    }
    fs::remove_all(dir);
}

void buildScriptFailedMapping() {
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "failed")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-build-failed");
    const fs::path scratch = dir / "build scratch";
    ScriptBuildRequest request;
    request.id = contracts::BuildId{43};
    request.document = contracts::DocumentVersion{contracts::DocumentId{8}, 5};
    // Korean text and an emoji in a string literal precede the undefined
    // identifier on the same line (byte columns must survive the mapping).
    // Line 3 redeclares the line-1 parameter: the generated declarations sit
    // before the user lines, and their own #line directives must bring the
    // redefinition error back to the variable name on line 3.
    std::string source =
        "int gain = 1; // @interactive\n"
        "const char* koreanLabel = \"\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4 \xf0\x9f\x98\x80\"; auto koreanValue = undefinedAfterKorean;\n"
        "double gain = 2.5; // @interactive\n"
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n"
        "(void)koreanLabel; (void)koreanValue; (void)gain;\n";
    request.source = source;
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(300000);

    const contracts::BuildResult result = buildScript(environment, request);
    const bool koreanOk = hasExactDiagnostic(result, request.source, "undefinedAfterKorean",
                                             contracts::Severity::Error, request.document);
    const std::size_t secondParam = request.source.find("double gain");
    const bool parameterOk = hasExactDiagnostic(result, request.source, "gain", contracts::Severity::Error,
                                                request.document, secondParam);
    if (!koreanOk || !parameterOk) {
        dumpBuildResult("buildScriptFailedMapping", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::Failed);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(koreanOk);
    CHECK(parameterOk);
    CHECK(!result.logUtf8.empty());
    CHECK(result.logUtf8.find("dynamic_filter.cpp") != std::string::npos);
    fs::remove_all(dir);
}

void buildScriptWarningOnly() {
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "warning")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-build-warning");
    const fs::path scratch = dir / "build scratch";
    ScriptBuildRequest request;
    request.id = contracts::BuildId{44};
    request.document = contracts::DocumentVersion{contracts::DocumentId{9}, 2};
    // The unused variable warns on clang; #warning guarantees a warning on
    // clang-cl and MSVC alike, so the diagnostic must appear either way.
    request.source =
        "auto img = get().image();\n"
        "int unusedProbeValue = 5;\n"
        "#warning \"script warning probe\"\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(300000);

    const contracts::BuildResult result = buildScript(environment, request);
    bool sawWarning = false;
    bool sawError = false;
    for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
        sawWarning = sawWarning || diagnostic.severity == contracts::Severity::Warning;
        sawError = sawError || diagnostic.severity == contracts::Severity::Error;
        CHECK(diagnostic.document == request.document);
        CHECK(diagnostic.source == "compiler");
        CHECK(diagnostic.range.start <= diagnostic.range.end
              && diagnostic.range.end <= request.source.size());
    }
    if (result.status != contracts::BuildStatus::Succeeded || !sawWarning) {
        dumpBuildResult("buildScriptWarningOnly", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::Succeeded);
    CHECK(sawWarning);
    CHECK(!sawError);
    checkBuildEcho(result, request, environment);
    CHECK(!result.artifactPathUtf8.empty());
    fs::remove_all(dir);
}

void buildScriptCancelled() {
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "cancelled")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-build-cancel");
    const fs::path scratch = dir / "build scratch";
    ScriptBuildRequest request;
    request.id = contracts::BuildId{45};
    request.document = contracts::DocumentVersion{contracts::DocumentId{10}, 1};
    // Heavy tuple instantiation keeps the frontend busy after the driver
    // and its cc1 child are both observable.
    request.source =
        "#include <tuple>\n"
        "#include <utility>\n"
        "auto packedHeavy = std::make_tuple(std::make_index_sequence<8000>{});\n"
        "auto firstHeavy = std::get<0>(packedHeavy);\n"
        "(void)firstHeavy;\n"
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(120000);

    const int compilerBaseline = compilerProcessCountForBuildTests();
    engine::CancelToken token;
    int observed = 0;
    std::thread canceller([&] {
        waitUntil([&] {
            observed = compilerProcessCountForBuildTests();
            return observed >= compilerBaseline + 2;
        }, 15000);
        token.cancel();
    });
    const contracts::BuildResult result = buildScript(environment, request, token);
    canceller.join();
    if (result.status != contracts::BuildStatus::Cancelled) {
        dumpBuildResult("buildScriptCancelled", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::Cancelled);
    CHECK(observed >= compilerBaseline + 2);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(waitUntil([&] { return compilerProcessCountForBuildTests() <= compilerBaseline; }, 5000));
    fs::remove_all(dir);
}

void buildScriptTimedOut() {
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "timedout")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-build-timeout");
    const fs::path scratch = dir / "build scratch";
    ScriptBuildRequest request;
    request.id = contracts::BuildId{46};
    request.document = contracts::DocumentVersion{contracts::DocumentId{11}, 1};
    request.source =
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(1);

    const int compilerBaseline = compilerProcessCountForBuildTests();
    const contracts::BuildResult result = buildScript(environment, request);
    if (result.status != contracts::BuildStatus::TimedOut) {
        dumpBuildResult("buildScriptTimedOut", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::TimedOut);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(waitUntil([&] { return compilerProcessCountForBuildTests() <= compilerBaseline; }, 5000));
    fs::remove_all(dir);
}

void buildScriptToolchainUnavailable() {
    const fs::path dir = unicodeTempDir("script-build-unavailable");
    const fs::path scratch = dir / "build scratch";
    ScriptEnvironment environment;
    environment.build.compilerPath = utf8Path(dir / "missing-compiler.exe");
    environment.build.compilerId = "Clang";
    environment.build.sharedLibrarySuffix = ".dll";
    environment.capabilities = Capabilities{false, false};

    ScriptBuildRequest request;
    request.id = contracts::BuildId{47};
    request.document = contracts::DocumentVersion{contracts::DocumentId{12}, 4};
    request.source =
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(300000);

    const contracts::BuildResult result = buildScript(environment, request);
    if (result.status != contracts::BuildStatus::ToolchainUnavailable) {
        dumpBuildResult("buildScriptToolchainUnavailable", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::ToolchainUnavailable);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(result.diagnostics.empty());
    CHECK(result.logUtf8.find("missing-compiler.exe") != std::string::npos);
    fs::remove_all(dir);
}

// Parsing and code generation must not follow LC_NUMERIC (Qt hosts set it
// from the environment). Uses a decimal-comma locale when one is installed.
void numbersIgnoreCLocale() {
    const std::string source = "double gain = 0.5; // @interactive-range(0.25, 1.5)\n";
    const auto expectedParams = parseParameters(source);
    const std::string expectedText = generateUnifiedSource(Capabilities{}, source, expectedParams).text;
    const char* candidates[] = {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "German_Germany.1252", "de-DE"};
    const char* active = nullptr;
    for (const char* name : candidates) {
        if (std::setlocale(LC_NUMERIC, name)) { active = name; break; }
    }
    if (!active) {
        std::cerr << "numbersIgnoreCLocale: no decimal-comma locale installed; checked C locale only\n";
        return;
    }
    const auto params = parseParameters(source);
    CHECK(params.size() == 1);
    if (params.size() == 1) {
        CHECK(params[0].defaultValue == 0.5);
        CHECK(params[0].minValue == 0.25);
        CHECK(params[0].maxValue == 1.5);
    }
    CHECK(generateUnifiedSource(Capabilities{}, source, params).text == expectedText);
    std::setlocale(LC_NUMERIC, "C");
}


// #1059 acceptance: '.' -> '->' and '->' -> '.' for a declared cv::Mat and
// cv::Mat*, no correction when the kind is unknown.
void memberAccessCorrection() {
    using builder::engine::MemberAccessKind;
    auto kindAt = [](const std::string& text, const char* name) {
        return memberAccessKind(text, name, text.size());
    };
    // Declaration forms.
    CHECK(kindAt("cv::Mat img;\n", "img") == MemberAccessKind::Value);
    CHECK(kindAt("cv::Mat img = imread(path);\n", "img") == MemberAccessKind::Value);
    CHECK(kindAt("const cv::Mat& ref = img;\n", "ref") == MemberAccessKind::Value);
    CHECK(kindAt("cv::Mat* ptr = &img;\n", "ptr") == MemberAccessKind::Pointer);
    CHECK(kindAt("cv::Mat *ptr2;\n", "ptr2") == MemberAccessKind::Pointer);
    CHECK(kindAt("const cv::Mat* cptr = nullptr;\n", "cptr") == MemberAccessKind::Pointer);
    CHECK(kindAt("void f(cv::Mat* out, cv::Mat in) {\n", "out") == MemberAccessKind::Pointer);
    CHECK(kindAt("void f(cv::Mat* out, cv::Mat in) {\n", "in") == MemberAccessKind::Value);
    // The last declaration wins.
    CHECK(kindAt("cv::Mat m;\n{ cv::Mat* m = nullptr;\n", "m") == MemberAccessKind::Pointer);
    // Unknown: undeclared, other types, ambiguous declarators, look-alike types.
    CHECK(kindAt("auto img = get().image();\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("Image img;\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("cv::Mat* a, b;\n", "b") == MemberAccessKind::Unknown);
    CHECK(kindAt("cv::Mat* a, b;\n", "a") == MemberAccessKind::Unknown);
    CHECK(kindAt("mycv::Mat img;\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("cv::Matrix img;\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("cv::Mat imgs;\n", "img") == MemberAccessKind::Unknown);
    // Declarations in comments or strings do not count; typing inside them
    // never corrects; declarations after the caret are not seen.
    CHECK(kindAt("// cv::Mat* img;\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("/* cv::Mat* img; */\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("auto s = \"cv::Mat* img;\";\n", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("cv::Mat* img;\n// img", "img") == MemberAccessKind::Unknown);
    CHECK(kindAt("cv::Mat* img;\nauto s = \"img", "img") == MemberAccessKind::Unknown);
    {
        const std::string text = "x = img\ncv::Mat* img;\n";
        CHECK(memberAccessKind(text, "img", text.find("\n")) == MemberAccessKind::Unknown);
    }
    // Korean/emoji before the declaration do not matter.
    CHECK(kindAt("// \xed\x95\x9c\xea\xb5\xad \xf0\x9f\x98\x80\ncv::Mat* ptr;\n", "ptr") == MemberAccessKind::Pointer);
    CHECK(dialect().memberAccessTypes == std::vector<std::string>{"cv::Mat"});

    // End to end through the native document command.
    const auto resolver = memberAccessResolver();
    auto typeAtEnd = [&](const std::string& text, char typed, bool* corrected) {
        builder::engine::Document doc(builder::engine::DocumentId{1}, text);
        const std::size_t end = text.size();
        const auto r = doc.cmdMemberAccess(doc.version(), builder::engine::Selection{end, end}, typed, resolver, corrected);
        CHECK(r.isOk());
        return std::string(doc.textView());
    };
    bool corrected = false;
    const std::string decl = "cv::Mat img;\ncv::Mat* ptr = &img;\n";
    CHECK(typeAtEnd(decl + "ptr", '.', &corrected) == decl + "ptr->" && corrected);
    CHECK(typeAtEnd(decl + "img-", '>', &corrected) == decl + "img." && corrected);
    CHECK(typeAtEnd(decl + "img", '.', &corrected) == decl + "img." && !corrected);
    CHECK(typeAtEnd(decl + "ptr-", '>', &corrected) == decl + "ptr->" && !corrected);
    CHECK(typeAtEnd(decl + "other", '.', &corrected) == decl + "other." && !corrected);
    CHECK(typeAtEnd(decl + "other-", '>', &corrected) == decl + "other->" && !corrected);
}

int main() {
    numbersIgnoreCLocale();
    memberAccessCorrection();
    generatedSourceGoldens();
    catalogGoldens();
    generatedSymbolGoldens();
    buildLogGoldens();
    documentGoldens();
    analysisBuilderMatchesGenerator();
    capabilityDetection();
    configurationIds();
    realCompiles();
    buildScriptSucceeded();
    buildScriptFailedMapping();
    buildScriptWarningOnly();
    buildScriptCancelled();
    buildScriptTimedOut();
    buildScriptToolchainUnavailable();
    if (g_failures == 0) {
        std::printf("script_tests: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "script_tests: %d failure(s)\n", g_failures);
    return 1;
}
