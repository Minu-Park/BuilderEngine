#pragma once

#include "CodeEditor/LanguageService.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>
#include <vector>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QApplication>
#include <QColor>
#include <QCompleter>
#include <QElapsedTimer>
#include <QFile>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QHelpEvent>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QSyntaxHighlighter>
#include <QSet>
#include <QStringList>
#include <QStringListModel>
#include <QStringView>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextStream>
#include <QTimer>
#include <QToolTip>
#include <QWidget>
#include <QSortFilterProxyModel>
#include <QPoint>
#include <QtMath>

class QLabel;
class QCompleter;
class QTimer;

namespace QCodeEditorDetail {
inline int leadingWhitespaceLength(const QString& text) {
    int length = 0;
    while (length < text.size()) {
        const QChar character = text.at(length);
        if (character != QLatin1Char(' ') && character != QLatin1Char('\t')) {
            break;
        }
        ++length;
    }
    return length;
}

inline QString completionInsertTextFromDisplay(const QString& completion) {
    QString insertText = completion;
    const int kindStart = insertText.indexOf(QLatin1Char('\t'));
    if (kindStart >= 0) {
        insertText.truncate(kindStart);
    }
    return insertText;
}

inline QString completionKindFromDisplay(const QString& completion) {
    const QStringList parts = completion.split(QLatin1Char('\t'));
    return parts.size() >= 3 ? parts.at(2) : QString();
}

inline int completionPriority(const QString& kind) {
    if (kind == QLatin1String("Function")
        || kind == QLatin1String("Method")
        || kind == QLatin1String("Constructor")) {
        return 0;
    }
    if (kind == QLatin1String("Constant")
        || kind == QLatin1String("Enum")
        || kind == QLatin1String("EnumConstant")) {
        return 1;
    }
    if (kind == QLatin1String("Class")
        || kind == QLatin1String("Struct")
        || kind == QLatin1String("Type")
        || kind == QLatin1String("Field")
        || kind == QLatin1String("Property")) {
        return 2;
    }
    if (kind == QLatin1String("Variable")) {
        return 3;
    }
    if (kind == QLatin1String("Keyword")) {
        return 4;
    }
    return 3;
}

inline void sortCompletionsSemantically(QStringList* completions) {
    if (!completions) {
        return;
    }
    std::sort(completions->begin(), completions->end(), [](const QString& left, const QString& right) {
        const int leftPriority = completionPriority(completionKindFromDisplay(left));
        const int rightPriority = completionPriority(completionKindFromDisplay(right));
        if (leftPriority != rightPriority) {
            return leftPriority < rightPriority;
        }
        return QString::compare(completionInsertTextFromDisplay(left),
                                completionInsertTextFromDisplay(right),
                                Qt::CaseInsensitive) < 0;
    });
}

/**
 * @brief Returns the module-owned C++ keyword completion rows.
 * @note Consumer dialect keywords belong in the consumer completion catalog.
 */
inline QStringList defaultCompletionWords() {
    QStringList words;

    const QStringList keywords = {
        QStringLiteral("auto"), QStringLiteral("bool"), QStringLiteral("break"), QStringLiteral("case"),
        QStringLiteral("catch"), QStringLiteral("char"), QStringLiteral("class"), QStringLiteral("const"),
        QStringLiteral("constexpr"), QStringLiteral("continue"), QStringLiteral("default"),
        QStringLiteral("delete"), QStringLiteral("do"), QStringLiteral("double"), QStringLiteral("else"),
        QStringLiteral("enum"), QStringLiteral("explicit"), QStringLiteral("extern"), QStringLiteral("false"),
        QStringLiteral("float"), QStringLiteral("for"), QStringLiteral("if"), QStringLiteral("inline"),
        QStringLiteral("int"), QStringLiteral("long"), QStringLiteral("namespace"), QStringLiteral("new"),
        QStringLiteral("noexcept"), QStringLiteral("nullptr"), QStringLiteral("private"),
        QStringLiteral("protected"), QStringLiteral("public"), QStringLiteral("return"),
        QStringLiteral("short"), QStringLiteral("signed"), QStringLiteral("sizeof"), QStringLiteral("static"),
        QStringLiteral("struct"), QStringLiteral("switch"), QStringLiteral("template"), QStringLiteral("this"),
        QStringLiteral("throw"), QStringLiteral("true"), QStringLiteral("try"), QStringLiteral("typedef"),
        QStringLiteral("typename"), QStringLiteral("union"), QStringLiteral("unsigned"), QStringLiteral("using"),
        QStringLiteral("virtual"), QStringLiteral("void"), QStringLiteral("volatile"), QStringLiteral("while")
    };
    for (const QString& keyword : keywords) {
        words << keyword + QStringLiteral("\tC++ keyword\tKeyword");
    }

    words.removeDuplicates();
    sortCompletionsSemantically(&words);
    return words;
}

class HangingIndentPlainTextDocumentLayout final : public QPlainTextDocumentLayout {
public:
    explicit HangingIndentPlainTextDocumentLayout(QTextDocument* document)
        : QPlainTextDocumentLayout(document) {
    }

protected:
    void documentChanged(int from, int charsRemoved, int charsAdded) override {
        QPlainTextDocumentLayout::documentChanged(from, charsRemoved, charsAdded);
        if (_reflowing || !document() || document()->characterCount() <= 0) {
            return;
        }

        const int lastDocumentPosition = qMax(0, document()->characterCount() - 1);
        const int firstPosition = qBound(0, from, lastDocumentPosition);
        const int lastPosition = qBound(
            firstPosition,
            from + qMax(charsAdded, 1),
            lastDocumentPosition);
        QTextBlock firstBlock = document()->findBlock(firstPosition);
        QTextBlock lastBlock = document()->findBlock(lastPosition);
        if (!firstBlock.isValid()) {
            return;
        }
        if (!lastBlock.isValid()) {
            lastBlock = document()->lastBlock();
        } else if (lastBlock.next().isValid()) {
            lastBlock = lastBlock.next();
        }

        _reflowing = true;
        const int baseDocumentLineCount = document()->lineCount();
        bool layoutChanged = false;
        for (QTextBlock block = firstBlock; block.isValid(); block = block.next()) {
            layoutChanged = reflowBlock(block) || layoutChanged;
            if (block == lastBlock) {
                break;
            }
        }
        _reflowing = false;

        if (document()->lineCount() != baseDocumentLineCount) {
            Q_EMIT documentSizeChanged(documentSize());
        }
        if (layoutChanged) {
            requestUpdate();
        }
    }

private:
    bool reflowBlock(QTextBlock block) {
        if (!block.isValid() || !block.isVisible()) {
            return false;
        }

        ensureBlockLayout(block);
        QTextLayout* layout = block.layout();
        if (!layout || layout->lineCount() <= 1) {
            return false;
        }

        const int whitespaceLength = leadingWhitespaceLength(block.text());
        if (whitespaceLength <= 0) {
            return false;
        }

        const QTextLine baseLine = layout->lineAt(0);
        const qreal baseX = baseLine.x();
        const qreal availableWidth = baseLine.width();
        const int indentationCursor = qMin(whitespaceLength, baseLine.textLength());
        qreal continuationIndent = baseLine.cursorToX(indentationCursor) - baseX;
        const QTextOption textOption = layout->textOption();
        const qreal minimumContinuationWidth = qMax<qreal>(1.0, textOption.tabStopDistance());
        continuationIndent = qBound(
            0.0,
            continuationIndent,
            qMax<qreal>(0.0, availableWidth - minimumContinuationWidth));
        if (continuationIndent <= 0.0) {
            return false;
        }

        layout->clearLayout();
        layout->setTextOption(textOption);
        layout->beginLayout();
        qreal height = 0.0;
        int visualLineIndex = 0;
        while (true) {
            QTextLine line = layout->createLine();
            if (!line.isValid()) {
                break;
            }

            line.setLeadingIncluded(true);
            const qreal lineIndent = visualLineIndex == 0 ? 0.0 : continuationIndent;
            line.setLineWidth(qMax<qreal>(1.0, availableWidth - lineIndent));
            line.setPosition(QPointF(baseX + lineIndent, height));
            height += line.height();
            if (line.leading() < 0.0) {
                height += qCeil(line.leading());
            }
            ++visualLineIndex;
        }
        layout->endLayout();
        block.setLineCount(block.isVisible() ? layout->lineCount() : 0);
        return true;
    }

    bool _reflowing = false;
};
} // namespace QCodeEditorDetail

/**
 * @brief One consumer-defined block marker pair, for example `@begin` / `@end`.
 * @note Markers are standalone, case-sensitive lines. Return after an opener
 *       inserts its closer when no closer follows it yet.
 */
struct CodeEditorBlockMarker {
    QString opener;
    QString closer;
    /** Marker text and completion-row color. */
    QColor markerColor;
    /** Line background for the marker lines and every line between them. */
    QColor background;
};

/**
 * @brief One consumer directive that belongs in a trailing line comment, for example `@note`.
 * @note Typed outside a comment, the directive moves into a trailing `//`
 *       comment, and a missing `;` before it is inserted.
 */
struct CodeEditorCommentDirective {
    /** Directive token that starts the directive. */
    QString token;
    /** Regular expression shown bold in the comment color; the escaped token when empty. */
    QString highlightPattern;
    /** Argument form such as `@note-range(`; when present, the cursor lands inside its parentheses. */
    QString argumentPrefix;
    /** Text that Tab inserts right after `token` is completed, for example `-range()`. */
    QString tabExpansion;
    /** Cursor move after the Tab expansion; negative moves left, so -1 lands inside `()`. */
    int tabExpansionCursorOffset = 0;
};

/**
 * @brief Consumer script dialect layered on the editor's C++ support.
 *
 * The editor core knows only C++. A consumer injects its own dialect: block
 * markers, emphasized entry calls, and comment directives. Completion rows for
 * dialect keywords belong in the consumer's completion catalog, and hover text
 * in its help provider.
 */
struct CodeEditorDialect {
    QList<CodeEditorBlockMarker> blockMarkers;
    /** Call names emphasized as the consumer's primary API. */
    QStringList emphasizedCalls;
    /** Color for emphasized calls; calls stay unemphasized when invalid. */
    QColor emphasizedCallColor;
    QList<CodeEditorCommentDirective> commentDirectives;

    /**
     * @brief Returns the closer paired with a standalone opener.
     * @param opener Trimmed line text.
     * @return The matching closer, or an empty string when the line opens no block.
     */
    [[nodiscard]] QString closerForOpener(const QString& opener) const {
        for (const CodeEditorBlockMarker& marker : blockMarkers) {
            if (marker.opener == opener) {
                return marker.closer;
            }
        }
        return {};
    }

    /**
     * @brief Returns the marker whose opener or closer equals a token.
     * @param token Trimmed line text or completion symbol.
     * @return The owning marker, or nullptr.
     */
    [[nodiscard]] const CodeEditorBlockMarker* markerFor(const QString& token) const {
        for (const CodeEditorBlockMarker& marker : blockMarkers) {
            if (marker.opener == token || marker.closer == token) {
                return &marker;
            }
        }
        return nullptr;
    }

    /**
     * @brief Reports whether a call name is emphasized.
     * @param name Call name without parentheses.
     * @return True when the name is listed and an emphasis color is set.
     */
    [[nodiscard]] bool emphasizes(const QString& name) const {
        return emphasizedCallColor.isValid() && emphasizedCalls.contains(name);
    }
};

class CppHighlighter : public QSyntaxHighlighter {
public:
    explicit CppHighlighter(QTextDocument* parent = nullptr) : QSyntaxHighlighter(parent) {
        rebuildRules();
    }

