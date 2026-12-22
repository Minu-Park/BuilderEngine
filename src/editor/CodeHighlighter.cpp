#include "CodeHighlighter.h"

#include "CodePalette.h"

#include <QSet>
#include <QTextBlock>
#include <QTextDocument>

#include <algorithm>

using builder::engine::TokenKind;

namespace {

QTextCharFormat coloredFormat(const QColor& color, bool bold) {
    QTextCharFormat format;
    format.setForeground(color);
    if (bold) {
        format.setFontWeight(QFont::Bold);
    }
    return format;
}

bool usable(const QTextCharFormat& format) {
    return format.foreground().style() != Qt::NoBrush;
}

} // namespace

CodeHighlighter::CodeHighlighter(QTextDocument* document) : QSyntaxHighlighter(document) {
    // No hard-coded colors: formats stay empty until a palette is installed
    // (the bridge always installs its CodePalette).
}

void CodeHighlighter::setPalette(CodePalette* palette) {
    if (palette_ == palette) {
        rebuildFormats();
        return;
    }
    if (palette_) {
        disconnect(palette_, nullptr, this, nullptr);
    }
    palette_ = palette;
    if (palette_) {
        connect(palette_, &CodePalette::paletteChanged, this, [this] {
            rebuildFormats();
            rehighlight();
        });
    }
    rebuildFormats();
    rehighlight();
}

void CodeHighlighter::rebuildFormats() {
    if (!palette_) {
        return;
    }
    CodePalette& palette = *palette_;
    formats_[static_cast<size_t>(TokenKind::Keyword)] = coloredFormat(palette.keyword(), true);
    formats_[static_cast<size_t>(TokenKind::Number)] = coloredFormat(palette.number(), false);
    formats_[static_cast<size_t>(TokenKind::String)] = coloredFormat(palette.string(), false);
    formats_[static_cast<size_t>(TokenKind::Comment)] = coloredFormat(palette.comment(), false);
    formats_[static_cast<size_t>(TokenKind::BlockMarker)] = coloredFormat(palette.markerAccent(0), true);
    formats_[static_cast<size_t>(TokenKind::Preprocessor)] = coloredFormat(palette.preprocessor(), true);
    formats_[static_cast<size_t>(TokenKind::FunctionCall)] = coloredFormat(palette.functionCall(), true);
    formats_[static_cast<size_t>(TokenKind::EmphasizedCall)] = coloredFormat(palette.emphasizedCall(), true);
    formats_[static_cast<size_t>(TokenKind::NamespaceType)] = coloredFormat(palette.namespaceType(), true);
    for (size_t i = 0; i < markerFormats_.size(); ++i) {
        markerFormats_[i] = coloredFormat(palette.markerAccent(static_cast<int>(i)), true);
    }
    directiveFormat_ = coloredFormat(palette.comment(), true);
    diagnosticColors_ = {palette.errorUnderline(), palette.warningUnderline(),
                         palette.noteUnderline(), palette.noteUnderline()};
    semanticClassFormat_ = coloredFormat(palette.semanticClass(), true);
    semanticFunctionFormat_ = coloredFormat(palette.semanticFunction(), true);
    semanticEmphasizedFormat_ = coloredFormat(palette.emphasizedCall(), true);
    semanticEnumFormat_ = coloredFormat(palette.semanticEnumConstant(), true);
}

void CodeHighlighter::setKindColor(TokenKind kind, const QColor& color, bool bold) {
    QTextCharFormat format = coloredFormat(color, bold);
    formats_[static_cast<size_t>(kind)] = format;
    if (kind == TokenKind::BlockMarker) {
        markerFormats_[0] = format;
    }
}

void CodeHighlighter::setDialect(std::shared_ptr<const builder::engine::EditingDialect> dialect) {
    dialect_ = std::move(dialect);
    directivePatterns_.clear();
    const builder::engine::EditingDialect& active = dialect_ ? *dialect_ : emptyDialect_;
    for (const auto& directive : active.commentDirectives) {
        const QString pattern = !directive.highlightPattern.empty()
            ? QString::fromStdString(directive.highlightPattern)
            : QRegularExpression::escape(QString::fromStdString(directive.token));
        if (pattern.isEmpty()) {
            continue;
        }
        const QRegularExpression expression(pattern);
        if (expression.isValid()) {
            directivePatterns_.push_back(expression);
        }
    }
    rehighlight();
}

void CodeHighlighter::rehighlightBlocksForRanges(const std::vector<std::pair<int, int>>& ranges) {
    QTextDocument* document = this->document();
    if (!document) {
        return;
    }
    QSet<int> blocks;
    for (const auto& [start, end] : ranges) {
        const int first = document->findBlock(std::max(0, start)).blockNumber();
        const int last = document->findBlock(std::max(start, end)).blockNumber();
        for (int number = first; number <= last; ++number) {
            blocks.insert(number);
        }
    }
    QList<int> ordered(blocks.begin(), blocks.end());
    std::sort(ordered.begin(), ordered.end());
    for (int number : ordered) {
        const QTextBlock block = document->findBlockByNumber(number);
        if (block.isValid()) {
            rehighlightBlock(block);
        }
    }
}

