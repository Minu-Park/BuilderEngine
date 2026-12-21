import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic as Controls
import Builder.Editor
import Playground.UI 1.0 as Ui

// Script editor composition (Qt Quick port of the Playground Script Editor
// authoring UI): execution toolbar, page tabs over the code and interactive
// parameters pages, the embedded code surface with its status bar, and the
// console split below it. Host dialogs and execution stay with the host:
// file-open and Load/Unload/Limits surface as model requests, and save/open
// failures surface as errorOccurred for the host to present. Every color
// comes from Ui.Theme (the code surface derives its palette the same way).
FocusScope {
    id: root
    focus: true

    signal errorOccurred(string title, string message)

    // The model this view presents; the owned one is replaced when the host
    // assigns its own. Its bridge is the embedded editor's bridge.
    property ScriptEditorModel model: ownedModel
    property string currentPage: "code"
    // SplitView ratio, caller-owned: 1 keeps the console collapsed.
    property real splitFraction: 1.0
    readonly property bool consoleCollapsed: splitFraction >= 0.999
    // 32 DIP console header plus about 100 DIP of log area on first build.
    readonly property real consoleRevealHeight: 132
    readonly property var theme: Ui.Theme

    property alias codeEditor: editorView
    property alias bridge: editorView.bridge
    property alias documentCombo: fileCombo
    property alias pageTabs: viewTabs
    property alias pages: viewPages
    property alias consoleList: consoleView
    property alias editorFrame: editorFrame

    implicitWidth: 640
    implicitHeight: 560

    Rectangle {
        anchors.fill: parent
        color: Ui.Theme.colors.surface
    }

    ScriptEditorModel {
        id: ownedModel
    }

    onModelChanged: root.attachModelBridge()

    Component.onCompleted: root.attachModelBridge()

    function attachModelBridge() {
        if (model && editorView.bridge)
            model.bridge = editorView.bridge
    }

    function documentEntries() {
        var entries = []
        if (!model)
            return entries
        var documents = model.documents
        for (var i = 0; i < documents.length; ++i) {
            var label = String(documents[i].title)
            if (documents[i].modified)
                label += "*"
            entries.push({ "value": String(documents[i].id), "label": label })
        }
        return entries
    }

    function currentDocumentId() {
        if (!model)
            return ""
        var documents = model.documents
        var index = model.currentIndex
        return index >= 0 && index < documents.length ? String(documents[index].id) : ""
    }

    function saveCurrentDocument() {
        if (!model)
            return
        var result = model.saveCurrent()
        if (result && !result.ok && result.message)
            root.errorOccurred(qsTr("Save Error"), String(result.message))
    }

    function openScriptFile(path: string): bool {
        if (!model || !path)
            return false
        var result = model.openFile(path)
        if (!result.ok) {
            root.errorOccurred(qsTr("Load Error"), String(result.message || ""))
            return false
        }
        return true
    }

    function revealConsole() {
        if (!consoleCollapsed)
            return
        var usable = editorSplit.height - editorSplit.handleSize
        if (usable > consoleRevealHeight)
            splitFraction = 1 - consoleRevealHeight / usable
        else if (usable > 0)
            splitFraction = 0.5
        else
            splitFraction = 0.75
    }

    function consoleColor(style) {
        switch (style) {
        case "error":
            return Ui.Theme.colors.errorText
        case "warning":
            return Ui.Theme.colors.warningText
        case "success":
            return Ui.Theme.colors.success
        case "command":
            return Ui.Theme.colors.secondaryText
        default:
            return Ui.Theme.colors.text
        }
    }

    function parameterAt(index) {
        if (!model || index < 0 || index >= model.parameters.length)
            return null
        return model.parameters[index]
    }

    function parameterValue(index) {
        var parameter = parameterAt(index)
        return parameter ? Number(parameter.value) : 0
    }

    function formatParameterValue(parameter) {
        if (!parameter)
            return ""
        var decimals = Number(parameter.decimals)
        return decimals === 0 ? String(Math.round(Number(parameter.value)))
                              : Number(parameter.value).toFixed(decimals)
    }

    function formatParameterBound(bound, decimals) {
        var places = Number(decimals)
        return places === 0 ? String(Math.round(Number(bound))) : Number(bound).toFixed(places)
    }

    // "Ln N, Col M" of the caret, as legacy (logical lines, 1-based), from
    // the native document's line index: never a copy of the text.
    readonly property string caretStatus: {
        var edit = editorView.textEdit
        var bridge = editorView.bridge
        if (!edit || !bridge)
            return "Ln 1, Col 1"
        var revision = bridge.revision // re-evaluate on edits as well as moves
        var position = bridge.lineColumnAt(edit.cursorPosition)
        return "Ln " + position.line + ", Col " + position.column
    }

    Connections {
        target: root.model
        function onBuildStateChanged() {
            if (root.model && root.model.building)
                root.revealConsole()
        }
        function onBuildFinished(result) {
            root.revealConsole()
        }
    }

    // Outer split: the editor card and the separate console card are two
    // rounded cards below/above the splitter, so switching pages preserves
    // the console. Collapsed, the editor card fills the inset root with no
    // handle gap under it.
    Ui.SplitView {
        id: editorSplit
        objectName: "ProcessingEditorSplitter"
        anchors.fill: parent
        anchors.margins: Ui.Theme.metrics["SPACE_CONTENT"]
        orientation: Qt.Vertical
        secondCollapsed: root.consoleCollapsed
        firstFraction: root.splitFraction
        firstMinimum: 140
        secondMinimum: 84
        onResizeRequested: (fraction) => { root.splitFraction = fraction }

        // --- Editor surface frame: integrated header (page tabs left,
        // execution icons right, flush bottom border), then the page stack --
        // Native parity (Playground 60_processing.qss
        // QFrame#ProcessingEditorSurface): an 8px radius frame whose layout
        // is flush inside its border (1 DIP inset, matching the native
        // panels), so every horizontal separator runs edge-to-edge touching
        // the frame borders. CONTROL_RADIUS is the 8px token;
        // TREE_FRAME_RADIUS (10) and BUBBLE_RADIUS (9) are other surfaces.
        // The header is taller than the corner radius and the code page's
        // margins keep every opaque child clear of the inner corner arcs,
        // so no child paints over the corners at any radius.
        first: Rectangle {
            id: editorFrame
            objectName: "ProcessingEditorSurface"
            color: Ui.Theme.colors.surface
            radius: Ui.Theme.metrics["CONTROL_RADIUS"]
            border.width: Ui.Theme.metrics["CONTROL_BORDER_WIDTH"]
            border.color: Ui.Theme.colors.border

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: editorFrame.border.width
                spacing: 0

                // Integrated header bar: the flush bottom border spans the
                // full inner width, the page tabs sit on it (their 3px
                // half-pill overlaps the 1px rule, as native QTabBar), and
                // the execution icons align at the right end. At 32 DIP the
                // header is taller than the 8 DIP corner radius, so the pill
                // starts well below the top corner arcs.
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.max(28, Ui.Theme.metrics["CONTROL_HEIGHT"] + 2 * Ui.Theme.metrics["SPACE_TIGHT"])

                    Ui.Separator {
                        objectName: "ProcessingViewSeparator"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        z: 0
                        lineRole: "border"
                        orientation: Qt.Horizontal
                    }

                    RowLayout {
                        anchors.fill: parent
                        spacing: Ui.Theme.metrics["SPACE_ROW"]
                        z: 1

                        Ui.TabBar {
                            id: viewTabs
                            objectName: "ProcessingViewTabs"
                            Layout.fillHeight: true
                            Layout.alignment: Qt.AlignLeft
                            model: [
                                { "label": qsTr("Code Editor"), "value": "code" },
                                { "label": qsTr("Interactive Parameters"), "value": "parameters" }
                            ]
                            textRole: "label"
                            valueRole: "value"
                            currentValue: root.currentPage
                            Accessible.name: qsTr("Script views")
                            onActivated: (value) => { root.currentPage = value }
                        }

                        Item {
                            Layout.fillWidth: true
                        }

                        // Execution toolbar: icons only, text in tooltips/names.
                        RowLayout {
                            objectName: "ProcessingToolBar"
                            Layout.alignment: Qt.AlignVCenter
                            Layout.rightMargin: Ui.Theme.metrics["LAYOUT_COMPACT_INSET"]
                            spacing: Ui.Theme.metrics["SPACE_TIGHT"]

                            Ui.GlyphButton {
                                id: buildButton
                                objectName: "ProcessingCompileButton"
                                glyph: "wrench"
                                tooltip: qsTr("Build in Script Editor")
                                enabled: root.model ? root.model.canBuild : false
                                onClicked: {
                                    if (root.model)
                                        root.model.build()
                                }
                            }

                            Ui.GlyphButton {
                                id: loadToggleButton
                                objectName: "ProcessingEnableToggle"
                                checkable: true
                                uncheckedGlyph: "plug-disconnected"
                                checkedGlyph: "plug-connected"
                                checked: root.model ? root.model.loaded : false
                                // A click requests a change. The model may decline or complete later.
                                onToggled: checked = Qt.binding(() => root.model ? root.model.loaded : false)
                                tooltip: root.model && root.model.loaded ? qsTr("Unload script") : qsTr("Load script")
                                onClicked: {
                                    if (root.model)
                                        root.model.requestLoadToggle()
                                }
                            }

                            Ui.GlyphButton {
                                id: limitsButton
                                objectName: "ProcessingExecutionLimits"
                                glyph: "setting"
                                tooltip: qsTr("Script execution limits")
                                onClicked: {
                                    if (root.model)
                                        root.model.requestLimits()
                                }
                            }
                        }
                    }
                }

                StackLayout {
                    id: viewPages
                    objectName: "ProcessingViewPages"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    currentIndex: root.currentPage === "parameters" ? 1 : 0

                    // --- Code page ------------------------------------------
                    Item {
                        id: codePage
                        objectName: "ProcessingEditorContainer"

                        ColumnLayout {
                            anchors.fill: parent
                            spacing: 0

                            RowLayout {
                                objectName: "ProcessingTabBar"
                                Layout.fillWidth: true
                                Layout.leftMargin: Ui.Theme.metrics["SPACE_CONTENT"]
                                Layout.rightMargin: Ui.Theme.metrics["LAYOUT_COMPACT_INSET"]
                                Layout.topMargin: Ui.Theme.metrics["LAYOUT_CARD_INSET_Y"]
                                Layout.bottomMargin: Ui.Theme.metrics["LAYOUT_CARD_INSET_Y"]
                                spacing: Ui.Theme.metrics["SPACE_TIGHT"]

                                Ui.ComboBox {
                                    id: fileCombo
                                    objectName: "ProcessingScriptComboBox"
                                    Layout.preferredWidth: Ui.Theme.metrics["FIELD_CONTENT_HEIGHT"] * 10
                                    Layout.minimumWidth: 0
                                    Layout.alignment: Qt.AlignVCenter
                                    model: root.documentEntries()
                                    textRole: "label"
                                    valueRole: "value"
                                    currentIdentity: root.currentDocumentId()
                                    Accessible.name: qsTr("Script documents")
                                    onValueActivated: (value) => {
                                        if (!root.model)
                                            return
                                        var documents = root.model.documents
                                        for (var i = 0; i < documents.length; ++i) {
                                            if (String(documents[i].id) === String(value)) {
                                                root.model.select(i)
                                                break
                                            }
                                        }
                                    }
                                }

                                Item {
                                    Layout.fillWidth: true
                                }

                                Ui.GlyphButton {
                                    objectName: "ProcessingTabAddBtn"
                                    glyph: "plus-math"
                                    density: "compact"
                                    tooltip: qsTr("New Script")
                                    Layout.alignment: Qt.AlignVCenter
                                    onClicked: {
                                        if (root.model)
                                            root.model.newScript()
                                    }
                                }

                                Ui.GlyphButton {
                                    id: deleteScriptButton
                                    objectName: "ProcessingTabDeleteBtn"
                                    glyph: "minus"
                                    density: "compact"
                                    tooltip: qsTr("Delete Current Script")
                                    enabled: root.model ? root.model.canRemove : false
                                    Layout.alignment: Qt.AlignVCenter
                                    onClicked: {
                                        if (root.model)
                                            root.model.removeCurrent()
                                    }
                                }

                                Ui.GlyphButton {
                                    objectName: "ProcessingTabLoadBtn"
                                    glyph: "opened-folder"
                                    density: "compact"
                                    tooltip: qsTr("Load Script (.pgscript)")
                                    Layout.alignment: Qt.AlignVCenter
                                    onClicked: {
                                        if (root.model)
                                            root.model.requestOpen()
                                    }
                                }

                                Ui.GlyphButton {
                                    objectName: "ProcessingTabSaveBtn"
                                    glyph: "save"
                                    density: "compact"
                                    tooltip: qsTr("Save Script (.pgscript)")
                                    Layout.alignment: Qt.AlignVCenter
                                    onClicked: root.saveCurrentDocument()
                                }
                            }

                            Ui.Separator {
                                objectName: "ProcessingTabBarSeparator"
                                Layout.fillWidth: true
                                lineRole: "border"
                                orientation: Qt.Horizontal
                            }

                            CodeEditorView {
                                id: editorView
                                objectName: "ProcessingCodeEditor"
                                focus: true
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumHeight: 0
                            }

                            Rectangle {
                                id: editorStatusBar
                                objectName: "EditorStatusBar"
                                Layout.fillWidth: true
                                // 22 DIP: the FIELD_CONTENT_HEIGHT token.
                                Layout.preferredHeight: Ui.Theme.metrics["FIELD_CONTENT_HEIGHT"]
                                Layout.maximumHeight: Ui.Theme.metrics["FIELD_CONTENT_HEIGHT"]
                                // Transparent: editorFrame already paints the surface, so the
                                // status bar never paints over its bottom rounded corners.
                                color: "transparent"

                                ColumnLayout {
                                    anchors.fill: parent
                                    spacing: 0

                                    Ui.Separator {
                                        Layout.fillWidth: true
                                        lineRole: "border"
                                        orientation: Qt.Horizontal
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        Layout.leftMargin: Ui.Theme.metrics["SPACE_ROW"]
                                        Layout.rightMargin: Ui.Theme.metrics["SPACE_ROW"]
                                        spacing: Ui.Theme.metrics["SPACE_CONTENT"]

                                        Ui.Label {
                                            objectName: "EditorStatusCursorPos"
                                            text: root.caretStatus
                                            inkRole: "secondaryText"
                                        }

                                        Ui.Label {
                                            objectName: "EditorStatusFileType"
                                            text: "C++"
                                            inkRole: "secondaryText"
                                        }

                                        Ui.Label {
                                            objectName: "EditorStatusSaveStatus"
                                            text: root.model ? root.model.saveStatus : ""
                                            inkRole: "secondaryText"
                                        }

                                        Item {
                                            Layout.fillWidth: true
                                        }

                                        Ui.Label {
                                            objectName: "EditorStatusClangd"
                                            text: editorView.bridge.languageState !== ""
                                                  ? "clangd: " + editorView.bridge.languageState
                                                  : "clangd"
                                            inkRole: "secondaryText"
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // --- Interactive parameters page -------------------------
                    Item {
                        id: parameterPage
                        objectName: "ProcessingParameterPage"

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: Ui.Theme.metrics["SPACE_CONTENT"]
                            spacing: Ui.Theme.metrics["SPACE_ROW"]

                            Ui.Label {
                                objectName: "ProcessingParamEmpty"
                                visible: !root.model || root.model.parameters.length === 0
                                Layout.alignment: Qt.AlignLeft | Qt.AlignTop
                                text: qsTr("Build a script to edit its interactive parameters.")
                                inkRole: "secondaryText"
                            }

                            GridLayout {
                                objectName: "ProcessingInteractiveGridLayout"
                                visible: root.model && root.model.parameters.length > 0
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignTop
                                columns: 3
                                columnSpacing: Ui.Theme.metrics["SPACE_ROW"]
                                rowSpacing: Ui.Theme.metrics["SPACE_ROW"]

                                Repeater {
                                    id: parameterRepeater
                                    objectName: "parameterRepeater"
                                    // A stable count keeps delegates (and their
                                    // focus/drag state) alive across value edits.
                                    model: root.model ? root.model.parameters.length : 0

                                    delegate: RowLayout {
                                        id: parameterRow
                                        objectName: "parameterRow"
                                        required property int index
                                        Layout.columnSpan: 3
                                        Layout.fillWidth: true
                                        spacing: Ui.Theme.metrics["SPACE_ROW"]

                                        readonly property var parameter: root.parameterAt(index)
                                        readonly property string parameterName: parameter ? String(parameter.name) : ""
                                        readonly property bool isBool: parameter ? Boolean(parameter.isBool) : false

                                        Ui.Label {
                                            objectName: "ProcessingParamNameLabel"
                                            visible: !parameterRow.isBool
                                            Layout.alignment: Qt.AlignVCenter
                                            text: parameterRow.parameter ? String(parameterRow.parameter.displayName) : ""
                                        }

                                        Ui.CheckBox {
                                            objectName: "ProcessingParamCheckBox"
                                            visible: parameterRow.isBool
                                            Layout.alignment: Qt.AlignVCenter
                                            text: parameterRow.parameter ? String(parameterRow.parameter.displayName) : ""
                                            checkState: parameterRow.parameter && Number(parameterRow.parameter.value) >= 0.5
                                                        ? Qt.Checked : Qt.Unchecked
                                            onToggleIntent: (state) => {
                                                if (root.model)
                                                    root.model.setParameterValue(parameterRow.index,
                                                                                 state === Qt.Checked ? 1 : 0)
                                            }
                                        }

                                        Ui.NumericField {
                                            objectName: "ProcessingParamSpinBox"
                                            visible: !parameterRow.isBool
                                            Layout.alignment: Qt.AlignVCenter
                                            Layout.preferredWidth: Ui.Theme.metrics["FIELD_CONTENT_HEIGHT"] * 6
                                            Layout.minimumWidth: 0
                                            valueText: parameterRow.parameter
                                                       ? root.formatParameterValue(parameterRow.parameter) : ""
                                            intMode: !parameterRow.parameter || Number(parameterRow.parameter.decimals) === 0
                                            decimals: parameterRow.parameter ? Number(parameterRow.parameter.decimals) : 0
                                            minimumText: parameterRow.parameter
                                                         ? root.formatParameterBound(parameterRow.parameter.minimum,
                                                                                     parameterRow.parameter.decimals) : ""
                                            maximumText: parameterRow.parameter
                                                         ? root.formatParameterBound(parameterRow.parameter.maximum,
                                                                                     parameterRow.parameter.decimals) : ""
                                            stepText: parameterRow.parameter && Number(parameterRow.parameter.decimals) === 0
                                                      ? "1" : "0.1"
                                            placeholderText: parameterRow.parameter
                                                             ? String(parameterRow.parameter.displayName) : ""
                                            onCommitRequested: (text) => {
                                                if (root.model)
                                                    root.model.setParameterValue(parameterRow.index, Number(text))
                                            }
                                            onStepRequested: (delta) => {
                                                if (root.model)
                                                    root.model.setParameterValue(parameterRow.index,
                                                                                 root.parameterValue(parameterRow.index) + Number(delta))
                                            }
                                        }

                                        ParameterSlider {
                                            objectName: "ProcessingParamSlider"
                                            visible: !parameterRow.isBool
                                            Layout.alignment: Qt.AlignVCenter
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            minimum: parameterRow.parameter ? Number(parameterRow.parameter.minimum) : 0
                                            maximum: parameterRow.parameter ? Number(parameterRow.parameter.maximum) : 1
                                            decimals: parameterRow.parameter ? Number(parameterRow.parameter.decimals) : 0
                                            value: parameterRow.parameter ? Number(parameterRow.parameter.value) : 0
                                            Accessible.name: parameterRow.parameter
                                                           ? String(parameterRow.parameter.displayName) : ""
                                            onValueRequested: (requestedValue) => {
                                                if (root.model)
                                                    root.model.setParameterValue(parameterRow.index, requestedValue)
                                            }
                                        }
                                    }
                                }
                            }

                            Item {
                                Layout.fillHeight: true
                            }
                        }
                    }
                }
            }
        }

        // --- Separate console card: outside both pages, so switching pages
        // preserves its visibility, content, scroll and height --------------
        second: Rectangle {
            id: consoleCard
            objectName: "ProcessingConsoleContainer"
            color: Ui.Theme.colors.surface
            radius: Ui.Theme.metrics["CONTROL_RADIUS"]
            border.width: Ui.Theme.metrics["CONTROL_BORDER_WIDTH"]
            border.color: Ui.Theme.colors.border

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: consoleCard.border.width
                spacing: 0

                Rectangle {
                    id: consoleHeader
                    objectName: "ProcessingConsoleHeader"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.max(28, Ui.Theme.metrics["CONTROL_HEIGHT"] + 2 * Ui.Theme.metrics["SPACE_TIGHT"])
                    color: "transparent"
                    topLeftRadius: Math.max(0, consoleCard.radius - consoleCard.border.width)
                    topRightRadius: Math.max(0, consoleCard.radius - consoleCard.border.width)
                    bottomLeftRadius: 0
                    bottomRightRadius: 0

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Ui.Theme.metrics["SPACE_CONTENT"]
                        anchors.rightMargin: Ui.Theme.metrics["LAYOUT_COMPACT_INSET"]
                        spacing: Ui.Theme.metrics["SPACE_TIGHT"]

                        Ui.Label {
                            objectName: "ProcessingConsoleTitle"
                            text: qsTr("Console Logs")
                            sizeRole: "caption"
                            font.weight: Ui.Theme.fonts["WEIGHT_WIDGET_BOLD"]
                            Layout.alignment: Qt.AlignVCenter
                        }

                        Item {
                            Layout.fillWidth: true
                        }

                        Controls.AbstractButton {
                            id: clearButton
                            objectName: "ProcessingConsoleClear"
                            Layout.alignment: Qt.AlignVCenter
                            text: qsTr("Clear")
                            enabled: root.model && root.model.console ? root.model.console.count > 0 : false
                            Accessible.name: qsTr("Clear console logs")
                            Controls.ToolTip.text: qsTr("Clear console logs")
                            Controls.ToolTip.delay: Ui.ToolTipStyle.defaultDelay
                            Controls.ToolTip.visible: hovered
                            Controls.ToolTip.onVisibleChanged: if (Controls.ToolTip.visible) Ui.ToolTipStyle.apply(Controls.ToolTip.toolTip)
                            leftPadding: Ui.Theme.metrics["SPACE_TIGHT"]
                            rightPadding: Ui.Theme.metrics["SPACE_TIGHT"]
                            topPadding: 2
                            bottomPadding: 2
                            onClicked: if (root.model) root.model.clearConsole()

                            contentItem: Text {
                                text: clearButton.text
                                color: !clearButton.enabled ? Ui.Theme.colors.disabledText
                                    : (clearButton.hovered || clearButton.down) ? Ui.Theme.colors.text
                                    : Ui.Theme.colors.secondaryText
                                font.family: Ui.Theme.fonts.family
                                font.pixelSize: Ui.Theme.fonts["FONT_CAPTION"]
                                font.weight: Ui.Theme.fonts["WEIGHT_EMPHASIS"]
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }

                            background: Rectangle {
                                color: "transparent"
                                radius: Ui.Theme.metrics["COMPACT_ACTION_RADIUS"]
                                border.width: Ui.Theme.metrics["CONTROL_BORDER_WIDTH"]
                                border.color: (clearButton.visualFocus && clearButton.enabled)
                                                ? Ui.Theme.colors.focusBorder : "transparent"
                            }
                        }

                        Ui.GlyphButton {
                            objectName: "ProcessingConsoleClose"
                            glyph: "close"
                            density: "compact"
                            tooltip: qsTr("Close panel")
                            Accessible.name: qsTr("Close console panel")
                            Layout.alignment: Qt.AlignVCenter
                            onClicked: root.splitFraction = 1.0
                        }
                    }
                }

                Ui.Separator {
                    objectName: "ProcessingConsoleHeaderSeparator"
                    Layout.fillWidth: true
                    lineRole: "border"
                    orientation: Qt.Horizontal
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: 0

                    ListView {
                        id: consoleView
                        objectName: "ProcessingConsoleLog"
                        // Flush with its pane (like the code editor's
                        // Flickable) so this scrollbar shares the code
                        // editor scrollbar's 4 DIP top/bottom padding
                        // from Ui.VerticalScrollBar instead of gaining
                        // SPACE_TIGHT on top of it. The Flickable content
                        // margins (SPACE_ROW, 8 DIP) keep the same text
                        // inset the former 4+4 DIP split produced, and
                        // the scrollbar's own 4 DIP bottom padding plus
                        // the card border keep its thumb clear of the
                        // card's rounded bottom corners.
                        anchors.fill: parent
                        topMargin: Ui.Theme.metrics["SPACE_ROW"]
                        bottomMargin: Ui.Theme.metrics["SPACE_ROW"]
                        spacing: Ui.Theme.metrics["LAYOUT_TEXT_SPACING"]
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        model: root.model ? root.model.console : null
                        Controls.ScrollBar.vertical: Ui.VerticalScrollBar {
                            id: consoleScrollBar
                            objectName: "ProcessingConsoleScrollBar"
                        }
                        onCountChanged: positionViewAtEnd()

                        delegate: Item {
                            id: consoleRow
                            objectName: "consoleRow"
                            required property string text
                            required property string style
                            required property int line
                            required property int index
                            property string rowStyle: style
                            property int rowLine: line
                            readonly property string rowFontFamily: consoleRowText.font.family
                            width: consoleView.width
                            height: consoleRowText.implicitHeight

                            Text {
                                id: consoleRowText
                                objectName: "consoleRowText"
                                x: Ui.Theme.metrics["SPACE_CONTENT"]
                                // Constant right gutter reserved up front:
                                // SPACE_CONTENT on the right beyond the
                                // scrollbar's track width, whether the bar
                                // is shown or hidden, so adding overflowing
                                // lines never rewraps this text.
                                width: Math.max(0, parent.width
                                    - 2 * Ui.Theme.metrics["SPACE_CONTENT"]
                                    - consoleScrollBar.implicitWidth)
                                text: consoleRow.text
                                color: root.consoleColor(consoleRow.style)
                                font.family: Ui.Theme.fonts.FONT_MONO
                                font.pixelSize: Ui.Theme.fonts["FONT_CAPTION"]
                                elide: Text.ElideNone
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            MouseArea {
                                anchors.fill: parent
                                onDoubleClicked: {
                                    if (root.model && root.model.revealConsoleLine(consoleRow.index)) {
                                        root.currentPage = "code"
                                        editorView.textEdit.forceActiveFocus()
                                    }
                                }
                            }
                        }
                    }

                    Connections {
                        target: root.model ? root.model.console : null
                        function onCountChanged() {
                            consoleView.positionViewAtEnd()
                        }
                    }
                }
            }
        }
    }
}
