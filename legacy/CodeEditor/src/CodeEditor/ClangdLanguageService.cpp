#include "CodeEditor/ClangdLanguageService.h"
#include "CodeEditor/ToolPaths.h"
#include "CodeEditor/LibraryRegistry.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>
#include <QVector>
#include <QDebug>

#include <algorithm>
#include <optional>
#include <utility>

namespace {

QString fileUri(const QString& path) {
    return QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath()).toString();
}

QJsonObject textDocumentIdentifier(const QString& uri) {
    QJsonObject document;
    document.insert(QStringLiteral("uri"), uri);
    return document;
}

QJsonObject positionObject(int line, int character) {
    QJsonObject position;
    position.insert(QStringLiteral("line"), line);
    position.insert(QStringLiteral("character"), character);
    return position;
}

struct SourceLine {
    int start;
    int end;
};

/** @brief UTF-16 bounds split on LF only; a trailing LF opens an empty final line. */
std::optional<SourceLine> sourceLineAt(const QString& source, int line) {
    int start = 0;
    for (int i = 0; i < line; ++i) {
        const int newline = source.indexOf(QLatin1Char('\n'), start);
        if (newline < 0) {
            return std::nullopt;
        }
        start = newline + 1;
    }
    const int newline = source.indexOf(QLatin1Char('\n'), start);
    return SourceLine{start, newline < 0 ? static_cast<int>(source.size()) : newline};
}

QString completionDisplayText(const QString& text, const QString& annotation, const QString& kindName) {
    return QStringLiteral("%1\t%2\t%3").arg(text, annotation, kindName);
}

int completionSemanticPriority(const int kind) {
    switch (kind) {
    case 2:  // Method
    case 3:  // Function
    case 4:  // Constructor
        return 0;
    case 13: // Enum
    case 20: // Enum member
    case 21: // Constant
        return 1;
    case 5:  // Field
    case 10: // Property
        return 2;
    case 6:  // Variable
        return 3;
    case 7:  // Class
    case 8:  // Interface
    case 9:  // Module
    case 22: // Struct
    case 25: // Type parameter
        return 4;
    case 1:  // Text
    case 14: // Keyword
    case 15: // Snippet
        return 6;
    default:
        return 5;
    }
}

QString macSdkPath() {
#ifdef Q_OS_MACOS
    QProcess proc;
    proc.start(QStringLiteral("xcrun"), {QStringLiteral("--show-sdk-path")});
    if (proc.waitForFinished(1000)) {
        QString path = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        if (!path.isEmpty() && QFileInfo(path).isDir()) {
            return path;
        }
    }
    const QStringList fallbacks = {
        QStringLiteral("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk")
    };
    for (const QString& fb : fallbacks) {
        if (QFileInfo(fb).isDir()) {
            return fb;
        }
    }
#endif
    return {};
}

#ifdef Q_OS_MACOS
QString macResourceDir() {
    QProcess proc;
    proc.start(QStringLiteral("clang++"), {QStringLiteral("-print-resource-dir")});
    if (proc.waitForFinished(1000)) {
        QString path = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        if (!path.isEmpty() && QFileInfo(path).isDir()) {
            return path;
        }
    }
    const QStringList fallbacks = {
        QStringLiteral("/Library/Developer/CommandLineTools/usr/lib/clang/21"),
        QStringLiteral("/Library/Developer/CommandLineTools/usr/lib/clang/20"),
        QStringLiteral("/Library/Developer/CommandLineTools/usr/lib/clang/19"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/21"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/20"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/19")
    };
    for (const QString& fb : fallbacks) {
        if (QFileInfo(fb).isDir()) {
            return fb;
        }
    }
    return {};
}
#endif

} // namespace

QString ClangdLanguageService::currentStatus() const {
    return _status;
}

ClangdLanguageService::ClangdLanguageService(QObject* parent)
    : CodeEditorLanguageService(parent) {
    _semanticTimer.setSingleShot(true);
    _semanticTimer.setInterval(20);
    connect(&_semanticTimer, &QTimer::timeout, this, &ClangdLanguageService::sendPendingSemanticTokens);
}

ClangdLanguageService::~ClangdLanguageService() {
    if (_process) {
        _process->disconnect(this);
        _process->kill();
        _process->waitForFinished(1000);
    }
}

void ClangdLanguageService::invalidateDocumentAnalysis() {
    _semanticTimer.stop();
    emit documentAnalysisInvalidated();
}

void ClangdLanguageService::setDocumentBuilder(DocumentBuilder builder) {
    _documentBuilder = std::move(builder);
    refreshDocument();
}

void ClangdLanguageService::setCompletionFilter(CompletionFilter filter) {
    _completionFilter = std::move(filter);
}

QStringList ClangdLanguageService::analysisIncludeDirs() const {
    QStringList paths = _extraIncludeDirs;
    for (const CodeEditorLibrary& library : LibraryRegistry::instance()->availableLibraries()) {
        paths << library.includeDir.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    }
    paths.removeDuplicates();
    return paths;
}

