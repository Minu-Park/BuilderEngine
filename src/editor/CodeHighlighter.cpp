#include "CodeHighlighter.h"

using builder::engine::TokenKind;

CodeHighlighter::CodeHighlighter(QTextDocument* document) : QSyntaxHighlighter(document) {
    // Spike defaults; the view replaces them with Builder.Editor roles derived
    // from Ui.Theme base roles.
    setKindColor(TokenKind::Keyword, QColor(0x1f, 0x4e, 0xa8), true);
    setKindColor(TokenKind::Number, QColor(0x8a, 0x4b, 0x08));
    setKindColor(TokenKind::String, QColor(0x2e, 0x7d, 0x32));
    setKindColor(TokenKind::Comment, QColor(0x75, 0x75, 0x75));
    setKindColor(TokenKind::BlockMarker, QColor(0x6a, 0x1b, 0x9a), true);
    setKindColor(TokenKind::Preprocessor, QColor(0x55, 0x6b, 0x2f));
    setKindColor(TokenKind::FunctionCall, QColor(0x00, 0x60, 0x64));
    setKindColor(TokenKind::EmphasizedCall, QColor(0xe5, 0x00, 0x7d), true);
    setKindColor(TokenKind::NamespaceType, QColor(0x4a, 0x14, 0x8c));
    markerFormats_[0] = formats_[static_cast<size_t>(TokenKind::BlockMarker)];
    QTextCharFormat releaseFormat;
    releaseFormat.setForeground(QColor(0xad, 0x14, 0x57));
    releaseFormat.setFontWeight(QFont::Bold);
    markerFormats_[1] = releaseFormat;
}

void CodeHighlighter::setKindColor(TokenKind kind, const QColor& color, bool bold) {
    QTextCharFormat format;
    format.setForeground(color);
    if (bold) {
        format.setFontWeight(QFont::Bold);
    }
    formats_[static_cast<size_t>(kind)] = format;
    if (kind == TokenKind::BlockMarker) {
        markerFormats_[0] = format;
    }
}

void CodeHighlighter::setDialect(std::shared_ptr<const builder::engine::EditingDialect> dialect) {
    dialect_ = std::move(dialect);
    rehighlight();
}

void CodeHighlighter::highlightBlock(const QString& text) {
    ++highlightedBlocks_;
    utf8_ = text.toUtf8();
    spans_.clear();
    const bool starts = previousBlockState() == 1;
    const builder::engine::EditingDialect& dialect = dialect_ ? *dialect_ : emptyDialect_;
    const bool ends = builder::engine::tokenizeLineText(
        std::string_view(utf8_.constData(), static_cast<size_t>(utf8_.size())), starts, dialect, spans_);
    for (const auto& span : spans_) {
        const QTextCharFormat& format =
            span.kind == TokenKind::BlockMarker
                ? markerFormats_[span.markerIndex < markerFormats_.size() ? span.markerIndex : 0]
                : formats_[static_cast<size_t>(span.kind)];
        setFormat(static_cast<int>(span.startUtf16), static_cast<int>(span.lengthUtf16), format);
    }
    setCurrentBlockState(ends ? 1 : 0);
}
