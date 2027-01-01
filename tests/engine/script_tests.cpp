// Script layer tests: byte-for-byte comparison against the PG goldens in
// tests/script/golden (see the golden README), plus real-toolchain compiles of the generated source. This TU is
// std-only and links BuilderEngine::Engine, like toolchain_tests.
#include "builder/script/build.hpp"
#include "builder/script/host_profile.hpp"
#include "builder/script/language.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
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

// There is a single generated-source variant, recorded in the "none"
// goldens for continuity with the original port.
const std::vector<const char*>& comboNames() {
    static const std::vector<const char*> list = {"none"};
    return list;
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
            for (const char* type : {"int ", "float ", "double ", "bool "}) {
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

// A script with CRLF line ends generates the source of the same script with LF.
void generatedSourceIgnoresLineEnds() {
    for (const char* name : fixtureNames()) {
        std::string lf;
        for (const char ch : fixture(name)) {
            if (ch != '\r') lf += ch;
        }
        std::string crlf;
        for (const char ch : lf) {
            if (ch == '\n') crlf += '\r';
            crlf += ch;
        }
        checkBytesEqual(std::string(name) + " with CRLF",
                        serializeGenerated(generateUnifiedSource(lf, parseParameters(lf))),
                        serializeGenerated(generateUnifiedSource(crlf, parseParameters(crlf))));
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
    CHECK(isGeneratedSymbol("_dynamicFilterScriptTask"));
    CHECK(isGeneratedSymbol("_dynamicFilterInvocationStart"));
    CHECK(isGeneratedSymbol("DynamicFilterLogStream"));
    CHECK(isGeneratedSymbol("process_script"));
    CHECK(isGeneratedSymbol("set_script_host"));
    CHECK(isGeneratedSymbol("set_script_log_callback"));
    CHECK(isGeneratedSymbol("builder_script_interface"));
    CHECK(isGeneratedSymbol("builder_engine_version"));
    CHECK(isGeneratedSymbol("builder_engine_build_identity"));
    CHECK(isGeneratedSymbol("runDynamicFilterScript"));
    CHECK(!isGeneratedSymbol("checkpoint"));
    CHECK(!isGeneratedSymbol("get"));
    CHECK(!isGeneratedSymbol("show"));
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

HostProfile testHostProfile();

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
    const HostProfile host = testHostProfile();
    const std::string hostScript = "in.publish(in.value(0));\n";
    const auto hostDocument = analysisDocumentBuilder(host)(hostScript);
    const GeneratedSource hostGenerated = generateUnifiedSource(hostScript, parseParameters(hostScript), host);
    CHECK(hostDocument.has_value());
    if (hostDocument) {
        CHECK(hostDocument->text == hostGenerated.text);
        CHECK(hostDocument->sourceMap.size() == hostGenerated.sourceMap.size());
    }
    CHECK(hostGenerated.text.find("script_host::Input") != std::string::npos);
    CHECK(analysisCompletionFilter(host)("hostInternalThing") == false);
    CHECK(isGeneratedSymbol("hostInternalThing", host));
    CHECK(!isGeneratedSymbol("hostInternalThing"));
}

HostProfile testHostProfileForDir(const std::string& dir) {
    HostProfile profile;
    profile.interfaceId = "builder-engine-test-host-v1";
    profile.includeDirs = {dir};
    profile.prelude = "#include \"script_host.hpp\"\n";
    profile.sources = {dir + "/script_host.cpp"};
    profile.invocationType = "script_host::Input";
    profile.inputDeclaration = "const script_host::Input& in";
    profile.hiddenNamePrefixes = {"script_host", "hostInternal"};
    profile.emphasizedCalls = {"publish", "inspect", "value"};
    profile.scriptTemplate = "// Test host template\nint hostValue = 1; // @interactive\n(void)hostValue;\n";
    profile.completions = {{"publish()", "→ void", "Method"},
                           {"value()", "→ double", "Method"}};
    profile.reference = "Host reference: in.value(index) reads input numbers.";
    return profile;
}

HostProfile testHostProfile() {
    return testHostProfileForDir(testDir() + "/host");
}

void copyTestHost(const fs::path& destination) {
    fs::create_directories(destination);
    std::error_code ec;
    fs::copy_file(pathFromUtf8(testDir() + "/host/script_host.hpp"),
                  destination / "script_host.hpp", fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    fs::copy_file(pathFromUtf8(testDir() + "/host/script_host.cpp"),
                  destination / "script_host.cpp", fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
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

    HostProfile host;
    host.includeDirs = {utf8Path(includeDir)};
    host.interfaceId = "script-env-host";
    const ScriptEnvironment env = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, host);
    CHECK(env.build.libraries.size() == 1 && env.build.libraries[0].id == "Demo");
    CHECK(!env.build.extraIncludeDirs.empty() && env.build.extraIncludeDirs.back() == utf8Path(includeDir));
    CHECK(!env.hostContentId.empty());
    CHECK(configurationId(env) == configurationId(env));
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

    // Host content and build-affecting profile text each enter the id;
    // an unchanged profile gives the same id again.
    const fs::path root = makeTempDir("config-host");
    const fs::path hostDir = root / "host";
    copyTestHost(hostDir);
    HostProfile profile = testHostProfileForDir(utf8Path(hostDir));
    engine::LibraryRegistry registry;
    const auto withProfile = [&](const HostProfile& p) {
        return configurationId(detectScriptEnvironment(
            engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, p));
    };
    const auto baseId = withProfile(profile);
    CHECK(baseId == withProfile(profile));

    HostProfile changed = profile;
    changed.interfaceId += "-other";
    CHECK(withProfile(changed).value != baseId.value);

    changed = profile;
    changed.prelude += "// changed prelude\n";
    CHECK(withProfile(changed).value != baseId.value);

    changed = profile;
    changed.invocationType += "Other";
    CHECK(withProfile(changed).value != baseId.value);

    changed = profile;
    changed.inputDeclaration = "const script_host::Input& input";
    CHECK(withProfile(changed).value != baseId.value);

    // Include file content and a new file below the include directory.
    writeFile(hostDir / "extra_host.hpp", "#pragma once\n// first\n");
    const auto headerId = withProfile(profile);
    CHECK(headerId.value != baseId.value);
    writeFile(hostDir / "extra_host.hpp", "#pragma once\n// second\n");
    CHECK(withProfile(profile).value != headerId.value);
    fs::remove(hostDir / "extra_host.hpp");
    CHECK(withProfile(profile).value == baseId.value);

    // Source content and source name.
    const auto sourceId = withProfile(profile);
    writeFile(hostDir / "script_host.cpp", readFile(utf8Path(hostDir / "script_host.cpp")) + "// changed\n");
    CHECK(withProfile(profile).value != sourceId.value);
    HostProfile renamed = profile;
    renamed.sources = {utf8Path(hostDir / "renamed_host.cpp")};
    fs::copy_file(hostDir / "script_host.cpp", hostDir / "renamed_host.cpp",
                  fs::copy_options::overwrite_existing);
    CHECK(withProfile(renamed).value != withProfile(profile).value);

    // Unreadable include directory and source become validation errors.
    HostProfile missingDir = profile;
    missingDir.includeDirs = {utf8Path(root / "missing-include")};
    const ScriptEnvironment missingDirEnv = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, missingDir);
    CHECK(missingDirEnv.build.validationError().find("missing-include") != std::string::npos);

    HostProfile missingSource = profile;
    missingSource.sources = {utf8Path(root / "missing_source.cpp")};
    const ScriptEnvironment missingSourceEnv = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, missingSource);
    CHECK(missingSourceEnv.build.validationError().find("missing_source.cpp") != std::string::npos);
    fs::remove_all(root);
}

void compileAndLoad(const std::string& tag,
                    const std::vector<engine::Library>& libraries,
                    const std::string& scriptText,
                    const HostProfile& host = {}) {
    const fs::path dir = unicodeTempDir(tag.c_str());
    engine::LibraryRegistry registry;
    ScriptEnvironment env = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, host);
    const std::string validation = env.build.validationError();
    if (!validation.empty()) {
        std::fprintf(stderr, "skip compile %s: %s\n", tag.c_str(), validation.c_str());
        CHECK(removeTempDir(dir));
        return;
    }
    env.build.libraries = libraries;

    const std::string scratch = utf8Path(dir);
    const GeneratedSource generated = generateUnifiedSource(scriptText, parseParameters(scriptText), host);
    std::string artifact;
    if (!host.sources.empty()) {
        ScriptBuildRequest request;
        request.id = contracts::BuildId{1};
        request.document = contracts::DocumentVersion{contracts::DocumentId{1}, 1};
        request.source = scriptText;
        request.scratchDir = scratch;
        request.reuseDir = scratch + "/reuse";
        request.timeout = std::chrono::milliseconds(300000);
        const contracts::BuildResult result = buildScript(env, request);
        if (result.status != contracts::BuildStatus::Succeeded) {
            std::fprintf(stderr, "buildScript(%s) failed status=%d log:\n%s\n",
                         tag.c_str(), static_cast<int>(result.status), result.logUtf8.c_str());
        }
        CHECK(result.status == contracts::BuildStatus::Succeeded);
        if (result.status != contracts::BuildStatus::Succeeded) {
            CHECK(removeTempDir(dir));
            return;
        }
        artifact = result.artifactPathUtf8;
    } else {
        std::string error;
        const auto plan = prepareScriptBuild(env, scriptText, scratch, &error);
        CHECK(plan.has_value());
        if (!plan) {
            std::fprintf(stderr, "prepareScriptBuild(%s) failed: %s\n", tag.c_str(), error.c_str());
            CHECK(removeTempDir(dir));
            return;
        }
        CHECK(plan->configuration == configurationId(env));
        const engine::CompileOutcome outcome = engine::compile(
            plan->compile, engine::CancelToken(), std::chrono::milliseconds(300000));
        if (!outcome.succeeded()) {
            std::fprintf(stderr, "compile(%s) failed status=%d exit=%d error=%s\nlog:\n%s\n",
                         tag.c_str(), static_cast<int>(outcome.status), outcome.exitCode,
                         outcome.error.c_str(), outcome.log.c_str());
        }
        CHECK(outcome.succeeded());
        if (!outcome.succeeded()) {
            CHECK(removeTempDir(dir));
            return;
        }
        artifact = outcome.libraryPath;
    }
    // prepareScriptBuild wrote the unified source the generator produces.
    checkBytesEqual(tag + " written source", generated.text,
                    readFile(scratch + "/" + kUnifiedSourceFileName));
    std::fprintf(stderr, "compiled %s -> %s\n", tag.c_str(), artifact.c_str());
    LibraryHandle library = loadLibrary(artifact);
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
        // Only the documented exports are present.
        const auto interfaceId = reinterpret_cast<StringFn>(lookupSymbol(library, kInterfaceSymbolName));
        CHECK(interfaceId != nullptr);
        if (interfaceId) {
            CHECK(std::string(interfaceId()) == host.interfaceId);
        }
        CHECK(lookupSymbol(library, "playground_script_abi_version") == nullptr);
        CHECK(lookupSymbol(library, kProcessSymbolName) != nullptr);
        CHECK(lookupSymbol(library, "set_script_host") != nullptr);
        CHECK(lookupSymbol(library, "set_script_log_callback") != nullptr);
        CHECK(lookupSymbol(library, "initialize_script") != nullptr);
        CHECK(lookupSymbol(library, "release_script") != nullptr);
    }
    // Unload before deleting the scratch dir: Windows locks loaded DLLs.
    library.release();
    CHECK(removeTempDir(dir));
}

