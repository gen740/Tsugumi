import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes

Item {
    id: page
    required property var host
    readonly property var session: host.session
    property bool browsing: false
    property bool guideOpen: true
    property string tag: ""
    readonly property var demos: session.demos
    readonly property var recent: session.recents
    property var selected: []
    property bool editing: false
    property int minute: 0
    function l(key) { return host.l(key) }
    function browse() { browsing = !browsing; search.clear(); tag = ""; editing = false }
    function filter(item) {
        return (!tag || item.tags.includes(tag)) &&
               [item.title, item.description, ...item.tags].join(" ").toLowerCase().includes(search.text.trim().toLowerCase())
    }
    Timer { interval: 60000; running: page.visible; repeat: true; onTriggered: ++page.minute }
    component Caption: Text {
        color: page.host.ink
        font.pixelSize: 12
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }
    Rectangle {
        anchors.fill: parent
        color: page.host.dark ? "#30302f" : "#f2f2f2"
        Shape {
            anchors.fill: parent
            ShapePath {
                strokeWidth: -1
                fillGradient: LinearGradient {
                    x1: 0; y1: 0; x2: page.width; y2: page.height
                    GradientStop { position: 0; color: page.host.dark ? "#223033" : "#dce3e3" }
                    GradientStop { position: 1; color: page.host.dark ? "#30312d" : "#ebede8" }
                }
                PathLine { x: page.width; y: 0 }
                PathLine { x: page.width; y: page.height }
                PathLine { x: 0; y: page.height }
                PathLine { x: 0; y: 0 }
            }
        }
    }
    Item {
        id: rail
        width: 250
        height: parent.height
        Image { anchors.fill: parent; source: "image://art/ground"; sourceSize: Qt.size(500, 1500) }
        Column {
            x: 18
            y: Math.max(44, Math.round((parent.height-height+10)/3))
            width: parent.width-36
            spacing: 8
            Image { anchors.horizontalCenter: parent.horizontalCenter; width: 122; height: 100; source: "image://art/bird" }
            Text {
                width: parent.width
                topPadding: 9
                text: "Tsugumi"
                color: "#f6ead2"
                font.pixelSize: 28
                font.bold: true
            }
            ActionButton {
                objectName: "newProject"
                width: parent.width; height: 28; rounding: 14; leading: true
                symbol: "add"; text: page.l("新規プロジェクト…")
                ink: "white"; primary: true; tint: page.host.active ? "#c97d3d" : "#24ffffff"
                enabled: page.session.canConnect && !page.session.busy
                onClicked: page.host.newProject()
            }
            ActionButton {
                objectName: "openProject"
                width: parent.width; height: 28; rounding: 14; leading: true
                symbol: "folder"; text: page.l("既存のプロジェクトを開く…"); ink: "white"
                enabled: !page.session.busy
                onClicked: page.host.openProject()
            }
            ActionButton {
                objectName: "browseDemos"
                x: -8; width: parent.width; height: 20; leading: true; quiet: true; ink: "#f6ead2"
                symbol: page.browsing ? "clock" : "sparkles"
                text: page.browsing ? page.l("最近のプロジェクト") : page.l("デモを見る")
                onClicked: page.browse()
            }
            ActionButton {
                x: -8; width: parent.width; height: 16; leading: true; quiet: true; ink: "#f6ead2"
                text: page.l("Tsugumi を知る"); symbol: "book"
                onClicked: page.host.help()
            }
        }
    }
    ColumnLayout {
        anchors { fill: parent; leftMargin: 274; rightMargin: 24; topMargin: 44; bottomMargin: 20 }
        spacing: page.browsing ? 10 : 8
        RowLayout {
            spacing: 8
            Layout.preferredHeight: 24
            Caption {
                Layout.fillWidth: true
                text: page.l(page.browsing ? "デモ" : "最近のプロジェクト")
                font.pixelSize: page.browsing ? 17 : 13; font.bold: true
            }
            TextField {
                id: search
                objectName: "demoSearch"
                visible: page.browsing
                Layout.preferredWidth: 220
                Layout.preferredHeight: 24
                font.pixelSize: 12
                placeholderText: page.l("探す")
                placeholderTextColor: page.host.muted
                color: page.host.ink
                background: Rectangle { color: page.host.field; radius: 6; border.color: search.activeFocus ? "#c97d3d" : page.host.stroke }
                onTextChanged: demoScroll.contentY = 0
            }
            CheckBox {
                visible: !page.browsing && page.editing
                text: page.l("すべて選択")
                checked: !!page.recent.length && page.selected.length === page.recent.length
                onClicked: page.selected = checked ? page.recent.map(p => p.path) : []
            }
            ActionButton {
                visible: !page.browsing && page.editing; enabled: page.selected.length > 0
                text: page.l("一覧から削除"); hint: page.l("一覧から外すだけで、フォルダは削除しません")
                onClicked: { page.session.forget(page.selected); page.editing = false; page.selected = [] }
            }
            ActionButton {
                visible: !page.browsing && !!page.recent.length
                text: page.l(page.editing ? "完了" : "編集")
                onClicked: { page.editing = !page.editing; page.selected = [] }
            }
        }
        Item {
            visible: !page.browsing
            Layout.fillWidth: true
            Layout.fillHeight: true
            Column {
                visible: !page.recent.length
                anchors.centerIn: parent
                spacing: 10
                KindIcon { anchors.horizontalCenter: parent.horizontalCenter; size: 42; kind: "clock"; ink: page.host.muted }
                Caption { anchors.horizontalCenter: parent.horizontalCenter; font.pixelSize: 16; font.bold: true; text: page.l("最近開いたプロジェクトはありません") }
                Caption { anchors.horizontalCenter: parent.horizontalCenter; text: page.l("新規作成するか、既存のフォルダを開いてください。"); color: page.host.muted }
            }
            Rectangle {
                width: parent.width
                height: Math.min(parent.height, recentList.contentHeight+8)
                visible: page.recent.length > 0
                color: page.host.dark ? "#b31f1f21" : "#b3ffffff"
                radius: 10
                ListView {
                    id: recentList
                    anchors.fill: parent; anchors.margins: 4
                    model: page.recent
                    clip: true; spacing: 2
                    ScrollBar.vertical: ScrollBar {}
                    delegate: ItemDelegate {
                        id: row
                        required property var modelData
                        width: recentList.width; height: 39; padding: 8
                        hoverEnabled: true
                        Accessible.name: modelData.name
                        onClicked: {
                            const path = modelData.path
                            if (!page.editing) page.session.openRecent(path)
                            else page.selected = page.selected.includes(path) ? page.selected.filter(p => p !== path) : [...page.selected,path]
                        }
                        background: Rectangle { radius: 6; color: row.hovered ? Qt.alpha(page.host.ink,.05) : "transparent" }
                        contentItem: RowLayout {
                            spacing: 9
                            CheckBox { visible: page.editing; checked: page.selected.includes(row.modelData.path); onClicked: row.clicked() }
                            KindIcon { kind: "subgraph"; ink: page.host.muted; size: 14 }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                Caption { Layout.fillWidth: true; text: row.modelData.name; font.pixelSize: 13; font.bold: true }
                                Caption { Layout.fillWidth: true; text: row.modelData.path; elide: Text.ElideMiddle; color: page.host.muted; font.pixelSize: 10 }
                            }
                            Caption { text: page.minute >= 0 ? page.session.age(row.modelData.opened) : ""; color: page.host.muted; font.pixelSize: 10 }
                        }
                        ContextMenu.menu: Menu {
                            MenuItem { text: page.l(Qt.platform.os === "osx" ? "Finder で表示" : "フォルダを開く"); onTriggered: page.session.openFolder(row.modelData.path) }
                            MenuItem { text: page.l("一覧から削除"); onTriggered: page.session.forget([row.modelData.path]) }
                        }
                    }
                }
            }
        }
        Caption {
            visible: page.browsing; Layout.fillWidth: true; color: page.host.muted
            wrapMode: Text.Wrap
            text: page.l("デモは Documents/Tsugumi に編集可能なコピーとして開きます。同梱の元データは変更されません。")
        }
        ListView {
            id: chips
            visible: page.browsing; Layout.fillWidth: true; Layout.preferredHeight: 22
            orientation: ListView.Horizontal; spacing: 6; clip: true
            model: {
                const tags = []
                for (const demo of page.demos)
                    for (const tag of demo.tags) if (!tags.includes(tag)) tags.push(tag)
                return [""].concat(tags.sort())
            }
            delegate: ActionButton {
                required property string modelData
                text: modelData || page.l("すべて"); rounding: 11; height: 22
                primary: modelData === page.tag; tint: "#b2733d"
                onClicked: { page.tag = modelData === page.tag ? "" : modelData; demoScroll.contentY = 0 }
            }
        }
        Flickable {
            id: demoScroll
            visible: page.browsing; Layout.fillWidth: true; Layout.fillHeight: true
            clip: true; contentHeight: catalog.height + 20
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            Caption {
                visible: !tiles.count
                anchors.horizontalCenter: parent.horizontalCenter; y: 40
                text: page.l(page.demos.length ? "条件に合うデモはありません" : "デモが見つかりません")
            }
            GridLayout {
                id: catalog
                width: Math.max(1, parent.width - 16)
                columns: Math.max(1,Math.floor((width+14)/274))
                rowSpacing: 14; columnSpacing: 14
                Repeater {
                    id: tiles
                    model: page.browsing ? page.demos.filter(item => page.filter(item)) : []
                    delegate: Rectangle {
                        id: tile
                        required property var modelData
                        Layout.preferredWidth: (catalog.width+14)/catalog.columns-14
                        Layout.preferredHeight: content.implicitHeight + 24
                        Layout.fillHeight: true
                        radius: 12; border.color: page.host.stroke; color: page.host.paper
                        ColumnLayout {
                            id: content
                            anchors.fill: parent; anchors.margins: 12; spacing: 8
                            Caption { Layout.fillWidth: true; text: tile.modelData.title; font.pixelSize: 13; font.bold: true }
                            Caption { Layout.fillWidth: true; text: tile.modelData.description; color: page.host.muted; wrapMode: Text.Wrap; maximumLineCount: 3 }
                            Flow {
                                Layout.fillWidth: true; Layout.preferredHeight: implicitHeight; spacing: 4
                                Repeater {
                                    model: tile.modelData.tags
                                    delegate: Rectangle {
                                        required property string modelData
                                        width: name.implicitWidth+12; height: 17; radius: 9; color: "#40a9b77a"
                                        Caption { id: name; anchors.centerIn: parent; text: parent.modelData; font.pixelSize: 10; font.weight: Font.DemiBold }
                                    }
                                }
                            }
                            ActionButton {
                                Layout.alignment: Qt.AlignRight
                                objectName: "demo:" + tile.modelData.id
                                text: page.l("コピーを開く"); primary: page.host.active; tint: "#c97d3d"
                                enabled: !page.session.busy
                                onClicked: page.session.copyDemo(tile.modelData.id)
                            }
                        }
                    }
                }
            }
        }
    }
    Column {
        anchors { right: parent.right; bottom: parent.bottom; margins: 16 }
        spacing: 8
        Rectangle {
            width: 300; height: guide.implicitHeight + 20
            visible: page.guideOpen; radius: 12
            color: page.host.dark ? "#f0292d27" : "#f8fffaf2"; border.color: "#80c97d3d"
            ColumnLayout {
                id: guide
                width: parent.width-20; x: 10; y: 10; spacing: 6
                Caption { Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 11; font.weight: Font.DemiBold; text: page.l("こんにちは、ツグミです。何をしてみますか？") }
                Repeater {
                    model: ["既にある Workflow を見る","Draft を AI に実装させる"]
                    delegate: ActionButton {
                        required property int index
                        required property string modelData
                        text: page.l(modelData); surface: "#32c97d3d"; rounding: 11; height: 23
                        onClicked: {
                            page.browsing = true
                            page.tag = ""
                            search.text = index ? "Draft" : ""
                            page.guideOpen = false
                        }
                    }
                }
                RowLayout {
                    TextField {
                        id: ask
                        Layout.fillWidth: true; Layout.preferredHeight: 26
                        color: page.host.ink; placeholderTextColor: page.host.muted
                        placeholderText: page.l("質問を書く")
                        font.pixelSize: 11
                        background: Rectangle { radius: 6; color: page.host.field; border.color: page.host.stroke }
                        onAccepted: if (text.trim()) page.host.askGuide(text)
                    }
                    ActionButton {
                        symbol: "arrow"; iconSize: 11; primary: true; tint: "#c97d3d"; rounding: 12
                        enabled: !!ask.text.trim(); hint: page.l("送信")
                        onClicked: page.host.askGuide(ask.text)
                    }
                }
                ActionButton { text: page.l("あとで"); height: 21; onClicked: page.guideOpen = false }
            }
        }
        RoundButton {
            anchors.right: parent.right
            width: 52; height: 52; text: ""; Accessible.name: page.l("ガイドのツグミに聞く")
            background: Rectangle { color: "#f6ead2"; radius: 26; border.color: "#c97d3d" }
            contentItem: Image { source: "image://art/bird"; fillMode: Image.PreserveAspectFit; mirror: true }
            onClicked: page.guideOpen = !page.guideOpen
        }
    }
}
