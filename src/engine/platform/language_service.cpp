// clangd language service, moved from the legacy CodeEditor
// ClangdLanguageService (see docs/provenance.md). The LSP logic (initialize
// capabilities, didOpen/didChange, compile_flags.txt, completion parsing and
// sanitizing, signature help, hover, semantic-token legend decoding,
// diagnostics mapping and source-map translation) is kept; the transport is
// the private LspSession instead of an owned QProcess, and there are no
// QObject/QTimer/signal mechanics: results are delivered through the
// callbacks in LanguageService::Options exactly once, on this service's
// dispatcher thread, never under a service lock and never on the caller's
// thread. Public offsets are UTF-8 bytes into the host source; positions are
// converted to the LSP position encoding negotiated with clangd (UTF-8 when
// clangd accepts it, UTF-16 otherwise). Presentation follows the contract in
// builder/engine/language.hpp (clangd completion order, CodeEditor kind
// names, plain hover text, whole-document failures at offset 0).
#include "builder/engine/language.hpp"
#include "builder/engine/utf.hpp"
#include "platform/lsp.hpp"
#include "process_internal.hpp"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace builder::engine {
namespace {

using detail::qs;

std::string stdFromQs(const QString& text) {
    const QByteArray bytes = text.toUtf8();
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

QJsonObject parseJsonObject(const std::string& json) {
    return QJsonDocument::fromJson(QByteArray(json.data(), static_cast<qsizetype>(json.size()))).object();
}

QJsonValue parseJsonValue(const std::string& json) {
    if (json.empty()) return QJsonValue::Null;
    const QByteArray wrapped = QByteArray(json.data(), static_cast<qsizetype>(json.size())).prepend('[').append(']');
    const QJsonArray array = QJsonDocument::fromJson(wrapped).array();
    return array.isEmpty() ? QJsonValue::Null : array.at(0);
}

std::string jsonToStd(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString();
}

std::string fileUri(const std::string& path) {
    const QString absolute = QFileInfo(qs(path)).absoluteFilePath();
    return stdFromQs(QUrl::fromLocalFile(absolute).toString(QUrl::FullyEncoded));
}

QJsonObject textDocumentIdentifier(const std::string& uri) {
    QJsonObject document;
    document.insert(QStringLiteral("uri"), qs(uri));
    return document;
}

// --- Byte-based line handling (source and analysis texts are UTF-8) ---------

struct ByteLine {
    std::size_t start = 0;
    std::size_t end = 0;  // excludes the '\n'
};

std::optional<ByteLine> byteLineAt(std::string_view text, long long line) {
    if (line < 0) return std::nullopt;
    std::size_t start = 0;
    for (long long i = 0; i < line; ++i) {
        const std::size_t newline = text.find('\n', start);
        if (newline == std::string_view::npos) return std::nullopt;
        start = newline + 1;
    }
    const std::size_t newline = text.find('\n', start);
    const std::size_t end = newline == std::string_view::npos ? text.size() : newline;
    return ByteLine{start, end};
}

std::optional<std::string_view> byteLineView(std::string_view text, long long line) {
    const auto found = byteLineAt(text, line);
    if (!found) return std::nullopt;
    return text.substr(found->start, found->end - found->start);
}

// Line starts of a text, computed once per response so per-token and
// per-diagnostic mapping never rescans the text. `at` matches byteLineAt
// exactly, including CRLF lines and positions past the end.
struct LineIndex {
    std::vector<std::size_t> starts;
    std::size_t textSize = 0;

    static LineIndex build(std::string_view text) {
        LineIndex index;
        index.textSize = text.size();
        index.starts.push_back(0);
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\n') index.starts.push_back(i + 1);
        }
        return index;
    }

    std::optional<ByteLine> at(long long line) const {
        if (line < 0 || static_cast<std::size_t>(line) >= starts.size()) return std::nullopt;
        const std::size_t index = static_cast<std::size_t>(line);
        const std::size_t end = index + 1 < starts.size() ? starts[index + 1] - 1 : textSize;
        return ByteLine{starts[index], end};
    }

    std::optional<std::string_view> view(std::string_view text, long long line) const {
        const auto found = at(line);
        if (!found) return std::nullopt;
        return text.substr(found->start, found->end - found->start);
    }
};

// First valid source-map entry per wrapper line (the order a linear scan
// over the source map would find), plus the sorted wrapper lines for
// nearest-predecessor lookups. Built once per response.
struct WrapperLineIndex {
    bool identity = true; // empty source map
    std::unordered_map<int, SourceMapEntry> firstEntry;
    std::unordered_map<int, int> firstSourceLine;
    std::vector<int> sortedWrapperLines;

    static WrapperLineIndex build(const AnalysisDocument& analysis) {
        WrapperLineIndex index;
        index.identity = analysis.sourceMap.empty();
        if (index.identity) return index;
        for (std::size_t i = 0; i < analysis.sourceMap.size(); ++i) {
            const SourceMapEntry& entry = analysis.sourceMap[i];
            if (!entry.isValid()) continue;
            if (index.firstEntry.emplace(entry.wrapperLine, entry).second) {
                index.firstSourceLine.emplace(entry.wrapperLine, static_cast<int>(i));
            }
        }
        index.sortedWrapperLines.reserve(index.firstEntry.size());
        for (const auto& pair : index.firstEntry) index.sortedWrapperLines.push_back(pair.first);
        std::sort(index.sortedWrapperLines.begin(), index.sortedWrapperLines.end());
        return index;
    }

