import QtQuick
import QtQuick.Controls
import QtQuick.Shapes

Rectangle {
    id: view
    objectName: "workflow"
    required property var host
    readonly property var graph: host.graph
    property var selected: null
    property real zoom: 1
    property real dx: 0
    property real dy: 0
    property bool fitted: true
    color: host.dark ? "#181b1f" : "#f1f4f8"
    clip: true
    focus: true

    function fit() {
        if (!graph.bounds || width < 1 || height < 1) return
        const r = graph.bounds
        zoom = Math.min(1.25, (width - 84) / r.w, (height - 100) / r.h)
        dx = width / 2 - (r.left + r.w / 2) * zoom
        dy = (height - 24) / 2 - (r.top + r.h / 2) * zoom
        fitted = true
    }
    function zoomBy(factor, x = width / 2, y = height / 2) {
        const next = Math.max(.1, Math.min(3, zoom * factor))
        dx = x - (x - dx) * next / zoom
        dy = y - (y - dy) * next / zoom
        zoom = next
        fitted = false
    }
    function reveal(card) {
        fitted = false
        zoom = Math.max(1, zoom)
        dx = width / 2 - (card.left + card.w / 2) * zoom
        dy = height / 2 - (card.top + card.h / 2) * zoom
    }
    Component.onCompleted: Qt.callLater(fit)
    onWidthChanged: if (fitted) Qt.callLater(fit)
    onHeightChanged: if (fitted) Qt.callLater(fit)
    Keys.onEscapePressed: host.choose(null, false)
    Keys.onReturnPressed: if (selected?.kind === "subgraph") host.session.enter(selected.key)
    Keys.onBackPressed: host.session.back()

    // A small repeating tile avoids generating a dot per grid point.
    Image {
        x: view.dx % 24 - 24
        y: view.dy % 24 - 24
        width: view.width + 48
        height: view.height + 48
        fillMode: Image.Tile
        source: "qrc:/grid.svg"
        opacity: view.host.dark ? .46 : .38
    }
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        property point previous
        onPressed: event => {
            previous = Qt.point(event.x, event.y)
            view.forceActiveFocus()
        }
        onPositionChanged: event => {
            if (!pressed) return
            view.fitted = false
            view.dx += event.x - previous.x
            view.dy += event.y - previous.y
            previous = Qt.point(event.x, event.y)
        }
        onClicked: view.host.choose(null, false)
        onDoubleClicked: view.fit()
        onWheel: event => {
            if ((event.pixelDelta.x || event.pixelDelta.y) && !(event.modifiers & Qt.ControlModifier)) {
                view.fitted = false
                view.dx += event.pixelDelta.x
                view.dy += event.pixelDelta.y
            } else {
                view.zoomBy(Math.pow(1.2, event.angleDelta.y / 120), event.x, event.y)
            }
        }
    }
    PinchHandler {
        target: null
        onScaleChanged: delta => view.zoomBy(delta, centroid.position.x, centroid.position.y)
    }

    component Ports: Item {
        required property var names
        required property bool output
        required property bool labels
        required property color ink
        required property color portColor
        id: rail
        width: parent.width
        y: output ? parent.height : 0
        Repeater {
            model: rail.names
            delegate: Rectangle {
                required property int index
                required property string modelData
                x: (index + 1) * rail.width / (rail.names.length + 1) - 4
                y: -4
                width: 8
                height: 8
                radius: rail.output ? 4 : 1
                color: rail.portColor
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: rail.output ? -13 : 8
                    text: parent.modelData
                    visible: rail.labels
                    font.pixelSize: 10
                    textFormat: Text.PlainText
                    color: rail.ink
                    width: rail.width / (rail.names.length + 1) - 2
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                }
            }
        }
    }

    Item {
        id: world
        x: view.dx
        y: view.dy
        scale: view.zoom
        transformOrigin: Item.TopLeft
        width: view.width
        height: view.height
        Repeater {
            model: view.graph.wires ?? []
            delegate: Shape {
                required property var modelData
                id: link
                readonly property bool lit: !!view.selected && (view.selected.key === modelData.from || view.selected.key === modelData.to)
                ShapePath {
                    strokeWidth: (link.lit ? 2.2 : 1.6)
                    strokeColor: link.lit ? view.host.accent : view.host.dark ? "#8895a4" : "#8395ac"
                    fillColor: "transparent"
                    PathSvg { path: link.modelData.path }
                }
            }
        }
        Repeater {
            model: view.graph.forks ?? []
            delegate: Rectangle {
                required property var modelData
                x: modelData.left - 4
                y: modelData.top - 4
                width: 8
                height: 8
                radius: 4
                color: view.host.accent
            }
        }
        Repeater {
            model: view.graph.bars ?? []
            delegate: Rectangle {
                required property var modelData
                x: modelData.left
                y: modelData.top
                width: modelData.w
                height: modelData.h
                radius: 8
                border.color: view.host.accent
                color: view.host.selected
                Text {
                    anchors.centerIn: parent
                    text: view.host.l(parent.modelData.key === "@in" ? "この Card の入力" : "この Card の出力")
                    font.pixelSize: 12
                    color: view.host.accent
                }
                Ports { names: parent.modelData.inputs; output: false; labels: false; ink: view.host.ink; portColor: view.host.accent }
                Ports { names: parent.modelData.outputs; output: true; labels: false; ink: view.host.ink; portColor: view.host.accent }
            }
        }
        Repeater {
            id: nodes
            model: view.graph.cards ?? []
            delegate: Rectangle {
                id: node
                required property var modelData
                objectName: "card:" + modelData.key
                readonly property bool picked: view.selected?.key === modelData.key
                readonly property bool compact: modelData.h < 60
                readonly property string status: view.host.activity(modelData.key)
                x: modelData.left
                y: modelData.top
                width: modelData.w
                height: modelData.h
                radius: modelData.kind === "trigger" ? 18 : 10
                color: picked ? view.host.selected : view.host.paper
                border.pixelAligned: false
                border.width: (picked ? 2 : 1) / view.zoom
                border.color: picked || mouse.containsMouse || status ? view.host.accent : view.host.dark ? "#59616d" : "#afbed0"
                Accessible.role: Accessible.Button
                Accessible.name: modelData.title + ", " + view.host.kind(modelData.kind) + " " + status
                Accessible.onPressAction: view.host.choose(modelData, false)
                KindIcon {
                    id: symbol
                    anchors { left: parent.left; leftMargin: node.compact ? 10 : 15; verticalCenter: parent.verticalCenter }
                    kind: node.modelData.kind
                    ink: node.picked || kind === "trigger" || kind === "subgraph" ? view.host.accent : view.host.muted
                }
                Column {
                    anchors {
                        left: symbol.right; leftMargin: node.compact ? 6 : 10
                        right: parent.right; rightMargin: 7
                        verticalCenter: parent.verticalCenter
                    }
                    spacing: 3
                    Text {
                        width: parent.width
                        text: node.modelData.title
                        textFormat: Text.PlainText
                        color: view.host.ink
                        font.pixelSize: node.compact ? 13 : 14
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                    Text {
                        width: parent.width
                        visible: !node.compact
                        text: node.status || view.host.kind(node.modelData.kind)
                        color: node.status ? view.host.accent : view.host.muted
                        textFormat: Text.PlainText
                        font.pixelSize: 11
                        elide: Text.ElideRight
                    }
                }
                Ports { names: node.modelData.inputs; output: false; labels: !node.compact && view.zoom >= .75; ink: view.host.muted; portColor: view.host.accent }
                Ports { names: node.modelData.outputs; output: true; labels: !node.compact && view.zoom >= .75; ink: view.host.muted; portColor: view.host.accent }
                MouseArea {
                    id: mouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: view.host.choose(node.modelData, false)
                    onDoubleClicked: if (node.modelData.kind === "subgraph") view.host.session.enter(node.modelData.key)
                }
            }
        }
        Repeater {
            model: view.graph.notes ?? []
            delegate: Rectangle {
                required property var modelData
                x: modelData.left
                y: modelData.top
                width: modelData.w
                height: modelData.h
                readonly property color tint: ({blue: "#5394dc", pink: "#ed74a8", green: "#4ab881",
                    gray: "#92a1b1"})[modelData.color] || "#eec447"
                color: Qt.tint(view.host.paper, Qt.alpha(tint, view.host.dark ? .20 : .23))
                radius: 7
                border.color: Qt.alpha(tint, .65)
                Text {
                    anchors.fill: parent
                    anchors.margins: 12
                    color: view.host.ink
                    text: parent.modelData.body
                    textFormat: Text.PlainText
                    font.pixelSize: parent.modelData.size
                    wrapMode: Text.Wrap
                    elide: Text.ElideRight
                }
            }
        }
    }

    Rectangle {
        visible: view.host.loaded
        anchors { bottom: parent.bottom; left: parent.left; margins: 18 }
        height: controls.height + 8
        width: controls.width + 8
        color: view.host.paper
        border.color: view.host.stroke
        radius: 10
        Row {
            id: controls
            anchors.centerIn: parent
            spacing: 2
            ActionButton { text: "−"; quiet: true; hint: view.host.l("縮小"); onClicked: view.zoomBy(1 / 1.2) }
            ActionButton { text: Math.round(view.zoom * 100) + "%"; quiet: true; onClicked: view.zoomBy(1 / view.zoom) }
            ActionButton { text: "+"; quiet: true; hint: view.host.l("拡大"); onClicked: view.zoomBy(1.2) }
            ActionButton { text: view.host.l("全体"); onClicked: view.fit() }
        }
    }
}