void realCompiles() {
    const std::string script =
        "int gain = 5; // @interactive-range(0, 10)\n"
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
    compileAndLoad("script-none", {}, script);
    // The lifecycle template exercises the coroutine path on the host toolchain.
    compileAndLoad("script-lifecycle", {}, document::defaultTemplate());

    HostProfile host = testHostProfile();
    const std::string hostScript =
        "const double value = in.value(0);\n"
        "in.publish(value + 1.0);\n";
    compileAndLoad("script-host", {}, hostScript, host);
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

std::vector<long long> ownCompilerProcessIdsForBuildTests() {
    // Scoped to this test process's descendant tree so parallel CTest suites
    // running their own compiles do not interfere with observation or teardown.
    // On Windows, the driver names detection prefers (clang-cl, then clang++)
    // plus the cc1 child; on POSIX, descendants compiling dynamic_filter.cpp.
    return descendantCompilerProcessIds(
        currentProcessIdForTests(),
        "dynamic_filter.cpp",
        {"clang-cl.exe", "clang.exe", "clang++.exe"});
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
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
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
    CHECK(removeTempDir(dir));
}

void buildScriptPreservesLeadingConditionalIncludes(bool successOnly = false) {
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
int scriptValue = 33;
(void)scriptValue;
)SCRIPT";
    const auto built = buildScript(environment, request);
    if (built.status != contracts::BuildStatus::Succeeded) {
        dumpBuildResult("buildScriptPreservesLeadingConditionalIncludes", built, request.source);
    }
    CHECK(built.status == contracts::BuildStatus::Succeeded);
    if (successOnly) {
        CHECK(removeTempDir(dir));
        return;
    }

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
    CHECK(removeTempDir(dir));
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
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n"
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
    CHECK(removeTempDir(dir));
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
        "int scriptValue = 1;\n"
        "int unusedProbeValue = 5;\n"
        "#warning \"script warning probe\"\n"
        "(void)scriptValue;\n";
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
    CHECK(removeTempDir(dir));
}

void buildScriptCancelledBeforePreparingScratch() {
    const fs::path dir = unicodeTempDir("script-build-pre-cancel");
    const fs::path scratch = dir / "unused scratch";
    // Cancellation before entry must win even if there is no compiler.
    const ScriptEnvironment environment;
    ScriptBuildRequest request;
    request.id = contracts::BuildId{48};
    request.document = contracts::DocumentVersion{contracts::DocumentId{12}, 5};
    request.source = "int scriptValue = 1; (void)scriptValue;";
    request.scratchDir = utf8Path(scratch);

    engine::CancelToken token;
    token.cancel();
    const contracts::BuildResult result = buildScript(environment, request, token);
    CHECK(result.status == contracts::BuildStatus::Cancelled);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(result.diagnostics.empty());
    CHECK(!fs::exists(scratch));
    CHECK(removeTempDir(dir));
}

