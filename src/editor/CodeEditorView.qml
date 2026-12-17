import QtQuick
import Builder.Editor
import Playground.UI 1.0 as Ui

// Code surface: a TextEdit projection over the native document (Engine).
FocusScope {
    id: root

    property alias bridge: bridge
    property alias textEdit: edit
    property alias flickable: flick
    property alias gutter: gutter
    // Exposed read-only presentation handles for the Gate 2 theme-authority
    // test; behavior is unchanged.
    property alias background: backgroundRect
    readonly property var theme: Ui.Theme

    implicitWidth: 640
    implicitHeight: 480

    Rectangle {
        id: backgroundRect
        anchors.fill: parent
        color: Ui.Theme.colors.surface
    }

    CodeDocumentBridge {
        id: bridge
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
        contentY: flick.contentY
        font: edit.font
        backgroundColor: Ui.Theme.colors.surface
        borderColor: Ui.Theme.colors.border
        lineNumberColor: Ui.Theme.colors.secondaryText
        continuationColor: Ui.Theme.colors.disabledText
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
            color: Ui.Theme.colors.text
            selectionColor: Ui.Theme.colors.selection
            selectedTextColor: Ui.Theme.colors.text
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