void CodeHighlighter::setDiagnostics(std::vector<DiagnosticRange> ranges) {
    std::vector<std::pair<int, int>> changed;
    changed.reserve(diagnostics_.size() + ranges.size());
    for (const DiagnosticRange& range : diagnostics_) {
        changed.emplace_back(range.start, range.end);
    }
    for (const DiagnosticRange& range : ranges) {
        changed.emplace_back(range.start, range.end);
    }
    std::sort(ranges.begin(), ranges.end(),
              [](const DiagnosticRange& a, const DiagnosticRange& b) { return a.start < b.start; });
    diagnostics_ = std::move(ranges);
    rehighlightBlocksForRanges(changed);
}

void CodeHighlighter::setSemanticTokens(std::vector<SemanticTokenRange> tokens) {
    std::vector<std::pair<int, int>> changed;
    changed.reserve(semanticTokens_.size() + tokens.size());
    for (const SemanticTokenRange& token : semanticTokens_) {
        changed.emplace_back(token.start, token.end);
    }
    for (const SemanticTokenRange& token : tokens) {
        changed.emplace_back(token.start, token.end);
    }
    std::sort(tokens.begin(), tokens.end(),
              [](const SemanticTokenRange& a, const SemanticTokenRange& b) { return a.start < b.start; });
    semanticTokens_ = std::move(tokens);
    rehighlightBlocksForRanges(changed);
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
        if (usable(format)) {
            setFormat(static_cast<int>(span.startUtf16), static_cast<int>(span.lengthUtf16), format);
        }
    }

    // Comment directives: bold in the comment color (legacy rule).
    if (usable(directiveFormat_)) {
        for (const QRegularExpression& pattern : directivePatterns_) {
            auto it = pattern.globalMatch(text);
            while (it.hasNext()) {
                const QRegularExpressionMatch match = it.next();
                if (match.capturedLength() > 0) {
                    setFormat(match.capturedStart(), match.capturedLength(), directiveFormat_);
                }
            }
        }
    }

    const int blockStart = currentBlock().position();
    const int blockEnd = blockStart + static_cast<int>(text.size());

    // Semantic-token overlay (legacy CppHighlighter rules): only the listed
    // types override the lexical highlighting; variables stay as lexed.
    if (!semanticTokens_.empty()) {
        auto it = std::lower_bound(
            semanticTokens_.begin(), semanticTokens_.end(), blockStart,
            [](const SemanticTokenRange& token, int value) { return token.end <= value; });
        for (; it != semanticTokens_.end() && it->start < blockEnd; ++it) {
            const int relStart = std::max(0, it->start - blockStart);
            const int relEnd = std::min(static_cast<int>(text.size()), it->end - blockStart);
            const int length = relEnd - relStart;
            if (length <= 0) {
                continue;
            }
            const QTextCharFormat* format = nullptr;
            const std::string& type = it->type;
            if (type == "class" || type == "type" || type == "struct" || type == "typeParameter"
                || type == "namespace" || type == "enum") {
                format = &semanticClassFormat_;
            } else if (type == "function" || type == "method") {
                const QString tokenText = text.mid(relStart, length);
                format = dialect.isEmphasizedCall(tokenText.toStdString()) ? &semanticEmphasizedFormat_
                                                                            : &semanticFunctionFormat_;
            } else if (type == "enumConstant" || type == "macro") {
                format = &semanticEnumFormat_;
            }
            if (format != nullptr && usable(*format)) {
                setFormat(relStart, length, *format);
            }
        }
    }

    underlineDiagnostics(blockStart, blockEnd);

    setCurrentBlockState(ends ? 1 : 0);
}

void CodeHighlighter::underlineDiagnostics(int blockStart, int blockEnd) {
    // Least severe first, so the most severe one wins where ranges overlap.
    for (size_t severity = diagnosticColors_.size(); severity-- > 0;) {
        const QColor& color = diagnosticColors_[severity];
        if (!color.isValid()) {
            continue;
        }
        for (const DiagnosticRange& range : diagnostics_) {
            if (range.start >= blockEnd) {
                break;
            }
            if (static_cast<size_t>(range.severity) != severity) {
                continue;
            }
            const int end = std::min(blockEnd, range.end) - blockStart;
            int runStart = std::max(0, range.start - blockStart);
            while (runStart < end) {
                QTextCharFormat runFormat = format(runStart);
                int runEnd = runStart + 1;
                while (runEnd < end && format(runEnd) == runFormat) {
                    ++runEnd;
                }
                runFormat.setUnderlineStyle(QTextCharFormat::WaveUnderline);
                runFormat.setUnderlineColor(color);
                setFormat(runStart, runEnd - runStart, runFormat);
                runStart = runEnd;
            }
        }
    }
}