    std::optional<SourceMapEntry> entryForWrapperLine(int wrapperLine, int* sourceLineOut) const {
        if (identity) {
            if (wrapperLine < 0) return std::nullopt;
            if (sourceLineOut) *sourceLineOut = wrapperLine;
            return SourceMapEntry{wrapperLine, 0, 0, -1};
        }
        const auto it = firstEntry.find(wrapperLine);
        if (it == firstEntry.end()) return std::nullopt;
        if (sourceLineOut) *sourceLineOut = firstSourceLine.at(wrapperLine);
        return it->second;
    }
};

// Effective entry for a source line: an empty source map is the identity.
std::optional<SourceMapEntry> entryForSourceLine(const AnalysisDocument& analysis, long long sourceLine) {
    if (analysis.sourceMap.empty()) {
        if (sourceLine < 0) return std::nullopt;
        return SourceMapEntry{static_cast<int>(sourceLine), 0, 0, -1};
    }
    if (sourceLine < 0 || static_cast<std::size_t>(sourceLine) >= analysis.sourceMap.size()) return std::nullopt;
    const SourceMapEntry& entry = analysis.sourceMap[static_cast<std::size_t>(sourceLine)];
    if (!entry.isValid()) return std::nullopt;
    return entry;
}

struct WrapperPosition {
    int line = 0;
    int character = 0;  // LSP units (UTF-8 bytes or UTF-16 units, negotiated)
};

// Source byte offset -> wrapper position. As in CodeEditor, the wrapper
// column is entry.wrapperColumnOffset + source column (UTF-8 bytes; the
// offset may be negative), converted to the negotiated LSP encoding per line.
bool sourceOffsetToWrapper(const std::string& source, const AnalysisDocument& analysis, bool useUtf8Encoding,
                           std::size_t offset, WrapperPosition* out) {
    if (!out || offset > source.size()) return false;
    long long sourceLine = 0;
    std::size_t lineStart = 0;
    for (std::size_t i = 0; i < offset; ++i) {
        if (source[i] == '\n') {
            ++sourceLine;
            lineStart = i + 1;
        }
    }
    const long long column = static_cast<long long>(offset - lineStart);
    const auto entry = entryForSourceLine(analysis, sourceLine);
    if (!entry) return false;
    if (column < entry->sourceColumnStart) return false;
    if (entry->sourceColumnLength >= 0 && column > static_cast<long long>(entry->sourceColumnStart)
                                                       + entry->sourceColumnLength) {
        return false;
    }
    const long long wrapperColumnBytes =
        static_cast<long long>(entry->wrapperColumnOffset) + column;
    if (wrapperColumnBytes < 0) return false;

    long long character = wrapperColumnBytes;
    if (!useUtf8Encoding) {
        const auto wrapperLine = byteLineView(analysis.text, entry->wrapperLine);
        if (!wrapperLine) return false;
        character = static_cast<long long>(
            utf8ByteToUtf16Index(*wrapperLine, static_cast<std::size_t>(wrapperColumnBytes)));
    }
    out->line = entry->wrapperLine;
    out->character = static_cast<int>(character);
    return true;
}

// Wrapper span (LSP units) -> source byte range, using the same entry and
// UTF-8 byte columns. Both endpoints are converted independently so UTF-16
// spans over non-ASCII text map exactly. The line indexes are built once per
// response by the caller.
bool wrapperSpanToSource(const AnalysisDocument& analysis, bool useUtf8Encoding,
                         const LineIndex& sourceLines, const LineIndex& analysisLines,
                         const WrapperLineIndex& wrapperIndex,
                         int wrapperLine, int wrapperCharacter, int length, std::size_t* startOut,
                         std::size_t* endOut) {
    if (!startOut || !endOut || wrapperLine < 0 || wrapperCharacter < 0 || length < 0) return false;
    const auto wrapperByteColumn = [&](long long character) -> std::optional<long long> {
        if (character < 0) return std::nullopt;
        if (useUtf8Encoding) return character;
        const auto line = analysisLines.view(analysis.text, wrapperLine);
        if (!line) return std::nullopt;
        return static_cast<long long>(utf16IndexToUtf8Byte(*line, static_cast<std::size_t>(character)));
    };
    const auto startBytes = wrapperByteColumn(wrapperCharacter);
    const auto endBytes = wrapperByteColumn(static_cast<long long>(wrapperCharacter) + length);
    if (!startBytes || !endBytes) return false;

    int sourceLine = -1;
    const auto entry = wrapperIndex.entryForWrapperLine(wrapperLine, &sourceLine);
    if (!entry) return false;
    const long long sourceColumn = *startBytes - entry->wrapperColumnOffset;
    const long long sourceEndColumn = *endBytes - entry->wrapperColumnOffset;
    if (sourceColumn < entry->sourceColumnStart || sourceColumn < 0) return false;
    if (entry->sourceColumnLength >= 0
        && sourceEndColumn > static_cast<long long>(entry->sourceColumnStart) + entry->sourceColumnLength) {
        return false;
    }
    const auto line = sourceLines.at(sourceLine);
    if (!line) return false;
    if (sourceEndColumn > static_cast<long long>(line->end - line->start)) return false;
    *startOut = line->start + static_cast<std::size_t>(sourceColumn);
    *endOut = line->start + static_cast<std::size_t>(sourceEndColumn);
    return true;
}

// A diagnostic endpoint: exact span mapping first, then the legacy fallback
// (clamp a short generated-boundary gap to the end of the nearest mapped
// source line; a document with no mapped line at all is a whole-document
// failure and maps to offset 0).
bool wrapperPointToSource(const AnalysisDocument& analysis, bool useUtf8Encoding,
                          const LineIndex& sourceLines, const LineIndex& analysisLines,
                          const WrapperLineIndex& wrapperIndex,
                          int wrapperLine, int wrapperCharacter, std::size_t* out) {
    std::size_t start = 0;
    std::size_t end = 0;
    if (wrapperSpanToSource(analysis, useUtf8Encoding, sourceLines, analysisLines, wrapperIndex,
                            wrapperLine, wrapperCharacter, 0, &start, &end)) {
        *out = start;
        return true;
    }
    if (!out || wrapperLine < 0) return false;

    bool hasMappedLine = false;
    int nearestSourceLine = -1;
    int nearestWrapperLine = -1;
    if (wrapperIndex.identity) {
        hasMappedLine = true;
        const long long lastLine = static_cast<long long>(sourceLines.starts.size()) - 1;
        nearestSourceLine = static_cast<int>(std::min<long long>(wrapperLine, lastLine));
        nearestWrapperLine = nearestSourceLine;
    } else {
        hasMappedLine = !wrapperIndex.firstEntry.empty();
        const std::vector<int>& sorted = wrapperIndex.sortedWrapperLines;
        const auto it = std::upper_bound(sorted.begin(), sorted.end(), wrapperLine);
        if (it != sorted.begin()) {
            nearestWrapperLine = *std::prev(it);
            nearestSourceLine = wrapperIndex.firstSourceLine.at(nearestWrapperLine);
        }
    }

    constexpr int maximumGeneratedBoundaryGap = 8;
    if (nearestSourceLine >= 0 && wrapperLine - nearestWrapperLine <= maximumGeneratedBoundaryGap) {
        const auto line = sourceLines.at(nearestSourceLine);
        if (!line) return false;
        *out = line->end;
        return true;
    }
    if (!hasMappedLine) {
        *out = 0;
        return true;
    }
    return false;
}

// --- Completion / signature / hover parsing (moved from the legacy service) -

QString sanitizeInsertText(const QString& text) {
    QString result = text;
    static const QRegularExpression placeholder(QStringLiteral("\\$\\{\\d+:([^}]*)\\}"));
    result.replace(placeholder, QStringLiteral("\\1"));
    static const QRegularExpression marker(QStringLiteral("\\$\\d+"));
    result.replace(marker, QString());
    return result.trimmed();
}

// CodeEditor kind names, shared with the script catalog so the editor can
// merge and semantically sort both lists with one vocabulary.
QString completionKindName(int kind) {
    switch (kind) {
    case 2: return QStringLiteral("Method");
    case 3: return QStringLiteral("Function");
    case 4: return QStringLiteral("Constructor");
    case 5: return QStringLiteral("Field");
    case 6: return QStringLiteral("Variable");
    case 7: return QStringLiteral("Class");
    case 10: return QStringLiteral("Property");
    case 13: return QStringLiteral("Enum");
    case 14: return QStringLiteral("Keyword");
    case 20: return QStringLiteral("Enum");
    case 21: return QStringLiteral("Constant");
    case 22: return QStringLiteral("Struct");
    case 24: return QStringLiteral("Operator");
    default: return {};
    }
}

bool completionKindUsesCallSyntax(int kind) {
    return kind == 2 || kind == 3 || kind == 4;  // Method, Function, Constructor
}

std::vector<CompletionItem> parseCompletions(const QJsonValue& result, const CompletionFilter& filter) {
    QJsonArray items;
    if (result.isArray()) {
        items = result.toArray();
    } else if (result.isObject()) {
        items = result.toObject().value(QStringLiteral("items")).toArray();
    }

    std::vector<CompletionItem> completions;
    QSet<QString> seen;
    for (const QJsonValue& value : items) {
        const QJsonObject item = value.toObject();
        QString text;
        const QJsonObject textEdit = item.value(QStringLiteral("textEdit")).toObject();
        if (!textEdit.isEmpty()) {
            text = textEdit.value(QStringLiteral("newText")).toString();
        }
        if (text.isEmpty()) {
            text = item.value(QStringLiteral("insertText")).toString();
        }
        if (text.isEmpty()) {
            text = item.value(QStringLiteral("label")).toString();
        }
        text = sanitizeInsertText(text);
        if (text.isEmpty()) continue;
        if (filter) {
            const std::string filtered = stdFromQs(text);
            if (!filter(std::string_view(filtered))) continue;
        }

        const int kind = item.value(QStringLiteral("kind")).toInt();
        const QString kindName = completionKindName(kind);
        const bool callSyntax = completionKindUsesCallSyntax(kind);
        if (callSyntax && !text.endsWith(QLatin1Char(')'))) {
            text += QStringLiteral("()");
        }
        if (seen.contains(text)) continue;
        seen.insert(text);

        // Build annotation: return type + source class (legacy logic).
        const QString detail = item.value(QStringLiteral("detail")).toString().trimmed();
        QString qualifier;
        const QJsonObject labelDetails = item.value(QStringLiteral("labelDetails")).toObject();
        if (!labelDetails.isEmpty()) {
            qualifier = labelDetails.value(QStringLiteral("detail")).toString().trimmed();
            if (qualifier.startsWith(QStringLiteral("::"))) {
                qualifier = qualifier.mid(2);
            }
        }
        QString annotation;
        if (callSyntax) {
            if (!detail.isEmpty() && !qualifier.isEmpty()) {
                annotation = QStringLiteral("\u2192 %1  (%2)").arg(detail, qualifier);
            } else if (!detail.isEmpty()) {
                annotation = QStringLiteral("\u2192 ") + detail;
            } else if (!qualifier.isEmpty()) {
                annotation = qualifier;
            } else {
                annotation = kindName;
            }
        } else {
            if (!detail.isEmpty() && !qualifier.isEmpty()) {
                annotation = QStringLiteral("%1  (%2)").arg(detail, qualifier);
            } else if (!detail.isEmpty()) {
                annotation = detail;
            } else if (!qualifier.isEmpty()) {
                annotation = qualifier;
            } else {
                annotation = kindName;
            }
        }

        CompletionItem completion;
        completion.insertText = stdFromQs(text);
        const QString label = item.value(QStringLiteral("label")).toString().trimmed();
        completion.label = stdFromQs(label.isEmpty() ? text : label);
        completion.annotation = stdFromQs(annotation);
        completion.kind = stdFromQs(kindName);
        completion.callSyntax = callSyntax;
        completions.push_back(std::move(completion));
        if (completions.size() >= 80) break;
    }
    return completions;
}

SignatureHelp parseSignatureHelp(const QJsonValue& result, std::uint64_t revision, std::size_t offset) {
    SignatureHelp help;
    help.status = ResultStatus::Ok;
    help.revision = revision;
    help.offset = offset;
    const QJsonObject object = result.toObject();
    const QJsonArray signatures = object.value(QStringLiteral("signatures")).toArray();
    if (signatures.isEmpty()) return help;

    const int activeSignature =
        qBound(0, object.value(QStringLiteral("activeSignature")).toInt(0), signatures.size() - 1);
    const QJsonObject signature = signatures.at(activeSignature).toObject();
    const QString label = signature.value(QStringLiteral("label")).toString();
    help.activeParameter = object.value(QStringLiteral("activeParameter")).toInt(0);
    help.label = stdFromQs(label);

    const QJsonArray params = signature.value(QStringLiteral("parameters")).toArray();
    for (const QJsonValue& paramValue : params) {
        const QJsonObject paramObject = paramValue.toObject();
        const QJsonValue paramLabel = paramObject.value(QStringLiteral("label"));
        if (paramLabel.isString()) {
            help.parameterLabels.push_back(stdFromQs(paramLabel.toString()));
        } else if (paramLabel.isArray()) {
            // [start, end] offsets into the signature label (legacy logic).
            const QJsonArray range = paramLabel.toArray();
            if (range.size() == 2) {
                const int start = range.at(0).toInt();
                const int end = range.at(1).toInt();
                if (start >= 0 && end >= start && end <= label.size()) {
                    help.parameterLabels.push_back(stdFromQs(label.mid(start, end - start)));
                }
            }
        }
    }
    return help;
}

// The contract carries the hover text as clangd returned it (plain text or
// markdown), trimmed; the legacy HTML tooltip formatting stays with the
// legacy editor. The three LSP content shapes are still unwrapped.
QString parseHover(const QJsonValue& result) {
    const QJsonObject object = result.toObject();
    const QJsonValue contents = object.value(QStringLiteral("contents"));
    QString raw;
    if (contents.isString()) {
        raw = contents.toString();
    } else if (contents.isObject()) {
        raw = contents.toObject().value(QStringLiteral("value")).toString();
    } else if (contents.isArray()) {
        QStringList parts;
        for (const QJsonValue& value : contents.toArray()) {
            if (value.isString()) {
                parts.append(value.toString());
            } else if (value.isObject()) {
                parts.append(value.toObject().value(QStringLiteral("value")).toString());
            }
        }
        raw = parts.join(QStringLiteral("\n"));
    }
    raw.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    return raw.trimmed();
}

contracts::Severity diagnosticSeverity(int severity) {
    switch (severity) {
    case 2: return contracts::Severity::Warning;
    case 3: return contracts::Severity::Information;
    case 4: return contracts::Severity::Hint;
    case 1:
    default: return contracts::Severity::Error;
    }
}

// --- compile_flags.txt -------------------------------------------------------

QStringList splitDirectories(const std::string& paths) {
    QStringList out;
    for (const QString& part : qs(paths).split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) out.append(trimmed);
    }
    return out;
}

