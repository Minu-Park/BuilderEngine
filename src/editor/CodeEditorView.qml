import QtQuick
import Builder.Editor
import Playground.UI 1.0 as Ui

// Code surface: a TextEdit projection over the native document (Engine).
// Colors come from the Builder.Editor palette derived from Ui.Theme base
// roles, so a live theme change recolors without reloading text.
FocusScope {
    id: root

    property alias bridge: bridge
    property alias textEdit: edit
    property alias flickable: flick
    property alias gutter: gutter
    property alias decorations: decorations
    property alias editorPalette: editorPalette
    // Exposed read-only presentation handles for theme-authority tests.
    property alias background: backgroundRect
    readonly property var theme: Ui.Theme

    implicitWidth: 640
    implicitHeight: 480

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

        function ensureVisible(r) {
            if (contentY >= r.y)
                contentY = r.y
            else if (contentY + height <= r.y + r.height)
                contentY = r.y + r.height - height
        }

        TextEdit {
            id: edit
            width: flick.width
            leftPadding: 8
            textMargin: 0
            focus: true
            activeFocusOnPress: true
            wrapMode: TextEdit.Wrap
            textFormat: TextEdit.PlainText
            selectByMouse: true
            persistentSelection: true
            color: editorPalette.text
            selectionColor: editorPalette.selection
            selectedTextColor: editorPalette.text
            font.family: Ui.Theme.fonts.FONT_MONO
            font.pixelSize: 13
            tabStopDistance: fontMetrics.advanceWidth(" ") * 4

            FontMetrics {
                id: fontMetrics
                font: edit.font
            }

            onCursorRectangleChanged: flick.ensureVisible(cursorRectangle)

            Keys.onPressed: (event) => {
                if (bridge.handleKey(event.key, event.modifiers, event.text,
                                     selectionStart, selectionEnd, cursorPosition))
                    event.accepted = true
            }
        }
    }
}