void buildScriptCancelled() {
    ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "cancelled")) {
        return;
    }
    const fs::path dir = unicodeTempDir("script-build-cancel");
    const fs::path scratch = dir / "build scratch";
    // No compiler finishes these 2^60 evaluations, so the build is still running when it is cancelled.
    writeFile(dir / "endless.hpp",
              "constexpr long long spin(long long count) {\n"
              "    long long sum = 0;\n"
              "    for (long long i = 0; i < count; ++i) sum += i % 7;\n"
              "    return sum;\n"
              "}\n"
              "template <int Depth, long long Path>\n"
              "constexpr long long endless = spin(50000 + Path % 100) + endless<Depth - 1, 2 * Path>\n"
              "    + endless<Depth - 1, 2 * Path + 1>;\n"
              "template <long long Path> constexpr long long endless<0, Path> = 0;\n");
    environment.build.extraIncludeDirs.push_back(utf8Path(dir));
    ScriptBuildRequest request;
    request.id = contracts::BuildId{45};
    request.document = contracts::DocumentVersion{contracts::DocumentId{10}, 1};
    request.source =
        "#include \"endless.hpp\"\n"
        "constexpr long long scriptValue = endless<60, 0>;\n"
        "(void)scriptValue;\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(120000);

    engine::CancelToken token;
    int observed = 0;
    std::vector<long long> trackedPids;
    std::thread canceller([&] {
        waitUntil([&] {
            const auto pids = ownCompilerProcessIdsForBuildTests();
            for (long long pid : pids) {
                if (std::find(trackedPids.begin(), trackedPids.end(), pid) == trackedPids.end())
                    trackedPids.push_back(pid);
            }
            observed = static_cast<int>(pids.size());
            return observed >= 2;
        }, 60000);
        token.cancel();
    });
    const contracts::BuildResult result = buildScript(environment, request, token);
    canceller.join();
    if (result.status != contracts::BuildStatus::Cancelled) {
        dumpBuildResult("buildScriptCancelled", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::Cancelled);
    CHECK(observed >= 2);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(waitUntil([&] {
        if (!ownCompilerProcessIdsForBuildTests().empty()) return false;
        return std::none_of(trackedPids.begin(), trackedPids.end(), [](long long pid) { return pidAlive(pid); });
    }, 5000));
    CHECK(removeTempDir(dir));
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
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
    request.scratchDir = utf8Path(scratch);
    request.timeout = std::chrono::milliseconds(1);

    const contracts::BuildResult result = buildScript(environment, request);
    if (result.status != contracts::BuildStatus::TimedOut) {
        dumpBuildResult("buildScriptTimedOut", result, request.source);
    }
    CHECK(result.status == contracts::BuildStatus::TimedOut);
    checkBuildEcho(result, request, environment);
    CHECK(result.artifactPathUtf8.empty());
    CHECK(waitUntil([&] { return ownCompilerProcessIdsForBuildTests().empty(); }, 5000));
    CHECK(removeTempDir(dir));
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
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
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
    CHECK(removeTempDir(dir));
}

#if !defined(_WIN32)
// A compiler that dies or fails without a message still leaves a reason.
void buildScriptCompilerFailureReason() {
    const fs::path dir = unicodeTempDir("script-build-crash");
    const auto logOf = [&dir](const char* body) {
        const fs::path compiler = dir / "fake-clang++";
        {
            std::ofstream out(compiler, std::ios::binary);
            out << "#!/bin/sh\n" << body << "\n";
        }
        fs::permissions(compiler, fs::perms::owner_all);
        ScriptEnvironment environment;
        environment.build.compilerPath = utf8Path(compiler);
        environment.build.compilerId = "Clang";
        environment.build.sharedLibrarySuffix = ".so";
        ScriptBuildRequest request;
        request.id = contracts::BuildId{49};
        request.document = contracts::DocumentVersion{contracts::DocumentId{12}, 6};
        request.source = "int scriptValue = 1; (void)scriptValue;";
        request.scratchDir = utf8Path(dir / "build scratch");
        const contracts::BuildResult result = buildScript(environment, request);
        CHECK(result.status == contracts::BuildStatus::Failed);
        checkBuildEcho(result, request, environment);
        CHECK(result.artifactPathUtf8.empty());
        return result.logUtf8;
    };
    checkBytesEqual("crash log", "error: The compiler was stopped by signal 9.\npartial output\n",
                    logOf("echo partial output; kill -KILL $$"));
    checkBytesEqual("silent failure log", "error: The compiler failed with exit code 3 and no message.\n",
                    logOf("exit 3"));
    checkBytesEqual("reported failure log", "fatal: no space left\n",
                    logOf("echo 'fatal: no space left' >&2; exit 1"));
    CHECK(removeTempDir(dir));
}
#endif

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
// so the non-lifecycle declaration in process_script is used). The caller
// parses it back independently with strtod as the oracle.
std::string emittedDefaultFor(double value, bool intDeclaration) {
    Parameter probe;
    probe.varName = "probe";
    probe.decimals = intDeclaration ? 0 : 2;
    probe.defaultValue = value;
    const std::string script = "int scriptValue = 1;\n(void)scriptValue;\n";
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
        "int scriptValue = static_cast<int>(big + frac);\n"
        "(void)scriptValue;\n";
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
    // An exponent shifts the same displayed decimal places as writing the
    // decimal out. Keep the two-place floor and still honor explicit bounds.
    const auto expectedPlaces = [](const char* line, int places) {
        const auto parameters = parseParameters(line);
        CHECK(parameters.size() == 1);
        if (parameters.size() == 1) {
            CHECK(parameters[0].decimals == places);
        }
    };
    expectedPlaces("double fine = 2e-4; // @interactive", 4);
    expectedPlaces("double fine = 0.0002; // @interactive", 4);
    expectedPlaces("float fine = 2.5E-4f; // @interactive", 5);
    expectedPlaces("double fine = 1.2345e+1; // @interactive", 3);
    expectedPlaces("double fine = 1.2345e+2; // @interactive", 2);
    expectedPlaces("double fine = 2e-4; // @interactive-range(0, 0.00015)", 5);
    // A suffixed literal has the value of its own type before conversion.
    expectParam("double probe = 16777217.0f; // @interactive", 16777216.0);
    expectParam("double probe = -16777217.0F; // @interactive", -16777216.0);
    expectParam("int probe = 16777217.0f; // @interactive", 16777216.0);
    // The exposed default is the value assigned by C++, not the fractional literal.
    expectParam("int probe = 2.9; // @interactive", 2.0);
    expectParam("int probe = -2.9; // @interactive", -2.0);
    expectParam("double probe = 0.1f; // @interactive", static_cast<double>(0.1f));
    expectParam("double probe = 0.1L; // @interactive", static_cast<double>(0.1L));
    expectParam("float probe = 0.1f; // @interactive", static_cast<double>(0.1f));
    expectParam("float probe = 0.1; // @interactive", static_cast<double>(0.1f));
    expectParam("float probe = 16777217; // @interactive", 16777216.0);
    expectNoParam("float probe = 1e300; // @interactive");
    {
        // Every value the slider can send fits the generated float.
        constexpr double floatMax = static_cast<double>(std::numeric_limits<float>::max());
        const std::string huge = "1" + std::string(40, '0'); // ranges take no exponent
        for (const std::string& line : {"float probe = 1.0f; // @interactive-range(-" + huge + ", " + huge + ")",
                                        std::string("float probe = 3e38f; // @interactive")}) {
            const std::vector<Parameter> parameters = parseParameters(line);
            CHECK(parameters.size() == 1U);
            if (parameters.size() != 1U) continue;
            CHECK(parameters[0].isFloat);
            CHECK(parameters[0].minValue >= -floatMax);
            CHECK(parameters[0].maxValue == floatMax);
        }
        const std::vector<Parameter> wide = parseParameters("double probe = 1.0; // @interactive-range(0, " + huge + ")");
        CHECK(wide.size() == 1U && !wide[0].isFloat && wide[0].maxValue == 1e40);
    }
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
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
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

    // A parameter-shaped line inside a block comment is commented-out text:
    // no parameter, no generated declaration, and the line is left as written.
    const std::string blockedScript =
        "/*\n"
        "int blocked = 3; // @interactive\n"
        "*/\n"
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
    const std::vector<Parameter> blockedParams = parseParameters(blockedScript);
    CHECK(blockedParams.empty());
    const std::string blockedText = generateUnifiedSource(blockedScript, blockedParams).text;
    CHECK(blockedText.find("[interactive parameter]") == std::string::npos);
    CHECK(countOccurrences(blockedText, "int blocked =") == 1);

    // A caller-supplied parameter with sourceLine == -1 still gets its
    // declaration, and no script line is commented out for it.
    Parameter external;
    external.varName = "external";
    external.decimals = 2;
    external.defaultValue = 1.5;
    const std::string externalScript = "int scriptValue = 1;\n(void)scriptValue;\n";
    const std::string externalText = generateUnifiedSource(externalScript, {external}).text;
    CHECK(countOccurrences(externalText, "double external =") == 1);
    CHECK(externalText.find("[interactive parameter]") == std::string::npos);

    // Int literals outside the int range are rejected as parameters and
    // their lines stay live (0xFFFFFFFF keeps its ordinary -1 meaning).
    const std::string overflowScript =
        "int overflow = 0xFFFFFFFF; // @interactive\n"
        "int overflowDec = 2147483648; // @interactive\n"
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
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
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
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
    CHECK(mappedLineContains(5, "int scriptValue = 1;"));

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
        "(void)processBad;\n";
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
    CHECK(removeTempDir(dir));
}

