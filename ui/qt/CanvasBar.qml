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
    Capsule {
        x: 10; width: zoomTools.width + 12
        Row {
            id: zoomTools; anchors.centerIn: parent
            ActionButton {
                text: Math.round(bar.viewport.zoom * 100) + "%"; quiet: true
                hint: bar.l("100% で表示")
                onClicked: zoomMenu.popup()
                Menu {
                    id: zoomMenu
                    MenuItem { text: bar.l("全体表示"); onTriggered: bar.viewport.fit() }
                    MenuItem { text: bar.l("100% で表示"); onTriggered: bar.viewport.zoomBy(1 / bar.viewport.zoom) }
                    MenuItem { text: bar.l("拡大"); onTriggered: bar.viewport.zoomBy(1.2) }
                    MenuItem { text: bar.l("縮小"); onTriggered: bar.viewport.zoomBy(1/1.2) }
                }
            }
            ActionButton {
                objectName: "arrange"; symbol: "grid"; quiet: true; ink: bar.host.muted
                enabled: bar.host.editable; hint: bar.l("整列（配置だけを変更）"); onClicked: bar.host.actions.arrange()
            }
        }
    }
    Capsule {
        anchors.right: parent.right; anchors.rightMargin: 10
        width: controls.width+20
        Row {
            id: controls
            anchors.centerIn: parent; spacing: 5
            ActionButton {
                symbol: "verified"; width: 34; height: 21; ink: bar.host.muted; rounding: 5
                objectName: "validate"
                hint: bar.l("検証"); enabled: bar.host.editable
                onClicked: bar.host.actions.validate()
            }
            Rectangle { width: 1; height: 16; color: bar.host.stroke; anchors.verticalCenter: parent.verticalCenter }
            ActionButton {
                objectName: "connectRun"; symbol: "revision"; height: 21; iconSize: 12; rounding: 5
                enabled: bar.session.canConnect && !bar.host.locked
                text: bar.width < 445 ? "" : bar.host.connected ? "rev " + bar.session.revision + " " + bar.l("保存済み") : bar.l("未接続")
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
            Rectangle { width: 1; height: 16; color: bar.host.stroke; anchors.verticalCenter: parent.verticalCenter }
            Repeater {
                model: ["log","timeline","terminal"]
                delegate: ActionButton {
                    required property string modelData
                    required property int index
                    objectName: "panel:" + modelData
                    symbol: modelData; height: 21; width: 34; rounding: 5
                    hint: bar.l(["ログの表示切替","タイムラインの表示切替","ターミナルの表示切替"][index])
                    primary: bar.host.bottom === modelData; ink: primary ? "white" : bar.host.muted
                    onClicked: bar.host.togglePanel(modelData)
                }
            }
        }
    }
}
