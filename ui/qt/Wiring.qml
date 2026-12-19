import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes

Item {
    id: wiring
    required property var view
    readonly property var host: view.host
    readonly property var ports: view.graph.ports ?? []
    readonly property var outputs: ports.filter(p => p.output)
    readonly property var inputs: ports.filter(p => !p.output)
    readonly property var titles: new Map((view.graph.cards ?? []).map(c => [c.key,c.title]))
    readonly property var drafts: (view.graph.cards ?? []).filter(c => c.kind === "draft")
    property var origin: null
    property var target: null
    property point cursor
    property var selected: null
    property var pending: null
    property var existing: null
    readonly property var wires: (view.graph.wires ?? []).filter(w => w.to && w.to !== "@out" && w.from !== "@in")
    function l(text) { return host.l(text) }
    function reset() { origin = null; target = null; selected = null }
    onPortsChanged: reset()
    onEnabledChanged: if (!enabled) reset()
    function at(p) { return Qt.point(view.dx + p.x * view.zoom, view.dy + p.y * view.zoom) }
    function nearest(point) {
        const margin = 18 + 6 * view.zoom
        let best = margin, match = null
        const candidates = origin.output ? inputs : outputs
        for (const p of candidates) {
            if (p.card === origin.card || !p.port) continue
            const loc = at(p)
            const d = Math.hypot(loc.x - point.x,loc.y - point.y)
            if (d < best) { best = d; match = p }
        }
        if (match) return match
        // A Draft accepts a wire anywhere on its body, behind named ports.
        for (let i = drafts.length - 1; i >= 0; --i) {
            const card = drafts[i]
            if (card.key === origin.card) continue
            const x = point.x - view.dx - card.left * view.zoom
            const y = point.y - view.dy - card.top * view.zoom
            if (x >= -margin && x <= card.w * view.zoom + margin &&
                y >= -margin && y <= card.h * view.zoom + margin)
                return candidates.find(p => p.card === card.key && !p.port) ?? null
        }
        return null
    }
    function endpoints(w) {
        return {from_card:w.from,from_port:w.output,to_card:w.to,to_port:w.input}
    }
    function cut(w) {
        if (w) host.actions.edit("disconnect", endpoints(w))
    }
    function connectPorts(a,b) {
        if (!a || !b || a.card === b.card || a.output === b.output) return
        const from = a.output ? a : b, to = a.output ? b : a
        const next = {from:from.card,output:from.port,to:to.card,input:to.port}
        const incoming = w => w.to === next.to && w.input === next.input
        if (wires.some(w => incoming(w) && w.from === next.from && w.output === next.output)) return
        // A Draft has no named input to replace. Keep its other wires.
        const prev = next.input && wires.find(incoming)
        if (prev) {
            pending = next
            existing = prev
            replace.open()
        } else host.actions.edit("connect",endpoints(next))
    }
    function choose(p,wire) {
        selected = wire ?? null
        const src = outputs.findIndex(o => wire ? o.card === wire.from && o.port === wire.output :
            o.card === p?.card && (!p?.output || o.port === p.port))
        const dst = inputs.findIndex(i => wire ? i.card === wire.to && i.port === wire.input :
            i.card === p?.card && (p?.output || i.port === p.port))
        const first = src >= 0 ? src : outputs.findIndex(o => o.card !== inputs[dst]?.card)
        source.currentIndex = first
        destination.currentIndex = dst >= 0 && inputs[dst].card !== outputs[first]?.card
            ? dst : inputs.findIndex(i => i.card !== outputs[first]?.card)
        editor.open()
    }
    function label(w) {
        if (!w) return ""
        return [titles.get(w.from) || w.from,w.output].filter(Boolean).join(".") + "  →  " +
               [titles.get(w.to) || w.to,w.input].filter(Boolean).join(".")
    }
    Repeater {
        model: wiring.ports
        delegate: MouseArea {
            required property var modelData
            readonly property point loc: wiring.at(modelData)
            readonly property bool over: wiring.target?.card === modelData.card && wiring.target?.port === modelData.port && wiring.target?.output === modelData.output
            objectName: "port:" + modelData.card + ":" + (modelData.output ? "out:" : "in:") + modelData.port
            width: Math.min(22,Math.max(6,32*wiring.view.zoom)); height: width
            x: loc.x - width/2; y: loc.y - height/2
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: Qt.CrossCursor
            hoverEnabled: true
            preventStealing: true
            ToolTip.visible: (containsMouse && !wiring.origin) || over
            ToolTip.text: modelData.label
            ToolTip.delay: over ? 0 : 320
            Rectangle {
                anchors.fill: parent; radius: width / 2; color: "transparent"
                border.color: wiring.host.accent; border.width: 2
                visible: parent.over || parent.containsMouse
            }
            onPressed: e => {
                wiring.view.forceActiveFocus()
                wiring.reset()
                if (e.button === Qt.LeftButton) {
                    wiring.origin = modelData
                    wiring.cursor = loc
                }
            }
            onPositionChanged: e => {
                if (!pressed || !wiring.origin) return
                wiring.cursor = mapToItem(wiring,e.x,e.y)
                wiring.target = wiring.nearest(wiring.cursor)
            }
            onReleased: e => {
                const p = mapToItem(wiring,e.x,e.y)
                const from = wiring.origin
                const to = from ? wiring.nearest(p) : null
                wiring.reset()
                const click = Math.hypot(e.x-width/2,e.y-height/2) < 5
                if (from && !click && to) wiring.connectPorts(from,to)
                else if (e.button === Qt.RightButton || (from && click)) {
                    const link = wiring.wires.find(w => modelData.output ?
                        w.from === modelData.card && w.output === modelData.port :
                        w.to === modelData.card && w.input === modelData.port)
                    wiring.choose(modelData,link)
                }
            }
            onCanceled: wiring.reset()
        }
    }
    ActionButton {
        objectName: "cutWire"
        visible: !!wiring.selected && !editor.visible
        readonly property point center: wiring.selected ? wiring.at(wiring.selected.middle) : Qt.point(0,0)
        x: center.x - width/2; y: center.y - height/2
        width: 22; height: 22; rounding: 11
        symbol: "close"; primary: true; hint: wiring.l("切断")
        onClicked: wiring.cut(wiring.selected)
    }
    Shape {
        id: preview
        visible: !!wiring.origin
        readonly property point a: wiring.origin ? wiring.at(wiring.origin) : Qt.point(0,0)
        readonly property point b: wiring.target ? wiring.at(wiring.target) : wiring.cursor
        readonly property real bend: Math.max(32,Math.abs(a.y-b.y)*.45) * (wiring.origin?.output ? 1 : -1)
        ShapePath {
            strokeWidth: 2.5; strokeColor: wiring.host.accent; fillColor: "transparent"
            strokeStyle: wiring.target ? ShapePath.SolidLine : ShapePath.DashLine
            startX: preview.a.x; startY: preview.a.y
            PathCubic {
                control1X: preview.a.x; control1Y: preview.a.y + preview.bend
                control2X: preview.b.x; control2Y: preview.b.y - preview.bend
                x: preview.b.x; y: preview.b.y
            }
        }
    }
    Dialog {
        id: editor
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        width: Math.min(parent.width-40,540); padding: 18; title: wiring.l("配線を編集")
        background: Rectangle { radius: 12; color: wiring.host.paper; border.color: wiring.host.stroke }
        onClosed: wiring.reset()
        ColumnLayout {
            width: parent.width; spacing: 12
            RowLayout {
                Label { text: wiring.l("出力"); Layout.preferredWidth: 56 }
                ComboBox { id: source; Layout.fillWidth: true; model: wiring.outputs; textRole: "label" }
            }
            RowLayout {
                Label { text: wiring.l("入力"); Layout.preferredWidth: 56 }
                ComboBox { id: destination; Layout.fillWidth: true; model: wiring.inputs; textRole: "label" }
            }
            ListView {
                clip: true; Layout.fillWidth: true; Layout.preferredHeight: Math.min(contentHeight,200)
                model: wiring.wires
                delegate: ItemDelegate {
                    required property var modelData
                    width: ListView.view.width; height: 34
                    id: wireRow
                    text: wiring.label(modelData)
                    background: Rectangle {
                        color: wireRow.highlighted ? wiring.host.selected : wireRow.hovered ? wiring.host.panel : "transparent"
                        radius: 6
                    }
                    contentItem: Label {
                        verticalAlignment: Text.AlignVCenter; text: wireRow.text; textFormat: Text.PlainText
                        color: wiring.host.ink; elide: Text.ElideMiddle
                    }
                    highlighted: wiring.selected?.path === modelData.path
                    onClicked: wiring.choose(null,modelData)
                }
                ScrollBar.vertical: ScrollBar {}
            }
            RowLayout {
                ActionButton {
                    objectName: "disconnectWire"; text: wiring.l("切断"); enabled: !!wiring.selected
                    onClicked: { wiring.cut(wiring.selected); editor.close() }
                }
                Item { Layout.fillWidth: true }
                ActionButton { text: wiring.l("キャンセル"); onClicked: editor.close() }
                ActionButton {
                    primary: true; text: wiring.l("接続")
                    enabled: source.currentIndex >= 0 && destination.currentIndex >= 0 &&
                             wiring.outputs[source.currentIndex]?.card !== wiring.inputs[destination.currentIndex]?.card
                    onClicked: {
                        wiring.connectPorts(wiring.outputs[source.currentIndex],wiring.inputs[destination.currentIndex])
                        editor.close()
                    }
                }
            }
        }
    }
    Dialog {
        id: replace
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        width: 440; title: wiring.l("この接続を置き換えますか？")
        ColumnLayout {
            width: parent.width; spacing: 10
            Label { Layout.fillWidth: true; textFormat: Text.PlainText; text: wiring.label(wiring.existing); font.strikeout: true; color: wiring.host.muted; elide: Text.ElideMiddle }
            Label { Layout.fillWidth: true; textFormat: Text.PlainText; text: wiring.label(wiring.pending); font.bold: true; elide: Text.ElideMiddle }
            RowLayout {
                Item { Layout.fillWidth: true }
                ActionButton { objectName: "cancelWireReplacement"; text: wiring.l("キャンセル"); onClicked: replace.close() }
                ActionButton {
                    text: wiring.l("置き換え"); primary: true; objectName: "replaceWire"
                    onClicked: { wiring.host.actions.edit("connect",wiring.endpoints(wiring.pending)); replace.close() }
                }
            }
        }
    }
}