#ifdef Q_OS_MACOS
QString macSdkPath() {
    QProcess process;
    process.start(QStringLiteral("xcrun"), {QStringLiteral("--show-sdk-path")});
    if (process.waitForFinished(1000)) {
        const QString path = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        if (!path.isEmpty() && QFileInfo(path).isDir()) return path;
    }
    const QStringList fallbacks = {
        QStringLiteral("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk")};
    for (const QString& fallback : fallbacks) {
        if (QFileInfo(fallback).isDir()) return fallback;
    }
    return {};
}

QString macResourceDir() {
    QProcess process;
    process.start(QStringLiteral("clang++"), {QStringLiteral("-print-resource-dir")});
    if (process.waitForFinished(1000)) {
        const QString path = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        if (!path.isEmpty() && QFileInfo(path).isDir()) return path;
    }
    const QStringList fallbacks = {
        QStringLiteral("/Library/Developer/CommandLineTools/usr/lib/clang/21"),
        QStringLiteral("/Library/Developer/CommandLineTools/usr/lib/clang/20"),
        QStringLiteral("/Library/Developer/CommandLineTools/usr/lib/clang/19"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/21"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/20"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/19")};
    for (const QString& fallback : fallbacks) {
        if (QFileInfo(fallback).isDir()) return fallback;
    }
    return {};
}
#endif

// Flags for the compiler family in `environment`: the legacy set
// (-std=c++20, one -I per include dir, plus the macOS SDK block) for
// GCC-style drivers, and the MSVC dialect (/std:c++20, /EHsc, /utf-8, /I,
// -imsvc system dirs) for MSVC/clang-cl. /EHsc and /utf-8 match the real
// compile plan: without /EHsc the cl driver mode disables exceptions and
// clangd stops at the wrapper's try/throw well before the user code.
std::vector<std::string> buildCompileFlags(const LanguageService::Options& options) {
    QStringList includeDirs;
    const auto addDirs = [&includeDirs](const std::vector<std::string>& dirs) {
        for (const std::string& dir : dirs) {
            const QString trimmed = qs(dir).trimmed();
            if (!trimmed.isEmpty() && !includeDirs.contains(trimmed)) includeDirs.append(trimmed);
        }
    };
    addDirs(options.extraIncludeDirs);
    addDirs(options.environment.extraIncludeDirs);
    for (const Library& library : options.environment.libraries) {
        for (const QString& dir : splitDirectories(library.includeDir)) {
            if (!includeDirs.contains(dir)) includeDirs.append(dir);
        }
    }

    std::vector<std::string> flags;
    const auto append = [&flags](const QString& flag) { flags.push_back(stdFromQs(flag)); };
    if (options.environment.isMsvc()) {
        // compile_flags.txt carries no compiler name, so tell clangd to use
        // the cl driver mode; without it clangd parses the MSVC-style flags
        // below as a GNU driver and rejects -imsvc as an unknown argument.
        append(QStringLiteral("--driver-mode=cl"));
        append(QStringLiteral("/std:c++20"));
        append(QStringLiteral("/EHsc"));
        append(QStringLiteral("/utf-8"));
        for (const QString& dir : includeDirs) {
            append(QStringLiteral("/I") + dir);
        }
        for (const std::string& dir : options.environment.systemIncludeDirs) {
            if (!dir.empty()) {
                append(QStringLiteral("-imsvc"));
                append(qs(dir));
            }
        }
    } else {
        append(QStringLiteral("-std=c++20"));
        for (const QString& dir : includeDirs) {
            append(QStringLiteral("-I") + dir);
        }
        for (const std::string& dir : options.environment.systemIncludeDirs) {
            if (!dir.empty()) {
                append(QStringLiteral("-isystem"));
                append(qs(dir));
            }
        }
#ifdef Q_OS_MACOS
        const QString sdk = macSdkPath();
        if (!sdk.isEmpty()) {
            append(QStringLiteral("-isysroot"));
            append(sdk);
            const QString cppInclude = sdk + QStringLiteral("/usr/include/c++/v1");
            if (QFileInfo(cppInclude).isDir()) {
                append(QStringLiteral("-isystem"));
                append(cppInclude);
            }
            const QString usrInclude = sdk + QStringLiteral("/usr/include");
            if (QFileInfo(usrInclude).isDir()) {
                append(QStringLiteral("-isystem"));
                append(usrInclude);
            }
        }
        const QString resourceDir = macResourceDir();
        if (!resourceDir.isEmpty()) {
            const QString builtinInclude = resourceDir + QStringLiteral("/include");
            if (QFileInfo(builtinInclude).isDir()) {
                append(QStringLiteral("-isystem"));
                append(builtinInclude);
            }
        }
        append(QStringLiteral("-stdlib=libc++"));
        const QStringList macFallbackIncludes = {
            QStringLiteral("/opt/homebrew/include"),
            QStringLiteral("/opt/homebrew/include/eigen3"),
            QStringLiteral("/usr/local/include"),
            QStringLiteral("/usr/local/include/eigen3")};
        for (const QString& path : macFallbackIncludes) {
            if (QFileInfo(path).isDir()) {
                append(QStringLiteral("-I") + path);
            }
        }
#endif
    }
    return flags;
}

bool writeTextFile(const std::string& path, const std::string& content, std::string* error) {
    QFile file(qs(path));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "failed to write " + path + ": " + stdFromQs(file.errorString());
        return false;
    }
    file.write(content.data(), static_cast<qint64>(content.size()));
    file.close();
    return true;
}

void sendDocumentSync(LspSession& session, const std::string& uri, bool open, int version,
                      const std::string& analysisText) {
    if (open) {
        QJsonObject item;
        item.insert(QStringLiteral("uri"), qs(uri));
        item.insert(QStringLiteral("languageId"), QStringLiteral("cpp"));
        item.insert(QStringLiteral("version"), version);
        item.insert(QStringLiteral("text"), qs(analysisText));
        QJsonObject params;
        params.insert(QStringLiteral("textDocument"), item);
        session.notify("textDocument/didOpen", jsonToStd(params));
    } else {
        QJsonObject identifier;
        identifier.insert(QStringLiteral("uri"), qs(uri));
        identifier.insert(QStringLiteral("version"), version);
        QJsonObject change;
        change.insert(QStringLiteral("text"), qs(analysisText));
        QJsonObject params;
        params.insert(QStringLiteral("textDocument"), identifier);
        params.insert(QStringLiteral("contentChanges"), QJsonArray{change});
        session.notify("textDocument/didChange", jsonToStd(params));
    }
}

// --- Shared service state -----------------------------------------------------

struct PendingCompletion {
    std::uint64_t seq = 0;
    std::uint64_t revision = 0;
    std::size_t offset = 0;
    long long lspId = 0;
    std::function<void(Completion)> done;
};

struct PendingSignature {
    std::uint64_t seq = 0;
    std::uint64_t revision = 0;
    std::size_t offset = 0;
    long long lspId = 0;
    std::function<void(SignatureHelp)> done;
};

struct PendingHover {
    std::uint64_t seq = 0;
    std::uint64_t revision = 0;
    std::size_t offset = 0;
    long long lspId = 0;
    std::function<void(Hover)> done;
};

struct PendingSemantic {
    std::uint64_t seq = 0;
    std::uint64_t revision = 0;
    long long lspId = 0;
    std::function<void(SemanticTokens)> done;
};

struct DocSnapshot {
    std::string source;
    AnalysisDocument analysis;
    std::uint64_t revision = 0;
    int internalVersion = 0;
    bool hasDocument = false;
    bool useUtf8Encoding = false;
};

struct State {
    explicit State(LanguageService::Options optionsIn) : options(std::move(optionsIn)) {}

    LanguageService::Options options;  // immutable after construction

    mutable std::mutex mutex;
    std::condition_variable initCv;
    std::condition_variable dispatchCv;
    std::deque<std::function<void()>> queue;
    bool dispatchStop = false;
    bool dispatchExited = false;
    std::thread dispatcher;

    LanguageServiceState serviceState = LanguageServiceState::Starting;
    bool closing = false;
    bool hasDocument = false;
    std::uint64_t currentRevision = 0;
    std::string source;
    AnalysisDocument analysis;
    bool documentOpen = false;
    int internalVersion = 0;
    bool useUtf8Encoding = false;
    std::vector<std::string> tokenTypes;
    std::string sourceUri;

    std::optional<PendingCompletion> completion;
    std::optional<PendingSignature> signature;
    std::optional<PendingHover> hover;
    std::optional<PendingSemantic> semantic;
    std::uint64_t nextSeq = 1;

    bool initDone = false;
    bool initOk = false;
    std::string initResultJson;
    std::string initError;

    void startDispatcher() {
        std::lock_guard<std::mutex> lock(mutex);
        if (dispatcher.joinable() || dispatchExited) return;
        dispatcher = std::thread([this] { dispatchLoop(); });
    }

    void dispatchLoop() {
        for (;;) {
            std::function<void()> callback;
            {
                std::unique_lock<std::mutex> lock(mutex);
                dispatchCv.wait(lock, [this] { return dispatchStop || !queue.empty(); });
                if (queue.empty()) {
                    dispatchExited = true;
                    return;
                }
                callback = std::move(queue.front());
                queue.pop_front();
            }
            try {
                if (callback) callback();
            } catch (...) {
                // A throwing host callback must not kill the dispatcher.
            }
        }
    }

    void post(std::function<void()> callback) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (dispatchExited) return;
            queue.push_back(std::move(callback));
        }
        dispatchCv.notify_one();
    }

    void stopDispatcher() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            dispatchStop = true;
        }
        dispatchCv.notify_all();
        if (!dispatcher.joinable()) return;
        if (dispatcher.get_id() == std::this_thread::get_id()) {
            dispatcher.detach();
            return;
        }
        dispatcher.join();
    }

    void postStateChanged(LanguageServiceState state, const std::string& detail) {
        auto callback = options.onStateChanged;
        if (!callback) return;
        post([callback, state, detail]() mutable { callback(state, detail); });
    }

    // Enqueues a state callback while `mutex` is held, so callback order
    // always equals the order in which transitions were decided under the
    // lock. `post()` cannot be used there: it locks the same mutex.
    void postStateChangedLocked(LanguageServiceState state, const std::string& detail) {
        auto callback = options.onStateChanged;
        if (!callback || dispatchExited) return;
        queue.push_back([callback, state, detail]() mutable { callback(state, detail); });
        dispatchCv.notify_one();
    }

    void postAnalysisInvalidated(std::uint64_t revision) {
        auto callback = options.onAnalysisInvalidated;
        if (!callback) return;
        post([callback, revision]() mutable { callback(revision); });
    }

    DocSnapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex);
        DocSnapshot snap;
        snap.source = source;
        snap.analysis = analysis;
        snap.revision = currentRevision;
        snap.internalVersion = internalVersion;
        snap.hasDocument = hasDocument;
        snap.useUtf8Encoding = useUtf8Encoding;
        return snap;
    }

    void handleInitResponse(const LspResponse& response) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            initOk = response.ok;
            initResultJson = response.resultJson;
            initError = response.errorMessage;
            initDone = true;
        }
        initCv.notify_all();
    }

    void handleNotification(const std::string& method, const std::string& paramsJson) {
        if (method != "textDocument/publishDiagnostics") return;
        auto callback = options.onDiagnostics;
        if (!callback) return;
        const QJsonObject params = parseJsonObject(paramsJson);
        const QJsonValue versionValue = params.value(QStringLiteral("version"));
        if (!versionValue.isDouble()) return;
        const int version = versionValue.toInt();

        DocSnapshot snap;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closing || !hasDocument || version != internalVersion) return;
            snap.source = source;
            snap.analysis = analysis;
            snap.revision = currentRevision;
            snap.internalVersion = internalVersion;
            snap.useUtf8Encoding = useUtf8Encoding;
        }
        const LineIndex sourceLines = LineIndex::build(snap.source);
        const LineIndex analysisLines = LineIndex::build(snap.analysis.text);
        const WrapperLineIndex wrapperIndex = WrapperLineIndex::build(snap.analysis);
        std::vector<contracts::Diagnostic> diagnostics;
        for (const QJsonValue& value : params.value(QStringLiteral("diagnostics")).toArray()) {
            const QJsonObject diag = value.toObject();
            const QJsonObject range = diag.value(QStringLiteral("range")).toObject();
            const QJsonObject start = range.value(QStringLiteral("start")).toObject();
            const QJsonObject end = range.value(QStringLiteral("end")).toObject();
            std::size_t scriptStart = 0;
            std::size_t scriptEnd = 0;
            const bool startMapped = wrapperPointToSource(
                snap.analysis, snap.useUtf8Encoding, sourceLines, analysisLines, wrapperIndex,
                start.value(QStringLiteral("line")).toInt(),
                start.value(QStringLiteral("character")).toInt(), &scriptStart);
            const bool endMapped = wrapperPointToSource(
                snap.analysis, snap.useUtf8Encoding, sourceLines, analysisLines, wrapperIndex,
                end.value(QStringLiteral("line")).toInt(),
                end.value(QStringLiteral("character")).toInt(), &scriptEnd);
            bool mappedStart = startMapped;
            bool mappedEnd = endMapped;
            if (mappedStart != mappedEnd) {
                if (mappedStart) {
                    scriptEnd = scriptStart;
                    mappedEnd = true;
                } else {
                    scriptStart = scriptEnd;
                    mappedStart = true;
                }
            }
            if (!mappedStart || !mappedEnd) continue;
            if (scriptEnd > snap.source.size()) scriptEnd = snap.source.size();
            if (scriptEnd < scriptStart) scriptEnd = scriptStart;

            contracts::Diagnostic diagnostic;
            diagnostic.document = contracts::DocumentVersion{contracts::DocumentId{}, snap.revision};
            diagnostic.range = contracts::ByteRange{scriptStart, scriptEnd};
            diagnostic.severity =
                diagnosticSeverity(diag.value(QStringLiteral("severity")).toInt());
            const QJsonValue code = diag.value(QStringLiteral("code"));
            if (code.isString()) {
                diagnostic.code = stdFromQs(code.toString());
            } else if (code.isDouble()) {
                diagnostic.code = stdFromQs(code.toVariant().toString());
            }
            diagnostic.message = stdFromQs(diag.value(QStringLiteral("message")).toString());
            diagnostic.source = "clangd";
            diagnostics.push_back(std::move(diagnostic));
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closing || !hasDocument || currentRevision != snap.revision
                || internalVersion != snap.internalVersion) {
                return;
            }
        }
        const std::uint64_t revision = snap.revision;
        post([callback, revision, diagnostics = std::move(diagnostics)]() mutable {
            callback(revision, std::move(diagnostics));
        });
    }

    void handleExit(ProcessStatus status, int exitCode) {
        std::string detail = "clangd exited";
        if (status == ProcessStatus::Crashed) {
            detail += " (crashed";
        } else {
            detail += " (code " + std::to_string(exitCode);
        }
        detail += ")";
        std::optional<PendingCompletion> completionPending;
        std::optional<PendingSignature> signaturePending;
        std::optional<PendingHover> hoverPending;
        std::optional<PendingSemantic> semanticPending;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closing) return;
            serviceState = LanguageServiceState::Failed;
            // Enqueue under the same critical section that decided the
            // transition, so a Ready decided afterwards cannot overtake it.
            postStateChangedLocked(LanguageServiceState::Failed, detail);
            completionPending = std::move(completion);
            completion.reset();
            signaturePending = std::move(signature);
            signature.reset();
            hoverPending = std::move(hover);
            hover.reset();
            semanticPending = std::move(semantic);
            semantic.reset();
        }
        deliverCompletion(std::move(completionPending), ResultStatus::Unavailable, std::vector<CompletionItem>{});
        deliverSignature(std::move(signaturePending), ResultStatus::Unavailable);
        deliverHover(std::move(hoverPending), ResultStatus::Unavailable, QString{});
        deliverSemantic(std::move(semanticPending), ResultStatus::Unavailable, std::vector<SemanticToken>{});
    }

    void deliverCompletion(std::optional<PendingCompletion> pending, ResultStatus status,
                           std::vector<CompletionItem> items) {
        if (!pending || !pending->done) return;
        Completion out;
        out.status = status;
        out.revision = pending->revision;
        out.offset = pending->offset;
        out.items = std::move(items);
        auto done = std::move(pending->done);
        post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }

    void deliverSignature(std::optional<PendingSignature> pending, ResultStatus status) {
        if (!pending || !pending->done) return;
        SignatureHelp out;
        out.status = status;
        out.revision = pending->revision;
        out.offset = pending->offset;
        auto done = std::move(pending->done);
        post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }

    void deliverHover(std::optional<PendingHover> pending, ResultStatus status, const QString& text) {
        if (!pending || !pending->done) return;
        Hover out;
        out.status = status;
        out.revision = pending->revision;
        out.offset = pending->offset;
        out.text = stdFromQs(text);
        auto done = std::move(pending->done);
        post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }

    void deliverSemantic(std::optional<PendingSemantic> pending, ResultStatus status,
                         std::vector<SemanticToken> tokens) {
        if (!pending || !pending->done) return;
        SemanticTokens out;
        out.status = status;
        out.revision = pending->revision;
        out.tokens = std::move(tokens);
        auto done = std::move(pending->done);
        post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }

    void handleCompletionResponse(std::uint64_t seq, const LspResponse& response) {
        std::optional<PendingCompletion> pending;
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!completion || completion->seq != seq) return;
            stale = completion->revision != currentRevision || !hasDocument;
            pending = std::move(completion);
            completion.reset();
        }
        if (!response.ok) {
            deliverCompletion(std::move(pending), ResultStatus::Unavailable, {});
            return;
        }
        if (stale) {
            deliverCompletion(std::move(pending), ResultStatus::Stale, {});
            return;
        }
        std::vector<CompletionItem> items;
        try {
            items = parseCompletions(parseJsonValue(response.resultJson), options.completionFilter);
        } catch (...) {
            deliverCompletion(std::move(pending), ResultStatus::Unavailable, {});
            return;
        }
        deliverCompletion(std::move(pending), ResultStatus::Ok, std::move(items));
    }

    void handleSignatureResponse(std::uint64_t seq, const LspResponse& response) {
        std::optional<PendingSignature> pending;
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!signature || signature->seq != seq) return;
            stale = signature->revision != currentRevision || !hasDocument;
            pending = std::move(signature);
            signature.reset();
        }
        if (!response.ok) {
            deliverSignature(std::move(pending), ResultStatus::Unavailable);
            return;
        }
        if (stale) {
            deliverSignature(std::move(pending), ResultStatus::Stale);
            return;
        }
        auto done = pending->done;
        SignatureHelp out = parseSignatureHelp(parseJsonValue(response.resultJson), pending->revision,
                                               pending->offset);
        post([done = std::move(done), out = std::move(out)]() mutable {
            if (done) done(out);
        });
    }

    void handleHoverResponse(std::uint64_t seq, const LspResponse& response) {
        std::optional<PendingHover> pending;
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!hover || hover->seq != seq) return;
            stale = hover->revision != currentRevision || !hasDocument;
            pending = std::move(hover);
            hover.reset();
        }
        if (!response.ok) {
            deliverHover(std::move(pending), ResultStatus::Unavailable, QString{});
            return;
        }
        if (stale) {
            deliverHover(std::move(pending), ResultStatus::Stale, QString{});
            return;
        }
        deliverHover(std::move(pending), ResultStatus::Ok, parseHover(parseJsonValue(response.resultJson)));
    }

    void handleSemanticResponse(std::uint64_t seq, const LspResponse& response) {
        std::optional<PendingSemantic> pending;
        DocSnapshot snap;
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!semantic || semantic->seq != seq) return;
            stale = semantic->revision != currentRevision || !hasDocument;
            pending = std::move(semantic);
            semantic.reset();
            snap.source = source;
            snap.analysis = analysis;
            snap.useUtf8Encoding = useUtf8Encoding;
        }
        if (!response.ok) {
            deliverSemantic(std::move(pending), ResultStatus::Unavailable, {});
            return;
        }
        if (stale) {
            deliverSemantic(std::move(pending), ResultStatus::Stale, {});
            return;
        }
        std::vector<std::string> legend;
        {
            std::lock_guard<std::mutex> lock(mutex);
            legend = tokenTypes;
        }
        const QJsonObject result = parseJsonValue(response.resultJson).toObject();
        const QJsonArray data = result.value(QStringLiteral("data")).toArray();
        const LineIndex sourceLines = LineIndex::build(snap.source);
        const LineIndex analysisLines = LineIndex::build(snap.analysis.text);
        const WrapperLineIndex wrapperIndex = WrapperLineIndex::build(snap.analysis);
        std::vector<SemanticToken> tokens;
        long long currentLine = 0;
        long long currentStartChar = 0;
        for (qsizetype i = 0; i + 4 < data.size(); i += 5) {
            const long long deltaLine = data.at(i).toInt();
            const long long deltaStartChar = data.at(i + 1).toInt();
            const int length = data.at(i + 2).toInt();
            const int tokenTypeIndex = data.at(i + 3).toInt();
            if (deltaLine > 0) {
                currentLine += deltaLine;
                currentStartChar = deltaStartChar;
            } else {
                currentStartChar += deltaStartChar;
            }
            std::size_t start = 0;
            std::size_t end = 0;
            if (!wrapperSpanToSource(snap.analysis, snap.useUtf8Encoding, sourceLines, analysisLines,
                                     wrapperIndex,
                                     static_cast<int>(currentLine), static_cast<int>(currentStartChar), length,
                                     &start, &end)) {
                continue;
            }
            SemanticToken token;
            token.range = contracts::ByteRange{start, end};
            if (tokenTypeIndex >= 0 && static_cast<std::size_t>(tokenTypeIndex) < legend.size()) {
                token.type = legend[static_cast<std::size_t>(tokenTypeIndex)];
            } else {
                token.type = "variable";
            }
            tokens.push_back(std::move(token));
        }
        std::stable_sort(tokens.begin(), tokens.end(), [](const SemanticToken& a, const SemanticToken& b) {
            if (a.range.start != b.range.start) return a.range.start < b.range.start;
            return a.range.end < b.range.end;
        });
        deliverSemantic(std::move(pending), ResultStatus::Ok, std::move(tokens));
    }
};

} // namespace

