import QtQuick
import QtQuick.Shapes

Shape {
    id: icon
    required property string kind
    required property color ink
    implicitWidth: 18
    implicitHeight: 18
    ShapePath {
        strokeWidth: 1.5
        strokeColor: icon.ink
        fillColor: "transparent"
        capStyle: ShapePath.RoundCap
        joinStyle: ShapePath.RoundJoin
        PathSvg {
            path: {
                switch (icon.kind) {
                case "trigger": return "M5 3 L15 9 L5 15 Z"
                case "subgraph": return "M1 6 L9 2 L17 6 L9 10 Z M1 9 L9 13 L17 9 M1 12 L9 16 L17 12"
                case "merge": return "M2 3 L9 10 L16 3 M9 10 V16 M6 13 L9 16 L12 13"
                case "collect": return "M1 4 H17 M4 9 H14 M7 14 H11"
                case "draft": return "M2 16 L3 12 L13 2 L16 5 L6 15 Z M10 5 L13 8"
                case "checkpoint": return "M4 16 V2 L15 4 L12 7 L15 10 L4 8"
                default: return "M5 5 L1 9 L5 13 M13 5 L17 9 L13 13 M11 2 L7 16"
                }
            }
        }
    }
}