void ClangdLanguageService::configure(const QStringList& extraIncludeDirs, const QString& scratchDir) {
    invalidateDocumentAnalysis();
    if (_process) {
        _process->disconnect(this);
        _process->kill();
        _process->waitForFinished(1000);
        _process->deleteLater();
        _process = nullptr;
        _initialized = false;
        _started = false;
        _documentOpen = false;
    }
    _requests.clear();
    _readBuffer.clear();

    _extraIncludeDirs = extraIncludeDirs;
    _scratchDir = scratchDir;
    _sourcePath = QDir(_scratchDir).filePath(QStringLiteral("code_editor_completion.cpp"));
    _sourceUri = fileUri(_sourcePath);
    _configured = true;

    // Write compile_flags.txt to let clangd parse files correctly
    QDir().mkpath(_scratchDir);
    QFile flagsFile(QDir(_scratchDir).filePath(QStringLiteral("compile_flags.txt")));
    if (flagsFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QTextStream out(&flagsFile);
        out << "-std=c++20\n";
        for (const QString& inc : analysisIncludeDirs()) {
            if (!inc.isEmpty()) {
                out << "-I" << inc << "\n";
            }
        }
#ifdef Q_OS_MACOS
        QString sdk = macSdkPath();
        if (!sdk.isEmpty()) {
            out << "-isysroot\n" << sdk << "\n";
            QString cppInclude = sdk + QStringLiteral("/usr/include/c++/v1");
            if (QFileInfo(cppInclude).isDir()) {
                out << "-isystem\n" << cppInclude << "\n";
            }
            QString usrInclude = sdk + QStringLiteral("/usr/include");
            if (QFileInfo(usrInclude).isDir()) {
                out << "-isystem\n" << usrInclude << "\n";
            }
        }
        QString resDir = macResourceDir();
        if (!resDir.isEmpty()) {
            QString builtinInclude = resDir + QStringLiteral("/include");
            if (QFileInfo(builtinInclude).isDir()) {
                out << "-isystem\n" << builtinInclude << "\n";
            }
        }
        out << "-stdlib=libc++\n";
        const QStringList macFallbackIncludes = {
            QStringLiteral("/opt/homebrew/include"),
            QStringLiteral("/opt/homebrew/include/eigen3"),
            QStringLiteral("/usr/local/include"),
            QStringLiteral("/usr/local/include/eigen3")
        };
        for (const QString& path : macFallbackIncludes) {
            if (QFileInfo(path).isDir()) {
                out << "-I" << path << "\n";
            }
        }
#endif
        flagsFile.close();
    }

    rebuildDocument();
    start();
}

void ClangdLanguageService::setDocumentText(const QString& documentText) {
    if (_documentSource == documentText) {
        return;
    }
    _documentSource = documentText;
    refreshDocument();
}

void ClangdLanguageService::refreshDocument() {
    invalidateDocumentAnalysis();
    rebuildDocument();
    if (_initialized) {
        if (_documentOpen) {
            sendDidChange();
        } else {
            sendDidOpen();
        }
        _semanticTimer.start();
    }
}

void ClangdLanguageService::requestCompletion(int documentCursorPosition, const QString& prefix, bool inParentheses) {
    if (!_initialized || !_documentOpen) {
        return;
    }

    int line = 0;
    int character = 0;
    if (!sourcePositionToWrapperPosition(documentCursorPosition, &line, &character)) {
        return;
    }

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocumentIdentifier(_sourceUri));
    params.insert(QStringLiteral("position"), positionObject(line, character));

    RequestContext context;
    context.kind = RequestKind::Completion;
    context.documentVersion = _documentVersion;
    context.documentCursorPosition = documentCursorPosition;
    context.prefix = prefix;
    context.inParentheses = inParentheses;
    sendRequest(QStringLiteral("textDocument/completion"), params, context);
}

void ClangdLanguageService::requestCompletionImmediate(int documentCursorPosition, const QString& prefix, bool inParentheses) {
    // Keep the immediate path on this class's implementation, even for subclasses.
    ClangdLanguageService::requestCompletion(documentCursorPosition, prefix, inParentheses);
}

void ClangdLanguageService::requestSignatureHelp(int documentCursorPosition) {
    if (!_initialized || !_documentOpen) {
        return;
    }

    int line = 0;
    int character = 0;
    if (!sourcePositionToWrapperPosition(documentCursorPosition, &line, &character)) {
        return;
    }

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocumentIdentifier(_sourceUri));
    params.insert(QStringLiteral("position"), positionObject(line, character));

    RequestContext context;
    context.kind = RequestKind::SignatureHelp;
    context.documentVersion = _documentVersion;
    context.documentCursorPosition = documentCursorPosition;
    sendRequest(QStringLiteral("textDocument/signatureHelp"), params, context);
}

void ClangdLanguageService::requestHover(int documentCursorPosition) {
    if (!_initialized || !_documentOpen) {
        return;
    }

    int line = 0;
    int character = 0;
    if (!sourcePositionToWrapperPosition(documentCursorPosition, &line, &character)) {
        return;
    }

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocumentIdentifier(_sourceUri));
    params.insert(QStringLiteral("position"), positionObject(line, character));

    RequestContext context;
    context.kind = RequestKind::Hover;
    context.documentVersion = _documentVersion;
    context.documentCursorPosition = documentCursorPosition;
    sendRequest(QStringLiteral("textDocument/hover"), params, context);
}

