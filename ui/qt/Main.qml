import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window

ApplicationWindow {
    id: window
    required property var session
    visible: true
    width: 1100
    height: 712
    minimumWidth: Math.min(1100,Screen.width)
    minimumHeight: Math.min(680,Screen.height)
    readonly property var prefs: session.preferences
    property bool dark: prefs.appearance ? prefs.appearance === "dark" : Qt.styleHints.colorScheme === Qt.Dark
    // Qt 6.10 added accessibility hints. Older runtimes still show shape and text.
    readonly property bool highContrast: !!Qt.styleHints.accessibility &&
        Qt.styleHints.accessibility.contrastPreference === Qt.HighContrast
    readonly property int editorSize: prefs.editorSize ?? 13
    property alias permissions: approval
    readonly property bool approving: approval.visible || operations.trustPrompt
    readonly property bool editing: settingsDialog.visible || artifactsDialog.visible || view.groups.visible || operations.handoffOpen || approving
    property alias sheet: settingsDialog
    readonly property bool mac: session.nativeMenus
    flags: Qt.Window | (mac ? Qt.ExpandedClientAreaHint | Qt.NoTitleBarBackgroundHint : Qt.FramelessWindowHint)
    Binding on topPadding { when: window.mac; value: 0 }
    bottomPadding: 0
    leftPadding: 0
    rightPadding: 0
    readonly property color paper: dark ? "#222225" : "#ffffff"
    readonly property color panel: dark ? "#252526" : "#f4f4f5"
    readonly property color field: dark ? "#1b1b1c" : "#ffffff"
    readonly property color material: dark ? "#f2282829" : "#f2f8f8f8"
    readonly property color ink: dark ? "#e5e5e7" : "#202022"
    readonly property color muted: dark ? "#a0a0a4" : "#727277"
    readonly property color stroke: dark ? "#403f41" : "#d7d7d9"
    readonly property color accent: dark ? "#0a84ff" : "#007aff"
    readonly property color selected: dark ? "#203c5b" : "#d5e9ff"
    readonly property var graph: session.graph
    readonly property bool loaded: graph.cards !== undefined
    readonly property bool locked: session.busy || session.active || operations.saving || output.working
    readonly property bool connected: session.revision !== ""
    readonly property var chosen: view.selected
    readonly property bool canRun: loaded && session.canConnect && !session.scope && !locked
    readonly property var states: ({
        idle: l("未実行"), queued: l("実行待機中"), preparing: l("準備中"), running: l("実行中"),
        cancelling: l("キャンセル中"), succeeded: l("成功"), failed: l("失敗"), cancelled: l("キャンセル済み"),
        blocked: l("上流で停止"), skipped: l("スキップ"), waiting: l("入力待ち"), ready: l("実行待ち"),
        done: l("完了"), pending: l("未開始"), cached: l("キャッシュを利用"), reused: l("再利用"),
        not_started: l("未実行"), prepare: l("実行環境を準備中"), evaluate: l("Nix を評価中"),
        build: l("ビルド中"), execute: l("実行中"), validate: l("検証"), save: l("保存")
    })
    property bool showSidebar: false
    property bool experiment: false
    property int sidebarWidth: 250
    property string bottom: ""
    readonly property int side: showSidebar ? Math.min(sidebarWidth,width-540) : 0
    readonly property int stripHeight: mac && visibility !== Window.FullScreen ? 52 : 50
    property alias canvas: view
    property alias actions: operations
    readonly property string selectedPath: chosen ? (session.scope ? session.scope + "/" : "") + chosen.key : ""
    readonly property bool editable: loaded && session.canConnect && !locked
    property alias chooser: home
    onClosing: event => {
        if (settingsDialog.visible && (settingsDialog.dirty || operations.saving)) {
            event.accepted = false
            settingsDialog.dismiss()
        }
    }
    color: paper
    palette.windowText: ink
    palette.text: ink
    palette.buttonText: ink
    palette.placeholderText: muted
    palette.window: paper
    palette.base: field
    palette.button: panel
    palette.highlight: accent
    font.pixelSize: 13
    title: loaded ? session.project : "Tsugumi"
    function l(key) { return session.label(key) }
    function kind(key) {
        return ({trigger: l("開始"), subgraph: "Card in Card", merge: l("合流"),
                 collect: l("収集"), code: l("処理"), draft: "Draft", checkpoint: l("チェックポイント")})[key] || key
    }
    function runLabel(state) {
        return ({idle: l("待機中"), queued: l("待機列"), cancelling: l("停止中"),
                 cancelled: l("停止済み")})[state] || states[state] || state
    }
    function runTitle(run) {
        const time = Qt.formatDateTime(new Date(Number(run.accepted_at)), "yyyy/MM/dd hh:mm:ss")
        return run.run_id.slice(0, 8) + " · " + time + " · " + runLabel(run.state)
    }
    property alias results: output
    function showResults() {
        if (bottom) { bottom = ""; return }
        output.followCurrent()
        bottom = session.state === "failed" ? "log" : "timeline"
    }
    function count(id) {
        return session.counts[(session.scope ? session.scope + "/" : "") + id] ?? ""
    }
    function activity(id) {
        const path = (session.scope ? session.scope + "/" : "") + id
        const value = session.activity[path]
        return states[value] || value || ""
    }
    function choose(card, reveal, toggle = false) {
        view.wiring.reset()
        const ids = view.selection
        view.selection = !card ? [] : !toggle ? [card.key] : ids.includes(card.key) ?
            ids.filter(key => key !== card.key) : ids.concat(card.key)
        if (card && reveal) view.reveal(card)
        view.forceActiveFocus()
    }
    function togglePanel(kind) { bottom = bottom === kind ? "" : kind }
    function toggleMcpActivity() { topStrip.activity.visible = !topStrip.activity.visible }
    function openProject() { folder.open() }
    function newProject() { newName.clear(); creation.open(); newName.forceActiveFocus() }
    function help() { Qt.openUrlExternally("https://gen740.github.io/Tsugumi/") }
    function artifacts(card, run = null) { artifactsDialog.present(card, run) }
    property alias browser: artifactsDialog
    Artifacts { id: artifactsDialog; host: window }
    function settings() { settingsDialog.present(null) }

    function toggleZoom() {
        if (visibility === Window.Maximized) showNormal()
        else showMaximized()
    }
    menuBar: AppMenu { host: window }
    ResizeHandles {
        parent: window.contentItem.parent
        anchors.fill: parent
        host: window
        visible: !window.mac && window.visibility === Window.Windowed
        z: 100
    }
    ProjectActions { id: operations; objectName: "operations"; host: window }
    FolderDialog {
        id: folder
        title: window.l("プロジェクトを開く…")
        onAccepted: {
            if (window.loaded) session.newWindow(selectedFolder.toString())
            else session.open(selectedFolder)
        }
    }
    Dialog {
        id: creation
        modal: true; anchors.centerIn: parent; width: 380; padding: 20
        title: window.l("新規プロジェクト")
        ColumnLayout {
            width: parent.width; spacing: 12
            TextField {
                id: newName
                Layout.fillWidth: true
                placeholderText: window.l("名前")
                onAccepted: if (destination.enabled) destination.clicked()
            }
            RowLayout {
                Item { Layout.fillWidth: true }
                ActionButton { text: window.l("キャンセル"); onClicked: creation.close() }
                ActionButton {
                    id: destination; primary: true; text: window.l("作成場所を選ぶ…")
                    enabled: !!newName.text.trim() && !newName.text.includes("/") && !newName.text.includes("\\")
                    onClicked: { save.selectedFile = session.projectsFolder + "/" + encodeURIComponent(newName.text.trim()); save.open() }
                }
            }
        }
    }
    FileDialog {
        id: save
        fileMode: FileDialog.SaveFile
        title: window.l("プロジェクトのフォルダを作成する場所を選んでください")
        onAccepted: { creation.close(); session.create(selectedFile) }
    }
    SettingsSheet { id: settingsDialog; host: window }
    PermissionPrompt { id: approval; host: window }
    Connections {
        target: session
        function onRunChanged() { if (!session.busy) view.keepCamera = false }
        function onGraphChanged() {
            if (view.keepCamera && window.loaded) {
                view.keepCamera = false
                view.wiring.reset()
                const keys = new Set(window.graph.cards.map(c => c.key))
                view.selection = view.selection.filter(key => keys.has(key))
                return
            }
            window.choose(null, false)
            view.findOpen = false
            if (!window.loaded) {
                window.bottom = ""
                window.experiment = false
                home.browsing = home.editing = false
                home.selected = []
            }
            Qt.callLater(view.fit)
        }
    }
    DropArea {
        anchors.fill: parent; enabled: !window.locked
        onDropped: drop => { if (drop.hasUrls && drop.urls.length === 1) window.loaded ? session.newWindow(drop.urls[0].toString()) : session.open(drop.urls[0]) }
    }

    Home { id: home; anchors.fill: parent; host: window; visible: !window.loaded }
    Item {
        anchors.fill: parent
        visible: window.loaded
        Sidebar { id: sidebar; host: window; width: window.side; height: parent.height; visible: width > 0 }
        ColumnLayout {
            x: window.side; width: parent.width - x
            height: parent.height; spacing: 0
            Workflow { id: view; host: window; Layout.fillWidth: true; Layout.fillHeight: true }
            Panels { id: output; objectName: "panels"; host: window; visible: !!window.bottom; Layout.fillWidth: true; Layout.preferredHeight: Math.min(205,window.height*.36) }
        }
        Rectangle {
            x: window.side; visible: window.showSidebar
            width: 1; height: parent.height; color: window.stroke
            MouseArea {
                width: 9; height: parent.height; x: -4
                cursorShape: Qt.SplitHCursor
                onPositionChanged: event => {
                    if (pressed) window.sidebarWidth = Math.min(380,Math.max(200,window.side+event.x-4))
                }
            }
        }
    }
    MouseArea {
        width: parent.width
        height: window.loaded ? window.stripHeight : 40
        onPressed: window.startSystemMove()
        onDoubleClicked: window.toggleZoom()
    }
    Strip { id: topStrip; host: window; visible: window.loaded; height: window.stripHeight; width: parent.width }
    Rectangle {
        visible: !!session.error
        anchors.top: parent.top; anchors.topMargin: 64; anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width - 48, 570); height: errorRow.implicitHeight + 24
        color: window.paper; border.color: "#d4684f"; radius: 9
        RowLayout {
            id: errorRow
            anchors { left: parent.left; right: parent.right; margins: 12; verticalCenter: parent.verticalCenter }
            Label { text: session.error; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 12 }
            ActionButton { text: window.l("閉じる"); onClicked: session.dismiss() }
        }
    }
}
