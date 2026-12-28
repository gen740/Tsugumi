import QtQuick
import QtQuick.Controls

MenuBar {
    id: bar
    required property var host
    readonly property var session: host.session
    property var bindings: []
    readonly property bool project: host.loaded
    readonly property bool canvasFocus: project && host.canvas.activeFocus
    readonly property var editor: host.activeFocusItem
    function l(text) { return host.l(text) }
    rightPadding: host.mac ? 0 : 138
    background: Rectangle {
        implicitHeight: 32
        color: bar.host.panel
        MouseArea {
            anchors.fill: parent
            enabled: !bar.host.mac
            onPressed: bar.host.startSystemMove()
            onDoubleClicked: bar.host.toggleZoom()
        }
        Row {
            visible: !bar.host.mac
            anchors.right: parent.right
            height: parent.height
            Repeater {
                model: [bar.l("最小化"), bar.l("拡大／縮小"), bar.l("閉じる")]
                delegate: ToolButton {
                    id: caption
                    required property int index
                    required property string modelData
                    objectName: ["minimizeWindow", "maximizeWindow", "closeWindow"][index]
                    width: 46; height: parent.height
                    Accessible.name: modelData
                    ToolTip.text: modelData
                    ToolTip.visible: hovered
                    ToolTip.delay: 650
                    background: Rectangle {
                        color: caption.hovered ? (caption.index === 2 ? "#c42b1c" : bar.host.stroke) : "transparent"
                    }
                    contentItem: Item {
                        readonly property bool restore: caption.index === 1 && bar.host.visibility === Window.Maximized
                        readonly property color tint: caption.index === 2 && caption.hovered ? "white" : bar.host.ink
                        Rectangle {
                            visible: parent.restore
                            x: parent.width / 2 - 3; y: parent.height / 2 - 5
                            width: 9; height: 9; color: "transparent"; border.color: parent.tint
                        }
                        Rectangle {
                            x: parent.width / 2 - 5
                            y: parent.height / 2 - (caption.index === 1 ? (parent.restore ? 3 : 5) : 0)
                            width: parent.restore ? 9 : 10; height: caption.index === 1 ? width : 1
                            rotation: caption.index === 2 ? 45 : 0
                            color: parent.restore ? (caption.hovered ? bar.host.stroke : bar.host.panel) : "transparent"
                            border.color: parent.tint
                        }
                        Rectangle {
                            visible: caption.index === 2; color: parent.tint; rotation: -45
                            x: parent.width / 2 - 5; y: parent.height / 2; width: 10; height: 1
                        }
                    }
                    onClicked: {
                        if (index === 0) bar.host.showMinimized()
                        else if (index === 1) bar.host.toggleZoom()
                        else bar.host.close()
                    }
                }
            }
        }
    }
    component Command: MenuItem {
        id: command
        required property string label
        property string keys: ""
        property bool available: true
        readonly property string binding: bar.host.prefs["key:" + keys] || keys
        signal invoke()
        Component.onCompleted: if (keys) bar.bindings = [command].concat(bar.bindings)
        action: Action {
            text: bar.l(command.label)
            shortcut: command.binding
            enabled: command.available && (!bar.host.editing || !!bar.editor?.selectAll && ["Ctrl+C","Ctrl+X","Ctrl+V","Ctrl+A","Ctrl+Z","Ctrl+Shift+Z"].includes(command.keys))
            onTriggered: command.invoke()
        }
    }
    Menu {
        title: bar.l("ファイル")
        Command { label: "新しいウインドウ"; keys: "Ctrl+Shift+N"; onInvoke: bar.session.newWindow() }
        Command { label: "新しいプロジェクト…"; keys: "Ctrl+N"; available: bar.session.canConnect && !bar.host.locked; onInvoke: bar.host.newProject() }
        Command { label: "プロジェクトを開く…"; keys: "Ctrl+O"; onInvoke: bar.host.openProject() }
        Command { label: "Home へ戻る"; keys: "Ctrl+Shift+H"; available: bar.project && !bar.host.locked; onInvoke: bar.session.home() }
        MenuSeparator {}
        Command { label: "閉じる"; keys: "Ctrl+W"; onInvoke: bar.host.close() }
        Command { label: "プロジェクトを複製…"; keys: "Ctrl+Shift+S"; available: false }
        MenuSeparator {}
        Command { label: "設定…"; keys: "Ctrl+,"; onInvoke: bar.host.settings() }
        // Cocoa owns Quit in the application menu. A hidden MenuItem still
        // registers a second native command and shortcut in the File menu.
        readonly property Component quitAction: Component {
            Action { text: bar.l("Tsugumi を終了"); shortcut: "Ctrl+Q"; onTriggered: bar.host.editing ? bar.host.close() : Qt.quit() }
        }
        Component.onCompleted: if (!bar.session.nativeMenus) addAction(quitAction.createObject(this))
    }
    Menu {
        title: bar.l("編集")
        Command { label: "取り消す"; keys: "Ctrl+Z"; available: !!bar.editor?.canUndo; onInvoke: bar.editor.undo() }
        Command { label: "やり直す"; keys: "Ctrl+Shift+Z"; available: !!bar.editor?.canRedo; onInvoke: bar.editor.redo() }
        MenuSeparator {}
        Command { label: "カット"; keys: "Ctrl+X"; available: !!bar.editor?.selectedText && !bar.editor.readOnly; onInvoke: bar.editor.cut() }
        Command { label: "コピー"; keys: "Ctrl+C"; available: !!bar.editor?.selectedText; onInvoke: bar.editor.copy() }
        Command { label: "ペースト"; keys: "Ctrl+V"; available: !!bar.editor?.canPaste; onInvoke: bar.editor.paste() }
        Command { label: "すべてを選択"; keys: "Ctrl+A"; available: !!bar.editor?.selectAll || bar.canvasFocus; onInvoke: bar.canvasFocus ? bar.host.canvas.selectAllCards() : bar.editor.selectAll() }
        MenuSeparator {}
        Command { label: "テキスト検索…"; keys: "Ctrl+F"; available: bar.project; onInvoke: bar.host.canvas.find() }
    }
    Menu {
        title: bar.l("表示")
        Command {
            label: bar.host.showSidebar ? "サイドバーを隠す" : "サイドバーを表示"
            keys: "Ctrl+Meta+S"; available: bar.project; onInvoke: bar.host.showSidebar = !bar.host.showSidebar
        }
        Command { label: "再読み込み"; keys: "Ctrl+Shift+R"; available: bar.project && !bar.host.locked
            onInvoke: bar.host.connected ? bar.host.actions.reloadExternal(bar.session.revision,[]) : bar.session.reload() }
    }
    Menu {
        title: "Workflow"
        Command { label: "ワークフローを実行"; keys: "Ctrl+R"; available: bar.host.canRun; onInvoke: bar.session.requestRun(bar.host.experiment) }
        Command { label: "記録済みの入出力を再利用して実行"; available: bar.host.canRun; onInvoke: bar.session.requestRun(true) }
        Command { label: "実行を停止"; keys: "Ctrl+."; available: bar.session.active && !bar.session.busy; onInvoke: bar.session.cancelRun() }
        Command { label: "版の履歴…"; keys: "Ctrl+Alt+Y"; available: bar.project && bar.session.canConnect; onInvoke: bar.host.actions.versions() }
        MenuSeparator {}
        Command { label: "Canvas（フォーカスがあるとき）"; available: false }
        Command { label: "Card 設定を開く"; keys: "S"; available: bar.canvasFocus && !!bar.host.chosen; onInvoke: bar.host.canvas.details() }
        Command { label: "成果物を開く"; keys: "A"; available: bar.canvasFocus && bar.session.canConnect; onInvoke: bar.host.artifacts(bar.host.chosen) }
        Command { label: "実行ログを開く"; keys: "L"; available: bar.canvasFocus && !!bar.host.chosen; onInvoke: bar.host.bottom = "log" }
        Command { label: "Card を複製"; keys: "C"; available: bar.canvasFocus && bar.host.editable && !!bar.host.chosen; onInvoke: bar.host.actions.duplicate() }
        Command { label: "選択対象を削除"; keys: bar.host.mac ? "Backspace" : "Del"; available: bar.canvasFocus && bar.host.editable && (!!bar.host.chosen || !!bar.host.canvas.wiring.selected); onInvoke: {
                const w = bar.host.canvas.wiring
                if (w.selected) w.cut(w.selected)
                else bar.host.actions.remove()
            } }
        MenuSeparator {}
        Command { label: "全体表示"; keys: "0"; available: bar.canvasFocus; onInvoke: bar.host.canvas.fit() }
        Command { label: "100% で表示"; keys: "1"; available: bar.canvasFocus; onInvoke: bar.host.canvas.zoomBy(1/bar.host.canvas.zoom) }
        Command { label: "拡大"; keys: "+"; available: bar.canvasFocus; onInvoke: bar.host.canvas.zoomBy(1.2) }
        Command { label: "縮小"; keys: "-"; available: bar.canvasFocus; onInvoke: bar.host.canvas.zoomBy(1/1.2) }
        Command { label: "整列"; keys: "Shift+A"; available: bar.canvasFocus && bar.host.editable; onInvoke: bar.host.actions.arrange() }
        Command { label: "グループ操作"; keys: "G"; available: bar.canvasFocus && bar.host.editable && !!bar.host.chosen; onInvoke: bar.host.canvas.groups.toggleGroup() }
        MenuSeparator {}
        Command { label: "Draft Card を追加"; keys: "E"; available: bar.canvasFocus && bar.host.editable; onInvoke: bar.host.actions.draft() }
        Command { label: "Draft から Card を生成"; keys: "Shift+D"; available: bar.host.canvas.canGenerate; onInvoke: bar.host.canvas.generate(true) }
        MenuSeparator {}
        Command { label: "付箋を追加"; keys: "Ctrl+Alt+N"; available: bar.host.editable && !!bar.host.chosen; onInvoke: bar.host.actions.note() }
        Command { label: "チャットの表示切替"; keys: "Ctrl+Alt+J"; available: bar.project; onInvoke: bar.host.showChat = !bar.host.showChat }
        Command {
            label: "ガイドのツグミに聞く"; keys: "Ctrl+Alt+G"
            onInvoke: {
                if (bar.project) bar.host.showChat = !bar.host.showChat
                else bar.host.chooser.guideOpen = !bar.host.chooser.guideOpen
            }
        }
        Command { label: "ログの表示切替"; keys: "Ctrl+Alt+L"; available: bar.project; onInvoke: bar.host.togglePanel("log") }
        Command { label: "タイムラインの表示切替"; keys: "Ctrl+Alt+T"; available: bar.project; onInvoke: bar.host.togglePanel("timeline") }
        Command { label: "ターミナルの表示切替"; keys: bar.host.mac ? "Meta+`" : "Ctrl+`"; available: bar.project; onInvoke: bar.host.togglePanel("terminal") }
    }
    Menu {
        title: bar.l("ウインドウ")
        Command { label: "しまう"; keys: "Ctrl+M"; onInvoke: bar.host.showMinimized() }
        Command { label: "拡大／縮小"; onInvoke: bar.host.toggleZoom() }
    }
    Menu {
        title: bar.l("ヘルプ")
        Command { label: "Tsugumi を知る"; onInvoke: bar.host.help() }
        Command { label: "デモを見る"; available: !bar.host.locked; onInvoke: { if (bar.project) bar.session.home(); bar.host.chooser.browsing = true } }
    }
}