struct LanguageService::Impl {
    std::shared_ptr<State> state;
    std::unique_ptr<LspSession> session;
    std::atomic<bool> shutdownDone{false};

    ~Impl() { shutdown(); }

    void shutdown() {
        if (shutdownDone.exchange(true)) return;
        std::optional<PendingCompletion> completionPending;
        std::optional<PendingSignature> signaturePending;
        std::optional<PendingHover> hoverPending;
        std::optional<PendingSemantic> semanticPending;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->closing = true;
            state->serviceState = LanguageServiceState::Offline;
            completionPending = std::move(state->completion);
            state->completion.reset();
            signaturePending = std::move(state->signature);
            state->signature.reset();
            hoverPending = std::move(state->hover);
            state->hover.reset();
            semanticPending = std::move(state->semantic);
            state->semantic.reset();
        }
        state->deliverCompletion(std::move(completionPending), ResultStatus::Unavailable, {});
        state->deliverSignature(std::move(signaturePending), ResultStatus::Unavailable);
        state->deliverHover(std::move(hoverPending), ResultStatus::Unavailable, QString{});
        state->deliverSemantic(std::move(semanticPending), ResultStatus::Unavailable, {});
        if (session) {
            session->close();
            session.reset();
        }
        state->stopDispatcher();
    }
};