void ClangdLanguageService::handleStarted() {
    _started = true;
    sendInitialize();
}

void ClangdLanguageService::handleReadyRead() {
    _readBuffer.append(_process->readAllStandardOutput());

    while (true) {
        const int headerEnd = _readBuffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            return;
        }

        const QByteArray header = _readBuffer.left(headerEnd);
        int contentLength = -1;
        const QList<QByteArray> lines = header.split('\n');
        for (QByteArray line : lines) {
            line = line.trimmed();
            if (line.startsWith("Content-Length:")) {
                contentLength = line.mid(qstrlen("Content-Length:")).trimmed().toInt();
                break;
            }
        }

        if (contentLength < 0) {
            _readBuffer.remove(0, headerEnd + 4);
            continue;
        }

        const int messageStart = headerEnd + 4;
        if (_readBuffer.size() < messageStart + contentLength) {
            return;
        }

        const QByteArray payload = _readBuffer.mid(messageStart, contentLength);
        _readBuffer.remove(0, messageStart + contentLength);

        const QJsonDocument document = QJsonDocument::fromJson(payload);
        if (document.isObject()) {
            processMessage(document.object());
        }
    }
}

void ClangdLanguageService::handleError(QProcess::ProcessError error) {
    Q_UNUSED(error)
    _initialized = false;
    _documentOpen = false;
    invalidateDocumentAnalysis();
    _status = QStringLiteral("Error");
    emit statusChanged(_status);
    emit serviceUnavailable(_process ? _process->errorString() : QStringLiteral("clangd process failed."));
}

void ClangdLanguageService::start() {
    if (!_configured || _process) {
        return;
    }

    const QString path = clangdPath();
    if (path.isEmpty()) {
        _status = QStringLiteral("Offline");
        emit statusChanged(_status);
        emit serviceUnavailable(QStringLiteral("clangd not found."));
        return;
    }

    if (!QDir().mkpath(_scratchDir)) {
        _status = QStringLiteral("Offline");
        emit statusChanged(_status);
        emit serviceUnavailable(QStringLiteral("Failed to create language-service scratch directory."));
        return;
    }

    _status = QStringLiteral("Starting");
    emit statusChanged(_status);

    _process = new QProcess(this);
    _process->setProgram(path);
    _process->setArguments({
        QStringLiteral("--background-index=false"),
        QStringLiteral("--log=error"),
        QStringLiteral("--query-driver=/usr/bin/clang++,/usr/bin/xcrun,/usr/bin/clang,/usr/bin/g++,/Library/Developer/CommandLineTools/usr/bin/*")
    });
    _process->setProcessChannelMode(QProcess::SeparateChannels);
    connect(_process, &QProcess::started, this, &ClangdLanguageService::handleStarted);
    connect(_process, &QProcess::readyReadStandardOutput, this, &ClangdLanguageService::handleReadyRead);
    connect(_process, &QProcess::errorOccurred, this, &ClangdLanguageService::handleError);
    _process->start();
}

void ClangdLanguageService::rebuildDocument() {
    QString documentText = _documentSource;
    QVector<CodeEditorSourceMapEntry> sourceMap;
    if (_documentBuilder) {
        if (!_documentBuilder(_documentSource, &documentText, &sourceMap)) {
            return;
        }
    }
    _documentText = documentText;
    _sourceMap = sourceMap;
    ++_documentVersion;

    if (!_documentOpen && !_sourcePath.isEmpty() && QDir().mkpath(QFileInfo(_sourcePath).absolutePath())) {
        QFile file(_sourcePath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            file.write(_documentText.toUtf8());
        }
    }
}

void ClangdLanguageService::sendInitialize() {
    QJsonArray fallbackFlags;
    fallbackFlags.append(QStringLiteral("-std=c++20"));
    for (const QString& inc : analysisIncludeDirs()) {
        if (!inc.isEmpty()) {
            fallbackFlags.append(QStringLiteral("-I") + inc);
        }
    }

    QJsonObject initializationOptions;
    initializationOptions.insert(QStringLiteral("fallbackFlags"), fallbackFlags);

    QJsonObject params;
    params.insert(QStringLiteral("processId"), QCoreApplication::applicationPid());
    params.insert(QStringLiteral("rootUri"), fileUri(_scratchDir));
    params.insert(QStringLiteral("initializationOptions"), initializationOptions);

    QJsonObject capabilities;
    QJsonObject textDocument;
    QJsonObject completion;
    completion.insert(QStringLiteral("completionItem"), QJsonObject{{QStringLiteral("snippetSupport"), false}});
    textDocument.insert(QStringLiteral("completion"), completion);
    textDocument.insert(QStringLiteral("signatureHelp"), QJsonObject{});

    // Announce semanticTokens capability
    QJsonObject semanticTokens;
    QJsonArray tokenTypes;
    tokenTypes.append(QStringLiteral("variable"));
    tokenTypes.append(QStringLiteral("type"));
    tokenTypes.append(QStringLiteral("class"));
    tokenTypes.append(QStringLiteral("association"));
    tokenTypes.append(QStringLiteral("parameter"));
    tokenTypes.append(QStringLiteral("function"));
    tokenTypes.append(QStringLiteral("method"));
    tokenTypes.append(QStringLiteral("enum"));
    tokenTypes.append(QStringLiteral("enumConstant"));
    tokenTypes.append(QStringLiteral("macro"));
    tokenTypes.append(QStringLiteral("namespace"));
    semanticTokens.insert(QStringLiteral("dynamicRegistration"), false);
    semanticTokens.insert(QStringLiteral("tokenTypes"), tokenTypes);
    semanticTokens.insert(QStringLiteral("tokenModifiers"), QJsonArray{});
    semanticTokens.insert(QStringLiteral("formats"), QJsonArray{QStringLiteral("relative")});
    textDocument.insert(QStringLiteral("semanticTokens"), semanticTokens);

    // Announce publishDiagnostics capability
    QJsonObject publishDiagnostics;
    publishDiagnostics.insert(QStringLiteral("relatedInformation"), true);
    publishDiagnostics.insert(QStringLiteral("versionSupport"), true);
    textDocument.insert(QStringLiteral("publishDiagnostics"), publishDiagnostics);

    capabilities.insert(QStringLiteral("textDocument"), textDocument);
    params.insert(QStringLiteral("capabilities"), capabilities);

    RequestContext context;
    context.kind = RequestKind::Completion;
    context.documentVersion = _documentVersion;
    sendRequest(QStringLiteral("initialize"), params, context);
}

