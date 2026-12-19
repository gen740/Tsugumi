import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: actions
    required property var host
    readonly property var session: host.session
    readonly property string directory: session.directory
    readonly property string scopePath: session.scope ? "externals/" + session.scope.split("/").join("/externals/") : ""
    // The ID allocator takes a file prefix. Document edits take a directory.
    readonly property string scopePrefix: scopePath ? scopePath + "/" : ""
    property bool saving: false
    property int generation: 0
    property string heading: ""
    property string content: ""
    property string target: ""
    property var targets: []
    property string mode: ""
    property var trust: null
    property bool checkingTrust: false
    readonly property bool trustPrompt: trustDialog.visible
    readonly property string trustInfo: l("信頼すると、このプロジェクトの Skill が自動で適用され、組み込み Skill を上書きできます。信頼しなくても、プロジェクトを開いて読むことや、名前を指定して Skill を使うことはできます。")
    function l(text) { return host.l(text) }
    onDirectoryChanged: {
        ++generation
        saving = checkingTrust = false
        trust = trustDialog.next = null
        trustDialog.close(); result.close(); prompt.close()
    }
    function projectTrust(data, next) {
        if (!directory || checkingTrust || !session.canConnect) return
        const token = generation
        checkingTrust = true
        session.query("trust",data,(err,value) => {
            if (generation !== token) return
            checkingTrust = false
            if (err) { show(l("失敗"),err); return }
            trust = value
            if (!next) return
            if (value.decision === "Unknown") {
                trustDialog.next = next
                trustDialog.open()
                untrusted.forceActiveFocus()
            } else next()
        })
    }
    function reloadExternal(rev, approved) {
        if (!host.editable || !rev) return
        saving = true
        request("reload",{op_id:session.newId(),revision:Number(rev),approved:approved},value => {
            saving = false
            if (value.permissions) host.permissions.reviewReload(rev,approved.concat(value.permissions))
            else if (value.rev) {
                host.canvas.keepCamera = true
                saved(value)
            }
        })
    }
    function show(title,body) {
        heading = title
        content = body
        result.open()
    }
    function request(operation,data,next) {
        const token = generation
        session.query(operation,data,(err,value) => {
            if (generation !== token) return
            if (err) { saving = false; show(l("失敗"),err); return }
            next(value.value ?? value)
        })
    }
    function edit(operation,data,done) {
        if (!host.editable) return
        saving = true
        request(operation,Object.assign({op_id:session.newId(),project_path:scopePath},data),value => {
            host.canvas.keepCamera = true
            saved(value)
            host.canvas.keepCamera = false
            if (done) done()
        })
    }
    function saved(value) {
        saving = false
        session.reload(String(value.rev ?? ""))
    }
    function arrange() {
        if (!host.editable) return
        saving = true
        request("arrange",{action:"arrange",project_path:scopePath},saved)
    }
    function validate() {
        request("validate",{mode:"structure"},value => {
            const lines = value.diagnostics.map(d => [d.card?.segments?.join("/"),d.message].filter(Boolean).join("  ·  "))
            show(l("検証"),lines.join("\n\n") || l("問題はありません"))
        })
    }
    function versions() {
        request("versions",{limit:100},value => {
            const lines = value.commits.map(commit => {
                const date = Qt.formatDateTime(new Date(Number(commit.time)),"yyyy/MM/dd hh:mm")
                return date + "   " + commit.id + "   " + (commit.branches ?? []).join(", ") + "\n" + (commit.summary || commit.message || "")
            })
            show(l("版の履歴"),lines.join("\n\n"))
        })
    }
    function atRevision(next) {
        saving = true
        if (session.revision) next(Number(session.revision))
        else request("inspect",{sections:["run"]},snapshot => next(Number(snapshot.rev)))
    }
    function duplicate() {
        if (!host.editable || !host.chosen) return
        const source = host.selectedPath, card = host.chosen, path = scopePath, prefix = scopePrefix
        atRevision(rev => request("versions",{limit:1},tree => {
            if (!tree.head || tree.dirty) {
                saving = false
                show(l("Card を複製"),l("現在の内容が版に保存されているときに複製できます。"))
                return
            }
            request("id",{name:card.key,project_path:prefix},name => {
                request("copy",{source:"version",base_rev:rev,from_commit:tree.head,project_path:path,
                    card:source,id:name.id,x:card.left+card.w+40,y:card.top},saved)
            })
        }))
    }
    function note() {
        target = host.selectedPath
        mode = "note"; heading = l("付箋を追加")
        entry.clear(); prompt.open(); entry.forceActiveFocus()
    }
    function draft() {
        target = ""
        mode = "draft"; heading = l("Draft Card を追加")
        entry.clear(); prompt.open(); entry.forceActiveFocus()
    }
    function remove() {
        targets = host.canvas.selection.map(id => (session.scope ? session.scope+"/" : "") + id)
        target = targets.join(", ")
        mode = "delete"; heading = l("選択対象を削除")
        prompt.open()
    }
    function apply() {
        if (!host.editable) return
        const text = entry.text.trim(), card = target
        prompt.close()
        if (mode === "note") {
            saving = true
            request("note",{card:card,text:text},saved)
        } else if (mode === "delete") {
            atRevision(rev => request("delete",{base_rev:rev,cards:targets},saved))
        } else {
            const path = scopePath
            saving = true
            request("id",{name:"draft",project_path:scopePrefix},result => {
                request("draft",{op_id:session.newId(),project_path:path,id:result.id,description:text},saved)
            })
        }
    }
    Dialog {
        id: trustDialog
        property var next: null
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true; focus: true; width: Math.min(440,actions.host.width-60)
        closePolicy: Popup.NoAutoClose; padding: 20
        function decide(trusted) {
            const done = next
            next = null
            close()
            actions.projectTrust({trusted:trusted}, done)
        }
        background: Rectangle { color: actions.host.panel; radius: 14; border.color: actions.host.stroke }
        ColumnLayout {
            width: parent.width; spacing: 12
            Label { text: actions.l("このプロジェクトを信頼しますか？"); font.pixelSize: 17; font.weight: Font.DemiBold }
            Label { text: actions.directory; Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText }
            Label { text: actions.trustInfo; Layout.fillWidth: true; wrapMode: Text.Wrap; color: actions.host.muted }
            RowLayout {
                Item { Layout.fillWidth: true }
                ActionButton { id: untrusted; objectName: "declineTrust"; text: actions.l("信頼しない")
                    onClicked: trustDialog.decide(false); Keys.onEscapePressed: trustDialog.decide(false) }
                ActionButton { text: actions.l("信頼する"); primary: true
                    onClicked: trustDialog.decide(true); Keys.onEscapePressed: trustDialog.decide(false) }
            }
        }
    }
    Dialog {
        id: prompt
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        title: actions.heading; padding: 18; width: 410
        ColumnLayout {
            spacing: 12; width: parent.width
            Label {
                Layout.fillWidth: true; visible: !!actions.target
                text: actions.mode === "delete" ? actions.l("「{0}」とその接続を削除しますか？").replace("{0}",actions.target) : actions.target
                textFormat: Text.PlainText; wrapMode: Text.Wrap
            }
            ScrollView {
                visible: actions.mode !== "delete"; Layout.fillWidth: true; Layout.preferredHeight: 120
                TextArea {
                    id: entry; objectName: "actionText"; wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText
                    placeholderText: actions.mode === "draft" ? actions.l("説明") : "Markdown"
                    background: Rectangle { color: actions.host.field; radius: 6; border.color: actions.host.stroke }
                }
            }
            RowLayout {
                Item { Layout.fillWidth: true }
                ActionButton { text: actions.l("キャンセル"); onClicked: prompt.close() }
                ActionButton {
                    objectName: "applyAction"; primary: true
                    enabled: actions.mode === "delete" || !!entry.text.trim()
                    text: actions.mode === "delete" ? actions.l("削除") : actions.l("追加")
                    tint: actions.mode === "delete" ? "#c43832" : actions.host.accent
                    onClicked: actions.apply()
                }
            }
        }
    }
    Dialog {
        id: result
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        width: Math.min(650,actions.host.width-60); height: Math.min(420,actions.host.height-60)
        title: actions.heading; standardButtons: Dialog.Close
        ScrollView {
            anchors.fill: parent
            TextArea {
                objectName: "actionResult"
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText
                text: actions.content; color: actions.host.ink
            }
        }
    }
}
