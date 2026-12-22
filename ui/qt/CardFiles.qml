import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Keep all source changes in the same working copy as the Card form.
SplitView {
    id: files
    required property var editor
    readonly property var host: editor.host
    readonly property string root: editor.path.slice(0,editor.path.lastIndexOf("/")+1)
    readonly property var reserved: ["_card.json","README.md","_comments.json"]
    property var names: []
    property var edits: new Map()
    property var removed: []
    property string name: ""
    property string original: ""
    property string error: ""
    property bool busy: false
    property int sequence: 0
    readonly property bool dirty: edits.size > 0 || removed.length > 0
    readonly property bool prompting: prompt.visible
    readonly property bool writable: editor.writable && !busy && !error && !!name && name !== "_inputs.fbs"
    function l(key) { return editor.l(key) }
    function reset() {
        ++sequence
        names = removed = []
        edits = new Map()
        buffer.text = name = error = original = ""
        busy = false
    }
    function choose(path) {
        const token = ++sequence
        busy = false
        error = buffer.text = original = ""
        name = path
        if (!name) return
        if (!editor.paths.includes(path)) {
            buffer.text = edits.get(path) ?? ""
            return
        }
        busy = true
        const rel = root + path
        host.session.query("documents",{revision:Number(editor.revision),paths:[rel]},(failure,result) => {
            if (token !== sequence) return
            busy = false
            error = failure
            if (failure) return
            original = result[rel]
            buffer.text = (edits.get(path) ?? original).replace(/\r\n/g,"\n")
        })
    }
    function first() {
        names = editor.paths.filter(p => !reserved.includes(p))
        const start = names.find(p => p.startsWith("src/")) ?? names[0]
        if (start) choose(start)
    }
    function valid(path) {
        if (!path || /[\\:\x00-\x1f]/.test(path) || path.split("/").some(s => !s || /[. ]$/.test(s))) return false
        const key = path.toLowerCase()
        return !names.concat(reserved,removed,["_inputs.fbs"]).some(p => {
            const taken = p.toLowerCase()
            return key === taken || key.startsWith(taken + "/") || taken.startsWith(key + "/")
        })
    }
    function edit(mode,path) {
        const updated = new Map(edits)
        let next = names.slice()
        const index = next.indexOf(name)
        if (mode !== "delete") {
            updated.set(path,mode === "rename" ? (edits.get(name) ?? original) : "")
            next.push(path)
        }
        if (mode !== "create") {
            updated.delete(name)
            next.splice(index,1)
            if (editor.paths.includes(name)) removed = removed.concat([name])
        }
        edits = updated
        names = next.sort()
        choose(mode === "delete" ? (names[Math.min(index,names.length-1)] ?? "") : path)
        if (mode !== "delete") buffer.forceActiveFocus()
    }
    function documents() {
        const result = removed.map(p => ({path:root+p,present:false}))
        edits.forEach((text,p) => result.push({path:root+p,json:p.endsWith("/README.md") ? JSON.stringify(text) : text}))
        return result
    }
    onVisibleChanged: if (visible && !name && editor.revision && !busy && !dirty) first()
    Dialog {
        id: prompt
        property string mode: ""
        readonly property bool deleting: mode === "delete"
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true; width: 430; padding: 16
        title: deleting ? files.l("表示中のファイルを削除") : mode === "create" ? files.l("ファイルを作成") : files.l("名前を変更")
        background: Rectangle { radius: 12; color: files.host.paper; border.color: files.host.stroke }
        function present(action) {
            mode = action
            field.text = mode === "create" ? "src/" : files.name
            open()
            if (!deleting) field.forceActiveFocus()
        }
        onAccepted: files.edit(mode,field.text)
        ColumnLayout {
            width: parent.width
            TextField {
                id: field; objectName: "sourcePath"
                visible: !prompt.deleting; Layout.fillWidth: true
                placeholderText: files.l("パス（例: src/util.py）")
                onAccepted: if (apply.enabled) prompt.accept()
            }
            Label {
                Layout.fillWidth: true; textFormat: Text.PlainText; wrapMode: Text.Wrap
                color: files.host.muted
                text: prompt.deleting ? files.l("「{0}」をソースから削除しますか？").replace("{0}",files.name)
                                      : apply.enabled ? "" : files.l("使用していない相対パスを指定してください。")
            }
            RowLayout {
                Item { Layout.fillWidth: true }
                ActionButton { text: files.l("キャンセル"); onClicked: prompt.reject() }
                ActionButton {
                    id: apply; objectName: "applySource"; primary: !prompt.deleting
                    text: files.l(prompt.deleting ? "削除" : prompt.mode === "create" ? "作成" : "名前を変更")
                    enabled: prompt.deleting || files.valid(field.text)
                    onClicked: prompt.accept()
                }
            }
        }
    }
    handle: Rectangle { implicitWidth: 2; color: files.host.stroke }
    ColumnLayout {
        SplitView.preferredWidth: 175; SplitView.minimumWidth: 148; SplitView.maximumWidth: 290
        ListView {
            id: list
            clip: true; Layout.fillWidth: true; Layout.fillHeight: true; Layout.rightMargin: 6
            model: files.names
            currentIndex: files.names.indexOf(files.name)
            ScrollBar.vertical: ScrollBar {}
            delegate: ItemDelegate {
                id: row
                required property string modelData
                objectName: "source:" + modelData
                width: ListView.view.width; height: 29; padding: 6
                highlighted: files.name === modelData
                onClicked: files.choose(modelData)
                ToolTip.visible: hovered; ToolTip.text: modelData
                background: Rectangle {
                    radius: 6
                    color: row.highlighted ? files.host.selected : row.hovered ? files.host.panel : "transparent"
                }
                contentItem: Label {
                    elide: Text.ElideMiddle; textFormat: Text.PlainText; color: files.host.ink; font.pixelSize: 12
                    text: (files.edits.has(row.modelData) ? "•  " : "") + row.modelData
                }
            }
        }
        RowLayout {
            ActionButton { objectName: "addSource"; text: "+"; hint: files.l("ファイルを作成"); enabled: files.editor.writable; onClicked: prompt.present("create") }
            ActionButton { objectName: "deleteSource"; text: "−"; hint: files.l("表示中のファイルを削除"); enabled: files.writable; onClicked: prompt.present("delete") }
            ActionButton { objectName: "renameSource"; text: files.l("名前を変更"); enabled: files.writable; onClicked: prompt.present("rename") }
        }
    }
    ColumnLayout {
        SplitView.fillWidth: true
        Label {
            Layout.fillWidth: true; Layout.leftMargin: 10; textFormat: Text.PlainText; wrapMode: Text.Wrap
            text: files.error || (files.busy ? files.l("読み込み中…") : (!files.name ? files.l("ファイルはありません") :
                 files.name + (files.name === "_inputs.fbs" ? " · " + files.l("読み取り専用") : files.edits.has(files.name) ? " · " + files.l("このファイルは編集中です") : "")))
            color: files.host.muted
        }
        ScrollView {
            Layout.fillHeight: true; Layout.fillWidth: true; Layout.leftMargin: 6
            TextArea {
                id: buffer; objectName: "sourceText"
                font.family: files.host.session.fixedFont; font.pixelSize: files.host.editorSize
                color: files.host.ink; padding: 14; selectByMouse: true
                readOnly: !files.writable
                wrapMode: files.host.prefs.wrap ? TextEdit.Wrap : TextEdit.NoWrap
                textFormat: TextEdit.PlainText
                background: Rectangle { color: files.host.field; radius: 8; border.color: files.host.stroke }
                onTextEdited: {
                    const edits = new Map(files.edits)
                    const value = files.original.includes("\r\n") ? buffer.text.replace(/\n/g,"\r\n") : buffer.text
                    if (value === files.original && files.editor.paths.includes(files.name)) edits.delete(files.name)
                    else edits.set(files.name,value)
                    files.edits = edits
                }
            }
        }
    }
}
