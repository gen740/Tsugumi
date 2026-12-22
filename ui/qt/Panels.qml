import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: pane
    required property var host
    readonly property var session: host.session
    readonly property string kind: host.bottom
    readonly property bool terminal: kind === "terminal"
    readonly property bool timeline: kind === "timeline"
    readonly property string directory: session.directory
    readonly property int count: records.length
    property var records: []
    property string output: ""
    property string logTitle: ""
    property int logGeneration: 0
    function openLog(record,build) {
        const ticket = ++logGeneration
        logTitle = record.card.segments.join("/") + "#" + record.invocation
        output = l("読み込み中…")
        logDialog.open()
        session.query("read",{path:"run:" + run.run_id + "/" + logTitle + (build ? ".build" : ".log")},(err,result) => {
            if (ticket !== logGeneration) return
            output = err || result.content
        })
    }
    property var runs: []
    property var run: null
    property int sequence: 0
    property bool querying: false
    property string error: ""
    property bool working: false
    property string transcript: ""
    color: host.dark ? "#212122" : "#fff"; clip: true
    function l(text) { return host.l(text) }
    function read(status) {
        run = status
        const current = ++sequence
        querying = true
        session.query("latest",{run_id:status.run_id},(err,result) => {
            if (current !== sequence) return
            querying = false
            error = err
            if (!err) records = result.value.records ?? []
        })
    }
    function refresh() {
        ++sequence
        records = []
        error = ""
        if (!kind || !directory || terminal || !session.canConnect) return
        const current = sequence
        querying = true
        session.query("history",{limit:40},(err,result) => {
            if (current !== sequence) return
            querying = false
            error = err
            if (err) return
            runs = (result.value.runs ?? []).map(item => item.status)
            history.currentIndex = 0
            if (runs.length) read(runs[0])
        })
    }
    onKindChanged: Qt.callLater(refresh)
    onDirectoryChanged: { ++logGeneration; logDialog.close(); transcript = ""; working = false; runs = []; run = null; ++sequence }
    Connections {
        target: pane.session
        function onRunChanged() {
            if (pane.visible && !pane.terminal && !pane.session.busy && pane.session.runId && pane.session.runId !== pane.run?.run_id)
                pane.refresh()
        }
    }
    Timer {
        interval: 1200; repeat: true
        running: pane.visible && !pane.terminal && !pane.querying && pane.session.active && pane.run?.run_id === pane.session.runId
        onTriggered: pane.read(pane.run)
    }
    Rectangle { width: parent.width; height: 1; color: pane.host.stroke }
    RowLayout {
        id: toolbar
        x: 8; y: 5; height: 26; width: parent.width-16; spacing: 8
        KindIcon { kind: pane.kind; size: 14; ink: pane.host.muted }
        Label { text: pane.l(pane.timeline ? "タイムライン" : pane.terminal ? "ターミナル" : "ログ"); font.pixelSize: 12; font.bold: true }
        Label { visible: !pane.terminal; text: pane.l("実行"); font.pixelSize: 12 }
        ComboBox {
            id: history
            visible: !pane.terminal
            model: pane.runs.map(r => pane.host.runTitle(r))
            Layout.preferredWidth: Math.min(260,pane.width-210); Layout.preferredHeight: 24
            font.pixelSize: 12
            displayText: pane.run ? Qt.formatDateTime(new Date(Number(pane.run.accepted_at)), "yyyy/MM/dd hh:mm:ss") + " · " + pane.host.runLabel(pane.run.state) : ""
            onActivated: index => pane.read(pane.runs[index])
        }
        Item { Layout.fillWidth: true }
        ActionButton {
            objectName: "closePanel"; quiet: true; symbol: "close"; iconSize: 12
            hint: pane.l("閉じる"); onClicked: pane.host.bottom = ""
        }
    }
    Rectangle { width: parent.width; height: 1; y: 36; color: pane.host.stroke }
    Dialog {
        id: logDialog
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        width: Math.min(760,pane.host.width - 60); height: Math.min(540,pane.host.height - 60)
        title: pane.logTitle; standardButtons: Dialog.Close
        ScrollView {
            anchors.fill: parent
            TextArea { readOnly: true; textFormat: TextEdit.PlainText; wrapMode: TextEdit.Wrap; text: pane.output; font.family: "monospace" }
        }
    }
    Label {
        visible: !pane.terminal && !pane.records.length
        anchors.centerIn: parent; width: parent.width-32; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter
        color: pane.host.muted; text: pane.error || (pane.querying ? pane.l("読み込み中…") : pane.l("実行履歴はありません"))
        textFormat: Text.PlainText
    }
    ListView {
        id: items
        anchors { fill: parent; topMargin: 44; leftMargin: 8; rightMargin: 10; bottomMargin: 5 }
        visible: !pane.terminal; model: pane.records; clip: true
        ScrollBar.vertical: ScrollBar {}
        delegate: Rectangle {
            id: record
            required property var modelData
            required property int index
            width: items.width; height: pane.timeline ? 19 : 28
            color: index%2 ? Qt.alpha(pane.host.ink,.035) : "transparent"
            readonly property double start: Number(pane.run?.accepted_at ?? 0)
            readonly property double span: Math.max(1,Number(pane.run?.ended_at || Date.now())-start)
            Text {
                width: Math.min(220,parent.width*.38); anchors.verticalCenter: parent.verticalCenter
                text: record.modelData.card.segments.join("/") + "  #" + record.modelData.invocation
                elide: Text.ElideMiddle; textFormat: Text.PlainText; font.pixelSize: 11; color: pane.host.ink
            }
            Text {
                x: Math.min(220,parent.width*.38)+10; anchors.verticalCenter: parent.verticalCenter
                width: Math.max(0,parent.width - x - 160); elide: Text.ElideRight; visible: !pane.timeline; font.pixelSize: 11; color: pane.host.ink; textFormat: Text.PlainText
                text: (pane.host.states[record.modelData.state] || record.modelData.state) + " · " + (record.modelData.duration_ms ?? "–") + " ms  " + (record.modelData.failure?.diagnostic ?? "")
            }
            Row {
                visible: !pane.timeline; anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; spacing: 6
                ActionButton { text: pane.l("ビルドログ"); onClicked: pane.openLog(record.modelData,true) }
                ActionButton { text: pane.l("ログ"); onClicked: pane.openLog(record.modelData,false) }
            }
            Item {
                x: Math.min(220,parent.width*.38)+10; width: parent.width-x; height: parent.height; visible: pane.timeline
                Repeater {
                    model: pane.timeline ? record.modelData.stages ?? [] : []
                    delegate: Rectangle {
                        required property var modelData
                        x: (modelData.start - record.start)/record.span * parent.width
                        width: Math.max(1,((modelData.end || Date.now())-modelData.start)/record.span*parent.width)
                        height: 12; y: 3; color: ({execute:"#27becf",validate:"#37ba66",build:"#6572e5"})[modelData.phase] || "#828ac7"
                        HoverHandler { id: hover }
                        ToolTip.visible: hover.hovered
                        ToolTip.text: (pane.host.states[modelData.phase] || modelData.phase) + " · " + ((modelData.end || Date.now()) - modelData.start) + " ms"
                    }
                }
            }
        }
    }
    ColumnLayout {
        visible: pane.terminal; anchors { fill: parent; topMargin: 44; margins: 8 }
        ScrollView {
            Layout.fillWidth: true; Layout.fillHeight: true
            TextArea {
                text: pane.transcript; readOnly: true; textFormat: TextEdit.PlainText
                color: pane.host.ink; font.family: "monospace"; font.pixelSize: 12; wrapMode: TextEdit.Wrap
                background: Item {}
                onTextChanged: cursorPosition = length
            }
        }
        TextField {
            id: command
            Layout.fillWidth: true; font.family: "monospace"; font.pixelSize: 12
            enabled: pane.session.canConnect && !pane.working && !pane.host.locked
            placeholderText: pane.l("プロジェクトでコマンドを実行")
            onAccepted: {
                if (!text.trim()) return
                const path = pane.directory
                pane.working = true
                pane.transcript += "$ " + text + "\n"
                pane.session.query("shell",{command:text},(err,result) => {
                    if (path !== pane.directory) return
                    pane.working = false
                    const output = err || result.stdout_bytes + result.stderr_bytes + "\n[" + result.value + "]"
                    pane.transcript = (pane.transcript + output + "\n").slice(-65536)
                    if (!err) pane.session.reload()
                })
                clear()
            }
        }
    }
}
