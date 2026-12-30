import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtCore
import Tsugumi.Desktop 1.0
import QtQuick.Layouts

Dialog {
    id: browser
    required property var host
    readonly property var session: host.session
    property string card: ""
    property var runs: []
    property string moreRuns: ""
    property string moreFiles: ""
    property var files: []
    property var current: null
    property var preview: ({})
    property bool approved: false
    property bool loading: false
    property bool reading: false
    property bool exporting: false
    property bool archiving: false
    property string error: ""
    property int ticket: 0
    property double offset: 0
    readonly property double size: Number(current?.file.size_bytes ?? 0)
    readonly property bool html: !!current && /\.html?$/i.test(current.file.path) && size <= 32*1024*1024
    property bool sourceMode: false
    property bool basic: false
    readonly property bool rendered: html && preview.text !== undefined && !preview.binary && !sourceMode
    readonly property bool full: rendered && !basic && !!session.reportView.toString()
    readonly property int limit: html || (current && size <= 32*1024*1024 && /\.(png|jpeg|jpg|gif|tiff?|webp|heic)$/i.test(current.file.path)) ? 32*1024*1024 : 64*1024
    readonly property bool blocked: !!current?.artifact.broken && !approved
    readonly property string query: search.text.trim().toLowerCase()
    readonly property var filtered: query ? files.filter(f => (f.file.path + " " + f.heading).toLowerCase().includes(query)) : files
    width: Math.min(1050,parent.width-58); height: Math.min(715,parent.height-62)
    parent: Overlay.overlay; anchors.centerIn: parent; modal: true; padding: 16
    closePolicy: Popup.CloseOnEscape
    background: Rectangle { color: browser.host.paper; radius: 12; border.color: browser.host.stroke }
    function l(key) { return host.l(key) }
    function present(item, selectedRun = null) {
        onlyCard.checked = true
        card = item ? (session.scope ? session.scope + "/" : "") + item.key : ""
        runs = []
        search.clear()
        open()
        if (selectedRun) {
            runs = [selectedRun]
            run.currentIndex = 0
            load("")
        } else history("")
    }
    function clearFile() {
        session.cancelMember()
        current = null
        sourceMode = basic = false
        htmlScroll.contentY = 0
        error = ""
        preview = ({})
        approved = reading = exporting = false
    }
    onClosed: {
        ++ticket
        clearFile()
        if (archiving) session.finishArchive(false)
        archiving = false
        runs = files = []
        moreFiles = moreRuns = ""
        host.canvas.forceActiveFocus()
    }
    function history(cursor) {
        const token = ++ticket
        const request = {limit:40,artifacts_only:true}
        if (card && onlyCard.checked) request.card = card
        if (cursor) request.cursor = cursor
        else { clearFile(); files = runs = []; moreRuns = moreFiles = "" }
        error = ""
        loading = true
        session.query("history",request,(failure,reply) => {
            if (token !== ticket) return
            loading = false
            if (failure) { error = failure; return }
            const keep = cursor ? run.currentIndex : 0
            const page = reply.value
            moreRuns = page.next_cursor ?? ""
            runs = (cursor ? runs : []).concat(page.runs.map(r => r.status))
            run.currentIndex = keep
            if (!cursor && runs.length) load("")
        })
    }
    function load(cursor) {
        const token = ++ticket
        clearFile()
        if (!cursor) { files = []; moreFiles = "" }
        const selected = runs[run.currentIndex]
        if (!selected) return
        const request = {run_id:String(selected.run_id),cursor:cursor}
        if (card && onlyCard.checked) request.card = card.split("/")
        loading = true
        session.query("artifacts",request,(failure,reply) => {
            if (token !== ticket) return
            loading = false
            if (failure) { error = failure; return }
            moreFiles = reply.next_cursor ?? ""
            const rows = []
            for (const a of reply.artifacts) {
                const title = a.card.segments.join("/") + "  ·  #" + a.invocation + (a.label ? "   " + a.label : "")
                for (const f of a.members) rows.push({file:f,artifact:a,heading:title})
                if (!a.members.length) rows.push({artifact:a,file:{path:""},heading:title})
            }
            files = files.concat(rows)
            if (filtered.length && !cursor) selectFile(filtered[0])
        })
    }
    function selectFile(entry) {
        clearFile()
        current = entry
        offset = 0
        if (entry.file.path && !blocked) read(0,"")
    }
    function read(start,destination) {
        const token = ticket
        exporting = !!destination
        reading = true
        error = ""
        if (!exporting) { offset = start; preview = ({}) }
        session.member({artifact_id:current.artifact.artifact_id,member:current.file.path,
                        hash:current.file.hash,size_bytes:size,offset:start,limit:limit,
                        open_anyway:approved},destination,(failure,reply) => {
            if (ticket !== token) return
            reading = false
            error = failure
            if (!failure && !exporting) preview = reply
            exporting = false
        })
    }
    // Enumerate independently of the visible page and filter. The same ticket
    // cancels pending metadata replies when the browser closes mid-download.
    function downloadAll(destination) {
        if (!card || loading || reading) return
        error = session.beginArchive(destination)
        if (error) return
        const token = ++ticket
        reading = exporting = archiving = true
        let included = 0, skipped = 0
        let pending = [], run = "", runCursor = "", fileCursor = "", members = []
        function finish(failure) {
            if (token !== ticket) return
            const result = session.finishArchive(!failure && included > 0)
            reading = exporting = archiving = false
            error = failure || result
            if (!error && !included) error = l("ダウンロードできる成果物はありません。")
            else if (!error && skipped) error = l("ZIP を保存しました。破損した成果物 {0} 件を除外しました。").replace("{0}",skipped)
        }
        function next() {
            if (token !== ticket) return
            if (members.length) {
                session.member(members.pop(),"",failure => failure ? finish(failure) : next())
            } else if (fileCursor || pending.length) {
                if (!fileCursor) run = pending.pop()
                session.query("artifacts",{card:card.split("/"),run_id:run,cursor:fileCursor},(failure,page) => {
                    if (token !== ticket) return
                    if (failure) { finish(failure); return }
                    fileCursor = page.next_cursor ?? ""
                    for (const a of page.artifacts) {
                        if (a.broken) { ++skipped; continue }
                        for (const m of a.members)
                            members.push({archive_run:run,run_id:a.run_id,artifact_id:a.artifact_id,
                                          member:m.path,hash:m.hash,size_bytes:m.size_bytes})
                    }
                    included += members.length
                    members.reverse()
                    next()
                })
            } else if (runCursor) pageRuns()
            else finish("")
        }
        function pageRuns() {
            const request = {card:card,artifacts_only:true,limit:40}
            if (runCursor) request.cursor = runCursor
            session.query("history",request,(failure,page) => {
                if (token !== ticket) return
                if (failure) { finish(failure); return }
                runCursor = page.value.next_cursor ?? ""
                pending = page.value.runs.map(r => String(r.status.run_id)).reverse()
                next()
            })
        }
        pageRuns()
    }
    FileDialog {
        id: zip
        fileMode: FileDialog.SaveFile
        defaultSuffix: "zip"
        title: browser.l("成果物のダウンロード")
        nameFilters: ["ZIP (*.zip)"]
        onAccepted: browser.downloadAll(selectedFile)
    }
    function bytes(n) {
        return n < 1024 ? n + " B" : n < 1048576 ? (n/1024).toFixed(1) + " KiB" : (n/1048576).toFixed(2) + " MiB"
    }
    FileDialog {
        id: save
        fileMode: FileDialog.SaveFile
        title: browser.l("コピーを保存…")
        onAccepted: browser.read(0,selectedFile)
    }
    contentItem: ColumnLayout {
        spacing: 12
        RowLayout {
            Label {
                Layout.fillWidth: true; font.bold: true; font.pixelSize: 16; textFormat: Text.PlainText; elide: Text.ElideMiddle
                text: browser.card ? browser.l("成果物 · {0}").replace("{0}",browser.card) : browser.l("成果物")
            }
            Label {
                visible: browser.archiving; text: browser.l("成果物をまとめています…")
                color: browser.host.muted
            }
            ActionButton {
                visible: !!browser.card && !browser.archiving; enabled: !browser.reading && !browser.loading && browser.runs.length > 0
                text: browser.l("すべてダウンロード…")
                hint: browser.l("この Card のすべての実行")
                onClicked: {
                    zip.selectedFile = StandardPaths.writableLocation(StandardPaths.DownloadLocation) + "/artifacts.zip"
                    zip.open()
                }
            }
            BusyIndicator { implicitWidth: 22; implicitHeight: 22; visible: browser.loading || browser.reading; running: visible }
            ActionButton {
                quiet: true; symbol: "revision"; enabled: !browser.exporting
                hint: browser.l("再読み込み"); onClicked: browser.history("")
            }
            ActionButton { objectName: "closeArtifacts"; quiet: true; symbol: "close"; hint: browser.l("閉じる"); onClicked: browser.close() }
        }
        RowLayout {
            enabled: !browser.exporting && !browser.loading
            Label { text: browser.l("実行履歴") }
            ComboBox {
                id: run; Layout.fillWidth: true
                model: browser.runs.map(r => browser.host.runTitle(r))
                onActivated: browser.load("")
            }
            ActionButton { text: browser.l("続きを表示"); visible: !!browser.moreRuns; onClicked: browser.history(browser.moreRuns) }
            CheckBox {
                id: onlyCard; text: browser.l("選択した Card のみ"); visible: !!browser.card; checked: true
                onToggled: browser.history("")
            }
        }
        SplitView {
            Layout.fillWidth: true; Layout.fillHeight: true
            handle: Rectangle { implicitWidth: 1; color: browser.host.stroke }
            ColumnLayout {
                SplitView.preferredWidth: 278; SplitView.minimumWidth: 200; SplitView.maximumWidth: browser.width*.55
                enabled: !browser.exporting
                TextField {
                    id: search; objectName: "artifactSearch"; placeholderText: browser.l("ファイルを検索")
                    Layout.fillWidth: true; Layout.rightMargin: 10
                }
                ListView {
                    id: list; Layout.fillWidth: true; Layout.fillHeight: true; Layout.rightMargin: 9
                    clip: true; model: browser.filtered; spacing: 3
                    ScrollBar.vertical: ScrollBar {}
                    delegate: ItemDelegate {
                        id: fileRow
                        required property var modelData
                        required property int index
                        objectName: "artifact:" + index
                        width: list.width; height: 50; padding: 7
                        highlighted: browser.current?.artifact.artifact_id === modelData.artifact.artifact_id && browser.current?.file.path === modelData.file.path
                        onClicked: browser.selectFile(modelData)
                        background: Rectangle {
                            radius: 6
                            color: fileRow.highlighted ? browser.host.selected : fileRow.hovered ? browser.host.panel : "transparent"
                        }
                        contentItem: Column {
                            spacing: 4
                            Label {
                                width: parent.width; elide: Text.ElideMiddle; font.pixelSize: 11; color: browser.host.muted
                                textFormat: Text.PlainText; text: fileRow.modelData.heading
                            }
                            Label {
                                width: parent.width; elide: Text.ElideMiddle; font.weight: Font.Medium
                                textFormat: Text.PlainText; text: (fileRow.modelData.artifact.broken ? "⚠  " : "") + (fileRow.modelData.file.path || browser.l("ファイルはありません"))
                            }
                        }
                    }
                }
                ActionButton { text: browser.l("続きを表示"); enabled: !browser.loading; visible: !!browser.moreFiles; onClicked: browser.load(browser.moreFiles) }
            }
            ColumnLayout {
                SplitView.fillWidth: true
                Label {
                    Layout.fillWidth: true; Layout.leftMargin: 14; font.bold: true; elide: Text.ElideMiddle; textFormat: Text.PlainText
                    visible: !!browser.current
                    text: browser.current?.file.path ?? ""
                }
                RowLayout {
                    Layout.leftMargin: 14; visible: !!browser.current?.file.path
                    Label { text: browser.bytes(browser.size); color: browser.host.muted }
                    Label {
                        Layout.fillWidth: true; elide: Text.ElideMiddle; color: browser.host.muted; textFormat: Text.PlainText
                        text: (browser.current?.artifact.outputs ?? []).map(v => v.port + (v.value_path ?? "")).join(", ")
                    }
                    ActionButton {
                        objectName: "htmlToggle"; visible: browser.html && browser.preview.text !== undefined && !browser.preview.binary
                        text: browser.l(browser.rendered ? "ソース" : "プレビュー")
                        onClicked: browser.sourceMode = !browser.sourceMode
                    }
                    ActionButton {
                        text: browser.l("コピーを保存…"); enabled: !browser.blocked && !browser.reading
                        onClicked: save.open()
                    }
                }
                Item {
                    Layout.fillHeight: true; Layout.fillWidth: true; Layout.leftMargin: 12
                    Rectangle { anchors.fill: parent; color: browser.host.field; border.color: browser.host.stroke; radius: 7 }
                    Loader {
                        id: renderer
                        anchors.fill: parent; anchors.margins: 4
                        active: browser.visible && browser.full && !browser.host.approving
                        source: browser.session.reportView
                        onLoaded: item.html = Qt.binding(() => browser.full ? browser.preview.text : "")
                        onStatusChanged: if (status === Loader.Error) browser.basic = true
                        Connections {
                            target: renderer.item
                            function onFailed() { Qt.callLater(() => { if (renderer.item) browser.basic = true }) }
                        }
                    }
                    Flickable {
                        id: htmlScroll
                        anchors.fill: parent; anchors.margins: 4; visible: browser.rendered && !browser.full; clip: true
                        contentWidth: width; contentHeight: Math.max(height,report.documentHeight)
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}
                        HtmlPreview {
                            id: report; objectName: "reportPreview"
                            width: htmlScroll.width; height: htmlScroll.height
                            y: htmlScroll.contentY; scrollOffset: htmlScroll.contentY
                            html: htmlScroll.visible ? browser.preview.text : ""
                        }
                    }
                    ScrollView {
                        anchors.fill: parent; anchors.margins: 4; visible: !browser.rendered && browser.preview.text !== undefined
                        TextArea {
                            objectName: "artifactText"; textFormat: TextEdit.PlainText; readOnly: true
                            selectByMouse: true; font.family: browser.session.fixedFont; font.pixelSize: browser.host.editorSize
                            text: browser.rendered ? "" : (browser.preview.text ?? ""); wrapMode: browser.preview.binary || browser.host.prefs.wrap ? TextEdit.WrapAnywhere : TextEdit.NoWrap
                            color: browser.host.ink; background: null
                        }
                    }
                    Image {
                        id: raster; objectName: "artifactImage"
                        anchors.fill: parent; anchors.margins: 8; visible: !!browser.preview.image
                        source: browser.preview.image ?? ""; fillMode: Image.PreserveAspectFit
                        asynchronous: true; cache: false; sourceSize: Qt.size(1600,1600)
                    }
                    Label {
                        anchors.centerIn: parent; visible: raster.visible && raster.status === Image.Error
                        text: browser.l("プレビューできません"); color: browser.host.muted
                    }
                    Column {
                        anchors.centerIn: parent; width: parent.width-30; spacing: 14
                        visible: !browser.current?.file.path || browser.blocked
                        Label {
                            width: parent.width; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; color: browser.host.muted
                            text: browser.loading ? browser.l("読み込み中…") : browser.blocked ? browser.l("壊れています") :
                                  !browser.runs.length ? browser.l("実行履歴はありません") : !browser.files.length ? browser.l("この実行の Artifacts にファイルはありません") : browser.l("ファイルを選んでください")
                        }
                        ActionButton {
                            anchors.horizontalCenter: parent.horizontalCenter; visible: browser.blocked
                            objectName: "openBroken"; enabled: !browser.exporting; text: browser.l("開く")
                            onClicked: { browser.approved = true; browser.read(0,"") }
                        }
                    }
                }
                RowLayout {
                    Layout.leftMargin: 14
                    Label { Layout.fillWidth: true; color: browser.host.muted; text: browser.preview.binary ? browser.l("バイナリの成果物です") + " · HEX" : browser.size > browser.limit ? (1+browser.offset/browser.limit) + " / " + Math.ceil(browser.size/browser.limit) : "" }
                    ActionButton { visible: browser.size > browser.limit; text: browser.l("前へ"); enabled: browser.offset > 0 && !browser.reading; onClicked: browser.read(browser.offset-browser.limit,"") }
                    ActionButton { visible: browser.size > browser.limit; objectName: "nextMemberPage"; text: browser.l("次へ"); enabled: browser.offset+browser.limit < browser.size && !browser.reading; onClicked: browser.read(browser.offset+browser.limit,"") }
                }
            }
        }
        Label { Layout.fillWidth: true; textFormat: Text.PlainText; wrapMode: Text.Wrap; visible: !!text; text: browser.error; color: browser.host.ink }
    }
}