namespace {

void cleanupFailedStart(const std::shared_ptr<State>& state, std::unique_ptr<LspSession>& session) {
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->closing = true;
        state->serviceState = LanguageServiceState::Failed;
    }
    if (session) {
        session->close();
        session.reset();
    }
    state->stopDispatcher();
}

QJsonObject positionParams(const std::string& uri, const WrapperPosition& position) {
    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocumentIdentifier(uri));
    QJsonObject pos;
    pos.insert(QStringLiteral("line"), position.line);
    pos.insert(QStringLiteral("character"), position.character);
    params.insert(QStringLiteral("position"), pos);
    return params;
}

} // namespace

LanguageService::LanguageService(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

LanguageService::~LanguageService() = default;

std::unique_ptr<LanguageService> LanguageService::start(Options options, std::string* error) {
    const auto fail = [error](std::string message) -> std::unique_ptr<LanguageService> {
        if (error) *error = std::move(message);
        return nullptr;
    };

    if (options.scratchDir.empty()) {
        return fail("language service scratch directory is empty");
    }
    const std::string clangd = findLanguageServer(options.tools);
    if (clangd.empty()) {
        return fail("clangd executable not found (set ToolPaths.languageServer or add clangd to PATH)");
    }
    if (!QDir().mkpath(qs(options.scratchDir))) {
        return fail("failed to create language-service scratch directory: " + options.scratchDir);
    }

    const std::vector<std::string> flags = buildCompileFlags(options);
    std::string flagsText;
    for (const std::string& flag : flags) {
        flagsText += flag;
        flagsText += '\n';
    }
    const std::string flagsPath = stdFromQs(QDir(qs(options.scratchDir)).filePath(QStringLiteral("compile_flags.txt")));
    std::string writeError;
    if (!writeTextFile(flagsPath, flagsText, &writeError)) {
        return fail(writeError);
    }

    auto state = std::make_shared<State>(std::move(options));
    state->sourceUri = fileUri(stdFromQs(
        QDir(qs(state->options.scratchDir)).filePath(qs(state->options.analysisFileName))));
    const std::string analysisPath = stdFromQs(
        QDir(qs(state->options.scratchDir)).filePath(qs(state->options.analysisFileName)));
    {
        const QFileInfo info(qs(analysisPath));
        QDir().mkpath(info.absolutePath());
        writeTextFile(analysisPath, "", nullptr);  // clangd reads the buffer via didOpen
    }

    const char* announcedTokenTypes[] = {"variable", "type",   "class",   "association", "parameter",
                                         "function", "method", "enum",    "enumConstant", "macro", "namespace"};
    for (const char* type : announcedTokenTypes) state->tokenTypes.emplace_back(type);

    state->startDispatcher();

    LspSession::Options sessionOptions;
    sessionOptions.process.program = clangd;
    sessionOptions.process.arguments = {"--background-index=false", "--log=error",
                                        "--query-driver=/usr/bin/clang++,/usr/bin/xcrun,/usr/bin/clang,/usr/bin/g++,/Library/Developer/CommandLineTools/usr/bin/*"};
    sessionOptions.process.workingDirectory = state->options.scratchDir;
    sessionOptions.process.environment = state->options.environment.processEnvironment;
    std::shared_ptr<State> handlerState = state;
    sessionOptions.onNotification = [handlerState](const std::string& method, const std::string& params) {
        handlerState->handleNotification(method, params);
    };
    sessionOptions.onExit = [handlerState](ProcessStatus status, int exitCode) {
        handlerState->handleExit(status, exitCode);
    };

    std::string sessionError;
    std::unique_ptr<LspSession> session = LspSession::start(std::move(sessionOptions), &sessionError);
    if (!session) {
        cleanupFailedStart(state, session);
        return fail(sessionError.empty() ? "failed to start clangd" : sessionError);
    }

    QJsonArray fallbackFlags;
    for (const std::string& flag : flags) fallbackFlags.append(qs(flag));
    QJsonObject initializationOptions;
    initializationOptions.insert(QStringLiteral("fallbackFlags"), fallbackFlags);

    QJsonObject capabilities;
    {
        QJsonObject general;
        general.insert(QStringLiteral("positionEncodings"),
                       QJsonArray{QStringLiteral("utf-8"), QStringLiteral("utf-16")});
        capabilities.insert(QStringLiteral("general"), general);

        QJsonObject textDocument;
        QJsonObject completion;
        QJsonObject completionItem;
        completionItem.insert(QStringLiteral("snippetSupport"), false);
        completionItem.insert(QStringLiteral("labelDetailsSupport"), true);
        completion.insert(QStringLiteral("completionItem"), completionItem);
        textDocument.insert(QStringLiteral("completion"), completion);
        textDocument.insert(QStringLiteral("signatureHelp"), QJsonObject{});
        textDocument.insert(QStringLiteral("hover"),
                            QJsonObject{{QStringLiteral("contentFormat"),
                                         QJsonArray{QStringLiteral("markdown"), QStringLiteral("plaintext")}}});

        QJsonObject semanticTokens;
        QJsonArray tokenTypes;
        for (const char* type : announcedTokenTypes) tokenTypes.append(qs(type));
        semanticTokens.insert(QStringLiteral("dynamicRegistration"), false);
        semanticTokens.insert(QStringLiteral("tokenTypes"), tokenTypes);
        semanticTokens.insert(QStringLiteral("tokenModifiers"), QJsonArray{});
        semanticTokens.insert(QStringLiteral("formats"), QJsonArray{QStringLiteral("relative")});
        textDocument.insert(QStringLiteral("semanticTokens"), semanticTokens);

        QJsonObject publishDiagnostics;
        publishDiagnostics.insert(QStringLiteral("relatedInformation"), true);
        publishDiagnostics.insert(QStringLiteral("versionSupport"), true);
        textDocument.insert(QStringLiteral("publishDiagnostics"), publishDiagnostics);

        capabilities.insert(QStringLiteral("textDocument"), textDocument);
    }

    QJsonObject initializeParams;
    initializeParams.insert(QStringLiteral("processId"), QJsonValue::Null);
    initializeParams.insert(QStringLiteral("rootUri"), qs(fileUri(state->options.scratchDir)));
    initializeParams.insert(QStringLiteral("initializationOptions"), initializationOptions);
    initializeParams.insert(QStringLiteral("capabilities"), capabilities);

    const long long initId = session->request(
        "initialize", jsonToStd(initializeParams),
        [handlerState](const LspResponse& response) { handlerState->handleInitResponse(response); });
    if (initId == 0) {
        cleanupFailedStart(state, session);
        return fail("clangd session is not accepting requests");
    }
    bool initDone = false;
    bool initOk = false;
    std::string initError;
    std::string initResult;
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        const bool responded =
            state->initCv.wait_for(lock, std::chrono::seconds(15), [&state] { return state->initDone; });
        if (responded) {
            initDone = state->initDone;
            initOk = state->initOk;
            initError = state->initError;
            initResult = state->initResultJson;
        }
    }
    if (!initDone) {
        cleanupFailedStart(state, session);
        return fail("clangd initialize timed out");
    }
    (void)initDone;
    if (!initOk) {
        cleanupFailedStart(state, session);
        return fail(initError.empty() ? "clangd initialize failed" : initError);
    }

    const QJsonObject result = parseJsonObject(initResult);
    const QJsonObject caps = result.value(QStringLiteral("capabilities")).toObject();
    if (caps.isEmpty()) {
        cleanupFailedStart(state, session);
        return fail("clangd initialize response carries no capabilities");
    }
    const QString encoding = caps.value(QStringLiteral("positionEncoding")).toString();
    const QString legacyEncoding =
        encoding.isEmpty() ? caps.value(QStringLiteral("offsetEncoding")).toString() : encoding;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->useUtf8Encoding = legacyEncoding == QStringLiteral("utf-8");
        const QJsonObject legend = caps.value(QStringLiteral("semanticTokensProvider"))
                                       .toObject()
                                       .value(QStringLiteral("legend"))
                                       .toObject();
        const QJsonArray serverTypes = legend.value(QStringLiteral("tokenTypes")).toArray();
        if (!serverTypes.isEmpty()) {
            state->tokenTypes.clear();
            for (const QJsonValue& type : serverTypes) {
                state->tokenTypes.push_back(stdFromQs(type.toString()));
            }
        }
    }

    session->notify("initialized", "{}");
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->internalVersion = 1;
        state->documentOpen = true;
    }
    sendDocumentSync(*session, state->sourceUri, true, 1, state->analysis.text);
    bool alreadyFailed = false;
    {
        // Decide and enqueue under one critical section: if the process
        // already died during start, handleExit has moved the service to
        // Failed and this start must fail instead of reporting Ready.
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->serviceState == LanguageServiceState::Failed || state->closing) {
            alreadyFailed = true;
        } else {
            state->serviceState = LanguageServiceState::Ready;
            state->postStateChangedLocked(LanguageServiceState::Ready, "");
        }
    }
    if (alreadyFailed) {
        cleanupFailedStart(state, session);
        return fail("clangd exited during startup");
    }

    auto impl = std::make_unique<Impl>();
    impl->state = state;
    impl->session = std::move(session);
    return std::unique_ptr<LanguageService>(new LanguageService(std::move(impl)));
}