    /**
     * @brief Installs consumer dialect rules and rehighlights the document.
     * @param dialect Block markers, emphasized calls, and directive patterns.
     */
    void setDialect(const CodeEditorDialect& dialect) {
        _dialect = dialect;
        rebuildRules();
        rehighlight();
    }

private:
    void rebuildRules() {
        _rules.clear();
        HighlightingRule rule;

        // C++ Keywords (Steel Blue / Navy)
        QTextCharFormat keywordFormat;
        keywordFormat.setForeground(QColor(QStringLiteral("#1E3A8A")));
        keywordFormat.setFontWeight(QFont::Bold);
        QStringList keywordPatterns;
        keywordPatterns << QStringLiteral("\\bchar\\b") << QStringLiteral("\\bclass\\b") << QStringLiteral("\\bconst\\b")
                        << QStringLiteral("\\bdouble\\b") << QStringLiteral("\\belse\\b") << QStringLiteral("\\bextern\\b")
                        << QStringLiteral("\\bfloat\\b") << QStringLiteral("\\bfor\\b") << QStringLiteral("\\bif\\b")
                        << QStringLiteral("\\bint\\b") << QStringLiteral("\\breturn\\b") << QStringLiteral("\\bstruct\\b")
                        << QStringLiteral("\\bvoid\\b") << QStringLiteral("\\bwhile\\b") << QStringLiteral("\\bunsigned\\b")
                        << QStringLiteral("\\bauto\\b") << QStringLiteral("\\bbool\\b") << QStringLiteral("\\busing\\b")
                        << QStringLiteral("\\bnamespace\\b") << QStringLiteral("\\bbreak\\b") << QStringLiteral("\\bcase\\b")
                        << QStringLiteral("\\bcatch\\b") << QStringLiteral("\\bconstexpr\\b") << QStringLiteral("\\bcontinue\\b")
                        << QStringLiteral("\\bdefault\\b") << QStringLiteral("\\bdelete\\b") << QStringLiteral("\\bdo\\b")
                        << QStringLiteral("\\benum\\b") << QStringLiteral("\\bexplicit\\b") << QStringLiteral("\\bfalse\\b")
                        << QStringLiteral("\\binline\\b") << QStringLiteral("\\blong\\b") << QStringLiteral("\\bnew\\b")
                        << QStringLiteral("\\bnoexcept\\b") << QStringLiteral("\\bnullptr\\b") << QStringLiteral("\\bprivate\\b")
                        << QStringLiteral("\\bprotected\\b") << QStringLiteral("\\bpublic\\b") << QStringLiteral("\\bshort\\b")
                        << QStringLiteral("\\bsigned\\b") << QStringLiteral("\\bsizeof\\b") << QStringLiteral("\\bstatic\\b")
                        << QStringLiteral("\\bswitch\\b") << QStringLiteral("\\btemplate\\b") << QStringLiteral("\\bthis\\b")
                        << QStringLiteral("\\bthrow\\b") << QStringLiteral("\\btrue\\b") << QStringLiteral("\\btry\\b")
                        << QStringLiteral("\\btypedef\\b") << QStringLiteral("\\btypename\\b") << QStringLiteral("\\bunion\\b")
                        << QStringLiteral("\\bvirtual\\b") << QStringLiteral("\\bvolatile\\b");
        for (const QString& pattern : keywordPatterns) {
            rule.pattern = QRegularExpression(pattern);
            rule.format = keywordFormat;
            _rules.push_back(rule);
        }

        // Generic function calls (Slate Blue)
        QTextCharFormat functionFormat;
        functionFormat.setForeground(QColor(QStringLiteral("#2B5B84")));
        functionFormat.setFontWeight(QFont::Bold);
        rule.pattern = QRegularExpression(QStringLiteral("\\b\\w+(?=\\s*\\()"));
        rule.format = functionFormat;
        _rules.push_back(rule);

        // Namespace-qualified function calls (Slate Blue) — e.g. cv::cvtColor(
        rule.pattern = QRegularExpression(QStringLiteral("(?<=::)\\w+(?=\\s*\\()"));
        rule.format = functionFormat;
        _rules.push_back(rule);

        // Namespace-qualified identifiers (Muted Deep Mint) — e.g. cv::Mat, std::vector
        QTextCharFormat namespacedFormat;
        namespacedFormat.setForeground(QColor(QStringLiteral("#115E59")));
        namespacedFormat.setFontWeight(QFont::Bold);
        rule.pattern = QRegularExpression(
            QStringLiteral("\\b\\w+(?=::)|\\b\\w+(?:::\\w+)+\\b(?!\\s*\\()"));
        rule.format = namespacedFormat;
        _rules.push_back(rule);

        // General call matching runs after the first keyword pass; apply
        // keywords again so `if (`/`while (` cannot change into function blue.
        for (const QString& pattern : keywordPatterns) {
            rule.pattern = QRegularExpression(pattern);
            rule.format = keywordFormat;
            _rules.push_back(rule);
        }

        // Consumer-emphasized entry calls.
        if (_dialect.emphasizedCallColor.isValid()) {
            QTextCharFormat emphasizedCallFormat;
            emphasizedCallFormat.setForeground(_dialect.emphasizedCallColor);
            emphasizedCallFormat.setFontWeight(QFont::Bold);
            for (const QString& name : _dialect.emphasizedCalls) {
                rule.pattern = QRegularExpression(
                    QStringLiteral("\\b%1\\b(?=\\s*\\()").arg(QRegularExpression::escape(name)));
                rule.format = emphasizedCallFormat;
                _rules.push_back(rule);
            }
        }

        // Consumer block markers are standalone lines; opener and closer share one color.
        for (const CodeEditorBlockMarker& marker : _dialect.blockMarkers) {
            QTextCharFormat markerFormat;
            if (marker.markerColor.isValid()) {
                markerFormat.setForeground(marker.markerColor);
            }
            markerFormat.setFontWeight(QFont::Bold);
            rule.pattern = QRegularExpression(QStringLiteral("^\\s*(?:%1|%2)\\s*$")
                .arg(QRegularExpression::escape(marker.opener),
                     QRegularExpression::escape(marker.closer)));
            rule.format = markerFormat;
            _rules.push_back(rule);
        }

        // Preprocessor Directives (e.g. #include, #define) (Olive Green / Sage)
        QTextCharFormat preprocessorFormat;
        preprocessorFormat.setForeground(QColor(QStringLiteral("#097969")));
        preprocessorFormat.setFontWeight(QFont::Bold);
        rule.pattern = QRegularExpression(QStringLiteral("^\\s*#\\s*\\w+"));
        rule.format = preprocessorFormat;
        _rules.push_back(rule);

        // Preprocessor Header Paths (e.g. <iostream> or "header.h" inside #include)
        QTextCharFormat includeHeaderFormat;
        includeHeaderFormat.setForeground(QColor(QStringLiteral("#B56917")));
        rule.pattern = QRegularExpression(QStringLiteral("(?<=#include\\s)(?:<[^>]+>|\"[^\"]+\")"));
        rule.format = includeHeaderFormat;
        _rules.push_back(rule);



        // String Literals (Soft Sand Brown)
        QTextCharFormat stringFormat;
        stringFormat.setForeground(QColor(QStringLiteral("#B56917")));
        rule.pattern = QRegularExpression(QStringLiteral("\".*\""));
        rule.format = stringFormat;
        _rules.push_back(rule);

        // Numbers (Warm Caramel)
        QTextCharFormat numberFormat;
        numberFormat.setForeground(QColor(QStringLiteral("#B45309")));
        rule.pattern = QRegularExpression(QStringLiteral("\\b\\d+(\\.\\d+)?\\b"));
        rule.format = numberFormat;
        _rules.push_back(rule);

        // Single Line Comments (Herb Sage Green)
        QTextCharFormat commentFormat;
        commentFormat.setForeground(QColor(QStringLiteral("#5A6B64")));
        rule.pattern = QRegularExpression(QStringLiteral("//[^\n]*"));
        rule.format = commentFormat;
        _rules.push_back(rule);

        // Consumer directives, normally inside comments (bold, same comment color).
        QTextCharFormat directiveFormat;
        directiveFormat.setForeground(QColor(QStringLiteral("#5A6B64")));
        directiveFormat.setFontWeight(QFont::Bold);
        for (const CodeEditorCommentDirective& directive : _dialect.commentDirectives) {
            if (directive.token.isEmpty() && directive.highlightPattern.isEmpty()) {
                continue;
            }
            rule.pattern = QRegularExpression(directive.highlightPattern.isEmpty()
                ? QRegularExpression::escape(directive.token)
                : directive.highlightPattern);
            rule.format = directiveFormat;
            _rules.push_back(rule);
        }
    }

public:
    void setSemanticTokens(const QList<CodeEditorLanguageService::SemanticToken>& tokens) {
        _semanticTokens = tokens;
    }

    void clearSemanticTokens() {
        _semanticTokens.clear();
    }

protected:
    void highlightBlock(const QString& text) override {
        for (const HighlightingRule& rule : _rules) {
            QRegularExpressionMatchIterator matchIterator = rule.pattern.globalMatch(text);
            while (matchIterator.hasNext()) {
                QRegularExpressionMatch match = matchIterator.next();
                setFormat(match.capturedStart(), match.capturedLength(), rule.format);
            }
        }

        // Multi-line comments /* */ (Muted Slate Grey)
        setCurrentBlockState(0);
        int startIndex = 0;
        if (previousBlockState() != 1) {
            startIndex = text.indexOf(QStringLiteral("/*"));
        }

        QTextCharFormat multiLineCommentFormat;
        multiLineCommentFormat.setForeground(QColor(QStringLiteral("#5A6B64")));

        while (startIndex >= 0) {
            QRegularExpressionMatch match = QRegularExpression(QStringLiteral("\\*/")).match(text, startIndex);
            int endIndex = match.capturedStart();
            int commentLength = 0;
            if (endIndex < 0) {
                setCurrentBlockState(1);
                commentLength = text.length() - startIndex;
            } else {
                commentLength = endIndex - startIndex + match.capturedLength();
            }
            setFormat(startIndex, commentLength, multiLineCommentFormat);
            startIndex = text.indexOf(QStringLiteral("/*"), startIndex + commentLength);
        }

        // Overlay Semantic Tokens
        int blockStartPos = currentBlock().position();
        int blockLength = text.length();

        for (const auto& token : _semanticTokens) {
            if (token.endPos <= blockStartPos || token.startPos >= blockStartPos + blockLength) {
                continue;
            }

            int relStart = qMax(0, token.startPos - blockStartPos);
            int relEnd = qMin(blockLength, token.endPos - blockStartPos);
            int length = relEnd - relStart;
            if (length <= 0) continue;

            QTextCharFormat format;
            bool hasFormat = true;

            if (token.tokenType == QLatin1String("class") ||
                token.tokenType == QLatin1String("type") ||
                token.tokenType == QLatin1String("struct") ||
                token.tokenType == QLatin1String("typeParameter") ||
                token.tokenType == QLatin1String("namespace") ||
                token.tokenType == QLatin1String("enum")) {
                format.setForeground(QColor(QStringLiteral("#115E59"))); // Muted Deep Mint Sage
                format.setFontWeight(QFont::Bold);
            } else if (token.tokenType == QLatin1String("function") ||
                       token.tokenType == QLatin1String("method")) {
                int length = token.endPos - token.startPos;
                QString tokenText = text.mid(relStart, length);
                if (_dialect.emphasizes(tokenText)) {
                    format.setForeground(_dialect.emphasizedCallColor); // Consumer entry-call override
                } else {
                    format.setForeground(QColor(QStringLiteral("#2B5B84"))); // Slate Blue
                }
                format.setFontWeight(QFont::Bold);
            } else if (token.tokenType == QLatin1String("enumConstant") ||
                       token.tokenType == QLatin1String("macro")) {
                format.setForeground(QColor(QStringLiteral("#9F1239"))); // Deep Burgundy Red
                format.setFontWeight(QFont::Bold);
            } else {
                hasFormat = false; // variables, parameters 등은 default text color로 깔끔하게 유지!
            }

            if (hasFormat) {
                setFormat(relStart, length, format);
            }
        }
    }

private:
    struct HighlightingRule {
        QRegularExpression pattern;
        QTextCharFormat format;
    };
    std::vector<HighlightingRule> _rules;
    QList<CodeEditorLanguageService::SemanticToken> _semanticTokens;
    CodeEditorDialect _dialect;
};

class QCodeEditor;

