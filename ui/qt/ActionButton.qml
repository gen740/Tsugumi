import QtQuick
import QtQuick.Controls

Button {
    id: button
    property string symbol: ""
    property int iconSize: 14
    property string hint: ""
    property bool quiet: false
    property bool primary: false
    property bool leading: false
    property color ink: primary ? "white" : palette.windowText
    property color tint: palette.highlight
    property color surface: quiet ? "transparent" : Qt.alpha(ink, .09)
    property int rounding: 6
    implicitHeight: 24
    implicitWidth: Math.max(24, body.implicitWidth + (text ? 20 : 6))
    hoverEnabled: true
    opacity: enabled ? 1 : .44
    focusPolicy: Qt.StrongFocus
    Accessible.name: hint || text
    ToolTip.visible: hovered && hint.length > 0
    ToolTip.text: hint
    ToolTip.delay: 500
    background: Rectangle {
        radius: button.rounding
        color: button.primary ? button.tint : button.surface
        border.color: button.visualFocus ? button.palette.highlight : "transparent"
        border.width: 2
        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            color: Qt.alpha(button.ink, button.down ? .16 : button.hovered ? .08 : 0)
        }
    }
    contentItem: Item {
        Row {
            id: body
            spacing: 8
            anchors.verticalCenter: parent.verticalCenter
            x: button.leading ? 8 : Math.round((parent.width-width)/2)
            KindIcon { visible: !!kind; anchors.verticalCenter: parent.verticalCenter; kind: button.symbol; ink: button.ink; size: button.iconSize }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: button.text
                textFormat: Text.PlainText
                visible: text.length > 0
                font.pixelSize: 12
                font.weight: Font.Medium
                color: button.ink
            }
        }
    }
}
