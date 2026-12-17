#include "CodeDocumentBridge.h"

#include "CodeHighlighter.h"

#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QKeySequence>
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

CodeDocumentBridge::CodeDocumentBridge(QObject* parent) : QObject(parent) {
    slots_.push_back(Slot{workspace_.createDocument(), {}});
}

CodeDocumentBridge::~CodeDocumentBridge() = default;

Document& CodeDocumentBridge::doc() { return *workspace_.findDocument(slots_[current_].id); }
const Document& CodeDocumentBridge::doc() const { return *workspace_.findDocument(slots_[current_].id); }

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
        if (!qEnvironmentVariableIsSet("SPIKE_NO_HIGHLIGHT")) {
            highlighter_ = new CodeHighlighter(view_);
        }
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
    QElapsedTimer coreTimer; coreTimer.start();
    if (key == Qt::Key_Backtab || (key == Qt::Key_Tab && (mods & Qt::ShiftModifier))) {
        result = doc().cmdShiftTab(doc().version(), selection);
    } else if (key == Qt::Key_Tab) {
        result = doc().cmdTab(doc().version(), selection);
    } else if ((key == Qt::Key_Return || key == Qt::Key_Enter) && !(mods & Qt::ShiftModifier)) {
        result = doc().cmdEnter(doc().version(), selection);
    } else if (text == QStringLiteral("}")) {
        result = doc().cmdClosingBrace(doc().version(), selection);
    } else {
        return false;
    }
    lastCoreMs_ = coreTimer.nsecsElapsed() / 1e6;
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
        QElapsedTimer viewTimer; viewTimer.start();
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
        lastViewMs_ = viewTimer.nsecsElapsed() / 1e6;
        viewTimer.restart();
        // Same edit block: one relayout/notification for text and formats.
        updateIndent(dirtyFrom, dirtyTo);
        cursor.endEditBlock();
        applying_ = false;
        lastIndentMs_ = viewTimer.nsecsElapsed() / 1e6;
        emit revisionChanged();
    }
    if (moveSelection) {
        emit selectionRequested(static_cast<int>(outcome.utf16SelectionAfter.anchor),
                                static_cast<int>(outcome.utf16SelectionAfter.cursor));
    }
}

bool CodeDocumentBridge::undo() {
    QElapsedTimer t; t.start();
    auto result = doc().undo(doc().version());
    lastCoreMs_ = t.nsecsElapsed() / 1e6;
    if (result.isErr()) {
        return false;
    }
    applyOutcome(result.value());
    return true;
}

bool CodeDocumentBridge::redo() {
    QElapsedTimer t; t.start();
    auto result = doc().redo(doc().version());
    lastCoreMs_ = t.nsecsElapsed() / 1e6;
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
}

void CodeDocumentBridge::resyncFromView() {
    // Never drop user input: adopt the view text as one core edit.
    Document& d = doc();
    Edit edit;
    edit.expected = d.version();
    edit.range = ByteRange{0, d.byteLength()};
    edit.replacementUtf8 = view_->toPlainText().toStdString();
    (void)d.edit(edit);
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
    if (textEdit && !qEnvironmentVariableIsSet("SPIKE_DOC_SETPLAINTEXT")) {
        textEdit->setProperty("text", coreText());
    } else {
        view_->setPlainText(coreText());
    }
    applying_ = false;
    updateAllIndents();
    ++fullLoadCount_;
    emit revisionChanged();
    emit statsChanged();
}

void CodeDocumentBridge::loadText(const QString& text) {
    const DocumentId old = slots_[current_].id;
    slots_[current_] = Slot{workspace_.createDocument(text.toStdString()), {}};
    workspace_.removeDocument(old);
    projectFull();
    emit selectionRequested(0, 0);
}

int CodeDocumentBridge::addDocument(const QString& text) {
    slots_.push_back(Slot{workspace_.createDocument(text.toStdString()), {}});
    return static_cast<int>(slots_.size()) - 1;
}

void CodeDocumentBridge::switchToDocument(int slot, int selectionStart, int selectionEnd, int cursorPosition) {
    if (slot < 0 || slot >= static_cast<int>(slots_.size()) || slot == current_) {
        return;
    }
    const size_t anchor = static_cast<size_t>(cursorPosition == selectionStart ? selectionEnd : selectionStart);
    slots_[current_].selection = Utf16Selection{anchor, static_cast<size_t>(cursorPosition)};
    current_ = slot;
    projectFull();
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
    static const bool disabled = qEnvironmentVariableIsSet("SPIKE_NO_INDENT");
    if (disabled) {
        return false;
    }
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
