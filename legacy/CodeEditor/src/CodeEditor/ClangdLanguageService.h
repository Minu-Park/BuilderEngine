#pragma once

#include "CodeEditor/LanguageService.h"

#include <functional>
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QTimer>
#include <QVector>

/**
 * @brief Maps one generated analysis-document line back to editor buffer text.
 */
struct CodeEditorSourceMapEntry {
    int wrapperLine = -1;
    int wrapperColumnOffset = -1;
    int sourceColumnStart = 0;
    int sourceColumnLength = -1;

    bool isValid() const { return wrapperLine >= 0; }
};

/**
 * @brief clangd LSP client that analyzes a consumer-provided C++ document.
 * @note The consumer supplies generated analysis text and a source map. This
 *       class owns the clangd process and compile_flags.txt.
 */
class ClangdLanguageService : public CodeEditorLanguageService {
    Q_OBJECT

public:
    using DiagnosticItem = CodeEditorLanguageService::DiagnosticItem;
    using SemanticToken = CodeEditorLanguageService::SemanticToken;

    /**
     * @brief Builds the analysis document clangd should parse from the editor buffer.
     * @param documentSource Current editor text.
     * @param documentText Destination for generated analysis C++.
     * @param sourceMap Destination for editor-to-document mapping.
     * @return False to keep the previous analysis document.
     */
    using DocumentBuilder = std::function<bool(const QString& documentSource,
                                               QString* documentText,
                                               QVector<CodeEditorSourceMapEntry>* sourceMap)>;

    /**
     * @brief Filters completion insert text before it is exposed to the editor.
     * @param filter Empty accepts every completion; otherwise true keeps a value.
     */
    using CompletionFilter = std::function<bool(const QString& completionText)>;

    explicit ClangdLanguageService(QObject* parent = nullptr);
    ~ClangdLanguageService() override;

    /**
     * @brief Installs the consumer document builder used before clangd sync.
     * @param builder Called on each editor-buffer change. Empty keeps the buffer as the document.
     */
    void setDocumentBuilder(DocumentBuilder builder);

    /**
     * @brief Installs an optional completion filter owned by the consumer.
     * @param filter Predicate applied after clangd sanitizes insert text.
     */
    void setCompletionFilter(CompletionFilter filter);

    /**
     * @brief Starts or restarts clangd against a scratch directory.
     * @param extraIncludeDirs Additional -I paths beyond the library registry.
     * @param scratchDir Working directory for compile_flags.txt and the analysis file.
     */
    void configure(const QStringList& extraIncludeDirs, const QString& scratchDir);

    void setDocumentText(const QString& documentText) override;
    void requestCompletion(int documentCursorPosition, const QString& prefix, bool inParentheses) override;
    void requestCompletionImmediate(int documentCursorPosition, const QString& prefix, bool inParentheses) override;
    void requestSignatureHelp(int documentCursorPosition) override;
    void requestHover(int documentCursorPosition) override;
    void requestSemanticTokens() override;

    QString currentStatus() const;
    bool isInitialized() const override { return _initialized; }
    /**
     * @brief Rebuilds and resynchronizes the current analysis document.
     * @note Consumers call this after changing state captured by DocumentBuilder.
     */
    void refreshDocument();

signals:
    void serviceUnavailable(const QString& reason);
    void statusChanged(const QString& status);

private slots:
    void handleStarted();
    void handleReadyRead();
    void handleError(QProcess::ProcessError error);
    void sendPendingSemanticTokens();

private:
    enum class RequestKind {
        Completion,
        SignatureHelp,
        Hover,
        SemanticTokens
    };

    struct RequestContext {
        RequestKind kind;
        int documentVersion = 0;
        int documentCursorPosition = 0;
        QString prefix;
        bool inParentheses = false;
    };

    void start();
    void invalidateDocumentAnalysis();
    void rebuildDocument();
    void sendInitialize();
    void sendInitialized();
    void sendDidOpen();
    void sendDidChange();
    void sendRequest(const QString& method, const QJsonObject& params, const RequestContext& context);
    void sendNotification(const QString& method, const QJsonObject& params);
    void writeMessage(const QJsonObject& message);
    void processMessage(const QJsonObject& message);
    bool sourcePositionToWrapperPosition(int documentCursorPosition, int* line, int* character) const;
    /** @brief Maps a single-line UTF-16 span to its source start. Zero length maps a point. */
    bool mapWrapperSpan(int wrapperLine, int wrapperCharacter, int length, int* sourceStart) const;
    bool wrapperDiagnosticPositionToSourcePosition(int wrapperLine, int wrapperCharacter, int* documentPosition) const;
    void handleDiagnostics(const QJsonObject& params);
    QStringList parseCompletions(const QJsonValue& result, bool inParentheses) const;

    struct SignatureInfo {
        QString label;
        int activeParameter = 0;
        QStringList parameterLabels;
    };

    SignatureInfo parseSignatureHelp(const QJsonValue& result) const;
    QString parseHover(const QJsonValue& result) const;
    QString sanitizeInsertText(const QString& text) const;
    QString completionKindName(int kind) const;
    bool completionKindUsesCallSyntax(int kind) const;
    /**
     * @brief Resolves clangd from packaged, direct-build, or platform toolchain locations.
     * @return Executable path, or an empty string when clangd is unavailable.
     */
    QString clangdPath() const;
    QStringList analysisIncludeDirs() const;

    DocumentBuilder _documentBuilder;
    QStringList _extraIncludeDirs;
    QString _scratchDir;
    QString _sourcePath;
    QString _sourceUri;
    QString _documentSource;
    QString _documentText;
    QVector<CodeEditorSourceMapEntry> _sourceMap;
    int _documentVersion = 0;
    CompletionFilter _completionFilter;

    QProcess* _process = nullptr;
    QByteArray _readBuffer;
    bool _configured = false;
    bool _started = false;
    bool _initialized = false;
    bool _documentOpen = false;
    QString _status = QStringLiteral("Offline");
    int _nextRequestId = 1;
    // At most one active request per kind, keyed by its JSON-RPC id.
    QHash<int, RequestContext> _requests;

    QTimer _semanticTimer;
    QStringList _clangdTokenTypes;
};
