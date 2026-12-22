import QtQuick
import QtQuick.Controls

CheckBox {
    id: choice
    required property var host
    property bool multiline: false
    implicitHeight: Math.max(28,implicitContentHeight+8)
    indicator: Rectangle {
        width: 15; height: 15; radius: 4
        x: choice.leftPadding; y: (choice.height-height)/2
        color: choice.checked ? choice.host.accent : choice.host.panel
        border.color: choice.visualFocus ? choice.host.ink : choice.checked ? choice.host.accent : choice.host.stroke
        Label {
            anchors.centerIn: parent; text: "✓"; color: "white"; font.weight: Font.Bold
            visible: choice.checked; font.pixelSize: 12
        }
    }
    contentItem: Label {
        leftPadding: choice.indicator.width+choice.spacing
        text: choice.text; textFormat: Text.PlainText; verticalAlignment: Text.AlignVCenter
        elide: choice.multiline ? Text.ElideNone : Text.ElideMiddle
        wrapMode: choice.multiline ? Text.Wrap : Text.NoWrap
    }
}
