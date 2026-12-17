#include "CodeDecorations.h"

#include "CodeDocumentBridge.h"
#include "CodePalette.h"

#include <QAbstractTextDocumentLayout>
#include <QPainter>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>

#include <algorithm>
#include <utility>

CodeDecorations::CodeDecorations(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAntialiasing(true);
}

void CodeDecorations::setTextDocument(QQuickTextDocument* document) {
    if (quickDocument_ == document) {
        return;
    }
    if (document_) {
        disconnect(document_, nullptr, this, nullptr);
        if (auto* layout = document_->documentLayout()) {
            disconnect(layout, nullptr, this, nullptr);
        }
    }
    quickDocument_ = document;
    document_ = document ? document->textDocument() : nullptr;
    if (document_) {
        connect(document_, &QTextDocument::contentsChanged, this, [this] { update(); });
        connect(document_, &QTextDocument::blockCountChanged, this, [this] { update(); });
        connect(document_, &QTextDocument::documentLayoutChanged, this, [this] {
            if (auto* layout = document_->documentLayout()) {
                connect(layout, &QAbstractTextDocumentLayout::update, this, [this] { update(); });
                connect(layout, &QAbstractTextDocumentLayout::documentSizeChanged, this, [this] { update(); });
            }
        });
        if (auto* layout = document_->documentLayout()) {
            connect(layout, &QAbstractTextDocumentLayout::update, this, [this] { update(); });
            connect(layout, &QAbstractTextDocumentLayout::documentSizeChanged, this, [this] { update(); });
        }
    }
    update();
    emit textDocumentChanged();
}

void CodeDecorations::setDocumentBridge(CodeDocumentBridge* bridge) {
    if (bridge_ == bridge) {
        return;
    }
    if (bridge_) {
        disconnect(bridge_, nullptr, this, nullptr);
    }
    bridge_ = bridge;
    if (bridge_) {
        connect(bridge_, &CodeDocumentBridge::revisionChanged, this, [this] { update(); });
        connect(bridge_, &CodeDocumentBridge::diagnosticsChanged, this, [this] { update(); });
        connect(bridge_, &CodeDocumentBridge::currentSlotChanged, this, [this] { update(); });
    }
    update();
    emit documentBridgeChanged();
}

void CodeDecorations::setPalette(CodePalette* palette) {
    if (palette_ == palette) {
        return;
    }
    if (palette_) {
        disconnect(palette_, nullptr, this, nullptr);
    }
    palette_ = palette;
    if (palette_) {
        connect(palette_, &CodePalette::paletteChanged, this, [this] { update(); });
    }
    update();
    emit paletteChanged();
}

void CodeDecorations::setContentY(qreal y) {
    if (qFuzzyCompare(contentY_ + 1.0, y + 1.0)) {
        return;
    }
    contentY_ = y;
    update();
    emit contentYChanged();
}

void CodeDecorations::setCaretPosition(int position) {
    if (caretPosition_ == position) {
        return;
    }
    caretPosition_ = position;
    update();
    emit caretPositionChanged();
}

void CodeDecorations::setReadOnly(bool readOnly) {
    if (readOnly_ == readOnly) {
        return;
    }
    readOnly_ = readOnly;
    update();
    emit readOnlyChanged();
}