class CompletionItemDelegate : public QStyledItemDelegate {
public:
    explicit CompletionItemDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent) {}

    /** @param dialect Consumer dialect whose calls and markers receive their own colors. */
    void setDialect(const CodeEditorDialect& dialect) {
        _dialect = dialect;
    }

    struct ParsedItem {
        QString symbol;
        QString annotation;
        QString kind;
    };

    ParsedItem parseItem(const QString& text) const {
        QStringList parts = text.split(QLatin1Char('\t'));
        ParsedItem item;
        item.symbol = parts.value(0);
        if (parts.size() >= 3) {
            item.annotation = parts.value(1);
            item.kind = parts.value(2);
        } else if (parts.size() == 2) {
            item.annotation = parts.value(1);
            // Deduce kind
            if (item.annotation.startsWith(QStringLiteral("→")) || item.symbol.endsWith(QStringLiteral("()"))) {
                item.kind = QStringLiteral("Function");
            } else if (item.annotation == QStringLiteral("Class") || item.annotation == QStringLiteral("Struct")) {
                item.kind = item.annotation;
            } else if (item.annotation == QStringLiteral("Keyword")) {
                item.kind = item.annotation;
            } else {
                item.kind = QStringLiteral("Variable");
            }
        } else {
            if (item.symbol.startsWith(QLatin1Char('@'))) {
                item.kind = QStringLiteral("Keyword");
            }
        }
        return item;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        painter->save();

        QStyleOptionViewItem itemOption(option);
        initStyleOption(&itemOption, index);
        itemOption.text.clear();
        QStyle* style = itemOption.widget ? itemOption.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &itemOption, painter, itemOption.widget);

        const QString text = index.data(Qt::DisplayRole).toString();
        ParsedItem item = parseItem(text);

        QRect textRect = option.rect.adjusted(10, 0, -10, 0);
        const QPalette palette = option.palette;
        const QColor symbolColor = completionColor(item.symbol, item.kind, palette);

        QFont font = option.font;
        if (item.kind == QStringLiteral("Function") ||
            item.kind == QStringLiteral("Method") ||
            item.kind == QStringLiteral("Constructor") ||
            item.symbol.endsWith(QLatin1String("()")) ||
            item.symbol.startsWith(QLatin1Char('@'))) {
            font.setBold(true);
        }

        // Calculate annotation width if any
        int annotationWidth = 0;
        QFont kindFont = option.font;
        if (!item.annotation.isEmpty()) {
            if (kindFont.pointSizeF() > 0) {
                kindFont.setPointSizeF(kindFont.pointSizeF() * 0.85);
            } else if (kindFont.pixelSize() > 0) {
                kindFont.setPixelSize(qRound(kindFont.pixelSize() * 0.85));
            } else {
                double resolvedSize = QFontInfo(kindFont).pointSizeF();
                if (resolvedSize > 0) {
                    kindFont.setPointSizeF(resolvedSize * 0.85);
                } else {
                    kindFont.setPointSizeF(9.0);
                }
            }
            QFontMetrics kindMetrics(kindFont);
            annotationWidth = kindMetrics.horizontalAdvance(item.annotation);
        }

        // Elide the symbol if it exceeds the available space (leaving a 12px gap)
        int maxSymbolWidth = textRect.width();
        if (annotationWidth > 0) {
            maxSymbolWidth = textRect.width() - annotationWidth - 12;
            if (maxSymbolWidth < 20) { // Safety fallback
                maxSymbolWidth = 20;
            }
        }

        QFontMetrics symbolMetrics(font);
        QString elidedSymbol = symbolMetrics.elidedText(item.symbol, Qt::ElideRight, maxSymbolWidth);

        painter->setFont(font);
        painter->setPen(symbolColor);
        painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elidedSymbol);

        // Draw kind/return-type annotation right-aligned in muted color
        if (!item.annotation.isEmpty()) {
            painter->setFont(kindFont);
            painter->setPen(QColor(QStringLiteral("#94a3b8")));
            painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignRight, item.annotation);
        }

        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QStyleOptionViewItem itemOption(option);
        initStyleOption(&itemOption, index);

        const QString text = index.data(Qt::DisplayRole).toString();
        ParsedItem item = parseItem(text);

        QFont symbolFont = option.font;
        if (item.kind == QStringLiteral("Function") ||
            item.kind == QStringLiteral("Method") ||
            item.kind == QStringLiteral("Constructor") ||
            item.symbol.endsWith(QLatin1String("()")) ||
            item.symbol.startsWith(QLatin1Char('@'))) {
            symbolFont.setBold(true);
        }
        QFontMetrics symbolMetrics(symbolFont);
        int symbolWidth = symbolMetrics.horizontalAdvance(item.symbol);

        int annotationWidth = 0;
        if (!item.annotation.isEmpty()) {
            QFont kindFont = option.font;
            if (kindFont.pointSizeF() > 0) {
                kindFont.setPointSizeF(kindFont.pointSizeF() * 0.85);
            } else if (kindFont.pixelSize() > 0) {
                kindFont.setPixelSize(qRound(kindFont.pixelSize() * 0.85));
            } else {
                double resolvedSize = QFontInfo(kindFont).pointSizeF();
                if (resolvedSize > 0) {
                    kindFont.setPointSizeF(resolvedSize * 0.85);
                } else {
                    kindFont.setPointSizeF(9.0);
                }
            }
            QFontMetrics kindMetrics(kindFont);
            annotationWidth = kindMetrics.horizontalAdvance(item.annotation);
        }

        int totalWidth = 10 + symbolWidth + (annotationWidth > 0 ? 24 : 0) + annotationWidth + 10;
        totalWidth = qMax(180, qMin(totalWidth, 280));

        int height = QStyledItemDelegate::sizeHint(option, index).height();
        return QSize(totalWidth, height);
    }

private:
    QColor completionColor(const QString& symbol, const QString& kind, const QPalette& palette) const {
        QString name = symbol;
        if (name.endsWith(QLatin1String("()"))) {
            name.chop(2);
        }

        // 1. Consumer dialect entry calls and block markers
        if (_dialect.emphasizes(name)) {
            return _dialect.emphasizedCallColor;
        }
        if (const CodeEditorBlockMarker* marker = _dialect.markerFor(name);
            marker && marker->markerColor.isValid()) {
            return marker->markerColor;
        }

        // 2. Classify by Kind (Refined premium palette)
        if (kind == QStringLiteral("Function") ||
            kind == QStringLiteral("Method") ||
            kind == QStringLiteral("Constructor")) {
            return QColor(QStringLiteral("#2B5B84")); // Slate Blue for functions
        }
        if (kind == QStringLiteral("Class") ||
            kind == QStringLiteral("Struct")) {
            return QColor(QStringLiteral("#115E59")); // Muted Deep Mint Sage for classes/structs
        }
        if (kind == QStringLiteral("Variable") ||
            kind == QStringLiteral("Field") ||
            kind == QStringLiteral("Property")) {
            return QColor(QStringLiteral("#334155")); // Softer slate gray for variables/fields
        }
        if (kind == QStringLiteral("Constant") ||
            kind == QStringLiteral("Enum") ||
            kind == QStringLiteral("EnumConstant")) {
            return QColor(QStringLiteral("#9F1239")); // Deep Burgundy Red for constants/enums
        }
        if (kind == QStringLiteral("Keyword")) {
            return QColor(QStringLiteral("#1E3A8A")); // Steel Blue for keywords
        }

        // 3. Default: Match editor text color
        return palette.text().color();
    }

    CodeEditorDialect _dialect;
};

class FuzzyFilterProxyModel : public QSortFilterProxyModel {
    Q_OBJECT
public:
    explicit FuzzyFilterProxyModel(QObject* parent = nullptr) : QSortFilterProxyModel(parent) {}

    void setFilterPattern(const QString& pattern) {
        _pattern = pattern;
        refreshFilter();
    }

protected:
    bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override {
        if (_pattern.isEmpty()) {
            return true;
        }
        const QModelIndex index = sourceModel()->index(source_row, 0, source_parent);
        const QString display = sourceModel()->data(index, Qt::DisplayRole).toString();
        return fuzzyMatch(symbolFromDisplay(display), _pattern);
    }

    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override {
        if (_pattern.isEmpty()) {
            return left.row() < right.row();
        }

        const QString leftDisplay = left.data(Qt::DisplayRole).toString();
        const QString rightDisplay = right.data(Qt::DisplayRole).toString();
        const auto matchRank = [this](QStringView symbol) {
            if (symbol.compare(_pattern, Qt::CaseInsensitive) == 0) {
                return 0;
            }
            if (symbol.startsWith(_pattern, Qt::CaseInsensitive)) {
                return 1;
            }
            return 2;
        };
        const int leftRank = matchRank(symbolFromDisplay(leftDisplay));
        const int rightRank = matchRank(symbolFromDisplay(rightDisplay));
        if (leftRank != rightRank) {
            return leftRank < rightRank;
        }
        return left.row() < right.row();
    }

private:
    void refreshFilter() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
        endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
        invalidateFilter();
#endif
        sort(0);
    }

    static QStringView symbolFromDisplay(QStringView display) {
        const qsizetype tab = display.indexOf(QLatin1Char('\t'));
        return tab < 0 ? display : display.left(tab);
    }

    static bool fuzzyMatch(QStringView text, QStringView pattern) {
        qsizetype next = 0;
        for (const QChar ch : pattern) {
            const QChar lower = ch.toLower();
            while (next < text.size() && text.at(next).toLower() != lower) {
                ++next;
            }
            if (next == text.size()) {
                return false;
            }
            ++next;
        }
        return true;
    }

    QString _pattern;
};

class LineNumberArea : public QWidget {
public:
    explicit LineNumberArea(QCodeEditor* editor);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QCodeEditor* codeEditor;
};

/**
 * @brief C++ editor widget with gutter, completion, hover, and diagnostic chrome.
 * @note Fallback completions and built-in hover HTML are consumer-injected.
 *       Highlighter colors are painter fallbacks because QSS cannot style QTextCharFormat.
 */
class QCodeEditor : public QPlainTextEdit {
public:
    using CompletionCatalog = std::function<QStringList()>;
    using HelpProvider = std::function<QString(const QString&, const QString&)>;


