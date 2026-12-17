#include "CodeGutter.h"

#include "CodeDocumentBridge.h"

#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>
#include <QPainter>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>

CodeGutter::CodeGutter(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    connect(this, &CodeGutter::colorsChanged, this, [this] { update(); });
}

void CodeGutter::setDocumentBridge(CodeDocumentBridge* bridge) {
    if (bridge_ == bridge) {
        return;
    }
    if (bridge_) {
        disconnect(bridge_, nullptr, this, nullptr);
    }
    bridge_ = bridge;
    if (bridge_) {
        connect(bridge_, &CodeDocumentBridge::diagnosticsChanged, this, [this] { update(); });
        connect(bridge_, &CodeDocumentBridge::revisionChanged, this, [this] { update(); });
        connect(bridge_, &CodeDocumentBridge::currentSlotChanged, this, [this] { update(); });
    }
    update();
    emit documentBridgeChanged();
}

void CodeGutter::setCaretPosition(int position) {
    if (caretPosition_ == position) {
        return;
    }
    caretPosition_ = position;
    update();
    emit caretPositionChanged();
}

void CodeGutter::setReadOnly(bool readOnly) {
    if (readOnly_ == readOnly) {
        return;
    }
    readOnly_ = readOnly;
    update();
    emit caretPositionChanged();
}

void CodeGutter::setTextDocument(QQuickTextDocument* document) {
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
        connect(document_, &QTextDocument::blockCountChanged, this, [this] { updateWidth(); update(); });
        connect(document_, &QTextDocument::contentsChanged, this, [this] { update(); });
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
    updateWidth();
    update();
    emit textDocumentChanged();
}

void CodeGutter::setContentY(qreal y) {
    if (qFuzzyCompare(contentY_ + 1.0, y + 1.0)) {
        return;
    }
    contentY_ = y;
    update();
    emit contentYChanged();
}

void CodeGutter::setFont(const QFont& font) {
    font_ = font;
    updateWidth();
    update();
    emit fontChanged();
}

void CodeGutter::updateWidth() {
    const int blocks = document_ ? document_->blockCount() : 1;
    const int digits = std::max(2, static_cast<int>(QString::number(blocks).size()));
    if (digits == digits_) {
        return;
    }
    digits_ = digits;
    const QFontMetricsF metrics(font_);
    // number + 8px right inset, matching lineNumberAreaWidth() + 8 spacing.
    setImplicitWidth(std::ceil(metrics.horizontalAdvance(QLatin1Char('9')) * digits_) + 16.0);
}

template <typename Fn> void CodeGutter::forEachVisibleRow(Fn&& fn) const {
    if (!document_) {
        return;
    }
    QAbstractTextDocumentLayout* layout = document_->documentLayout();
    const int hit = layout->hitTest(QPointF(1.0, contentY_), Qt::FuzzyHit);
    QTextBlock block = hit >= 0 ? document_->findBlock(hit) : document_->begin();
    if (block.previous().isValid()) {
        block = block.previous();
    }
    int number = block.blockNumber() + 1;
    for (; block.isValid(); block = block.next(), ++number) {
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
            fn(y, line.ascent(), line.height(), number - 1,
               i == 0 ? QString::number(number) : QStringLiteral("|"));
        }
    }
}

QVariantList CodeGutter::visibleRows() const {
    QVariantList rows;
    forEachVisibleRow([&](qreal y, qreal, qreal, int, const QString& label) {
        rows.push_back(QVariantList{y, label});
    });
    return rows;
}

void CodeGutter::paint(QPainter* painter) {
    painter->fillRect(boundingRect(), backgroundColor_);
    painter->setFont(font_);
    const QFontMetricsF metrics(font_);
    const qreal right = width() - 8.0;
    const int currentBlock = (!readOnly_ && caretPosition_ >= 0 && document_)
        ? document_->findBlock(caretPosition_).blockNumber()
        : -1;
    int rows = 0;
    forEachVisibleRow([&](qreal y, qreal ascent, qreal rowHeight, int blockNumber, const QString& label) {
        const bool isError = bridge_ && bridge_->isErrorLine(blockNumber);
        const bool isCurrent = blockNumber == currentBlock;
        const int marker = bridge_ ? bridge_->markerRegionAtLine(blockNumber) : -1;
        const QColor rowBackground = isError ? errorLineColor_
            : marker == 0                                        ? marker0Background_
            : marker == 1                                        ? marker1Background_
                                                                 : QColor();
        if (rowBackground.isValid()) {
            painter->fillRect(QRectF(0.0, y, width(), rowHeight), rowBackground);
        }
        if (label == QStringLiteral("|")) {
            painter->setPen(continuationColor_);
            painter->setFont(font_);
        } else if (isError) {
            painter->setPen(errorColor_);
            QFont bold = font_;
            bold.setBold(true);
            painter->setFont(bold);
        } else if (isCurrent) {
            painter->setPen(currentLineColor_);
            QFont bold = font_;
            bold.setBold(true);
            painter->setFont(bold);
        } else {
            painter->setPen(lineNumberColor_);
            painter->setFont(font_);
        }
        const qreal x = right - metrics.horizontalAdvance(label);
        painter->drawText(QPointF(x, y + ascent), label);
        ++rows;
    });
    painter->setPen(borderColor_);
    painter->setFont(font_);
    painter->drawLine(QPointF(width() - 0.5, 0), QPointF(width() - 0.5, height()));
    paintedRows_ = rows;
    emit painted();
}
