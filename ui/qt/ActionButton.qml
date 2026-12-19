import QtQuick
import QtQuick.Controls

Button {
    id: control
    property bool primary: false
    property bool quiet: false
    property string hint: ""
    implicitHeight: 32
    implicitWidth: Math.max(32, contentItem.implicitWidth + 22)
    leftPadding: 10
    rightPadding: 10
    hoverEnabled: true
    opacity: enabled ? 1 : .48
    focusPolicy: Qt.StrongFocus
    Accessible.name: hint || text
    ToolTip.visible: hovered && hint.length > 0
    ToolTip.text: hint
    ToolTip.delay: 500
    background: Rectangle {
        radius: 7
        color: control.primary ? (control.down ? "#154ca0" : control.hovered ? "#3883f3" : "#2369d7")
            : control.down ? "#364c6585" : control.hovered ? "#254e769b" : control.quiet ? "transparent" : "#1557758f"
        border.color: control.visualFocus ? "#5294ff" : "transparent"
        border.width: 2
    }
    contentItem: Text {
        text: control.text
        textFormat: Text.PlainText
        font.pixelSize: 13
        font.weight: Font.Medium
        color: control.primary ? "white" : control.palette.windowText
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
}
