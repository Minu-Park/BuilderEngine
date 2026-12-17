#pragma once

#include "builder/engine/tokenizer.hpp"

#include <QSyntaxHighlighter>
#include <QTextCharFormat>

#include <array>
#include <vector>

// Viewport-agnostic lexical projection: QSyntaxHighlighter drives which blocks
// are (re)formatted; the native core classifies each presented line.
class CodeHighlighter final : public QSyntaxHighlighter {
public:
    explicit CodeHighlighter(QTextDocument* document);
    void setKindColor(builder::engine::TokenKind kind, const QColor& color, bool bold = false);
    qint64 highlightedBlocks() const { return highlightedBlocks_; }

protected:
    void highlightBlock(const QString& text) override;

private:
    std::array<QTextCharFormat, 9> formats_;
    std::vector<builder::engine::TokenSpan> spans_;
    QByteArray utf8_;
    qint64 highlightedBlocks_ = 0;
};