LanguageServiceState LanguageService::state() const {
    std::lock_guard<std::mutex> lock(impl_->state->mutex);
    return impl_->state->serviceState;
}

void LanguageService::setDocument(std::string source, std::uint64_t revision) {
    const std::shared_ptr<State>& state = impl_->state;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->closing) return;
        if (state->hasDocument && revision <= state->currentRevision) return;
    }

    std::optional<AnalysisDocument> built;
    if (state->options.documentBuilder) {
        built = state->options.documentBuilder(std::string_view(source));
    } else {
        built = AnalysisDocument{source, {}};
    }

    std::string analysisText;
    int version = 0;
    bool open = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->closing) return;
        if (state->hasDocument && revision <= state->currentRevision) return;
        state->source = source;
        state->currentRevision = revision;
        state->hasDocument = true;
        if (built) {
            state->analysis = std::move(*built);
        }
        // A nullopt builder result keeps the previous analysis document.
        version = ++state->internalVersion;
        open = !state->documentOpen;
        state->documentOpen = true;
        analysisText = state->analysis.text;
    }
    state->postAnalysisInvalidated(revision);
    if (impl_->session) {
        sendDocumentSync(*impl_->session, state->sourceUri, open, version, analysisText);
    }
}

void LanguageService::refreshDocument() {
    const std::shared_ptr<State>& state = impl_->state;
    std::string source;
    std::uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->closing || !state->hasDocument) return;
        source = state->source;
        revision = state->currentRevision;
    }

    std::optional<AnalysisDocument> built;
    if (state->options.documentBuilder) {
        built = state->options.documentBuilder(std::string_view(source));
    } else {
        built = AnalysisDocument{source, {}};
    }

    std::string analysisText;
    int version = 0;
    bool open = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->closing || !state->hasDocument || state->currentRevision != revision) return;
        if (built) {
            state->analysis = std::move(*built);
        }
        version = ++state->internalVersion;
        open = !state->documentOpen;
        state->documentOpen = true;
        analysisText = state->analysis.text;
    }
    state->postAnalysisInvalidated(revision);
    if (impl_->session) {
        sendDocumentSync(*impl_->session, state->sourceUri, open, version, analysisText);
    }
}

