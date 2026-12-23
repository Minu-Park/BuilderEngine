import QtQuick
import Playground.UI 1.0 as Ui

// Interactive-parameter slider (Playground.UI has no Slider). `value` is
// caller-owned authoritative state, like the other Ui controls: a drag or
// a key only updates the transient preview and emits valueRequested, and
// the preview clears when the caller publishes a new value. Step size
// follows the displayed precision (10^-decimals); every request is quantized to a step from
// `minimum` and clamped to [minimum, maximum]. Colors and sizes come from
// Ui.Theme roles/metrics only.
Item {
    id: root

    property real minimum: 0
    property real maximum: 1
    property real value: 0
    property int decimals: 0

    signal valueRequested(real requestedValue)

    property bool _hasPreview: false
    property real _previewValue: 0
    readonly property real displayValue: _hasPreview ? _previewValue : value
    // Both controls format their numbers with toFixed, which accepts 0–100 places.
    readonly property int precision: Math.max(0, Math.min(100, decimals))
    readonly property real stepValue: Math.pow(10, -precision)
    readonly property real fraction: maximum > minimum
        ? Math.max(0, Math.min(1, (displayValue - minimum) / (maximum - minimum)))
        : 0
    readonly property real handleSize: Ui.Theme.metrics["ITEM_CHECK_SIZE"]

    property alias track: sliderTrack
    property alias fill: sliderFill
    property alias handle: sliderHandle
    readonly property color handleBorderColor: sliderHandle.border.color

    implicitWidth: Ui.Theme.metrics["CONTROL_HEIGHT"] * 5
    implicitHeight: Ui.Theme.metrics["CONTROL_HEIGHT"]
    Accessible.role: Accessible.Slider

    function clampValue(candidate: real): real {
        if (maximum <= minimum)
            return minimum
        return Math.max(minimum, Math.min(maximum, candidate))
    }

    function quantize(candidate: real): real {
        var clamped = clampValue(candidate)
        var steps = Math.round((clamped - minimum) / stepValue)
        // A finite bound can exceed the range of the intermediate step count.
        if (!Number.isFinite(steps))
            return clamped
        return clampValue(Number((minimum + steps * stepValue).toFixed(precision)))
    }

    function requestValue(candidate: real) {
        var requested = quantize(candidate)
        _previewValue = requested
        _hasPreview = true
        valueRequested(requested)
    }

    function clearPreview() {
        _hasPreview = false
    }

    function valueFromX(x) {
        var usable = Math.max(1, width - handleSize)
        var ratio = Math.max(0, Math.min(1, (x - handleSize / 2) / usable))
        return minimum + ratio * (maximum - minimum)
    }

    onValueChanged: _hasPreview = false

    Keys.onPressed: (event) => {
        if (!enabled)
            return
        var step = stepValue
        if (event.key === Qt.Key_Left || event.key === Qt.Key_Down) {
            requestValue(displayValue - step)
            event.accepted = true
        } else if (event.key === Qt.Key_Right || event.key === Qt.Key_Up) {
            requestValue(displayValue + step)
            event.accepted = true
        } else if (event.key === Qt.Key_PageDown) {
            requestValue(displayValue - 10 * step)
            event.accepted = true
        } else if (event.key === Qt.Key_PageUp) {
            requestValue(displayValue + 10 * step)
            event.accepted = true
        } else if (event.key === Qt.Key_Home) {
            requestValue(minimum)
            event.accepted = true
        } else if (event.key === Qt.Key_End) {
            requestValue(maximum)
            event.accepted = true
        }
    }

    Rectangle {
        id: sliderTrack
        objectName: "parameterSliderTrack"
        x: root.handleSize / 2
        width: Math.max(0, root.width - root.handleSize)
        anchors.verticalCenter: parent.verticalCenter
        height: Ui.Theme.metrics["CONTROL_BORDER_WIDTH"] * 4
        radius: height / 2
        color: root.enabled ? Ui.Theme.colors.progressTrack : Ui.Theme.colors.disabledSurface
    }

    Rectangle {
        id: sliderFill
        objectName: "parameterSliderFill"
        x: sliderTrack.x
        y: sliderTrack.y
        height: sliderTrack.height
        width: sliderTrack.width * root.fraction
        radius: height / 2
        color: root.enabled ? Ui.Theme.colors.progressFill : Ui.Theme.colors.disabledText
    }

    Rectangle {
        id: sliderHandle
        objectName: "parameterSliderHandle"
        width: root.handleSize
        height: root.handleSize
        radius: width / 2
        x: (root.width - width) * root.fraction
        anchors.verticalCenter: parent.verticalCenter
        color: !root.enabled ? Ui.Theme.colors.disabledSurface
            : (hoverArea.containsMouse || root.activeFocus) ? Ui.Theme.colors.hover
            : Ui.Theme.colors.surface
        border.width: Ui.Theme.metrics["CONTROL_BORDER_WIDTH"]
        border.color: !root.enabled ? Ui.Theme.colors.statusBorder
            : root.activeFocus ? Ui.Theme.colors.focusBorder
            : Ui.Theme.colors.controlBorder
    }

    MouseArea {
        id: hoverArea
        anchors.fill: parent
        hoverEnabled: true
        enabled: root.enabled
        cursorShape: Qt.PointingHandCursor
        onPressed: (mouse) => {
            root.forceActiveFocus(Qt.MouseFocusReason)
            root.requestValue(root.valueFromX(mouse.x))
        }
        onPositionChanged: (mouse) => {
            if (pressed)
                root.requestValue(root.valueFromX(mouse.x))
        }
    }
}
