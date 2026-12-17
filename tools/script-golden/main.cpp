// Golden generator for the BuilderEngine script layer.
//
// Runs the original Playground Script sources over the fixtures in
// tests/script/fixtures and writes byte-stable expected outputs to the
// golden directory. Columns that PG expresses in UTF-16 code units
// (parameter variable columns, the matching source-map fields) are
// converted to UTF-8 byte columns here, because the BuilderEngine contract
// uses UTF-8 bytes; everything else is PG output verbatim.
//
// Usage: script-golden <fixturesDir> <goldenDir>

#include "Script/Compile/DynamicProcessingCompiler.h"
#include "Script/Compile/ParameterParser.h"
#include "Script/Compile/ScriptBuildLog.h"
#include "Script/Language/ScriptDocument.h"
#include "Script/Language/ScriptEditorCatalog.h"

#include <QCoreApplication>
#include <QFile>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

bool pgCompletionFilterKeeps(const char* completionTextUtf8);

namespace {

struct Combo {
    bool hasOpenCv;
    bool hasPcl;
    const char* name;
};

const std::vector<Combo>& combos() {
    static const std::vector<Combo> list = {
        {false, false, "none"},
        {true, false, "opencv"},
        {false, true, "pcl"},
        {true, true, "both"},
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

std::string readBytes(const std::string& path, bool* ok) {
    QFile file(QString::fromStdString(path));
    *ok = file.open(QIODevice::ReadOnly);
    if (!*ok) {
        return {};
    }
    return file.readAll().toStdString();
}

bool writeBytes(const std::string& path, const std::string& bytes) {
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    file.write(bytes.data(), static_cast<qint64>(bytes.size()));
    return true;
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

std::string formatDouble17(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

// Splits like ParameterParser (CRLF, CR and LF, keeping empty parts).
QStringList splitScriptLines(const QString& code) {
    static const QRegularExpression lineBreakPattern(QStringLiteral("\\r\\n|\\r|\\n"));
    QStringList lines;
    for (const QStringView part : QStringView(code).split(lineBreakPattern, Qt::KeepEmptyParts)) {
        lines << part.toString();
    }
    return lines;
}

// Converts a UTF-16 code-unit index in `utf16Line` to a UTF-8 byte offset in
// the same line (clamped, snapped down to a code-point boundary).
int utf16IndexToUtf8Byte(const QString& utf16Line, int utf16Index) {
    const std::string utf8 = utf16Line.toUtf8().toStdString();
    int units = 0;
    std::size_t pos = 0;
    while (pos < utf8.size() && units < utf16Index) {
        const unsigned char lead = static_cast<unsigned char>(utf8[pos]);
        std::size_t size = 1;
        if (lead >= 0xF0) size = 4;
        else if (lead >= 0xE0) size = 3;
        else if (lead >= 0xC0) size = 2;
        if (pos + size > utf8.size()) {
            size = 1;
        }
        units += size == 4 ? 2 : 1;
        pos += size;
    }
    return static_cast<int>(pos);
}

PlaygroundEditorCapabilities capabilitiesOf(const Combo& combo) {
    PlaygroundEditorCapabilities capabilities;
    capabilities.hasOpenCv = combo.hasOpenCv;
    capabilities.hasPcl = combo.hasPcl;
    return capabilities;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (argc != 3) {
        std::fprintf(stderr, "usage: script-golden <fixturesDir> <goldenDir>\n");
        return 2;
    }
    const std::string fixturesDir = argv[1];
    const std::string goldenDir = argv[2];
    int failures = 0;
    const auto writeGolden = [&](const std::string& name, const std::string& bytes) {
        if (!writeBytes(goldenDir + "/" + name, bytes)) {
            std::fprintf(stderr, "FAILED to write golden %s\n", name.c_str());
            ++failures;
        }
    };

    // --- generateUnifiedSource goldens (+ the buildlog script's map) -----
    struct BuildlogSource {
        int userScriptStartLine = -1;
        QVector<CodeEditorSourceMapEntry> sourceMap;
    };
    BuildlogSource buildlogSource;
    for (const char* fixture : fixtureNames()) {
        bool ok = false;
        const std::string bytes = readBytes(fixturesDir + "/" + fixture + ".txt", &ok);
        if (!ok) {
            std::fprintf(stderr, "FAILED to read fixture %s\n", fixture);
            ++failures;
            continue;
        }
        const QString scriptCode = QString::fromUtf8(bytes.data(), static_cast<qsizetype>(bytes.size()));
        const std::vector<ParsedParameter> parameters = ParameterParser::parseCode(scriptCode);
        const QStringList scriptLines = splitScriptLines(scriptCode);
        for (const Combo& combo : combos()) {
            UnifiedBuildEnvironment environment;
            environment.hasOpenCv = combo.hasOpenCv;
            environment.hasPcl = combo.hasPcl;
            DynamicProcessingCompileRequest request;
            request.scriptCode = scriptCode;
            request.parameters = parameters;
            int userScriptStartLine = -1;
            QVector<CodeEditorSourceMapEntry> sourceMap;
            const QString generated = DynamicProcessingCompiler::generateUnifiedSource(
                environment, request, &userScriptStartLine, &sourceMap);
            if (std::string(fixture) == "buildlog-script" && std::string(combo.name) == "none") {
                buildlogSource = {userScriptStartLine, sourceMap};
            }
            std::string out = "userScriptStartLine=" + std::to_string(userScriptStartLine) + "\n";
            out += "sourceMap=" + std::to_string(sourceMap.size()) + "\n";
            for (int line = 0; line < sourceMap.size(); ++line) {
                CodeEditorSourceMapEntry entry = sourceMap[line];
                // Convert UTF-16 columns to UTF-8 bytes on parameter lines.
                for (const ParsedParameter& parameter : parameters) {
                    if (parameter.sourceLine == line && parameter.variableColumn == entry.sourceColumnStart
                        && parameter.variableColumn > 0) {
                        const int utf8Column = utf16IndexToUtf8Byte(
                            scriptLines.at(line), parameter.variableColumn);
                        entry.wrapperColumnOffset += parameter.variableColumn - utf8Column;
                        entry.sourceColumnStart = utf8Column;
                    }
                }
                out += std::to_string(entry.wrapperLine) + "\t"
                    + std::to_string(entry.wrapperColumnOffset) + "\t"
                    + std::to_string(entry.sourceColumnStart) + "\t"
                    + std::to_string(entry.sourceColumnLength) + "\n";
            }
            out += "---TEXT---\n";
            out += generated.toUtf8().toStdString();
            writeGolden(std::string(fixture) + "." + combo.name + ".gen.txt", out);
        }

        // --- parseParameters golden -------------------------------------
        std::string paramsOut;
        for (const ParsedParameter& parameter : parameters) {
            const int utf8Column = utf16IndexToUtf8Byte(
                scriptLines.at(parameter.sourceLine), parameter.variableColumn);
            paramsOut += parameter.varName.toUtf8().toStdString() + "\t"
                + parameter.displayName.toUtf8().toStdString() + "\t"
                + formatDouble17(parameter.minValue) + "\t"
                + formatDouble17(parameter.maxValue) + "\t"
                + formatDouble17(parameter.defaultValue) + "\t"
                + std::to_string(parameter.decimals) + "\t"
                + (parameter.isBool ? "1" : "0") + "\t"
                + std::to_string(parameter.sourceLine) + "\t"
                + std::to_string(utf8Column) + "\n";
        }
        writeGolden(std::string("parameters.") + fixture + ".txt", paramsOut);
    }

    // --- Catalog goldens ---------------------------------------------------
    std::vector<std::string> tokens;
    const auto addToken = [&](const std::string& token) {
        if (std::find(tokens.begin(), tokens.end(), token) == tokens.end()) {
            tokens.push_back(token);
        }
    };
    for (const Combo& combo : combos()) {
        const PlaygroundEditorCapabilities capabilities = capabilitiesOf(combo);
        const QStringList rows = ScriptEditorCatalog::completions(capabilities);
        std::string rowsOut;
        for (const QString& row : rows) {
            rowsOut += row.toUtf8().toStdString() + "\n";
            const std::string insert = row.section('\t', 0, 0).toUtf8().toStdString();
            std::string name = insert.substr(0, insert.find('('));
            const std::size_t scope = name.rfind("::");
            addToken(scope == std::string::npos ? name : name.substr(scope + 2));
            addToken(insert);
        }
        writeGolden(std::string("completions.") + combo.name + ".txt", rowsOut);
        writeGolden(std::string("reference.") + combo.name + ".txt",
                    ScriptEditorCatalog::referenceText(capabilities).toUtf8().toStdString());
        writeGolden(std::string("ai.") + combo.name + ".txt",
                    ScriptEditorCatalog::aiPromptText(capabilities).toUtf8().toStdString());
    }
    {
        std::vector<std::string> noParameter;
        for (const QString& entry : ScriptEditorCatalog::noParameterCompletions()) {
            noParameter.push_back(entry.toUtf8().toStdString());
        }
        std::sort(noParameter.begin(), noParameter.end());
        std::string out;
        for (const std::string& entry : noParameter) {
            out += entry + "\n";
        }
        writeGolden("noParameterCompletions.txt", out);
    }
    for (const char* extra : {"@init", "@endinit", "@release", "@endrelease", "@interactive",
                              "dx", "dy", "toPcl", "imageFromMat", "rangeFromMat",
                              "unknownToken", "foobar", "getx", "", "cv::Mat", "Mono8",
                              "LengthUnit::Mm", "endl", "cout", "at", "z", "x", "y",
                              "intensity", "confidence", "nativeUnit", "width", "height"}) {
        addToken(extra);
    }
    std::sort(tokens.begin(), tokens.end());
    for (const Combo& combo : combos()) {
        const PlaygroundEditorCapabilities capabilities = capabilitiesOf(combo);
        std::string out;
        for (const std::string& token : tokens) {
            out += escapeField(token) + "\t"
                + escapeField(ScriptEditorCatalog::helpHtml(
                        QString::fromUtf8(token.data(), static_cast<qsizetype>(token.size())),
                        QString(), capabilities).toUtf8().toStdString())
                + "\n";
        }
        writeGolden(std::string("help.") + combo.name + ".txt", out);
    }
    {
        const CodeEditorDialect dialect = ScriptEditorCatalog::dialect();
        std::string out;
        for (const CodeEditorBlockMarker& marker : dialect.blockMarkers) {
            out += "marker\t" + marker.opener.toUtf8().toStdString() + "\t"
                + marker.closer.toUtf8().toStdString() + "\t"
                + marker.markerColor.name().toUtf8().toStdString() + "\t"
                + marker.background.name().toUtf8().toStdString() + "\n";
        }
        for (const QString& call : dialect.emphasizedCalls) {
            out += "emphasized\t" + call.toUtf8().toStdString() + "\n";
        }
        out += "emphasizedCallColor\t" + dialect.emphasizedCallColor.name().toUtf8().toStdString() + "\n";
        for (const CodeEditorCommentDirective& directive : dialect.commentDirectives) {
            out += "directive\t" + directive.token.toUtf8().toStdString() + "\t"
                + directive.highlightPattern.toUtf8().toStdString() + "\t"
                + directive.argumentPrefix.toUtf8().toStdString() + "\t"
                + directive.tabExpansion.toUtf8().toStdString() + "\t"
                + std::to_string(directive.tabExpansionCursorOffset) + "\n";
        }
        writeGolden("dialect.txt", out);
    }
    {
        std::string out;
        for (const char* token : {"process_frame()", "process_frame", "initialize_script()",
                                  "release_script", "release_script_image_output()",
                                  "set_script_log_callback", "std::set_script_foo()",
                                  "cv::_dynamicFilterMat", "_dynamicFilterFrameStart",
                                  "_dynamicFilterScriptTask", "DynamicFilterLogCallback",
                                  "DynamicFilterFrameView", "DYNAMIC_FILTER_EXPORT",
                                  "runDynamicFilterScript()", "defaultChannelsForPixelFormat",
                                  "inputImageData()", "_width", "_height()", "foo::bar::_step",
                                  "get()", "show()", "Image", "image()", "cv::Mat",
                                  "neverHeardOfThis", "initialize_scriptx", ""}) {
            out += escapeField(token) + "\t" + (pgCompletionFilterKeeps(token) ? "1" : "0") + "\n";
        }
        writeGolden("generated-symbols.txt", out);
    }

    // --- ScriptBuildLog goldens -------------------------------------------
    {
        QVector<std::optional<int>> mappedOffsets;
        for (const CodeEditorSourceMapEntry& entry : buildlogSource.sourceMap) {
            mappedOffsets.push_back(entry.isValid() ? std::optional<int>(entry.wrapperColumnOffset)
                                                    : std::nullopt);
        }
        const QVector<std::optional<int>> unknownOffsets(mappedOffsets.size(), std::nullopt);
        const std::pair<const char*, QVector<std::optional<int>>> modes[] = {
            {"mapped", mappedOffsets},
            {"unknown", unknownOffsets},
            {"raw", {}},
        };
        for (const char* logName : {"clang", "msvc"}) {
            bool ok = false;
            const std::string logBytes = readBytes(fixturesDir + "/logs/" + logName + ".log", &ok);
            if (!ok) {
                std::fprintf(stderr, "FAILED to read log %s\n", logName);
                ++failures;
                continue;
            }
            const QString log = QString::fromUtf8(logBytes.data(), static_cast<qsizetype>(logBytes.size()));
            for (const auto& mode : modes) {
                const ScriptBuildLog::MappedLog mapped = ScriptBuildLog::map(
                    log, QStringLiteral("dynamic_filter.cpp"),
                    buildlogSource.userScriptStartLine, mode.second);
                std::string out = "lines:\n";
                for (const QString& line : mapped.lines) {
                    out += escapeField(line.toUtf8().toStdString()) + "\n";
                }
                out += "diagnostics:\n";
                for (const ScriptBuildLog::Diagnostic& diagnostic : mapped.diagnostics) {
                    const char* severity = diagnostic.severity == ScriptBuildLog::Severity::Note ? "Note"
                        : diagnostic.severity == ScriptBuildLog::Severity::Warning ? "Warning" : "Error";
                    out += std::to_string(diagnostic.line) + "\t"
                        + std::to_string(diagnostic.column) + "\t" + severity + "\t"
                        + escapeField(diagnostic.message.toUtf8().toStdString()) + "\n";
                }
                out += "referenced:\n";
                for (int i = 0; i < mapped.lines.size(); ++i) {
                    out += std::to_string(i) + "\t"
                        + std::to_string(ScriptBuildLog::referencedScriptLine(
                              mapped.lines.at(i), QStringLiteral("dynamic_filter.cpp")))
                        + "\n";
                }
                writeGolden(std::string("buildlog.") + logName + "." + mode.first + ".txt", out);
            }
        }
    }

    // --- ScriptDocument goldens --------------------------------------------
    {
        std::string out;
        out += "extension=" + ScriptDocument::defaultExtension().toUtf8().toStdString() + "\n";
        out += "dottedExtension=" + ScriptDocument::dottedExtension().toUtf8().toStdString() + "\n";
        out += "fileFilter=" + ScriptDocument::fileFilter().toUtf8().toStdString() + "\n";
        out += "defaultTemplate<<<\n";
        out += ScriptDocument::defaultTemplateCode().toUtf8().toStdString();
        out += ">>>\n";
        out += "newScriptTemplate<<<\n";
        out += ScriptDocument::newScriptTemplateCode().toUtf8().toStdString();
        out += ">>>\n";
        for (const char* input : {"", "   ", "script", "script.pgscript", "script.PGSCRIPT",
                                  "dir/script.pgscript", "dir.with.dot/script", "script.pgscript.txt"}) {
            out += "ensureDefaultExtension\t" + escapeField(input) + "\t"
                + escapeField(ScriptDocument::ensureDefaultExtension(QString::fromUtf8(input)).toUtf8().toStdString())
                + "\n";
        }
        for (const char* input : {"", "  ", "script.pgscript", "/a/b/script.PGSCRIPT", "/a/b/script",
                                  "/a/b/", "/", "relative/path/name.pgscript", "/a/b/.pgscript"}) {
            out += "displayBaseName\t" + escapeField(input) + "\t"
                + escapeField(ScriptDocument::displayBaseName(QString::fromUtf8(input)).toUtf8().toStdString())
                + "\n";
        }
        QString text;
        QString error;
        const bool loaded = ScriptDocument::load(
            QString::fromStdString(fixturesDir + "/document-load.txt"), &text, &error);
        out += "loadDocument\t" + std::string(loaded ? "1" : "0") + "\t" + escapeField(text.toUtf8().toStdString()) + "\n";
        text.clear();
        error.clear();
        const bool missing = ScriptDocument::load(QStringLiteral("no-such-file.pgscript"), &text, &error);
        out += "loadMissing\t" + std::string(missing ? "1" : "0") + "\t" + escapeField(error.toUtf8().toStdString()) + "\n";
        error.clear();
        const bool empty = ScriptDocument::load(QString(), &text, &error);
        out += "loadEmptyPath\t" + std::string(empty ? "1" : "0") + "\t" + escapeField(error.toUtf8().toStdString()) + "\n";
        writeGolden("document.txt", out);
    }

    if (failures == 0) {
        std::printf("goldens written to %s\n", goldenDir.c_str());
    }
    return failures == 0 ? 0 : 1;
}
