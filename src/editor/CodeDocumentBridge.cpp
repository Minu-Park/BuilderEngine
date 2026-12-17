#include "CodeDocumentBridge.h"

#include "CodeHighlighter.h"
#include "CodePalette.h"
#include "LanguageClient.h"

#include "builder/script/language.hpp"

#include <QFontMetricsF>
#include <QKeySequence>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

#include <algorithm>

using namespace builder::engine;

namespace {

QString viewText(QTextDocument* document, int from, int to) {
    QTextCursor cursor(document);
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    QString text = cursor.selectedText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return text;
}

bool matchesBinding(QKeySequence::StandardKey standard, const QKeySequence& pressed) {
    const auto bindings = QKeySequence::keyBindings(standard);
    return std::any_of(bindings.begin(), bindings.end(),
                       [&](const QKeySequence& binding) { return binding == pressed; });
}

} // namespace

CodeDocumentBridge::CodeDocumentBridge(QObject* parent)
    : QObject(parent)
    , dialect_(std::make_shared<const builder::engine::EditingDialect>(builder::script::dialect().editing)) {
    palette_ = new CodePalette(this);
    ownsPalette_ = true;
    connect(palette_.data(), &CodePalette::paletteChanged, this, &CodeDocumentBridge::paletteChanged);
    memberAccessResolver_ = builder::script::memberAccessResolver();
    slots_.push_back(Slot{createCoreDocument(QString()), {}});
}

CodeDocumentBridge::~CodeDocumentBridge() = default;

const Document& CodeDocumentBridge::coreDocument() const { return doc(); }

LanguageClient* CodeDocumentBridge::languageClient() const { return languageClient_.data(); }

void CodeDocumentBridge::setPalette(CodePalette* palette) {
    if (palette_ == palette) {
        return;
    }
    CodePalette* old = palette_.data();
    const bool owned = ownsPalette_;
    if (old) {
        disconnect(old, nullptr, this, nullptr);
    }
    palette_ = palette;
    ownsPalette_ = false;
    if (owned && old) {
        delete old;
    }
    if (palette_) {
        connect(palette_, &CodePalette::paletteChanged, this, &CodeDocumentBridge::paletteChanged);
    }
    if (highlighter_) {
        highlighter_->setPalette(palette_.data());
    }
    emit paletteChanged();
}

void CodeDocumentBridge::onPaletteChanged() { emit paletteChanged(); }

void CodeDocumentBridge::setLanguageClient(LanguageClient* client) {
    languageClient_ = client;
    if (client) {
        notifyLanguageClient();
    }
}

void CodeDocumentBridge::setMemberAccessResolver(builder::engine::MemberAccessResolver resolver) {
    memberAccessResolver_ = std::move(resolver);
}

void CodeDocumentBridge::notifyLanguageClient() {
    if (languageClient_) {
        languageClient_->onBridgeDocumentChanged();
    }
}

Document& CodeDocumentBridge::doc() { return *workspace_.findDocument(slots_[current_].id); }
const Document& CodeDocumentBridge::doc() const { return *workspace_.findDocument(slots_[current_].id); }

DocumentId CodeDocumentBridge::createCoreDocument(const QString& text) {
    const DocumentId id = workspace_.createDocument(text.toStdString());
    if (Document* document = workspace_.findDocument(id)) {
        document->setDialect(dialect_);
    }
    return id;
}

qulonglong CodeDocumentBridge::revision() const { return doc().revision(); }

int CodeDocumentBridge::undoDepth() const { return static_cast<int>(doc().undoDepth()); }