void ClangdLanguageService::sendInitialized() {
    sendNotification(QStringLiteral("initialized"), QJsonObject{});
}

void ClangdLanguageService::sendDidOpen() {
    if (_documentOpen || _sourceUri.isEmpty()) {
        return;
    }

    QJsonObject item;
    item.insert(QStringLiteral("uri"), _sourceUri);
    item.insert(QStringLiteral("languageId"), QStringLiteral("cpp"));
    item.insert(QStringLiteral("version"), _documentVersion);
    item.insert(QStringLiteral("text"), _documentText);

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), item);
    sendNotification(QStringLiteral("textDocument/didOpen"), params);
    _documentOpen = true;
}

void ClangdLanguageService::sendDidChange() {
    if (!_documentOpen) {
        return;
    }

    QJsonObject identifier;
    identifier.insert(QStringLiteral("uri"), _sourceUri);
    identifier.insert(QStringLiteral("version"), _documentVersion);

    QJsonObject change;
    change.insert(QStringLiteral("text"), _documentText);

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), identifier);
    params.insert(QStringLiteral("contentChanges"), QJsonArray{change});
    sendNotification(QStringLiteral("textDocument/didChange"), params);
}

void ClangdLanguageService::sendRequest(const QString& method, const QJsonObject& params, const RequestContext& context) {
    if (!_process || _process->state() != QProcess::Running) {
        return;
    }

    const int id = _nextRequestId++;
    // Superseded replies are no longer eligible, even if the new request fails.
    _requests.removeIf([kind = context.kind](QHash<int, RequestContext>::iterator pending) {
        return pending->kind == kind;
    });
    _requests.insert(id, context);

    QJsonObject message;
    message.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    message.insert(QStringLiteral("id"), id);
    message.insert(QStringLiteral("method"), method);
    message.insert(QStringLiteral("params"), params);
    writeMessage(message);
}

void ClangdLanguageService::sendNotification(const QString& method, const QJsonObject& params) {
    if (!_process || _process->state() != QProcess::Running) {
        return;
    }

    QJsonObject message;
    message.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    message.insert(QStringLiteral("method"), method);
    message.insert(QStringLiteral("params"), params);
    writeMessage(message);
}

void ClangdLanguageService::writeMessage(const QJsonObject& message) {
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
    _process->write("Content-Length: " + QByteArray::number(payload.size()) + "\r\n\r\n");
    _process->write(payload);
}

