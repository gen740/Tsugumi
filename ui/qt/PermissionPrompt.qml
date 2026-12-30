import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: prompt
    required property var host
    readonly property var session: host.session
    readonly property var channel: session.decisions
    readonly property string directory: session.directory
    property string requestId: ""
    property string projectPath: ""
    property string call: ""
    property string detail: ""
    property string summary: ""
    property bool expanded: false
    property bool answering: false
    property bool valid: false
    property string reloadRevision: ""
    property var grants: []
    property var selected: []
    property var deferred: null
    property var queuedReload: null
    readonly property bool reloading: !!reloadRevision
    readonly property bool trustPrompt: host.actions.trustPrompt
    onTrustPromptChanged: if (!trustPrompt) Qt.callLater(resume)
    onClosed: Qt.callLater(resume)
    parent: Overlay.overlay
    modal: true; focus: true; anchors.centerIn: parent
    closePolicy: Popup.NoAutoClose
    width: Math.min(500,host.width-50); padding: 20
    title: reloading ? l("外部の変更が Card の権限を広げます") : l("{0} がこの操作の承認を求めています").replace("{0}","MCP")
    header: Label {
        text: prompt.title; font.pixelSize: 17; font.weight: Font.DemiBold
        topPadding: 18; leftPadding: 20; rightPadding: 20; color: prompt.host.ink; wrapMode: Text.Wrap
    }
    function l(key) { return host.l(key) }
    function watch() {
        retry.stop()
        channel.close()
        queuedReload = deferred = null
        clearPrompt()
        projectPath = directory
        if (directory && session.canConnect) session.observeDecisions()
    }
    function clearPrompt() {
        close()
        reloadRevision = ""
        grants = selected = []
        requestId = call = detail = summary = ""
        expanded = answering = valid = false
    }
    function disconnected(failed) {
        deferred = null
        if (reloading) {
            if (directory) retry.restart()
            return
        }
        const notify = failed && (answering || !!requestId)
        clearPrompt()
        if (notify) host.actions.show(l("操作の承認"),l("読み込み失敗"))
        if (directory) retry.restart()
    }
    onDirectoryChanged: Qt.callLater(watch)
    Component.onCompleted: Qt.callLater(watch)
    Timer { id: retry; interval: 4000; onTriggered: prompt.reloading ? restart() : prompt.watch() }
    Connections {
        target: prompt.channel
        function onFailed() { prompt.disconnected(true) }
        function onReceived(value) {
            if (value.offline) prompt.disconnected(false)
            else prompt.display(value.decision)
        }
    }
    readonly property var labels: ({network:"ネットワークへのアクセス",sandbox_off:"ファイルシステムの隔離を解除",
            sandbox_options:"プロセスの隔離や上限を緩和",gui:"GUI へのアクセス",
            host_folder_read:"このマシンのフォルダを読む",host_folder_write:"このマシンのフォルダに書く",
            secret:"ホストが保管するシークレットを受け取る",device:"このマシンのデバイスを使う",
            nix_source:"外部の Nix ソースを読む"})
    function known(raw) { return Object.prototype.hasOwnProperty.call(labels,raw.split(" ")[0]) }
    function describe(raw) {
        if (!known(raw) || !raw.includes(" ")) return raw
        const parts = raw.split(" ")
        return l(labels[parts[0]]) + "  ·  " + parts[1] + (parts.length > 2 ? " (" + parts.slice(2).join(" ") + ")" : "")
    }
    function resume() {
        if (visible || trustPrompt || directory !== projectPath) return
        if (queuedReload) reviewReload(queuedReload.revision,queuedReload.missing)
        else if (deferred) display(deferred)
    }
    function reviewReload(revision, missing) {
        if (visible || trustPrompt) { queuedReload = {revision:revision,missing:missing}; return }
        queuedReload = null
        reloadRevision = revision
        grants = Array.from(new Set(missing)).sort()
        selected = grants.filter(known)
        open()
        decline.forceActiveFocus()
    }
    function display(entry) {
        if (reloading || trustPrompt) { deferred = entry; return }
        deferred = null
        if (!entry?.id) { clearPrompt(); return }
        if (requestId === entry.id) return
        const mark = "operation_approval\n"
        const raw = entry.asked?.[0] ?? ""
        const lines = raw.startsWith(mark) ? raw.slice(mark.length).split("\n") : []
        let targets
        try { targets = JSON.parse(lines[1]) } catch (_) {}
        // The Host records one operation per decision. Show anything outside
        // that contract verbatim and never approve an unrecognized envelope.
        const permissions = targets?.permissions
        valid = entry.asked?.length === 1 && lines.length === 2 && !!lines[0] &&
            Array.isArray(permissions) && permissions.length > 0 &&
            permissions.every(p => typeof p === "string" && !!p.trim())
        summary = valid ? lines[0] + "\n" + permissions.map(describe).join("\n") : (entry.asked ?? []).join("\n")
        detail = [entry.call_id,entry.conversation_id,valid ? JSON.stringify(targets,null,2) : summary].filter(Boolean).join("\n")
        requestId = entry.id
        call = entry.call_id || ""
        expanded = !valid
        answering = false
        open()
        decline.forceActiveFocus()
    }
    function answer(allow) {
        if (!visible || projectPath !== directory || answering) return
        if (reloading) {
            const revision = reloadRevision, accepted = selected
            clearPrompt()
            if (allow) host.actions.reloadExternal(revision,accepted)
            return
        }
        if (!requestId || (allow && !valid)) return
        answering = true
        channel.send({id:requestId,allow:allow})
    }
    Shortcut { sequence: "Esc"; enabled: prompt.visible; onActivated: prompt.answer(false) }
    background: Rectangle { color: prompt.host.panel; radius: 14; border.color: prompt.host.stroke }
    ColumnLayout {
        width: parent.width; spacing: 12
        Label { Layout.fillWidth: true; textFormat: Text.PlainText; font.weight: Font.DemiBold
            elide: Text.ElideMiddle; text: prompt.session.project + (prompt.call ? "   ·   " + prompt.call : "") }
        Label { Layout.fillWidth: true; wrapMode: Text.Wrap; color: prompt.host.muted
            text: prompt.l(prompt.reloading ? "表示された権限を許可して、外部の変更を読み込みますか？" :
                "表示された対象への、この操作だけを承認します。次の操作には再び承認が必要です。拒否すると何も変更しません。") }
        ListView {
            visible: prompt.reloading; model: prompt.grants; clip: true
            Layout.fillWidth: true; Layout.preferredHeight: Math.min(contentHeight,prompt.host.height*.40)
            ScrollBar.vertical: ScrollBar {}
            delegate: Choice {
                required property string modelData
                host: prompt.host; multiline: true; text: prompt.describe(modelData)
                width: ListView.view.width; objectName: "grant:" + modelData
                checked: prompt.selected.includes(modelData)
                onToggled: prompt.selected = checked ? prompt.selected.concat(modelData) : prompt.selected.filter(p => p !== modelData)
            }
        }
        component Readout: ScrollView {
            id: readout
            required property string value
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(output.implicitHeight,prompt.host.height * .21)
            TextArea {
                id: output
                readOnly: true; textFormat: TextEdit.PlainText; selectByMouse: true
                wrapMode: TextEdit.Wrap; text: readout.value; color: prompt.host.ink
                background: Rectangle { color: prompt.host.field; radius: 7 }
            }
        }
        Readout { visible: !prompt.reloading; value: prompt.summary }
        ActionButton { objectName: "permissionDetails"; visible: !prompt.reloading; text: (prompt.expanded ? "▾  " : "▸  ") + prompt.l("詳細")
            quiet: true; onClicked: prompt.expanded = !prompt.expanded }
        Readout { visible: prompt.expanded; value: prompt.detail; font.family: prompt.session.fixedFont; font.pixelSize: 11 }
        RowLayout {
            Item { Layout.fillWidth: true }
            ActionButton { id: decline; objectName: "denyDecision"; text: prompt.l("許可しない")
                enabled: !prompt.answering; onClicked: prompt.answer(false) }
            ActionButton { objectName: "allowDecision"; text: prompt.l("許可する"); primary: true
                enabled: prompt.reloading ? !!prompt.selected.length : prompt.valid && !prompt.answering; onClicked: prompt.answer(true) }
        }
    }
}
