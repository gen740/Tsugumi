import QtQuick
import QtQuick.Controls
import QtQuick.Shapes

Item {
    id: node
    required property var viewport
    required property var modelData
    readonly property var host: viewport.host
    readonly property var session: host.session
    readonly property string kind: modelData.kind
    readonly property bool trigger: kind === "trigger"
    readonly property bool merge: kind === "merge"
    readonly property bool compact: trigger || merge || kind === "checkpoint" || kind === "collect"
    readonly property bool picked: viewport.selection.includes(modelData.key)
    readonly property string status: host.activity(modelData.key)
    readonly property string stage: session.activity[(session.scope ? session.scope + "/" : "") + modelData.key] ?? ""
    readonly property int step: ({prepare:1, evaluate:1, build:1, execute:2, validate:3, save:3, succeeded:4})[stage] ?? 0
    readonly property string count: host.count(modelData.key)
    readonly property bool current: step > 0 && step < 4
    readonly property color edge: picked || current ? host.accent : mouse.containsMouse || status ? viewport.port :
        host.dark ? "#575757" : "#bdbdbd"
    readonly property color fill: modelData.recording === "on" ? (host.dark ? "#344049" : "#e0eaf0") :
        modelData.recording === "live" ? (host.dark ? "#393531" : "#eee6e1") : (host.dark ? "#2b2b2b" : "#ffffff")
    objectName: "card:" + modelData.key
    x: modelData.left; y: modelData.top; width: modelData.w; height: modelData.h
    Accessible.role: Accessible.Button
    Accessible.name: modelData.title + ", " + host.kind(kind) + " " + (status || host.l("未実行"))
    Accessible.onPressAction: host.choose(modelData,false)
    Rectangle {
        anchors.fill: parent; visible: !node.merge
        radius: node.compact ? height / 2 : 9
        color: node.fill; border.color: node.edge; border.width: node.picked || node.current ? 2 : 1
    }
    Shape {
        anchors.fill: parent; visible: node.merge
        ShapePath {
            strokeColor: node.edge; strokeWidth: node.picked ? 2 : 1
            fillColor: node.fill; joinStyle: ShapePath.RoundJoin
            PathSvg { path: "M2 0 H" + (node.width-2) + " L" + node.width/2 + " " + node.height + " Z" }
        }
    }
    KindIcon {
        visible: node.merge || node.kind === "collect"
        anchors.centerIn: parent; anchors.verticalCenterOffset: node.merge ? -5 : 0
        kind: node.kind; ink: node.picked || node.status ? node.host.accent : node.host.muted; size: 14
    }
    Column {
        x: node.trigger ? 33 : 10; width: node.width - x - 25; visible: !node.merge && node.kind !== "collect"
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: node.compact ? 0 : ((node.modelData.inputs.length ? 1 : 0) - (node.modelData.outputs.length ? 1 : 0))*7.5
        spacing: 1
        Text {
            width: parent.width; text: node.modelData.title; textFormat: Text.PlainText
            color: node.host.ink; font.pixelSize: 12; font.weight: Font.DemiBold
            elide: Text.ElideRight; maximumLineCount: node.compact ? 1 : 2; wrapMode: Text.Wrap
        }
        Text {
            width: parent.width; visible: !node.compact && node.kind !== "draft"; opacity: node.viewport.zoom >= .55 ? 1 : 0
            text: (node.current ? node.step + "/3 " : "") + (node.status || node.host.l("未実行")) + (Number(node.count)>1 ? " ×" + node.count : "")
            color: node.current ? "#ee8c27" : node.stage === "failed" ? "#ed6257" : node.host.muted
            font.pixelSize: 10; font.weight: Font.Medium; elide: Text.ElideRight
        }
        Text {
            width: parent.width; visible: node.kind === "draft"; textFormat: Text.PlainText
            text: node.modelData.description || node.host.l("何を受け取り、何を出し、どう処理するかを書きます")
            wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight; color: node.host.muted; font.pixelSize: 11
        }
    }
    Column {
        visible: !node.compact && node.kind !== "subgraph" && node.kind !== "draft"
        anchors { right: parent.right; rightMargin: 9; verticalCenter: parent.verticalCenter }
        spacing: 4
        Repeater {
            model: 3
            delegate: Rectangle {
                required property int index
                width: 9; height: 9; radius: 5
                color: node.step > index+1 ? node.viewport.port : node.step === index+1 ? "#eb8829" : node.host.field
                border.color: node.step > index ? color : node.host.dark ? "#696969" : "#999999"
                border.width: 1.5
            }
        }
    }
    KindIcon {
        anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
        kind: "link"; visible: node.kind === "subgraph"; size: 12; ink: node.host.muted
    }
    Rectangle {
        anchors { right: parent.right; rightMargin: 7; verticalCenter: parent.verticalCenter }
        visible: node.trigger; width: 9; height: 9; radius: 5; color: node.status ? node.viewport.port : node.host.field
        border.color: node.status ? node.viewport.port : node.host.muted
    }
    Ports {
        names: node.modelData.inputs; pitch: node.modelData.inputPitch; output: false
        labels: !node.compact && pitch >= 26 && node.viewport.zoom >= .55; ink: node.host.muted; portColor: node.viewport.port
    }
    Ports {
        names: node.modelData.outputs; pitch: node.modelData.outputPitch; output: true
        labels: !node.compact && pitch >= 26 && node.viewport.zoom >= .55; ink: node.host.muted; portColor: node.viewport.port
    }
    MouseArea {
        id: mouse
        anchors.fill: parent; hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: event => {
            const context = event.button === Qt.RightButton
            if (!context || !node.picked) node.host.choose(node.modelData,false,
                !context && !!(event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier | Qt.MetaModifier)))
            else node.viewport.selection = node.viewport.selection.filter(key => key !== node.modelData.key).concat(node.modelData.key)
            if (event.button === Qt.RightButton) node.viewport.contextMenu()
        }
        onDoubleClicked: event => {
            if (event.button !== Qt.LeftButton) return
            if (node.kind === "subgraph") node.session.enter(node.modelData.key)
            else node.viewport.details(node.modelData)
        }
        ToolTip.visible: containsMouse && !!ToolTip.text
        ToolTip.delay: 650
        ToolTip.text: node.modelData.description || node.modelData.title
    }
    ActionButton {
        visible: node.trigger
        objectName: "trigger:" + node.modelData.key
        anchors.verticalCenter: parent.verticalCenter; x: 7; width: 20; height: 20; rounding: 10
        primary: true; tint: node.session.active ? "#ff4846" : node.host.accent
        enabled: node.session.active ? !node.session.busy : node.host.canRun
        symbol: node.session.active ? "stop" : "play"; iconSize: 11
        hint: node.host.l(node.session.active ? "実行を停止" : node.host.experiment ? "記録済みの入出力を再利用して実行" : "ワークフローを実行")
        onClicked: node.session.active ? node.session.cancelRun() : node.session.requestRun(node.host.experiment)
    }
}
