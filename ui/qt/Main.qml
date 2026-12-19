import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ApplicationWindow {
    id: window
    required property var session
    visible: true
    width: 1340
    height: 820
    minimumWidth: 780
    minimumHeight: 500
    readonly property bool dark: Qt.styleHints.colorScheme === Qt.Dark
    readonly property color paper: dark ? "#202226" : "#ffffff"
    readonly property color panel: dark ? "#24272d" : "#f6f8fb"
    readonly property color ink: dark ? "#f3f5fa" : "#202836"
    readonly property color muted: dark ? "#b2bbca" : "#586779"
    readonly property color stroke: dark ? "#383d45" : "#dce2e9"
    readonly property color accent: dark ? "#75b6ff" : "#215bbd"
    readonly property color selected: dark ? "#233c58" : "#e2eeff"
    readonly property var graph: session.graph
    readonly property bool loaded: graph.cards !== undefined
    readonly property bool locked: session.busy || session.active
    readonly property bool connected: session.revision !== ""
    readonly property var chosen: view.selected
    readonly property var states: ({
        idle: l("未実行"), queued: l("実行待機中"), preparing: l("準備中"), running: l("実行中"),
        cancelling: l("キャンセル中"), succeeded: l("成功"), failed: l("失敗"), cancelled: l("キャンセル済み"),
        blocked: l("ブロック"), skipped: l("スキップ"), prepare: l("準備中"), evaluate: l("準備中"),
        build: l("ビルド中"), execute: l("実行中"), validate: l("検証"), save: l("保存")
    })
    color: paper
    palette.windowText: ink
    palette.text: ink
    palette.highlight: accent
    title: (loaded ? session.project + " — " : "") + "Tsugumi Qt"
    function l(key) { return session.label(key) }
    function kind(key) {
        return ({trigger: l("開始"), subgraph: "Card in Card", merge: l("合流"),
                 collect: l("収集"), code: l("処理"), draft: "Draft", checkpoint: l("チェックポイント")})[key] || key
    }
    function activity(id) {
        const path = (session.scope ? session.scope + "/" : "") + id
        const value = session.activity[path]
        return states[value] || value || ""
    }
    function choose(card, reveal) {
        view.selected = card
        if (card && reveal) view.reveal(card)
        view.forceActiveFocus()
    }
    function matches(card) {
        const q = search.text.trim().toLowerCase()
        return !q || (card.title + " " + card.key + " " + card.description).toLowerCase().includes(q)
    }
    component LabelText: Text {
        color: window.ink
        font.pixelSize: 13
        textFormat: Text.PlainText
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }

    FolderDialog {
        id: folder
        title: window.l("プロジェクトを開く")
        onAccepted: session.open(selectedFolder)
    }
    Shortcut { sequences: [StandardKey.Open]; enabled: !window.locked; onActivated: folder.open() }
    Shortcut { sequences: [StandardKey.Find]; enabled: window.loaded; onActivated: { search.forceActiveFocus(); search.selectAll() } }
    Shortcut { sequences: [StandardKey.Refresh]; enabled: !window.locked; onActivated: session.reload() }
    Shortcut { sequences: [StandardKey.Back]; enabled: !!session.scope; onActivated: session.back() }
    Shortcut { sequence: "Ctrl+0"; onActivated: view.fit() }
    Shortcut { sequences: [StandardKey.ZoomIn]; onActivated: view.zoomBy(1.2) }
    Shortcut { sequences: [StandardKey.ZoomOut]; onActivated: view.zoomBy(1 / 1.2) }

    Connections {
        target: session
        function onGraphChanged() {
            search.clear()
            window.choose(null, false)
            Qt.callLater(view.fit)
        }
    }
    DropArea {
        anchors.fill: parent
        enabled: !window.locked
        onDropped: drop => {
            if (drop.hasUrls && drop.urls.length === 1) session.open(drop.urls[0])
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0
        Rectangle {
            color: window.panel
            Layout.fillHeight: true
            Layout.preferredWidth: 250
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 14
                spacing: 12
                RowLayout {
                    spacing: 6
                    Image { source: "qrc:/tsugumi-icon.svg"; sourceSize: Qt.size(36, 36) }
                    LabelText { text: "Tsugumi"; font.pixelSize: 19; font.weight: Font.DemiBold; Layout.fillWidth: true }
                    ActionButton { text: window.l("開く"); hint: window.l("プロジェクトを開く…"); enabled: !window.locked; onClicked: folder.open() }
                }
                Rectangle { Layout.fillWidth: true; height: 1; color: window.stroke }
                LabelText {
                    Layout.fillWidth: true
                    text: window.l("表示中の Card") + (window.loaded ? "  ·  " + window.graph.cards.length : "")
                    color: window.muted
                    font.weight: Font.DemiBold
                    font.pixelSize: 12
                }
                TextField {
                    id: search
                    objectName: "search"
                    Layout.fillWidth: true
                    enabled: window.loaded
                    placeholderText: window.l("Card を検索（名前・説明）")
                    placeholderTextColor: window.muted
                    color: window.ink
                    font.pixelSize: 12
                    leftPadding: 10
                    implicitHeight: 34
                    selectByMouse: true
                    Accessible.name: placeholderText
                    background: Rectangle {
                        color: window.paper
                        radius: 7
                        border.color: search.activeFocus ? window.accent : window.stroke
                    }
                    onAccepted: {
                        if (list.count) window.choose(list.model[0], true)
                    }
                    Keys.onEscapePressed: { clear(); view.forceActiveFocus() }
                }
                ListView {
                    id: list
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 3
                    model: window.loaded ? window.graph.cards.filter(c => window.matches(c)) : []
                    ScrollBar.vertical: ScrollBar {}
                    LabelText { visible: search.text !== "" && !list.count; text: window.l("見つかりません"); color: window.muted }
                    delegate: ItemDelegate {
                        id: row
                        required property var modelData
                        readonly property bool chosen: window.chosen?.key === modelData.key
                        width: list.width
                        height: 42
                        padding: 9
                        hoverEnabled: true
                        Accessible.name: modelData.title + ", " + window.kind(modelData.kind)
                        background: Rectangle {
                            radius: 7
                            color: row.chosen ? window.selected : row.hovered ? "#145079a3" : "transparent"
                        }
                        contentItem: RowLayout {
                            spacing: 9
                            KindIcon { kind: row.modelData.kind; ink: row.chosen ? window.accent : window.muted }
                            LabelText {
                                Layout.fillWidth: true
                                text: row.modelData.title
                                font.weight: row.chosen ? Font.DemiBold : Font.Medium
                                color: row.chosen ? window.accent : window.ink
                            }
                            LabelText { text: window.activity(row.modelData.key); color: window.accent; font.pixelSize: 11 }
                            LabelText { visible: row.modelData.kind === "subgraph"; text: "›"; color: window.muted; font.pixelSize: 19 }
                        }
                        onClicked: window.choose(modelData, true)
                        onDoubleClicked: if (modelData.kind === "subgraph") session.enter(modelData.key)
                    }
                }
                Rectangle { Layout.fillWidth: true; height: 1; color: window.stroke }
                ColumnLayout {
                    visible: !!window.chosen
                    Layout.fillWidth: true
                    spacing: 8
                    RowLayout {
                        LabelText { text: window.l("選択した Card の詳細"); Layout.fillWidth: true; font.pixelSize: 11; color: window.muted }
                        ActionButton { text: "×"; quiet: true; hint: window.l("閉じる"); onClicked: window.choose(null, false) }
                    }
                    LabelText { Layout.fillWidth: true; text: window.chosen?.title ?? ""; font.pixelSize: 16; font.weight: Font.DemiBold }
                    LabelText {
                        Layout.fillWidth: true
                        visible: !!text
                        text: window.chosen?.description ?? ""
                        color: window.muted
                        maximumLineCount: 4
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: ["inputs", "outputs"]
                        delegate: LabelText {
                            required property string modelData
                            Layout.fillWidth: true
                            visible: !!window.chosen?.[modelData]?.length
                            text: window.chosen ? (modelData === "inputs" ? window.l("入力") : window.l("出力"))
                                  + "   " + window.chosen[modelData].join("  ·  ") : ""
                            font.pixelSize: 12
                            maximumLineCount: 2
                            wrapMode: Text.Wrap
                        }
                    }
                    ActionButton {
                        Layout.fillWidth: true
                        visible: window.chosen?.kind === "subgraph"
                        text: window.l("開く") + "   ›"
                        onClicked: session.enter(window.chosen.key)
                    }
                }
                LabelText {
                    Layout.fillWidth: true
                    text: window.connected ? "rev " + session.revision : window.l("未接続")
                    color: window.muted
                    font.pixelSize: 12
                }
            }
        }
        Rectangle { width: 1; color: window.stroke; Layout.fillHeight: true }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0
            RowLayout {
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.preferredHeight: 60
                spacing: 8
                ActionButton { text: "‹"; hint: window.l("戻る"); visible: !!session.scope; onClicked: session.back() }
                LabelText {
                    text: session.project + (session.scope ? "   /   " + session.scope : "")
                    Layout.fillWidth: true
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    elide: Text.ElideMiddle
                }
                LabelText {
                    visible: !!text
                    text: (session.runId ? "#" + session.runId + "  " : "") +
                        (session.busy ? window.l("確認中") : window.states[session.state] || session.state)
                    color: window.muted
                    font.pixelSize: 12
                }
                ActionButton { text: "↻"; hint: window.l("再読み込み"); visible: window.loaded; enabled: !window.locked; onClicked: session.reload() }
                ActionButton {
                    objectName: "connectRun"
                    visible: window.loaded && !session.active && !session.scope
                    primary: true
                    enabled: session.canConnect && !session.busy
                    text: window.connected ? "▷  " + window.l("実行") : window.l("接続")
                    hint: !session.canConnect ? "TSUGUMI_CLI" : window.connected ? window.l("通常モード：ワークフロー全体を実行します。") : "tsugumi project inspect"
                    onClicked: window.connected ? session.startRun() : session.inspect()
                }
                ActionButton {
                    objectName: "cancelRun"
                    visible: session.active
                    text: window.l("実行を停止")
                    enabled: !session.busy && session.state !== "cancelling"
                    onClicked: session.cancelRun()
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: window.stroke }
            Workflow {
                id: view
                Layout.fillWidth: true
                Layout.fillHeight: true
                host: window
            }
        }
    }

    Rectangle {
        visible: !!session.error
        anchors.top: parent.top
        anchors.topMargin: 69
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width - 48, 570)
        height: errorRow.implicitHeight + 24
        color: window.paper
        border.color: "#d4684f"
        radius: 9
        RowLayout {
            id: errorRow
            anchors { left: parent.left; right: parent.right; margins: 12; verticalCenter: parent.verticalCenter }
            LabelText { text: session.error; Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 12 }
            ActionButton { text: window.l("閉じる"); onClicked: session.dismiss() }
        }
    }
    ActionButton {
        anchors.centerIn: parent
        visible: !window.loaded
        text: window.l("プロジェクトを開く…")
        primary: true
        onClicked: folder.open()
    }
}
