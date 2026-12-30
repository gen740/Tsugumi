import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: sheet
    required property var host
    readonly property var session: host.session
    readonly property var prefs: host.prefs
    property var card: null
    property string section: "general"
    property string path: ""
    property string readmePath: ""
    property var paths: []
    property string commentPath: ""
    property var comments: []
    property bool changedComments: false
    property int ticket: 0
    property string revision: ""
    property string error: ""
    property bool loading: false
    property string original: ""
    property string markdown: ""
    property var values: ({})
    property var changes: ({})
    property var usage: null
    property var dependencies: null
    property string infoError: ""
    property int infoTicket: 0
    property bool measuring: false
    property var recording: null
    property string shortcutError: ""
    property bool dirty: changedComments || files.dirty || Object.keys(changes).length > 0 || raw.text !== original || notes.text !== markdown
    readonly property bool projectPage: ["project","history","json"].includes(section)
    readonly property bool code: card?.kind === "code"
    readonly property bool form: !["json","notes","source","log"].includes(section)
    readonly property bool writable: !!revision && host.editable && !loading && !error
    readonly property var pages: card ?
        [["general","settings","一般"]].concat(code ? [["source","code","ソース"]] : [],
         [["ports","link","入出力"]],code ? [["log","log","ログ"],["dependencies","box","依存"]] : [],
         [["history","clock","実行履歴"],["artifacts","box","成果物"],["comments","comments","コメント"],["notes","book","README.md"],["json","code","_card.json"]]) :
        [["general","settings","一般"],["appearance","grid","外観"],["editor","draft","エディター"],
         ["shortcuts","parameters","ショートカット"],["binaryCaches","box","バイナリキャッシュ"],
         ["services","workflow","実行サービス"]].concat(host.loaded ?
        [["project","folder","名前と実行環境"],["history","clock","実行履歴"],["cache","box","ビルドキャッシュ"],["json","code","tsugumi.json"]] : [])
    function group(key) {
        if (!card) return key
        if (["log","artifacts"].includes(key)) return "history"
        if (["notes","json"].includes(key)) return "general"
        return key === "dependencies" ? "source" : key
    }
    readonly property string currentGroup: group(section)
    readonly property var related: pages.filter(p => group(p[0]) === currentGroup)
    parent: Overlay.overlay
    anchors.centerIn: parent; modal: true; padding: 0
    width: Math.min(890,parent.width-48); height: Math.min(646,parent.height-56)
    closePolicy: Popup.NoAutoClose
    background: Rectangle { radius: 13; color: sheet.host.paper; border.color: sheet.host.stroke }
    function l(text) { return host.l(text) }
    function present(item) {
        card = item
        section = "general"
        clear()
        open()
        if (card) read()
    }
    function clear() {
        ++ticket
        ++infoTicket
        files.reset()
        comments = paths = []
        changedComments = false
        comment.clear()
        recording = null
        shortcutError = ""
        measuring = false
        usage = dependencies = null
        infoError = ""
        loading = false
        changes = ({})
        revision = error = ""
        original = raw.text = ""
        markdown = notes.text = ""
        values = ({})
    }
    function read() {
        clear()
        const token = ticket
        if (!session.canConnect) { error = l("未接続"); return }
        const prefix = host.actions.scopePath
        const folder = (prefix ? prefix + "/" : "") + "definitions/" + card?.key + "/"
        path = card ? folder + "_card.json" : "tsugumi.json"
        readmePath = card ? folder + "README.md" : ""
        loading = true
        session.query("inspect",{sections:["run"]},(err,reply) => {
            if (ticket !== token) return
            if (err) { loading = false; error = err; return }
            const rev = String(reply.value.rev)
            if (card) {
                commentPath = folder + "_comments.json"
                listPaths(token,rev,folder,"")
            } else readDocuments(token,rev)
        })
    }
    function listPaths(token,rev,folder,cursor) {
        session.query("sources",{revision:Number(rev),folder:folder.slice(0,-1),cursor:cursor},(err,page) => {
            if (token !== ticket) return
            if (err) { loading = false; error = err; return }
            paths = paths.concat(page.paths.map(p => p.slice(folder.length)))
            if (page.next) listPaths(token,rev,folder,page.next)
            else readDocuments(token,rev)
        })
    }
    function readDocuments(token,rev) {
        const wanted = [path]
        if (card && paths.includes("README.md")) wanted.push(readmePath)
        if (card && paths.includes("_comments.json")) wanted.push(commentPath)
        session.query("documents",{revision:Number(rev),paths:wanted},(failure,docs) => {
            if (ticket !== token) return
            loading = false
            if (failure) { error = failure; return }
            try {
                values = JSON.parse(docs[path])
                if (card && docs[commentPath]) comments = JSON.parse(docs[commentPath]).comments
                original = raw.text = docs[path]
                markdown = notes.text = docs[readmePath] ?? ""
                revision = rev
            } catch (e) { error = String(e) }
        })
    }
    function update(key,value) {
        const next = Object.assign({},changes)
        if (value === values[key]) delete next[key]
        else next[key] = value
        changes = next
    }
    function value(key) { return changes[key] ?? values[key] }
    function metadata(key) {
        const parts = /^---\r?\n([\s\S]*?)\n---(?:\r?\n|$)/.exec(notes.text)
        const line = parts?.[1].split("\n").find(s => s.startsWith(key + ":"))
        return line ? line.slice(key.length+1).replace(/^[ \t]+/,"").replace(/\r$/,"") : ""
    }
    function editMetadata(key,value) {
        const text = notes.text
        const parts = /^---\r?\n([\s\S]*?)\n---(?:\r?\n|$)/.exec(text)
        const lines = parts ? parts[1].split("\n") : []
        const index = lines.findIndex(s => s.startsWith(key + ":"))
        const row = key + ": " + value
        if (index >= 0) lines[index] = row
        else lines.push(row)
        notes.text = "---\n" + lines.join("\n") + "\n---\n" + text.slice(parts?.[0].length ?? 0)
    }
    function setNotice(field,value) {
        const notice = Object.assign({title:"", body:"", sound:"dekita"},sheet.value("notification"))
        notice[field] = value
        update("notification",notice)
    }
    function setLimit(key,value) {
        const sandbox = Object.assign({},sheet.value("sandbox"))
        const limits = Object.assign({cpu:0,memoryMiB:0},sandbox.limits)
        limits[key] = value
        sandbox.limits = limits
        update("sandbox",sandbox)
    }
    function sync() {
        if (!revision) return true
        if (Object.keys(changes).length) {
            const next = Object.assign({},values,changes)
            const limits = next.sandbox?.limits
            if ((changes.sandbox && (!Number.isFinite(limits?.cpu) || limits.cpu < 0 || limits.cpu > 256 ||
                 !Number.isInteger(limits.memoryMiB) || limits.memoryMiB < 0 || limits.memoryMiB > 1048576)) ||
                Object.values(changes).some(n => typeof n === "number" && !Number.isFinite(n)) ||
                ("name" in changes && !next.name.trim())) {
                host.actions.show(l("形式エラー"),l("設定の数値を有効な範囲で入力してください。"))
                return false
            }
            raw.text = JSON.stringify(next,null,2) + "\n"
            changes = ({})
        }
        try {
            const parsed = JSON.parse(raw.text)
            if (!parsed || Array.isArray(parsed) || typeof parsed !== "object") throw Error(l("形式エラー"))
            values = parsed
        } catch (e) {
            host.actions.show(l("形式エラー"),String(e))
            return false
        }
        return true
    }
    function measure(kind) {
        const token = ++infoTicket
        measuring = true
        infoError = ""
        const data = kind === "dependencies" ? {card:(session.scope ? session.scope.split("/") : []).concat([card.key]),revision:Number(revision)}
                   : kind === "clearCache" ? {op_id:session.newId()} : {}
        session.query(kind,data,(e,result) => {
            if (infoTicket !== token) return
            measuring = false
            if (e) { infoError = e; return }
            if (kind === "clearCache") measure("cache")
            else if (kind === "cache") { usage = result; infoError = result.error ?? "" }
            else dependencies = result
        })
    }
    function assign(command,key) {
        const used = ["Ctrl+Q","Ctrl+S","Esc"].includes(key) ||
            host.menuBar.bindings.some(c => c !== command && c.binding === key)
        shortcutError = used ? l("このキーはすでに使われています") + "   " + key : ""
        if (!used) session.prefer("key:" + command.keys,key)
        recording = null
    }
    function select(key) {
        recording = null
        shortcutError = ""
        if (section === key || !sync()) return
        if (key === "artifacts") {
            if (dirty) { host.actions.show(l("変更を保存"),l("未保存の変更があります。保存してから選んでください。")); return }
            host.artifacts(card, section === "log" ? logPage.selectedRun : null)
            close()
            return
        }
        section = key
        if (key === "cache" && !usage) measure("cache")
        if (projectPage && !card && !revision && !loading) read()
        scroll.contentItem.contentY = 0
    }
    function save() {
        if (!writable || !sync()) return
        const documents = files.documents()
        if (changedComments) documents.push({path:commentPath,json:JSON.stringify({comments:comments})})
        if (raw.text !== original) documents.push({path:path,json:raw.text})
        if (readmePath && notes.text !== markdown) documents.push({path:readmePath,json:JSON.stringify(notes.text)})
        if (!documents.length) return
        host.actions.edit("replace",{revision:Number(revision),documents:documents},() => sheet.close())
    }
    function dismiss() {
        if (host.actions.saving) return
        if (dirty) discard.open()
        else close()
    }
    onClosed: { clear(); host.canvas.forceActiveFocus() }
    Shortcut { sequence: "Esc"; enabled: sheet.visible && !sheet.recording && !discard.visible && !files.prompting && !hostSettings.modal && !clearCache.visible; onActivated: sheet.dismiss() }
    Shortcut { sequence: "Ctrl+S"; enabled: sheet.visible && sheet.dirty && sheet.writable && !files.prompting && !hostSettings.modal && !discard.visible && !clearCache.visible; onActivated: sheet.save() }
    Dialog {
        id: discard
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        title: sheet.l("保存されていない変更があります")
        width: 390; padding: 16
        RowLayout {
            width: parent.width
            Item { Layout.fillWidth: true }
            ActionButton { text: sheet.l("キャンセル"); onClicked: discard.close() }
            ActionButton { text: sheet.l("変更を破棄"); onClicked: { discard.close(); sheet.close() } }
            ActionButton { text: sheet.l("保存"); primary: true; enabled: sheet.writable; onClicked: { discard.close(); sheet.save() } }
        }
    }
    Dialog {
        id: clearCache
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        title: sheet.l("ビルドキャッシュを削除しますか？")
        standardButtons: Dialog.Cancel | Dialog.Ok
        onAccepted: sheet.measure("clearCache")
    }
    component Field: TextField {
        implicitHeight: 30
        background: Rectangle {
            radius: 6; color: sheet.host.field
            border.color: parent.activeFocus ? sheet.host.accent : sheet.host.stroke
        }
    }
    component Caption: Label {
        Layout.fillWidth: true; color: sheet.host.muted; wrapMode: Text.Wrap
        font.pixelSize: 12; textFormat: Text.PlainText
    }
    component Group: ColumnLayout {
        Layout.fillWidth: true; spacing: 1
    }
    component Setting: Rectangle {
        id: row
        required property string label
        default property alias childrenInRow: line.data
        Layout.fillWidth: true; implicitHeight: Math.max(43,line.implicitHeight+10)
        radius: 6; color: sheet.host.panel
        RowLayout {
            id: line; anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 10
            readonly property string settingName: row.label
            Label { text: row.label; Layout.fillWidth: true; elide: Text.ElideRight; textFormat: Text.PlainText }
        }
    }
    component Toggle: Switch {
        id: toggle
        Accessible.name: parent.settingName
        implicitWidth: 40; implicitHeight: 29; padding: 0
        opacity: enabled ? 1 : .5
        indicator: Rectangle {
            width: 36; height: 18; radius: 9
            anchors.centerIn: parent
            color: toggle.checked ? sheet.host.accent : sheet.host.dark ? "#58585a" : "#b5b5ba"
            border.color: toggle.visualFocus ? sheet.host.accent : "transparent"
            Rectangle {
                x: 2 + toggle.visualPosition*18; y: 2; width: 14; height: 14; radius: 7
                color: toggle.down ? "#ededed" : "#ffffff"
            }
        }
    }
    component Numeric: Setting {
        id: n
        required property string field
        property real min: 0
        property real max: Number.MAX_SAFE_INTEGER
        Field {
            objectName: "field:" + n.field
            Layout.preferredWidth: 150; horizontalAlignment: Text.AlignRight
            text: String(sheet.values[n.field] ?? 0)
            validator: RegularExpressionValidator { regularExpression: /[0-9]{1,16}/ }
            readonly property bool valid: acceptableInput && Number.isSafeInteger(Number(text)) && Number(text) >= n.min && Number(text) <= n.max
            color: valid ? sheet.host.ink : "#d4684f"
            onTextEdited: sheet.update(n.field,valid ? Number(text) : NaN)
        }
    }
    component RecordChoice: Setting {
        id: rec
        required property string field
        ComboBox {
            visible: !!sheet.card; Layout.preferredWidth: 150
            model: [sheet.l("プロジェクト"),sheet.l("オン"),sheet.l("オフ")]
            readonly property var codes: ["project","on","off"]
            currentIndex: Math.max(0,codes.indexOf(sheet.value(rec.field)))
            onActivated: sheet.update(rec.field,codes[currentIndex])
        }
        Toggle {
            objectName: "record:" + rec.field
            visible: !sheet.card
            checked: sheet.value(rec.field) ?? (rec.field === "recordViews" || rec.field === "pushOutputs")
            onToggled: sheet.update(rec.field,checked)
        }
    }
    component Paths: Setting {
        id: pathsRow
        required property string field
        ScrollView {
            Layout.preferredWidth: scroll.width*.55; Layout.preferredHeight: 82
            TextArea {
                objectName: "paths:" + pathsRow.field
                font.family: sheet.session.fixedFont; font.pixelSize: sheet.host.editorSize
                textFormat: TextEdit.PlainText; selectByMouse: true; color: sheet.host.ink
                text: Array.isArray(sheet.values[pathsRow.field]) ? sheet.values[pathsRow.field].join("\n") : ""
                onTextChanged: if (activeFocus) sheet.update(pathsRow.field,text.split(/\r?\n/).filter(p => p.length))
                background: Rectangle { color: sheet.host.field; radius: 6; border.color: sheet.host.stroke }
            }
        }
    }
    component Editor: ScrollView {
        id: editor
        property alias text: edit.text
        property alias name: edit.objectName
        Layout.fillWidth: true; Layout.fillHeight: true
        TextArea {
            id: edit
            font.family: sheet.session.fixedFont; font.pixelSize: sheet.host.editorSize
            color: sheet.host.ink; padding: 14; selectByMouse: true
            textFormat: TextEdit.PlainText; readOnly: !sheet.writable
            wrapMode: sheet.prefs.wrap ? TextEdit.Wrap : TextEdit.NoWrap
            background: Rectangle { color: sheet.host.field; radius: 8; border.color: sheet.host.stroke }
        }
    }
    contentItem: RowLayout {
        spacing: 0
        Rectangle {
            radius: 12; color: sheet.host.panel; Layout.preferredWidth: 226; Layout.fillHeight: true
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 14; spacing: 4
                Label {
                    Layout.fillWidth: true; Layout.leftMargin: 7; Layout.topMargin: 6; Layout.bottomMargin: 18
                    text: sheet.card ? sheet.l("Card 設定") : sheet.l("設定")
                    font.pixelSize: 17; font.bold: true
                }
                Repeater {
                    model: sheet.pages.filter(p => sheet.group(p[0]) === p[0])
                    delegate: ColumnLayout {
                        id: item
                        required property var modelData
                        readonly property string key: modelData[0]
                        Layout.fillWidth: true
                        Caption {
                            visible: item.key === "general" || item.key === "project"
                            Layout.leftMargin: 6; Layout.topMargin: item.key === "project" ? 18 : 0
                            text: item.key === "project" ? sheet.l("このプロジェクト") + "\n" + sheet.session.project :
                                  sheet.card?.title ?? sheet.l("アプリ")
                            maximumLineCount: 2; elide: Text.ElideRight
                        }
                        ActionButton {
                            objectName: "settings:" + item.key
                            Layout.fillWidth: true; implicitHeight: 34
                            leading: true; symbol: item.modelData[1]; iconSize: 17
                            text: sheet.l(sheet.card && item.key === "history" ? "実行結果" : item.modelData[2])
                            surface: sheet.currentGroup === item.key ? Qt.alpha(sheet.host.ink,.09) : "transparent"
                            onClicked: sheet.select(item.key)
                        }
                    }
                }
                Item { Layout.fillHeight: true }
                Caption { text: sheet.card?.key ?? ""; visible: !!sheet.card; elide: Text.ElideMiddle }
            }
        }
        Rectangle { Layout.fillHeight: true; width: 1; color: sheet.host.stroke }
        ColumnLayout {
            Layout.fillWidth: true; Layout.fillHeight: true; Layout.margins: 22; spacing: 15
            RowLayout {
                Label {
                    Layout.fillWidth: true
                    visible: sheet.related.length <= 1
                    text: sheet.l(sheet.pages.find(p => p[0] === sheet.section)?.[2] ?? "")
                    font.bold: true; font.pixelSize: 17
                }
                Repeater {
                    model: sheet.related.length > 1 ? sheet.related : []
                    delegate: ActionButton {
                        required property var modelData
                        objectName: "category:" + modelData[0]
                        text: sheet.l(modelData[2])
                        quiet: sheet.section !== modelData[0]
                        onClicked: sheet.select(modelData[0])
                    }
                }
                Item { visible: sheet.related.length > 1; Layout.fillWidth: true }
                BusyIndicator { visible: sheet.loading || sheet.host.actions.saving; running: visible; implicitWidth: 22; implicitHeight: 22 }
                ActionButton {
                    visible: !!sheet.revision || !!sheet.error
                    symbol: "revision"; hint: sheet.l("再読み込み"); quiet: true
                    enabled: !sheet.dirty && !sheet.loading; onClicked: sheet.read()
                }
                ActionButton { objectName: "closeSettings"; quiet: true; symbol: "close"; hint: sheet.l("閉じる"); onClicked: sheet.dismiss() }
            }
            Caption {
                visible: (sheet.projectPage || !!sheet.card) && !!text
                text: sheet.error || (sheet.loading ? sheet.l("読み込み中…") : sheet.path + "   ·   rev " + sheet.revision)
            }
            ScrollView {
                id: scroll
                visible: sheet.form; Layout.fillHeight: true; Layout.fillWidth: true; clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: scroll.availableWidth; spacing: 16
                    HostSettings {
                        id: hostSettings; controller: sheet
                        Layout.fillWidth: true
                        visible: !sheet.card && sheet.visible && ["services","binaryCaches"].includes(sheet.section)
                    }
                    Group {
                        visible: !sheet.card && sheet.section === "general"
                        Setting {
                            label: sheet.l("言語")
                            ComboBox {
                                readonly property var codes: ["","ja","en"]
                                Layout.preferredWidth: 190
                                model: [sheet.l("システムに従う"),"日本語","English"]
                                currentIndex: codes.indexOf(sheet.prefs.language ?? "")
                                onActivated: sheet.session.prefer("language",codes[currentIndex])
                            }
                        }
                        Caption { Layout.margins: 8; text: sheet.l("表示言語を変えるには再起動が必要です") }
                        Setting {
                            label: sheet.l("サイドバーを表示")
                            Toggle { checked: sheet.host.showSidebar; onToggled: sheet.host.showSidebar = checked }
                        }
                    }
                    Group {
                        visible: !sheet.card && sheet.section === "appearance"
                        Setting {
                            label: sheet.l("外観")
                            ComboBox {
                                readonly property var codes: ["","light","dark"]
                                Layout.preferredWidth: 190; model: [sheet.l("システムに従う"),sheet.l("ライト"),sheet.l("ダーク")]
                                currentIndex: codes.indexOf(sheet.prefs.appearance ?? "")
                                onActivated: sheet.session.prefer("appearance",codes[currentIndex])
                            }
                        }
                        Setting {
                            label: sheet.l("配線中にグリッドを表示")
                            Toggle { objectName: "gridSetting"; checked: sheet.prefs.grid ?? true; onToggled: sheet.session.prefer("grid",checked) }
                        }
                        Setting {
                            label: sheet.l("グリッド間隔")
                            SpinBox { from: 10; to: 80; stepSize: 5; value: sheet.prefs.spacing ?? 20; onValueModified: sheet.session.prefer("spacing",value) }
                        }
                    }
                    Group {
                        visible: sheet.section === "editor"
                        Setting {
                            label: sheet.l("文字の大きさ")
                            SpinBox { from: 10; to: 28; value: sheet.host.editorSize; onValueModified: sheet.session.prefer("editorSize",value) }
                        }
                        Setting { label: sheet.l("行を折り返す"); Toggle { checked: sheet.prefs.wrap ?? false; onToggled: sheet.session.prefer("wrap",checked) } }
                        Caption { Layout.margins: 12; text: "table Outputs { value:int; }"; font.family: sheet.session.fixedFont; font.pixelSize: sheet.host.editorSize }
                    }
                    Group {
                        visible: sheet.section === "shortcuts"
                        Caption { Layout.margins: 6; text: sheet.shortcutError; visible: !!text }
                        Repeater {
                            model: sheet.section === "shortcuts" ? sheet.host.menuBar.bindings : []
                            delegate: Setting {
                                id: shortcutRow
                                required property var modelData
                                label: sheet.l(modelData.label)
                                ActionButton {
                                    objectName: "shortcut:" + shortcutRow.modelData.keys
                                    readonly property bool listening: sheet.recording === shortcutRow.modelData
                                    readonly property bool reserved: ["Ctrl+Z","Ctrl+Shift+Z","Ctrl+C","Ctrl+X","Ctrl+V","Ctrl+A","Ctrl+,","Ctrl+W"].includes(shortcutRow.modelData.keys)
                                    text: listening ? sheet.l("キーを押してください…") : shortcutRow.modelData.binding.replace("Ctrl+",sheet.host.mac ? "⌘" : "Ctrl+")
                                    primary: listening
                                    enabled: !reserved
                                    onClicked: { sheet.recording = shortcutRow.modelData; forceActiveFocus() }
                                    onActiveFocusChanged: if (!activeFocus && listening) sheet.recording = null
                                    Keys.onShortcutOverride: e => e.accepted = listening
                                    Keys.onPressed: e => {
                                        if (!listening) return
                                        e.accepted = true
                                        if (e.key === Qt.Key_Escape) { sheet.recording = null; return }
                                        const key = sheet.session.shortcut(e.key,e.modifiers)
                                        if (key) sheet.assign(shortcutRow.modelData,key)
                                    }
                                }
                                ActionButton {
                                    symbol: "revision"; hint: sheet.l("既定に戻す"); quiet: true
                                    enabled: shortcutRow.modelData.binding !== shortcutRow.modelData.keys
                                    onClicked: sheet.assign(shortcutRow.modelData,shortcutRow.modelData.keys)
                                }
                            }
                        }
                    }
                    Group {
                        visible: sheet.section === "project"; enabled: sheet.writable
                        Setting {
                            label: sheet.l("プロジェクト名")
                            Field { objectName: "projectName"; Layout.preferredWidth: scroll.width*.58; text: sheet.values.name ?? ""; onTextEdited: sheet.update("name",text) }
                        }
                        Paths { field: "trackedPaths"; label: sheet.l("Tsugumi の版に含める追加パス") }
                        Paths { field: "agentExclude"; label: sheet.l("Agent から除外するパス") }
                        Setting {
                            label: sheet.l("このプロジェクトを信頼する")
                            onVisibleChanged: if (visible) sheet.host.actions.projectTrust({})
                            Toggle {
                                objectName: "projectTrust"
                                checked: sheet.host.actions.trust?.decision === "Trusted"
                                enabled: !!sheet.host.actions.trust && !sheet.host.actions.trust.folder && !sheet.host.actions.checkingTrust
                                onToggled: sheet.host.actions.projectTrust({trusted:checked})
                                ToolTip.visible: hovered
                                ToolTip.text: sheet.host.actions.trust?.folder || sheet.host.actions.trustInfo
                            }
                        }
                        Numeric { field: "maxConcurrency"; label: sheet.l("並列実行数"); min: 1; max: 64 }
                        Numeric { field: "runWorkerLimit"; label: sheet.l("実行ごとのワーカー呼び出し上限") }
                        Numeric { field: "nixJobs"; label: sheet.l("Nix のジョブ数") }
                        Numeric { field: "nixCores"; label: sheet.l("Nix のコア数") }
                        RecordChoice { field: "pushOutputs"; label: sheet.l("ビルド出力をキャッシュに送信") }
                        Caption { Layout.margins: 8; text: sheet.session.directory }
                        ActionButton { text: sheet.l("フォルダを開く"); onClicked: sheet.session.openFolder(sheet.session.directory) }
                    }
                    Group {
                        visible: !!sheet.card && sheet.section === "general"
                        Setting { label: sheet.l("種類"); Label { text: sheet.host.kind(sheet.card?.kind ?? "") } }
                        Setting {
                            label: sheet.l("Card 名")
                            Field { objectName: "cardName"; Layout.preferredWidth: scroll.width*.6; enabled: sheet.writable; text: sheet.metadata("title"); onTextEdited: sheet.editMetadata("title",text) }
                        }
                        Setting {
                            label: sheet.l("概要")
                            Field { Layout.preferredWidth: scroll.width*.6; enabled: sheet.writable; text: sheet.metadata("description"); onTextEdited: sheet.editMetadata("description",text) }
                        }
                        Setting {
                            label: sheet.l("アイコン")
                            Field { Layout.preferredWidth: scroll.width*.6; enabled: sheet.writable; text: sheet.values.symbol ?? ""; onTextEdited: sheet.update("symbol",text) }
                        }
                        Group {
                            enabled: sheet.writable
                            Numeric { field: "maxRuns"; visible: ["merge","collect","checkpoint","code"].includes(sheet.card?.kind); min: 1; label: sheet.l("最大発火回数") }
                            Label { visible: sheet.card?.kind === "checkpoint"; text: sheet.l("通知"); font.bold: true; Layout.margins: 9 }
                            Setting {
                                visible: sheet.card?.kind === "checkpoint"; label: sheet.l("タイトル")
                                Field {
                                    objectName: "checkpointTitle"; Layout.preferredWidth: scroll.width*.67
                                    text: sheet.values.notification?.title ?? ""; placeholderText: sheet.card?.title ?? ""
                                    onTextEdited: sheet.setNotice("title", text)
                                }
                            }
                            Setting {
                                visible: sheet.card?.kind === "checkpoint"; label: sheet.l("本文")
                                ScrollView {
                                    Layout.preferredWidth: scroll.width*.67; Layout.preferredHeight: 64
                                    TextArea {
                                        objectName: "checkpointBody"; font.family: sheet.session.fixedFont
                                        text: sheet.values.notification?.body ?? ""; placeholderText: sheet.l("例: loss ${input.loss}")
                                        wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText; selectByMouse: true
                                        onTextChanged: if (activeFocus) sheet.setNotice("body", text)
                                        background: Rectangle { color: sheet.host.field; radius: 6; border.color: sheet.host.stroke }
                                    }
                                }
                            }
                            Setting {
                                visible: sheet.card?.kind === "checkpoint"; label: sheet.l("音")
                                ComboBox {
                                    objectName: "checkpointSound"; Layout.preferredWidth: scroll.width*.5
                                    readonly property var codes: ["","dekita","kirari","pokon","fuwari","tonton"]
                                    readonly property string sound: sheet.value("notification")?.sound ?? "dekita"
                                    model: [sheet.l("なし"),sheet.l("できた"),sheet.l("きらり"),sheet.l("ぽこん"),sheet.l("ふわり"),sheet.l("とんとん")]
                                    currentIndex: codes.indexOf(sound); displayText: currentIndex < 0 ? sound : currentText
                                    onActivated: sheet.setNotice("sound",codes[currentIndex])
                                }
                            }
                            Numeric { field: "timeoutSeconds"; visible: sheet.code; label: sheet.l("実行の期限（秒）") }
                            Numeric { field: "buildTimeoutSeconds"; visible: sheet.code; label: sheet.l("ビルドの期限（秒）") }
                            Setting {
                                visible: sheet.code; label: sheet.l("CPU 使用量の強制上限（コア）")
                                Field {
                                    text: String(sheet.values.sandbox?.limits?.cpu ?? 0)
                                    Layout.preferredWidth: 150; horizontalAlignment: Text.AlignRight
                                    onTextEdited: sheet.setLimit("cpu",text.trim() ? Number(text) : NaN)
                                }
                            }
                            Setting {
                                visible: sheet.code; label: sheet.l("メモリ使用量の強制上限（GiB）")
                                Field {
                                    text: String((sheet.values.sandbox?.limits?.memoryMiB ?? 0)/1024)
                                    Layout.preferredWidth: 150; horizontalAlignment: Text.AlignRight
                                    onTextEdited: sheet.setLimit("memoryMiB",text.trim() ? Number(text)*1024 : NaN)
                                }
                            }
                            Setting {
                                visible: sheet.code; label: sheet.l("worker の状態を残す")
                                Toggle { objectName: "reuseWorker"; checked: sheet.value("reuseWorker") ?? false; onToggled: sheet.update("reuseWorker",checked) }
                            }
                        }
                        ActionButton { text: "README.md"; onClicked: sheet.select("notes") }
                    }
                    Group {
                        visible: sheet.section === "history"
                        Group {
                            enabled: sheet.writable
                            RecordChoice { field: "recordLogs"; label: sheet.l("標準出力と標準エラーを記録"); visible: !sheet.card || sheet.code }
                            RecordChoice { field: "recordIO"; label: sheet.l("入出力の値を記録"); visible: !sheet.card || ["merge","collect","code","checkpoint"].includes(sheet.card.kind) }
                            RecordChoice { field: "recordViews"; visible: !sheet.card; label: sheet.l("実行終了時のビューの画像を記録") }
                            Numeric { field: "logLimitBytes"; visible: !sheet.card; label: sheet.l("呼び出しごとのログ上限（バイト）"); max: 1073741824 }
                            Numeric { field: "outputLimitBytes"; visible: !sheet.card; label: sheet.l("出力の保存上限（バイト）") }
                            Numeric { field: "outputLimitEntries"; visible: !sheet.card; label: sheet.l("出力の保存件数上限") }
                        }
                        ActionButton { visible: !sheet.card; Layout.topMargin: 12; text: sheet.l("成果物を開く"); enabled: !sheet.dirty && sheet.session.canConnect; onClicked: { sheet.host.artifacts(sheet.card); sheet.close() } }
                    }
                    Group {
                        visible: sheet.section === "comments"
                        Caption { text: sheet.l("未解決のコメント {0} 件").replace("{0}",sheet.comments.filter(c => !c.resolved).length); Layout.margins: 6 }
                        Repeater {
                            model: sheet.comments
                            delegate: RowLayout {
                                id: commentRow
                                required property int index
                                required property var modelData
                                Caption { text: commentRow.modelData.text; color: sheet.host.ink; font.strikeout: !!commentRow.modelData.resolved; Layout.margins: 10 }
                                CheckBox {
                                    text: sheet.l("解決")
                                    checked: !!commentRow.modelData.resolved; enabled: sheet.writable
                                    onToggled: {
                                        const next = sheet.comments.slice()
                                        const value = Object.assign({},commentRow.modelData,{resolved:checked,state_by:"user"})
                                        if (!checked) delete value.resolution
                                        next[commentRow.index] = value
                                        sheet.comments = next
                                        sheet.changedComments = true
                                    }
                                }
                            }
                        }
                        RowLayout {
                            Layout.topMargin: 12
                            Field { id: comment; objectName: "comment"; Layout.fillWidth: true; placeholderText: sheet.l("コメント"); onAccepted: if (addComment.enabled) addComment.clicked() }
                            ActionButton {
                                id: addComment; objectName: "addComment"
                                text: sheet.l("コメントを追加"); enabled: !!comment.text.trim() && sheet.writable
                                onClicked: {
                                    sheet.comments = sheet.comments.concat([{id:sheet.session.newId(),text:comment.text.trim(),author:"user",resolved:false}])
                                    sheet.changedComments = true
                                    comment.clear()
                                }
                            }
                        }
                    }
                    Group {
                        visible: sheet.section === "cache"
                        Setting {
                            label: sheet.l("キャッシュ使用量")
                            Label { text: sheet.usage ? sheet.host.browser.bytes(sheet.usage.build_bytes) : "—" }
                        }
                        Setting {
                            label: sheet.l("空き")
                            Label { text: sheet.usage ? sheet.host.browser.bytes(sheet.usage.store_available_bytes) : "—" }
                        }
                        Repeater {
                            model: (sheet.usage?.projects ?? []).filter(p => p.build_bytes || p.project === sheet.usage.current_project)
                            delegate: Setting {
                                required property var modelData
                                id: cacheEntry
                                label: modelData.name
                                Label { text: sheet.host.browser.bytes(cacheEntry.modelData.build_bytes ?? 0) }
                            }
                        }
                        Caption { Layout.margins: 8; text: sheet.measuring ? sheet.l("読み込み中…") : sheet.infoError }
                        RowLayout {
                            ActionButton { text: sheet.l("更新"); enabled: !sheet.measuring; onClicked: sheet.measure("cache") }
                            ActionButton { text: sheet.l("ビルドキャッシュを削除"); enabled: !!sheet.usage && sheet.host.editable && !sheet.measuring; onClicked: clearCache.open() }
                        }
                    }
                    Group {
                        visible: sheet.section === "dependencies"
                        RowLayout {
                            Field { id: filter; Layout.fillWidth: true; placeholderText: sheet.l("依存パスを検索") }
                            ActionButton { text: sheet.l("確認"); enabled: !!sheet.revision && !sheet.dirty && !sheet.measuring; onClicked: sheet.measure("dependencies") }
                        }
                        Caption { Layout.margins: 8; text: sheet.measuring ? sheet.l("読み込み中…") : sheet.infoError }
                        Caption { visible: !!sheet.dependencies; text: (sheet.dependencies?.system ?? "") + "   " + (sheet.dependencies?.derivation ?? "") }
                        Repeater {
                            model: (sheet.dependencies?.paths ?? []).filter(p => p.toLowerCase().includes(filter.text.toLowerCase()))
                            delegate: Caption { required property string modelData; text: modelData; font.family: sheet.session.fixedFont; Layout.margins: 4 }
                        }
                    }
                    Group {
                        visible: sheet.section === "ports"
                        Repeater {
                            model: sheet.section === "ports" ? sheet.host.graph.wires.filter(w => w.to && (w.from === sheet.card.key || w.to === sheet.card.key)) : []
                            delegate: Setting {
                                required property var modelData
                                label: sheet.host.canvas.wiring.label(modelData)
                                ActionButton {
                                    visible: modelData.from !== "@in" && modelData.to !== "@out"
                                    text: sheet.l("編集"); enabled: !sheet.dirty && sheet.host.editable
                                    onClicked: { sheet.close(); sheet.host.canvas.wiring.choose(null,modelData) }
                                }
                            }
                        }
                        Caption { Layout.margins: 10; text: sheet.l("入力") + "    " + (sheet.card?.inputs ?? []).join(", ") + "\n" + sheet.l("出力") + "    " + (sheet.card?.outputs ?? []).join(", ") }
                        ActionButton { text: sheet.l("接続"); enabled: !sheet.dirty && sheet.host.editable; onClicked: { sheet.close(); sheet.host.canvas.wiring.choose({card:sheet.card.key}) } }
                    }
                }
            }
            CardFiles { id: files; editor: sheet; visible: sheet.section === "source" && !!sheet.revision; Layout.fillWidth: true; Layout.fillHeight: true }
            CardLog { id: logPage; editor: sheet; visible: sheet.section === "log"; Layout.fillWidth: true; Layout.fillHeight: true }
            Editor { id: raw; name: "documentText"; visible: sheet.section === "json" }
            Editor { id: notes; name: "readmeText"; visible: sheet.section === "notes" }
            RowLayout {
                Caption { text: sheet.dirty ? sheet.l("保存されていない変更があります") : "" }
                ActionButton { text: sheet.l("閉じる"); onClicked: sheet.dismiss() }
                ActionButton { objectName: "saveSettings"; visible: !!sheet.card || sheet.projectPage || sheet.dirty; text: sheet.l("保存"); primary: true; enabled: sheet.dirty && sheet.writable; onClicked: sheet.save() }
            }
        }
    }
}
