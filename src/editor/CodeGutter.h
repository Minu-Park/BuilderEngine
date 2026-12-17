#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QFont>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QQuickTextDocument>
#include <QtQml/qqmlregistration.h>

class QTextDocument;

// Line-number gutter mapped from the view's QTextLayout rows: logical lines
// show their number, wrapped continuation rows show '|'.
class CodeGutter : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument* textDocument READ textDocument WRITE setTextDocument NOTIFY textDocumentChanged)
    Q_PROPERTY(qreal contentY READ contentY WRITE setContentY NOTIFY contentYChanged)
    Q_PROPERTY(QFont font READ font WRITE setFont NOTIFY fontChanged)
    Q_PROPERTY(QColor lineNumberColor MEMBER lineNumberColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor continuationColor MEMBER continuationColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor backgroundColor MEMBER backgroundColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor borderColor MEMBER borderColor_ NOTIFY colorsChanged)
    Q_PROPERTY(int paintedRows READ paintedRows NOTIFY painted)
    Q_PROPERTY(qreal lastPaintMs READ lastPaintMs NOTIFY painted)

public:
    explicit CodeGutter(QQuickItem* parent = nullptr);
    void paint(QPainter* painter) override;

    QQuickTextDocument* textDocument() const { return quickDocument_; }
    void setTextDocument(QQuickTextDocument* document);
    qreal contentY() const { return contentY_; }
    void setContentY(qreal y);
    QFont font() const { return font_; }
    void setFont(const QFont& font);
    int paintedRows() const { return paintedRows_; }
    qreal lastPaintMs() const { return lastPaintMs_; }

    // Rows visible for the current contentY: (y, label) pairs, for tests.
    Q_INVOKABLE QVariantList visibleRows() const;

signals:
    void textDocumentChanged();
    void contentYChanged();
    void fontChanged();
    void colorsChanged();
    void painted();

private:
    template <typename Fn> void forEachVisibleRow(Fn&& fn) const;
    void updateWidth();

    QPointer<QQuickTextDocument> quickDocument_;
    QPointer<QTextDocument> document_;
    qreal contentY_ = 0.0;
    QFont font_;
    QColor lineNumberColor_ = QColor(0x80, 0x80, 0x80);
    QColor continuationColor_ = QColor(0xb0, 0xb0, 0xb0);
    QColor backgroundColor_ = Qt::white;
    QColor borderColor_ = QColor(0xe0, 0xe0, 0xe0);
    int digits_ = 0;
    int paintedRows_ = 0;
    qreal lastPaintMs_ = 0.0;
};