    explicit QCodeEditor(QWidget* parent = nullptr) : QPlainTextEdit(parent) {
        auto* editorDocument = new QTextDocument(this);
        editorDocument->setDocumentLayout(
            new QCodeEditorDetail::HangingIndentPlainTextDocumentLayout(editorDocument));
        setDocument(editorDocument);
        document()->setDocumentMargin(0);
        setLineWrapMode(QPlainTextEdit::WidgetWidth);
        updateIndentationMetrics();

        // Signature help overlay — a persistent label we fully control
        _signatureLabel = new QLabel(this);
        _signatureLabel->setObjectName(QStringLiteral("SignatureHelpLabel"));
        _signatureLabel->setWindowFlags(Qt::ToolTip);
        _signatureLabel->setForegroundRole(QPalette::ToolTipText);
        _signatureLabel->setBackgroundRole(QPalette::ToolTipBase);
        _signatureLabel->setAutoFillBackground(true);
        _signatureLabel->setTextFormat(Qt::RichText);
        _signatureLabel->setWordWrap(true);
        _signatureLabel->setContentsMargins(6, 4, 6, 4);
        _signatureLabel->hide();
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int val) {
            if (val != 0) {
                horizontalScrollBar()->setValue(0);
            }
        });
        _defaultWords = QCodeEditorDetail::defaultCompletionWords();

        _completionSourceModel = new QStringListModel(_defaultWords, this);
        _fuzzyProxyModel = new FuzzyFilterProxyModel(this);
        _fuzzyProxyModel->setSourceModel(_completionSourceModel);
        _fuzzyProxyModel->setDynamicSortFilter(true);
        _fuzzyProxyModel->sort(0);

        _completer = new QCompleter(this);
        _completer->setModel(_fuzzyProxyModel);
        _completer->setWidget(this);
        _completer->popup()->setObjectName(QStringLiteral("AutoCompletePopup"));
        _completionDelegate = new CompletionItemDelegate(_completer->popup());
        _completer->popup()->setItemDelegate(_completionDelegate);
        _completer->setCompletionMode(QCompleter::PopupCompletion);
        _completer->setCaseSensitivity(Qt::CaseInsensitive);

        connect(_completer, QOverload<const QString&>::of(&QCompleter::activated),
                this, &QCodeEditor::insertCompletion);

        _highlighter = new CppHighlighter(document());

        // Line numbers & Highlighting connects
        lineNumberArea = new LineNumberArea(this);
        connect(this, &QPlainTextEdit::blockCountChanged, this, &QCodeEditor::updateLineNumberAreaWidth);
        connect(this, &QPlainTextEdit::updateRequest, this, &QCodeEditor::updateLineNumberArea);
        connect(this, &QPlainTextEdit::cursorPositionChanged, this, &QCodeEditor::highlightCurrentLine);
        connect(this, &QPlainTextEdit::textChanged, this, &QCodeEditor::highlightCurrentLine);

        updateLineNumberAreaWidth(0);
        highlightCurrentLine();

        _cursorHoverTimer = new QTimer(this);
        _cursorHoverTimer->setSingleShot(true);
        _cursorHoverTimer->setInterval(500);
        connect(_cursorHoverTimer, &QTimer::timeout, this, &QCodeEditor::triggerCursorHover);

        _renderDebounceTimer = new QTimer(this);
        _renderDebounceTimer->setSingleShot(true);
        _renderDebounceTimer->setInterval(150);
        connect(_renderDebounceTimer, &QTimer::timeout, this, [this]() {
            if (_highlighter) {
                _highlighter->rehighlight();
            }
            highlightCurrentLine();
        });

        connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this]() {
            _cursorHoverTimer->start();
            QToolTip::hideText();
            if (!isInParentheses()) {
                _signatureHelpSuppressed = false;
                hideSignatureOverlay();
                return;
            }

            if (isCursorAtSignatureCommaBoundary()) {
                _signatureHelpSuppressed = false;
                updateSignatureOverlay();
                if (_languageService) {
                    _languageService->requestSignatureHelp(textCursor().position());
                }
            } else if (hasWordUnderCursor()) {
                hideSignatureOverlay();
            }
        });
    }

    void setLanguageService(CodeEditorLanguageService* service) {
        if (_languageService) {
            disconnect(_languageService, nullptr, this, nullptr);
        }
        _languageService = service;
        if (!_languageService) {
            _languageCompletionsActive = false;
            _completionSourceModel->setStringList(_defaultWords);
            return;
        }

        if (!_languageService->isInitialized()) {
            _languageCompletionsActive = false;
            _completionSourceModel->setStringList({});
        }

        connect(_languageService, &CodeEditorLanguageService::documentAnalysisInvalidated, this, [this]() {
            _diagnostics.clear();
            _errorLines.clear();
            _languageCompletionsActive = false;
            _completionSourceModel->setStringList(canShowFallbackCompletions() ? _defaultWords : QStringList{});
            if (_completer) {
                _completer->popup()->hide();
            }
            if (_highlighter) {
                _highlighter->clearSemanticTokens();
            }
            if (lineNumberArea) {
                lineNumberArea->update();
            }
            if (_renderDebounceTimer) {
                _renderDebounceTimer->start(0);
            }
        });

        connect(_languageService, &CodeEditorLanguageService::completionsReady, this,
                [this](int scriptCursorPosition, const QString& prefix, const QStringList& completions) {
            if (!_completer || !hasFocus() || completions.isEmpty()) {
                return;
            }

            int currentPos = textCursor().position();
            bool positionValid = false;
            if (currentPos == scriptCursorPosition) {
                positionValid = true;
            } else if (currentPos > scriptCursorPosition) {
                QString docText = toPlainText();
                if (scriptCursorPosition >= 0 && currentPos <= docText.length()) {
                    QString typedBetween = docText.mid(scriptCursorPosition, currentPos - scriptCursorPosition);
                    static const QRegularExpression allowedBetween(QStringLiteral("^[a-zA-Z0-9_,\\s]*$"));
                    if (allowedBetween.match(typedBetween).hasMatch()) {
                        positionValid = true;
                    }
                }
            }

            if (!positionValid) {
                return;
            }

            if (!_completionSourceModel) {
                return;
            }

            _languageCompletionsActive = true;
            _completionSourceModel->setStringList(completions);

            QString completionPrefix;
            if (currentPos > scriptCursorPosition) {
                completionPrefix = textUnderCursor();
            } else {
                const QString scopedSeparator = QStringLiteral("::");
                const int scopeIndex = prefix.lastIndexOf(scopedSeparator);
                completionPrefix = scopeIndex >= 0 ? prefix.mid(scopeIndex + scopedSeparator.size()) : prefix;
            }

            _currentCompletionPrefix = completionPrefix;
            _fuzzyProxyModel->setFilterPattern(completionPrefix);
            _completer->setCompletionPrefix(QString());
            _completer->popup()->setCurrentIndex(_completer->completionModel()->index(0, 0));

            showCompleterAtCursor();
        });

        connect(_languageService, &CodeEditorLanguageService::signatureHelpReady, this,
                [this](int /*scriptCursorPosition*/, const QString& label, int activeParameter, const QStringList& parameterLabels) {
            if (!hasFocus() || !isInParentheses() || label.isEmpty()) {
                return;
            }
            _lastSignatureLabel = label;
            _lastParameterLabels = parameterLabels;
            Q_UNUSED(activeParameter);
            if (!_signatureHelpSuppressed) {
                updateSignatureOverlay();
            }
        });

        connect(_languageService, &CodeEditorLanguageService::hoverReady, this,
                [this](int scriptCursorPosition, const QString& text) {
            if (text.isEmpty() || !_hoverMousePos) return;
            const bool fromTextCursor = _hoverRequestFromTextCursor;
            if (!fromTextCursor && isKeyboardHoverPriorityActive()) {
                _hoverMousePos.reset();
                _hoverRequestFromTextCursor = false;
                return;
            }
            const bool functionCallName = isFunctionCallNameAtPosition(scriptCursorPosition);
            const bool suppressMouseFunctionName = !fromTextCursor && functionCallName && isInParenthesesAtPosition(scriptCursorPosition);
            const bool suppressFunctionContext = isInParenthesesAtPosition(scriptCursorPosition)
                && isFunctionHoverDocumentation(text)
                && !(fromTextCursor && functionCallName);
            if (suppressMouseFunctionName || suppressFunctionContext) {
                _hoverMousePos.reset();
                _hoverRequestFromTextCursor = false;
                if (isInParenthesesAtPosition(scriptCursorPosition)) {
                    requestSignatureHelpAtTextCursor();
                }
                return;
            }
            QToolTip::showText(_hoverMousePos.value(), text, window(), QRect(), 60000);
            _hoverMousePos.reset();
            _hoverRequestFromTextCursor = false;
        });

        connect(_languageService, &CodeEditorLanguageService::diagnosticsReady, this,
                [this](const QList<CodeEditorLanguageService::DiagnosticItem>& diagnostics) {
            _diagnostics = diagnostics;

            QSet<int> errorLines;
            QTextCursor tcMax(document());
            tcMax.movePosition(QTextCursor::End);
            int realMaxPos = tcMax.position();

            for (const auto& diag : diagnostics) {
                if (diag.severity == 1) { // 1: Error
                    int pos = diag.startPos;
                    if (pos >= 0 && pos <= realMaxPos) {
                        QTextCursor tc(document());
                        tc.setPosition(pos);
                        errorLines.insert(tc.blockNumber() + 1);
                    }
                }
            }

            _errorLines = errorLines;
            if (lineNumberArea) {
                lineNumberArea->update();
            }
            if (_renderDebounceTimer) {
                _renderDebounceTimer->start(150);
            }
        });

        connect(_languageService, &CodeEditorLanguageService::semanticTokensReady, this,
                [this](const QList<CodeEditorLanguageService::SemanticToken>& tokens) {
            if (_highlighter) {
                _highlighter->setSemanticTokens(tokens);
                if (_renderDebounceTimer) {
                    _renderDebounceTimer->start(150);
                }
            }
        });

    }

    /**
     * @brief Replaces the consumer-owned fallback completion catalog.
     * @param catalog Callback that returns consumer-owned completion rows.
     * @note C++ keywords remain module-owned; dialect keywords belong in this catalog.
     */
    void setCompletionCatalog(CompletionCatalog catalog) {
        _completionCatalog = std::move(catalog);
        rebuildDefaultWords();
    }

    /**
     * @brief Installs a consumer script dialect on top of C++ editing.
     * @param dialect Block markers, emphasized calls, and comment directives.
     * @note Without a dialect the editor behaves as a plain C++ editor.
     */
    void setDialect(const CodeEditorDialect& dialect) {
        _dialect = dialect;
        if (_highlighter) {
            _highlighter->setDialect(_dialect);
        }
        if (_completionDelegate) {
            _completionDelegate->setDialect(_dialect);
        }
        highlightCurrentLine();
        if (lineNumberArea) {
            lineNumberArea->update();
        }
        viewport()->update();
    }

    /** @return The installed consumer dialect. */
    [[nodiscard]] const CodeEditorDialect& dialect() const noexcept {
        return _dialect;
    }

    /**
     * @brief Installs consumer-owned hover HTML for identifiers under the cursor.
     * @param provider Returns HTML for a token, or an empty string to fall through to the language service.
     */
    void setBuiltinHelpProvider(HelpProvider provider) {
        _helpProvider = std::move(provider);
    }

    /**
     * @brief Names completed as `name()` that should not open signature help.
     * @param names Display insert texts including the trailing `()`.
     */
    void setNoParameterCompletions(QSet<QString> names) {
        _noParameterCompletions = std::move(names);
    }

    int lineNumberAreaWidth() {
        int digits = 1;
        int max = qMax(1, blockCount());
        while (max >= 10) {
            max /= 10;
            digits++;
        }
        int space = 12 + 8 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits;
        return space;
    }

    void updateLineNumberAreaWidth(int /* newBlockCount */) {
        setViewportMargins(lineNumberAreaWidth() + 8, 0, 0, 0);
    }

    void updateLineNumberArea(const QRect& rect, int dy) {
        if (dy) {
            lineNumberArea->scroll(0, dy);
        } else {
            lineNumberArea->update(0, rect.y(), lineNumberArea->width(), rect.height());
        }

        if (rect.contains(viewport()->rect())) {
            updateLineNumberAreaWidth(0);
        }
    }

    void setErrorLines(const QSet<int>& lines) {
        _errorLines = lines;
        highlightCurrentLine();
        lineNumberArea->update();
    }

    void clearErrorLines() {
        _errorLines.clear();
        highlightCurrentLine();
        lineNumberArea->update();
    }

    void highlightCurrentLine() {
        QList<QTextEdit::ExtraSelection> extraSelections;

        QTextCursor maxCursor(document());
        maxCursor.movePosition(QTextCursor::End);
        int realMaxPos = maxCursor.position();

        auto highlightBlockHelper = [&](const QTextBlock& block, const QColor& color) {
            if (!block.isValid()) return;
            QTextLayout* layout = block.layout();
            if (!layout) return;

            int lineCount = layout->lineCount();
            if (lineCount <= 0) {
                QTextEdit::ExtraSelection selection;
                selection.format.setBackground(color);
                selection.format.setProperty(QTextFormat::FullWidthSelection, true);
                selection.cursor = QTextCursor(block);
                selection.cursor.clearSelection();
                extraSelections.append(selection);
                return;
            }

            for (int i = 0; i < lineCount; ++i) {
                QTextLine line = layout->lineAt(i);
                QTextCursor lineCursor(document());
                int pos = block.position() + line.textStart();
                if (pos >= 0 && pos <= realMaxPos) {
                    // Start the first visual line at the block so leading
                    // whitespace receives the same full-width background.
                    lineCursor.setPosition(i == 0 ? block.position() : pos);
                    lineCursor.clearSelection();

                    QTextEdit::ExtraSelection selection;
                    selection.cursor = lineCursor;
                    selection.format.setBackground(color);
                    selection.format.setProperty(QTextFormat::FullWidthSelection, true);
                    extraSelections.append(selection);
                }
            }
        };

        // Consumer block markers color their marker lines and every line
        // between them. Earlier markers win while several blocks are open.
        const QList<CodeEditorBlockMarker>& markers = _dialect.blockMarkers;
        QVector<bool> openMarkers(markers.size(), false);
        for (QTextBlock block = document()->firstBlock(); block.isValid() && !markers.isEmpty();
             block = block.next()) {
            const QString marker = block.text().trimmed();
            QColor blockColor;
            bool markerLine = false;
            for (int index = 0; index < markers.size(); ++index) {
                if (marker == markers.at(index).opener) {
                    openMarkers[index] = true;
                    blockColor = markers.at(index).background;
                    markerLine = true;
                    break;
                }
                if (marker == markers.at(index).closer) {
                    blockColor = markers.at(index).background;
                    openMarkers[index] = false;
                    markerLine = true;
                    break;
                }
            }
            if (!markerLine) {
                for (int index = 0; index < openMarkers.size(); ++index) {
                    if (openMarkers.at(index)) {
                        blockColor = markers.at(index).background;
                        break;
                    }
                }
            }

            if (blockColor.isValid()) {
                highlightBlockHelper(block, blockColor);
            }
        }

        if (!isReadOnly()) {
            QColor lineColor = QColor(QStringLiteral("#f1f5f9"));
            highlightBlockHelper(textCursor().block(), lineColor);
        }

        // 1. Precise diagnostic error underlines
        for (const auto& diag : _diagnostics) {
            int start = diag.startPos;
            int end = diag.endPos;
            if (start < 0) start = 0;
            if (start > realMaxPos) start = realMaxPos;
            if (end < start) end = start;
            if (end > realMaxPos) end = realMaxPos;

            if (start >= 0 && end > start && start <= realMaxPos && end <= realMaxPos) {
                QTextEdit::ExtraSelection sel;
                sel.cursor = QTextCursor(document());
                sel.cursor.setPosition(start);
                sel.cursor.setPosition(end, QTextCursor::KeepAnchor);
                sel.format.setUnderlineStyle(QTextCharFormat::WaveUnderline);
                sel.format.setUnderlineColor(QColor(QStringLiteral("#ef4444")));
                extraSelections.append(sel);
            }
        }

        // 2. Soft red background for error lines
        for (int lineNum : _errorLines) {
            QTextBlock block = document()->findBlockByNumber(lineNum - 1);
            if (block.isValid()) {
                QColor errorColor = QColor(255, 235, 235); // Soft red background
                highlightBlockHelper(block, errorColor);
            }
        }

        // Highlight all occurrences of the word under cursor
        QTextCursor wordCursor = textCursor();
        wordCursor.select(QTextCursor::WordUnderCursor);
        const QString wordText = wordCursor.selectedText();
        static const QRegularExpression identifierRegex(QStringLiteral("^[a-zA-Z_][a-zA-Z0-9_]*$"));
        if (wordText.length() >= 2 && identifierRegex.match(wordText).hasMatch()) {
            const QColor occurrenceColor(QStringLiteral("#dbeafe")); // soft blue
            auto* const currentDocument = document();
            const int revision = currentDocument->revision();
            if (_occurrenceDocument != currentDocument || _occurrenceRevision != revision
                || _occurrenceWord != wordText) {
                _occurrenceDocument = currentDocument;
                _occurrenceRevision = revision;
                _occurrenceWord = wordText;
                _occurrenceRanges.clear();
                const QString pattern = QStringLiteral("\\b") + QRegularExpression::escape(wordText)
                    + QStringLiteral("\\b");
                const QRegularExpression wordRegex(pattern);
                const QString fullText = toPlainText();
                auto matches = wordRegex.globalMatch(fullText);
                while (matches.hasNext()) {
                    const auto match = matches.next();
                    const int start = std::clamp(int(match.capturedStart()), 0, realMaxPos);
                    const int end = std::clamp(int(match.capturedEnd()), start, realMaxPos);
                    _occurrenceRanges.emplace_back(start, end);
                }
            }
            for (const auto& [start, end] : _occurrenceRanges) {
                QTextEdit::ExtraSelection sel;
                sel.cursor = QTextCursor(currentDocument);
                sel.cursor.setPosition(start);
                sel.cursor.setPosition(end, QTextCursor::KeepAnchor);
                sel.format.setBackground(occurrenceColor);
                extraSelections.append(sel);
            }
        }

        setExtraSelections(extraSelections);
        if (lineNumberArea) {
            lineNumberArea->update();
        }
    }

    void lineNumberAreaPaintEvent(QPaintEvent* event) {
        QPainter painter(lineNumberArea);
        painter.setFont(this->font()); // Use editor's monospaced font for fixed-width alignment
        painter.fillRect(event->rect(), palette().color(QPalette::Base));

        QTextBlock block = firstVisibleBlock();
        int blockNumber = block.blockNumber();
        int yOffset = viewport()->y() - lineNumberArea->y();
        int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top()) + yOffset;
        int bottom = top + qRound(blockBoundingRect(block).height());

        int currentBlock = textCursor().block().blockNumber();

        while (block.isValid() && top <= event->rect().bottom()) {
            if (block.isVisible() && bottom >= event->rect().top()) {
                QString number = QString::number(blockNumber + 1);

                bool isError = _errorLines.contains(blockNumber + 1);
                bool isCurrent = (blockNumber == currentBlock);
                const QColor gutterBackground = isError
                    ? QColor(255, 235, 235)
                    : blockMarkerBackgroundForBlock(blockNumber);
                if (gutterBackground.isValid()) {
                    painter.fillRect(QRect(0, top, lineNumberArea->width(), bottom - top), gutterBackground);
                }
                if (isError) {
                    painter.setPen(QColor(QStringLiteral("#ef4444")));
                    QFont f = this->font();
                    f.setBold(true);
                    painter.setFont(f);
                } else if (isCurrent) {
                    painter.setPen(QColor(QStringLiteral("#00457C")));
                    QFont f = this->font();
                    f.setBold(true);
                    painter.setFont(f);
                } else {
                    painter.setPen(QColor(QStringLiteral("#94a3b8")));
                    QFont f = this->font();
                    f.setBold(false);
                    painter.setFont(f);
                }

                QTextLayout* layout = block.layout();
                if (!layout || layout->lineCount() <= 1) {
                    int textWidth = painter.fontMetrics().horizontalAdvance(number);
                    int x = lineNumberAreaWidth() - 8 - textWidth;
                    int y = top + painter.fontMetrics().ascent();
                    painter.drawText(x, y, number);
                } else {
                    for (int i = 0; i < layout->lineCount(); ++i) {
                        QTextLine visualLine = layout->lineAt(i);
                        const QString marker = (i == 0) ? number : QStringLiteral("|");
                        const int textWidth = painter.fontMetrics().horizontalAdvance(marker);
                        const int x = lineNumberAreaWidth() - 8 - textWidth;
                        const int y = top + qRound(visualLine.y()) + painter.fontMetrics().ascent();
                        painter.drawText(x, y, marker);
                    }
                }
            }

            block = block.next();
            if (block.isValid()) {
                top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top()) + yOffset;
                bottom = top + qRound(blockBoundingRect(block).height());
            }
            blockNumber++;
        }

        // Keep the separator at the edge of the number column; the remaining
        // eight pixels are part of the block-marker-aware left margin.
        painter.setPen(QColor(QStringLiteral("#e2e8f0")));
        painter.drawLine(lineNumberAreaWidth() - 1, 0, lineNumberAreaWidth() - 1, lineNumberArea->height());
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        QPlainTextEdit::paintEvent(event);

        QPainter painter(viewport());
        painter.setClipRect(event->rect());
        QTextBlock block = firstVisibleBlock();
        int blockNumber = block.blockNumber();
        int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
        int bottom = top + qRound(blockBoundingRect(block).height());
        while (block.isValid() && top <= event->rect().bottom()) {
            if (block.isVisible() && bottom >= event->rect().top()) {
                const QColor background = blockMarkerBackgroundForBlock(blockNumber);
                QTextLayout* layout = block.layout();
                if (background.isValid() && layout) {
                    for (int i = 1; i < layout->lineCount(); ++i) {
                        const QTextLine line = layout->lineAt(i);
                        const int right = qRound(contentOffset().x() + line.x());
                        if (right > 0) {
                            painter.fillRect(QRect(0, top + qRound(line.y()), right,
                                                   qRound(line.height())), background);
                        }
                    }
                }
            }

            block = block.next();
            if (block.isValid()) {
                top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
                bottom = top + qRound(blockBoundingRect(block).height());
            }
            ++blockNumber;
        }
    }

    void resizeEvent(QResizeEvent* e) override {
        QPlainTextEdit::resizeEvent(e);
        QRect cr = contentsRect();
        lineNumberArea->setGeometry(QRect(cr.left(), cr.top(), lineNumberAreaWidth() + 8, cr.height()));
        const int viewportWidth = viewport()->width();
        if (_lastViewportTextWidth != viewportWidth) {
            _lastViewportTextWidth = viewportWidth;
            document()->setTextWidth(viewportWidth);
        }
    }

    bool event(QEvent* e) override {
        if (e->type() == QEvent::ToolTip && _languageService) {
            if (isKeyboardHoverPriorityActive()) {
                _hoverMousePos.reset();
                _hoverRequestFromTextCursor = false;
                return true;
            }

            QHelpEvent* helpEvent = static_cast<QHelpEvent*>(e);
            QPoint viewportPos = viewport()->mapFromGlobal(helpEvent->globalPos());
            QTextCursor tc = cursorForPosition(viewportPos);
            const int hoverPos = tc.position(); // save position before select() moves it
            const QPoint tooltipPos = tooltipAnchorBelowTextCursor(tc);

            // Check if hoverPos falls into any diagnostics error message first
            for (const auto& diag : _diagnostics) {
                if (hoverPos >= diag.startPos && hoverPos <= diag.endPos) {
                    QString toolTipHtml = QStringLiteral("<span style='color:#ef4444; font-weight:bold;'>Error: </span>%1")
                                              .arg(diag.message.toHtmlEscaped());
                    QToolTip::showText(helpEvent->globalPos(), toolTipHtml, this, QRect(), 60000);
                    return true;
                }
            }

            QTextBlock block = tc.block();
            QString lineText = block.text();

            tc.select(QTextCursor::WordUnderCursor);
            QString token = tc.selectedText().trimmed();
            if (!token.isEmpty()) {
                int selStart = tc.selectionStart();
                int blockPos = block.position();
                if (selStart > blockPos && selStart - blockPos - 1 < lineText.length()) {
                    if (lineText.at(selStart - blockPos - 1) == QLatin1Char('@')) {
                        token = QLatin1Char('@') + token;
                    }
                }

                const QString docHtml = builtInHelpHtml(token, lineText);
                if (!docHtml.isEmpty()) {
                    QToolTip::showText(tooltipPos, docHtml, this, QRect(), 60000);
                    return true;
                }

                if (isFunctionCallNameAtPosition(hoverPos)) {
                    if (isInParenthesesAtPosition(hoverPos)) {
                        requestSignatureHelpAtTextCursor();
                        return true;
                    }
                }
            }

            // Restore the cursor state to what cursorForPosition returned for LSP query
            tc = cursorForPosition(viewportPos);
            tc.select(QTextCursor::WordUnderCursor);
            if (!tc.selectedText().trimmed().isEmpty()) {
                _hoverMousePos = tooltipPos;
                _hoverRequestFromTextCursor = false;
                _languageService->requestHover(hoverPos);
            }
            return true;
        }
        return QPlainTextEdit::event(e);
    }

    void keyPressEvent(QKeyEvent* e) override {
        markKeyboardInput();

        const bool isReturnKey = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
        const bool hasCommandModifier = e->modifiers().testFlag(Qt::ControlModifier)
            || e->modifiers().testFlag(Qt::AltModifier)
            || e->modifiers().testFlag(Qt::MetaModifier);
        if (isReturnKey && !hasCommandModifier && expandBlockMarkerAtCursor()) {
            if (_completer) {
                _completer->popup()->hide();
            }
            e->accept();
            return;
        }

        // Intercept Ctrl+Space or Alt+Space immediately at the start of the event
        const bool isShortcut = ((e->modifiers().testFlag(Qt::ControlModifier) || e->modifiers().testFlag(Qt::AltModifier)) && e->key() == Qt::Key_Space);
        if (isShortcut) {
            if (_completer) {
                QString completionPrefix = textUnderCursor();
                _currentCompletionPrefix = completionPrefix;
                _fuzzyProxyModel->setFilterPattern(completionPrefix);
                _completer->setCompletionPrefix(QString());
                if (completionPrefix.startsWith(QLatin1Char('@'))) {
                    _completionSourceModel->setStringList(_defaultWords);
                    _languageCompletionsActive = false;
                    showCompleterAtCursor();
                } else if (_languageService && _languageService->isInitialized()) {
                    _languageService->requestCompletion(textCursor().position(), completionPrefix, isInParentheses());
                } else if (!_languageService) {
                    _completionSourceModel->setStringList(_defaultWords);
                    _languageCompletionsActive = false;
                    showCompleterAtCursor();
                } else {
                    _completionSourceModel->setStringList({});
                    _completer->popup()->hide();
                }
            }
            e->accept();
            return;
        }

        // Tab-to-expand applies only at the unchanged completion anchor. A selection
        // always keeps the standard block-indentation contract.
        if (e->key() == Qt::Key_Tab && !(_completer && _completer->popup()->isVisible()) && _pendingExpansion.has_value()) {
            const QTextCursor cursor = textCursor();
            const PendingExpansion& expansion = _pendingExpansion.value();
            if (!isReadOnly() && !cursor.hasSelection()
                && cursor.position() == expansion.cursorPosition
                && document()->revision() == expansion.documentRevision) {
                applyPendingExpansion();
                e->accept();
                return;
            }
            _pendingExpansion.reset();
        }

        // Any non-Tab key clears pending expansion
        if (e->key() != Qt::Key_Tab) {
            _pendingExpansion.reset();
        }

        if (_completer && _completer->popup()->isVisible()) {
            switch (e->key()) {
            case Qt::Key_Enter:
            case Qt::Key_Return:
            case Qt::Key_Tab:
                if (e->key() == Qt::Key_Tab && expandCommonCompletionPrefix()) {
                    e->accept();
                    return;
                }
                commitCurrentCompletion();
                e->accept();
                return;
            case Qt::Key_Escape:
                _completer->popup()->hide();
                e->accept();
                return;
            case Qt::Key_Backtab:
                _completer->popup()->hide();
                break;
            default:
                break;
            }
        }

        if (!isReadOnly()
            && e->text() == QStringLiteral("}")
            && insertClosingBraceWithOutdent()) {
            if (_completer) {
                _completer->popup()->hide();
            }
            e->accept();
            return;
        }

        if (!isReadOnly() && !hasCommandModifier) {
            if (e->key() == Qt::Key_Tab) {
                indentAtCursor();
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_Backtab) {
                outdentAtCursor();
                e->accept();
                return;
            }
            if (isReturnKey) {
                insertInheritedIndentationLine();
                e->accept();
                return;
            }
        }

        QPlainTextEdit::keyPressEvent(e);

        if (!_completer) return;

        // Ignore modifier keys to prevent resetting the autocomplete model or sending redundant requests
        if (e->key() == Qt::Key_Shift ||
            e->key() == Qt::Key_Control ||
            e->key() == Qt::Key_Alt ||
            e->key() == Qt::Key_Meta ||
            e->key() == Qt::Key_CapsLock) {
            return;
        }

        const bool inParentheses = isInParentheses();

        if (e->text() == QStringLiteral(")")) {
            _lastSignatureLabel.clear();
            _lastParameterLabels.clear();
            _signatureHelpSuppressed = false;
            hideSignatureOverlay();
        } else if (e->text() == QStringLiteral("(")) {
            // Clear stale cache before requesting new signature
            // Prevents non-function parens (e.g. ternary, grouping) from showing old data
            _lastSignatureLabel.clear();
            _lastParameterLabels.clear();
            _signatureHelpSuppressed = false;
            hideSignatureOverlay();

            if (_languageService) {
                QTimer::singleShot(0, this, [this]() {
                    if (_languageService && isInParentheses()) {
                        _languageService->requestSignatureHelp(textCursor().position());
                    }
                });
            }
        } else if (e->text() == QStringLiteral(",") && _languageService && inParentheses) {
            _signatureHelpSuppressed = false;
            updateSignatureOverlay();

            QTimer::singleShot(0, this, [this]() {
                if (_languageService && isInParentheses()) {
                    _languageService->requestSignatureHelp(textCursor().position());
                }
            });
        } else if (inParentheses && !e->text().isEmpty()) {
            // Keep signature overlay visible while typing inside parentheses
        }

        // On '(' typed, request completions from clangd for function arguments
        if (e->text() == QStringLiteral("(")) {
            if (_languageService && _languageService->isInitialized()) {
                _languageService->requestCompletion(textCursor().position(), QString(), true);
            }
            return;
        }
        // Get the current line text up to the cursor
        QTextCursor tc = textCursor();
        QTextCursor tcLine = tc;
        tcLine.movePosition(QTextCursor::StartOfLine, QTextCursor::KeepAnchor);
        QString lineText = tcLine.selectedText();


        // Check if cursor is after a member access operator (. or ->)
        // Matches: variable.x, variable->x, func().x, func()->x
        static QRegularExpression memberAccessRegex(QStringLiteral("(?:\\w|\\)|\\])(?:\\.|->)(\\w*)$"));
        QRegularExpressionMatch memberMatch = memberAccessRegex.match(lineText);

        if (memberMatch.hasMatch()) {
            QString prefix = memberMatch.captured(1);
            _currentCompletionPrefix = prefix;
            _fuzzyProxyModel->setFilterPattern(prefix);
            _completer->setCompletionPrefix(QString());

            if (_languageService && _languageService->isInitialized()) {
                _languageService->requestCompletionImmediate(textCursor().position(), prefix, inParentheses);
            }
        } else {
            static QString eow("~!@#$%^&*()_+{}|:\"<>?,./;'[]\\-=");
            QString completionPrefix = textUnderCursor();

            const bool ctrlOrShift = e->modifiers().testFlag(Qt::ControlModifier) || e->modifiers().testFlag(Qt::ShiftModifier);
            if (ctrlOrShift && e->text().isEmpty()) {
                return;
            }

            const bool hasModifier = (e->modifiers() != Qt::NoModifier) && !ctrlOrShift;
            const bool isAtTrigger = completionPrefix.startsWith(QLatin1Char('@'));
            const bool inParentheses = isInParentheses();
            bool shouldHide = false;

            // Force autocompletion trigger on specific empty-prefix trigger characters
            bool forceTrigger = false;
            QString typedText = e->text();
            if (!typedText.isEmpty()) {
                if (typedText == QStringLiteral("<") || typedText == QStringLiteral("\"") || typedText == QStringLiteral("/")) {
                    if (lineText.contains(QStringLiteral("#include"))) {
                        forceTrigger = true;
                    }
                } else if (typedText == QStringLiteral("#") || typedText == QStringLiteral(":")) {
                    forceTrigger = true;
                } else if (typedText == QStringLiteral(" ")) {
                    QString trimmed = lineText.trimmed();
                    if (trimmed.endsWith(QStringLiteral("#include")) ||
                        trimmed.endsWith(QStringLiteral("using")) ||
                        trimmed.endsWith(QStringLiteral("namespace"))) {
                        forceTrigger = true;
                    }
                }
            }

            if (hasModifier || (e->text().isEmpty() && !forceTrigger)) {
                shouldHide = true;
            } else if (isAtTrigger) {
                if (completionPrefix.length() < 1) {
                    shouldHide = true;
                }
                QString eowWithoutAt = eow;
                eowWithoutAt.remove(QLatin1Char('@'));
                if (eowWithoutAt.contains(e->text().right(1))) {
                    shouldHide = true;
                }
            } else if (inParentheses) {
                if (e->text() == QStringLiteral(")")) {
                    shouldHide = true;
                }
            } else {
                const bool isScopeOp = completionPrefix.contains(QStringLiteral("::"));
                if (completionPrefix.length() < 1 && !forceTrigger) {
                    shouldHide = true;
                } else if (isScopeOp) {
                    // Inside a namespace prefix — keep popup open
                } else if (eow.contains(e->text().right(1)) && !forceTrigger) {
                    shouldHide = true;
                }
            }

            if (shouldHide) {
                _completer->popup()->hide();
                return;
            }

            if (isAtTrigger) {
                if (!canShowFallbackCompletions()) {
                    _completionSourceModel->setStringList({});
                    _completer->popup()->hide();
                    return;
                }
                // @ triggers always use local project API words
                if (_completionSourceModel) {
                    _completionSourceModel->setStringList(_defaultWords);
                    _languageCompletionsActive = false;
                }
                _currentCompletionPrefix = completionPrefix;
                _fuzzyProxyModel->setFilterPattern(completionPrefix);
                _completer->setCompletionPrefix(QString());
                showCompleterAtCursor();
            } else if (_languageService && _languageService->isInitialized()) {
                _languageService->requestCompletion(textCursor().position(), completionPrefix, inParentheses);
            }
        }

        // Move a just-typed or completed dialect directive into a trailing comment.
        moveDirectiveIntoComment();
    }

    // No keyReleaseEvent override needed — the custom QLabel overlay
    // does not auto-hide on key release like QToolTip does.

    void focusInEvent(QFocusEvent* e) override {
        if (_completer) {
            _completer->setWidget(this);
        }
        QPlainTextEdit::focusInEvent(e);
    }

    void focusOutEvent(QFocusEvent* e) override {
        if (_cursorHoverTimer) {
            _cursorHoverTimer->stop();
        }
        QToolTip::hideText();
        QPlainTextEdit::focusOutEvent(e);
    }

