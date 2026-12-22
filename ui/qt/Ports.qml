import QtQuick

Item {
    required property var names
    required property bool output
    required property bool labels
    required property color ink
    required property color portColor
    property real pitch: 0
    id: rail
    width: parent.width
    y: output ? parent.height : 0
    Repeater {
        model: rail.names
        delegate: Rectangle {
            required property int index
            required property string modelData
            x: (rail.pitch ? rail.width/2 + (index - (rail.names.length - 1)/2)*rail.pitch :
                (index + 1) * rail.width / (rail.names.length + 1)) - 4
            y: -4
            width: 8
            height: 8
            radius: rail.output ? 4 : 1
            color: rail.portColor
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                y: rail.output ? -12 : 6
                text: parent.modelData
                visible: rail.labels
                font.pixelSize: 10
                textFormat: Text.PlainText
                color: rail.ink
                width: (rail.names.length === 1 ? rail.width : rail.pitch || rail.width / (rail.names.length + 1)) - 2
                horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight
            }
        }
    }
}
