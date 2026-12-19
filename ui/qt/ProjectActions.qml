import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: actions
    required property var host
    readonly property var session: host.session
    readonly property string directory: session.directory
    readonly property string scopePath: session.scope ? "externals/" + session.scope.split("/").join("/externals/") : ""
    property bool saving: false
    property int generation: 0
    property string heading: ""
    property string content: ""
    property string target: ""
    property string mode: ""
    function l(text) { return host.l(text) }
    onDirectoryChanged: { ++generation; saving = false; result.close(); prompt.close() }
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
        if (session.revision) next(session.revision)
        else request("inspect",{sections:["run"]},snapshot => next(snapshot.rev))
    }
    function duplicate() {
        if (!host.editable || !host.chosen) return
        const source = host.selectedPath, card = host.chosen, path = scopePath
        atRevision(rev => request("versions",{limit:1},tree => {
            if (!tree.head || tree.dirty) {
                saving = false
                show(l("Card を複製"),l("現在の内容が版に保存されているときに複製できます。"))
                return
            }
            request("id",{name:card.key,project_path:path},name => {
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
        target = host.selectedPath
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
            atRevision(rev => request("delete",{base_rev:rev,cards:[card]},saved))
        } else if (!session.scope) {
            atRevision(rev => request("id",{name:"draft"},id => {
                request("read",{path:"tsugumi.json"},source => {
                    request("draft",{base_rev:rev,id:id.id,description:text,document:source.content},saved)
                })
            }))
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