std::vector<CodeDecorations::RowDeco> CodeDecorations::computeRows() {
    std::vector<RowDeco> rows;
    if (!document_) {
        return rows;
    }
    QAbstractTextDocumentLayout* layout = document_->documentLayout();
    if (!layout) {
        return rows;
    }
    const int hit = layout->hitTest(QPointF(1.0, contentY_), Qt::FuzzyHit);
    QTextBlock block = hit >= 0 ? document_->findBlock(hit) : document_->begin();
    if (block.previous().isValid()) {
        block = block.previous();
    }
    // Visible visual rows first; classification only covers these lines.
    struct VisibleRow {
        int blockNumber;
        qreal y;
        qreal height;
        int blockPosition;
        int lineIndexInBlock;
    };
    std::vector<VisibleRow> visible;
    for (; block.isValid(); block = block.next()) {
        const QTextLayout* textLayout = block.layout();
        if (!textLayout) {
            continue;
        }
        const qreal top = textLayout->position().y() - contentY_;
        if (top > height()) {
            break;
        }
        for (int i = 0; i < textLayout->lineCount(); ++i) {
            const QTextLine line = textLayout->lineAt(i);
            const qreal y = top + line.y();
            if (y + line.height() < 0.0) {
                continue;
            }
            if (y > height()) {
                break;
            }
            visible.push_back(VisibleRow{block.blockNumber(), y, line.height(), block.position(), i});
        }
    }
    if (visible.empty()) {
        return rows;
    }
    const int firstLine = visible.front().blockNumber;
    const int lastLine = visible.back().blockNumber;
    const std::vector<CodeDocumentBridge::DecorationLineInfo> infos =
        bridge_ ? bridge_->decorationLines(firstLine, lastLine, caretPosition_, readOnly_)
                : std::vector<CodeDocumentBridge::DecorationLineInfo>{};
    const auto occurrences = bridge_ ? bridge_->occurrencesInLines(firstLine, lastLine, caretPosition_)
                                     : std::vector<builder::contracts::Utf16Range>{};

    rows.reserve(visible.size());
    for (const VisibleRow& row : visible) {
        RowDeco deco;
        deco.blockNumber = row.blockNumber;
        deco.y = row.y;
        deco.height = row.height;
        deco.blockPosition = row.blockPosition;
        deco.lineIndexInBlock = row.lineIndexInBlock;
        if (bridge_ && row.blockNumber >= firstLine && row.blockNumber <= lastLine
            && static_cast<size_t>(row.blockNumber - firstLine) < infos.size()) {
            const auto& info = infos[static_cast<size_t>(row.blockNumber - firstLine)];
            deco.marker = info.marker;
            deco.error = info.error;
            deco.current = info.current;
        }
        const int blockEnd = row.blockPosition + document_->findBlockByNumber(row.blockNumber).text().size();
        for (const auto& range : occurrences) {
            const int start = static_cast<int>(range.start);
            const int end = static_cast<int>(range.end);
            if (start < blockEnd && end > row.blockPosition) {
                deco.occurrences.emplace_back(start, end);
            }
        }
        rows.push_back(std::move(deco));
    }
    return rows;
}

QVariantList CodeDecorations::refreshDecorations() {
    const std::vector<RowDeco> rows = computeRows();
    paintedRows_ = static_cast<int>(rows.size());
    emit painted();
    update();
    QVariantList result;
    for (const RowDeco& row : rows) {
        QVariantList occurrences;
        for (const auto& [start, end] : row.occurrences) {
            occurrences.push_back(QVariantList{start, end});
        }
        result.push_back(QVariantMap{{QStringLiteral("line"), row.blockNumber},
                                     {QStringLiteral("y"), row.y},
                                     {QStringLiteral("height"), row.height},
                                     {QStringLiteral("marker"), row.marker},
                                     {QStringLiteral("error"), row.error},
                                     {QStringLiteral("current"), row.current},
                                     {QStringLiteral("occurrences"), occurrences}});
    }
    return result;
}

void CodeDecorations::paint(QPainter* painter) {
    const std::vector<RowDeco> rows = computeRows();
    paintedRows_ = static_cast<int>(rows.size());
    auto fill = [&](const QRectF& rect, const QColor& color) {
        if (color.isValid() && rect.width() > 0.0 && rect.height() > 0.0) {
            painter->fillRect(rect, color);
        }
    };
    for (const RowDeco& row : rows) {
        const QRectF fullWidth(0.0, row.y, width(), row.height);
        if (!palette_) {
            continue;
        }
        if (row.marker >= 0) {
            fill(fullWidth, palette_->markerLine(row.marker));
        }
        if (row.current) {
            fill(fullWidth, palette_->currentLine());
        }
        if (row.error) {
            fill(fullWidth, palette_->errorLine());
        }
        if (!row.occurrences.empty()) {
            const QTextBlock block = document_->findBlockByNumber(row.blockNumber);
            const QTextLayout* textLayout = block.layout();
            if (!textLayout || row.lineIndexInBlock >= textLayout->lineCount()) {
                continue;
            }
            const QTextLine line = textLayout->lineAt(row.lineIndexInBlock);
            const int lineStart = line.textStart();
            const int lineEnd = lineStart + line.textLength();
            for (const auto& [start, end] : row.occurrences) {
                const int relStart = std::max(lineStart, start - row.blockPosition);
                const int relEnd = std::min(lineEnd, end - row.blockPosition);
                if (relEnd <= relStart) {
                    continue;
                }
                const qreal x1 = line.x() + line.cursorToX(relStart - lineStart);
                const qreal x2 = line.x() + line.cursorToX(relEnd - lineStart);
                fill(QRectF(x1, row.y, x2 - x1, row.height), palette_->occurrence());
            }
        }
    }
    emit painted();
}