void ClangdLanguageService::processMessage(const QJsonObject& message) {
    if (!message.contains(QStringLiteral("id"))) {
        const QString method = message.value(QStringLiteral("method")).toString();
        if (method == QStringLiteral("textDocument/publishDiagnostics")) {
            handleDiagnostics(message.value(QStringLiteral("params")).toObject());
        }
        return;
    }

    const int id = message.value(QStringLiteral("id")).toInt();
    if (!_requests.contains(id)) {
        return;
    }
    const RequestContext context = _requests.take(id);

    if (message.value(QStringLiteral("error")).isObject()) {
        return;
    }

    if (!_initialized && message.value(QStringLiteral("result")).isObject()) {
        _initialized = true;
        _status = QStringLiteral("Ready");
        emit statusChanged(_status);

        // Parse token types dynamically from clangd's initialize response
        QJsonObject result = message.value(QStringLiteral("result")).toObject();
        QJsonObject caps = result.value(QStringLiteral("capabilities")).toObject();
        QJsonObject semProvider = caps.value(QStringLiteral("semanticTokensProvider")).toObject();
        QJsonObject legend = semProvider.value(QStringLiteral("legend")).toObject();
        QJsonArray tTypes = legend.value(QStringLiteral("tokenTypes")).toArray();
        _clangdTokenTypes.clear();
        for (const QJsonValue& val : tTypes) {
            _clangdTokenTypes.append(val.toString());
        }

        sendInitialized();
        sendDidOpen();
        requestSemanticTokens();
        return;
    }

    if (context.documentVersion != _documentVersion) {
        return;
    }

    if (context.kind == RequestKind::Completion) {
        const QStringList completions = parseCompletions(message.value(QStringLiteral("result")), context.inParentheses);
        if (!completions.isEmpty()) {
            emit completionsReady(context.documentCursorPosition, context.prefix, completions);
        }
    } else if (context.kind == RequestKind::SignatureHelp) {
        const SignatureInfo info = parseSignatureHelp(message.value(QStringLiteral("result")));
        if (!info.label.isEmpty()) {
            emit signatureHelpReady(context.documentCursorPosition, info.label, info.activeParameter, info.parameterLabels);
        }
    } else if (context.kind == RequestKind::Hover) {
        const QString hover = parseHover(message.value(QStringLiteral("result")));
        if (!hover.isEmpty()) {
            emit hoverReady(context.documentCursorPosition, hover);
        }
    } else if (context.kind == RequestKind::SemanticTokens) {
        const QJsonObject result = message.value(QStringLiteral("result")).toObject();
        const QJsonArray data = result.value(QStringLiteral("data")).toArray();
        QList<SemanticToken> tokens;

        int currentLine = 0;
        int currentStartChar = 0;

        for (int i = 0; i < data.size(); i += 5) {
            if (i + 4 >= data.size()) break;
            int deltaLine = data.at(i).toInt();
            int deltaStartChar = data.at(i + 1).toInt();
            int length = data.at(i + 2).toInt();
            int tokenTypeIndex = data.at(i + 3).toInt();

            if (deltaLine > 0) {
                currentLine += deltaLine;
                currentStartChar = deltaStartChar;
            } else {
                currentStartChar += deltaStartChar;
            }

            int scriptStartPos = 0;
            if (mapWrapperSpan(currentLine, currentStartChar, length, &scriptStartPos)) {
                SemanticToken tok;
                tok.startPos = scriptStartPos;
                tok.endPos = scriptStartPos + length;
                if (tokenTypeIndex >= 0 && tokenTypeIndex < _clangdTokenTypes.size()) {
                    tok.tokenType = _clangdTokenTypes.at(tokenTypeIndex);
                } else {
                    tok.tokenType = QStringLiteral("variable");
                }
                tokens.append(tok);
            }
        }
        emit semanticTokensReady(tokens);
    }
}

bool ClangdLanguageService::sourcePositionToWrapperPosition(int documentCursorPosition, int* line, int* character) const {
    if (documentCursorPosition < 0 || documentCursorPosition > _documentSource.size() || !line || !character) {
        return false;
    }

    int scriptLine = 0;
    int scriptColumn = 0;
    for (int i = 0; i < documentCursorPosition; ++i) {
        if (_documentSource.at(i) == QLatin1Char('\n')) {
            ++scriptLine;
            scriptColumn = 0;
        } else {
            ++scriptColumn;
        }
    }

    if (scriptLine < 0 || scriptLine >= _sourceMap.size()) {
        return false;
    }

    const CodeEditorSourceMapEntry& entry = _sourceMap.at(scriptLine);
    if (!entry.isValid()) {
        return false;
    }

    if (scriptColumn < entry.sourceColumnStart
        || (entry.sourceColumnLength >= 0
            && scriptColumn > entry.sourceColumnStart + entry.sourceColumnLength)) {
        return false;
    }

    *line = entry.wrapperLine;
    *character = entry.wrapperColumnOffset + scriptColumn;
    return *character >= 0;
}

