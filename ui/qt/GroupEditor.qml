import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: edit
    required property var viewport
    readonly property var host: viewport.host
    readonly property var cards: viewport.graph.cards ?? []
    readonly property var colors: ["yellow","blue","green","pink","gray"]
    property var frame: null
    property string colorName: "blue"
    property var members: []
    property var outputs: []
    readonly property var ports: {
        const list = []
        for (const card of cards) {
            if (!members.includes(card.key)) continue
            for (const port of card.outputs) {
                if (port) list.push({tag:card.key+"\t"+port,label:card.title+"."+port})
            }
        }
        return list
    }
    function l(key) { return host.l(key) }
    function shade(name) {
        const light = ["#926600","#006ccd","#197f43","#c3306f","#626267"]
        const dark = ["#ffd04f","#60aaff","#50cf77","#ff77a9","#b7b7be"]
        return (host.dark ? dark : light)[colors.indexOf(name)] ?? host.accent
    }
    function present(item) {
        frame = item
        members = (item?.cards ?? viewport.selection).slice()
        nameField.text = item?.name || l("グループ")
        colorName = item?.color || "blue"
        outputs = (item?.outputs ?? []).map(o => o.card+"\t"+o.port)
        open()
        nameField.forceActiveFocus()
        nameField.selectAll()
    }
    function remove(item) {
        if (!item) return
        host.actions.edit("group",{before:item.document},() => edit.close())
    }
    function save(original, ids, name, color, exposed) {
        const after = {name:name || l("グループ"),color:color,cards:ids.slice().sort()}
        const entries = exposed.slice().sort().map(tag => {
            const parts = tag.split("\t")
            return {card:parts[0],port:parts[1]}
        })
        if (entries.length) after.outputs = entries
        const change = original ? {before:original.document,after:after} :
                                  {occupied:host.session.groupIds(),after:after}
        host.actions.edit("group",change,() => edit.close())
    }
    function toggleGroup() {
        const ids = viewport.selection
        if (!ids.length || !host.editable) return
        const existing = viewport.graph.groups.find(g =>
            g.cards.length === ids.length && g.cards.every(id => ids.includes(id)))
        if (existing) remove(existing)
        else save(null,ids,l("グループ"),"blue",[])
    }
    function toggle(items, key) {
        return items.includes(key) ? items.filter(item => item !== key) : items.concat(key)
    }
    parent: Overlay.overlay; modal: true; focus: true; anchors.centerIn: parent
    width: Math.min(580,host.width-60); padding: 20; title: l("グループを編集")
    closePolicy: host.actions.saving ? Popup.NoAutoClose : Popup.CloseOnEscape
    header: Label {
        text: edit.title; font.pixelSize: 17; font.weight: Font.DemiBold
        topPadding: 18; leftPadding: 20; color: edit.host.ink
    }
    background: Rectangle { color: edit.host.panel; radius: 14; border.color: edit.host.stroke }
    ColumnLayout {
        width: parent.width; spacing: 12; enabled: !edit.host.actions.saving
        TextField {
            id: nameField; objectName: "groupName"; Layout.fillWidth: true; placeholderText: edit.l("名前")
            color: edit.host.ink; padding: 8
            background: Rectangle { color: edit.host.field; radius: 7
                border.color: nameField.activeFocus ? edit.host.accent : edit.host.stroke }
        }
        RowLayout {
            spacing: 2
            Repeater {
                model: ["黄","青","緑","桃","灰"]
                delegate: ActionButton {
                    required property int index
                    required property string modelData
                    readonly property string key: edit.colors[index]
                    objectName: "groupColor:" + key
                    Layout.fillWidth: true; Layout.preferredWidth: 1
                    Accessible.checkable: true; Accessible.checked: key === edit.colorName
                    text: (key === edit.colorName ? "✓  " : "") + edit.l(modelData)
                    ink: edit.shade(key); surface: Qt.alpha(ink,key === edit.colorName ? .2 : .05)
                    onClicked: edit.colorName = key
                }
            }
        }
        RowLayout {
            spacing: 12
            Repeater {
                model: 2
                delegate: ColumnLayout {
                    id: side
                    required property int index
                    readonly property bool output: index === 1
                    Layout.fillWidth: true; Layout.preferredWidth: 1
                    Label { text: edit.l(side.output ? "公開する出力" : "所属する Card"); font.weight: Font.DemiBold }
                    Rectangle {
                        Layout.fillWidth: true; implicitHeight: Math.min(255,edit.host.height*.35)
                        color: edit.host.field; radius: 7
                        ListView {
                            anchors.fill: parent; anchors.margins: 6; clip: true
                            model: side.output ? edit.ports : edit.cards
                            ScrollBar.vertical: ScrollBar {}
                            delegate: Choice {
                                host: edit.host
                                required property var modelData
                                readonly property string key: side.output ? modelData.tag : modelData.key
                                objectName: (side.output ? "groupPort:" : "groupCard:") + key
                                width: ListView.view.width; height: 28
                                text: side.output ? modelData.label : modelData.title
                                checked: (side.output ? edit.outputs : edit.members).includes(key)
                                onClicked: {
                                    if (side.output) edit.outputs = edit.toggle(edit.outputs,key)
                                    else edit.members = edit.toggle(edit.members,key)
                                }
                            }
                        }
                    }
                }
            }
        }
        Label { Layout.fillWidth: true; wrapMode: Text.Wrap; color: edit.host.muted; font.pixelSize: 12
            text: edit.l("グループは見た目のまとまりです。実行順序は変わらず、解除しても Card は残ります。") }
        RowLayout {
            ActionButton { objectName: "ungroup"; visible: !!edit.frame; ink: edit.host.dark ? "#ff7972" : "#c33532"
                text: edit.l("グループを解除"); enabled: edit.host.editable; onClicked: edit.remove(edit.frame) }
            Item { Layout.fillWidth: true }
            ActionButton { text: edit.l("キャンセル"); onClicked: edit.close() }
            ActionButton { objectName: "applyGroup"; text: edit.l("適用"); primary: true; enabled: edit.host.editable && edit.members.length > 0
                onClicked: edit.save(edit.frame, edit.members, nameField.text.trim(), edit.colorName,
                    edit.outputs.filter(tag => edit.ports.some(p => p.tag === tag))) }
        }
    }
}
