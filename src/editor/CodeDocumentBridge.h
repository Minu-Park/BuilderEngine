#pragma once

#include "builder/engine/document.hpp"

#include <QObject>
#include <QPointer>
#include <QQuickTextDocument>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <vector>

class QTextDocument;
class QTextBlock;
class CodeHighlighter;

// Presentation binding between one QML TextEdit and the native document core.
//
// Authority rule: the native builder::engine::Document is the only
// canonical text and the only undo/redo history. The QTextDocument behind the
// TextEdit is a projection: its own undo stack is disabled; command keys run
// native commands whose minimal patches are projected into the view; ordinary
// typing, paste, cut and IME commits arrive through contentsChange and are
// forwarded to the core as revision-checked edits. IME preedit lives only in
// the view's layout and never reaches the core.
class CodeDocumentBridge : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument* textDocument READ textDocument WRITE setTextDocument NOTIFY textDocumentChanged)
    Q_PROPERTY(qreal viewportWidth READ viewportWidth WRITE setViewportWidth NOTIFY viewportWidthChanged)
    Q_PROPERTY(int currentSlot READ currentSlot NOTIFY currentSlotChanged)
    Q_PROPERTY(qulonglong revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(int resyncCount READ resyncCount NOTIFY statsChanged)
    Q_PROPERTY(int fullLoadCount READ fullLoadCount NOTIFY statsChanged)
    Q_PROPERTY(int maxForwardedUnits READ maxForwardedUnits NOTIFY statsChanged)
    Q_PROPERTY(qint64 indentVisitedBlocks READ indentVisitedBlocks NOTIFY statsChanged)

public:
    explicit CodeDocumentBridge(QObject* parent = nullptr);
    ~CodeDocumentBridge() override;

    QQuickTextDocument* textDocument() const { return quickDocument_; }
    void setTextDocument(QQuickTextDocument* document);
    qreal viewportWidth() const { return viewportWidth_; }
    void setViewportWidth(qreal width);
    int currentSlot() const { return current_; }
    qulonglong revision() const;
    int resyncCount() const { return resyncCount_; }
    int fullLoadCount() const { return fullLoadCount_; }
    int maxForwardedUnits() const { return maxForwardedUnits_; }
    // Blocks whose hanging indent was recomputed since resetStats().
    qint64 indentVisitedBlocks() const { return indentVisitedBlocks_; }

    // Returns true when the key was consumed as a native command.
    Q_INVOKABLE bool handleKey(int key, int modifiers, const QString& text,
                               int selectionStart, int selectionEnd, int cursorPosition);
    // Replaces the current document (new history) and projects it fully.
    Q_INVOKABLE void loadText(const QString& text);
    Q_INVOKABLE int addDocument(const QString& text);
    Q_INVOKABLE void switchToDocument(int slot, int selectionStart = 0, int selectionEnd = 0,
                                      int cursorPosition = 0);
    // External (API/agent) edit in UTF-16 units: core first, then projected.
    Q_INVOKABLE bool externalEdit(int start, int end, const QString& replacement);
    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();
    Q_INVOKABLE int undoDepth() const;
    Q_INVOKABLE QString coreText() const;
    Q_INVOKABLE bool viewMatchesCore() const;
    Q_INVOKABLE void resetStats();
    Q_INVOKABLE qint64 highlightedBlocks() const;

signals:
    void textDocumentChanged();
    void viewportWidthChanged();
    void currentSlotChanged();
    void revisionChanged();
    void statsChanged();
    void selectionRequested(int anchor, int cursor);

private:
    struct Slot {
        builder::engine::DocumentId id{};
        builder::engine::Utf16Selection selection{};
    };

    builder::engine::Document& doc();
    const builder::engine::Document& doc() const;
    builder::engine::DocumentId createCoreDocument(const QString& text);
    void onContentsChange(int position, int charsRemoved, int charsAdded);
    void applyOutcome(const builder::engine::EditOutcome& outcome, bool moveSelection = true);
    void projectFull();
    void resyncFromView();
    builder::engine::Selection byteSelection(int selectionStart, int selectionEnd, int cursorPosition) const;
    void markIndentDirty(int from, int to);
    void flushIndent();
    void updateIndent(int from, int to);
    void updateAllIndents();
    bool updateBlockIndent(const QTextBlock& block, qreal spaceAdvance, qreal limit);
    qreal spaceAdvance() const;

    QPointer<QQuickTextDocument> quickDocument_;
    QPointer<QTextDocument> view_;
    CodeHighlighter* highlighter_ = nullptr;
    std::shared_ptr<const builder::engine::EditingDialect> dialect_;
    builder::engine::Workspace workspace_;
    std::vector<Slot> slots_;
    int current_ = 0;
    bool applying_ = false;
    bool indentFlushQueued_ = false;
    int indentDirtyFrom_ = -1;
    int indentDirtyTo_ = -1;
    qreal viewportWidth_ = 0.0;
    qreal maxIndentPx_ = 0.0;
    int resyncCount_ = 0;
    int fullLoadCount_ = 0;
    int maxForwardedUnits_ = 0;
    qint64 indentVisitedBlocks_ = 0;
};