QStringList ClangdLanguageService::parseCompletions(const QJsonValue& result, bool inParentheses) const {
    QJsonArray items;
    if (result.isArray()) {
        items = result.toArray();
    } else if (result.isObject()) {
        items = result.toObject().value(QStringLiteral("items")).toArray();
    }

    struct CompletionCandidate {
        QString text;
        QString annotation;
        QString sortText;
        QString kindName;
        int semanticPriority = 0;
    };

    QVector<CompletionCandidate> candidates;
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
        if (text.isEmpty()
            || (_completionFilter && !_completionFilter(text))) {
            continue;
        }

        const int kind = item.value(QStringLiteral("kind")).toInt();
        const QString kindName = completionKindName(kind);
        if (completionKindUsesCallSyntax(kind) && !text.endsWith(QLatin1Char(')'))) {
            text += QStringLiteral("()");
        }
        if (seen.contains(text)) {
            continue;
        }

        // Build annotation: return type + source class
        QString detail = item.value(QStringLiteral("detail")).toString().trimmed();
        // clangd provides qualifier in labelDetails or embedded in detail
        QString qualifier;
        const QJsonObject labelDetails = item.value(QStringLiteral("labelDetails")).toObject();
        if (!labelDetails.isEmpty()) {
            qualifier = labelDetails.value(QStringLiteral("detail")).toString().trimmed();
            if (qualifier.startsWith(QStringLiteral("::"))) {
                qualifier = qualifier.mid(2);
            }
        }

        QString annotation;
        if (completionKindUsesCallSyntax(kind)) {
            if (!detail.isEmpty() && !qualifier.isEmpty()) {
                annotation = QStringLiteral("→ %1  (%2)").arg(detail, qualifier);
            } else if (!detail.isEmpty()) {
                annotation = QStringLiteral("→ ") + detail;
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

        QString sortText = item.value(QStringLiteral("sortText")).toString();
        if (sortText.isEmpty()) {
            sortText = text;
        }

        candidates.append(CompletionCandidate{
            text,
            annotation,
            sortText,
            kindName,
            completionSemanticPriority(kind)
        });
        seen.insert(text);
    }

    std::sort(candidates.begin(), candidates.end(), [](const CompletionCandidate& left, const CompletionCandidate& right) {
        if (left.semanticPriority != right.semanticPriority) {
            return left.semanticPriority < right.semanticPriority;
        }
        const int sortTextOrder = QString::compare(left.sortText, right.sortText, Qt::CaseSensitive);
        if (sortTextOrder != 0) {
            return sortTextOrder < 0;
        }
        return QString::compare(left.text, right.text, Qt::CaseInsensitive) < 0;
    });

    QStringList completions;
    for (const auto& candidate : candidates) {
        completions.append(completionDisplayText(candidate.text, candidate.annotation, candidate.kindName));
        if (completions.size() >= 80) {
            break;
        }
    }
    return completions;
}

ClangdLanguageService::SignatureInfo ClangdLanguageService::parseSignatureHelp(const QJsonValue& result) const {
    const QJsonObject object = result.toObject();
    const QJsonArray signatures = object.value(QStringLiteral("signatures")).toArray();
    if (signatures.isEmpty()) {
        return {};
    }

    const int activeSignature = qBound(0, object.value(QStringLiteral("activeSignature")).toInt(0), signatures.size() - 1);
    const QJsonObject signature = signatures.at(activeSignature).toObject();
    const QString label = signature.value(QStringLiteral("label")).toString();
    const int activeParameter = object.value(QStringLiteral("activeParameter")).toInt(0);

    QStringList parameterLabels;
    const QJsonArray params = signature.value(QStringLiteral("parameters")).toArray();
    for (const QJsonValue& paramVal : params) {
        const QJsonObject paramObj = paramVal.toObject();
        const QJsonValue paramLabel = paramObj.value(QStringLiteral("label"));
        if (paramLabel.isString()) {
            parameterLabels.append(paramLabel.toString());
        } else if (paramLabel.isArray()) {
            // [start, end] offsets into the signature label
            const QJsonArray range = paramLabel.toArray();
            if (range.size() == 2) {
                const int start = range.at(0).toInt();
                const int end = range.at(1).toInt();
                parameterLabels.append(label.mid(start, end - start));
            }
        }
    }

    SignatureInfo info;
    info.label = label;
    info.activeParameter = activeParameter;
    info.parameterLabels = parameterLabels;
    return info;
}

QString ClangdLanguageService::parseHover(const QJsonValue& result) const {
    const QJsonObject obj = result.toObject();
    const QJsonValue contents = obj.value(QStringLiteral("contents"));

    QString raw;
    if (contents.isString()) {
        raw = contents.toString();
    } else if (contents.isObject()) {
        // MarkupContent { kind, value }
        raw = contents.toObject().value(QStringLiteral("value")).toString();
    } else if (contents.isArray()) {
        QStringList parts;
        const QJsonArray arr = contents.toArray();
        for (const QJsonValue& v : arr) {
            if (v.isString()) {
                parts.append(v.toString());
            } else if (v.isObject()) {
                parts.append(v.toObject().value(QStringLiteral("value")).toString());
            }
        }
        raw = parts.join(QStringLiteral("\n"));
    }

    if (raw.isEmpty()) {
        return {};
    }

    // Normalize newlines to prevent carriage return issues
    QString normalizedRaw = raw;
    normalizedRaw.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    // Extract signature from code fences: ```cpp ... ```
    QString signature;
    static const QRegularExpression fenceRegex(QStringLiteral("```[a-z]*\\n?(.*?)```"),
                                                QRegularExpression::DotMatchesEverythingOption);
    QRegularExpressionMatch fenceMatch = fenceRegex.match(normalizedRaw);
    int fenceEnd = 0;
    if (fenceMatch.hasMatch()) {
        signature = fenceMatch.captured(1).trimmed();
        fenceEnd = fenceMatch.capturedEnd();
    } else {
        // Fallback: first line is the signature if no fences are found
        int firstNewline = normalizedRaw.indexOf(QLatin1Char('\n'));
        if (firstNewline > 0) {
            signature = normalizedRaw.left(firstNewline).trimmed();
            fenceEnd = firstNewline;
        } else {
            signature = normalizedRaw.trimmed();
            fenceEnd = normalizedRaw.length();
        }
    }

    QString brief;

    // 1. Try Doxygen @brief or \brief extraction directly from the raw markdown
    static const QRegularExpression doxygenBrief(QStringLiteral("[@\\\\]brief\\s+(.*?)(?=\\n\\n|\\n\\s*[@\\\\]|\\z)"),
                                                 QRegularExpression::DotMatchesEverythingOption);
    QRegularExpressionMatch briefMatch = doxygenBrief.match(normalizedRaw);
    if (briefMatch.hasMatch()) {
        brief = briefMatch.captured(1).trimmed();
    }

    // Get the description text after the signature
    QString plainText = normalizedRaw.mid(fenceEnd).trimmed();

    // Strip any remaining markdown fences in plainText if any
    plainText.replace(fenceRegex, QString());
    plainText = plainText.trimmed();

    // Skip "Defined in header" or "provided by" line/sentence to extract the actual function docstring
    if (plainText.startsWith(QLatin1String("Defined in header")) || plainText.startsWith(QLatin1String("provided by"))) {
        static const QRegularExpression headerEnd(QStringLiteral("\\.\\s|\\.\n|\\.\\z|\\n\\n|\\n"));
        QRegularExpressionMatch headerMatch = headerEnd.match(plainText);
        if (headerMatch.hasMatch()) {
            plainText = plainText.mid(headerMatch.capturedEnd()).trimmed();
        } else {
            plainText.clear();
        }
    }

    // 2. Extract first sentence as brief if doxygen extraction failed
    if (brief.isEmpty() && !plainText.isEmpty()) {
        // Extract ONLY the brief description: take first sentence (up to first period followed by space/newline, or first double newline)
        int cutoff = -1;
        static const QRegularExpression sentenceEnd(QStringLiteral("\\.\\s|\\.\n|\\.\\z|\\n\\n"));
        QRegularExpressionMatch sentenceMatch = sentenceEnd.match(plainText);
        if (sentenceMatch.hasMatch()) {
            cutoff = sentenceMatch.capturedStart() + 1; // include the period
        }
        if (cutoff > 0) {
            brief = plainText.left(cutoff).trimmed();
        } else {
            // No sentence end found — take first line
            const int newline = plainText.indexOf(QLatin1Char('\n'));
            brief = (newline > 0) ? plainText.left(newline).trimmed() : plainText;
        }
    }

    if (brief.isEmpty()) {
        brief = normalizedRaw.mid(fenceEnd).trimmed();
        brief.replace(fenceRegex, QString());
        brief = brief.trimmed();
    }

    // Limit length of brief to prevent overly large tooltips and layout warnings
    if (brief.length() > 600) {
        brief = brief.left(597) + QStringLiteral("...");
    }

    // Format output as HTML to enable automatic wrapping in QToolTip
    QStringList htmlParts;
    if (!signature.isEmpty()) {
        htmlParts.append(QStringLiteral("<b>%1</b>").arg(signature.toHtmlEscaped()));
    }
    if (!brief.isEmpty()) {
        QString briefHtml = brief.toHtmlEscaped();
        briefHtml.replace(QStringLiteral("\n"), QStringLiteral("<br/>"));
        htmlParts.append(QStringLiteral("<p>%1</p>").arg(briefHtml));
    }
    return QStringLiteral("<html><body>%1</body></html>").arg(htmlParts.join(QStringLiteral("<br/>")));
}

QString ClangdLanguageService::sanitizeInsertText(const QString& text) const {
    QString result = text;
    static const QRegularExpression placeholder(QStringLiteral("\\$\\{\\d+:([^}]*)\\}"));
    result.replace(placeholder, QStringLiteral("\\1"));
    static const QRegularExpression marker(QStringLiteral("\\$\\d+"));
    result.replace(marker, QString());
    return result.trimmed();
}

QString ClangdLanguageService::completionKindName(int kind) const {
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

bool ClangdLanguageService::completionKindUsesCallSyntax(int kind) const {
    switch (kind) {
    case 2:
    case 3:
    case 4:
        return true;
    default:
        return false;
    }
}

QString ClangdLanguageService::clangdPath() const {
    const auto selected = CodeEditorTools::configured().languageServer;
    if (!selected.isEmpty()) return QFileInfo(selected).isExecutable() ? selected : QString{};
    const QDir appDir(QCoreApplication::applicationDirPath());
#ifdef Q_OS_WIN
    const QStringList bundledCandidates = {
        appDir.filePath(QStringLiteral("clangd.exe"))
    };
#else
    const QStringList bundledCandidates = {
        appDir.filePath(QStringLiteral("clangd"))
    };
#endif
    for (const QString& candidate : bundledCandidates) {
        if (QFileInfo(candidate).isExecutable()) {
            return candidate;
        }
    }

    const QString path = QStandardPaths::findExecutable(QStringLiteral("clangd"));
    if (!path.isEmpty()) {
        return path;
    }

#ifdef Q_OS_MACOS
    const QStringList candidates = {
        QStringLiteral("/Library/Developer/CommandLineTools/usr/bin/clangd"),
        QStringLiteral("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clangd")
    };
    for (const QString& candidate : candidates) {
        if (QFileInfo(candidate).isExecutable()) {
            return candidate;
        }
    }
#endif
    return {};
}

void ClangdLanguageService::requestSemanticTokens() {
    _semanticTimer.start();
}

void ClangdLanguageService::sendPendingSemanticTokens() {
    if (!_initialized || !_documentOpen) {
        return;
    }

    QJsonObject params;
    params.insert(QStringLiteral("textDocument"), textDocumentIdentifier(_sourceUri));

    RequestContext context;
    context.kind = RequestKind::SemanticTokens;
    context.documentVersion = _documentVersion;
    sendRequest(QStringLiteral("textDocument/semanticTokens/full"), params, context);
}

bool ClangdLanguageService::mapWrapperSpan(
    int wrapperLine, int wrapperCharacter, int length, int* sourceStart) const {
    if (wrapperLine < 0 || wrapperCharacter < 0 || length < 0 || !sourceStart) {
        return false;
    }

    for (int index = 0; index < _sourceMap.size(); ++index) {
        const auto& entry = _sourceMap.at(index);
        if (!entry.isValid() || entry.wrapperLine != wrapperLine) {
            continue;
        }

        // Both endpoints use the first matching entry, even for partial mappings.
        const qint64 column = qint64(wrapperCharacter) - entry.wrapperColumnOffset;
        const qint64 endColumn = column + length;
        if (column < 0 || column < entry.sourceColumnStart
            || (entry.sourceColumnLength >= 0
                && endColumn > qint64(entry.sourceColumnStart) + entry.sourceColumnLength)) {
            return false;
        }

        const auto line = sourceLineAt(_documentSource, index);
        if (!line || endColumn > line->end - line->start) {
            return false;
        }
        *sourceStart = line->start + static_cast<int>(column);
        return true;
    }
    return false;
}

bool ClangdLanguageService::wrapperDiagnosticPositionToSourcePosition(
    const int wrapperLine,
    const int wrapperCharacter,
    int* scriptPosition) const {
    if (mapWrapperSpan(wrapperLine, wrapperCharacter, 0, scriptPosition)) {
        return true;
    }
    if (!scriptPosition || wrapperLine < 0 || _documentSource.isEmpty()) {
        return false;
    }

    int nearestScriptLine = -1;
    int nearestWrapperLine = -1;
    bool hasMappedUserLine = false;
    for (int scriptLine = 0; scriptLine < _sourceMap.size(); ++scriptLine) {
        const CodeEditorSourceMapEntry& entry = _sourceMap.at(scriptLine);
        if (!entry.isValid()) {
            continue;
        }
        hasMappedUserLine = true;
        if (entry.wrapperLine <= wrapperLine && entry.wrapperLine > nearestWrapperLine) {
            nearestWrapperLine = entry.wrapperLine;
            nearestScriptLine = scriptLine;
        }
    }

    // Clangd commonly anchors a missing closing brace on the generated
    // lambda/function boundary just after the final user line. Clamp only a
    // short generated boundary gap so unrelated wrapper diagnostics stay hidden.
    constexpr int maximumGeneratedBoundaryGap = 8;
    if (nearestScriptLine >= 0
        && wrapperLine - nearestWrapperLine <= maximumGeneratedBoundaryGap) {
        const auto line = sourceLineAt(_documentSource, nearestScriptLine);
        if (!line) {
            return false;
        }
        *scriptPosition = line->end;
        return true;
    }

    // A consumer wrapper that rejects a malformed script can emit a single
    // generated #error without a source-map entry. Surface it at the end of
    // the malformed script.
    if (!hasMappedUserLine) {
        *scriptPosition = _documentSource.size();
        return true;
    }
    return false;
}

void ClangdLanguageService::handleDiagnostics(const QJsonObject& params) {
    const QJsonValue versionValue = params.value(QStringLiteral("version"));
    if (!versionValue.isDouble() || versionValue.toInt() != _documentVersion) {
        return;
    }

    const QJsonArray diagnosticsJson = params.value(QStringLiteral("diagnostics")).toArray();
    QList<DiagnosticItem> diagnosticsList;

    for (const QJsonValue& val : diagnosticsJson) {
        const QJsonObject diag = val.toObject();
        const QJsonObject range = diag.value(QStringLiteral("range")).toObject();
        const QJsonObject start = range.value(QStringLiteral("start")).toObject();
        const QJsonObject end = range.value(QStringLiteral("end")).toObject();

        int startLine = start.value(QStringLiteral("line")).toInt();
        int startChar = start.value(QStringLiteral("character")).toInt();
        int endLine = end.value(QStringLiteral("line")).toInt();
        int endChar = end.value(QStringLiteral("character")).toInt();

        int scriptStartPos = 0;
        int scriptEndPos = 0;

        bool startMapped = wrapperDiagnosticPositionToSourcePosition(
            startLine, startChar, &scriptStartPos);
        bool endMapped = wrapperDiagnosticPositionToSourcePosition(
            endLine, endChar, &scriptEndPos);
        if (startMapped != endMapped) {
            if (startMapped) {
                scriptEndPos = scriptStartPos;
                endMapped = true;
            } else {
                scriptStartPos = scriptEndPos;
                startMapped = true;
            }
        }

        if (startMapped && endMapped) {
            if (scriptEndPos > _documentSource.length()) {
                scriptEndPos = _documentSource.length();
            }
            if (scriptStartPos < 0) {
                scriptStartPos = 0;
            }
            if (scriptEndPos < scriptStartPos) {
                scriptEndPos = scriptStartPos;
            }

            DiagnosticItem item;
            item.startPos = scriptStartPos;
            item.endPos = scriptEndPos;
            item.message = diag.value(QStringLiteral("message")).toString();
            item.severity = diag.value(QStringLiteral("severity")).toInt();
            diagnosticsList.append(item);
        }
    }
    emit diagnosticsReady(diagnosticsList);
}
