import QtQuick
import QtQuick.Controls
import QtQuick.Shapes

Rectangle {
    id: view
    objectName: "workflow"
    required property var host
    readonly property var graph: host.graph
    property var selection: []
    readonly property var selected: selection.length ?
        graph.cards?.find(card => card.key === selection[selection.length-1]) ?? null : null
    property alias groups: groupEditor
    readonly property var drafts: (graph.cards ?? []).filter(c => c.kind === "draft").map(c => c.key)
    readonly property var requested: (graph.cards ?? []).filter(c => c.requests > 0)
    readonly property var chosenRequests: requested.filter(c => selection.includes(c.key))
    readonly property var comments: chosenRequests.length ? chosenRequests : requested
    readonly property bool canAsk: host.editable && !host.editing && !host.actions.checkingTrust &&
        !host.conversation.busy && !host.conversation.pending
    readonly property bool canGenerate: !!drafts.length && canAsk
    function generate(preferSelected) {
        if (!canGenerate) return
        const selectedDrafts = preferSelected ? drafts.filter(id => selection.includes(id)) : []
        const keys = selectedDrafts.length ? selectedDrafts : drafts
        ask(keys,false)
    }
    function ask(keys, fromComments) {
        if (!keys.length || !canAsk) return
        const path = host.session.scope ? host.session.scope + "/" : ""
        host.showChat = true
        host.conversation.send(host.session.generationRequest(keys.map(id => path+id),fromComments),
            fromComments ? host.l("選択した Card のコメントに従って生成します") :
            host.l("Draft {0} 枚から Card を生成します").replace("{0}",String(keys.length)))
    }
    function selectAllCards() { wiring.reset(); selection = graph.cards.map(card => card.key) }
    GroupEditor { id: groupEditor; viewport: view }
    property bool keepCamera: false
    property alias wiring: wiring
    property real zoom: 1
    property real dx: 0
    property real dy: 0
    property bool fitted: true
    property bool findOpen: false
    readonly property color port: "#409bdc"
    function find() {
        findOpen = true
        query.forceActiveFocus()
        query.selectAll()
    }
    function contextMenu() { cardMenu.popup() }
    Menu {
        id: cardMenu
        MenuItem { text: view.host.l("Card 設定を開く"); onTriggered: view.details() }
        MenuItem { text: view.host.l("成果物を開く"); enabled: view.host.session.canConnect; onTriggered: view.host.artifacts(view.selected) }
        MenuItem { text: view.host.l("実行ログを開く"); onTriggered: view.host.bottom = "log" }
        MenuItem {
            text: view.host.l("チャットに参照を追加")
            onTriggered: {
                view.host.showChat = true
                view.host.conversation.reference = view.host.selectedPath
            }
        }
        MenuSeparator {}
        MenuItem { text: view.host.l("接続"); enabled: view.host.editable; onTriggered: wiring.choose({card:view.selected.key}) }
        MenuItem { text: view.host.l("入力を切断"); enabled: view.host.editable && wiring.wires.some(w => w.to === view.selected?.key); onTriggered: view.host.actions.edit("disconnectInputs",{card:view.selected.key}) }
        MenuItem { text: view.host.l("出力を切断"); enabled: view.host.editable && wiring.wires.some(w => w.from === view.selected?.key); onTriggered: view.host.actions.edit("disconnectOutputs",{card:view.selected.key}) }
        MenuSeparator {}
        MenuItem { text: view.host.l("グループ化（見た目だけ）"); enabled: view.host.editable; onTriggered: groupEditor.present(null) }
        MenuItem { text: view.host.l("複製"); enabled: view.host.editable; onTriggered: view.host.actions.duplicate() }
        MenuItem { text: view.host.l("付箋を追加"); enabled: view.host.editable; onTriggered: view.host.actions.note() }
        MenuItem { text: view.host.l("選択対象を削除"); enabled: view.host.editable; onTriggered: view.host.actions.remove() }
    }
    function details(card) { host.sheet.present(card ?? selected) }
    color: host.dark ? "#1e1e1e" : "#fafafa"
    clip: true
    focus: true

    function fit() {
        if (!graph.bounds || width < 1 || height < 1) return
        const r = graph.bounds
        zoom = Math.min(1.2, (width - 56) / r.w, (height - 124) / r.h)
        dx = width / 2 - (r.left + r.w / 2) * zoom
        dy = (height + 8) / 2 - (r.top + r.h / 2) * zoom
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
    Keys.onEscapePressed: { wiring.reset(); host.choose(null, false) }
    Keys.onReturnPressed: if (selected?.kind === "subgraph") host.session.enter(selected.key)
    Keys.onBackPressed: host.session.back()

    // A small repeating tile avoids generating a dot per grid point.
    Image {
        readonly property real pitch: (view.host.prefs.spacing ?? 20) * (view.zoom < .4 ? 2 : 1)
        readonly property real factor: view.zoom * pitch / 20
        visible: view.zoom >= .17 && (view.host.prefs.grid ?? true)
        x: view.dx % (20*factor) - 20*factor
        y: view.dy % (20*factor) - 20*factor
        transformOrigin: Item.TopLeft; scale: factor
        width: view.width / factor + 40; height: view.height / factor + 40
        fillMode: Image.Tile
        source: "qrc:/grid.svg"
        opacity: view.host.dark ? .43 : .52
    }
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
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
        onClicked: event => {
            if (event.button !== Qt.RightButton) view.host.choose(null,false)
            const index = view.host.editable && event.button !== Qt.MiddleButton ?
                view.host.session.hitWire(mapToItem(world,event.x,event.y),6/view.zoom) : -1
            if (index >= 0) {
                wiring.selected = view.graph.wires[index]
                if (event.button === Qt.RightButton) wiring.choose(null,wiring.selected)
            } else if (event.button === Qt.RightButton) canvasMenu.popup()
        }
        Menu {
            id: canvasMenu
            MenuItem { text: view.host.l("Draft Card を追加"); enabled: view.host.editable; onTriggered: view.host.actions.draft() }
            MenuItem { text: view.host.l("選択をグループ化"); enabled: view.host.editable && !!view.selection.length; onTriggered: groupEditor.present(null) }
            MenuItem { text: view.host.l("接続"); enabled: view.host.editable; onTriggered: wiring.choose(null) }
            MenuItem { text: view.host.l("整列"); enabled: view.host.editable; onTriggered: view.host.actions.arrange() }
            MenuItem { text: view.host.l("全体表示"); onTriggered: view.fit() }
        }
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

    Item {
        id: world
        x: view.dx
        y: view.dy
        scale: view.zoom
        transformOrigin: Item.TopLeft
        width: view.width
        height: view.height
        Repeater {
            model: view.graph.groups ?? []
            delegate: Rectangle {
                required property var modelData
                x: modelData.left; y: modelData.top; width: modelData.w; height: modelData.h
                id: frame
                objectName: "frame:" + modelData.document.id
                readonly property color tint: groupEditor.shade(modelData.color)
                color: Qt.alpha(tint,.065); border.color: Qt.alpha(tint,.6); radius: 14
                Text {
                    x: 10; y: 5; width: parent.width-20; elide: Text.ElideRight
                    text: frame.modelData.name || view.host.l("グループ"); textFormat: Text.PlainText
                    color: frame.tint; font.pixelSize: 12; font.weight: Font.DemiBold
                }
                Column {
                    anchors { right: parent.right; bottom: parent.bottom; margins: 6 }
                    spacing: 2
                    Repeater {
                        model: frame.modelData.outputs
                        delegate: Rectangle {
                            required property var modelData
                            anchors.right: parent.right; radius: 8; height: 16
                            width: Math.min(frame.width-12,caption.implicitWidth+12)
                            color: Qt.alpha(frame.tint,.15)
                            Text {
                                id: caption; anchors.centerIn: parent; width: parent.width-12; font.pixelSize: 10
                                color: frame.tint; textFormat: Text.PlainText; elide: Text.ElideRight
                                text: "→  " + (view.graph.cards.find(c => c.key === parent.modelData.card)?.title ?? parent.modelData.card) + "." + parent.modelData.port
                            }
                        }
                    }
                }
                MouseArea {
                    anchors.fill: parent; acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onPressed: event => {
                        // Let the canvas handle wires inside a group.
                        if (view.host.editable && view.host.session.hitWire(
                                mapToItem(world,event.x,event.y),6/view.zoom) >= 0) event.accepted = false
                    }
                    onClicked: event => {
                        view.forceActiveFocus()
                        wiring.reset()
                        view.selection = frame.modelData.cards.slice()
                        if (event.button === Qt.RightButton) menu.popup()
                    }
                    onDoubleClicked: if (view.host.editable) groupEditor.present(frame.modelData)
                    Menu {
                        id: menu
                        MenuItem { text: view.host.l("グループを編集…"); enabled: view.host.editable; onTriggered: groupEditor.present(frame.modelData) }
                        MenuItem { text: view.host.l("グループを解除（Card は残ります）"); enabled: view.host.editable; onTriggered: groupEditor.remove(frame.modelData) }
                    }
                }
            }
        }
        Repeater {
            model: view.graph.wires ?? []
            delegate: Shape {
                required property var modelData
                id: link
                readonly property bool lit: wiring.selected?.path === modelData.path || (!!view.selected && (view.selected.key === modelData.from || view.selected.key === modelData.to))
                ShapePath {
                    strokeWidth: Math.max(1/view.zoom, (link.lit ? 3 : 1.6) * Math.min(1,1.4/view.zoom),
                                          link.modelData.dotted ? 2.2/view.zoom : 0)
                    capStyle: ShapePath.RoundCap
                    strokeStyle: link.modelData.dotted ? ShapePath.DashLine : ShapePath.SolidLine
                    dashPattern: [0.01, (link.lit ? 7 : 14/3) / (strokeWidth*view.zoom)]
                    strokeColor: link.lit ? view.host.accent : view.host.dark ? "#858585" : "#969697"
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
                id: boundary
                radius: 8
                color: Qt.alpha(view.host.accent,.09)
                Shape {
                    ShapePath {
                        strokeWidth: 1; strokeColor: Qt.alpha(view.host.accent,.7); fillColor: "transparent"
                        strokeStyle: ShapePath.DashLine; dashPattern: [4,3]
                        PathRectangle { width: boundary.width; height: boundary.height; radius: 8 }
                    }
                    anchors.fill: parent
                }
                Text {
                    x: 8; y: 3
                    text: "↧   " + view.host.l(parent.modelData.key === "@in" ? "この Card の入力" : "この Card の出力")
                    font.pixelSize: 10; font.weight: Font.DemiBold; color: view.host.accent
                }
                Repeater {
                    model: parent.modelData.key === "@in" ? parent.modelData.outputs : parent.modelData.inputs
                    delegate: Text {
                        required property int index
                        required property string modelData
                        x: (index+1)*parent.width / (slots.count+1) - width/2; y: 13
                        text: modelData; textFormat: Text.PlainText; color: view.host.ink; font.pixelSize: 12; font.weight: Font.DemiBold
                    }
                    id: slots
                }
                Ports { names: parent.modelData.inputs; output: false; labels: false; ink: view.host.ink; portColor: view.port }
                Ports { names: parent.modelData.outputs; output: true; labels: false; ink: view.host.ink; portColor: view.port }
            }
        }
        Repeater {
            id: nodes
            model: view.graph.cards ?? []
            delegate: CardNode { viewport: view }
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
                color: Qt.tint(view.host.paper, Qt.alpha(tint, view.host.dark ? .32 : .23))
                radius: 7
                border.color: Qt.alpha(tint, .65)
                Text {
                    anchors.fill: parent
                    anchors.margins: 9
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

    Wiring { id: wiring; anchors.fill: parent; view: view; enabled: view.host.editable }
    CanvasBar { viewport: view; anchors.fill: parent }
    Flow {
        anchors.horizontalCenter: parent.horizontalCenter; y: view.host.stripHeight + 6
        spacing: 6
        width: Math.min(view.width-12,(draftsButton.visible ? draftsButton.width+spacing : 0) +
                        (commentsButton.visible ? commentsButton.width : 0))
        ActionButton {
            id: draftsButton
            objectName: "generateDrafts"; visible: !!view.drafts.length
            text: "✧  " + view.host.l("Card を生成"); rounding: 15; height: 30; surface: view.host.material
            enabled: view.canGenerate
            hint: view.host.l("この階層の Draft をチャットで実装します。進捗はチャットに表示されます。")
            onClicked: view.generate(false)
        }
        ActionButton {
            id: commentsButton
            objectName: "generateComments"; visible: !!view.comments.length
            symbol: "chat"; rounding: 15; height: 30; surface: view.host.material; enabled: view.canAsk
            text: view.host.l("コメントから生成（{0}）").replace("{0}",String(view.comments.reduce((sum,c) => sum+c.requests,0)))
            hint: view.host.l(view.chosenRequests.length ?
                "選択した Card の未解決のコメントに従って、チャットで Card を書き換えます（コメントが求めれば Card を足します）。進捗はチャットに表示されます。" :
                "この階層の Card の未解決のコメントに従って、チャットで Card を書き換えます（コメントが求めれば Card を足します）。進捗はチャットに表示されます。")
            onClicked: view.ask(view.comments.map(c => c.key),true)
        }
    }
    Rectangle {
        visible: view.findOpen; radius: 13; color: view.host.material; border.color: view.host.stroke
        width: Math.min(parent.width-32,350); height: 44; y: 55; anchors.horizontalCenter: parent.horizontalCenter
        TextField {
            id: query; objectName: "search"
            x: 8; y: 7; width: parent.width - 44; height: 30; color: view.host.ink; font.pixelSize: 13
            placeholderText: view.host.l("Card を検索（名前・説明）")
            background: Rectangle { radius: 6; color: view.host.field; border.color: view.host.accent }
            Keys.onEscapePressed: { view.findOpen = false; view.forceActiveFocus() }
            onAccepted: {
                const term = text.trim().toLowerCase()
                const card = view.graph.cards.find(c => [c.key,c.title,c.description].join(" ").toLowerCase().includes(term))
                if (card) { view.host.choose(card,true); view.findOpen = false }
                else selectAll()
            }
        }
        ActionButton {
            x: parent.width-32; y: 10; quiet: true; symbol: "close"; hint: view.host.l("閉じる")
            onClicked: { view.findOpen = false; view.forceActiveFocus() }
        }
    }
}
