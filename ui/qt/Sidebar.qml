import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: pane
    required property var host
    readonly property var session: host.session
    readonly property string filter: search.text.trim().toLowerCase()
    property var collapsed: []
    function toggle(scope) {
        collapsed = collapsed.includes(scope) ? collapsed.filter(item => item !== scope) : [...collapsed,scope]
    }
    Connections {
        target: pane.session
        function onGraphChanged() {
            if (!pane.host.loaded) { search.clear(); pane.collapsed = [] }
            else pane.collapsed = pane.collapsed.filter(item => item && !pane.session.scope.startsWith(item + "/"))
        }
    }
    color: host.dark ? "#232324" : "#f1f1f2"
    clip: true
    function l(text) { return host.l(text) }
    function matches(card) {
        return !filter || [card.key,card.title,card.description].join(" ").toLowerCase().includes(filter)
    }
    component Entry: AbstractButton {
        id: item
        property string iconName
        property string caption
        property string detail: ""
        property int indent: 0
        property bool current: false
        property string arrow: ""
        property bool dot: false
        width: parent.width; height: 25
        visible: true
        hoverEnabled: true
        Accessible.name: caption
        background: Rectangle {
            radius: 5; color: item.down || item.visualFocus ? pane.host.selected : Qt.alpha(pane.host.ink,item.hovered ? .065 : 0)
        }
        contentItem: RowLayout {
            spacing: 5
            Item {
                implicitWidth: item.indent + 10; implicitHeight: 12
                KindIcon { anchors.right: parent.right; kind: item.arrow; visible: !!kind; size: 11; ink: pane.host.ink }
            }
            KindIcon { kind: item.iconName; size: 14; ink: item.current ? pane.host.accent : pane.host.muted }
            Text {
                Layout.fillWidth: true; text: item.caption; color: pane.host.ink; textFormat: Text.PlainText
                font.pixelSize: 13; font.weight: item.current ? Font.Bold : Font.Medium; elide: Text.ElideRight
            }
            Rectangle { visible: item.dot; width: 9; height: 9; radius: 5; color: "#419cdd" }
            Text { text: item.detail; color: pane.host.muted; font.pixelSize: 10; font.weight: Font.Medium; Layout.rightMargin: 4 }
        }
    }
    component Heading: Text {
        width: parent.width; height: 26; verticalAlignment: Text.AlignVCenter
        font.pixelSize: 12; font.weight: Font.DemiBold; color: pane.host.muted
    }
    AbstractButton {
        id: home
        x: 12; y: pane.host.stripHeight + 3; height: 34
        enabled: !pane.host.locked
        objectName: "goHome"
        Accessible.name: pane.l("Home へ戻る")
        contentItem: Text { text: "Tsugumi"; color: pane.host.ink; font.pixelSize: 18; font.bold: true; verticalAlignment: Text.AlignVCenter }
        onClicked: pane.session.home()
    }
    Flickable {
        anchors { top: home.bottom; topMargin: 4; bottom: settings.top; left: parent.left; right: parent.right }
        boundsBehavior: Flickable.StopAtBounds; clip: true
        contentHeight: body.height; contentWidth: width
        ScrollBar.vertical: ScrollBar {}
        Column {
            id: body
            x: 12; width: parent.width - 24
            Repeater {
                model: pane.session.hierarchy
                delegate: Entry {
                    required property var modelData
                    objectName: "scope:" + modelData.scope
                    caption: modelData.name; iconName: "subgraph"
                    indent: Math.min(4,modelData.scope ? modelData.scope.split("/").length : 0)*11
                    current: pane.session.scope === modelData.scope
                    visible: !pane.collapsed.some(item => modelData.scope && (!item || modelData.scope.startsWith(item + "/")))
                    arrow: modelData.expandable ? (pane.collapsed.includes(modelData.scope) ? "right" : "down") : ""
                    MouseArea {
                        visible: parent.modelData.expandable
                        width: 16; x: parent.indent; height: parent.height; z: 2
                        onClicked: pane.toggle(parent.modelData.scope)
                    }
                    detail: current ? pane.l("表示中") : ""
                    onClicked: pane.session.navigate(modelData.scope)
                }
            }
            Item { width: 1; height: 8 }
            Heading {
                text: pane.l("Card を追加")
                ActionButton {
                    anchors.right: parent.right; symbol: "import"; quiet: true; ink: pane.host.muted
                    hint: pane.l("Card を読み込む"); enabled: false
                }
            }
            TextField {
                id: search
                objectName: "librarySearch"
                width: parent.width; height: 26; leftPadding: 6; rightPadding: 5; topPadding: 0; bottomPadding: 0
                font.pixelSize: 12; placeholderText: pane.l("検索"); color: pane.host.ink; placeholderTextColor: pane.host.muted
                background: Rectangle { color: pane.host.field; radius: 6; border.color: search.activeFocus ? pane.host.accent : pane.host.stroke }
                Keys.onEscapePressed: { clear(); pane.host.canvas.forceActiveFocus() }
                onAccepted: {
                    const match = pane.host.graph.cards.find(pane.matches)
                    if (match) pane.host.choose(match,true)
                }
            }
            Item { width: 1; height: 4 }
            Repeater {
                model: pane.session.library
                delegate: Column {
                    id: collection
                    required property var modelData
                    property bool expanded: false
                    width: parent.width
                    readonly property var matches: modelData.cards.filter(card => pane.matches(card))
                    visible: !pane.filter || matches.length || pane.matches(modelData)
                    Entry {
                        caption: collection.modelData.name; iconName: "box"
                        arrow: collection.expanded || pane.filter ? "down" : "right"
                        onClicked: collection.expanded = !collection.expanded
                    }
                    Repeater {
                        model: collection.expanded || pane.filter ? collection.matches : []
                        delegate: Entry {
                            required property var modelData
                            caption: modelData.title; iconName: modelData.kind; indent: 12
                            onClicked: pane.host.canvas.details(modelData)
                        }
                    }
                }
            }
            Item { width: 1; height: 8 }
            Heading { text: pane.l("表示中の Card") }
            Repeater {
                model: (pane.host.graph.cards ?? []).filter(card => pane.matches(card))
                delegate: Entry {
                    required property var modelData
                    objectName: "side:" + modelData.key
                    current: pane.host.canvas.selection.includes(modelData.key)
                    caption: modelData.title; iconName: modelData.kind === "subgraph" ? "link" : modelData.kind
                    readonly property string invocation: pane.host.count(modelData.key)
                    detail: modelData.kind === "subgraph" ? pane.l("開く") : invocation ? "#" + invocation : pane.host.activity(modelData.key)
                    dot: !!pane.host.activity(modelData.key)
                    MouseArea {
                        anchors.fill: parent
                        onPressed: event => event.accepted = !!(event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier | Qt.MetaModifier))
                        onClicked: pane.host.choose(parent.modelData,false,true)
                    }
                    onClicked: {
                        if (modelData.kind === "subgraph") pane.session.enter(modelData.key)
                        else pane.host.choose(modelData,true)
                    }
                }
            }
        }
    }
    ActionButton {
        id: settings
        objectName: "settings"
        anchors { left: parent.left; bottom: parent.bottom; margins: 8 }
        quiet: true; symbol: "settings"; ink: pane.host.muted; iconSize: 16
        hint: pane.l("設定…"); onClicked: pane.host.settings()
    }
}
