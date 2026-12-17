#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

/**
 * @brief Optional language-service backend for completion, hover, diagnostics, and tokens.
 * @note Consumers implement this interface. The editor never owns a compiler or generated wrapper.
 * @warning All requests and signals are GUI-thread contracts unless a consumer documents otherwise.
 */
class CodeEditorLanguageService : public QObject {
    Q_OBJECT

public:
    struct DiagnosticItem {
        int startPos = 0;
        int endPos = 0;
        QString message;
        int severity = 1; // 1: Error, 2: Warning
    };

    struct SemanticToken {
        int startPos = 0;
        int endPos = 0;
        QString tokenType;
    };

    explicit CodeEditorLanguageService(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    ~CodeEditorLanguageService() override = default;

    /**
     * @brief Replaces the current editor buffer used for language analysis.
     * @param documentText Source text supplied by the consumer.
     */
    virtual void setDocumentText(const QString& documentText) = 0;

    virtual void requestCompletion(int documentCursorPosition, const QString& prefix, bool inParentheses) = 0;
    virtual void requestCompletionImmediate(int documentCursorPosition, const QString& prefix, bool inParentheses) = 0;
    virtual void requestSignatureHelp(int documentCursorPosition) = 0;
    virtual void requestHover(int documentCursorPosition) = 0;
    virtual void requestSemanticTokens() = 0;

    /** @brief True after the backend is ready to answer analysis requests. */
    virtual bool isInitialized() const { return false; }

signals:
    void completionsReady(int documentCursorPosition, const QString& prefix, const QStringList& completions);
    void signatureHelpReady(int documentCursorPosition, const QString& label, int activeParameter, const QStringList& parameterLabels);
    void hoverReady(int documentCursorPosition, const QString& text);
    void diagnosticsReady(const QList<CodeEditorLanguageService::DiagnosticItem>& diagnostics);
    void semanticTokensReady(const QList<CodeEditorLanguageService::SemanticToken>& tokens);
    void documentAnalysisInvalidated();
};
