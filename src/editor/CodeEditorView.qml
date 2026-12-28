import QtQuick
import QtQuick.Controls.Basic as Controls
import Builder.Editor
import Playground.UI 1.0 as Ui

// Code surface: a TextEdit projection over the native document (Engine).
// Colors come from the Builder.Editor palette derived from Ui.Theme base
// roles, so a live theme change recolors without reloading text.
//
// Assistance presentation (P4b3): the completion popup below the cursor, the
// signature-help label above the cursor line and the hover tooltip are local
// Qt Quick items styled from palette roles. Every decision (triggering,
// filtering, prefix growth, still-applies, signature context, hover rules,
// catalog and built-in help) is delegated to the Qt-free engine through
// CodeDocumentBridge helpers and the LanguageClient request APIs; this file
// only presents results and routes keys the way the legacy QCodeEditor did.
FocusScope {
    id: root

    property alias bridge: bridge
    property alias textEdit: edit
    property alias flickable: flick
    property alias gutter: gutter
    property alias decorations: decorations
    property alias editorPalette: editorPalette
    property alias completionPopup: completionPopup
    property alias signatureHelp: signatureHelp
    property alias hoverTooltip: hoverTooltip
    property alias verticalScrollBar: editorScrollBar
    // Constant right gutter reserved for the vertical scrollbar whether it
    // is shown or hidden: SPACE_CONTENT + SPACE_TIGHT (16 DIP = the 12 DIP
    // scrollbar track plus 4 DIP of breathing gap from the text). Reserving
    // it up front means entering overflow never rewraps text or shifts
    // layout. CodeDocumentBridge.viewportWidth already subtracts
    // edit.rightPadding, so the gutter's wrapped continuation lines, the
    // decorations' rows and the TextEdit wrap width stay synchronized
    // with this gutter.
    readonly property real scrollBarGutter: Ui.Theme.metrics["SPACE_CONTENT"]
        + Ui.Theme.metrics["SPACE_TIGHT"]
    // Exposed read-only presentation handles for theme-authority tests.
    property alias background: backgroundRect
    readonly property var theme: Ui.Theme

    // --- Assistance state (presentation only; decisions are the engine's) ---
    property var completionCandidates: []
    property var completionVisibleItems: []
    property var completionVisibleIndices: []
    property int completionCurrentIndex: 0
    property string currentCompletionPrefix: ""
    property string pendingCompletionRequestPrefix: ""
    property bool languageCompletionsActive: false
    property int completionMaxRows: 10
    property string signatureLabelText: ""
    property var signatureParameterLabels: []
    property bool signatureSuppressed: false
    property var pendingHoverRequest: null
    property var mouseHoverPoint: null
    property double lastKeyboardInputMs: 0

    implicitWidth: 640
    implicitHeight: 480

    onWidthChanged: if (completionPopup.visible) positionCompletionPopup()
    onHeightChanged: if (completionPopup.visible) positionCompletionPopup()

    // --- Completion popup ----------------------------------------------------

    function completionIsBold(item) {
        return item.kind === "Function" || item.kind === "Method"
            || item.kind === "Constructor" || item.insertText.endsWith("()")
            || item.insertText.startsWith("@")
    }

    function completionRowColor(item) {
        var role = bridge.completionSymbolRole(item.insertText)
        if (role === "emphasized")
            return editorPalette.emphasizedCall
        if (role.indexOf("marker") === 0)
            return editorPalette.markerAccent(parseInt(role.substring(6)))
        switch (item.kind) {
        case "Function":
        case "Method":
        case "Constructor":
            return editorPalette.completionFunction
        case "Class":
        case "Struct":
            return editorPalette.completionClass
        case "Variable":
        case "Field":
        case "Property":
            return editorPalette.completionVariable
        case "Constant":
        case "Enum":
        case "EnumConstant":
            return editorPalette.completionConstant
        case "Keyword":
            return editorPalette.completionKeyword
        default:
            return editorPalette.text
        }
    }

    function completionPopupWidth() {
        var width = 200
        var padX = Ui.Theme.metrics.SPACE_ROW + Ui.Theme.metrics.SPACE_TIGHT
        var rightInset = padX + completionScrollBar.implicitWidth
        var gap = Ui.Theme.metrics.SPACE_ROW
        var borderWidth = Ui.Theme.metrics.CONTROL_BORDER_WIDTH
        for (var i = 0; i < completionVisibleItems.length; ++i) {
            var item = completionVisibleItems[i]
            var metrics = completionIsBold(item) ? completionSymbolBoldMetrics : completionSymbolMetrics
            var symbolWidth = metrics.advanceWidth(item.insertText)
            var annotationWidth = item.annotation ? completionAnnotationMetrics.advanceWidth(item.annotation) : 0
            // Cap the annotation contribution so one huge template
            // signature cannot explode the popup width; the row layout
            // elides the annotation and always keeps the symbol visible.
            var annotationContribution = Math.min(annotationWidth, 180)
            width = Math.max(width, 2 * borderWidth + padX + rightInset + symbolWidth
                                   + (annotationWidth > 0 ? gap + annotationContribution : 0))
        }
        return Math.max(200, Math.min(340, width))
    }

    function naturalCompletionHeight() {
        return 2 * Ui.Theme.metrics.CONTROL_BORDER_WIDTH + 2 * Ui.Theme.metrics.SPACE_TIGHT
            + Math.min(completionVisibleItems.length, completionMaxRows) * completionPopup.rowHeight
    }

    function applyCompletionFilter(pattern) {
        currentCompletionPrefix = pattern
        var indices = bridge.filterCompletionIndices(completionCandidates, pattern)
        completionVisibleIndices = indices
        var items = []
        for (var i = 0; i < indices.length; ++i)
            items.push(completionCandidates[indices[i]])
        completionVisibleItems = items
        completionCurrentIndex = 0
    }

    function showCompletionPopup() {
        if (completionVisibleItems.length === 0) {
            completionPopup.visible = false
            return
        }
        completionPopup.width = completionPopupWidth()
        positionCompletionPopup()
        completionPopup.visible = true
    }

    function hideCompletionPopup() {
        completionPopup.visible = false
    }

    // Keep an open popup on the word at the caret while the language client
    // answers (or without one). Rows of an earlier word must never stay
    // committable: no word or no matching row hides the popup.
    function followTypedWord(prefix) {
        if (!completionPopup.visible)
            return
        var pattern = languageCompletionsActive ? bridge.completionFilterPrefix(prefix) : prefix
        if (pattern.length === 0) {
            hideCompletionPopup()
            return
        }
        applyCompletionFilter(pattern)
        showCompletionPopup()
    }

    function cursorRootRect() {
        var cr = edit.cursorRectangle
        return {
            "x": flick.x + cr.x - flick.contentX,
            "y": flick.y + cr.y - flick.contentY,
            "width": cr.width,
            "height": cr.height
        }
    }

    function positionCompletionPopup() {
        var naturalHeight = naturalCompletionHeight()
        var viewportWidthCap = Math.max(160, root.width - root.scrollBarGutter - 12)
        completionPopup.width = Math.min(completionPopupWidth(), viewportWidthCap)
        var cursor = cursorRootRect()
        var belowTop = cursor.y + cursor.height + 4
        var availableBelow = Math.max(0, root.height - belowTop - 4)
        var availableAbove = Math.max(0, cursor.y - 4 - 4)
        var placeBelow = availableBelow >= naturalHeight || availableBelow >= availableAbove
        var available = placeBelow ? availableBelow : availableAbove
        var minHeight = completionPopup.rowHeight + 2 * Ui.Theme.metrics.CONTROL_BORDER_WIDTH
            + 2 * Ui.Theme.metrics.SPACE_TIGHT
        completionPopup.maxPopupHeight = Math.max(minHeight, available)
        var clampedHeight = Math.min(naturalHeight, completionPopup.maxPopupHeight,
                                     Math.max(0, root.height - 8))
        var y = placeBelow ? belowTop : Math.max(4, cursor.y - 4 - clampedHeight)
        y = Math.max(4, Math.min(y, Math.max(4, root.height - clampedHeight - 4)))
        var x = Math.max(4, Math.min(cursor.x,
                                     Math.max(4, root.width - root.scrollBarGutter - completionPopup.width - 4)))
        completionPopup.x = x
        completionPopup.y = y
    }

    function showCatalogCompletions(prefix) {
        if (!bridge.canShowFallbackCompletions()) {
            completionCandidates = []
            completionVisibleItems = []
            completionVisibleIndices = []
            hideCompletionPopup()
            return
        }
        completionCandidates = bridge.localCatalog()
        languageCompletionsActive = false
        applyCompletionFilter(prefix)
        showCompletionPopup()
    }

    function requestLanguageCompletion(prefix, inParentheses) {
        pendingCompletionRequestPrefix = prefix
        bridge.requestCompletionAt(edit.cursorPosition, prefix, inParentheses)
    }

    function showExplicitCompletion() {
        var trigger = bridge.explicitCompletionAtCaret(edit.cursorPosition)
        currentCompletionPrefix = trigger.prefix
        if (trigger.actionName === "ShowCatalog") {
            showCatalogCompletions(trigger.prefix)
            return
        }
        if (bridge.languageReady()) {
            requestLanguageCompletion(trigger.prefix, trigger.inParentheses)
            return
        }
        if (bridge.canShowFallbackCompletions()) {
            // No language client at all: Ctrl+Space shows the local catalog.
            completionCandidates = bridge.localCatalog()
            languageCompletionsActive = false
            applyCompletionFilter(trigger.prefix)
            showCompletionPopup()
        } else {
            completionCandidates = []
            completionVisibleItems = []
            completionVisibleIndices = []
            hideCompletionPopup()
        }
    }

    function handleCompletionReady(result) {
        if (!edit.activeFocus || !result || result.status !== 0)
            return
        if (!bridge.completionStillApplies(result.offset, edit.cursorPosition))
            return
        var items = result.items || []
        if (items.length === 0) {
            hideCompletionPopup()
            return
        }
        var candidates = []
        for (var i = 0; i < items.length; ++i) {
            candidates.push({
                "insertText": items[i].insertText,
                "annotation": items[i].annotation || "",
                "kind": items[i].kind || ""
            })
        }
        completionCandidates = candidates
        languageCompletionsActive = true
        var prefix
        if (bridge.utf16ToByteOffset(edit.cursorPosition) > result.offset)
            prefix = bridge.completionPrefixAtCaret(edit.cursorPosition)
        else
            prefix = bridge.completionFilterPrefix(pendingCompletionRequestPrefix)
        applyCompletionFilter(prefix)
        showCompletionPopup()
    }

    function commitCompletionAt(index) {
        if (index < 0 || index >= completionVisibleItems.length)
            return false
        var item = completionVisibleItems[index]
        completionCurrentIndex = index
        hideCompletionPopup()
        var result = bridge.commitCompletion(item.insertText, currentCompletionPrefix,
                                             edit.selectionStart, edit.selectionEnd, edit.cursorPosition)
        if (result.committed && result.requestSignatureHelp) {
            clearSignatureCache()
            signatureSuppressed = false
            hideSignatureHelp()
            if (bridge.languageReady() && bridge.isInParenthesesAt(edit.cursorPosition))
                bridge.requestSignatureHelpAt(edit.cursorPosition)
        }
        return result.committed
    }

    function expandCommonCompletionPrefix() {
        if (completionVisibleItems.length < 2)
            return false
        var result = bridge.commonCompletionPrefixText(completionCandidates,
                                                       completionVisibleIndices, currentCompletionPrefix)
        if (!result.found)
            return false
        var common = result.text
        var suffix = common.substring(currentCompletionPrefix.length)
        if (suffix.length > 0)
            bridge.insertTextAtCaret(edit.cursorPosition, suffix)
        completionCandidates = completionVisibleItems.slice()
        applyCompletionFilter(common)
        completionCurrentIndex = 0
        showCompletionPopup()
        return true
    }

    // --- Signature help -------------------------------------------------------

    function escapeHtml(text) {
        return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    }

    function clearSignatureCache() {
        signatureLabelText = ""
        signatureParameterLabels = []
        signatureHelp.beforeText = ""
        signatureHelp.activeText = ""
        signatureHelp.afterText = ""
    }

    function hideSignatureHelp() {
        signatureHelp.visible = false
    }

    function updateSignatureOverlay() {
        if (!bridge.isInParenthesesAt(edit.cursorPosition)) {
            hideSignatureHelp()
            return
        }
        var fnName = bridge.functionNameBeforeCaretAt(edit.cursorPosition)
        if (signatureLabelText.length === 0 || fnName.length === 0
                || !bridge.signatureMatches(signatureLabelText, fnName)) {
            hideSignatureHelp()
            return
        }
        var parts = bridge.splitSignature(signatureLabelText, signatureParameterLabels,
                                          bridge.activeParameterAt(edit.cursorPosition))
        signatureHelp.beforeText = parts.before
        signatureHelp.activeText = parts.active
        signatureHelp.afterText = parts.after
        hideHoverTooltip()
        signatureHelp.visible = true
    }

    function requestSignatureHelpAtTextCursor() {
        signatureSuppressed = false
        hideHoverTooltip()
        updateSignatureOverlay()
        if (bridge.languageReady() && bridge.isInParenthesesAt(edit.cursorPosition))
            bridge.requestSignatureHelpAt(edit.cursorPosition)
    }

    function handleSignatureHelpReady(result) {
        if (!edit.activeFocus || !result || result.status !== 0 || !result.label
                || result.label.length === 0)
            return
        if (!bridge.isInParenthesesAt(edit.cursorPosition))
            return
        signatureLabelText = result.label
        signatureParameterLabels = result.parameterLabels || []
        if (!signatureSuppressed)
            updateSignatureOverlay()
    }

    // --- Hover tooltips ---------------------------------------------------------

    function keyboardHoverLockoutActive() {
        return lastKeyboardInputMs > 0 && (Date.now() - lastKeyboardInputMs) < 2000
    }

    function anchorBelowCursor() {
        var cursor = cursorRootRect()
        return { "x": cursor.x, "y": cursor.y + cursor.height + 4 }
    }

    function markdownTextToHtml(text) {
        // Minimal markdown subset for clangd hover: code fences are dropped,
        // `code` spans become <tt>, line breaks become <br/>; everything else
        // is shown as (escaped) plain text.
        var lines = escapeHtml(text).split("\n")
        var kept = []
        for (var i = 0; i < lines.length; ++i) {
            if (lines[i].trim().indexOf("```") === 0)
                continue
            kept.push(lines[i].replace(/`([^`]+)`/g, "<tt>$1</tt>"))
        }
        return kept.join("<br/>")
    }

    // `severity` is the diagnostic's severityName, or "" for help and hover text.
    function showHoverTooltip(plainText, severity, anchor, htmlOverride) {
        hoverTooltip.plainText = plainText
        hoverTooltip.severity = severity
        hoverTooltip.htmlText = htmlOverride ? htmlOverride : markdownTextToHtml(plainText)
        hoverTooltip.visible = true
        positionHoverTooltip(anchor)
        tooltipHideTimer.restart()
    }

    function positionHoverTooltip(anchor) {
        var maxWidth = Math.min(440, Math.max(120, root.width - root.scrollBarGutter - 16))
        hoverTooltip.width = maxWidth
        var contentW = Math.ceil(hoverTooltipText.contentWidth)
        hoverTooltip.width = Math.min(maxWidth,
                                      Math.max(80, contentW + 2 * hoverTooltip.padX + 2))
        var x = Math.max(4, Math.min(anchor.x,
                                     Math.max(4, root.width - root.scrollBarGutter - hoverTooltip.width - 4)))
        var y = anchor.y
        if (y + hoverTooltip.height > root.height - 4)
            y = Math.max(4, anchor.y - hoverTooltip.height - 8)
        y = Math.max(4, Math.min(y, Math.max(4, root.height - hoverTooltip.height - 4)))
        hoverTooltip.x = x
        hoverTooltip.y = y
    }

    function hideHoverTooltip() {
        hoverTooltip.visible = false
        tooltipHideTimer.stop()
    }

    function showDiagnosticTooltip(diagnostic, anchor) {
        var labels = { "error": "Error", "warning": "Warning", "information": "Note", "hint": "Hint" }
        showHoverTooltip(labels[diagnostic.severityName] + ": " + diagnostic.message,
                         diagnostic.severityName, anchor, "")
    }

    function diagnosticTextColor(severity) {
        switch (severity) {
        case "error":
            return editorPalette.errorUnderline
        case "warning":
            return editorPalette.warningText
        default:
            return editorPalette.text
        }
    }

    // Shared hover probe: diagnostic first, then built-in help. Returns true
    // when a tooltip was shown.
    function probeDiagnosticAndBuiltinHelp(position, anchor) {
        var diagnostic = bridge.diagnosticAt(position)
        if (diagnostic.message) {
            showDiagnosticTooltip(diagnostic, anchor)
            return true
        }
        var word = bridge.wordAtUtf16(position)
        if (!word.found)
            return false
        var html = bridge.builtinHelp(word.token, bridge.lineTextAtUtf16(position))
        if (html && html.length > 0) {
            showHoverTooltip(html, "", anchor, html)
            return true
        }
        return false
    }

    function triggerCursorHover() {
        if (!edit.activeFocus)
            return
        if (completionPopup.visible)
            return
        var position = edit.cursorPosition
        var diagnostic = bridge.diagnosticAt(position)
        if (diagnostic.message) {
            showDiagnosticTooltip(diagnostic, anchorBelowCursor())
            return
        }
        if (bridge.isAtSignatureCommaBoundaryAt(position)) {
            signatureSuppressed = false
            updateSignatureOverlay()
            if (bridge.languageReady())
                bridge.requestSignatureHelpAt(position)
            return
        }
        var word = bridge.wordAtUtf16(position)
        if (!word.found)
            return
        var html = bridge.builtinHelp(word.token, bridge.lineTextAtUtf16(position))
        if (html && html.length > 0) {
            showHoverTooltip(html, "", anchorBelowCursor(), html)
            return
        }
        if (bridge.languageReady()) {
            pendingHoverRequest = {
                "fromCursor": true,
                "requestPosition": position,
                "anchor": anchorBelowCursor()
            }
            bridge.requestHoverAt(position)
        }
    }

    function triggerMouseHover() {
        if (keyboardHoverLockoutActive()) {
            pendingHoverRequest = null
            return
        }
        if (!mouseHoverPoint)
            return
        var position = edit.positionAt(mouseHoverPoint.x, mouseHoverPoint.y)
        var rect = edit.positionToRectangle(position)
        var anchor = {
            "x": flick.x + rect.x - flick.contentX,
            "y": flick.y + rect.y + rect.height - flick.contentY + 4
        }
        if (probeDiagnosticAndBuiltinHelp(position, anchor))
            return
        if (bridge.isFunctionCallNameAtPosition(position) && bridge.isInParenthesesAt(position)) {
            requestSignatureHelpAtTextCursor()
            return
        }
        var word = bridge.wordAtUtf16(position)
        if (!word.found)
            return
        if (bridge.languageReady()) {
            pendingHoverRequest = {
                "fromCursor": false,
                "requestPosition": position,
                "anchor": anchor
            }
            bridge.requestHoverAt(position)
        }
    }

    function handleHoverReady(result) {
        if (!result || result.status !== 0 || !result.text || !pendingHoverRequest)
            return
        var pending = pendingHoverRequest
        if (!pending.fromCursor && keyboardHoverLockoutActive()) {
            pendingHoverRequest = null
            return
        }
        var functionCallName = bridge.isFunctionCallNameAtPosition(pending.requestPosition)
        var inParentheses = bridge.isInParenthesesAt(pending.requestPosition)
        var suppressMouseFunctionName = !pending.fromCursor && functionCallName && inParentheses
        var suppressFunctionContext = inParentheses
            && bridge.isFunctionHoverDocumentation(result.text)
            && !(pending.fromCursor && functionCallName)
        if (suppressMouseFunctionName || suppressFunctionContext) {
            pendingHoverRequest = null
            if (inParentheses)
                requestSignatureHelpAtTextCursor()
            return
        }
        pendingHoverRequest = null
        showHoverTooltip(result.text, "", pending.anchor, "")
    }

    // --- Caret / focus / key routing --------------------------------------------

    function handleCursorMoved() {
        cursorHoverTimer.restart()
        hideHoverTooltip()
        if (pendingHoverRequest && pendingHoverRequest.fromCursor)
            pendingHoverRequest = null
        if (!bridge.isInParenthesesAt(edit.cursorPosition)) {
            signatureSuppressed = false
            hideSignatureHelp()
            return
        }
        if (bridge.isAtSignatureCommaBoundaryAt(edit.cursorPosition)) {
            signatureSuppressed = false
            updateSignatureOverlay()
            if (bridge.languageReady())
                bridge.requestSignatureHelpAt(edit.cursorPosition)
        } else if (bridge.wordAtUtf16(edit.cursorPosition).found) {
            hideSignatureHelp()
        }
    }

    function isModifierOnlyKey(key) {
        return key === Qt.Key_Shift || key === Qt.Key_Control || key === Qt.Key_Alt
            || key === Qt.Key_Meta || key === Qt.Key_CapsLock
    }

    function scheduleAssistKey(event) {
        var context = { "text": event.text || "", "key": event.key, "modifiers": event.modifiers }
        Qt.callLater(function() { root.postAssistKey(context) })
    }

    // Runs after the TextEdit applied the key (legacy: classify after the base
    // keyPressEvent). Signature keys first, then the engine classification.
    function postAssistKey(context) {
        var typed = context.text
        var inParentheses = bridge.isInParenthesesAt(edit.cursorPosition)
        if (typed === ")") {
            clearSignatureCache()
            signatureSuppressed = false
            hideSignatureHelp()
        } else if (typed === "(") {
            clearSignatureCache()
            signatureSuppressed = false
            hideSignatureHelp()
            if (bridge.languageReady() && bridge.isInParenthesesAt(edit.cursorPosition))
                bridge.requestSignatureHelpAt(edit.cursorPosition)
        } else if (typed === "," && bridge.languageReady() && inParentheses) {
            signatureSuppressed = false
            updateSignatureOverlay()
            bridge.requestSignatureHelpAt(edit.cursorPosition)
        }
        var trigger = bridge.classifyKeystrokeAtCaret(
            edit.cursorPosition, typed, isModifierOnlyKey(context.key),
            (context.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0,
            (context.modifiers & (Qt.AltModifier | Qt.MetaModifier)) !== 0)
        switch (trigger.actionName) {
        case "Keep":
            break
        case "Hide":
            hideCompletionPopup()
            break
        case "ShowCatalog":
            showCatalogCompletions(trigger.prefix)
            break
        case "RequestLanguage":
        case "RequestImmediate":
            followTypedWord(trigger.prefix)
            if (bridge.languageReady())
                requestLanguageCompletion(trigger.prefix, trigger.inParentheses)
            break
        case "RequestArguments":
            hideCompletionPopup()
            if (bridge.languageReady())
                requestLanguageCompletion("", true)
            break
        }
    }

    function handleEditorKey(event) {
        lastKeyboardInputMs = Date.now()
        var key = event.key
        var modifiers = event.modifiers
        var text = event.text || ""
        if (text.length > 0 || key === Qt.Key_Backspace || key === Qt.Key_Delete)
            hideHoverTooltip()

        // Ctrl+Space / Alt+Space explicit completion (before pending clearing).
        var isExplicit = key === Qt.Key_Space
            && ((modifiers & Qt.ControlModifier) !== 0 || (modifiers & Qt.AltModifier) !== 0)
        if (isExplicit) {
            showExplicitCompletion()
            event.accepted = true
            return
        }

        // Tab-to-expand at the unchanged completion anchor (popup hidden).
        if (key === Qt.Key_Tab && !completionPopup.visible && bridge.hasPendingExpansion) {
            if (bridge.applyPendingExpansion(edit.selectionStart, edit.selectionEnd, edit.cursorPosition)) {
                event.accepted = true
                return
            }
        }
        if (key !== Qt.Key_Tab)
            bridge.clearPendingExpansion()

        if (completionPopup.visible) {
            if (key === Qt.Key_Down) {
                completionCurrentIndex = Math.min(completionVisibleItems.length - 1, completionCurrentIndex + 1)
                event.accepted = true
                return
            }
            if (key === Qt.Key_Up) {
                completionCurrentIndex = Math.max(0, completionCurrentIndex - 1)
                event.accepted = true
                return
            }
            if (key === Qt.Key_PageDown) {
                completionCurrentIndex = Math.min(completionVisibleItems.length - 1,
                                                  completionCurrentIndex + completionMaxRows)
                event.accepted = true
                return
            }
            if (key === Qt.Key_PageUp) {
                completionCurrentIndex = Math.max(0, completionCurrentIndex - completionMaxRows)
                event.accepted = true
                return
            }
            if (key === Qt.Key_Enter || key === Qt.Key_Return || key === Qt.Key_Tab) {
                if (key === Qt.Key_Tab && expandCommonCompletionPrefix()) {
                    event.accepted = true
                    return
                }
                commitCompletionAt(completionCurrentIndex)
                event.accepted = true
                return
            }
            if (key === Qt.Key_Escape) {
                hideCompletionPopup()
                event.accepted = true
                return
            }
            if (key === Qt.Key_Backtab)
                hideCompletionPopup()
        }

        if (bridge.handleKey(key, modifiers, text, edit.selectionStart, edit.selectionEnd, edit.cursorPosition)) {
            if (key !== Qt.Key_Tab && key !== Qt.Key_Backtab && key !== Qt.Key_Return && key !== Qt.Key_Enter)
                scheduleAssistKey(event)
            event.accepted = true
            return
        }
        scheduleAssistKey(event)
    }

    CodePalette {
        id: editorPalette
        text: Ui.Theme.colors.text
        secondaryText: Ui.Theme.colors.secondaryText
        disabledText: Ui.Theme.colors.disabledText
        surface: Ui.Theme.colors.surface
        workspace: Ui.Theme.colors.workspace
        border: Ui.Theme.colors.border
        selection: Ui.Theme.colors.selection
        selectionAccent: Ui.Theme.colors.selectionAccent
        error: Ui.Theme.colors.error
        errorText: Ui.Theme.colors.errorText
        warning: Ui.Theme.colors.warning
        warningText: Ui.Theme.colors.warningText
        success: Ui.Theme.colors.success
        hover: Ui.Theme.colors.hover
        itemHover: Ui.Theme.colors.itemHover
    }

    Rectangle {
        id: backgroundRect
        anchors.fill: parent
        color: editorPalette.surface
    }

    CodeDocumentBridge {
        id: bridge
        palette: editorPalette
        textDocument: edit.textDocument
        viewportWidth: edit.width - edit.leftPadding - edit.rightPadding
        onSelectionRequested: (anchor, cursor) => {
            edit.cursorPosition = anchor
            if (anchor !== cursor)
                edit.moveCursorSelection(cursor, TextEdit.SelectCharacters)
        }
    }

    Connections {
        target: bridge
        function onCompletionReady(result) { root.handleCompletionReady(result) }
        function onSignatureHelpReady(result) { root.handleSignatureHelpReady(result) }
        function onHoverReady(result) { root.handleHoverReady(result) }
        function onCurrentSlotChanged() {
            root.hideCompletionPopup()
            root.hideSignatureHelp()
            root.hideHoverTooltip()
        }
    }

    Timer {
        id: cursorHoverTimer
        interval: 500
        repeat: false
        onTriggered: root.triggerCursorHover()
    }

    Timer {
        id: mouseHoverTimer
        interval: 500
        repeat: false
        onTriggered: root.triggerMouseHover()
    }

    Timer {
        id: tooltipHideTimer
        interval: 60000
        repeat: false
        onTriggered: hoverTooltip.visible = false
    }

    CodeGutter {
        id: gutter
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        width: implicitWidth
        textDocument: edit.textDocument
        documentBridge: bridge
        contentY: flick.contentY
        caretPosition: edit.cursorPosition
        readOnly: edit.readOnly
        font: edit.font
        backgroundColor: editorPalette.surface
        borderColor: editorPalette.border
        lineNumberColor: editorPalette.gutterLineNumber
        continuationColor: editorPalette.gutterContinuation
        currentLineColor: editorPalette.gutterCurrent
        errorColor: editorPalette.errorUnderline
        errorLineColor: editorPalette.errorLine
        marker0Background: editorPalette.marker0Line
        marker1Background: editorPalette.marker1Line
    }

    // Behind the Flickable: full-width decorations for the visible rows.
    CodeDecorations {
        id: decorations
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: gutter.right
        anchors.right: parent.right
        textDocument: edit.textDocument
        documentBridge: bridge
        editorPalette: editorPalette
        contentY: flick.contentY
        caretPosition: edit.cursorPosition
        readOnly: edit.readOnly
    }

    Flickable {
        id: flick
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: gutter.right
        anchors.right: parent.right
        clip: true
        contentWidth: width
        contentHeight: edit.contentHeight
        flickableDirection: Flickable.VerticalFlick
        boundsBehavior: Flickable.StopAtBounds

        Controls.ScrollBar.vertical: Ui.VerticalScrollBar {
            id: editorScrollBar
            objectName: "codeEditorVerticalScrollBar"
        }

        onContentYChanged: if (completionPopup.visible) root.positionCompletionPopup()

        function ensureVisible(r) {
            if (contentY >= r.y)
                contentY = r.y
            else if (contentY + height <= r.y + r.height)
                contentY = r.y + r.height - height
        }

        TextEdit {
            id: edit
            width: flick.width
            leftPadding: Ui.Theme.metrics.SPACE_ROW
            rightPadding: root.scrollBarGutter
            textMargin: 0
            focus: true
            activeFocusOnPress: true
            activeFocusOnTab: true
            wrapMode: TextEdit.Wrap
            textFormat: TextEdit.PlainText
            selectByMouse: true
            persistentSelection: true
            color: editorPalette.text
            selectionColor: editorPalette.selection
            selectedTextColor: editorPalette.text
            font.family: Ui.Theme.fonts.FONT_MONO
            font.pixelSize: Ui.Theme.fonts.FONT_TITLE
            tabStopDistance: fontMetrics.advanceWidth(" ") * 4
            Accessible.name: qsTr("Script editor")
            Accessible.role: Accessible.EditableText

            FontMetrics {
                id: fontMetrics
                font: edit.font
            }

            HoverHandler {
                id: mouseHoverHandler
                onPointChanged: {
                    if (!hovered)
                        return
                    var newX = mouseHoverHandler.point.position.x
                    var newY = mouseHoverHandler.point.position.y
                    // Repeated hover reports at (nearly) the same point must
                    // not postpone the tooltip forever: only real motion
                    // restarts the stationary delay.
                    if (root.mouseHoverPoint
                            && Math.abs(newX - root.mouseHoverPoint.x) < 2
                            && Math.abs(newY - root.mouseHoverPoint.y) < 2)
                        return
                    root.mouseHoverPoint = { "x": newX, "y": newY }
                    mouseHoverTimer.restart()
                }
                onHoveredChanged: {
                    if (!hovered) {
                        mouseHoverTimer.stop()
                        if (root.pendingHoverRequest && !root.pendingHoverRequest.fromCursor)
                            root.pendingHoverRequest = null
                    }
                }
            }

            onCursorRectangleChanged: {
                flick.ensureVisible(cursorRectangle)
                if (completionPopup.visible)
                    root.positionCompletionPopup()
            }
            onCursorPositionChanged: root.handleCursorMoved()
            onActiveFocusChanged: {
                if (!activeFocus) {
                    cursorHoverTimer.stop()
                    mouseHoverTimer.stop()
                    root.hideHoverTooltip()
                    root.hideCompletionPopup()
                    if (root.pendingHoverRequest && root.pendingHoverRequest.fromCursor)
                        root.pendingHoverRequest = null
                }
            }

            Keys.onPressed: (event) => root.handleEditorKey(event)
        }
    }

    // Signature help: viewport-width label at its left edge, directly above
    // the cursor line; the active parameter is bold.
    Rectangle {
        id: signatureHelp
        objectName: "signatureHelp"
        z: 12
        visible: false
        x: gutter.width
        y: Math.max(0, flick.y + edit.cursorRectangle.y - flick.contentY - height - 2)
        width: Math.max(0, flick.width - root.scrollBarGutter)
        height: Math.ceil(signatureText.contentHeight) + 2 * Ui.Theme.metrics.SPACE_TIGHT
        color: editorPalette.surface
        border.color: editorPalette.border
        border.width: Ui.Theme.metrics.CONTROL_BORDER_WIDTH
        radius: Ui.Theme.metrics.CONTROL_RADIUS
        clip: true

        property string beforeText: ""
        property string activeText: ""
        property string afterText: ""

        Text {
            id: signatureText
            objectName: "signatureText"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: Ui.Theme.metrics.SPACE_ROW
            anchors.rightMargin: Ui.Theme.metrics.SPACE_ROW
            anchors.topMargin: Ui.Theme.metrics.SPACE_TIGHT
            wrapMode: Text.Wrap
            textFormat: Text.StyledText
            color: editorPalette.text
            font.family: Ui.Theme.fonts.FONT_MONO
            font.pixelSize: edit.font.pixelSize
            text: root.escapeHtml(signatureHelp.beforeText)
                + (signatureHelp.activeText ? "<b>" + root.escapeHtml(signatureHelp.activeText) + "</b>" : "")
                + root.escapeHtml(signatureHelp.afterText)
        }
    }

    FontMetrics {
        id: completionSymbolMetrics
        font.family: edit.font.family
        font.pixelSize: Ui.Theme.fonts.FONT_BODY
    }

    FontMetrics {
        id: completionSymbolBoldMetrics
        font.family: edit.font.family
        font.pixelSize: Ui.Theme.fonts.FONT_BODY
        font.bold: true
    }

    FontMetrics {
        id: completionAnnotationMetrics
        font.family: edit.font.family
        font.pixelSize: Ui.Theme.fonts.FONT_COMPACT
    }

    // Completion popup: local list styled from palette roles (no shared
    // control dependency), clamped inside the editor viewport by
    // positionCompletionPopup(). The symbol always gets layout priority
    // over the annotation: a long template annotation elides instead of
    // crushing the symbol name.
    Rectangle {
        id: completionPopup
        objectName: "completionPopup"
        z: 15
        visible: false
        width: 200
        height: Math.min(2 * Ui.Theme.metrics.CONTROL_BORDER_WIDTH
                         + 2 * Ui.Theme.metrics.SPACE_TIGHT
                         + Math.min(root.completionVisibleItems.length, root.completionMaxRows) * rowHeight,
                         maxPopupHeight, Math.max(0, root.height - 8))
        color: editorPalette.surface
        border.color: editorPalette.border
        border.width: Ui.Theme.metrics.CONTROL_BORDER_WIDTH
        radius: Ui.Theme.metrics.CONTROL_RADIUS
        clip: true

        property real rowHeight: Math.max(Ui.Theme.metrics.CONTROL_HEIGHT,
                                          completionSymbolMetrics.height + 2 * Ui.Theme.metrics.SPACE_TIGHT)
        property real maxPopupHeight: 1000000

        ListView {
            id: completionList
            anchors.fill: parent
            anchors.margins: Ui.Theme.metrics.CONTROL_BORDER_WIDTH
            anchors.topMargin: Ui.Theme.metrics.SPACE_TIGHT
            anchors.bottomMargin: Ui.Theme.metrics.SPACE_TIGHT
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: root.completionVisibleItems
            currentIndex: root.completionCurrentIndex
            onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)

            Controls.ScrollBar.vertical: Ui.VerticalScrollBar {
                id: completionScrollBar
                objectName: "completionPopupScrollBar"
            }

            delegate: Component {
                id: completionDelegate
                Item {
                    width: completionList.width
                    height: completionPopup.rowHeight

                    readonly property real padX: Ui.Theme.metrics.SPACE_ROW + Ui.Theme.metrics.SPACE_TIGHT
                    readonly property real rightInset: padX + completionScrollBar.implicitWidth
                    readonly property real innerWidth: Math.max(0, width - padX - rightInset)
                    readonly property real gap: Ui.Theme.metrics.SPACE_ROW
                    readonly property real desiredSymbol: Math.ceil(symbolText.implicitWidth)
                    readonly property real desiredAnnotation: Math.ceil(annotationText.implicitWidth)
                    readonly property real symbolWidth: modelData.annotation.length === 0 ? innerWidth
                        : Math.min(innerWidth, Math.max(
                            Math.min(desiredSymbol, Math.floor(innerWidth * 0.65)),
                            innerWidth - desiredAnnotation - gap))

                    Rectangle {
                        anchors.fill: parent
                        anchors.leftMargin: Ui.Theme.metrics.SPACE_TIGHT
                        anchors.rightMargin: Ui.Theme.metrics.SPACE_TIGHT
                        radius: Ui.Theme.metrics.COMPACT_ACTION_RADIUS
                        color: index === root.completionCurrentIndex ? editorPalette.selection
                            : rowMouseArea.containsMouse ? editorPalette.itemHover : "transparent"
                    }

                    Text {
                        id: symbolText
                        objectName: "completionSymbolText"
                        x: parent.padX
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.symbolWidth
                        text: modelData.insertText
                        color: root.completionRowColor(modelData)
                        font.family: edit.font.family
                        font.pixelSize: Ui.Theme.fonts.FONT_BODY
                        font.bold: root.completionIsBold(modelData)
                        elide: Text.ElideRight
                    }

                    Text {
                        id: annotationText
                        objectName: "completionAnnotationText"
                        x: parent.padX + parent.symbolWidth + parent.gap
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.max(0, parent.innerWidth - parent.symbolWidth - parent.gap)
                        visible: modelData.annotation.length > 0 && width >= 24
                        text: modelData.annotation
                        color: editorPalette.completionAnnotation
                        font.family: edit.font.family
                        font.pixelSize: Ui.Theme.fonts.FONT_COMPACT
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignRight
                    }

                    MouseArea {
                        id: rowMouseArea
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: root.commitCompletionAt(index)
                    }
                }
            }
        }
    }

    // Hover tooltip surface (diagnostic / built-in help / clangd hover),
    // matching the Playground ToolTipStyle surface (surface fill, shared
    // border/radius, UI font, tight padding) and hugging its wrapped text.
    Rectangle {
        id: hoverTooltip
        objectName: "hoverTooltip"
        z: 20
        visible: false
        width: 200
        height: Math.min(Math.max(0, root.height - 8),
                         Math.ceil(hoverTooltipText.contentHeight) + 2 * padY)
        color: editorPalette.surface
        border.color: editorPalette.border
        border.width: Ui.Theme.metrics.CONTROL_BORDER_WIDTH
        radius: Ui.Theme.metrics.CONTROL_RADIUS
        clip: true

        property string plainText: ""
        property string htmlText: ""
        property string severity: ""
        readonly property real padX: Ui.Theme.metrics.SPACE_ROW
        readonly property real padY: Ui.Theme.metrics.LAYOUT_COMPACT_INSET

        onHeightChanged: if (visible)
            y = Math.max(4, Math.min(y, Math.max(4, root.height - height - 4)))
        onWidthChanged: if (visible)
            x = Math.max(4, Math.min(x, Math.max(4, root.width - root.scrollBarGutter - width - 4)))

        Text {
            id: hoverTooltipText
            objectName: "hoverTooltipText"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: hoverTooltip.padX
            anchors.rightMargin: hoverTooltip.padX
            anchors.topMargin: hoverTooltip.padY
            wrapMode: Text.Wrap
            textFormat: Text.StyledText
            color: root.diagnosticTextColor(hoverTooltip.severity)
            font.family: Ui.Theme.fonts.family
            font.pixelSize: Ui.Theme.fonts.FONT_BODY
            text: hoverTooltip.htmlText
        }
    }
}
