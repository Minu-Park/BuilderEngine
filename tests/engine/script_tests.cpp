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
#include <utility>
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

// The built-in OpenCV/PCL helper families were removed (Playground#1053
// pre-integration cleanup): there is a single generated-source variant,
// recorded in the "none" goldens for continuity with the original port.
const std::vector<const char*>& comboNames() {
    static const std::vector<const char*> list = {"none"};
    return list;
}

// The generated wrapper must never emit the removed library helpers.
void checkNoLibraryHelpers(const std::string& text, const std::string& tag) {
    for (const char* forbidden : {"cv::", "opencv", "pcl", "imageFromMat", "rangeFromMat", "toPcl"}) {
        if (text.find(forbidden) != std::string::npos) {
            std::fprintf(stderr, "FAIL %s: generated text contains removed helper text '%s'\n",
                         tag.c_str(), forbidden);
            ++g_failures;
        }
    }
}

const std::vector<const char*>& fixtureNames() {
    static const std::vector<const char*> names = {
        "minimal", "includes", "parameters", "lifecycle", "lifecycle-error",
        "unicode", "crlf", "empty", "buildlog-script",
    };
    return names;
}

// The exported version/build-identity literals change with every configure
// (git state), so the goldens record placeholders for them.
std::string normalizedBuildExports(std::string text) {
    const std::pair<const char*, const char*> exports[] = {
        {"builder_engine_version()", "<version>"},
        {"builder_engine_build_identity()", "<identity>"},
    };
    for (const auto& [marker, placeholder] : exports) {
        const std::size_t pos = text.find(marker);
        if (pos == std::string::npos) {
            continue;
        }
        const std::size_t open = text.find('"', pos);
        const std::size_t close = open == std::string::npos ? std::string::npos : text.find('"', open + 1);
        if (open != std::string::npos && close != std::string::npos) {
            text.replace(open + 1, close - open - 1, placeholder);
        }
    }
    return text;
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
        for (const char* comboName : comboNames()) {
            const GeneratedSource generated = generateUnifiedSource(text, parameters);
            checkNoLibraryHelpers(generated.text, std::string(name) + "." + comboName);
            GeneratedSource comparable = withoutParameterLineDirectives(generated, parameters);
            comparable.text = normalizedBuildExports(comparable.text);
            checkBytesEqual(std::string(name) + "." + comboName + ".gen",
                            golden(std::string(name) + "." + comboName + ".gen.txt"),
                            serializeGenerated(comparable));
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
    for (const char* comboName : comboNames()) {
        const std::vector<CatalogEntry> entries = completions();
        std::string rows;
        for (const CatalogEntry& entry : entries) {
            rows += entry.insertText + "\t" + entry.annotation + "\t" + entry.kind + "\n";
        }
        checkBytesEqual(std::string("completions.") + comboName,
                        golden(std::string("completions.") + comboName + ".txt"), rows);
        checkBytesEqual(std::string("reference.") + comboName,
                        golden(std::string("reference.") + comboName + ".txt"),
                        referenceText());
        checkNoLibraryHelpers(referenceText(), std::string("reference.") + comboName);

        // help.<combo>.txt: <escaped token>\t<escaped help> per line; the
        // token universe is owned by the generator.
        const std::vector<std::string> lines = splitLines(golden(std::string("help.") + comboName + ".txt"));
        for (const std::string& line : lines) {
            const std::vector<std::string> parts = splitTabs(line);
            CHECK(parts.size() == 2);
            if (parts.size() != 2) {
                continue;
            }
            const std::string token = unescapeField(parts[0]);
            const std::string actual = escapeField(helpHtml(token, ""));
            if (actual != parts[1]) {
                std::fprintf(stderr, "MISMATCH help.%s token '%s'\n  expected: %s\n  actual:   %s\n",
                             comboName, token.c_str(), parts[1].c_str(), actual.c_str());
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
    const GeneratedSource generated = generateUnifiedSource(script, parseParameters(script));
    const std::vector<std::optional<int>> mapped = columnOffsets(generated.sourceMap);
    const std::vector<std::optional<int>> unknown(mapped.size(), std::nullopt);
    const std::vector<std::optional<int>> raw;
    const std::pair<const char*, const std::vector<std::optional<int>>*> modes[] = {
        {"mapped", &mapped}, {"unknown", &unknown}, {"raw", &raw},
    };
    for (const char* logName : {"clang", "msvc"}) {
        const std::string lfLog = readFile(testDir() + "/fixtures/logs/" + logName + ".log");
        CHECK(lfLog.find('\r') == std::string::npos);
        // Compilers on Windows end lines in CRLF; the mapped log is the same.
        std::string crlfLog;
        for (const char c : lfLog) {
            if (c == '\n') crlfLog += '\r';
            crlfLog += c;
        }
        for (const std::string& log : {lfLog, crlfLog})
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
        for (const char* comboName : comboNames()) {
            (void)comboName;
            const engine::DocumentBuilder builder = analysisDocumentBuilder();
            const auto document = builder(text);
            CHECK(document.has_value());
            if (!document) {
                continue;
            }
            const GeneratedSource generated = generateUnifiedSource(text, parseParameters(text));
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

void scriptEnvironmentDetection() {
    const fs::path root = makeTempDir("script-env");
    const fs::path includeDir = root / "include-demo";
    const fs::path libDir = root / "lib";
    fs::create_directories(includeDir);
    fs::create_directories(libDir);
    writeFile(includeDir / "demo.h", "#pragma once\n");

    engine::Library demo;
    demo.id = "Demo";
    demo.includeDir = utf8Path(includeDir);
    demo.libraryDir = utf8Path(libDir);
    demo.runtimeDir = utf8Path(libDir);
    engine::LibraryRegistry registry;
    registry.setLibraries({demo});
    CHECK(registry.isAvailable("Demo"));

    const ScriptEnvironment env = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, {"/opt/host-extra"});
    CHECK(env.build.libraries.size() == 1 && env.build.libraries[0].id == "Demo");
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
    const auto id = configurationId(env);
    CHECK(id == configurationId(env));

    ScriptEnvironment otherCompiler = env;
    otherCompiler.build.compilerPath = "/usr/bin/g++";
    CHECK(configurationId(otherCompiler).value != id.value);
}

void compileAndLoad(const std::string& tag,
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
    const GeneratedSource generated = generateUnifiedSource(scriptText, parseParameters(scriptText));
    checkNoLibraryHelpers(generated.text, tag);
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
        using StringFn = const char* (*)();
        const auto version = reinterpret_cast<StringFn>(lookupSymbol(library, kVersionSymbolName));
        CHECK(version != nullptr);
        if (version) {
            CHECK(std::string(version()) == builder::kVersion);
        }
        const auto identity = reinterpret_cast<StringFn>(lookupSymbol(library, kBuildIdentitySymbolName));
        CHECK(identity != nullptr);
        if (identity) {
            CHECK(std::string(identity()) == builder::kBuildIdentity);
        }
        // The integer ABI export is gone.
        CHECK(lookupSymbol(library, "playground_script_abi_version") == nullptr);
        CHECK(lookupSymbol(library, kProcessSymbolName) != nullptr);
        CHECK(lookupSymbol(library, "initialize_script") != nullptr);
        CHECK(lookupSymbol(library, "release_script") != nullptr);
    }
    // Unload before deleting the scratch dir: Windows locks loaded DLLs.
    library.release();
    fs::remove_all(dir);
}

void realCompiles() {
    const std::string script =
        "int gain = 5; // @interactive-range(0, 10)\n"
        "auto img = get().image();\n"
        "if (img.isValid()) {\n"
        "    show(img);\n"
        "}\n";
    compileAndLoad("script-none", {}, script);
    // The lifecycle template exercises the coroutine path on the host toolchain.
    compileAndLoad("script-lifecycle", {}, document::defaultTemplate());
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

void buildScriptPreservesLeadingConditionalIncludes() {
    auto environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "conditional includes")) {
        return;
    }
    const fs::path dir = unicodeTempDir("conditional-includes");
    environment.build.extraIncludeDirs.push_back(utf8Path(dir));
#if defined(_WIN32)
    writeFile(dir / "be_platform_windows.hpp", "inline constexpr int fromPlatform = 11;\n");
#else
    writeFile(dir / "be_platform_posix.hpp", "inline constexpr int fromPlatform = 11;\n");
#endif
    writeFile(dir / "be_unconditional.hpp", "inline constexpr int fromUnconditional = 22;\n");
    ScriptBuildRequest request;
    request.id = contracts::BuildId{55};
    request.document = contracts::DocumentVersion{contracts::DocumentId{8}, 5};
    request.scratchDir = utf8Path(dir / "build");
    request.timeout = std::chrono::milliseconds(300000);
    request.source = R"SCRIPT(// Prologue example: /* is only text here.
#include <be_unconditional.hpp> // Header note: /* is text.
#if 0 // Guard note: /* is text.
// Example: /* still a line comment. \
/* This physical row is still part of the line comment.
#include <be_disabled_missing.hpp>
#endif

#if defined(_WIN32)
#if 1 && \
    0
#include <be_nested_disabled_missing.hpp>
#elif 1
#include <be_platform_windows.hpp>
#else
#include <be_nested_else_missing.hpp>
#endif
#elif defined(__APPLE__) || defined(__linux__)
#if 1 && \
    0
#include <be_nested_disabled_missing.hpp>
#elif 1
#include <be_platform_posix.hpp>
#else
#include <be_nested_else_missing.hpp>
#endif
#else
#include <be_other_platform_missing.hpp>
#endif
static_assert(fromPlatform + fromUnconditional == 33);
auto img = get().image();
if (img.isValid()) show(img);
)SCRIPT";
    const auto built = buildScript(environment, request);
    if (built.status != contracts::BuildStatus::Succeeded) {
        dumpBuildResult("buildScriptPreservesLeadingConditionalIncludes", built, request.source);
    }
    CHECK(built.status == contracts::BuildStatus::Succeeded);

    request.scratchDir = utf8Path(dir / "missing");
    request.source = "// user line 1\n#if 1\n#include <be_active_missing.hpp>\n#endif\n";
    const auto missing = buildScript(environment, request);
    const auto lineStart = request.source.find("#include");
    const auto lineEnd = request.source.find('\n', lineStart);
    CHECK(missing.status == contracts::BuildStatus::Failed);
    CHECK(missing.logUtf8.find("be_active_missing.hpp") != std::string::npos);
    CHECK(std::any_of(missing.diagnostics.begin(), missing.diagnostics.end(), [&](const auto& diagnostic) {
        return diagnostic.severity == contracts::Severity::Error && diagnostic.document == request.document
               && diagnostic.range.start >= lineStart && diagnostic.range.end <= lineEnd;
    }));
    request.scratchDir = utf8Path(dir / "block-comment");
    request.source = "#if 0\n/* real block comment */\n#include <be_conservative_missing.hpp>\n#endif\n";
    const auto unsupported = buildScript(environment, request);
    CHECK(unsupported.status == contracts::BuildStatus::Failed);
    CHECK(unsupported.logUtf8.find("be_conservative_missing.hpp") != std::string::npos);
    request.scratchDir = utf8Path(dir / "header-token");
    request.source = "#if __has_include(<absent//header.hpp>) /* real block comment */\n"
                     "#include <be_conservative_missing.hpp>\n#endif\n";
    const auto headerToken = buildScript(environment, request);
    CHECK(headerToken.status == contracts::BuildStatus::Failed);
    CHECK(headerToken.logUtf8.find("be_conservative_missing.hpp") != std::string::npos);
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

void buildScriptCancelledBeforePreparingScratch() {
    const fs::path dir = unicodeTempDir("script-build-pre-cancel");
    const fs::path scratch = dir / "unused scratch";
    // Cancellation before entry must win even if there is no compiler.
    const ScriptEnvironment environment;
    ScriptBuildRequest request;
    request.id = contracts::BuildId{48};
    request.document = contracts::DocumentVersion{contracts::DocumentId{12}, 5};
    request.source = "show(get());";
    request.scratchDir = utf8Path(scratch);

    engine::CancelToken token;
    token.cancel();
    const contracts::BuildResult result = buildScript(environment, request, token);
    CHECK(result.status == contracts::BuildStatus::Cancelled);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(result.diagnostics.empty());
    CHECK(!fs::exists(scratch));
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
    const std::string expectedText = generateUnifiedSource(source, expectedParams).text;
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
    CHECK(generateUnifiedSource(source, params).text == expectedText);
    std::setlocale(LC_NUMERIC, "C");
}


std::size_t countOccurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t pos = text.find(needle); pos != std::string::npos;
         pos = text.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

// The default text emitted for a manually supplied parameter (sourceLine -1,
// so the non-lifecycle declaration in process_frame is used). The caller
// parses it back independently with strtod as the oracle.
std::string emittedDefaultFor(double value, bool intDeclaration) {
    Parameter probe;
    probe.varName = "probe";
    probe.decimals = intDeclaration ? 0 : 2;
    probe.defaultValue = value;
    const std::string script = "auto img = get().image();\nif (img.isValid()) show(img);\n";
    const std::string text = generateUnifiedSource(script, {probe}).text;
    const std::string marker = "params[0] : ";
    const std::size_t begin = text.find(marker);
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t valueBegin = begin + marker.size();
    const std::size_t end = text.find(';', valueBegin);
    if (end == std::string::npos) {
        return {};
    }
    std::string emitted = text.substr(valueBegin, end - valueBegin);
    if (!emitted.empty() && emitted.back() == ')') {
        emitted.pop_back(); // the int declaration's static_cast<int>(...)
    }
    return emitted;
}

bool emittedTextParsesTo(const std::string& text, double expected) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    return end != nullptr && *end == '\0' && parsed == expected;
}

void generatedDefaultsRoundTrip() {
    const struct {
        double value;
        const char* exactText; // nullptr: oracle equality is the check
    } cases[] = {
        {1234567.0, "1234567"},
        {0.123456789, "0.123456789"},
        {0.1, "0.1"},
        {-1234567.0, "-1234567"},
        {1.2345678901234567e100, nullptr},
        {1.2345678901234567e-100, nullptr},
        {1000000.0, "1e+06"}, // already exact at 6 digits: text unchanged
    };
    for (const auto& testCase : cases) {
        const std::string emitted = emittedDefaultFor(testCase.value, false);
        if (!emittedTextParsesTo(emitted, testCase.value)) {
            std::fprintf(stderr, "round-trip: value %.17g emitted '%s'\n",
                         testCase.value, emitted.c_str());
        }
        CHECK(emittedTextParsesTo(emitted, testCase.value));
        if (testCase.exactText != nullptr) {
            CHECK(emitted == testCase.exactText);
        }
        const std::string emittedInt = emittedDefaultFor(testCase.value, true);
        if (!emittedTextParsesTo(emittedInt, testCase.value)) {
            std::fprintf(stderr, "round-trip int: value %.17g emitted '%s'\n",
                         testCase.value, emittedInt.c_str());
        }
        CHECK(emittedTextParsesTo(emittedInt, testCase.value));
    }
    // The same values through the real parse + lifecycle (@init) path.
    const std::string script =
        "double big = 1234567; // @interactive\n"
        "double frac = 0.123456789; // @interactive\n"
        "@init\n"
        "    (void)big; (void)frac;\n"
        "@endinit\n"
        "auto img = get().image();\n"
        "if (img.isValid()) show(img);\n";
    const std::string text = generateUnifiedSource(script, parseParameters(script)).text;
    CHECK(text.find("double big = 1234567;") != std::string::npos);
    CHECK(text.find("double frac = 0.123456789;") != std::string::npos);
}

void interactiveLiteralDefaults() {
    const auto expectParam = [](const char* line, double expected) {
        const std::vector<Parameter> params = parseParameters(std::string(line) + "\n");
        CHECK(params.size() == 1);
        if (params.size() == 1) {
            CHECK(params[0].defaultValue == expected);
        }
    };
    const auto expectNoParam = [](const char* line) {
        const std::vector<Parameter> params = parseParameters(std::string(line) + "\n");
        if (!params.empty()) {
            std::fprintf(stderr, "unexpected parameter from line: %s\n", line);
        }
        CHECK(params.empty());
    };

    // Integer bases and signs; `0x10f` pins that `f` is a hex digit there.
    expectParam("int probe = 0xFF; // @interactive", 255.0);
    expectParam("int probe = 0X1a; // @interactive", 26.0);
    expectParam("int probe = -0x10; // @interactive", -16.0);
    expectParam("int probe = +0x10; // @interactive", 16.0);
    expectParam("double probe = 0x10; // @interactive", 16.0);
    expectParam("int probe = 0x10f; // @interactive", 271.0);
    expectParam("int probe = 0b1010; // @interactive", 10.0);
    expectParam("int probe = 0B11; // @interactive", 3.0);
    expectParam("int probe = 010; // @interactive", 8.0);
    expectParam("int probe = 077; // @interactive", 63.0);
    expectParam("int probe = 0; // @interactive", 0.0);
    // Digit separators and integer suffixes.
    expectParam("int probe = 1'000'000; // @interactive", 1000000.0);
    expectParam("int probe = 0xFF'FF; // @interactive", 65535.0);
    expectParam("int probe = 10u; // @interactive", 10.0);
    expectParam("int probe = 10ll; // @interactive", 10.0);
    expectParam("int probe = 10UL; // @interactive", 10.0);
    expectParam("int probe = 10lu; // @interactive", 10.0);
    expectParam("int probe = 10ull; // @interactive", 10.0);
    expectParam("int probe = 10z; // @interactive", 10.0);
    expectParam("int probe = 10uz; // @interactive", 10.0);
    expectParam("int probe = -5L; // @interactive", -5.0);
    // Decimal floating literals and their suffixes.
    expectParam("double probe = 2.5f; // @interactive", 2.5);
    expectParam("double probe = 2.5F; // @interactive", 2.5);
    expectParam("double probe = 2.5l; // @interactive", 2.5);
    expectParam("double probe = 1.5e2f; // @interactive", 150.0);
    expectParam("double probe = 1'000.5; // @interactive", 1000.5);
    expectParam("double probe = .5; // @interactive", 0.5);
    expectParam("double probe = 5.; // @interactive", 5.0);
    expectParam("double probe = 1e2; // @interactive", 100.0);
    // A suffixed literal has the value of its own type before conversion.
    expectParam("double probe = 16777217.0f; // @interactive", 16777216.0);
    expectParam("double probe = -16777217.0F; // @interactive", -16777216.0);
    expectParam("int probe = 16777217.0f; // @interactive", 16777216.0);
    expectParam("double probe = 0.1f; // @interactive", static_cast<double>(0.1f));
    expectParam("double probe = 0.1L; // @interactive", static_cast<double>(0.1L));
    expectParam("float probe = 0.1f; // @interactive", static_cast<double>(0.1f));
    expectParam("float probe = 0.1; // @interactive", static_cast<double>(0.1f));
    expectParam("float probe = 16777217; // @interactive", 16777216.0);
    expectNoParam("float probe = 1e300; // @interactive");
    expectNoParam("double probe = 1e39f; // @interactive");
    // Negating an unsigned literal wraps, so the line stays ordinary code.
    expectNoParam("double probe = -5u; // @interactive");
    expectNoParam("double probe = -5ull; // @interactive");
    expectNoParam("double probe = -0x80000000; // @interactive");
    expectNoParam("double probe = -0xFFFFFFFF; // @interactive");
    expectParam("double probe = -2147483648; // @interactive", -2147483648.0);
    expectParam("int probe = -5u; // @interactive", -5.0);
    expectParam("double probe = -0x7FFFFFFF; // @interactive", -2147483647.0);
    // bool keeps exactly its true/false/1/0 forms.
    expectParam("bool probe = true; // @interactive", 1.0);
    expectParam("bool probe = false; // @interactive", 0.0);
    expectParam("bool probe = TRUE; // @interactive", 1.0);
    expectParam("bool probe = 1; // @interactive", 1.0);
    expectParam("bool probe = 0; // @interactive", 0.0);

    // Anything that is not such a literal is not a parameter at all.
    expectNoParam("int probe = 08; // @interactive");
    expectNoParam("int probe = 0b12; // @interactive");
    expectNoParam("int probe = 0x; // @interactive");
    expectNoParam("int probe = 100'; // @interactive");
    expectNoParam("int probe = 1''000; // @interactive");
    expectNoParam("int probe = 1 + 2; // @interactive");
    expectNoParam("int probe = other; // @interactive");
    expectNoParam("double probe = compute(); // @interactive");
    expectNoParam("double probe = inf; // @interactive");
    expectNoParam("double probe = nan; // @interactive");
    expectNoParam("double probe = -inf; // @interactive");
    expectNoParam("double probe = 1e; // @interactive");
    expectNoParam("double probe = 1.5e999; // @interactive");
    expectNoParam("const int probe = 3; // @interactive");
    expectNoParam("bool probe = 2; // @interactive");
    expectNoParam("bool probe = yes; // @interactive");
    expectNoParam("bool probe = 1 == 1; // @interactive");

    // An unparseable range falls back to the default-range heuristic
    // (negative default: [2*default, 0]) instead of 0-based bounds.
    const std::vector<Parameter> badRange =
        parseParameters("double probe = -4; // @interactive-range(--5, 10)\n");
    CHECK(badRange.size() == 1);
    if (badRange.size() == 1) {
        CHECK(badRange[0].minValue == -8.0);
        CHECK(badRange[0].maxValue == 0.0);
    }
    const std::vector<Parameter> badRange2 =
        parseParameters("double probe = -4; // @interactive-range(1.5.5, 10)\n");
    CHECK(badRange2.size() == 1);
    if (badRange2.size() == 1) {
        CHECK(badRange2[0].minValue == -8.0);
        CHECK(badRange2[0].maxValue == 0.0);
    }
    const std::vector<Parameter> goodRange =
        parseParameters("double probe = 5; // @interactive-range(2, 8)\n");
    CHECK(goodRange.size() == 1);
    if (goodRange.size() == 1) {
        CHECK(goodRange[0].minValue == 2.0);
        CHECK(goodRange[0].maxValue == 8.0);
    }

    // For int, a literal that does not fit after truncation is not a
    // parameter (its generated static_cast<int> would be out of range);
    // both int limits themselves still are. Other types are unaffected.
    expectNoParam("int probe = 0xFFFFFFFF; // @interactive");
    expectNoParam("int probe = 2147483648; // @interactive");
    expectNoParam("int probe = -2147483649; // @interactive");
    expectParam("int probe = 2147483647; // @interactive", 2147483647.0);
    expectParam("int probe = -2147483648; // @interactive", -2147483648.0);
    expectParam("double probe = 0xFFFFFFFF; // @interactive", 4294967295.0);

    // Int bounds are clamped to the int range, from the heuristic and
    // from an explicit range alike.
    const std::vector<Parameter> clampedHeuristic =
        parseParameters("int probe = 2000000000; // @interactive\n");
    CHECK(clampedHeuristic.size() == 1);
    if (clampedHeuristic.size() == 1) {
        CHECK(clampedHeuristic[0].minValue == 0.0);
        CHECK(clampedHeuristic[0].maxValue == 2147483647.0);
    }
    const std::vector<Parameter> clampedNegative =
        parseParameters("int probe = -2000000000; // @interactive\n");
    CHECK(clampedNegative.size() == 1);
    if (clampedNegative.size() == 1) {
        CHECK(clampedNegative[0].minValue == -2147483648.0);
        CHECK(clampedNegative[0].maxValue == 0.0);
    }
    const std::vector<Parameter> clampedRange =
        parseParameters("int probe = 5; // @interactive-range(-3000000000, 3000000000)\n");
    CHECK(clampedRange.size() == 1);
    if (clampedRange.size() == 1) {
        CHECK(clampedRange[0].minValue == -2147483648.0);
        CHECK(clampedRange[0].maxValue == 2147483647.0);
    }
}

void nonParameterLinesStayLive() {
    const std::string script =
        "const int gain = 3; // @interactive\n"
        "int other = 2;\n"
        "int expr = other + 1; // @interactive\n"
        "int mask = 0xFF; // @interactive\n"
        "auto img = get().image();\n"
        "if (img.isValid()) show(img);\n";
    const std::vector<Parameter> params = parseParameters(script);
    CHECK(params.size() == 1);
    if (params.size() == 1) {
        CHECK(params[0].varName == "mask");
        CHECK(params[0].defaultValue == 255.0);
        CHECK(params[0].sourceLine == 3);
    }
    const std::string text = generateUnifiedSource(script, params).text;
    // Lines that produced no parameter stay as ordinary live code.
    CHECK(text.find("    const int gain = 3; // @interactive") != std::string::npos);
    CHECK(text.find("    int expr = other + 1; // @interactive") != std::string::npos);
    CHECK(text.find("// [interactive parameter] const int gain") == std::string::npos);
    CHECK(text.find("// [interactive parameter] int expr") == std::string::npos);
    CHECK(countOccurrences(text, "const int gain = 3;") == 1);
    CHECK(text.find("int gain = static_cast") == std::string::npos);
    CHECK(text.find("int expr = static_cast") == std::string::npos);
    // The real parameter line is commented out and declared exactly once
    // (the commented line plus the generated declaration).
    CHECK(text.find("// [interactive parameter] int mask = 0xFF; // @interactive") != std::string::npos);
    CHECK(text.find("int mask = static_cast<int>((paramCount > 0) ? params[0] : 255);") != std::string::npos);
    CHECK(countOccurrences(text, "int mask =") == 2);

    // A parameter-shaped line inside a block comment is still parsed as a
    // parameter (the parser is line-based), its line stays inside the block
    // comment, and the generated declaration stands as before.
    const std::string blockedScript =
        "/*\n"
        "int blocked = 3; // @interactive\n"
        "*/\n"
        "auto img = get().image();\n"
        "if (img.isValid()) show(img);\n";
    const std::vector<Parameter> blockedParams = parseParameters(blockedScript);
    CHECK(blockedParams.size() == 1);
    const std::string blockedText = generateUnifiedSource(blockedScript, blockedParams).text;
    CHECK(blockedText.find("// [interactive parameter] int blocked = 3; // @interactive") != std::string::npos);
    CHECK(blockedText.find("int blocked = static_cast<int>((paramCount > 0) ? params[0] : 3);") != std::string::npos);

    // A caller-supplied parameter with sourceLine == -1 still gets its
    // declaration, and no script line is commented out for it.
    Parameter external;
    external.varName = "external";
    external.decimals = 2;
    external.defaultValue = 1.5;
    const std::string externalScript = "auto img = get().image();\nif (img.isValid()) show(img);\n";
    const std::string externalText = generateUnifiedSource(externalScript, {external}).text;
    CHECK(countOccurrences(externalText, "double external =") == 1);
    CHECK(externalText.find("[interactive parameter]") == std::string::npos);

    // Int literals outside the int range are rejected as parameters and
    // their lines stay live (0xFFFFFFFF keeps its ordinary -1 meaning).
    const std::string overflowScript =
        "int overflow = 0xFFFFFFFF; // @interactive\n"
        "int overflowDec = 2147483648; // @interactive\n"
        "auto img = get().image();\n"
        "if (img.isValid()) show(img);\n";
    CHECK(parseParameters(overflowScript).empty());
    const std::string overflowText =
        generateUnifiedSource(overflowScript, parseParameters(overflowScript)).text;
    CHECK(overflowText.find("    int overflow = 0xFFFFFFFF; // @interactive") != std::string::npos);
    CHECK(overflowText.find("    int overflowDec = 2147483648; // @interactive") != std::string::npos);
    CHECK(overflowText.find("[interactive parameter] int overflow") == std::string::npos);
    CHECK(overflowText.find("int overflow = static_cast") == std::string::npos);
    CHECK(overflowText.find("int overflowDec = static_cast") == std::string::npos);
}

void preambleParameterOrderAndMapping() {
    const std::string script =
        "int shared = 10; // @interactive\n"
        "int doubled = shared * 2;\n"
        "@init\n"
        "    int initLocal = doubled;\n"
        "@endinit\n"
        "auto img = get().image();\n"
        "if (img.isValid()) show(img);\n";
    const GeneratedSource generated = generateUnifiedSource(script, parseParameters(script));
    const std::size_t declarationPos = generated.text.find("int shared = static_cast<int>(10);");
    const std::size_t preambleUsePos = generated.text.find("int doubled = shared * 2;");
    CHECK(declarationPos != std::string::npos);
    CHECK(preambleUsePos != std::string::npos);
    CHECK(declarationPos < preambleUsePos);

    // The clangd-facing source map still points at the physical lines that
    // carry each script line (parameter declaration for the parameter line).
    const std::vector<std::string> lines = splitLines(generated.text);
    const auto mappedLineContains = [&](std::size_t scriptLine, const char* needle) {
        if (scriptLine >= generated.sourceMap.size()) {
            return false;
        }
        const int wrapperLine = generated.sourceMap[scriptLine].wrapperLine;
        return wrapperLine >= 0 && static_cast<std::size_t>(wrapperLine) < lines.size()
            && lines[static_cast<std::size_t>(wrapperLine)].find(needle) != std::string::npos;
    };
    CHECK(mappedLineContains(0, "int shared = static_cast<int>(10);"));
    CHECK(mappedLineContains(1, "int doubled = shared * 2;"));
    CHECK(mappedLineContains(3, "int initLocal = doubled;"));
    CHECK(mappedLineContains(5, "auto img = get().image();"));

    // Compiler errors in preamble, @init and process code beside a
    // parameter still map back to their script lines.
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "preamble mapping")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-preamble-mapping");
    const fs::path scratch = dir / "build scratch";
    ScriptBuildRequest request;
    request.id = contracts::BuildId{49};
    request.document = contracts::DocumentVersion{contracts::DocumentId{13}, 6};
    request.source =
        "int gain = 5; // @interactive\n"
        "int preambleBad = undefinedInPreamble;\n"
        "@init\n"
        "    int initBad = undefinedInInit;\n"
        "@endinit\n"
        "int processBad = undefinedInProcess;\n"
        "auto img = get().image();\n"
        "if (img.isValid()) show(img);\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(300000);
    const contracts::BuildResult result = buildScript(environment, request);
    const bool preambleOk = hasExactDiagnostic(result, request.source, "undefinedInPreamble",
                                               contracts::Severity::Error, request.document);
    const bool initOk = hasExactDiagnostic(result, request.source, "undefinedInInit",
                                           contracts::Severity::Error, request.document);
    const bool processOk = hasExactDiagnostic(result, request.source, "undefinedInProcess",
                                              contracts::Severity::Error, request.document);
    if (!preambleOk || !initOk || !processOk) {
        dumpBuildResult("preambleParameterMapping", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::Failed);
    CHECK(preambleOk);
    CHECK(initOk);
    CHECK(processOk);
    fs::remove_all(dir);
}

void compilesForInteractiveFixes() {
    // A const declaration rejected by the parameter parser stays live code.
    compileAndLoad("script-const-interactive", {},
                   "const int gain = 3; // @interactive\n"
                   "int mirror = gain;\n"
                   "(void)mirror; (void)gain;\n"
                   "auto img = get().image();\n"
                   "if (img.isValid()) show(img);\n");
    // An expression default stays live code with the written meaning.
    compileAndLoad("script-expr-interactive", {},
                   "int base = 2;\n"
                   "int expr = base + 1; // @interactive\n"
                   "(void)expr;\n"
                   "auto img = get().image();\n"
                   "if (img.isValid()) show(img);\n");
    // Code before @init can use a parameter.
    compileAndLoad("script-preamble-param", {},
                   "int shared = 10; // @interactive\n"
                   "int doubled = shared * 2;\n"
                   "@init\n"
                   "    int initLocal = doubled + shared;\n"
                   "    (void)initLocal;\n"
                   "@endinit\n"
                   "auto img = get().image();\n"
                   "if (img.isValid()) show(img);\n");
}

int main() {
    numbersIgnoreCLocale();
    generatedSourceGoldens();
    catalogGoldens();
    generatedSymbolGoldens();
    buildLogGoldens();
    documentGoldens();
    analysisBuilderMatchesGenerator();
    scriptEnvironmentDetection();
    configurationIds();
    generatedDefaultsRoundTrip();
    interactiveLiteralDefaults();
    nonParameterLinesStayLive();
    preambleParameterOrderAndMapping();
    realCompiles();
    compilesForInteractiveFixes();
    buildScriptSucceeded();
    buildScriptPreservesLeadingConditionalIncludes();
    buildScriptFailedMapping();
    buildScriptWarningOnly();
    buildScriptCancelledBeforePreparingScratch();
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
