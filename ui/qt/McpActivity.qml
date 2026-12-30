import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Popup {
    id: panel
    required property var host
    readonly property var session: host.session
    readonly property string directory: session.directory
    property string projectId: ""
    property int generation: 0
    property bool pending: false
    property bool changed: false
    property string error: ""
    property var calls: []
    width: Math.min(400,host.width-24); padding: 14; focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    background: Rectangle { radius: 12; color: panel.host.panel; border.color: panel.host.stroke }
    onDirectoryChanged: close()
    onVisibleChanged: {
        ++generation
        pending = changed = false
        projectId = error = ""
        calls = []
        if (visible) refresh()
    }
    // Read the host's bounded window. The newest event for a call gives its
    // state. Approval requests always come from the separate decision stream.
    function read(value) {
        const seen = new Set(), rows = []
        for (const entry of (value.events ?? []).slice().reverse()) {
            const e = entry.event
            if (!e?.id || seen.has(e.id) || !["toolStarted","toolFinished"].includes(e.kind)) continue
            seen.add(e.id)
            const state = e.kind === "toolFinished" ? (e.ok ? "succeeded" : "failed") : (value.busy ? "running" : "")
            rows.push({id:e.id,name:e.name,state:state})
        }
        calls = rows
    }
    function refresh() {
        if (pending) { changed = true; return }
        const token = generation
        pending = true
        error = ""
        const data = projectId ? {conversation_id:"external-"+projectId,limit:256} : {path:directory}
        session.query(projectId ? "EventsRequest" : "show",data,(err,value) => {
            if (token !== generation) return
            pending = false
            if (err) { error = err; return }
            if (!projectId) {
                projectId = value.project_id ?? ""
                if (!projectId) { error = host.l("未接続"); return }
                refresh()
                return
            }
            read(value)
            if (changed) { changed = false; refresh() }
        })
    }
    Connections {
        target: panel.session.decisions
        enabled: panel.visible && !!panel.projectId
        function onReceived(value) {
            if (value.offline) panel.error = panel.host.l("未接続")
            else panel.refresh()
        }
    }
    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            Label { text: panel.host.l("MCP の操作履歴"); font.weight: Font.DemiBold; Layout.fillWidth: true }
            BusyIndicator { visible: panel.pending; running: visible; implicitWidth: 20; implicitHeight: 20 }
            ActionButton { objectName: "reloadMcp"; text: panel.host.l("再読み込み"); enabled: !panel.pending; onClicked: panel.refresh() }
            ActionButton { objectName: "closeMcp"; symbol: "close"; quiet: true; hint: panel.host.l("閉じる"); onClicked: panel.close() }
        }
        Label {
            objectName: "mcpNotice"
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText
            visible: !!panel.error || (!panel.pending && !panel.calls.length)
            text: panel.error || panel.host.l("このプロジェクトでの MCP の操作はありません。")
            color: panel.host.muted
        }
        ListView {
            objectName: "mcpCalls"
            model: panel.calls; clip: true; spacing: 8
            Layout.fillWidth: true; Layout.preferredHeight: Math.min(contentHeight,300)
            ScrollBar.vertical: ScrollBar {}
            delegate: RowLayout {
                id: row
                required property var modelData
                width: ListView.view.width-12; spacing: 12
                Label {
                    objectName: "mcpState:"+row.modelData.id
                    text: panel.host.states[row.modelData.state] || panel.host.l("不明")
                    color: row.modelData.state === "failed" ? "#d4684f" : panel.host.ink
                }
                ColumnLayout {
                    Layout.fillWidth: true; spacing: 2
                    Label {
                        text: row.modelData.name; textFormat: Text.PlainText; font.family: panel.session.fixedFont
                        Layout.fillWidth: true; elide: Text.ElideRight
                    }
                    TextEdit {
                        text: row.modelData.id; textFormat: TextEdit.PlainText; readOnly: true; selectByMouse: true
                        font.pixelSize: 11; color: panel.host.muted; Layout.fillWidth: true; wrapMode: TextEdit.WrapAnywhere
                    }
                }
            }
        }
    }
}
