import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: auth
    required property var pane
    readonly property var session: pane.session
    readonly property var channel: session.accounts
    readonly property bool modal: welcome.visible
    readonly property var activeAccount: accounts.find(a => a.active)
    readonly property bool ready: !!activeAccount?.signed_in && !!activeAccount?.plan_enabled
    readonly property bool waiting: action === "begin"
    readonly property bool locked: !!action || failed
    property var accounts: []
    property string revision: ""
    property string provider: ""
    property string action: ""
    property string email: ""
    property string message: ""
    property bool failed: false
    property string welcoming: ""
    spacing: 9
    function l(key) { return pane.l(key) }
    function reset() {
        channel.close()
        accounts = []
        action = message = email = welcoming = provider = revision = ""
        welcome.close()
        failed = false
        if (visible && session.canConnect) {
            action = "loading"
            session.observeAccounts()
        }
    }
    function submit(operation, account, consent, providerId) {
        if (locked && !(operation === "cancel" && waiting)) return
        action = operation
        email = account?.email || account?.client_id || ""
        message = ""
        channel.send({action:operation,client_id:account?.client_id ?? "",consent:!!consent,
                      revision:revision,provider:providerId ?? ""})
    }
    function manage() { Qt.openUrlExternally("https://chatgpt.com/settings/usage") }
    function unavailable() {
        channel.close()
        action = ""
        failed = true
        welcome.close()
        message = l("失敗")
    }
    function update(value) {
        if (value.offline) { unavailable(); return }
        accounts = value.accounts ?? []
        revision = value.revision
        provider = value.provider
        if (waiting) {
            if (value.state === "pending") return
            const account = accounts.find(a => a.client_id === value.client_id)
            if (value.state === "complete" && account) {
                message = value.plan_enabled ?
                    l("{0} でサインインしました。").replace("{0}",account.email || account.client_id) :
                    l("サインインしましたが、ChatGPT プランの利用は許可されませんでした。「プランの利用を許可」から許可するか、API キーの接続を使ってください。")
            } else message = value.state === "cancelled" ? l("サインインを中止しました。") : l("失敗")
        } else if (action === "cancel") message = l("サインインを中止しました。")
        else if (action === "signout") message = value.revoked ?
            l("{0} からサインアウトしました。").replace("{0}",email) :
            l("このデバイスのトークンは消しましたが、OpenAI 側での取り消しを確かめられませんでした。ChatGPT の設定で Tsugumi の接続を解除できます。")
        action = ""
        welcoming = ready && activeAccount.client_id === value.welcome ? value.welcome : ""
        if (welcoming) welcome.open()
        else welcome.close()
    }
    onVisibleChanged: {
        if (!visible && channel) channel.close()
        Qt.callLater(reset)
    }
    Connections {
        target: auth.channel
        function onFailed() { auth.unavailable() }
        function onReceived(value) { auth.update(value) }
    }
    RowLayout {
        Label { Layout.fillWidth: true; font.weight: Font.DemiBold; text: auth.l("使う接続先") }
        ComboBox {
            id: providers
            objectName: "agentProvider"
            readonly property var ids: ["anthropic","openai","chatgpt"]
            model: ["Anthropic","OpenAI","ChatGPT"]
            currentIndex: ids.indexOf(auth.provider)
            enabled: !auth.locked
            delegate: ItemDelegate {
                required property int index
                required property string modelData
                width: providers.width; text: modelData
                enabled: index !== 2 || auth.ready
            }
            onActivated: index => auth.submit("provider",auth.activeAccount,false,ids[index])
        }
    }
    Label { font.weight: Font.DemiBold; text: auth.l("ChatGPT プラン（Sign in with ChatGPT）") }
    Rectangle {
        radius: 9; color: auth.pane.host.panel
        Layout.fillWidth: true; implicitHeight: controls.implicitHeight + 24
        ColumnLayout {
            id: controls
            anchors { top: parent.top; left: parent.left; right: parent.right; margins: 12 }
            spacing: 9
            Repeater {
                model: auth.accounts
                delegate: ColumnLayout {
                    id: accountRow
                    required property var modelData
                    Layout.fillWidth: true; spacing: 4
                    Label { Layout.fillWidth: true; textFormat: Text.PlainText; font.weight: Font.Medium
                        elide: Text.ElideMiddle; text: (accountRow.modelData.active ? "✓  " : "") + (accountRow.modelData.email || accountRow.modelData.client_id) }
                    Note { text: auth.l(!accountRow.modelData.signed_in ? "ChatGPT にもう一度サインインしてください。" :
                                     accountRow.modelData.plan_enabled ? "サインイン中" : "サインイン中（プランの利用は未許可）") }
                    Flow {
                        Layout.fillWidth: true; spacing: 6; enabled: !auth.locked
                        ActionButton { text: auth.l("このアカウントを使う"); visible: accountRow.modelData.signed_in && !accountRow.modelData.active
                            onClicked: auth.submit("select",accountRow.modelData) }
                        ActionButton { text: accountRow.modelData.signed_in ? auth.l("プランの利用を許可") : "Continue with ChatGPT"
                            visible: !accountRow.modelData.signed_in || !accountRow.modelData.plan_enabled
                            onClicked: auth.submit("begin",accountRow.modelData,accountRow.modelData.signed_in) }
                        ActionButton { text: auth.l("サインアウト"); visible: accountRow.modelData.signed_in
                            objectName: accountRow.modelData.active ? "signOut" : ""
                            onClicked: auth.submit("signout",accountRow.modelData) }
                    }
                }
            }
            RowLayout {
                BusyIndicator { visible: !!auth.action; running: visible; implicitWidth: 20; implicitHeight: 20 }
                Note { visible: auth.waiting; text: auth.l("ブラウザでサインインを続けてください…") }
                ActionButton { visible: auth.waiting; objectName: "cancelSignIn"; text: auth.l("中止"); onClicked: auth.submit("cancel") }
                ActionButton {
                    visible: !auth.waiting && !auth.failed; primary: true; tint: "black"; implicitHeight: 29
                    enabled: !auth.locked; text: "Continue with ChatGPT"; objectName: "signIn"
                    onClicked: auth.submit("begin")
                }
                ActionButton { visible: auth.failed; text: auth.l("再読み込み"); onClicked: auth.reset() }
                Item { Layout.fillWidth: true }
                ActionButton { text: "Manage usage"; quiet: true; ink: auth.pane.host.accent; onClicked: auth.manage() }
            }
            Note { visible: !!text; text: auth.message }
            Note { text: auth.l("サインインはブラウザで行い、Tsugumi は 127.0.0.1 で結果を受け取ります。認証とトークンの保存は hostd が行います。トークンは Card やプロジェクト・設定・ログには残りません。") }
        }
    }
    component Note: Label {
        Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText
        color: auth.pane.host.muted; font.pixelSize: 12
    }
    Dialog {
        id: welcome
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true; focus: true; width: 410
        title: auth.l("ChatGPT プランを使っています"); closePolicy: Popup.NoAutoClose
        ColumnLayout {
            width: parent.width; spacing: 16
            Label { Layout.fillWidth: true; wrapMode: Text.Wrap
                text: auth.l("Agent のリクエストは ChatGPT プランの利用枠から使われます。利用状況は ChatGPT の設定（Usage）で確認・管理できます。") }
            RowLayout {
                enabled: !auth.locked
                ActionButton { text: "Manage usage"; onClicked: { auth.manage(); auth.submit("welcomed",auth.activeAccount) } }
                Item { Layout.fillWidth: true }
                ActionButton { objectName: "gotIt"; text: "Got it"; primary: true; onClicked: auth.submit("welcomed",auth.activeAccount) }
            }
        }
    }
}