void includeCommentContinuations() {
    for (const std::string& script : {
             std::string("#include <iomanip> /* note\n#include \"example.hpp\"\n*/\n#include <sstream>\n"),
             std::string("#include <iomanip> // note: \\\n#include \"example.hpp\"\n#include <sstream>\n")}) {
        const auto generated = generateUnifiedSource(script, {});
        const auto physical = splitLines(generated.text);
        const auto original = splitLines(script);
        const auto& continuation = generated.sourceMap[1];
        CHECK(continuation.isValid());
        CHECK(continuation.wrapperColumnOffset == 0);
        CHECK(continuation.wrapperLine >= 0 && static_cast<std::size_t>(continuation.wrapperLine) < physical.size());
        if (continuation.wrapperLine >= 0 && static_cast<std::size_t>(continuation.wrapperLine) < physical.size())
            CHECK(physical[static_cast<std::size_t>(continuation.wrapperLine)] == original[1]);
        const auto hoisted = generated.text.find("// Hoisted user includes");
        CHECK(hoisted != std::string::npos);
        if (hoisted != std::string::npos) {
            const auto end = generated.text.find("\n\n", hoisted);
            CHECK(end != std::string::npos);
            if (end != std::string::npos)
                CHECK(generated.text.substr(hoisted, end - hoisted)
                      == "// Hoisted user includes\n#include <iomanip>\n#include <sstream>");
        }
    }

    // A parameter declaration on a physical continuation of // remains
    // comment text; the next actual declaration is still recognized.
    const std::string parameters =
        "// Disabled parameter example: \\\n"
        "int commented = 3; // @interactive\n"
        "int active = 5; // @interactive\n";
    const auto parsed = parseParameters(parameters);
    CHECK(parsed.size() == 1U);
    if (parsed.size() == 1U) {
        CHECK(parsed[0].varName == "active");
        CHECK(parsed[0].sourceLine == 2);
    }
    CHECK(findParameterIssues(parameters).empty());
}

void literalIncludeSourceMap() {
    const std::string script =
        "/*\n#include \"comment.hpp\"\n*/\n"
        "const char* text = R\"example(first\n"
        "#include \"literal.hpp\"\n"
        "  last\n"
        ")example\";\n"
        "#include <sstream>\n"
        "(void)text;\n";
    const auto generated = generateUnifiedSource(script, parseParameters(script));
    const auto physical = splitLines(generated.text);
    const auto original = splitLines(script);
    CHECK(generated.sourceMap.size() == original.size() + 1U); // Trailing empty row.
    for (std::size_t i : {1U, 2U, 4U, 5U, 6U, 7U}) {
        const auto& entry = generated.sourceMap[i];
        CHECK(entry.isValid());
        CHECK(entry.wrapperColumnOffset == 0);
        CHECK(entry.wrapperLine >= 0 && static_cast<std::size_t>(entry.wrapperLine) < physical.size());
        if (entry.wrapperLine >= 0 && static_cast<std::size_t>(entry.wrapperLine) < physical.size())
            CHECK(physical[static_cast<std::size_t>(entry.wrapperLine)] == original[i]);
    }
    const auto hoisted = generated.text.find("// Hoisted user includes");
    CHECK(hoisted != std::string::npos);
    if (hoisted != std::string::npos) {
        const auto end = generated.text.find("\n\n", hoisted);
        CHECK(end != std::string::npos);
        if (end != std::string::npos)
            CHECK(generated.text.substr(hoisted, end - hoisted)
                  == "// Hoisted user includes\n#include <sstream>");
    }
}

void commentedLifecycleMarkers() {
    const std::string commented =
        "/* disabled lifecycle\n"
        "@init\n"
        "int oldValue = 3; // @interactive\n"
        "@endinit\n"
        "@release\n"
        "@endrelease\n"
        "*/\n"
        "int scriptValue = 1;\n"
        "(void)scriptValue;\n";
    CHECK(parseParameters(commented).empty());
    const auto generated = generateUnifiedSource(commented, parseParameters(commented));
    CHECK(generated.text.find("#error") == std::string::npos);
    CHECK(generated.text.find("#include <coroutine>") == std::string::npos);
    CHECK(generated.text.find("@init") != std::string::npos);
    CHECK(generated.text.find("@endrelease") != std::string::npos);
    compileAndLoad("script-commented-lifecycle", {}, commented);

    const std::string active =
        "/* disabled lifecycle\n"
        "@release\n"
        "@endrelease\n"
        "*/\n"
        "const char* example = R\"marker(\n"
        "@init\n"
        "@endinit\n"
        ")marker\";\n"
        "const char* literal = \"/*\"; // ordinary string\n"
        "@init\n"
        "int counter = 0;\n"
        "/*\n"
        "@endinit\n"
        "*/\n"
        "@endinit\n"
        "++counter; (void)example; (void)literal;\n"
        "@release\n"
        "(void)counter;\n"
        "@endrelease\n";
    const auto activeGenerated = generateUnifiedSource(active, parseParameters(active));
    CHECK(activeGenerated.text.find("#error") == std::string::npos);
    CHECK(activeGenerated.text.find("#include <coroutine>") != std::string::npos);
    compileAndLoad("script-active-lifecycle-after-comment", {}, active);
}

void compilesForInteractiveFixes() {
    // A const declaration rejected by the parameter parser stays live code.
    compileAndLoad("script-const-interactive", {},
                   "const int gain = 3; // @interactive\n"
                   "int mirror = gain;\n"
                   "(void)mirror; (void)gain;\n");
    // An expression default stays live code with the written meaning.
    compileAndLoad("script-expr-interactive", {},
                   "int base = 2;\n"
                   "int expr = base + 1; // @interactive\n"
                   "(void)expr;\n");
    // Code before @init can use a parameter.
    compileAndLoad("script-preamble-param", {},
                   "int shared = 10; // @interactive\n"
                   "int doubled = shared * 2;\n"
                   "@init\n"
                   "    int initLocal = doubled + shared;\n"
                   "    (void)initLocal;\n"
                   "@endinit\n"
                   "int scriptValue = 1; (void)scriptValue;\n");
}

