import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: strip
    required property var host
    readonly property var session: host.session
    property alias activity: mcp
    readonly property real inset: host.mac && host.visibility !== Window.FullScreen ? 80 : 12
    readonly property string scope: session.scope
    readonly property var crumbs: session.hierarchy.filter(row => !row.scope || scope === row.scope || scope.startsWith(row.scope + "/"))
    function l(text) { return host.l(text) }
    component Circle: ActionButton {
        width: 34; height: 34; rounding: 17
        surface: strip.host.material; ink: strip.host.muted
    }
    Circle {
        id: sidebar
        objectName: "toggleSidebar"
        anchors.verticalCenter: parent.verticalCenter
        x: strip.inset; symbol: "sidebar"; iconSize: 15
        hint: strip.l(strip.host.showSidebar ? "サイドバーを隠す" : "サイドバーを表示")
        onClicked: strip.host.showSidebar = !strip.host.showSidebar
    }
    Rectangle {
        x: sidebar.x + sidebar.width + 6
        anchors.verticalCenter: parent.verticalCenter
        height: 34; radius: 17; color: strip.host.material
        width: Math.min(path.implicitWidth + 16, Math.max(0,actions.x - x - 10))
        clip: true
        RowLayout {
            id: path
            anchors { fill: parent; leftMargin: 8; rightMargin: 8 }
            spacing: 1
            ActionButton {
                objectName: "back"
                visible: !!strip.scope; symbol: "left"; iconSize: 12; quiet: true; ink: strip.host.muted
                hint: strip.l("戻る"); onClicked: strip.session.back()
            }
            Repeater {
                model: strip.crumbs
                delegate: AbstractButton {
                    id: crumb
                    required property var modelData
                    required property int index
                    Layout.minimumWidth: 0; Layout.fillWidth: true
                    implicitWidth: crumbText.implicitWidth + (index ? 16 : 4); implicitHeight: 28
                    Accessible.name: modelData.name
                    onClicked: {
                        if (!index && !strip.scope) strip.host.showSidebar = !strip.host.showSidebar
                        else strip.session.navigate(modelData.scope)
                    }
                    contentItem: RowLayout {
                        spacing: 4
                        KindIcon { visible: crumb.index > 0; kind: "right"; size: 11; ink: strip.host.muted }
                        Text {
                            id: crumbText
                            Layout.fillWidth: true
                            text: crumb.modelData.name; textFormat: Text.PlainText; font.pixelSize: 12; font.weight: Font.DemiBold
                            elide: Text.ElideRight; horizontalAlignment: Text.AlignHCenter
                            color: crumb.index && crumb.modelData.scope === strip.scope ? strip.host.accent : strip.host.ink
                        }
                    }
                }
            }
        }
    }
    Row {
        id: actions
        anchors.verticalCenter: parent.verticalCenter
        x: strip.width - 14 - width; spacing: 8
        Rectangle {
            height: 34; radius: 17; color: strip.host.material; width: run.implicitWidth + 12
            Row {
                id: run
                anchors.centerIn: parent
                spacing: 7
                Item {
                    id: indicator
                    objectName: "runState"
                    anchors.verticalCenter: parent.verticalCenter
                    width: 15; height: 15
                    readonly property string state: strip.session.state || "idle"
                    readonly property bool active: strip.session.active
                    readonly property bool running: active || (strip.session.runId !== "" && hold.running)
                    readonly property string label: running && !strip.session.active ? strip.l("実行中") :
                        strip.host.runLabel(state)
                    Accessible.role: Accessible.StaticText
                    Accessible.name: label
                    Accessible.description: clock.text
                    HoverHandler { id: hover }
                    ToolTip.visible: hover.hovered
                    ToolTip.text: label
                    // Keep brief runs visible for a moment, as in CanvasRunControl.
                    Timer { id: hold; interval: 800 }
                    onActiveChanged: if (active) hold.restart()
                    KindIcon {
                        visible: indicator.running; kind: "settings"; ink: "#ff9f0a"; size: 15
                        RotationAnimator on rotation { running: visible; from: 0; to: 360; duration: 3600; loops: Animation.Infinite }
                    }
                    Rectangle {
                        anchors.fill: parent; radius: width/2; visible: !indicator.running
                        readonly property string mark: ({succeeded:"check", cancelled:"stop", failed:"close"})[indicator.state] ?? ""
                        color: ({succeeded:"#38c96a", cancelled:"#ac8867", failed:"#ff5948"})[indicator.state] ?? "transparent"
                        border.width: mark ? 0 : 1.4; border.color: strip.host.muted
                        KindIcon { anchors.centerIn: parent; visible: !!kind; kind: parent.mark; ink: strip.host.paper; size: 11 }
                    }
                }
                Text {
                    visible: text.length > 0
                    anchors.verticalCenter: parent.verticalCenter
                    color: strip.host.ink; font.pixelSize: 11; elide: Text.ElideRight
                    width: Math.min(implicitWidth,Math.max(0,strip.width - strip.inset - 300))
                    text: [strip.session.partialRun ? strip.l("実験モード") : "",
                           strip.session.usesPartialResult ? strip.l("再利用あり") : ""].filter(Boolean).join(" · ")
                }
                Text {
                    id: clock
                    anchors.verticalCenter: parent.verticalCenter
                    color: strip.host.muted; font.pixelSize: 12; font.weight: Font.DemiBold
                    font.features: { "tnum": 1 }
                    property double now: Date.now()
                    function digits(n) { return String(Math.floor(n)).padStart(2,"0") }
                    readonly property real elapsed: strip.session.startTime ? Math.max(0,(strip.session.endTime || now)-strip.session.startTime) : 0
                    text: strip.session.busy && !strip.session.active ? strip.l("準備中") :
                        digits(elapsed/3600000) + ":" + digits(elapsed/60000%60) + ":" + digits(elapsed/1000%60) + "." + digits(elapsed/10%100)
                    Timer { interval: 50; repeat: true; running: strip.visible && strip.session.active; onTriggered: clock.now = Date.now() }
                }
                ActionButton {
                    id: mode
                    objectName: "mode"
                    anchors.verticalCenter: parent.verticalCenter; quiet: true
                    symbol: strip.host.experiment ? "flask" : "workflow"; ink: strip.host.experiment ? strip.host.accent : strip.host.muted
                    hint: strip.l(strip.host.experiment ? "実験モード：定義と入力が一致する Card の保存済み出力を使います。" : "通常モード：ワークフロー全体を実行します。")
                    enabled: !strip.host.locked; onClicked: strip.host.experiment = !strip.host.experiment
                }
            }
            AbstractButton {
                objectName: "showResults"
                x: 0; y: 0; height: parent.height; width: mode.x + run.x
                Accessible.name: strip.l("実行結果") + " · " + indicator.label + " · " + clock.text
                hoverEnabled: true
                ToolTip.visible: hovered; ToolTip.text: strip.l("実行結果")
                onClicked: strip.host.showResults()
            }
        }
        Circle {
            objectName: "toggleMcpActivity"; enabled: strip.session.canConnect
            symbol: "activity"; iconSize: 16; hint: strip.l("MCP の操作履歴")
            onClicked: strip.host.toggleMcpActivity()
            McpActivity { id: mcp; host: strip.host; x: parent.width-width; y: parent.height+8 }
        }
    }
}
