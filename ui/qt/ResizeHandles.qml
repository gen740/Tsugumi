import QtQuick

Item {
    id: frame
    required property var host
    // Leave the menu, caption buttons and scrollbars clickable right up to
    // the hit area. The compositor owns the resize gesture after the press.
    Repeater {
        model: [Qt.LeftEdge, Qt.TopEdge, Qt.RightEdge, Qt.BottomEdge,
                Qt.TopEdge | Qt.LeftEdge, Qt.TopEdge | Qt.RightEdge,
                Qt.BottomEdge | Qt.LeftEdge, Qt.BottomEdge | Qt.RightEdge]
        delegate: MouseArea {
            required property int modelData
            required property int index
            readonly property bool corner: index >= 4
            readonly property bool vertical: !!(modelData & (Qt.LeftEdge | Qt.RightEdge))
            objectName: "resize" + index
            width: corner ? 8 : vertical ? 4 : frame.width - 16
            height: corner ? 8 : vertical ? frame.height - 16 : 4
            x: modelData & Qt.RightEdge ? frame.width-width : modelData & Qt.LeftEdge ? 0 : 8
            y: modelData & Qt.BottomEdge ? frame.height-height : modelData & Qt.TopEdge ? 0 : 8
            cursorShape: corner ? (index === 4 || index === 7 ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor)
                                : vertical ? Qt.SizeHorCursor : Qt.SizeVerCursor
            onPressed: frame.host.startSystemResize(modelData)
        }
    }
}