void parameterIssues() {
    const auto issuesOn = [](std::string_view source, int line) {
        std::vector<ParameterIssue> found;
        for (const ParameterIssue& issue : findParameterIssues(source)) {
            if (issue.sourceLine == line) {
                found.push_back(issue);
            }
        }
        return found;
    };
    const auto expectIssue = [&](std::string_view source, int line, const char* needle) {
        const std::vector<ParameterIssue> found = issuesOn(source, line);
        bool ok = false;
        for (const ParameterIssue& issue : found) {
            ok = ok || issue.message.find(needle) != std::string::npos;
        }
        if (!ok) {
            std::fprintf(stderr, "missing issue on line %d containing '%s' in source: %.*s\n",
                         line, needle, static_cast<int>(source.size()), source.data());
            for (const ParameterIssue& issue : findParameterIssues(source)) {
                std::fprintf(stderr, "  line %d: %s\n", issue.sourceLine, issue.message.c_str());
            }
        }
        CHECK(ok);
    };
    const auto expectNoIssue = [&](std::string_view source, int line) {
        CHECK(issuesOn(source, line).empty());
    };

    // One message per reason.
    expectIssue("auto gain = 5; // @interactive\n", 0, "int, float, double or bool");
    expectIssue("const int gain = 3; // @interactive\n", 0, "int, float, double or bool");
    expectIssue("unsigned gain = 5; // @interactive\n", 0, "int, float, double or bool");
    expectIssue("int gain = other + 1; // @interactive\n", 0, "single literal");
    expectIssue("double gain = other; // @interactive\n", 0, "single literal");
    expectIssue("double gain = compute(); // @interactive\n", 0, "single literal");
    expectIssue("bool enabled = yes; // @interactive\n", 0, "single literal");
    expectIssue("bool enabled = 2; // @interactive\n", 0, "single literal");
    expectIssue("int caf\xC3\xA9 = 5; // @interactive\n", 0, "ASCII");
    expectIssue("int 2cool = 5; // @interactive\n", 0, "ASCII");
    expectIssue("int gain = 2147483648; // @interactive\n", 0, "does not fit in int");
    expectIssue("int gain = 0xFFFFFFFF; // @interactive\n", 0, "does not fit in int");
    expectIssue("float gain = 1e300; // @interactive\n", 0, "does not fit in float");
    expectIssue("double gain = -5u; // @interactive\n", 0, "unsigned");
    expectIssue("int gain = 5 // @interactive\n", 0, "add ';'");
    expectIssue("int gain {5}; // @interactive\n", 0, "not recognized");
    expectIssue("gain = 5; // @interactive\n", 0, "not recognized");
    expectIssue("gain += 5; // @interactive\n", 0, "not recognized");
    // The marker match is case-insensitive, range suffix included.
    expectIssue("int gain = other; // @INTERACTIVE\n", 0, "single literal");
    expectIssue("int gain = other; // @interactive-range(0, 10)\n", 0, "single literal");

    // Valid parameters are never issues.
    expectNoIssue("int gain = 5; // @interactive\n", 0);
    expectNoIssue("INT gain = 5; // @Interactive\n", 0);
    expectNoIssue("bool enabled = true; // @interactive\n", 0);
    expectNoIssue("int big = 1'000; // @interactive\n", 0);
    expectNoIssue("int gain = 2147483647; // @interactive\n", 0);
    CHECK(parseParameters("int gain = 5; // @interactive\n").size() == 1U);
    CHECK(findParameterIssues("int gain = 5; // @interactive\n").empty());

    // Only a comment: commented-out declarations and prose are not issues.
    expectNoIssue("// int gain = other; // @interactive\n", 0);
    expectNoIssue("// @interactive makes a slider\n", 0);
    expectNoIssue("int gain = 5; // see @interactive docs\n", 0);

    // Inside block comments (single- and multi-line) the marker is text.
    expectNoIssue("/* int gain = other; // @interactive */\n", 0);
    expectNoIssue("/*\nint gain = other; // @interactive\n*/\n", 1);
    // ... and a commented-out valid declaration is not a parameter either.
    {
        const std::string commented =
            "/*\nint gain = 5; // @interactive\n*/\nint gain = 7; // @interactive\n";
        const std::vector<Parameter> live = parseParameters(commented);
        CHECK(live.size() == 1U);
        CHECK(live.size() == 1U && live[0].sourceLine == 3 && live[0].defaultValue == 7.0);
        CHECK(findParameterIssues(commented).empty());
    }
    CHECK(parseParameters("int a = 1; /* open\n*/\nint b = 2; // @interactive\n").size() == 1U);
    CHECK(parseParameters("// /* not a block\nint b = 2; // @interactive\n").size() == 1U);
    CHECK(parseParameters("auto s = \"/*\";\nint b = 2; // @interactive\n").size() == 1U);
    expectIssue("/* note */ int gain = other; // @interactive\n", 0, "single literal");
    expectNoIssue("/* note */ // @interactive\n", 0);

    // Raw strings: a comment opener inside one is text, also across lines,
    // and the code after it is live again.
    const auto expectOnly = [&](const std::string& source, int line, std::size_t issues) {
        const std::vector<Parameter> live = parseParameters(source);
        CHECK(live.size() == 1U && live[0].sourceLine == line);
        CHECK(findParameterIssues(source).size() == issues);
    };
    expectOnly("auto s = R\"(\n/* text\n)\";\ndouble gain = 1.0; // @interactive\n", 3, 0);
    expectOnly("auto s = u8R\"x(a )\" /*\r\n)x\"; int k = 1;\r\nint b = 2; // @interactive\r\n", 2, 0);
    expectOnly("auto s = R\"(/*)\";\nint b = 2; // @interactive\nint c = b; // @interactive\n", 1, 1);
    expectOnly("auto s = R\"(\nint text = 5; // @interactive\nint t = b; // @interactive\n)\";\n"
               "int b = 2; // @interactive\n", 4, 0);
    expectOnly("auto s = R\"a(\" // @interactive)a\";\nint b = 2; // @interactive\n", 1, 0);
    expectOnly("// R\"(\nint b = 2; // @interactive\n", 1, 0);
    expectOnly("/* R\"( */\nint b = 2; // @interactive\n", 1, 0);
    expectOnly("auto s = \"R\\\"(\";\nint b = 2; // @interactive\n", 1, 0);
    expectOnly("int n = 1'000 + 0xF'F; auto c = '\"';\nint b = 2; // @interactive\n", 1, 0);
    expectOnly("auto s = R\"(\n)\"; /*\nint a = 1; // @interactive\n*/\nint b = 2; // @interactive\n", 4, 0);

    // The marker inside a string literal is not a line comment.
    expectNoIssue("const char* label = \"// @interactive\";\n", 0);
    expectNoIssue("const char* label = \"@interactive\"; // a note\n", 0);
    expectIssue("int big = 1'000 + other; // @interactive\n", 0, "single literal");

    // CRLF and CR line numbering follows the parameter parser.
    const std::string crlf =
        "int ok = 1; // @interactive\r\n"
        "int bad = other; // @interactive\r\n"
        "const int alsoBad = 3; // @interactive\r\n";
    CHECK(findParameterIssues(crlf).size() == 2U);
    expectIssue(crlf, 1, "single literal");
    expectIssue(crlf, 2, "int, float, double or bool");
    expectNoIssue(crlf, 0);
    expectIssue("int bad = other; // @interactive\rint ok = 1; // @interactive\r", 0,
                "single literal");

    // Shared classification: no line is both a parameter and an issue.
    const std::string mixed =
        "int slider = 5; // @interactive\n"
        "auto probe = 5; // @interactive\n"
        "int literal = other; // @interactive\n"
        "bool toggle = false; // @interactive\n";
    const std::vector<Parameter> params = parseParameters(mixed);
    const std::vector<ParameterIssue> mixedIssues = findParameterIssues(mixed);
    CHECK(params.size() == 2U);
    CHECK(mixedIssues.size() == 2U);
    for (const Parameter& parameter : params) {
        CHECK(issuesOn(mixed, parameter.sourceLine).empty());
    }
}