void LanguageService::requestCompletion(std::size_t offset, std::string prefix, bool inParentheses,
                                        std::function<void(Completion)> done) {
    (void)prefix;
    (void)inParentheses;
    if (!done) return;
    const std::shared_ptr<State>& state = impl_->state;

    std::optional<ResultStatus> immediate;
    std::uint64_t immediateRevision = 0;
    WrapperPosition wrapperPosition;
    std::uint64_t seq = 0;
    std::optional<PendingCompletion> superseded;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        immediateRevision = state->currentRevision;
        if (state->closing || state->serviceState != LanguageServiceState::Ready || !state->hasDocument) {
            immediate = ResultStatus::Unavailable;
        } else if (!sourceOffsetToWrapper(state->source, state->analysis, state->useUtf8Encoding, offset,
                                          &wrapperPosition)) {
            immediate = ResultStatus::Unmapped;
        } else {
            seq = state->nextSeq++;
            PendingCompletion pending;
            pending.seq = seq;
            pending.revision = state->currentRevision;
            pending.offset = offset;
            pending.done = done;
            superseded = std::move(state->completion);
            state->completion.reset();
            state->completion = std::move(pending);
        }
    }
    if (immediate) {
        Completion out;
        out.status = *immediate;
        out.revision = immediateRevision;
        out.offset = offset;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
        return;
    }
    if (superseded) {
        if (superseded->lspId > 0 && impl_->session) impl_->session->cancel(superseded->lspId);
        state->deliverCompletion(std::move(superseded), ResultStatus::Superseded, {});
    }

    std::shared_ptr<State> handlerState = state;
    const long long lspId =
        impl_->session ? impl_->session->request(
                             "textDocument/completion", jsonToStd(positionParams(state->sourceUri, wrapperPosition)),
                             [handlerState, seq](const LspResponse& response) {
                                 handlerState->handleCompletionResponse(seq, response);
                             })
                       : 0;
    bool deliverUnavailable = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->completion && state->completion->seq == seq) {
            if (lspId == 0) {
                deliverUnavailable = true;
                state->completion.reset();
            } else {
                state->completion->lspId = lspId;
            }
        }
    }
    if (deliverUnavailable) {
        Completion out;
        out.status = ResultStatus::Unavailable;
        out.revision = immediateRevision;
        out.offset = offset;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }
}

