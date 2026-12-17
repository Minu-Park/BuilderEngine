#pragma once

#include "CodeDocumentBridge.h"
#include "CodePalette.h"

#include <QPointer>
#include <QQuickPaintedItem>
#include <QQuickTextDocument>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <utility>
#include <vector>

// Full-width line decorations painted behind the TextEdit text for the
// visible rows only: block-marker regions, the current line (unless
// read-only), error lines and caret-word occurrences. Classification and
// occurrence lookup are the bridge/engine work (counted there); this item
// only maps visible layout rows to paints.
class CodeDecorations : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument* textDocument READ textDocument WRITE setTextDocument NOTIFY textDocumentChanged)
    Q_PROPERTY(CodeDocumentBridge* documentBridge READ documentBridge WRITE setDocumentBridge NOTIFY documentBridgeChanged)
    Q_PROPERTY(CodePalette* editorPalette READ palette WRITE setPalette NOTIFY paletteChanged)
    Q_PROPERTY(qreal contentY READ contentY WRITE setContentY NOTIFY contentYChanged)
    Q_PROPERTY(int caretPosition READ caretPosition WRITE setCaretPosition NOTIFY caretPositionChanged)
    Q_PROPERTY(bool readOnly READ readOnly WRITE setReadOnly NOTIFY readOnlyChanged)
    Q_PROPERTY(int paintedRows READ paintedRows NOTIFY painted)

public:
    explicit CodeDecorations(QQuickItem* parent = nullptr);
    void paint(QPainter* painter) override;

    QQuickTextDocument* textDocument() const { return quickDocument_; }
    void setTextDocument(QQuickTextDocument* document);
    CodeDocumentBridge* documentBridge() const { return bridge_.data(); }
    void setDocumentBridge(CodeDocumentBridge* bridge);
    CodePalette* palette() const { return palette_.data(); }
    void setPalette(CodePalette* palette);
    qreal contentY() const { return contentY_; }
    void setContentY(qreal y);
    int caretPosition() const { return caretPosition_; }
    void setCaretPosition(int position);
    bool readOnly() const { return readOnly_; }
    void setReadOnly(bool readOnly);
    int paintedRows() const { return paintedRows_; }

    // Recomputes the visible decorations (the same work paint() does) and
    // returns them for tests: {line, y, marker, error, current, occurrences}.
    Q_INVOKABLE QVariantList refreshDecorations();

signals:
    void textDocumentChanged();
    void documentBridgeChanged();
    void paletteChanged();
    void contentYChanged();
    void caretPositionChanged();
    void readOnlyChanged();
    void painted();

private:
    struct RowDeco {
        int blockNumber = -1;
        qreal y = 0;
        qreal height = 0;
        int marker = -1;
        bool error = false;
        bool current = false;
        int blockPosition = 0;
        int lineIndexInBlock = 0;
        std::vector<std::pair<int, int>> occurrences; // UTF-16 ranges in this block
    };
    std::vector<RowDeco> computeRows();

    QPointer<QQuickTextDocument> quickDocument_;
    QPointer<QTextDocument> document_;
    QPointer<CodeDocumentBridge> bridge_;
    QPointer<CodePalette> palette_;
    qreal contentY_ = 0.0;
    int caretPosition_ = -1;
    bool readOnly_ = false;
    int paintedRows_ = 0;
};
