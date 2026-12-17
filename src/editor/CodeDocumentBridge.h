#pragma once

#include "CodePalette.h"
#include "builder/contracts/diagnostic.hpp"
#include "builder/engine/completion.hpp"
#include "builder/engine/document.hpp"

#include <QObject>
#include <QPointer>
#include <QQuickTextDocument>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <unordered_map>
#include <vector>

class QTextDocument;
class QTextBlock;
class CodeHighlighter;
class LanguageClient;

// Presentation binding between one QML TextEdit and the native document core.
//
// Authority rule: the native builder::engine::Document is the only
// canonical text and the only undo/redo history. The QTextDocument behind the
// TextEdit is a projection: its own undo stack is disabled; command keys run
// native commands whose minimal patches are projected into the view; ordinary
// typing, paste, cut and IME commits arrive through contentsChange and are
// forwarded to the core as revision-checked edits. IME preedit lives only in
// the view's layout and never reaches the core.
//
// Language presentation: an optional LanguageClient (attached in C++ by the
// host) receives a notification after every edit and publishes diagnostics
// and semantic tokens back through applyDiagnostics/applySemanticTokens.
// Per-document diagnostics (UTF-16 ranges) are kept here for the gutter,
// decorations and diagnosticAt(); without a client they stay empty and the
// QML view works unchanged.
class CodeDocumentBridge : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument* textDocument READ textDocument WRITE setTextDocument NOTIFY textDocumentChanged)
    Q_PROPERTY(qreal viewportWidth READ viewportWidth WRITE setViewportWidth NOTIFY viewportWidthChanged)
    Q_PROPERTY(CodePalette* palette READ palette WRITE setPalette NOTIFY paletteChanged)
    Q_PROPERTY(int currentSlot READ currentSlot NOTIFY currentSlotChanged)
    Q_PROPERTY(qulonglong revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(int resyncCount READ resyncCount NOTIFY statsChanged)
    Q_PROPERTY(int fullLoadCount READ fullLoadCount NOTIFY statsChanged)
    Q_PROPERTY(int maxForwardedUnits READ maxForwardedUnits NOTIFY statsChanged)
    Q_PROPERTY(qint64 indentVisitedBlocks READ indentVisitedBlocks NOTIFY statsChanged)
    Q_PROPERTY(qint64 decorationMarkerLines READ decorationMarkerLines NOTIFY statsChanged)
    Q_PROPERTY(qint64 decorationOccurrenceLines READ decorationOccurrenceLines NOTIFY statsChanged)
    Q_PROPERTY(qint64 decorationLinesExamined READ decorationLinesExamined NOTIFY statsChanged)
    Q_PROPERTY(int diagnosticCount READ diagnosticCount NOTIFY diagnosticsChanged)

public:
    struct DiagnosticPresentation {
        size_t utf16Start = 0;
        size_t utf16End = 0;
        int severity = 0; // contracts::Severity
        QString message;
        QString code;
        QString source;
    };
    struct SemanticPresentation {
        size_t utf16Start = 0;
        size_t utf16End = 0;
        QString type;
    };
    struct DecorationLineInfo {
        int line = -1;
        int marker = -1; // -1: no marker region
        bool error = false;
        bool current = false;
    };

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
    // Logical lines examined for marker/error/current classification and for
    // visible occurrences since resetStats() (decoration work counters).
    qint64 decorationMarkerLines() const { return decorationMarkerLines_; }
    qint64 decorationOccurrenceLines() const { return decorationOccurrenceLines_; }
    qint64 decorationLinesExamined() const { return decorationMarkerLines_ + decorationOccurrenceLines_; }
    int diagnosticCount() const { return static_cast<int>(diagnostics_.size()); }

    CodePalette* palette() const { return palette_.data(); }
    void setPalette(CodePalette* palette);

    // Language-service attachment (host-owned C++ API; null detaches). The
    // bridge notifies the client after each edit; the QML view keeps working
    // with no client attached.
    void setLanguageClient(LanguageClient* client);
    LanguageClient* languageClient() const;

    // Member-access ('.' / '->') resolver for cmdMemberAccess; defaults to
    // the script dialect resolver, like the editing dialect.
    void setMemberAccessResolver(builder::engine::MemberAccessResolver resolver);
    const builder::engine::MemberAccessResolver& memberAccessResolver() const { return memberAccessResolver_; }

    const builder::engine::Document& coreDocument() const;
    std::uint64_t currentDocumentId() const { return doc().id().value; }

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
    // Marker region of a logical line (-1: none) from the native document.
    Q_INVOKABLE int markerRegionAtLine(int line) const;
    Q_INVOKABLE bool isErrorLine(int line) const;
    // Diagnostic covering a UTF-16 position (for tooltips), or an empty map.
    Q_INVOKABLE QVariantMap diagnosticAt(int utf16Position) const;
    Q_INVOKABLE QVariantList diagnostics() const;
    Q_INVOKABLE QVariantList semanticTokens() const;

    // Applies engine diagnostics (source byte ranges) to the current
    // document, converting through the native Document. Used by
    // LanguageClient; stored per document slot.
    void applyDiagnostics(const std::vector<builder::contracts::Diagnostic>& diagnostics);
    void clearDiagnostics();
    // Applies already-converted semantic tokens to the current document.
    void applySemanticTokens(const std::vector<SemanticPresentation>& tokens);
    void clearSemanticTokens();
    const std::vector<DiagnosticPresentation>& diagnosticList() const { return diagnostics_; }
    const std::vector<SemanticPresentation>& semanticTokenList() const { return semanticTokens_; }
    // Pushes the stored diagnostics into the highlighter (wave underlines).
    void flushDiagnosticsToHighlighter();

    // Marker/error/current classification for logical lines [first, last];
    // counts one marker-line examination per line. Used by CodeDecorations.
    std::vector<DecorationLineInfo> decorationLines(int firstLine, int lastLine, int caretUtf16,
                                                    bool suppressCurrent) const;
    // Whole-word occurrences (engine wordAt/wordOccurrences) of the word at
    // the caret, restricted to logical lines [firstLine, lastLine]; counts
    // the slice lines actually scanned. UTF-16 document ranges.
    std::vector<builder::contracts::Utf16Range> occurrencesInLines(int firstLine, int lastLine,
                                                                   int caretUtf16) const;

signals:
    void textDocumentChanged();
    void viewportWidthChanged();
    void paletteChanged();
    void currentSlotChanged();
    void revisionChanged();
    void statsChanged();
    void diagnosticsChanged();
    void semanticTokensChanged();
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
    void notifyLanguageClient();
    void resetPresentationForCurrentSlot();
    void maybeMoveDirective();
    void onPaletteChanged();

    QPointer<QQuickTextDocument> quickDocument_;
    QPointer<QTextDocument> view_;
    QPointer<CodePalette> palette_;
    bool ownsPalette_ = false;
    QPointer<LanguageClient> languageClient_;
    builder::engine::MemberAccessResolver memberAccessResolver_;
    CodeHighlighter* highlighter_ = nullptr;
    std::shared_ptr<const builder::engine::EditingDialect> dialect_;
    builder::engine::Workspace workspace_;
    std::vector<Slot> slots_;
    std::unordered_map<int, std::vector<DiagnosticPresentation>> diagnosticsBySlot_;
    std::vector<DiagnosticPresentation> diagnostics_;
    std::vector<SemanticPresentation> semanticTokens_;
    int current_ = 0;
    bool applying_ = false;
    bool indentFlushQueued_ = false;
    bool directiveMoveQueued_ = false;
    int directiveCaretUtf16_ = -1;
    int indentDirtyFrom_ = -1;
    int indentDirtyTo_ = -1;
    qreal viewportWidth_ = 0.0;
    qreal maxIndentPx_ = 0.0;
    int resyncCount_ = 0;
    int fullLoadCount_ = 0;
    int maxForwardedUnits_ = 0;
    qint64 indentVisitedBlocks_ = 0;
    mutable qint64 decorationMarkerLines_ = 0;
    mutable qint64 decorationOccurrenceLines_ = 0;
};