void buildScriptParameterIssuesWarn() {
    const ScriptEnvironment environment = detectedBuildEnvironment();
    if (!buildEnvironmentUsable(environment, "parameter issues")) {
        return;
    }
    const auto scriptDiagnostics = [](const contracts::BuildResult& result) {
        std::vector<contracts::Diagnostic> found;
        for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
            if (diagnostic.source == "script") {
                found.push_back(diagnostic);
            }
        }
        return found;
    };

    // A succeeding build: the const line stays live code (the build passes)
    // but warns, over its whole line, without touching the valid slider.
    {
        const fs::path dir = unicodeTempDir("script-build-issues-ok");
        ScriptBuildRequest request;
        request.id = contracts::BuildId{60};
        request.document = contracts::DocumentVersion{contracts::DocumentId{20}, 1};
        request.source =
            "int gain = 5; // @interactive\n"
            "int scriptValue = 1;\n"
            "const int frozen = 3; // @interactive\n"
            "(void)frozen; (void)gain; (void)scriptValue;\n";
        request.scratchDir = utf8Path(dir / "build scratch");
        request.timeout = std::chrono::milliseconds(300000);
        const contracts::BuildResult result = buildScript(environment, request);
        if (result.status != contracts::BuildStatus::Succeeded) {
            dumpBuildResult("buildScriptParameterIssuesWarn(ok)", result, request.source);
        }
        CHECK(result.status == contracts::BuildStatus::Succeeded);
        const std::vector<contracts::Diagnostic> warnings = scriptDiagnostics(result);
        CHECK(warnings.size() == 1U);
        if (warnings.size() == 1U) {
            const std::size_t lineStart = request.source.find("const int frozen");
            const std::size_t lineEnd = request.source.find('\n', lineStart);
            CHECK(warnings[0].severity == contracts::Severity::Warning);
            CHECK(warnings[0].document == request.document);
            CHECK(warnings[0].range.start == lineStart && warnings[0].range.end == lineEnd);
            CHECK(warnings[0].message.find("frozen") != std::string::npos);
            CHECK(warnings[0].message.find("int, float, double or bool") != std::string::npos);
        }
        CHECK(result.logUtf8.find("dynamic_filter.cpp:3: warning: No slider for 'frozen'")
              != std::string::npos);
        CHECK(result.logUtf8.find("No slider for 'gain'") == std::string::npos);
        CHECK(removeTempDir(dir));
    }

    // A failing build: the same warning alongside the compiler error.
    {
        const fs::path dir = unicodeTempDir("script-build-issues-failed");
        ScriptBuildRequest request;
        request.id = contracts::BuildId{61};
        request.document = contracts::DocumentVersion{contracts::DocumentId{21}, 1};
        request.source =
            "auto probe = 5; // @interactive\n"
            "auto bad = undefinedSymbolForIssues;\n"
            "int scriptValue = 1;\n"
            "(void)scriptValue;\n"
            "(void)probe; (void)bad;\n";
        request.scratchDir = utf8Path(dir / "build scratch");
        request.timeout = std::chrono::milliseconds(300000);
        const contracts::BuildResult result = buildScript(environment, request);
        if (result.status != contracts::BuildStatus::Failed) {
            dumpBuildResult("buildScriptParameterIssuesWarn(failed)", result, request.source);
        }
        CHECK(result.status == contracts::BuildStatus::Failed);
        bool sawCompilerError = false;
        for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
            sawCompilerError = sawCompilerError
                || (diagnostic.source == "compiler" && diagnostic.severity == contracts::Severity::Error);
        }
        CHECK(sawCompilerError);
        const std::vector<contracts::Diagnostic> warnings = scriptDiagnostics(result);
        CHECK(warnings.size() == 1U);
        if (warnings.size() == 1U) {
            CHECK(warnings[0].range.start == 0U);
            CHECK(warnings[0].message.find("probe") != std::string::npos);
        }
        CHECK(result.logUtf8.find("dynamic_filter.cpp:1: warning: No slider for 'probe'")
              != std::string::npos);
        CHECK(removeTempDir(dir));
    }

    // The log stays bounded by maxLogBytes; diagnostics and status do not move.
    {
        const fs::path dir = unicodeTempDir("script-build-issues-bounded");
        ScriptBuildRequest request;
        request.id = contracts::BuildId{62};
        request.document = contracts::DocumentVersion{contracts::DocumentId{22}, 1};
        request.source =
            "auto probe = 5; // @interactive\n"
            "int scriptValue = 1; (void)scriptValue;\n";
        request.scratchDir = utf8Path(dir / "build scratch");
        request.timeout = std::chrono::milliseconds(300000);
        request.maxLogBytes = 16;
        const contracts::BuildResult result = buildScript(environment, request);
        CHECK(result.status == contracts::BuildStatus::Succeeded);
        CHECK(result.logUtf8.size() <= 16U);
        CHECK(result.logTruncated);
        CHECK(scriptDiagnostics(result).size() == 1U);
        CHECK(removeTempDir(dir));
    }
}

void hostProfileMergesEditorData() {
    HostProfile profile;
    profile.completions = {{"publish()", "→ void", "Method"},
                           {"read()", "→ double", "Method"},
                           {"hostInternalThing()", "→ void", "Method"}};
    profile.reference = "HOST REFERENCE TEXT\n";
    profile.hiddenNamePrefixes = {"hostInternal"};
    profile.emphasizedCalls = {"publish", "inspect", "checkpoint"};
    profile.scriptTemplate = "// Host script template\n";

    const std::vector<CatalogEntry> entries = completions(profile);
    bool sawPublish = false;
    bool sawRead = false;
    bool sawCheckpoint = false;
    for (const CatalogEntry& entry : entries) {
        sawPublish = sawPublish || entry.insertText == "publish()";
        sawRead = sawRead || entry.insertText == "read()";
        sawCheckpoint = sawCheckpoint || entry.insertText == "checkpoint()";
    }
    CHECK(sawPublish && sawRead && sawCheckpoint);
    CHECK(completions().size() + 2U == entries.size());
    CHECK(helpHtml("publish", "", profile).find("void") != std::string::npos);
    CHECK(helpHtml("publish", "").empty());
    CHECK(helpHtml("checkpoint", "", profile).find("total") != std::string::npos);
    CHECK(referenceText(profile).find("HOST REFERENCE TEXT") != std::string::npos);
    CHECK(referenceText().find("HOST REFERENCE TEXT") == std::string::npos);
    CHECK(isGeneratedSymbol("hostInternalThing", profile));
    CHECK(!isGeneratedSymbol("hostInternalThing"));
    const Dialect actual = dialect(profile);
    const auto hasCall = [&](const char* name) {
        return std::find(actual.editing.emphasizedCalls.begin(),
                         actual.editing.emphasizedCalls.end(), name) != actual.editing.emphasizedCalls.end();
    };
    CHECK(hasCall("checkpoint"));
    CHECK(hasCall("publish"));
    CHECK(hasCall("inspect"));
    const Dialect neutral = dialect();
    const auto neutralHasCall = [&](const char* name) {
        return std::find(neutral.editing.emphasizedCalls.begin(),
                         neutral.editing.emphasizedCalls.end(), name) != neutral.editing.emphasizedCalls.end();
    };
    CHECK(neutralHasCall("checkpoint"));
    CHECK(!neutralHasCall("publish"));
    CHECK(!neutralHasCall("inspect"));
    CHECK(document::defaultTemplate(profile) == profile.scriptTemplate);
    CHECK(document::newScriptTemplate(profile) == profile.scriptTemplate);
    CHECK(document::defaultTemplate().find("get()") == std::string::npos);
    CHECK(document::newScriptTemplate().find("get()") == std::string::npos);
}

bool buildRequest(const ScriptEnvironment& environment, const fs::path& scratch,
                  const std::string& source, const fs::path& reuse,
                  contracts::BuildResult* result, const engine::CancelToken& cancel = engine::CancelToken()) {
    ScriptBuildRequest request;
    request.id = contracts::BuildId{77};
    request.document = contracts::DocumentVersion{contracts::DocumentId{30}, 2};
    request.source = source;
    request.scratchDir = utf8Path(scratch);
    request.reuseDir = reuse.empty() ? std::string() : utf8Path(reuse);
    request.timeout = std::chrono::milliseconds(300000);
    *result = buildScript(environment, request, cancel);
    return true;
}

bool hasDiagnosticCovering(const contracts::BuildResult& result, const std::string& source,
                           std::size_t needlePos, std::size_t needleLength,
                           contracts::Severity severity = contracts::Severity::Error) {
    for (const contracts::Diagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.severity == severity && diagnostic.source == "compiler"
            && diagnostic.range.start <= needlePos
            && diagnostic.range.end >= needlePos + needleLength) {
            return true;
        }
    }
    return false;
}

