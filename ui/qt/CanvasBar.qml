import QtQuick
import QtQuick.Controls

Item {
    id: bar
    required property var viewport
    readonly property var host: viewport.host
    readonly property var session: host.session
    function l(text) { return host.l(text) }
    component Capsule: Rectangle {
        color: bar.host.material; radius: 15; height: 30
        anchors.bottom: parent.bottom; anchors.bottomMargin: 10
    }
    Timer { id: zoomNotice; interval: 1000 }
    Connections {
        target: bar.viewport
        function onZoomed() { zoomNotice.restart() }
    }
    Capsule {
        visible: zoomNotice.running
        x: 10; width: percent.width + 20
        Text {
            id: percent
            anchors.centerIn: parent
            text: Math.round(bar.viewport.zoom * 100) + "%"
            color: bar.host.ink; font.pixelSize: 12
        }
    }
    Capsule {
        visible: bar.host.showSidebar || !bar.host.connected || bar.host.actions.saving
        anchors.right: parent.right; anchors.rightMargin: 10
        width: controls.width+20
        Row {
            id: controls
            anchors.centerIn: parent; spacing: 5
            ActionButton {
                objectName: "arrange"; symbol: "grid"; quiet: true; ink: bar.host.muted
                visible: bar.host.showSidebar
                enabled: bar.host.editable; hint: bar.l("整列（配置だけを変更）"); onClicked: bar.host.actions.arrange()
            }
            ActionButton {
                visible: bar.host.showSidebar
                symbol: "verified"; width: 34; height: 21; ink: bar.host.muted; rounding: 5
                objectName: "validate"
                hint: bar.l("検証"); enabled: bar.host.editable
                onClicked: bar.host.actions.validate()
            }
            Rectangle { visible: bar.host.showSidebar; width: 1; height: 16; color: bar.host.stroke; anchors.verticalCenter: parent.verticalCenter }
            ActionButton {
                objectName: "connectRun"; symbol: "revision"; height: 21; iconSize: 12; rounding: 5
                enabled: bar.session.canConnect && !bar.host.locked
                text: bar.host.actions.saving ? bar.l("保存中…") : bar.host.connected ? "rev " + bar.session.revision + " " + bar.l("保存済み") : bar.l("未接続")
                hint: bar.host.connected ? bar.l("保存・同期の詳細") : bar.l("接続")
                onClicked: {
                    if (bar.host.connected) sync.popup()
                    else bar.host.actions.projectTrust({}, () => bar.session.inspect())
                }
                Menu {
                    id: sync
                    MenuItem { text: bar.l("確定 revision") + "   " + bar.session.revision; enabled: false }
                    MenuSeparator {}
                    MenuItem { objectName: "reloadExternal"; text: bar.l("外部の変更を再読込")
                        onTriggered: bar.host.actions.reloadExternal(bar.session.revision,[]) }
                    MenuItem { text: bar.l("版の履歴…"); onTriggered: bar.host.actions.versions() }
                }
            }
        }
    }
}
