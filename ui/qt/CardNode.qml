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
    readonly property string path: (session.scope ? session.scope + "/" : "") + modelData.key
    readonly property var record: host.results.summaries[path]
    readonly property string stage: session.activity[path] || record?.state || ""
    readonly property string status: host.states[stage] || stage
    readonly property var steps: ({preparing:1, prepare:1, evaluate:1, build:1, running:2, execute:2, validate:3, save:3})
    readonly property int step: steps[stage] ?? 0
    readonly property string count: host.count(modelData.key) || String(record?.invocation ?? "")
    readonly property bool current: step > 0
    readonly property bool reused: stage === "succeeded" && !!record?.reused_run
    readonly property bool detailed: picked || hover.hovered
    readonly property bool showStages: !compact && kind === "code" && (detailed || current || stage === "failed")
    readonly property bool quiet: !reused && (!stage || ["idle","not_started","succeeded"].includes(stage))
    readonly property string summary: {
        if (kind === "invalid") return host.l("定義エラー")
        if (stage === "failed" && record?.diagnostic)
            return record.diagnostic
        const title = reused ? host.l("出力を再利用") : quiet && stage !== "succeeded" ? host.l("未実行") : status
        const ms = record?.duration_ms
        const duration = stage === "succeeded" && !reused && ms != null ?
            " · " + (ms < 1000 ? ms + " ms" : (ms / 1000).toFixed(1) + " s") : ""
        return (step ? step + "/3 " : "") + title + (Number(count)>1 ? " ×" + count : "") + duration
    }
    function stageStatus(index) {
        const n = index + 1
        if (current) return n < step ? "done" : n === step ? "running" : "pending"
        if (reused) return "reused"
        if (["blocked","skipped","cancelled"].includes(stage)) return stage
        const parts = record?.stages?.filter(part => steps[part.phase] === n) ?? []
        if (parts.length) return parts[parts.length - 1].outcome ?? "pending"
        return stage === "succeeded" ? "done" : "pending"
    }
    HoverHandler { id: hover }
    readonly property color edge: picked ? host.accent :
        kind === "invalid" || stage === "failed" ? "#ed6257" :
        current ? "#ee8c27" :
        kind === "draft" || host.highContrast ? host.muted : "transparent"
    readonly property real edgeWidth: edge.a === 0 ? 0 : picked || current ? 2 : 1
    readonly property color fill: modelData.recording === "on" ? (host.dark ? "#344049" : "#e0eaf0") :
        modelData.recording === "live" ? (host.dark ? "#393531" : "#eee6e1") : (host.dark ? "#2b2b2b" : "#efeff1")
    objectName: "card:" + modelData.key
    x: modelData.left; y: modelData.top; width: modelData.w; height: modelData.h
    Accessible.role: Accessible.Button
    Accessible.name: modelData.title + ", " + host.kind(kind) + " " + summary
    Accessible.onPressAction: host.choose(modelData,false)
    Rectangle {
        anchors.fill: parent; visible: !node.merge
        radius: node.compact ? height / 2 : 9
        color: node.fill; border.color: node.edge; border.width: node.kind === "draft" && !node.picked ? 0 : node.edgeWidth
    }
    Shape {
        anchors.fill: parent; visible: node.kind === "draft" && !node.picked
        ShapePath {
            strokeColor: node.edge; strokeWidth: 1; strokeStyle: ShapePath.DashLine; dashPattern: [5,3]
            fillColor: "transparent"
            PathRectangle { width: node.width; height: node.height; radius: 9 }
        }
    }
    Shape {
        anchors.fill: parent; visible: node.merge
        ShapePath {
            strokeColor: node.edge; strokeWidth: node.edgeWidth || -1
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
        x: node.trigger ? 33 : node.compact || node.kind === "draft" ? 10 : 25
        width: node.width - x - 25; visible: !node.merge && node.kind !== "collect"
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: node.compact ? 0 : ((node.modelData.inputs.length ? 1 : 0) - (node.modelData.outputs.length ? 1 : 0))*7.5
        spacing: 1
        Text {
            width: parent.width; text: node.modelData.title; textFormat: Text.PlainText
            horizontalAlignment: node.compact ? Text.AlignLeft : Text.AlignHCenter
            color: node.host.ink; font.pixelSize: 12; font.weight: Font.DemiBold
            elide: Text.ElideRight; maximumLineCount: node.compact ? 1 : 2; wrapMode: Text.Wrap
        }
        Text {
            width: parent.width; visible: !node.compact && node.kind !== "draft" &&
                (node.detailed || node.current || node.kind === "invalid" || (!node.quiet && node.viewport.zoom >= .55))
            text: node.summary; textFormat: Text.PlainText; horizontalAlignment: Text.AlignHCenter
            color: node.current ? "#ee8c27" : node.stage === "failed" ? "#ed6257" : node.host.muted
            font.pixelSize: 10; font.weight: Font.Medium; elide: Text.ElideRight
        }
        Text {
            width: parent.width; visible: node.kind === "draft"; textFormat: Text.PlainText
            text: node.modelData.description || node.host.l("何を受け取り、何を出し、どう処理するかを書きます")
            wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight; color: node.host.muted; font.pixelSize: 11
        }
    }
    Text {
        visible: !node.compact && !node.showStages && node.kind !== "draft" && !(node.kind === "subgraph" && node.detailed)
        anchors { right: parent.right; rightMargin: 9; verticalCenter: parent.verticalCenter }
        width: 13; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 12; font.weight: Font.DemiBold
        text: node.kind === "invalid" ? "×" : node.reused ? "↺" :
            ({succeeded:"✓", failed:"×", blocked:"⊘", skipped:"↷", cancelled:"■"})[node.stage] || (node.quiet ? "○" : "◷")
        color: node.kind === "invalid" || node.stage === "failed" ? "#ed6257" :
            node.stage === "succeeded" ? node.host.accent : node.host.muted
    }
    Column {
        z: 1; visible: node.showStages
        anchors { right: parent.right; rightMargin: 7; verticalCenter: parent.verticalCenter }
        Repeater {
            model: 3
            delegate: AbstractButton {
                id: dot
                required property int index
                readonly property string status: node.stageStatus(index)
                width: 13; height: 13; hoverEnabled: true
                Accessible.name: node.host.l(["ビルド","実行","検証"][index]) + " · " + (node.host.states[status] || status)
                ToolTip.visible: hovered; ToolTip.text: Accessible.name
                enabled: Number(node.count) > 0 && !!node.session.runId && status !== "pending" && status !== "blocked"
                onClicked: node.host.results.openLog({card:{segments:node.path.split("/")}, invocation:node.count},index === 0,node.session.runId)
                Rectangle {
                    anchors.centerIn: parent
                    width: 9; height: 9; radius: 5
                    color: dot.status === "done" ? node.viewport.port : dot.status === "running" ? "#eb8829" :
                        dot.status === "failed" ? "#ed6257" : node.host.field
                    border.color: ["reused","cached"].includes(dot.status) ? node.viewport.port :
                        ["done","running","failed"].includes(dot.status) ? color : node.host.muted
                    border.width: 1.5
                    Text {
                        anchors.centerIn: parent; font.pixelSize: 9; color: dot.status === "failed" ? "white" : node.host.muted
                        text: ({failed:"×",blocked:"−",skipped:"−",cancelled:"▪",reused:"·"})[dot.status] ?? ""
                    }
                }
            }
        }
    }
    KindIcon {
        anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
        kind: "link"; visible: node.kind === "subgraph" && node.detailed; size: 12; ink: node.host.muted
    }
    Rectangle {
        anchors { right: parent.right; rightMargin: 7; verticalCenter: parent.verticalCenter }
        visible: node.trigger; width: 9; height: 9; radius: 5; color: node.status ? node.viewport.port : node.host.field
        border.color: node.status ? node.viewport.port : node.host.muted
    }
    Ports {
        names: node.modelData.inputs; pitch: node.modelData.inputPitch; output: false
        labels: !node.compact && (node.detailed || names.length > 1) && (names.length === 1 || pitch >= 26) && node.viewport.zoom >= .55; ink: node.host.muted; portColor: node.viewport.port
    }
    Ports {
        names: node.modelData.outputs; pitch: node.modelData.outputPitch; output: true
        labels: !node.compact && (node.detailed || names.length > 1) && (names.length === 1 || pitch >= 26) && node.viewport.zoom >= .55; ink: node.host.muted; portColor: node.viewport.port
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
        ToolTip.text: (node.modelData.description || node.modelData.title) + "\n" + node.summary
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