void hostSourceFailuresAndVisibility() {
    const fs::path root = unicodeTempDir("host-profile-build");
    const fs::path hostDir = root / "host";
    copyTestHost(hostDir);
    HostProfile profile = testHostProfileForDir(utf8Path(hostDir));
    engine::LibraryRegistry registry;
    const auto envFor = [&](const HostProfile& p, const char* tag) {
        ScriptEnvironment env = detectScriptEnvironment(
            engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, p);
        if (!env.build.validationError().empty()) {
            std::fprintf(stderr, "skip host-profile %s: %s\n", tag, env.build.validationError().c_str());
            return std::optional<ScriptEnvironment>{};
        }
        return std::optional<ScriptEnvironment>(std::move(env));
    };

    if (const auto goodEnv = envFor(profile, "good")) {
        const std::string hostScript =
            "const double first = in.value(0);\n"
            "if (in.fail()) {\n"
            "    throw std::runtime_error(\"host requested failure\");\n"
            "}\n"
            "in.publish(first + 1.5);\n";
        contracts::BuildResult result;
        const fs::path reuse = root / "reuse-good";
        buildRequest(*goodEnv, root / "scratch-good", hostScript, reuse, &result);
        if (result.status != contracts::BuildStatus::Succeeded) {
            dumpBuildResult("host profile compile", result, hostScript);
        }
        CHECK(result.status == contracts::BuildStatus::Succeeded);
        CHECK(result.diagnostics.empty());
        CHECK(!result.artifactPathUtf8.empty());
        CHECK(fs::is_regular_file(pathFromUtf8(result.artifactPathUtf8)));

        // The compiled host source lives under reuseDir/<configuration id in hex>/.
        char hex[32];
        std::snprintf(hex, sizeof(hex), "%llx",
                      static_cast<unsigned long long>(configurationId(*goodEnv).value));
        const fs::path objectDir = reuse / hex;
        std::error_code ec;
        CHECK(fs::is_directory(objectDir, ec));
        bool sawObject = false;
        for (const auto& entry : fs::directory_iterator(objectDir, ec)) {
            const std::string name = entry.path().filename().string();
            if (name.size() >= 2 && (name.compare(name.size() - 2, 2, ".o") == 0
                                     || name.compare(name.size() - 4, 4, ".obj") == 0)) {
                sawObject = true;
            }
        }
        CHECK(sawObject);

        // The second script of the same configuration reuses the object even
        // though the host source file is no longer present.
        const fs::path movedSource = hostDir / "script_host.cpp.moved";
        std::error_code moveEc;
        fs::rename(hostDir / "script_host.cpp", movedSource, moveEc);
        CHECK(!moveEc);
        contracts::BuildResult second;
        buildRequest(*goodEnv, root / "scratch-good-second",
                     "in.publish(in.value(0) * 2.0);\n", reuse, &second);
        if (second.status != contracts::BuildStatus::Succeeded) {
            dumpBuildResult("host source reuse", second, "in.publish(in.value(0) * 2.0);\n");
        }
        CHECK(second.status == contracts::BuildStatus::Succeeded);
        // The file name ends with .o or .obj; there is one host source.
        const fs::path object = fs::directory_iterator(objectDir)->path();
        const auto monthsAgo = fs::file_time_type::clock::now() - std::chrono::hours(24 * 90);
        fs::last_write_time(object, monthsAgo);
        contracts::BuildResult third;
        buildRequest(*goodEnv, root / "scratch-good-third", "in.publish(1.0);\n", reuse, &third);
        CHECK(third.status == contracts::BuildStatus::Succeeded);
        CHECK(fs::last_write_time(object) > monthsAgo + std::chrono::hours(24)); // Its use is recorded.
        std::error_code restoreEc;
        fs::rename(movedSource, hostDir / "script_host.cpp", restoreEc);
        CHECK(!restoreEc);

        // An object that a lost computer left empty is compiled again. That build also removes what no build used for
        // a month, with what interrupted compiles left there, and nothing that is not a file of a host compile.
        writeFile(object, "");
        const auto addObject = [&](const char* directory, const char* name, const bool old) {
            fs::create_directories(reuse / directory);
            writeFile(reuse / directory / name, "object");
            if (old) fs::last_write_time(reuse / directory / name, monthsAgo);
        };
        addObject("abc1", "host_0_old.o", true);
        addObject("abc2", "host_0_old.o", true);
        addObject("abc2", "host_1_recent.o", false);
        addObject("abc3", "host_0_old.o", true);
        addObject("abc3", "notes.txt", true);
        addObject("abc4", "script_host_1-0a1b2c3d.o.tmp", true); // Every compile of this configuration was interrupted.
        addObject("abc5", "host_0_old.o", true);
        addObject("abc5", "script_host_1.obj", true);
        addObject("abc5", "compile_script_host_1.cmd", true);
        addObject("abc6", "host_0_old.o", true);
        addObject("abc6", "script_host_1-0a1b2c3d.o.tmp", false); // A compile may still be running.
        addObject("documents", "host_0_old.o", true);
        contracts::BuildResult repaired;
        buildRequest(*goodEnv, root / "scratch-repaired", "in.publish(1.0);\n", reuse, &repaired);
        if (repaired.status != contracts::BuildStatus::Succeeded) {
            dumpBuildResult("empty host object", repaired, "in.publish(1.0);\n");
        }
        CHECK(repaired.status == contracts::BuildStatus::Succeeded);
        CHECK(fs::file_size(object) > 0);
        CHECK(!fs::exists(reuse / "abc1"));
        CHECK(fs::exists(reuse / "abc2" / "host_0_old.o") && fs::exists(reuse / "abc2" / "host_1_recent.o"));
        CHECK(fs::exists(reuse / "abc3" / "host_0_old.o") && fs::exists(reuse / "abc3" / "notes.txt"));
        CHECK(!fs::exists(reuse / "abc4"));
        CHECK(!fs::exists(reuse / "abc5"));
        CHECK(fs::exists(reuse / "abc6" / "host_0_old.o"));
        CHECK(fs::exists(reuse / "documents" / "host_0_old.o"));

        // A script error still keeps its script byte range.
        const std::string badScript = "int broken = undefinedHostProfileSymbol;\n(void)broken;\n";
        contracts::BuildResult bad;
        buildRequest(*goodEnv, root / "scratch-script-error", badScript, root / "reuse-bad-script", &bad);
        const bool exact = hasExactDiagnostic(bad, badScript, "undefinedHostProfileSymbol",
                                              contracts::Severity::Error,
                                              contracts::DocumentVersion{contracts::DocumentId{30}, 2});
        if (bad.status != contracts::BuildStatus::Failed || !exact) {
            dumpBuildResult("script error with host profile", bad, badScript);
        }
        CHECK(bad.status == contracts::BuildStatus::Failed);
        CHECK(exact);
        CHECK(bad.logUtf8.find("host's part") == std::string::npos);

        // An error inside a host header that the script caused belongs to the script line.
        const std::string misuse = "int first = 0;\nauto wrong = in.valueAs<char>(0);\n(void)first; (void)wrong;\n";
        contracts::BuildResult misused;
        buildRequest(*goodEnv, root / "scratch-misuse", misuse, reuse, &misused);
        CHECK(misused.status == contracts::BuildStatus::Failed);
        CHECK(misused.logUtf8.find("valueAs needs a type of eight bytes") != std::string::npos);
        CHECK(misused.logUtf8.find("host's part") == std::string::npos);
        CHECK(misused.logUtf8.find("dynamic_filter.cpp:2:") != std::string::npos
              || misused.logUtf8.find("dynamic_filter.cpp(2") != std::string::npos);

        // The declared host input is only visible inside the invocation body.
        const char* bodies[] = {
            "const double bad = in.value(0);\n@init\n    int setup = 0; (void)setup;\n@endinit\nint body = 0; (void)body;\n",
            "@init\n    const double bad = in.value(0);\n@endinit\nint body = 0; (void)body;\n",
            "@init\n    int setup = 0; (void)setup;\n@endinit\nint body = 0; (void)body;\n@release\n    const double bad = in.value(0);\n@endrelease\n",
        };
        for (std::size_t i = 0; i < std::size(bodies); ++i) {
            const std::string source = bodies[i];
            contracts::BuildResult resultForBody;
            buildRequest(*goodEnv, root / ("scratch-invisible-" + std::to_string(i)),
                         source, root / ("reuse-invisible-" + std::to_string(i)), &resultForBody);
            const std::size_t usePos = source.find("in.value");
            const bool covered = usePos != std::string::npos
                && hasDiagnosticCovering(resultForBody, source, usePos, 2);
            if (resultForBody.status != contracts::BuildStatus::Failed || !covered) {
                dumpBuildResult("host input visibility", resultForBody, source);
            }
            CHECK(resultForBody.status == contracts::BuildStatus::Failed);
            CHECK(covered);
        }
    }

    // A host source that does not compile reports the host's part without a
    // script diagnostic.
    if (const auto badSourceEnv = envFor(profile, "bad source")) {
        const fs::path badHostDir = root / "bad-source-host";
        copyTestHost(badHostDir);
        writeFile(badHostDir / "script_host.cpp",
                  readFile(utf8Path(badHostDir / "script_host.cpp")) + "\nthis is not C++;\n");
        HostProfile badProfile = testHostProfileForDir(utf8Path(badHostDir));
        const auto badEnv = envFor(badProfile, "bad source env");
        CHECK(badEnv.has_value());
        if (badEnv) {
            contracts::BuildResult result;
            buildRequest(*badEnv, root / "scratch-bad-source",
                         "int value = 1; (void)value;\n", root / "reuse-bad-source", &result);
            if (result.status != contracts::BuildStatus::Failed
                || result.logUtf8.find("host's part of the script library did not compile") == std::string::npos) {
                dumpBuildResult("host source failure", result, "int value = 1; (void)value;\n");
            }
            CHECK(result.status == contracts::BuildStatus::Failed);
            CHECK(result.logUtf8.find("host's part of the script library did not compile") != std::string::npos);
            CHECK(result.logUtf8.find("script_host") != std::string::npos);
            CHECK(result.diagnostics.empty());
            CHECK(result.artifactPathUtf8.empty());
        }
    }

    // A prelude error is the host's part too.
    if (const auto preludeBase = envFor(profile, "prelude base")) {
        HostProfile badPrelude = profile;
        badPrelude.prelude = "#error \"host prelude error\"\n";
        if (const auto badEnv = envFor(badPrelude, "bad prelude")) {
            contracts::BuildResult result;
            buildRequest(*badEnv, root / "scratch-bad-prelude",
                         "in.publish(in.value(0));\n", root / "reuse-bad-prelude", &result);
            if (result.status != contracts::BuildStatus::Failed
                || result.logUtf8.find("host's part of the script library did not compile") == std::string::npos) {
                dumpBuildResult("host prelude failure", result, "int value = 1; (void)value;\n");
            }
            CHECK(result.status == contracts::BuildStatus::Failed);
            CHECK(result.logUtf8.find("host's part of the script library did not compile") != std::string::npos);
            CHECK(result.logUtf8.find("host prelude error") != std::string::npos);
            CHECK(result.diagnostics.empty());
        }
    }

    // An error inside a host header is the host's part too.
    if (const auto headerBase = envFor(profile, "header base")) {
        const fs::path badHeaderDir = root / "bad-header-host";
        copyTestHost(badHeaderDir);
        writeFile(badHeaderDir / "script_host.hpp",
                  readFile(utf8Path(badHeaderDir / "script_host.hpp")) + "\n#error \"host header error\"\n");
        HostProfile badHeader = testHostProfileForDir(utf8Path(badHeaderDir));
        if (const auto badEnv = envFor(badHeader, "bad header")) {
            contracts::BuildResult result;
            buildRequest(*badEnv, root / "scratch-bad-header",
                         "int value = 1; (void)value;\n", root / "reuse-bad-header", &result);
            if (result.status != contracts::BuildStatus::Failed
                || result.logUtf8.find("host's part of the script library did not compile") == std::string::npos) {
                dumpBuildResult("host header failure", result, "int value = 1; (void)value;\n");
            }
            CHECK(result.status == contracts::BuildStatus::Failed);
            CHECK(result.logUtf8.find("host's part of the script library did not compile") != std::string::npos);
            CHECK(result.logUtf8.find("host header error") != std::string::npos);
            CHECK(result.diagnostics.empty());
        }
    }
    fs::remove_all(root);
}

