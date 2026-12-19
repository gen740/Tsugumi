import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: log
    required property var editor
    readonly property var host: editor.host
    readonly property string path: (host.session.scope ? host.session.scope + "/" : "") + (editor.card?.key ?? "")
    property int sequence: 0
    property var runs: []
    property var records: []
    property string nextRun: ""
    property string nextCall: ""
    property string error: ""
    property bool waiting: false
    property var current: records[calls.currentIndex] ?? null
    function request(op,data,done) {
        const token = ++sequence
        waiting = true
        error = ""
        host.session.query(op,data,(failure,result) => {
            if (token !== sequence) return
            waiting = false
            if (failure) { error = failure; return }
            done(result.value ?? result)
        })
    }
    function history(more) {
        const req = {limit:40,card:path}
        if (more) req.cursor = nextRun
        else { runs = []; records = []; output.clear(); nextRun = nextCall = "" }
        request("history",req,page => {
            const old = run.currentIndex
            runs = runs.concat(page.runs.map(r => r.status))
            nextRun = page.next_cursor ?? ""
            run.currentIndex = more ? old : 0
            if (runs.length && !more) invocations(false)
        })
    }
    function invocations(more) {
        const req = {run_id:runs[run.currentIndex].run_id,card:path,limit:100}
        if (more) req.cursor = nextCall
        else { records = []; output.clear(); nextCall = "" }
        request("invocations",req,page => {
            const old = calls.currentIndex
            records = records.concat(page.records)
            nextCall = page.next_cursor ?? ""
            calls.currentIndex = more ? old : 0
            if (!more && records.length) read()
        })
    }
    function read() {
        if (!current) return
        output.clear()
        const suffix = stream.currentIndex === 1 ? ".build" : ".log"
        const file = "run:" + runs[run.currentIndex].run_id + "/" + path + "#" + current.invocation + suffix
        request("read",{path:file},reply => output.text = reply.content)
    }
    onVisibleChanged: {
        if (visible) history(false)
        else { ++sequence; runs = records = []; output.clear() }
    }
    RowLayout {
        ComboBox {
            id: run; Layout.fillWidth: true
            model: log.runs.map(r => "#" + r.run_id + "    " + Qt.formatDateTime(new Date(Number(r.accepted_at)),"yyyy/MM/dd hh:mm:ss") + "    " + log.host.runLabel(r.state))
            onActivated: log.invocations(false)
        }
        ActionButton { visible: !!log.nextRun; enabled: !log.waiting; text: log.editor.l("続きを表示"); onClicked: log.history(true) }
        ActionButton { quiet: true; symbol: "revision"; hint: log.editor.l("再読み込み"); onClicked: log.history(false) }
    }
    RowLayout {
        ComboBox {
            id: calls; Layout.fillWidth: true
            model: log.records.map(r => "#" + r.invocation + "     " + log.host.runLabel(r.state) + "     " + (Number(r.duration_ms)/1000).toFixed(2) + " s")
            onActivated: log.read()
        }
        ActionButton { visible: !!log.nextCall; enabled: !log.waiting; text: log.editor.l("続きを表示"); onClicked: log.invocations(true) }
        ComboBox {
            id: stream
            model: [log.editor.l("実行"),log.editor.l("ビルドログ")]
            onActivated: log.read()
        }
    }
    Label {
        Layout.fillWidth: true; color: log.host.muted; wrapMode: Text.Wrap; textFormat: Text.PlainText
        text: log.error || (log.waiting ? log.editor.l("読み込み中…") : !log.current ? log.editor.l("呼び出しなし") :
            log.editor.l("CPU 時間") + "   " + (Number(log.current.cpu_ms)/1000).toFixed(3) + " s")
    }
    ScrollView {
        Layout.fillWidth: true; Layout.fillHeight: true
        TextArea {
            id: output; objectName: "cardLog"; textFormat: TextEdit.PlainText
            padding: 12; font.family: log.host.session.fixedFont; font.pixelSize: log.host.editorSize
            color: log.host.ink; readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap
            background: Rectangle { color: log.host.field; radius: 8; border.color: log.host.stroke }
        }
    }
}
