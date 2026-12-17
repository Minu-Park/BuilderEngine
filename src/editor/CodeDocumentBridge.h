#pragma once

#include "CodePalette.h"
#include "builder/contracts/diagnostic.hpp"
#include "builder/engine/completion.hpp"
#include "builder/engine/document.hpp"
#include "builder/script/language.hpp"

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
    Q_PROPERTY(qint64 assistRowsExamined READ assistRowsExamined NOTIFY statsChanged)
    Q_PROPERTY(bool hasPendingExpansion READ hasPendingExpansion NOTIFY pendingExpansionChanged)
    // Language-client state name ("Offline"/"Starting"/"Ready"/"Failed"),
    // or empty when no client is attached (host status-bar presentation).
    Q_PROPERTY(QString languageState READ languageState NOTIFY languageStateChanged)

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
    // Candidate rows examined by completion filtering / common-prefix work
    // since resetStats(). Filtering runs over the candidate list only, never
    // over the document, so this stays independent of document size.
    qint64 assistRowsExamined() const { return assistRowsExamined_; }
    bool hasPendingExpansion() const { return pendingExpansion_.has_value(); }

    CodePalette* palette() const { return palette_.data(); }
    void setPalette(CodePalette* palette);

    // Language-service attachment (host-owned C++ API; null detaches). The
    // bridge notifies the client after each edit; the QML view keeps working
    // with no client attached.
    void setLanguageClient(LanguageClient* client);
    LanguageClient* languageClient() const;
    QString languageState() const;

    // Member-access ('.' / '->') resolver for cmdMemberAccess; defaults to
    // the script dialect resolver, like the editing dialect.
    void setMemberAccessResolver(builder::engine::MemberAccessResolver resolver);
    const builder::engine::MemberAccessResolver& memberAccessResolver() const { return memberAccessResolver_; }

    const builder::engine::Document& coreDocument() const;
    std::uint64_t currentDocumentId() const { return doc().id().value; }

    // --- Host-owned documents ---------------------------------------------
    // Presents a document the host owns (for example a
    // builder::script::ScriptWorkspace document) instead of the bridge's own
    // slots; the attached document becomes the native authority for every
    // API above (commands, undo/redo, assistance, diagnostics, language
    // client). The bridge never destroys an attached document: the host
    // attaches another one or calls detachDocument() before destroying it.
    // Attaching a different document remembers the outgoing document's
    // selection and diagnostics by DocumentId and restores those of the
    // incoming one (selectionRequested), projects it fully (one full load)
    // and notifies the language client. Attaching the attached document
    // again is a no-op. Slot APIs (loadText, addDocument, switchToDocument)
    // are ignored while a document is attached. The document gets the
    // bridge's editing dialect.
    void attachDocument(builder::engine::Document* document);
    // Back to the bridge's own current slot (projected fully).
    void detachDocument();
    bool hasAttachedDocument() const { return attached_ != nullptr; }
    // The host changed the attached document's text outside the bridge
    // (host API or agent edit): re-projects it when its revision differs
    // from the projected one; no work otherwise.
    void syncAttachedDocument();
    // Drops the remembered selection and diagnostics of a document the host
    // removed (no effect on the attached document's live presentation).
    void forgetDocument(builder::engine::DocumentId id);
    // Moves the caret to the start of a 0-based logical line of the current
    // document (clamped) through selectionRequested.
    Q_INVOKABLE void revealLine(int line);
    // 1-based {line, column} of a UTF-16 position in the current document
    // (clamped; column in UTF-16 units within the logical line, as legacy
    // QTextCursor::columnNumber). O(log lines): no text copy.
    Q_INVOKABLE QVariantMap lineColumnAt(int utf16Position) const;

    // Build diagnostics (source "compiler") for `document`, kept apart from
    // the language client's diagnostics and presented together with them
    // (gutter, decorations, diagnosticAt). Ignored unless `document`'s
    // native revision still equals `revision`; byte ranges convert through
    // `document`. Kept per DocumentId until the next build of that
    // document, until clearBuildDiagnostics, or until that document's text
    // changes (the ranges would be stale).
    void applyBuildDiagnostics(const builder::engine::Document& document, std::uint64_t revision,
                               const std::vector<builder::contracts::Diagnostic>& diagnostics);
    void clearBuildDiagnostics(builder::engine::DocumentId id);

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

    // --- Completion / signature-help / hover assistance -------------------
    // QML presentation delegates every decision to the Qt-free engine
    // (builder/engine/completion.hpp) and the script catalog through these
    // helpers; positions cross the boundary in UTF-16 units (byte offsets
    // are only used inside the engine calls and the LanguageClient result
    // maps). Results from the language client are re-emitted on this bridge
    // as completionReady/signatureHelpReady/hoverReady.
    Q_INVOKABLE int utf16ToByteOffset(int utf16Position) const;
    Q_INVOKABLE QString lineBeforeCaret(int utf16Position) const;
    Q_INVOKABLE QString lineTextAtUtf16(int utf16Position) const;
    Q_INVOKABLE QString completionPrefixAtCaret(int utf16Position) const;
    Q_INVOKABLE QString completionFilterPrefix(const QString& requestPrefix) const;
    Q_INVOKABLE bool isInParenthesesAt(int utf16Position) const;
    Q_INVOKABLE QString functionNameBeforeCaretAt(int utf16Position) const;
    Q_INVOKABLE int activeParameterAt(int utf16Position) const;
    Q_INVOKABLE bool isAtSignatureCommaBoundaryAt(int utf16Position) const;
    Q_INVOKABLE bool signatureMatches(const QString& label, const QString& functionName) const;
    Q_INVOKABLE QVariantMap splitSignature(const QString& label, const QVariantList& parameterLabels,
                                          int activeParameter) const;
    Q_INVOKABLE bool isFunctionCallNameAtPosition(int utf16Position) const;
    Q_INVOKABLE bool isFunctionHoverDocumentation(const QString& text) const;
    // {found, start, end, text, token}: the word at a UTF-16 position (doc
    // UTF-16 range) and its hover token, including a preceding '@'.
    Q_INVOKABLE QVariantMap wordAtUtf16(int utf16Position) const;
    Q_INVOKABLE bool completionStillApplies(int requestOffsetBytes, int caretUtf16) const;
    // {action (int), actionName, prefix, inParentheses} from the engine
    // classifyKeystroke / explicitCompletion decisions.
    Q_INVOKABLE QVariantMap classifyKeystrokeAtCaret(int utf16Position, const QString& typed,
                                                     bool modifierOnly, bool controlOrShift,
                                                     bool otherModifier) const;
    Q_INVOKABLE QVariantMap explicitCompletionAtCaret(int utf16Position) const;
    Q_INVOKABLE bool canShowFallbackCompletions() const;
    Q_INVOKABLE bool languageReady() const;
    // The local catalog: script completions merged with the C++ keywords.
    Q_INVOKABLE QVariantList localCatalog() const;
    // Host-provided script capabilities (OpenCV/PCL helper families) for the
    // local catalog and the built-in help. Defaults to none.
    void setScriptCapabilities(const builder::script::Capabilities& capabilities);
    // Engine filterCompletions over a candidate list ({insertText,
    // annotation, kind} maps); returns candidate indices, counting rows.
    Q_INVOKABLE QVariantList filterCompletionIndices(const QVariantList& candidates, const QString& pattern);
    // Engine commonCompletionPrefix: {found, text} for a Tab expansion.
    Q_INVOKABLE QVariantMap commonCompletionPrefixText(const QVariantList& candidates,
                                                       const QVariantList& visibleIndices,
                                                       const QString& typedPrefix);
    // Ordinary coalescible insertion at the caret (Tab common-prefix growth).
    Q_INVOKABLE bool insertTextAtCaret(int utf16Position, const QString& text);
    // Commits a completion through Document::cmdCommitCompletion with the
    // typed filter prefix; returns {committed, requestSignatureHelp,
    // hasExpansion} and arms the pending Tab expansion in the bridge.
    Q_INVOKABLE QVariantMap commitCompletion(const QString& insertText, const QString& typedPrefix,
                                             int selectionStart, int selectionEnd, int cursorPosition);
    // Applies the armed pending Tab expansion when the caret/selection still
    // match (the engine checks); a stale expansion is cleared either way.
    Q_INVOKABLE bool applyPendingExpansion(int selectionStart, int selectionEnd, int cursorPosition);
    Q_INVOKABLE void clearPendingExpansion();
    // Built-in hover help HTML for a token on a line (script::helpHtml).
    Q_INVOKABLE QString builtinHelp(const QString& token, const QString& lineText) const;
    // Dialect color role for a completion symbol text: "emphasized",
    // "marker0"/"marker1"/... by block-marker index, or "" for kind colors.
    Q_INVOKABLE QString completionSymbolRole(const QString& symbol) const;
    // Language-client requests at a UTF-16 position (no-op without a client).
    Q_INVOKABLE void requestCompletionAt(int utf16Position, const QString& prefix, bool inParentheses);
    Q_INVOKABLE void requestSignatureHelpAt(int utf16Position);
    Q_INVOKABLE void requestHoverAt(int utf16Position);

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
    // After every change of the current document's text made through the
    // bridge (typing, IME commits, commands, completion commits, undo, redo,
    // externalEdit), once per change, after the projection. The host
    // forwards it (e.g. ScriptWorkspace::documentEdited).
    void coreEdited();
    // The presented document changed (attach, detach, slot switch).
    void currentDocumentChanged();
    void languageClientChanged();
    void languageStateChanged();
    void pendingExpansionChanged();
    void completionReady(const QVariantMap& result);
    void signatureHelpReady(const QVariantMap& result);
    void hoverReady(const QVariantMap& result);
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
    // Rebuilds the live presentation (diagnostics_) as the language and
    // build diagnostics of the current document together, optionally
    // pushing the wave underlines to the highlighter.
    void refreshDiagnosticsPresentation(bool pushToHighlighter);
    // Drops the current document's build diagnostics after a text change
    // (their ranges are stale); returns whether any were cleared.
    bool clearBuildDiagnosticsForCurrent();
    // The view selection as the bridge last knows it (TextEdit properties).
    builder::engine::Utf16Selection currentViewSelection() const;
    // Records the current document revision as the one the view projects.
    void noteProjectedRevision();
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
    builder::engine::Document* attached_ = nullptr;
    std::unordered_map<std::uint64_t, builder::engine::Utf16Selection> attachedSelections_;
    // Native revision of the current document last projected into the view;
    // syncAttachedDocument re-projects only when it differs.
    std::optional<std::uint64_t> projectedRevision_;
    // Keyed by DocumentId value (own slots and attached documents alike).
    std::unordered_map<std::uint64_t, std::vector<DiagnosticPresentation>> diagnosticsByDocument_;
    std::unordered_map<std::uint64_t, std::vector<DiagnosticPresentation>> buildDiagnosticsByDocument_;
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
    qint64 assistRowsExamined_ = 0;
    std::optional<builder::engine::PendingExpansion> pendingExpansion_;
    mutable std::optional<std::vector<builder::engine::CompletionCandidate>> localCatalogCache_;
    builder::script::Capabilities scriptCapabilities_{};
    QMetaObject::Connection clientCompletionConnection_;
    QMetaObject::Connection clientSignatureConnection_;
    QMetaObject::Connection clientHoverConnection_;
    QMetaObject::Connection clientStateConnection_;
};
