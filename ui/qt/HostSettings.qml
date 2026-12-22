import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Host settings have their own save actions and never enter the project
// working copy. Give credentials to the Host only when a form is submitted.
ColumnLayout {
    id: pane
    objectName: "hostSettings"
    required property var controller
    readonly property var host: controller.host
    readonly property var session: host.session
    readonly property string page: controller.section
    readonly property bool services: page === "services"
    readonly property bool api: page === "api"
    readonly property bool caches: page === "binaryCaches"
    readonly property bool modal: edit.visible || removal.visible || auth.modal
    property var entries: []
    property string publicKey: ""
    property string message: ""
    property string failure: ""
    property bool pending: false
    property bool loaded: false
    property int generation: 0
    spacing: 10
    function l(text) { return controller.l(text) }
    function reset() {
        ++generation
        entries = []
        publicKey = message = failure = ""
        loaded = pending = false
        edit.close()
        removal.close()
        if (visible && controller.visible && (api || caches || services)) refresh()
    }
    onPageChanged: Qt.callLater(reset)
    onVisibleChanged: Qt.callLater(reset)
    function request(method, data, done) {
        const token = ++generation
        pending = true
        failure = message = ""
        session.query(method,data,(error,result) => {
            if (token !== generation) return
            pending = false
            if (error) { failure = error; return }
            done(result)
        })
    }
    function adopt(result) {
        publicKey = result.host_public_key ?? ""
        entries = result.services ?? result.caches ?? []
        loaded = true
    }
    function refresh() {
        loaded = false
        if (api) {
            request("providerStatus",{id:"openai"},first => {
                request("providerStatus",{id:"anthropic"},second => {
                    entries = [first,second]
                    loaded = true
                })
            })
        } else request(page,{},adopt)
    }
    function identify(entry) {
        if (api) return entry.id === "openai" ? "OpenAI" : "Anthropic"
        return entry.name || entry.id
    }
    function measure(id) {
        request("measureService",id ? {id:id} : {},result => {
            adopt(result)
            message = l("計測が完了しました。")
        })
    }
    function save(remove) {
        const current = edit.entry
        const id = current?.id ?? (services ? identity.text.trim() : session.newId())
        const local = id === "local"
        let operation, data
        if (api) {
            operation = "putProvider"
            data = remove ? {id:id,remove:true} : {id:id,api_key:password.text}
        } else if (services) {
            operation = remove ? "removeService" : "putService"
            data = remove ? {id:id} : {id:id,name:nameField.text.trim(),endpoint:endpoint.text.trim(),
                worker_public_key:keyField.text.trim(),verify:!!current && !local}
        } else {
            operation = "putCaches"
            // An empty password keeps the credential already stored for the ID.
            const list = entries.map(e => ({id:e.id,name:e.name,url:e.url,public_key:e.public_key,username:e.username ?? ""}))
            const index = list.findIndex(e => e.id === id)
            if (remove) list.splice(index,1)
            else {
                const value = {id:id,name:nameField.text.trim(),url:endpoint.text.trim(),public_key:keyField.text.trim(),
                               username:username.text,password:password.text}
                if (index >= 0) list[index] = value
                else list.push(value)
            }
            data = {caches:list}
        }
        request(operation,data,result => {
            if (api) entries = entries.map(e => e.id === id ? result : e)
            else adopt(result)
            edit.close()
            message = services && !remove && !local ?
                (current ? l("接続を確認しました。") : l("公開鍵を登録しました。authorized_keys にホストの公開鍵を追加してから接続を確認してください。"))
                : l("保存しました。")
        })
        password.clear()
    }
    component Note: Label {
        Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText
        visible: !!text; color: pane.host.muted
    }
    RowLayout {
        Label {
            Layout.fillWidth: true; font.weight: Font.DemiBold
            text: pane.l(pane.api ? "API キー" : pane.services ? "このホストの公開鍵" : "キャッシュ接続")
        }
        BusyIndicator { visible: pane.pending; running: visible; implicitWidth: 24; implicitHeight: 24 }
        ActionButton { text: pane.l("再読み込み"); enabled: !pane.pending; onClicked: pane.refresh() }
    }
    RowLayout {
        visible: pane.services && !!pane.publicKey
        TextField {
            id: pin; objectName: "hostPublicKey"
            text: pane.publicKey; readOnly: true; selectByMouse: true
            font.family: pane.session.fixedFont; Layout.fillWidth: true
        }
        ActionButton { text: pane.l("公開鍵をコピー"); onClicked: { pin.selectAll(); pin.copy(); pin.deselect() } }
    }
    Note { text: pane.services ? pane.l("ホストの公開鍵を実行デーモンの authorized_keys に追加してから、接続を確認してください。") :
                 pane.caches ? pane.l("登録したキャッシュの公開鍵は、このホストの全プロジェクトで信頼されます。") : "" }
    Repeater {
        model: pane.entries
        delegate: Rectangle {
            id: row
            required property var modelData
            readonly property var caps: modelData.capabilities ?? {}
            Layout.fillWidth: true; implicitHeight: body.implicitHeight + 20
            radius: 8; color: pane.host.panel
            ColumnLayout {
                id: body
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 10
                RowLayout {
                    Label {
                        Layout.fillWidth: true; elide: Text.ElideMiddle; font.bold: true; textFormat: Text.PlainText
                        text: pane.identify(row.modelData)
                    }
                    Label {
                        text: pane.api ? pane.l(row.modelData.configured ? "設定済み" : "未設定") : row.caps.native_system ?? ""
                        objectName: "hostStatus:" + row.modelData.id
                    }
                    ActionButton {
                        text: pane.l("測り直す"); visible: pane.services; enabled: !pane.pending
                        onClicked: pane.measure(row.modelData.id)
                    }
                    ActionButton {
                        text: pane.l("編集"); enabled: !pane.pending
                        objectName: "hostEdit:" + row.modelData.id
                        onClicked: edit.present(row.modelData)
                    }
                }
                Note { text: row.modelData.record_error || row.modelData.message || row.modelData.endpoint || row.modelData.url || "" }
                Note { text: row.modelData.outdated ? pane.l("ワーカー契約の更新が必要です。") : "" }
                Note {
                    text: row.caps.server_id ? [row.caps.worker_label, (row.caps.systems ?? []).join(", "),
                        Number(row.caps.cpu_capacity_millis ?? 0)/1000 + " CPU", (Number(row.caps.memory_capacity_bytes ?? 0)/1073741824).toFixed(1) + " GiB",
                        pane.l("最大同時ジョブ数") + " " + row.caps.max_concurrent_jobs,
                        pane.l("ワーカー契約") + " " + row.caps.worker_contract, row.caps.revision].filter(Boolean).join("  ·  ") : ""
                }
                Repeater {
                    model: row.modelData.probes ?? []
                    delegate: Note {
                        required property var modelData
                        text: (modelData.probe ?? "").split("/").pop() + "  ·  " +
                              (modelData.failure || (pane.l("スコア") + " " + modelData.score))
                    }
                }
            }
        }
    }
    RowLayout {
        visible: !pane.api; enabled: pane.loaded && !pane.pending
        ActionButton {
            objectName: "addHostEntry"; text: pane.l(pane.services ? "実行サービスを追加" : "キャッシュ接続を追加"); symbol: "add"
            onClicked: edit.present(null)
        }
        ActionButton { visible: pane.services; text: pane.l("すべて測り直す"); onClicked: pane.measure("") }
    }
    ChatGPTConnection { id: auth; Layout.fillWidth: true; pane: parent; visible: parent.api && parent.visible }
    Note { text: pane.failure || pane.message }
    Dialog {
        id: edit
        property var entry: null
        readonly property bool local: pane.services && entry?.id === "local"
        readonly property bool validId: !!entry || (!!identity.text.trim() && identity.text.trim() !== "local" &&
                                            !pane.entries.some(e => e.id === identity.text.trim()))
        parent: Overlay.overlay; modal: true; anchors.centerIn: parent
        width: Math.min(parent.width-40,560); padding: 18
        title: pane.api && entry ? pane.identify(entry) : pane.l(pane.services ? "実行サービス" : "キャッシュ接続")
        background: Rectangle { radius: 12; color: pane.host.paper; border.color: pane.host.stroke }
        closePolicy: pane.pending ? Popup.NoAutoClose : Popup.CloseOnEscape
        function present(value) {
            entry = value
            pane.failure = pane.message = ""
            nameField.text = value?.name ?? ""
            identity.text = value?.id ?? ""
            endpoint.text = value?.endpoint ?? value?.url ?? ""
            keyField.text = value?.worker_public_key ?? value?.public_key ?? ""
            username.text = value?.username ?? ""
            password.clear()
            open()
        }
        onClosed: { password.clear(); entry = null }
        component Input: RowLayout {
            required property string label
            property alias field: input
            property alias text: input.text
            Label { text: parent.label; Layout.preferredWidth: 158; wrapMode: Text.Wrap }
            TextField { id: input; Layout.fillWidth: true; selectByMouse: true }
        }
        ColumnLayout {
            width: parent.width; spacing: 10
            enabled: !pane.pending
            Input { id: nameField; visible: !pane.api; label: pane.l("名前"); field.objectName: "hostName" }
            Input {
                id: identity; visible: pane.services; enabled: !edit.entry
                label: pane.l("サービス ID"); field.objectName: "serviceId"
            }
            Input {
                id: endpoint; visible: !pane.api; enabled: !edit.local
                label: pane.l(pane.services ? "実行デーモンの接続先" : "キャッシュ URL")
                field.placeholderText: pane.services ? "tls://worker.example:8765" : "https://cache.example.org/team"
                field.objectName: "hostEndpoint"
            }
            Input {
                id: keyField; visible: !pane.api; enabled: !edit.local
                label: pane.l(pane.services ? "実行デーモンの公開鍵" : "署名の公開鍵")
                field.placeholderText: pane.services ? "ed25519:…" : "cache-name:base64"
                field.objectName: "publicKey"
            }
            Input { id: username; visible: pane.caches; label: pane.l("ユーザー名") }
            Input {
                id: secret; visible: !pane.services; label: pane.l(pane.api ? "API キー" : "パスワード・token")
                field.echoMode: TextInput.Password; field.passwordMaskDelay: 0
                field.objectName: "credentialInput"
                field.placeholderText: edit.entry?.has_password || edit.entry?.configured ? pane.l("設定済み") : ""
            }
            Note { text: pane.failure }
            BusyIndicator { visible: pane.pending; running: visible; implicitWidth: 22; implicitHeight: 22 }
            RowLayout {
                ActionButton {
                    text: pane.l("削除"); visible: !!edit.entry && !edit.local && (!pane.api || !!edit.entry.configured)
                    onClicked: removal.open()
                }
                Item { Layout.fillWidth: true }
                ActionButton { text: pane.l("キャンセル"); objectName: "cancelHostEntry"; onClicked: edit.close() }
                ActionButton {
                    primary: true; objectName: "saveHostEntry"
                    enabled: pane.api ? !!password.text.trim() : !!nameField.text.trim() && (!pane.services || edit.validId)
                        && (edit.local || (!!endpoint.text.trim() && !!keyField.text.trim()))
                    text: pane.services && !edit.local ? pane.l(edit.entry ? "接続を確認して更新" : "登録") : pane.l("保存")
                    onClicked: pane.save(false)
                }
            }
        }
    }
    readonly property var password: secret.field
    Dialog {
        id: removal
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true; width: 370
        title: pane.l("削除")
        standardButtons: Dialog.Cancel | Dialog.Ok
        onAccepted: pane.save(true)
        Label { text: edit.entry ? pane.identify(edit.entry) : ""; textFormat: Text.PlainText; elide: Text.ElideRight }
    }
}