void LanguageService::requestSignatureHelp(std::size_t offset, std::function<void(SignatureHelp)> done) {
    if (!done) return;
    const std::shared_ptr<State>& state = impl_->state;

    std::optional<ResultStatus> immediate;
    std::uint64_t immediateRevision = 0;
    WrapperPosition wrapperPosition;
    std::uint64_t seq = 0;
    std::optional<PendingSignature> superseded;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        immediateRevision = state->currentRevision;
        if (state->closing || state->serviceState != LanguageServiceState::Ready || !state->hasDocument) {
            immediate = ResultStatus::Unavailable;
        } else if (!sourceOffsetToWrapper(state->source, state->analysis, state->useUtf8Encoding, offset,
                                          &wrapperPosition)) {
            immediate = ResultStatus::Unmapped;
        } else {
            seq = state->nextSeq++;
            PendingSignature pending;
            pending.seq = seq;
            pending.revision = state->currentRevision;
            pending.offset = offset;
            pending.done = done;
            superseded = std::move(state->signature);
            state->signature.reset();
            state->signature = std::move(pending);
        }
    }
    if (immediate) {
        SignatureHelp out;
        out.status = *immediate;
        out.revision = immediateRevision;
        out.offset = offset;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
        return;
    }
    if (superseded) {
        if (superseded->lspId > 0 && impl_->session) impl_->session->cancel(superseded->lspId);
        state->deliverSignature(std::move(superseded), ResultStatus::Superseded);
    }

    std::shared_ptr<State> handlerState = state;
    const long long lspId =
        impl_->session ? impl_->session->request(
                             "textDocument/signatureHelp",
                             jsonToStd(positionParams(state->sourceUri, wrapperPosition)),
                             [handlerState, seq](const LspResponse& response) {
                                 handlerState->handleSignatureResponse(seq, response);
                             })
                       : 0;
    bool deliverUnavailable = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->signature && state->signature->seq == seq) {
            if (lspId == 0) {
                deliverUnavailable = true;
                state->signature.reset();
            } else {
                state->signature->lspId = lspId;
            }
        }
    }
    if (deliverUnavailable) {
        SignatureHelp out;
        out.status = ResultStatus::Unavailable;
        out.revision = immediateRevision;
        out.offset = offset;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }
}

void LanguageService::requestHover(std::size_t offset, std::function<void(Hover)> done) {
    if (!done) return;
    const std::shared_ptr<State>& state = impl_->state;

    std::optional<ResultStatus> immediate;
    std::uint64_t immediateRevision = 0;
    WrapperPosition wrapperPosition;
    std::uint64_t seq = 0;
    std::optional<PendingHover> superseded;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        immediateRevision = state->currentRevision;
        if (state->closing || state->serviceState != LanguageServiceState::Ready || !state->hasDocument) {
            immediate = ResultStatus::Unavailable;
        } else if (!sourceOffsetToWrapper(state->source, state->analysis, state->useUtf8Encoding, offset,
                                          &wrapperPosition)) {
            immediate = ResultStatus::Unmapped;
        } else {
            seq = state->nextSeq++;
            PendingHover pending;
            pending.seq = seq;
            pending.revision = state->currentRevision;
            pending.offset = offset;
            pending.done = done;
            superseded = std::move(state->hover);
            state->hover.reset();
            state->hover = std::move(pending);
        }
    }
    if (immediate) {
        Hover out;
        out.status = *immediate;
        out.revision = immediateRevision;
        out.offset = offset;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
        return;
    }
    if (superseded) {
        if (superseded->lspId > 0 && impl_->session) impl_->session->cancel(superseded->lspId);
        state->deliverHover(std::move(superseded), ResultStatus::Superseded, QString{});
    }

    std::shared_ptr<State> handlerState = state;
    const long long lspId =
        impl_->session ? impl_->session->request(
                             "textDocument/hover", jsonToStd(positionParams(state->sourceUri, wrapperPosition)),
                             [handlerState, seq](const LspResponse& response) {
                                 handlerState->handleHoverResponse(seq, response);
                             })
                       : 0;
    bool deliverUnavailable = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->hover && state->hover->seq == seq) {
            if (lspId == 0) {
                deliverUnavailable = true;
                state->hover.reset();
            } else {
                state->hover->lspId = lspId;
            }
        }
    }
    if (deliverUnavailable) {
        Hover out;
        out.status = ResultStatus::Unavailable;
        out.revision = immediateRevision;
        out.offset = offset;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }
}

void LanguageService::requestSemanticTokens(std::function<void(SemanticTokens)> done) {
    if (!done) return;
    const std::shared_ptr<State>& state = impl_->state;

    std::optional<ResultStatus> immediate;
    std::uint64_t immediateRevision = 0;
    std::uint64_t seq = 0;
    std::optional<PendingSemantic> superseded;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        immediateRevision = state->currentRevision;
        if (state->closing || state->serviceState != LanguageServiceState::Ready || !state->hasDocument) {
            immediate = ResultStatus::Unavailable;
        } else {
            seq = state->nextSeq++;
            PendingSemantic pending;
            pending.seq = seq;
            pending.revision = state->currentRevision;
            pending.done = done;
            superseded = std::move(state->semantic);
            state->semantic.reset();
            state->semantic = std::move(pending);
        }
    }
    if (immediate) {
        SemanticTokens out;
        out.status = *immediate;
        out.revision = immediateRevision;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
        return;
    }
    if (superseded) {
        if (superseded->lspId > 0 && impl_->session) impl_->session->cancel(superseded->lspId);
        state->deliverSemantic(std::move(superseded), ResultStatus::Superseded, {});
    }

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocumentIdentifier(state->sourceUri));
    std::shared_ptr<State> handlerState = state;
    const long long lspId =
        impl_->session ? impl_->session->request(
                             "textDocument/semanticTokens/full", jsonToStd(params),
                             [handlerState, seq](const LspResponse& response) {
                                 handlerState->handleSemanticResponse(seq, response);
                             })
                       : 0;
    bool deliverUnavailable = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->semantic && state->semantic->seq == seq) {
            if (lspId == 0) {
                deliverUnavailable = true;
                state->semantic.reset();
            } else {
                state->semantic->lspId = lspId;
            }
        }
    }
    if (deliverUnavailable) {
        SemanticTokens out;
        out.status = ResultStatus::Unavailable;
        out.revision = immediateRevision;
        state->post([done = std::move(done), out = std::move(out)]() mutable { done(out); });
    }
}

std::string findLanguageServer(const ToolPaths& tools) {
    if (!tools.languageServer.empty()) {
        // An explicit choice wins as given (legacy behavior): never fall back
        // to PATH, and never probe a host install layout.
        return QFileInfo(qs(tools.languageServer)).isExecutable() ? tools.languageServer : std::string{};
    }
    return stdFromQs(QStandardPaths::findExecutable(QStringLiteral("clangd")));
}

} // namespace builder::engine
