#pragma once

#include "CodeDocumentBridge.h"

#include <QColor>
#include <QFont>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QQuickTextDocument>
#include <QtQml/qqmlregistration.h>

class QTextDocument;

// Line-number gutter mapped from the view's QTextLayout rows: logical lines
// show their number, wrapped continuation rows show '|'. Error lines use
// the error color/background, marker-region lines the marker background,
// and the current line number is bold.
class CodeGutter : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument* textDocument READ textDocument WRITE setTextDocument NOTIFY textDocumentChanged)
    Q_PROPERTY(CodeDocumentBridge* documentBridge READ documentBridge WRITE setDocumentBridge NOTIFY documentBridgeChanged)
    Q_PROPERTY(qreal contentY READ contentY WRITE setContentY NOTIFY contentYChanged)
    Q_PROPERTY(int caretPosition READ caretPosition WRITE setCaretPosition NOTIFY caretPositionChanged)
    Q_PROPERTY(bool readOnly READ readOnly WRITE setReadOnly NOTIFY caretPositionChanged)
    Q_PROPERTY(QFont font READ font WRITE setFont NOTIFY fontChanged)
    Q_PROPERTY(QColor lineNumberColor MEMBER lineNumberColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor continuationColor MEMBER continuationColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor backgroundColor MEMBER backgroundColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor borderColor MEMBER borderColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor currentLineColor MEMBER currentLineColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor errorColor MEMBER errorColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor errorLineColor MEMBER errorLineColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor marker0Background MEMBER marker0Background_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor marker1Background MEMBER marker1Background_ NOTIFY colorsChanged)
    Q_PROPERTY(int paintedRows READ paintedRows NOTIFY painted)

public:
    explicit CodeGutter(QQuickItem* parent = nullptr);
    void paint(QPainter* painter) override;

    QQuickTextDocument* textDocument() const { return quickDocument_; }
    void setTextDocument(QQuickTextDocument* document);
    CodeDocumentBridge* documentBridge() const { return bridge_.data(); }
    void setDocumentBridge(CodeDocumentBridge* bridge);
    qreal contentY() const { return contentY_; }
    void setContentY(qreal y);
    int caretPosition() const { return caretPosition_; }
    void setCaretPosition(int position);
    bool readOnly() const { return readOnly_; }
    void setReadOnly(bool readOnly);
    QFont font() const { return font_; }
    void setFont(const QFont& font);
    int paintedRows() const { return paintedRows_; }

    // Rows visible for the current contentY: (y, label) pairs, for tests.
    Q_INVOKABLE QVariantList visibleRows() const;

signals:
    void textDocumentChanged();
    void documentBridgeChanged();
    void contentYChanged();
    void caretPositionChanged();
    void fontChanged();
    void colorsChanged();
    void painted();

private:
    template <typename Fn> void forEachVisibleRow(Fn&& fn) const;
    void updateWidth();

    QPointer<QQuickTextDocument> quickDocument_;
    QPointer<QTextDocument> document_;
    QPointer<CodeDocumentBridge> bridge_;
    qreal contentY_ = 0.0;
    int caretPosition_ = -1;
    bool readOnly_ = false;
    QFont font_;
    QColor lineNumberColor_ = QColor(0x80, 0x80, 0x80);
    QColor continuationColor_ = QColor(0xb0, 0xb0, 0xb0);
    QColor backgroundColor_ = Qt::white;
    QColor borderColor_ = QColor(0xe0, 0xe0, 0xe0);
    QColor currentLineColor_ = QColor(0x00, 0x45, 0x7c);
    QColor errorColor_ = QColor(0xdc, 0x26, 0x26);
    QColor errorLineColor_ = QColor(0xff, 0xeb, 0xeb);
    QColor marker0Background_;
    QColor marker1Background_;
    int digits_ = 0;
    int paintedRows_ = 0;
};