protected:
    void changeEvent(QEvent* e) override {
        QPlainTextEdit::changeEvent(e);
        if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) {
            document()->setDefaultFont(font());
            updateIndentationMetrics();
            updateLineNumberAreaWidth(0);
        }
    }

public:


private:
    static constexpr int IndentWidth = 4;

    QColor blockMarkerBackgroundForBlock(const int blockNumber) const {
        if (_dialect.blockMarkers.isEmpty()) {
            return {};
        }
        for (const QTextEdit::ExtraSelection& selection : extraSelections()) {
            if (selection.cursor.blockNumber() != blockNumber
                || !selection.format.property(QTextFormat::FullWidthSelection).toBool()) {
                continue;
            }
            const QColor color = selection.format.background().color();
            for (const CodeEditorBlockMarker& marker : _dialect.blockMarkers) {
                if (marker.background.isValid() && color == marker.background) {
                    return color;
                }
            }
        }
        return {};
    }

    struct PrefixRemoval {
        int position = 0;
        int length = 0;
    };

    static int visualColumn(const QString& text) {
        int column = 0;
        for (const QChar character : text) {
            if (character == QLatin1Char('\t')) {
                column += IndentWidth - (column % IndentWidth);
            } else {
                ++column;
            }
        }
        return column;
    }

    static int indentationRemovalLength(const QString& text) {
        int length = 0;
        int columns = 0;
        while (length < text.size() && columns < IndentWidth) {
            const QChar character = text.at(length);
            if (character == QLatin1Char(' ')) {
                ++columns;
                ++length;
            } else if (character == QLatin1Char('\t')) {
                columns += IndentWidth - (columns % IndentWidth);
                ++length;
            } else {
                break;
            }
        }
        return length;
    }

    void updateIndentationMetrics() {
        const qreal spaceWidth = QFontMetricsF(font()).horizontalAdvance(QLatin1Char(' '));
        setTabStopDistance(qMax<qreal>(1.0, spaceWidth * IndentWidth));
    }

    void insertSoftTab() {
        QTextCursor cursor = textCursor();
        const QString textBeforeCursor = cursor.block().text().left(cursor.positionInBlock());
        const int column = visualColumn(textBeforeCursor);
        const int spacesToNextStop = IndentWidth - (column % IndentWidth);
        cursor.insertText(QString(spacesToNextStop, QLatin1Char(' ')));
        setTextCursor(cursor);
    }

    void indentAtCursor() {
        const QTextCursor originalCursor = textCursor();
        if (!originalCursor.hasSelection()) {
            insertSoftTab();
            return;
        }

        const int selectionStart = originalCursor.selectionStart();
        const int selectionEnd = originalCursor.selectionEnd();
        QTextBlock firstBlock = document()->findBlock(selectionStart);
        QTextBlock lastBlock = document()->findBlock(selectionEnd);
        if (lastBlock.isValid() && lastBlock != firstBlock
            && selectionEnd == lastBlock.position()) {
            lastBlock = lastBlock.previous();
        }
        if (!firstBlock.isValid() || !lastBlock.isValid()) {
            return;
        }

        std::vector<int> insertionPositions;
        for (QTextBlock block = firstBlock; block.isValid(); block = block.next()) {
            insertionPositions.push_back(block.position());
            if (block == lastBlock) {
                break;
            }
        }

        QTextCursor editCursor(document());
        editCursor.beginEditBlock();
        for (auto it = insertionPositions.crbegin(); it != insertionPositions.crend(); ++it) {
            editCursor.setPosition(*it);
            editCursor.insertText(QString(IndentWidth, QLatin1Char(' ')));
        }
        editCursor.endEditBlock();

        int newSelectionStart = selectionStart;
        int newSelectionEnd = selectionEnd;
        for (const int position : insertionPositions) {
            if (position < selectionStart) {
                newSelectionStart += IndentWidth;
            }
            if (position <= selectionEnd) {
                newSelectionEnd += IndentWidth;
            }
        }

        QTextCursor restoredCursor(document());
        if (originalCursor.anchor() <= originalCursor.position()) {
            restoredCursor.setPosition(newSelectionStart);
            restoredCursor.setPosition(newSelectionEnd, QTextCursor::KeepAnchor);
        } else {
            restoredCursor.setPosition(newSelectionEnd);
            restoredCursor.setPosition(newSelectionStart, QTextCursor::KeepAnchor);
        }
        setTextCursor(restoredCursor);
    }

    static int positionAfterRemovals(
        const int originalPosition,
        const std::vector<PrefixRemoval>& removals) {
        int mappedPosition = originalPosition;
        for (const PrefixRemoval& removal : removals) {
            if (originalPosition <= removal.position) {
                continue;
            }
            mappedPosition -= qMin(removal.length, originalPosition - removal.position);
        }
        return mappedPosition;
    }

    void outdentAtCursor() {
        const QTextCursor originalCursor = textCursor();
        QTextBlock firstBlock;
        QTextBlock lastBlock;
        if (originalCursor.hasSelection()) {
            firstBlock = document()->findBlock(originalCursor.selectionStart());
            lastBlock = document()->findBlock(originalCursor.selectionEnd());
            if (lastBlock.isValid() && lastBlock != firstBlock
                && originalCursor.selectionEnd() == lastBlock.position()) {
                lastBlock = lastBlock.previous();
            }
        } else {
            firstBlock = originalCursor.block();
            lastBlock = firstBlock;
        }
        if (!firstBlock.isValid() || !lastBlock.isValid()) {
            return;
        }

        std::vector<PrefixRemoval> removals;
        for (QTextBlock block = firstBlock; block.isValid(); block = block.next()) {
            const int removalLength = indentationRemovalLength(block.text());
            if (removalLength > 0) {
                removals.push_back(PrefixRemoval{block.position(), removalLength});
            }
            if (block == lastBlock) {
                break;
            }
        }
        if (removals.empty()) {
            return;
        }

        QTextCursor editCursor(document());
        editCursor.beginEditBlock();
        for (auto it = removals.crbegin(); it != removals.crend(); ++it) {
            editCursor.setPosition(it->position);
            editCursor.setPosition(it->position + it->length, QTextCursor::KeepAnchor);
            editCursor.removeSelectedText();
        }
        editCursor.endEditBlock();

        const int newAnchor = positionAfterRemovals(originalCursor.anchor(), removals);
        const int newPosition = positionAfterRemovals(originalCursor.position(), removals);
        QTextCursor restoredCursor(document());
        restoredCursor.setPosition(newAnchor);
        restoredCursor.setPosition(newPosition, QTextCursor::KeepAnchor);
        setTextCursor(restoredCursor);
    }

    void insertInheritedIndentationLine() {
        QTextCursor cursor = textCursor();
        const int insertionPosition = cursor.hasSelection()
            ? cursor.selectionStart()
            : cursor.position();
        const QTextBlock block = document()->findBlock(insertionPosition);
        if (!block.isValid()) {
            cursor.insertText(QStringLiteral("\n"));
            setTextCursor(cursor);
            return;
        }

        const int positionInBlock = insertionPosition - block.position();
        const int inheritedLength = qMin(
            QCodeEditorDetail::leadingWhitespaceLength(block.text()),
            positionInBlock);
        const int inheritedColumns = visualColumn(block.text().left(inheritedLength));

        cursor.beginEditBlock();
        cursor.insertText(
            QLatin1Char('\n') + QString(inheritedColumns, QLatin1Char(' ')));
        cursor.endEditBlock();
        setTextCursor(cursor);
    }

    bool insertClosingBraceWithOutdent() {
        QTextCursor cursor = textCursor();
        const QTextBlock block = cursor.block();
        if (cursor.hasSelection() || !block.isValid()
            || cursor.positionInBlock() != block.text().size()
            || QCodeEditorDetail::leadingWhitespaceLength(block.text()) != block.text().size()) {
            return false;
        }

        const int removalLength = indentationRemovalLength(block.text());
        if (removalLength <= 0) {
            return false;
        }

        const int insertionPosition = cursor.position() - removalLength;
        cursor.beginEditBlock();
        cursor.setPosition(block.position());
        cursor.setPosition(block.position() + removalLength, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        cursor.setPosition(insertionPosition);
        cursor.insertText(QStringLiteral("}"));
        cursor.endEditBlock();
        setTextCursor(cursor);
        return true;
    }

    bool hasBlockCloserAfter(const QTextBlock& openerBlock, const QString& closer) const {
        for (QTextBlock block = openerBlock.next(); block.isValid(); block = block.next()) {
            if (block.text().trimmed() == closer) {
                return true;
            }
        }
        return false;
    }

    bool expandBlockMarker(QTextCursor* cursor, const QString& opener) {
        if (!cursor) {
            return false;
        }
        const QString closer = _dialect.closerForOpener(opener);
        const QTextBlock block = cursor->block();
        if (closer.isEmpty() || !block.isValid() || cursor->hasSelection()
            || cursor->position() != block.position() + block.text().length()
            || block.text().trimmed() != opener) {
            return false;
        }

        const QString blockText = block.text();
        int contentStart = 0;
        while (contentStart < blockText.length() && blockText.at(contentStart).isSpace()) {
            ++contentStart;
        }
        const QString baseIndent = blockText.left(contentStart);
        QString insertion = QLatin1Char('\n') + baseIndent;
        const int bodyPosition = cursor->position() + insertion.length();
        if (!hasBlockCloserAfter(block, closer)) {
            insertion += QLatin1Char('\n') + baseIndent + closer;
        }
        cursor->insertText(insertion);
        cursor->setPosition(bodyPosition);
        return true;
    }

    bool expandBlockMarkerAtCursor() {
        QTextCursor cursor = textCursor();
        const QString opener = cursor.block().text().trimmed();
        if (_dialect.closerForOpener(opener).isEmpty()) {
            return false;
        }

        cursor.beginEditBlock();
        const bool expanded = expandBlockMarker(&cursor, opener);
        cursor.endEditBlock();
        if (expanded) {
            setTextCursor(cursor);
        }
        return expanded;
    }

    void insertCompletion(const QString& completion) {
        if (_completer->widget() != this) {
            return;
        }
        const QString insertText = completionInsertText(completion);
        QTextCursor tc = textCursor();
        const bool replacesSelection = tc.hasSelection();

        // Get current line text up to the cursor to compute overlap
        QString lineText;
        if (!replacesSelection) {
            QTextCursor tcLine = tc;
            tcLine.movePosition(QTextCursor::StartOfLine, QTextCursor::KeepAnchor);
            lineText = tcLine.selectedText();
        }

        // Find the longest suffix of lineText that matches a prefix of insertText (case-insensitive)
        int deleteLength = 0;
        if (!replacesSelection) {
            int maxPossible = qMin(lineText.length(), insertText.length());
            for (int len = maxPossible; len >= 1; --len) {
                QString lineSuffix = lineText.right(len);
                QString insertPrefix = insertText.left(len);
                if (lineSuffix.compare(insertPrefix, Qt::CaseInsensitive) == 0) {
                    deleteLength = len;
                    break;
                }
            }
        }

        // Fallback to current completion prefix if no smart overlap is found
        if (!replacesSelection && deleteLength == 0 && !_currentCompletionPrefix.isEmpty()) {
            if (lineText.endsWith(_currentCompletionPrefix, Qt::CaseInsensitive)) {
                deleteLength = _currentCompletionPrefix.length();
            }
        }

        tc.beginEditBlock();
        if (replacesSelection) {
            tc.removeSelectedText();
        } else {
            tc.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, deleteLength);
            tc.removeSelectedText();
        }
        tc.insertText(insertText);
        const bool markerExpanded = expandBlockMarker(&tc, insertText);
        bool shouldRequestSignatureHelp = false;
        if (!markerExpanded && insertText.endsWith(QStringLiteral("()"))) {
            if (!_noParameterCompletions.contains(insertText)) {
                tc.movePosition(QTextCursor::Left);
                shouldRequestSignatureHelp = true;
            }
        }
        tc.endEditBlock();
        setTextCursor(tc);

        if (shouldRequestSignatureHelp && _languageService) {
            _lastSignatureLabel.clear();
            _lastParameterLabels.clear();
            _signatureHelpSuppressed = false;
            hideSignatureOverlay();
            QTimer::singleShot(0, this, [this]() {
                if (_languageService && isInParentheses()) {
                    _languageService->requestSignatureHelp(textCursor().position());
                }
            });
        }

        if (startsWithDirectiveToken(insertText)) {
            moveDirectiveIntoComment();
        }

        // Register pending tab-expansion if available
        registerExpansion(insertText);
    }

    void commitCurrentCompletion() {
        if (!_completer || !_completer->popup()->isVisible()) {
            return;
        }
        QModelIndex index = _completer->popup()->currentIndex();
        if (!index.isValid()) {
            index = _completer->completionModel()->index(0, 0);
        }
        if (!index.isValid()) {
            return;
        }
        insertCompletion(index.data(Qt::DisplayRole).toString());
        _completer->popup()->hide();
    }

    bool expandCommonCompletionPrefix() {
        if (!_completer || !_completer->popup()->isVisible()) {
            return false;
        }

        QAbstractItemModel* model = _completer->completionModel();
        if (!model || model->rowCount() < 2) {
            return false;
        }

        QStringList visibleCompletions;
        for (int row = 0; row < model->rowCount(); ++row) {
            visibleCompletions.append(model->index(row, 0).data(Qt::DisplayRole).toString());
        }

        QString commonPrefix = completionInsertText(visibleCompletions.first());
        for (int row = 1; row < visibleCompletions.size(); ++row) {
            const QString candidate = completionInsertText(visibleCompletions.at(row));
            int commonLen = 0;
            const int maxLen = qMin(commonPrefix.length(), candidate.length());
            while (commonLen < maxLen && commonPrefix.at(commonLen).toCaseFolded() == candidate.at(commonLen).toCaseFolded()) {
                ++commonLen;
            }
            commonPrefix.truncate(commonLen);
            if (commonPrefix.isEmpty()) {
                return false;
            }
        }

        const QString currentPrefix = _currentCompletionPrefix;
        if (commonPrefix.length() <= currentPrefix.length()
            || !commonPrefix.startsWith(currentPrefix, Qt::CaseInsensitive)) {
            return false;
        }

        QTextCursor tc = textCursor();
        tc.insertText(commonPrefix.mid(currentPrefix.length()));
        setTextCursor(tc);

        if (_completionSourceModel) {
            _completionSourceModel->setStringList(visibleCompletions);
        }
        _currentCompletionPrefix = commonPrefix;
        _fuzzyProxyModel->setFilterPattern(commonPrefix);
        _completer->setCompletionPrefix(QString());
        _completer->popup()->setCurrentIndex(_completer->completionModel()->index(0, 0));
        showCompleterAtCursor();
        return true;
    }

    void showCompleterAtCursor() {
        if (!_completer) {
            return;
        }
        QRect cr = cursorRect();
        cr.setWidth(_completer->popup()->sizeHintForColumn(0) + _completer->popup()->verticalScrollBar()->sizeHint().width());
        cr.translate(0, 4); // Adjust slightly downwards to avoid overlapping the cursor line
        _completer->complete(cr);
    }

    QString completionInsertText(const QString& completion) const {
        QString insertText = completion;
        const int kindStart = insertText.indexOf(QLatin1Char('\t'));
        if (kindStart >= 0) {
            insertText.truncate(kindStart);
        }
        return insertText;
    }

    QString textUnderCursor() const {
        QTextCursor tc = textCursor();
        tc.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
        const QString lineText = tc.selectedText();

        // Scan backwards: accept word chars, '::' scope operator, '@'
        int i = lineText.length() - 1;
        while (i >= 0) {
            const QChar ch = lineText.at(i);
            if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('@')) {
                --i;
            } else if (ch == QLatin1Char(':') && i > 0 && lineText.at(i - 1) == QLatin1Char(':')) {
                i -= 2; // consume '::'
            } else {
                break;
            }
        }
        return lineText.mid(i + 1);
    }


    /** @return True when text starts with one of the dialect's comment-directive tokens. */
    bool startsWithDirectiveToken(const QString& text) const {
        for (const CodeEditorCommentDirective& directive : _dialect.commentDirectives) {
            if (!directive.token.isEmpty() && text.startsWith(directive.token)) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Moves the first listed dialect directive found on the cursor line into a trailing `//` comment.
     * @note A directive already behind `//` stays untouched. The cursor lands inside the
     *       directive's argument parentheses when the argument form is present, else at line end.
     */
    void moveDirectiveIntoComment() {
        QTextCursor tc = textCursor();
        const QString lineText = tc.block().text();

        for (const CodeEditorCommentDirective& directive : _dialect.commentDirectives) {
            if (directive.token.isEmpty()) {
                continue;
            }
            const int index = lineText.indexOf(directive.token);
            if (index < 0) {
                continue;
            }

            const QString leftPart = lineText.left(index);
            const QString trimmedLeft = leftPart.trimmed();
            if (trimmedLeft.endsWith(QStringLiteral("//"))) {
                return;
            }

            QString argumentStem = directive.argumentPrefix;
            if (argumentStem.endsWith(QLatin1Char('('))) {
                argumentStem.chop(1);
            }
            const bool hasArgument = !argumentStem.isEmpty() && lineText.contains(argumentStem);

            QTextCursor writeCursor = tc;
            writeCursor.movePosition(QTextCursor::StartOfBlock);
            writeCursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, index);

            // Auto-insert a semicolon when the code part is missing one,
            // e.g. "int a = 5 @note" becomes "int a = 5; // @note".
            const bool needsSemicolon = !trimmedLeft.isEmpty()
                && !trimmedLeft.endsWith(QLatin1Char(';'))
                && !trimmedLeft.endsWith(QLatin1Char('{'))
                && !trimmedLeft.endsWith(QLatin1Char('}'));

            QString insertText;
            if (needsSemicolon) {
                insertText = QStringLiteral("; // ");
            } else if (!leftPart.isEmpty() && !leftPart.at(leftPart.length() - 1).isSpace()) {
                insertText = QStringLiteral(" // ");
            } else {
                insertText = QStringLiteral("// ");
            }

            writeCursor.insertText(insertText);

            QTextCursor newCursor = tc;
            const int argumentIndex = hasArgument
                ? newCursor.block().text().indexOf(directive.argumentPrefix)
                : -1;
            if (argumentIndex >= 0) {
                newCursor.movePosition(QTextCursor::StartOfBlock);
                newCursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor,
                                       argumentIndex + directive.argumentPrefix.length());
            } else {
                newCursor.movePosition(QTextCursor::EndOfBlock);
            }
            setTextCursor(newCursor);
            return;
        }
    }

    bool isInParenthesesAtPosition(int position) const {
        QTextBlock block = document()->findBlock(position);
        if (!block.isValid()) {
            return false;
        }
        QString textBefore = block.text().left(position - block.position());
        if (textBefore.contains(QLatin1String("//"))) {
            return false;
        }
        int openCount = textBefore.count(QLatin1Char('('));
        int closeCount = textBefore.count(QLatin1Char(')'));
        return openCount > closeCount;
    }

    bool isInParentheses() const {
        return isInParenthesesAtPosition(textCursor().position());
    }

    QString functionNameUnderCursor() const {
        QTextCursor tc = textCursor();
        int position = tc.position();
        QTextBlock block = tc.block();
        QString lineText = block.text();
        int posInBlock = position - block.position();

        // Scan backward to find the unmatched '('
        int parenDepth = 0;
        int openParenPos = -1;
        for (int i = posInBlock - 1; i >= 0; --i) {
            if (i >= lineText.length()) continue;
            QChar ch = lineText.at(i);
            if (ch == QLatin1Char(')')) {
                parenDepth++;
            } else if (ch == QLatin1Char('(')) {
                if (parenDepth > 0) {
                    parenDepth--;
                } else {
                    openParenPos = i;
                    break;
                }
            }
        }

        if (openParenPos < 0) {
            return {};
        }

        // Now scan backward from openParenPos to find the identifier
        int end = openParenPos;
        while (end > 0 && lineText.at(end - 1).isSpace()) {
            end--;
        }
        int start = end;
        while (start > 0) {
            QChar ch = lineText.at(start - 1);
            if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char(':')) {
                start--;
            } else {
                break;
            }
        }
        if (start < end) {
            return lineText.mid(start, end - start);
        }
        return {};
    }

    bool isFunctionCallNameAtPosition(int position) const {
        QTextBlock block = document()->findBlock(position);
        if (!block.isValid()) {
            return false;
        }

        const QString lineText = block.text();
        int pos = position - block.position();
        if (pos < 0 || pos > lineText.length()) {
            return false;
        }

        auto isIdentifierChar = [](QChar ch) {
            return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char(':');
        };

        if (pos == lineText.length() || !isIdentifierChar(lineText.at(pos))) {
            if (pos <= 0 || !isIdentifierChar(lineText.at(pos - 1))) {
                return false;
            }
            --pos;
        }

        int start = pos;
        while (start > 0 && isIdentifierChar(lineText.at(start - 1))) {
            --start;
        }

        int end = pos + 1;
        while (end < lineText.length() && isIdentifierChar(lineText.at(end))) {
            ++end;
        }

        while (end < lineText.length() && lineText.at(end).isSpace()) {
            ++end;
        }
        return end < lineText.length() && lineText.at(end) == QLatin1Char('(');
    }

    void requestSignatureHelpAtTextCursor() {
        _signatureHelpSuppressed = false;
        QToolTip::hideText();
        updateSignatureOverlay();
        if (_languageService && isInParentheses()) {
            _languageService->requestSignatureHelp(textCursor().position());
        }
    }

    bool isFunctionHoverDocumentation(const QString& html) const {
        static const QRegularExpression functionPrefix(
            QStringLiteral("<b>\\s*(?:function|method|constructor)\\b"),
            QRegularExpression::CaseInsensitiveOption);
        return functionPrefix.match(html).hasMatch();
    }

    void rebuildDefaultWords() {
        QStringList words = QCodeEditorDetail::defaultCompletionWords();
        if (_completionCatalog) {
            words += _completionCatalog();
        }
        words.removeDuplicates();
        QCodeEditorDetail::sortCompletionsSemantically(&words);
        _defaultWords = words;
        if (_completionSourceModel && canShowFallbackCompletions()
            && (!_languageCompletionsActive || _currentCompletionPrefix.startsWith(QLatin1Char('@')))) {
            _completionSourceModel->setStringList(_defaultWords);
        } else if (_completionSourceModel && !canShowFallbackCompletions()) {
            _completionSourceModel->setStringList({});
        }
    }

    bool canShowFallbackCompletions() const {
        return !_languageService || _languageService->isInitialized();
    }


    QWidget* lineNumberArea = nullptr;
    QSet<int> _errorLines;
    QCompleter* _completer = nullptr;
    QStringListModel* _completionSourceModel = nullptr;
    FuzzyFilterProxyModel* _fuzzyProxyModel = nullptr;
    CppHighlighter* _highlighter = nullptr;
    CompletionItemDelegate* _completionDelegate = nullptr;
    CodeEditorDialect _dialect;
    QStringList _defaultWords;
    CompletionCatalog _completionCatalog;
    HelpProvider _helpProvider;
    QSet<QString> _noParameterCompletions;
    QList<CodeEditorLanguageService::DiagnosticItem> _diagnostics;
    QString _currentCompletionPrefix;
    CodeEditorLanguageService* _languageService = nullptr;
    bool _languageCompletionsActive = false;
    bool _signatureHelpSuppressed = false;
    QString _lastSignatureLabel;
    QStringList _lastParameterLabels;
    QLabel* _signatureLabel = nullptr;
    std::optional<QPoint> _hoverMousePos;
    bool _hoverRequestFromTextCursor = false;
    QElapsedTimer _lastKeyboardInput;
    QTimer* _cursorHoverTimer = nullptr;
    QTimer* _renderDebounceTimer = nullptr;
    int _lastViewportTextWidth = -1;

    // Positions only: line/diagnostic/bracket feedback still updates synchronously.
    QPointer<QTextDocument> _occurrenceDocument;
    int _occurrenceRevision = -1;
    QString _occurrenceWord;
    std::vector<std::pair<int, int>> _occurrenceRanges;

    // Tab-to-expand snippet system
    struct PendingExpansion {
        QString textToInsert;
        int cursorOffset = 0; // relative to end of inserted text (negative = move left)
        int cursorPosition = -1;
        int documentRevision = -1;
    };
    std::optional<PendingExpansion> _pendingExpansion;

    void registerExpansion(const QString& completedText) {
        // A completed directive token arms its follow-up Tab expansion.
        for (const CodeEditorCommentDirective& directive : _dialect.commentDirectives) {
            if (!directive.token.isEmpty() && !directive.tabExpansion.isEmpty()
                && completedText == directive.token) {
                _pendingExpansion = PendingExpansion{
                    directive.tabExpansion,
                    directive.tabExpansionCursorOffset,
                    textCursor().position(),
                    document()->revision()};
                return;
            }
        }
        _pendingExpansion.reset();
    }

    void markKeyboardInput() {
        _lastKeyboardInput.restart();
    }

    bool isKeyboardHoverPriorityActive() const {
        constexpr qint64 mouseHoverLockoutMs = 2000;
        return _lastKeyboardInput.isValid() && _lastKeyboardInput.elapsed() < mouseHoverLockoutMs;
    }

    void triggerCursorHover() {
        if (!hasFocus()) return;
        if (_completer && _completer->popup()->isVisible()) {
            return;
        }

        QTextCursor tc = textCursor();
        int hoverPos = tc.position();

        // Check diagnostics first
        for (const auto& diag : _diagnostics) {
            if (hoverPos >= diag.startPos && hoverPos <= diag.endPos) {
                QPoint tooltipPos = tooltipAnchorBelowTextCursor(tc);
                QString toolTipHtml = QStringLiteral("<span style='color:#ef4444; font-weight:bold;'>Error: </span>%1")
                                          .arg(diag.message.toHtmlEscaped());
                QToolTip::showText(tooltipPos, toolTipHtml, this, QRect(), 60000);
                return;
            }
        }

        if (isCursorAtSignatureCommaBoundary()) {
            _signatureHelpSuppressed = false;
            updateSignatureOverlay();
            if (_languageService) {
                _languageService->requestSignatureHelp(textCursor().position());
            }
            return;
        }

        QTextBlock block = tc.block();
        QString lineText = block.text();

        tc.select(QTextCursor::WordUnderCursor);
        QString token = tc.selectedText().trimmed();
        if (token.isEmpty()) {
            return;
        }

        int selStart = tc.selectionStart();
        int blockPos = block.position();
        if (selStart > blockPos && selStart - blockPos - 1 < lineText.length()) {
            if (lineText.at(selStart - blockPos - 1) == QLatin1Char('@')) {
                token = QLatin1Char('@') + token;
            }
        }

        const QString docHtml = builtInHelpHtml(token, lineText);
        QPoint globalPos = viewport()->mapToGlobal(cursorRect().bottomLeft() + QPoint(0, 4));
        if (!docHtml.isEmpty()) {
            QToolTip::showText(globalPos, docHtml, window(), QRect(), 60000);
            return;
        }

        if (_languageService) {
            _hoverMousePos = globalPos;
            _hoverRequestFromTextCursor = true;
            _languageService->requestHover(hoverPos);
        }
    }

    void applyPendingExpansion() {
        if (!_pendingExpansion.has_value()) return;
        const PendingExpansion& exp = _pendingExpansion.value();
        QTextCursor tc = textCursor();
        tc.insertText(exp.textToInsert);
        if (exp.cursorOffset != 0) {
            tc.movePosition(exp.cursorOffset < 0 ? QTextCursor::Left : QTextCursor::Right,
                            QTextCursor::MoveAnchor, qAbs(exp.cursorOffset));
        }
        setTextCursor(tc);
        _pendingExpansion.reset();

        // The expanded directive may still sit outside a comment.
        moveDirectiveIntoComment();
    }

    int commaCountBeforeCursor() const {
        QTextCursor tc = textCursor();
        tc.movePosition(QTextCursor::StartOfLine, QTextCursor::KeepAnchor);
        const QString textBefore = tc.selectedText();
        int depth = 0;
        int commas = 0;
        for (const QChar& ch : textBefore) {
            if (ch == QLatin1Char('(')) {
                ++depth;
            } else if (ch == QLatin1Char(')')) {
                --depth;
            } else if (ch == QLatin1Char(',') && depth == 1) {
                ++commas;
            }
        }
        return commas;
    }

    bool hasWordUnderCursor() const {
        QTextCursor tc = textCursor();
        tc.select(QTextCursor::WordUnderCursor);
        return !tc.selectedText().trimmed().isEmpty();
    }

    bool isCursorAtSignatureCommaBoundary() const {
        if (hasWordUnderCursor()) {
            return false;
        }

        QTextCursor tc = textCursor();
        tc.movePosition(QTextCursor::StartOfLine, QTextCursor::KeepAnchor);
        const QString textBefore = tc.selectedText();

        int index = textBefore.length() - 1;
        while (index >= 0 && textBefore.at(index).isSpace()) {
            --index;
        }
        if (index < 0 || textBefore.at(index) != QLatin1Char(',')) {
            return false;
        }

        int depth = 0;
        for (int i = 0; i <= index; ++i) {
            const QChar ch = textBefore.at(i);
            if (ch == QLatin1Char('(')) {
                ++depth;
            } else if (ch == QLatin1Char(')')) {
                --depth;
            }
        }
        return depth > 0;
    }

    QString buildSignatureHtml(int activeParam) const {
        if (_lastSignatureLabel.isEmpty()) return {};

        // If we have individual parameter labels, build rich HTML with bolding
        if (!_lastParameterLabels.isEmpty()) {
            QString html = _lastSignatureLabel.toHtmlEscaped();
            // Bold the active parameter in the label by finding its text
            const int idx = qBound(0, activeParam, _lastParameterLabels.size() - 1);
            const QString paramText = _lastParameterLabels.at(idx);
            const QString escaped = paramText.toHtmlEscaped();
            // Find the parameter occurrence in the full label
            const int pos = html.indexOf(escaped);
            if (pos >= 0) {
                html = html.left(pos)
                     + QStringLiteral("<b>") + escaped + QStringLiteral("</b>")
                     + html.mid(pos + escaped.length());
            }
            return html;
        }

        // Fallback: split by commas within the parentheses and bold the active one
        const int parenOpen = _lastSignatureLabel.indexOf(QLatin1Char('('));
        const int parenClose = _lastSignatureLabel.lastIndexOf(QLatin1Char(')'));
        if (parenOpen < 0 || parenClose < 0 || parenClose <= parenOpen) {
            return _lastSignatureLabel.toHtmlEscaped();
        }

        const QString prefix = _lastSignatureLabel.left(parenOpen + 1);
        const QString suffix = _lastSignatureLabel.mid(parenClose);
        const QString paramsPart = _lastSignatureLabel.mid(parenOpen + 1, parenClose - parenOpen - 1);

        // Split respecting nested parens/templates
        QStringList params;
        int depth = 0;
        int start = 0;
        for (int i = 0; i < paramsPart.length(); ++i) {
            const QChar ch = paramsPart.at(i);
            if (ch == QLatin1Char('(') || ch == QLatin1Char('<')) ++depth;
            else if (ch == QLatin1Char(')') || ch == QLatin1Char('>')) --depth;
            else if (ch == QLatin1Char(',') && depth == 0) {
                params.append(paramsPart.mid(start, i - start));
                start = i + 1;
            }
        }
        params.append(paramsPart.mid(start));

        const int boldIdx = qBound(0, activeParam, params.size() - 1);
        QString html = prefix.toHtmlEscaped();
        for (int i = 0; i < params.size(); ++i) {
            if (i > 0) html += QStringLiteral(", ");
            const QString p = params.at(i).trimmed().toHtmlEscaped();
            if (i == boldIdx) {
                html += QStringLiteral("<b>") + p + QStringLiteral("</b>");
            } else {
                html += p;
            }
        }
        html += suffix.toHtmlEscaped();
        return html;
    }

    void updateSignatureOverlay() {
        if (!_signatureLabel) return;

        QString fnName = functionNameUnderCursor();
        bool match = false;
        if (isInParentheses() && !_lastSignatureLabel.isEmpty() && !fnName.isEmpty()) {
            int index = _lastSignatureLabel.indexOf(fnName);
            if (index >= 0) {
                bool beforeOk = (index == 0 || !_lastSignatureLabel.at(index - 1).isLetterOrNumber());
                int afterIndex = index + fnName.length();
                bool afterOk = (afterIndex >= _lastSignatureLabel.length() || !_lastSignatureLabel.at(afterIndex).isLetterOrNumber());
                if (beforeOk && afterOk) {
                    match = true;
                }
            }
        }

        if (match) {
            const int activeParam = commaCountBeforeCursor();
            const QString html = buildSignatureHtml(activeParam);
            QToolTip::hideText();

            // Use the full viewport width so the label doesn't shrink too narrow
            const int labelW = viewport()->width();
            _signatureLabel->setFixedWidth(labelW);
            _signatureLabel->setText(html);
            _signatureLabel->adjustSize();

            // Anchor to the viewport left edge, positioned above the current line.
            QPoint topLeft = viewport()->mapToGlobal(QPoint(0, 0));
            QRect cr = cursorRect();
            QPoint cursorGlobal = viewport()->mapToGlobal(cr.topLeft());
            int y = cursorGlobal.y() - _signatureLabel->height() - 2;
            _signatureLabel->move(topLeft.x(), y);
            if (!_signatureLabel->isVisible()) {
                _signatureLabel->show();
                _signatureLabel->raise();
            }
        } else {
            hideSignatureOverlay();
        }
    }

    void hideSignatureOverlay() {
        if (_signatureLabel) {
            _signatureLabel->hide();
        }
    }

    QString builtInHelpHtml(const QString& token, const QString& lineText) const {
        if (!_helpProvider) {
            return {};
        }
        return _helpProvider(token, lineText);
    }

    QPoint tooltipAnchorBelowCursor() const {
        return tooltipAnchorBelowTextCursor(textCursor());
    }

    QPoint tooltipAnchorBelowTextCursor(const QTextCursor& cursor) const {
        return viewport()->mapToGlobal(cursorRect(cursor).bottomLeft() + QPoint(0, 4));
    }
};

inline LineNumberArea::LineNumberArea(QCodeEditor* editor) : QWidget(editor), codeEditor(editor) {
    setObjectName(QStringLiteral("CodeEditorLineNumberArea"));
}

inline QSize LineNumberArea::sizeHint() const {
    return QSize(codeEditor->lineNumberAreaWidth() + 8, 0);
}

inline void LineNumberArea::paintEvent(QPaintEvent* event) {
    codeEditor->lineNumberAreaPaintEvent(event);
}