void hostSourceCompilesConcurrently() {
    const fs::path root = unicodeTempDir("host-concurrent");
    const fs::path hostDir = root / "host";
    copyTestHost(hostDir);
    HostProfile profile = testHostProfileForDir(utf8Path(hostDir));
    engine::LibraryRegistry registry;
    const ScriptEnvironment env = detectScriptEnvironment(
        engine::ToolPaths{}, engine::ToolchainDefaults{}, registry, profile);
    if (!env.build.validationError().empty()) {
        std::fprintf(stderr, "skip host concurrency: %s\n", env.build.validationError().c_str());
        fs::remove_all(root);
        return;
    }
    const fs::path reuse = root / "reuse";
    std::atomic<bool> start{false};
    contracts::BuildResult first;
    contracts::BuildResult second;
    auto worker = [&](const char* tag, contracts::BuildResult* result) {
        while (!start.load()) {
            std::this_thread::yield();
        }
        buildRequest(env, root / tag, "int value = 1; (void)value;\n", reuse, result);
    };
    std::thread firstThread(worker, "scratch-first", &first);
    std::thread secondThread(worker, "scratch-second", &second);
    start.store(true);
    firstThread.join();
    secondThread.join();
    if (first.status != contracts::BuildStatus::Succeeded) {
        dumpBuildResult("concurrent first", first, "int value = 1; (void)value;\n");
    }
    if (second.status != contracts::BuildStatus::Succeeded) {
        dumpBuildResult("concurrent second", second, "int value = 1; (void)value;\n");
    }
    CHECK(first.status == contracts::BuildStatus::Succeeded);
    CHECK(second.status == contracts::BuildStatus::Succeeded);
    CHECK(fs::is_regular_file(pathFromUtf8(first.artifactPathUtf8)));
    CHECK(fs::is_regular_file(pathFromUtf8(second.artifactPathUtf8)));
    fs::remove_all(root);
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--literal-includes") {
        literalIncludeSourceMap();
        includeCommentContinuations();
        buildScriptPreservesLeadingConditionalIncludes(true);
        return g_failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--commented-lifecycle") {
        commentedLifecycleMarkers();
        return g_failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--goldens-only") {
        generatedSourceGoldens();
        generatedSourceIgnoresLineEnds();
        catalogGoldens();
        generatedSymbolGoldens();
        buildLogGoldens();
        analysisBuilderMatchesGenerator();
        return g_failures == 0 ? 0 : 1;
    }
    try {
        numbersIgnoreCLocale();
        generatedSourceGoldens();
        generatedSourceIgnoresLineEnds();
        catalogGoldens();
        generatedSymbolGoldens();
        buildLogGoldens();
        documentGoldens();
        analysisBuilderMatchesGenerator();
        scriptEnvironmentDetection();
        configurationIds();
        hostProfileMergesEditorData();
        hostSourceFailuresAndVisibility();
        hostSourceCompilesConcurrently();
        generatedDefaultsRoundTrip();
        interactiveLiteralDefaults();
        parameterIssues();
        nonParameterLinesStayLive();
        preambleParameterOrderAndMapping();
        realCompiles();
        compilesForInteractiveFixes();
        commentedLifecycleMarkers();
        literalIncludeSourceMap();
        includeCommentContinuations();
        buildScriptSucceeded();
        buildScriptPreservesLeadingConditionalIncludes();
        buildScriptFailedMapping();
        buildScriptWarningOnly();
        buildScriptParameterIssuesWarn();
        buildScriptCancelledBeforePreparingScratch();
        buildScriptCancelled();
        buildScriptTimedOut();
        buildScriptToolchainUnavailable();
#if !defined(_WIN32)
        buildScriptCompilerFailureReason();
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "script_tests: uncaught exception: %s\n", e.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "script_tests: uncaught non-std exception\n");
        return 1;
    }
    if (g_failures == 0) {
        std::printf("script_tests: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "script_tests: %d failure(s)\n", g_failures);
    return 1;
}
