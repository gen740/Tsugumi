import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: chat
    required property var host
    property bool guide: false
    signal hide()
    readonly property var session: host.session
    readonly property string directory: guide ? "" : session.directory
    property string projectId: ""
    property string conversation: ""
    property string title: ""
    property string modelName: ""
    property var rows: []
    property var conversations: []
    property bool busy: false
    property bool pending: false
    property string error: ""
    property int generation: 0
    property string reference: ""
    function l(text) { return host.l(text) }
    color: host.dark ? "#1e1e1e" : "#fff"
    clip: true
    onDirectoryChanged: { projectId = ""; conversations = []; reset() }
    function reset() {
        reloadLater.stop()
        ++generation
        busy = pending = false
        conversation = title = error = reference = modelName = ""
        rows = []
        editor.clear()
    }
    function request(operation,data,handler) {
        const token = generation
        pending = true
        error = ""
        session.query(operation,data,(err,value) => {
            if (generation !== token) return
            pending = false
            if (err) { error = err; return }
            handler(value)
        })
    }
    function withProject(next) {
        if (guide || projectId) { next(); return }
        request("ShowRequest",{path: directory, browser:false, hold_only:true},value => {
            projectId = value.project_id || ""
            if (projectId) next()
            else error = l("未接続")
        })
    }
    function update(value) {
        const data = value.conversation
        if (!data?.id) { error = l("読み込み失敗"); return }
        conversation = data.id
        rows = data.rows ?? []
        title = data.title || ""
        modelName = value.model_binding?.model ?? ""
        busy = !!value.busy
        Qt.callLater(messages.positionViewAtEnd)
    }
    function send(text, display = "") {
        if (!text.trim() || busy || pending) return
        if (!guide && (!host.actions.trust || host.actions.trust.decision === "Unknown")) {
            const token = generation
            host.actions.projectTrust({},() => {
                if (token === generation && (display || editor.text === text)) send(text,display)
            })
            return
        }
        const submit = () => {
            const data = {conversation_id:conversation, turn_id:session.newId(), text:text.trim()}
            if (display) data.display = display
            else if (reference) data.selected_cards = [reference]
            request("ConversationSendRequest",data,value => {
                if (!display) {
                    if (editor.text === text) editor.clear()
                    reference = ""
                }
                update(value)
                if (!busy) refreshProject()
            })
        }
        withProject(() => {
            if (conversation) submit()
            else request("ConversationCreateRequest",guide ? {role:"guide"} : {project_id:projectId},value => {
                update(value)
                if (conversation && !busy) submit()
            })
        })
    }
    function refreshProject() {
        if (guide || !directory) return
        if (host.locked || host.editing) { reloadLater.restart(); return }
        host.canvas.keepCamera = true
        session.inspect()
    }
    Timer { id: reloadLater; interval: 600; onTriggered: chat.refreshProject() }
    function read(id) {
        const running = busy
        request("ConversationGetRequest",{conversation_id:id},value => {
            update(value)
            if (running && !busy) refreshProject()
        })
    }
    Timer {
        interval: 1000; repeat: true
        running: (chat.visible || !chat.guide) && chat.busy && !chat.pending && !chat.error
        onTriggered: chat.read(chat.conversation)
    }
    component Icon: ActionButton {
        ink: chat.host.ink; quiet: true; implicitWidth: 22; iconSize: 14
    }
    Rectangle {
        id: header
        x: 14; y: chat.guide ? 12 : (chat.host.stripHeight-height)/2
        width: Math.max(0,parent.width-28); height: 34; radius: 17; color: chat.host.material
        RowLayout {
            anchors { fill: parent; leftMargin: 7; rightMargin: 9 } spacing: 5
            Icon {
                visible: !chat.guide
                symbol: "left"; hint: chat.l("会話の一覧"); enabled: !chat.pending && chat.session.canConnect
                onClicked: chat.withProject(() => chat.request("ConversationListRequest",{project_id:chat.projectId},result => {
                    chat.conversations = result.conversations ?? []
                    history.open()
                }))
            }
            Text {
                Layout.fillWidth: true; font.pixelSize: 12; font.weight: Font.DemiBold; textFormat: Text.PlainText; elide: Text.ElideRight
                text: chat.guide ? chat.l("ガイドのツグミに聞く") : chat.title || chat.l("新しい会話"); color: chat.host.ink
            }
            Icon { symbol: "new"; hint: chat.l("新しい会話"); enabled: !chat.pending; onClicked: chat.reset() }
            Icon {
                symbol: "more"; hint: chat.l("メニュー")
                onClicked: options.popup()
                Menu {
                    id: options
                    MenuItem { text: chat.l("再読み込み"); enabled: !!chat.conversation && !chat.pending; onTriggered: chat.read(chat.conversation) }
                    MenuItem { text: chat.l("チャットを閉じる"); onTriggered: chat.hide() }
                }
            }
            Icon { objectName: chat.guide ? "closeGuide" : "closeChat"; symbol: chat.guide ? "close" : "chat"; iconSize: 16; ink: chat.host.muted; hint: chat.l("チャットを閉じる"); onClicked: chat.hide() }
        }
        Popup {
            id: history
            y: header.height+4; width: header.width; height: Math.min(chat.height*.6, Math.max(52,list.contentHeight+24))
            background: Rectangle { color: chat.host.panel; radius: 10; border.color: chat.host.stroke }
            ListView {
                id: list
                anchors.fill: parent; clip: true; model: chat.conversations
                Label { visible: !list.count; text: chat.l("会話はありません"); color: chat.host.muted }
                delegate: ItemDelegate {
                    required property var modelData
                    width: list.width; text: modelData.title || chat.l("新しい会話")
                    onClicked: { history.close(); chat.reset(); chat.read(modelData.id) }
                }
            }
        }
    }
    Column {
        visible: !chat.rows.length
        x: 14; y: header.y+header.height+37; width: parent.width-28; spacing: 5
        Text {
            width: parent.width; font.pixelSize: 12; font.weight: Font.Medium; wrapMode: Text.Wrap; color: chat.host.ink
            text: chat.guide ? chat.l("こんにちは、ツグミです。何をしてみますか？") : chat.l("Workflow の相談・生成・編集を依頼できます。")
        }
        Text {
            width: parent.width; font.pixelSize: 10; wrapMode: Text.Wrap; color: chat.host.muted
            visible: !chat.guide
            text: chat.l("Card を右クリックして参照に追加できます。")
        }
    }
    ListView {
        id: messages
        anchors { top: header.bottom; left: parent.left; right: parent.right; bottom: footer.top; margins: 14 }
        model: chat.rows; clip: true; spacing: 12
        ScrollBar.vertical: ScrollBar {}
        delegate: Rectangle {
            required property var modelData
            readonly property bool mine: modelData.role === "user"
            width: messages.width - 14; height: body.implicitHeight + 16; radius: 10
            color: mine ? chat.host.panel : "transparent"
            TextEdit {
                id: body
                x: 8; y: 8; width: parent.width-16; wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText
                selectByMouse: true; readOnly: true; color: chat.host.ink; font.pixelSize: 13
                text: parent.modelData.text || (chat.session.english ? parent.modelData.summary_en : parent.modelData.summary_ja) || parent.modelData.name || ""
            }
        }
    }
    ColumnLayout {
        id: footer
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 14 }
        spacing: 6
        Text {
            Layout.fillWidth: true; visible: !!text; font.pixelSize: 11; wrapMode: Text.Wrap; textFormat: Text.PlainText
            color: chat.host.muted; maximumLineCount: 4; elide: Text.ElideRight
            text: chat.error || (chat.busy || chat.pending ? chat.l("処理中…") : "")
        }
        ActionButton { visible: !!chat.reference; text: chat.reference; symbol: "close"; onClicked: chat.reference = "" }
        Rectangle {
            Layout.fillWidth: true; implicitHeight: Math.max(34, editorPane.implicitHeight+4)
            color: "transparent"; radius: 17; border.color: editor.activeFocus ? chat.host.accent : chat.host.stroke
            RowLayout {
                anchors { fill: parent; leftMargin: 5; rightMargin: 5 } spacing: 3
                Icon {
                    visible: !chat.guide; text: "+"; hint: chat.l("参照に追加"); enabled: !!chat.host.chosen
                    onClicked: chat.reference = (chat.session.scope ? chat.session.scope + "/" : "") + chat.host.chosen.key
                }
                ScrollView {
                    id: editorPane
                    Layout.fillWidth: true; implicitHeight: Math.min(128,Math.max(26,editor.implicitHeight))
                    TextArea {
                        id: editor; objectName: chat.guide ? "guideText" : "chatText"
                        wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText; font.pixelSize: chat.host.editorSize
                        color: chat.host.ink; placeholderTextColor: chat.host.muted
                        placeholderText: chat.l("メッセージ（{0} で送信）").replace("{0}",chat.host.prefs.modifiedSend ? (chat.host.mac ? "⌘Return" : "Ctrl+Return") : "Return")
                        background: Item {}
                        Keys.onPressed: event => {
                            if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && event.modifiers === (chat.host.prefs.modifiedSend ? Qt.ControlModifier : Qt.NoModifier) && !inputMethodComposing) {
                                event.accepted = true
                                chat.send(text)
                            }
                        }
                    }
                }
                ActionButton {
                    width: 23; height: 23; rounding: 12; symbol: chat.busy ? "stop" : "arrow"; iconSize: 13
                    enabled: !chat.pending && !chat.host.actions.checkingTrust && (chat.busy || !!editor.text.trim())
                    primary: enabled; hint: chat.l(chat.busy ? "停止" : "送信")
                    onClicked: chat.busy ? chat.request("ConversationCancelRequest",{conversation_id:chat.conversation},chat.update) : chat.send(editor.text)
                }
            }
        }
        Text {
            visible: !chat.guide; color: chat.host.muted; font.pixelSize: 11; textFormat: Text.PlainText
            text: chat.modelName || chat.l("デフォルトのモデル")
        }
    }
}
