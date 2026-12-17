#pragma once

#include "builder/engine/tokenizer.hpp"

#include <QSyntaxHighlighter>
#include <QTextCharFormat>

#include <array>
#include <memory>
#include <vector>

// Viewport-agnostic lexical projection: QSyntaxHighlighter drives which blocks
// are (re)formatted; the native core classifies each presented line.
class CodeHighlighter final : public QSyntaxHighlighter {
public:
    explicit CodeHighlighter(QTextDocument* document);
    void setKindColor(builder::engine::TokenKind kind, const QColor& color, bool bold = false);
    void setDialect(std::shared_ptr<const builder::engine::EditingDialect> dialect);
    qint64 highlightedBlocks() const { return highlightedBlocks_; }

protected:
    void highlightBlock(const QString& text) override;

private:
    std::array<QTextCharFormat, static_cast<size_t>(builder::engine::TokenKind::NamespaceType) + 1>
        formats_;
    // BlockMarker formats by marker index (0 and 1 keep the legacy colors).
    std::array<QTextCharFormat, 2> markerFormats_;
    std::shared_ptr<const builder::engine::EditingDialect> dialect_;
    builder::engine::EditingDialect emptyDialect_;
    std::vector<builder::engine::TokenSpan> spans_;
    QByteArray utf8_;
    qint64 highlightedBlocks_ = 0;
};