QString CodeDocumentBridge::coreText() const {
    const auto text = doc().textView();
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

bool CodeDocumentBridge::viewMatchesCore() const {
    return view_ && view_->toPlainText() == coreText();
}

qint64 CodeDocumentBridge::highlightedBlocks() const {
    return highlighter_ ? highlighter_->highlightedBlocks() : 0;
}

void CodeDocumentBridge::resetStats() {
    resyncCount_ = 0;
    fullLoadCount_ = 0;
    maxForwardedUnits_ = 0;
    indentVisitedBlocks_ = 0;
    decorationMarkerLines_ = 0;
    decorationOccurrenceLines_ = 0;
    emit statsChanged();
}

void CodeDocumentBridge::setTextDocument(QQuickTextDocument* document) {
    if (quickDocument_ == document) {
        return;
    }
    if (view_) {
        disconnect(view_, nullptr, this, nullptr);
    }
    delete highlighter_;
    highlighter_ = nullptr;
    quickDocument_ = document;
    view_ = document ? document->textDocument() : nullptr;
    if (view_) {
        view_->setUndoRedoEnabled(false);
        // Connect before the highlighter so the core is current when any
        // later contentsChange receiver runs.
        connect(view_, &QTextDocument::contentsChange, this, &CodeDocumentBridge::onContentsChange);
        highlighter_ = new CodeHighlighter(view_);
        highlighter_->setDialect(dialect_);
        highlighter_->setPalette(palette_.data());
        projectFull();
    }
    emit textDocumentChanged();
}

void CodeDocumentBridge::setViewportWidth(qreal width) {
    if (qFuzzyCompare(viewportWidth_ + 1.0, width + 1.0)) {
        return;
    }
    const qreal oldLimit = viewportWidth_ - 4.0 * spaceAdvance();
    viewportWidth_ = width;
    const qreal newLimit = viewportWidth_ - 4.0 * spaceAdvance();
    // Only the narrow-viewport clamp depends on width; skip the pass when no
    // indent was or is clamped.
    if (view_ && (oldLimit < maxIndentPx_ || newLimit < maxIndentPx_)) {
        updateAllIndents();
    }
    emit viewportWidthChanged();
}

Selection CodeDocumentBridge::byteSelection(int selectionStart, int selectionEnd, int cursorPosition) const {
    const size_t anchor16 = static_cast<size_t>(cursorPosition == selectionStart ? selectionEnd : selectionStart);
    const size_t cursor16 = static_cast<size_t>(cursorPosition);
    return doc().utf16SelectionToByte(Utf16Selection{anchor16, cursor16});
}

bool CodeDocumentBridge::handleKey(int key, int modifiers, const QString& text,
                                   int selectionStart, int selectionEnd, int cursorPosition) {
    if (!view_) {
        return false;
    }
    const Qt::KeyboardModifiers mods(modifiers);
    const QKeySequence pressed(QKeyCombination(mods & ~Qt::KeypadModifier, Qt::Key(key)));
    if (matchesBinding(QKeySequence::Undo, pressed)) {
        undo();
        return true;
    }
    if (matchesBinding(QKeySequence::Redo, pressed)) {
        redo();
        return true;
    }
    const bool commandModifier = mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    if (commandModifier) {
        return false;
    }
    const Selection selection = byteSelection(selectionStart, selectionEnd, cursorPosition);
    Result<EditOutcome> result = Result<EditOutcome>::err(EditError{});
    if (key == Qt::Key_Backtab || (key == Qt::Key_Tab && (mods & Qt::ShiftModifier))) {
        result = doc().cmdShiftTab(doc().version(), selection);
    } else if (key == Qt::Key_Tab) {
        result = doc().cmdTab(doc().version(), selection);
    } else if ((key == Qt::Key_Return || key == Qt::Key_Enter) && !(mods & Qt::ShiftModifier)) {
        result = doc().cmdEnter(doc().version(), selection);
    } else if (text == QStringLiteral("}")) {
        result = doc().cmdClosingBrace(doc().version(), selection);
    } else if (text == QStringLiteral(".") || text == QStringLiteral(">")) {
        result = doc().cmdMemberAccess(doc().version(), selection, text.at(0).toLatin1(), memberAccessResolver_);
    } else {
        return false;
    }
    if (result.isOk()) {
        applyOutcome(result.value());
    }
    // Consumed even when the command was a no-op (e.g. Shift+Tab at column 0).
    return true;
}

void CodeDocumentBridge::applyOutcome(const EditOutcome& outcome, bool moveSelection) {
    if (outcome.changed && view_) {
        int dirtyFrom = INT_MAX;
        int dirtyTo = 0;
        applying_ = true;
        QTextCursor cursor(view_);
        cursor.beginEditBlock();
        for (const TextPatch& patch : outcome.patches) {
            const int start = static_cast<int>(patch.replacedUtf16Range.start);
            cursor.setPosition(start);
            cursor.setPosition(static_cast<int>(patch.replacedUtf16Range.end), QTextCursor::KeepAnchor);
            if (patch.insertedUtf8.empty()) {
                cursor.removeSelectedText();
            } else {
                cursor.insertText(QString::fromUtf8(patch.insertedUtf8.data(),
                                                    static_cast<qsizetype>(patch.insertedUtf8.size())));
            }
            dirtyFrom = std::min(dirtyFrom, start);
            dirtyTo = std::max(dirtyTo, start + static_cast<int>(patch.insertedUtf16Length));
        }
        // Same edit block: one relayout/notification for text and formats.
        updateIndent(dirtyFrom, dirtyTo);
        cursor.endEditBlock();
        applying_ = false;
        emit revisionChanged();
        notifyLanguageClient();
    } else if (outcome.changed) {
        notifyLanguageClient();
    }
    if (moveSelection) {
        emit selectionRequested(static_cast<int>(outcome.utf16SelectionAfter.anchor),
                                static_cast<int>(outcome.utf16SelectionAfter.cursor));
    }
}

bool CodeDocumentBridge::undo() {
    auto result = doc().undo(doc().version());
    if (result.isErr()) {
        return false;
    }
    applyOutcome(result.value());
    return true;
}

bool CodeDocumentBridge::redo() {
    auto result = doc().redo(doc().version());
    if (result.isErr()) {
        return false;
    }
    applyOutcome(result.value());
    return true;
}

bool CodeDocumentBridge::externalEdit(int start, int end, const QString& replacement) {
    Document& d = doc();
    if (start < 0 || end < start || static_cast<size_t>(end) > d.utf16Length()) {
        return false;
    }
    Edit edit;
    edit.expected = d.version();
    edit.range = ByteRange{d.utf16ToByte(static_cast<size_t>(start)), d.utf16ToByte(static_cast<size_t>(end))};
    edit.replacementUtf8 = replacement.toStdString();
    auto result = d.edit(edit);
    if (result.isErr()) {
        return false;
    }
    // The view's cursor is adjusted by Qt; an external edit does not move it.
    applyOutcome(result.value(), false);
    return true;
}

void CodeDocumentBridge::onContentsChange(int position, int charsRemoved, int charsAdded) {
    if (applying_ || !view_) {
        return;
    }
    Document& d = doc();
    const int coreLength = static_cast<int>(d.utf16Length());
    const int viewLength = view_->characterCount() - 1;
    if (position < 0 || position > coreLength) {
        resyncFromView();
        return;
    }
    // QTextDocument may include the implicit final paragraph separator in
    // both counts; clamp to the real text and derive the inserted length.
    int removed = std::min(charsRemoved, coreLength - position);
    int added = viewLength - (coreLength - removed);
    if (added < 0 || position + added > viewLength || removed < 0) {
        resyncFromView();
        return;
    }
    (void)charsAdded;
    QString inserted = viewText(view_, position, position + added);
    const size_t startByte = d.utf16ToByte(static_cast<size_t>(position));
    const size_t endByte = d.utf16ToByte(static_cast<size_t>(position + removed));
    const auto removedView = d.textView().substr(startByte, endByte - startByte);
    QString removedText = QString::fromUtf8(removedView.data(), static_cast<qsizetype>(removedView.size()));

    // Trim common prefix/suffix so format-only notifications become no-ops and
    // typed characters become minimal, coalescible edits.
    int prefix = 0;
    const int maxPrefix = std::min(inserted.size(), removedText.size());
    while (prefix < maxPrefix && inserted[prefix] == removedText[prefix]) {
        ++prefix;
    }
    if (prefix > 0 && inserted.size() > prefix && inserted[prefix].isLowSurrogate()) {
        --prefix;
    }
    int suffix = 0;
    const int maxSuffix = std::min(inserted.size(), removedText.size()) - prefix;
    while (suffix < maxSuffix
           && inserted[inserted.size() - 1 - suffix] == removedText[removedText.size() - 1 - suffix]) {
        ++suffix;
    }
    if (suffix > 0 && inserted.size() - suffix > 0 && inserted[inserted.size() - suffix].isLowSurrogate()) {
        --suffix;
    }
    if (prefix == inserted.size() && prefix == removedText.size()) {
        return;
    }
    inserted = inserted.mid(prefix, inserted.size() - prefix - suffix);
    const int editStart = position + prefix;
    const int editEnd = position + removed - suffix;
    maxForwardedUnits_ = std::max(maxForwardedUnits_, static_cast<int>(inserted.size()) + (editEnd - editStart));

    Edit edit;
    edit.expected = d.version();
    edit.range = ByteRange{d.utf16ToByte(static_cast<size_t>(editStart)), d.utf16ToByte(static_cast<size_t>(editEnd))};
    edit.replacementUtf8 = inserted.toStdString();
    edit.coalesce = true;
    auto result = d.edit(edit);
    if (result.isErr()) {
        resyncFromView();
        return;
    }
    markIndentDirty(editStart, editStart + static_cast<int>(inserted.size()));
    emit revisionChanged();
    emit statsChanged();
    // Ordinary typed text: queued once after the key (legacy keyPressEvent
    // end), move a directive on the caret line into a trailing comment.
    directiveCaretUtf16_ = editStart + static_cast<int>(inserted.size());
    if (!directiveMoveQueued_) {
        directiveMoveQueued_ = true;
        QMetaObject::invokeMethod(this, [this] {
            directiveMoveQueued_ = false;
            maybeMoveDirective();
        }, Qt::QueuedConnection);
    }
    notifyLanguageClient();
}

void CodeDocumentBridge::maybeMoveDirective() {
    if (applying_ || directiveCaretUtf16_ < 0) {
        return;
    }
    Document& d = doc();
    const size_t caretUtf16 = std::min(static_cast<size_t>(directiveCaretUtf16_), d.utf16Length());
    const size_t caretByte = std::min(d.utf16ToByte(caretUtf16), d.byteLength());
    auto result = d.cmdMoveDirectiveIntoComment(d.version(), Selection{caretByte, caretByte});
    if (result.isOk() && result.value().changed) {
        applyOutcome(result.value());
    }
}

void CodeDocumentBridge::resyncFromView() {
    // Never drop user input: adopt the view text as one core edit.
    Document& d = doc();
    Edit edit;
    edit.expected = d.version();
    edit.range = ByteRange{0, d.byteLength()};
    edit.replacementUtf8 = view_->toPlainText().toStdString();
    if (d.edit(edit).isOk()) {
        notifyLanguageClient();
    }
    ++resyncCount_;
    emit revisionChanged();
    emit statsChanged();
}

void CodeDocumentBridge::projectFull() {
    if (!view_) {
        return;
    }
    applying_ = true;
    // Load through the TextEdit's own text property so QQuickTextEdit keeps
    // its node/viewport bookkeeping (QTextDocument::setPlainText bypasses it).
    QObject* textEdit = quickDocument_ ? quickDocument_->parent() : nullptr;
    if (textEdit) {
        textEdit->setProperty("text", coreText());
    } else {
        view_->setPlainText(coreText());
    }
    applying_ = false;
    updateAllIndents();
    ++fullLoadCount_;
    emit revisionChanged();
    emit statsChanged();
    notifyLanguageClient();
}

void CodeDocumentBridge::resetPresentationForCurrentSlot() {
    diagnostics_ = diagnosticsBySlot_[current_];
    semanticTokens_.clear();
    if (highlighter_) {
        std::vector<CodeHighlighter::Range> ranges;
        ranges.reserve(diagnostics_.size());
        for (const DiagnosticPresentation& diagnostic : diagnostics_) {
            ranges.push_back(CodeHighlighter::Range{static_cast<int>(diagnostic.utf16Start),
                                                    static_cast<int>(diagnostic.utf16End)});
        }
        highlighter_->setDiagnostics(std::move(ranges));
        highlighter_->clearSemanticTokens();
    }
    emit diagnosticsChanged();
    emit semanticTokensChanged();
}

void CodeDocumentBridge::loadText(const QString& text) {
    const DocumentId old = slots_[current_].id;
    slots_[current_] = Slot{createCoreDocument(text), {}};
    workspace_.removeDocument(old);
    diagnosticsBySlot_.erase(current_);
    resetPresentationForCurrentSlot();
    projectFull();
    notifyLanguageClient();
    emit selectionRequested(0, 0);
}

int CodeDocumentBridge::addDocument(const QString& text) {
    slots_.push_back(Slot{createCoreDocument(text), {}});
    return static_cast<int>(slots_.size()) - 1;
}

void CodeDocumentBridge::switchToDocument(int slot, int selectionStart, int selectionEnd, int cursorPosition) {
    if (slot < 0 || slot >= static_cast<int>(slots_.size()) || slot == current_) {
        return;
    }
    const size_t anchor = static_cast<size_t>(cursorPosition == selectionStart ? selectionEnd : selectionStart);
    slots_[current_].selection = Utf16Selection{anchor, static_cast<size_t>(cursorPosition)};
    current_ = slot;
    resetPresentationForCurrentSlot();
    projectFull();
    notifyLanguageClient();
    emit currentSlotChanged();
    emit selectionRequested(static_cast<int>(slots_[current_].selection.anchor),
                            static_cast<int>(slots_[current_].selection.cursor));
}

qreal CodeDocumentBridge::spaceAdvance() const {
    if (!view_) {
        return 0.0;
    }
    return QFontMetricsF(view_->defaultFont()).horizontalAdvance(QLatin1Char(' '));
}

void CodeDocumentBridge::markIndentDirty(int from, int to) {
    indentDirtyFrom_ = indentDirtyFrom_ < 0 ? from : std::min(indentDirtyFrom_, from);
    indentDirtyTo_ = std::max(indentDirtyTo_, to);
    if (!indentFlushQueued_) {
        indentFlushQueued_ = true;
        // Not inside contentsChange: the view is mid-notification.
        QMetaObject::invokeMethod(this, &CodeDocumentBridge::flushIndent, Qt::QueuedConnection);
    }
}

void CodeDocumentBridge::flushIndent() {
    indentFlushQueued_ = false;
    const int from = indentDirtyFrom_;
    const int to = indentDirtyTo_;
    indentDirtyFrom_ = indentDirtyTo_ = -1;
    if (from >= 0) {
        updateIndent(from, to);
    }
}

bool CodeDocumentBridge::updateBlockIndent(const QTextBlock& block, qreal advance, qreal limit) {
    ++indentVisitedBlocks_;
    const QString text = block.text();
    int columns = 0;
    int index = 0;
    for (; index < text.size(); ++index) {
        const QChar ch = text.at(index);
        if (ch == QLatin1Char(' ')) {
            ++columns;
        } else if (ch == QLatin1Char('\t')) {
            columns = (columns / 4 + 1) * 4;
        } else {
            break;
        }
    }
    if (index == text.size()) {
        columns = 0; // whitespace-only rows never wrap meaningfully
    }
    const qreal wanted = columns * advance;
    maxIndentPx_ = std::max(maxIndentPx_, wanted);
    const qreal px = std::clamp(wanted, 0.0, std::max(0.0, limit));
    QTextBlockFormat format = block.blockFormat();
    if (qFuzzyCompare(format.leftMargin() + 1.0, px + 1.0) && qFuzzyCompare(format.textIndent() + 1.0, -px + 1.0)) {
        return false;
    }
    format.setLeftMargin(px);
    format.setTextIndent(-px);
    QTextCursor cursor(block);
    cursor.setBlockFormat(format);
    return true;
}

void CodeDocumentBridge::updateIndent(int from, int to) {
    if (!view_) {
        return;
    }
    const qreal advance = spaceAdvance();
    const qreal limit = viewportWidth_ > 0.0 ? viewportWidth_ - 4.0 * advance : 1e9;
    const bool wasApplying = applying_;
    applying_ = true;
    QTextCursor batch(view_);
    batch.beginEditBlock();
    QTextBlock block = view_->findBlock(std::max(0, from));
    const QTextBlock last = view_->findBlock(std::max(0, std::min(to, view_->characterCount() - 1)));
    for (; block.isValid(); block = block.next()) {
        updateBlockIndent(block, advance, limit);
        if (block == last) {
            break;
        }
    }
    batch.endEditBlock();
    applying_ = wasApplying;
}

void CodeDocumentBridge::updateAllIndents() {
    if (!view_) {
        return;
    }
    const qreal advance = spaceAdvance();
    const qreal limit = viewportWidth_ > 0.0 ? viewportWidth_ - 4.0 * advance : 1e9;
    applying_ = true;
    QTextCursor batch(view_);
    batch.beginEditBlock();
    maxIndentPx_ = 0.0;
    for (QTextBlock block = view_->begin(); block.isValid(); block = block.next()) {
        updateBlockIndent(block, advance, limit);
    }
    batch.endEditBlock();
    applying_ = false;
}

int CodeDocumentBridge::markerRegionAtLine(int line) const {
    if (line < 0 || static_cast<size_t>(line) >= doc().lineCount()) {
        return -1;
    }
    const size_t region = doc().lineMarkerRegion(static_cast<size_t>(line));
    return region == Document::kNoMarker ? -1 : static_cast<int>(region);
}

bool CodeDocumentBridge::isErrorLine(int line) const {
    if (line < 0) {
        return false;
    }
    for (const DiagnosticPresentation& diagnostic : diagnostics_) {
        if (diagnostic.severity == static_cast<int>(builder::contracts::Severity::Error)
            && static_cast<int>(doc().lineForUtf16Offset(diagnostic.utf16Start)) == line) {
            return true;
        }
    }
    return false;
}

namespace {

QString severityName(int severity) {
    switch (static_cast<builder::contracts::Severity>(severity)) {
    case builder::contracts::Severity::Error:
        return QStringLiteral("error");
    case builder::contracts::Severity::Warning:
        return QStringLiteral("warning");
    case builder::contracts::Severity::Information:
        return QStringLiteral("information");
    case builder::contracts::Severity::Hint:
        return QStringLiteral("hint");
    }
    return QStringLiteral("error");
}

QVariantMap diagnosticMap(const CodeDocumentBridge::DiagnosticPresentation& diagnostic) {
    return QVariantMap{{QStringLiteral("start"), static_cast<qint64>(diagnostic.utf16Start)},
                       {QStringLiteral("end"), static_cast<qint64>(diagnostic.utf16End)},
                       {QStringLiteral("severity"), diagnostic.severity},
                       {QStringLiteral("severityName"), severityName(diagnostic.severity)},
                       {QStringLiteral("message"), diagnostic.message},
                       {QStringLiteral("code"), diagnostic.code},
                       {QStringLiteral("source"), diagnostic.source}};
}

} // namespace

QVariantMap CodeDocumentBridge::diagnosticAt(int utf16Position) const {
    if (utf16Position < 0) {
        return {};
    }
    const size_t position = static_cast<size_t>(utf16Position);
    for (const DiagnosticPresentation& diagnostic : diagnostics_) {
        const bool contains = position >= diagnostic.utf16Start
            && (position < diagnostic.utf16End
                || (diagnostic.utf16Start == diagnostic.utf16End && position == diagnostic.utf16Start));
        if (contains) {
            return diagnosticMap(diagnostic);
        }
    }
    return {};
}

QVariantList CodeDocumentBridge::diagnostics() const {
    QVariantList result;
    result.reserve(static_cast<qsizetype>(diagnostics_.size()));
    for (const DiagnosticPresentation& diagnostic : diagnostics_) {
        result.push_back(diagnosticMap(diagnostic));
    }
    return result;
}

QVariantList CodeDocumentBridge::semanticTokens() const {
    QVariantList result;
    result.reserve(static_cast<qsizetype>(semanticTokens_.size()));
    for (const SemanticPresentation& token : semanticTokens_) {
        result.push_back(QVariantMap{{QStringLiteral("start"), static_cast<qint64>(token.utf16Start)},
                                     {QStringLiteral("end"), static_cast<qint64>(token.utf16End)},
                                     {QStringLiteral("type"), token.type}});
    }
    return result;
}

void CodeDocumentBridge::applyDiagnostics(const std::vector<builder::contracts::Diagnostic>& diagnostics) {
    const Document& document = doc();
    const size_t byteLength = document.byteLength();
    diagnostics_.clear();
    diagnostics_.reserve(diagnostics.size());
    for (const auto& diagnostic : diagnostics) {
        const size_t startByte = std::min(diagnostic.range.start, byteLength);
        const size_t endByte = std::clamp(diagnostic.range.end, startByte, byteLength);
        DiagnosticPresentation presentation;
        presentation.utf16Start = document.byteToUtf16(startByte);
        presentation.utf16End = document.byteToUtf16(endByte);
        presentation.severity = static_cast<int>(diagnostic.severity);
        presentation.message = QString::fromUtf8(diagnostic.message.data(),
                                                   static_cast<qsizetype>(diagnostic.message.size()));
        presentation.code = QString::fromUtf8(diagnostic.code.data(),
                                                static_cast<qsizetype>(diagnostic.code.size()));
        presentation.source = QString::fromUtf8(diagnostic.source.data(),
                                                  static_cast<qsizetype>(diagnostic.source.size()));
        diagnostics_.push_back(std::move(presentation));
    }
    diagnosticsBySlot_[current_] = diagnostics_;
    emit diagnosticsChanged();
}

void CodeDocumentBridge::clearDiagnostics() {
    diagnostics_.clear();
    diagnosticsBySlot_.erase(current_);
    semanticTokens_.clear();
    if (highlighter_) {
        highlighter_->clearDiagnostics();
        highlighter_->clearSemanticTokens();
    }
    emit diagnosticsChanged();
    emit semanticTokensChanged();
}

void CodeDocumentBridge::flushDiagnosticsToHighlighter() {
    if (!highlighter_) {
        return;
    }
    std::vector<CodeHighlighter::Range> ranges;
    ranges.reserve(diagnostics_.size());
    for (const DiagnosticPresentation& diagnostic : diagnostics_) {
        ranges.push_back(CodeHighlighter::Range{static_cast<int>(diagnostic.utf16Start),
                                                static_cast<int>(diagnostic.utf16End)});
    }
    highlighter_->setDiagnostics(std::move(ranges));
}

void CodeDocumentBridge::applySemanticTokens(const std::vector<SemanticPresentation>& tokens) {
    semanticTokens_ = tokens;
    if (highlighter_) {
        std::vector<CodeHighlighter::SemanticTokenRange> ranges;
        ranges.reserve(tokens.size());
        for (const SemanticPresentation& token : tokens) {
            ranges.push_back(CodeHighlighter::SemanticTokenRange{static_cast<int>(token.utf16Start),
                                                                  static_cast<int>(token.utf16End),
                                                                  token.type.toStdString()});
        }
        highlighter_->setSemanticTokens(std::move(ranges));
    }
    emit semanticTokensChanged();
}

void CodeDocumentBridge::clearSemanticTokens() {
    semanticTokens_.clear();
    if (highlighter_) {
        highlighter_->clearSemanticTokens();
    }
    emit semanticTokensChanged();
}

std::vector<CodeDocumentBridge::DecorationLineInfo> CodeDocumentBridge::decorationLines(
    int firstLine, int lastLine, int caretUtf16, bool suppressCurrent) const {
    const Document& document = doc();
    const int first = std::max(0, firstLine);
    const int last = std::min(lastLine, static_cast<int>(document.lineCount()) - 1);
    std::vector<DecorationLineInfo> result;
    if (last < first) {
        return result;
    }
    const int caretLine = caretUtf16 >= 0
        ? static_cast<int>(document.lineForUtf16Offset(
              std::min(static_cast<size_t>(caretUtf16), document.utf16Length())))
        : -1;
    QSet<int> errorLines;
    for (const DiagnosticPresentation& diagnostic : diagnostics_) {
        if (diagnostic.severity == static_cast<int>(builder::contracts::Severity::Error)) {
            errorLines.insert(static_cast<int>(document.lineForUtf16Offset(diagnostic.utf16Start)));
        }
    }
    result.reserve(static_cast<size_t>(last - first + 1));
    for (int line = first; line <= last; ++line) {
        ++decorationMarkerLines_;
        DecorationLineInfo info;
        info.line = line;
        info.marker = markerRegionAtLine(line);
        info.error = errorLines.contains(line);
        info.current = !suppressCurrent && line == caretLine;
        result.push_back(info);
    }
    return result;
}

std::vector<builder::contracts::Utf16Range> CodeDocumentBridge::occurrencesInLines(
    int firstLine, int lastLine, int caretUtf16) const {
    std::vector<builder::contracts::Utf16Range> result;
    if (caretUtf16 < 0) {
        return result;
    }
    const Document& document = doc();
    const size_t caretByte = std::min(
        document.utf16ToByte(std::min(static_cast<size_t>(caretUtf16), document.utf16Length())),
        document.byteLength());
    const size_t caretLine = document.lineForByteOffset(caretByte);
    const std::string_view caretLineText = document.lineTextView(caretLine);
    const size_t positionInLine = caretByte - document.lineInfo(caretLine).byteStart;
    const builder::contracts::ByteRange wordRange = builder::engine::wordAt(caretLineText, positionInLine);
    if (wordRange.start >= wordRange.end || wordRange.end > caretLineText.size()) {
        return result;
    }
    const std::string_view word = caretLineText.substr(wordRange.start, wordRange.end - wordRange.start);

    const int first = std::max(0, firstLine);
    const int last = std::min(lastLine, static_cast<int>(document.lineCount()) - 1);
    if (last < first) {
        return result;
    }
    // Bounded slice: only the visible lines are scanned for occurrences.
    std::string slice;
    std::vector<std::pair<size_t, size_t>> segments; // (document byte start, slice byte start)
    for (int line = first; line <= last; ++line) {
        ++decorationOccurrenceLines_;
        segments.emplace_back(document.lineInfo(static_cast<size_t>(line)).byteStart, slice.size());
        const std::string_view text = document.lineTextView(static_cast<size_t>(line));
        slice.append(text.data(), text.size());
        slice.push_back('\n');
    }
    const std::vector<builder::contracts::ByteRange> occurrences = builder::engine::wordOccurrences(slice, word);
    result.reserve(occurrences.size());
    for (const builder::contracts::ByteRange& range : occurrences) {
        size_t segment = 0;
        for (size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].second <= range.start) {
                segment = i;
            } else {
                break;
            }
        }
        const size_t startByte = segments[segment].first + (range.start - segments[segment].second);
        const size_t endByte = segments[segment].first + (range.end - segments[segment].second);
        result.push_back(builder::contracts::Utf16Range{document.byteToUtf16(startByte),
                                                        document.byteToUtf16(endByte)});
    }
    return result;
}
