#pragma once

#include "builder/contracts/diagnostic.hpp"
#include "builder/engine/tokenizer.hpp"

#include <QColor>
#include <QPointer>
#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class CodePalette;

// Viewport-agnostic lexical projection: QSyntaxHighlighter drives which
// blocks are (re)formatted; the native core classifies each presented line.
// Colors come from CodePalette. Semantic tokens replace the lexical formats;
// diagnostics only add a wave underline in their severity color, so the text
// keeps its syntax colors. Only changed blocks are rehighlighted.
class CodeHighlighter final : public QSyntaxHighlighter {
    Q_OBJECT
public:
    struct DiagnosticRange {
        int start = 0;
        int end = 0;
        builder::contracts::Severity severity = builder::contracts::Severity::Error;
    };
    struct SemanticTokenRange {
        int start = 0;
        int end = 0;
        std::string type;
    };

    explicit CodeHighlighter(QTextDocument* document);
    void setPalette(CodePalette* palette);
    void setKindColor(builder::engine::TokenKind kind, const QColor& color, bool bold = false);
    void setDialect(std::shared_ptr<const builder::engine::EditingDialect> dialect);
    // Replaces diagnostic ranges (UTF-16 document offsets); only blocks whose
    // ranges changed (old or new) are rehighlighted.
    void setDiagnostics(std::vector<DiagnosticRange> ranges);
    void clearDiagnostics() { setDiagnostics({}); }
    // Replaces semantic tokens (UTF-16 document offsets, sorted by start).
    void setSemanticTokens(std::vector<SemanticTokenRange> tokens);
    void clearSemanticTokens() { setSemanticTokens({}); }
    qint64 highlightedBlocks() const { return highlightedBlocks_; }

protected:
    void highlightBlock(const QString& text) override;

private:
    void rebuildFormats();
    void underlineDiagnostics(int blockStart, int blockEnd);
    void rehighlightBlocksForRanges(const std::vector<std::pair<int, int>>& ranges);

    QPointer<CodePalette> palette_;
    std::array<QTextCharFormat, static_cast<size_t>(builder::engine::TokenKind::NamespaceType) + 1>
        formats_;
    std::array<QTextCharFormat, 32> markerFormats_;
    QTextCharFormat directiveFormat_;
    // Wave-underline colors indexed by contracts::Severity.
    std::array<QColor, 4> diagnosticColors_;
    QTextCharFormat semanticClassFormat_;
    QTextCharFormat semanticFunctionFormat_;
    QTextCharFormat semanticEmphasizedFormat_;
    QTextCharFormat semanticEnumFormat_;
    std::vector<QRegularExpression> directivePatterns_;
    std::shared_ptr<const builder::engine::EditingDialect> dialect_;
    builder::engine::EditingDialect emptyDialect_;
    std::vector<builder::engine::TokenSpan> spans_;
    std::vector<DiagnosticRange> diagnostics_;
    std::vector<SemanticTokenRange> semanticTokens_;
    QByteArray utf8_;
    qint64 highlightedBlocks_ = 0;
};
